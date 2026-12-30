#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Runs the real command line against simulated clocks (tests/sim_transport.c)."""

import json
import os
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

PROGRAM = os.environ.get("LBE_SIM_PROGRAM", "build/bin/lbe-142x-sim")

GPS, PLL, ANT, OUT1, OUT2, PPS = 0x01, 0x02, 0x04, 0x20, 0x40, 0x80
LOCKED = GPS | PLL | ANT

# Commands the Mini gets when it is opened: they only start its data stream.
STREAM_SETUP = (0x08, 0x0A)


def report_142x(status, f1, f2=0, fll=0, low1=0, low2=0, model=0x2444):
    r = bytearray(60)
    r[0] = 0x4B
    r[1] = status
    r[6:10] = struct.pack("<I", f1)
    if model == 0x2443:
        r[10] = low1
    else:
        r[14:18] = struct.pack("<I", f2)
        r[19], r[20] = low1, low2
    r[18] = fll
    return bytes(r)


def mini_plan(fin, n3, n2_hs, n2_ls, n1_hs, nc1):
    u24 = lambda v: struct.pack("<I", v)[:3]
    return (u24(fin) + u24(n3 - 1) + bytes([n2_hs - 4]) + u24(n2_ls - 1) +
            bytes([n1_hs - 4]) + u24(nc1 - 1) + u24(nc1 - 1) + bytes([0, 9]))


PLAN_10M = mini_plan(97600, 1, 10, 6250, 5, 122)


def report_mini(on=3, drive=3, plan=PLAN_10M):
    r = bytearray(60)
    r[0], r[1] = on, drive
    r[2:21] = plan
    return bytes(r)


def ubx(cls, ident, payload):
    body = bytes([cls, ident]) + struct.pack("<H", len(payload)) + payload
    a = b = 0
    for c in body:
        a = (a + c) & 0xFF
        b = (b + a) & 0xFF
    return b"\xb5\x62" + body + bytes([a, b])


def frames(stream, status=0x04, losses=2):
    """Split a UBX stream into the Mini's 64-byte frames, with keepalives."""
    out = b""
    for i in range(0, len(stream), 62):
        out += bytes([losses, status | 0x80]) + stream[i:i + 62].ljust(62, b"\xff")
        out += bytes([losses, status & 0x7F]) + b"\xff" * 62
    return out


def nav_pvt(fix=3, sec=12):
    p = bytearray(92)
    struct.pack_into("<HBBBBB", p, 4, 2026, 12, 24, 10, 11, sec)
    p[20], p[21], p[23] = fix, 1 if fix >= 2 else 0, 9
    struct.pack_into("<iiii", p, 24, 85100000, 472050000, 480000, 432100)
    return ubx(0x01, 0x07, bytes(p))


def nav_sat(count):
    p = struct.pack("<IBBH", 0, 1, count, 0)
    for i in range(count):
        p += struct.pack("<BBBbhhI", 0, i + 1, 40, 45, 120, 0, 0x08 if i < 9 else 0)
    return ubx(0x01, 0x35, p)


class CliTest(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = self.tmp.name
        self.path("devices", "w").close()

    def path(self, name, mode=None):
        p = os.path.join(self.dir, name)
        return open(p, mode) if mode else p

    def device(self, name, pid, report, serial="G100", bcd="0109", access=1,
               frames=None, faults=None):
        with self.path("devices", "a") as f:
            f.write("%s %04x %s %s %d\n" % (name, pid, bcd, serial, access))
        for suffix, data in ((".report", report), (".frames", frames),
                             (".faults", faults and faults.encode())):
            if data is not None:
                with self.path(name + suffix, "wb") as f:
                    f.write(data)

    def d1421(self, name="a", status=LOCKED | OUT1 | OUT2, f1=10000000, f2=25000000,
              pid=0x2444, **kw):
        extra = {k: kw.pop(k) for k in ("fll", "low1", "low2") if k in kw}
        self.device(name, pid, report_142x(status, f1, f2, **extra), **kw)

    def d1420(self, name="a", status=LOCKED, f1=10000000, **kw):
        self.device(name, 0x2443, report_142x(status, f1, model=0x2443), **kw)

    def mini(self, name="a", stream=nav_pvt(), status=0x04, **kw):
        data = None if stream is None else frames(stream * 40, status)
        self.device(name, 0x2211, kw.pop("report", report_mini()), frames=data, **kw)

    def run_cli(self, *args, code=0, timeout=60):
        env = dict(os.environ, LBE_SIM_DIR=self.dir)
        r = subprocess.run([PROGRAM, *args], env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=timeout)
        self.out = r.stdout.decode().replace("\r\n", "\n")
        self.err = r.stderr.decode()
        self.assertEqual(r.returncode, code, "%s\n%s%s" % (args, self.out, self.err))
        return self.out

    def run_json(self, *args, code=0):
        out = self.run_cli(*args, "--json", code=code)
        self.assertEqual(out.count("\n"), 1, out)
        return json.loads(out)

    def sent(self, name="a", setup=False):
        """Commands the clock received: list of (opcode, payload)."""
        if not os.path.exists(self.path(name + ".log")):
            return []
        with self.path(name + ".log", "r") as f:
            data = [bytes.fromhex(line.split()[1]) for line in f]
        return [(d[0], d[1:]) for d in data
                if setup or not (name.startswith("mini") and d[0] in STREAM_SETUP)]


class Arguments(CliTest):
    """Nothing may reach the clock unless the whole command line is valid."""

    def refused(self, *args, code=2, device="d1421", **kw):
        with self.subTest(args=args):
            getattr(self, device)(name="mini" if device == "mini" else "a", **kw)
            self.run_cli(*args, code=code)
            self.assertIn("Error: ", self.err)
            self.assertEqual(self.sent("mini" if device == "mini" else "a"), [])
            os.remove(self.path("devices"))

    def test_invalid_values(self):
        for args in (["--f1", "abc"], ["--f1", "10MM"], ["--f1", "0"], ["--f1", "-5"],
                     ["--f1", "1.5"], ["--f1", "1400000001"], ["--f1", "5000000000"],
                     ["--f1"], ["--f1", "--status"], ["--out", "yes"], ["--out", "2"],
                     ["--pps", "on"], ["--pwr1", ""], ["--pll", "fll"],
                     ["--drive", "16"], ["--bogus"], ["10000000"], ["--pid", "mini"],
                     ["--watch", "0"], ["--count", "x"], ["--force"],
                     ["--f1", "10M", "--f1", "11M"], ["--f1", "10M", "--f1t", "11M"],
                     ["--out", "1", "--out1", "0"], ["--watch", "1", "--monitor"],
                     # valid first, invalid last: the first must not be sent
                     ["--f1", "10M", "--pps", "maybe"], ["--out", "0", "--f2", "2G"]):
            self.refused(*args)

    def test_unsupported_by_model(self):
        for args in (["--f2", "10M"], ["--f2t", "10M"], ["--out2", "1"], ["--pwr2", "1"],
                     ["--pps", "1"], ["--drive", "8"], ["--f1", "1600000001"]):
            self.refused(*args, device="d1420")
        for args in (["--f1t", "10M"], ["--pll", "1"], ["--pps", "1"], ["--f2", "10M"],
                     ["--f1", "449"], ["--f1", "810000001"], ["--drive", "12"],
                     ["--drive", "8", "--pwr1", "1"]):
            self.refused(*args, device="mini")

    def test_mini_frequency_without_plan(self):
        self.mini(name="mini")
        self.run_cli("--f1", "14074001", code=2)
        self.assertIn("nearest it can is 14074000 Hz", self.err)
        self.assertEqual(self.sent("mini"), [])

    def test_no_arguments_and_help(self):
        self.assertIn("--f2 ", self.run_cli(code=2))
        self.assertIn("--drive", self.run_cli("--help"))
        self.assertIn("v", self.run_cli("--version"))
        self.d1420()
        out = self.run_cli("--help")
        self.assertIn("attached LBE-1420", out)
        self.assertNotIn("--f2 ", out)
        self.assertNotIn("--drive", out)

    def test_json_errors(self):
        self.assertEqual(self.run_json("--status", code=1)["error"]["code"], "not_found")
        r = self.run_json("--f1", "abc", code=2)
        self.assertEqual((r["ok"], r["error"]["code"]), (False, "parameter"))


class Selection(CliTest):

    def test_list(self):
        self.run_cli("--list", code=1)
        self.assertEqual(self.run_json("--list", code=1), {"devices": [], "ok": False})
        self.d1421(serial="G111")
        self.mini(name="mini", serial="-", bcd="0117", access=0)
        d = self.run_json("--list")["devices"]
        self.assertEqual([x["model"] for x in d], ["LBE-1421", "LBE-Mini"])
        self.assertEqual([x["firmware"] for x in d], ["1.09", "1.17"])
        self.assertEqual([x["serial"] for x in d], ["G111", None])
        self.assertEqual([x["accessible"] for x in d], [True, False])
        self.assertIn("no permission", self.run_cli("--list"))
        self.assertEqual(self.sent("a") + self.sent("mini", setup=True), [])

    def test_two_of_the_same_model(self):
        self.mini(name="mini1", serial="M1")
        self.mini(name="mini2", serial="M2")
        self.run_cli("--out", "0", code=2)
        self.assertIn("M1", self.err)
        self.assertIn("M2", self.err)
        # v1.2 took whichever came first
        self.run_cli("--pid", "0x2211", "--out", "0", code=2)
        self.assertEqual(self.sent("mini1") + self.sent("mini2"), [])
        self.run_cli("--serial", "M2", "--out", "0")
        self.assertEqual((len(self.sent("mini1")), len(self.sent("mini2"))), (0, 1))
        self.run_cli("--device", "sim:mini1", "--out", "0")
        self.assertEqual(len(self.sent("mini1")), 1)
        self.run_cli("--serial", "M3", "--status", code=1)

    def test_no_permission(self):
        self.d1421(access=0)
        self.assertEqual(self.run_json("--status", code=1)["error"]["code"], "access")


class Status(CliTest):

    def test_1421(self):
        self.d1421(status=LOCKED | OUT1 | PPS, fll=1, low2=1)
        s = self.run_json("--status")
        self.assertTrue(s["ok"])
        self.assertEqual(s["device"]["model"], "LBE-1421")
        self.assertEqual(s["status"], {"locked": True, "gps_lock": True, "pll_lock": True,
                                       "antenna_ok": True, "mode": "FLL", "raw": 0xA7})
        self.assertEqual(s["outputs"], [
            {"output": 1, "enabled": True, "frequency_hz": 10000000, "low_power": False,
             "pps": True},
            {"output": 2, "enabled": False, "frequency_hz": 25000000, "low_power": True}])
        out = self.run_cli("--status")
        for line in ("GPS Lock: Yes", "Antenna: OK", "Output(s) Enabled: OUT1 only",
                     "OUT2 Frequency: 25000000 Hz", "OUT2 Power Level: Low",
                     "1PPS on OUT1: Enabled", "Mode: FLL"):
            self.assertIn("  " + line + "\n", out)
        self.assertEqual(self.sent(), [])

    def test_1423_has_its_own_name(self):
        self.d1421(pid=0x226F)
        self.assertEqual(self.run_json("--status")["device"]["model"], "LBE-1423")

    def test_1420_outputs_are_unknown(self):
        self.d1420()
        s = self.run_json("--status")
        self.assertEqual(s["outputs"], [{"output": 1, "enabled": None,
                                         "frequency_hz": 10000000, "low_power": False}])
        self.assertIn("Output(s) Enabled: Not reported by this model",
                      self.run_cli("--status"))

    def test_check(self):
        self.d1421()
        self.run_cli("--check")
        for bits in (GPS | ANT, PLL | ANT, ANT):
            with self.subTest(bits=bits):
                with self.path("a.report", "wb") as f:
                    f.write(report_142x(bits, 10000000))
                self.assertFalse(self.run_json("--check", code=3)["status"]["locked"])
                self.run_cli("--status")

    def test_mini(self):
        self.mini(name="mini")
        s = self.run_json("--check")
        self.assertEqual(s["status"]["signal_loss_count"], 2)
        self.assertIsNone(s["status"]["antenna_ok"])
        self.assertEqual(s["outputs"], [{"output": 1, "enabled": True,
                                         "frequency_hz": 10000000, "drive_ma": 32}])

    def test_mini_unlocked(self):
        self.mini(name="mini", status=0x04 | 0x03, stream=nav_pvt(fix=0))
        s = self.run_json("--check", code=3)["status"]
        self.assertEqual((s["gps_lock"], s["pll_lock"]), (False, False))

    def test_mini_without_data_is_unknown(self):
        # v1.2 reported "PLL Lock: Yes" here
        self.mini(name="mini", stream=None)
        s = self.run_json("--check", code=3)["status"]
        self.assertEqual((s["locked"], s["gps_lock"], s["pll_lock"]), (False, None, None))
        self.assertIn("PLL Lock: Unknown", self.run_cli("--status"))

    def test_mini_fractional_frequency(self):
        self.mini(name="mini", report=report_mini(plan=mini_plan(97601, 1, 10, 6250, 5, 122)))
        self.assertFalse(self.run_json("--status")["outputs"][0]["frequency_exact"])
        self.run_cli("--backup", self.path("b.conf"), code=2)
        self.assertFalse(os.path.exists(self.path("b.conf")))

    def test_read_error(self):
        self.d1421(faults="fail_get")
        self.assertEqual(self.run_json("--status", code=1)["error"]["code"], "io")

    def test_wrong_report(self):
        self.device("a", 0x2444, b"\x00" + report_142x(LOCKED, 10000000)[:59])
        self.run_cli("--status", code=1)
        self.assertIn("unexpected settings report", self.err)

    def test_watch(self):
        self.d1421()
        out = self.run_cli("--watch", "1", "--count", "2")
        self.assertEqual(out.count("GPS locked  PLL locked  OUT1 10000000 Hz"), 2)
        lines = self.run_cli("--watch", "1", "--count", "2", "--json").splitlines()
        self.assertTrue(all(json.loads(l)["status"]["locked"] for l in lines))
        self.assertEqual(len(lines), 2)

    def test_watch_survives_unplugging(self):
        self.d1421(faults="fail_get")
        self.d1421(name="b", serial="G200")
        t = threading.Timer(1.5, lambda: os.remove(self.path("a.faults")))
        t.start()
        lines = [json.loads(l) for l in self.run_cli(
            "--serial", "G100", "--watch", "1", "--count", "4", "--json").splitlines()]
        t.join()
        self.assertEqual(lines[0]["error"]["code"], "io")
        self.assertTrue(lines[-1]["ok"])
        self.assertEqual({l["serial"] for l in lines}, {"G100"})


class Settings(CliTest):

    def test_1421_wire_format(self):
        self.d1421(status=LOCKED)
        u32 = lambda v: b"\0\0\0\0" + struct.pack("<I", v)
        cases = [(["--f1", "10M"], 0x06, u32(10000000)), (["--f1t", "11M"], 0x05, u32(11000000)),
                 (["--f2", "1.4G"], 0x0A, u32(1400000000)), (["--f2t", "1"], 0x09, u32(1)),
                 (["--pll", "1"], 0x0B, b"\1"), (["--pps", "1"], 0x0C, b"\1"),
                 (["--pwr1", "1"], 0x0D, b"\1"), (["--pwr2", "1"], 0x0E, b"\1"),
                 (["--out", "1"], 0x01, b"\3"), (["--out", "0"], 0x01, b"\0"),
                 (["--out1", "1"], 0x01, b"\2"), (["--out2", "1"], 0x01, b"\3"),
                 (["--out1", "0"], 0x01, b"\1")]
        for args, opcode, payload in cases:
            with self.subTest(args=args):
                self.assertIn(" - confirmed\n", self.run_cli(*args))
                self.assertEqual(self.sent()[-1], (opcode, payload.ljust(59, b"\0")))
        self.assertEqual(len(self.sent()), len(cases))

    def test_1420_wire_format(self):
        self.d1420()
        u32 = lambda v: struct.pack("<I", v)
        cases = [(["--f1", "1.6G"], 0x04, u32(1600000000)), (["--f1t", "10M"], 0x03, u32(10000000)),
                 (["--pwr1", "1"], 0x07, b"\1"), (["--pll", "1"], 0x0B, b"\1"),
                 (["--out", "1"], 0x01, b"\1"), (["--out1", "0"], 0x01, b"\0")]
        for args, opcode, payload in cases:
            with self.subTest(args=args):
                self.run_cli(*args)
                self.assertEqual(self.sent()[-1], (opcode, payload.ljust(59, b"\0")))
        self.assertIn("cannot confirm", self.run_cli("--out", "1"))

    def test_mini_wire_format(self):
        self.mini(name="mini", report=report_mini(plan=mini_plan(97600, 1, 10, 5250, 7, 732)))
        cases = [(["--f1", "10M"], 0x04, PLAN_10M), (["--drive", "24"], 0x03, b"\2"),
                 (["--pwr1", "1"], 0x03, b"\0"), (["--pwr1", "0"], 0x03, b"\3"),
                 (["--out", "0"], 0x01, b"\0"), (["--out", "1"], 0x01, b"\3")]
        for args, opcode, payload in cases:
            with self.subTest(args=args):
                self.assertIn(" - confirmed\n", self.run_cli(*args))
                self.assertEqual(self.sent("mini")[-1], (opcode, payload.ljust(59, b"\0")))
        for f in (450, 14074000, 25000000, 144200000, 810000000):
            self.run_cli("--f1", str(f))
            self.assertEqual(self.run_json("--status")["outputs"][0]["frequency_hz"], f)

    def test_order(self):
        """Outputs go off before and on after everything else."""
        self.d1421(status=LOCKED)
        self.run_cli("--out", "1", "--pwr1", "1", "--f1", "10M")
        self.assertEqual([c[0] for c in self.sent()], [0x06, 0x0D, 0x01])
        self.run_cli("--f1", "12M", "--out", "0")
        self.assertEqual([c[0] for c in self.sent()][3:], [0x01, 0x06])

    def test_json(self):
        self.d1421()
        r = self.run_json("--f1", "12M", "--pps", "1", "--status")
        self.assertEqual(r["changes"], [
            {"setting": "f1", "value": 12000000, "result": "confirmed"},
            {"setting": "pps", "value": 1, "result": "confirmed"}])
        self.assertEqual(r["outputs"][0]["frequency_hz"], 12000000)

    def test_dry_run(self):
        self.d1421()
        self.assertIn("dry run", self.run_cli("--dry-run", "--f1", "12M", "--out", "0", "--blink"))
        self.assertEqual(self.sent(), [])

    def test_device_ignores_the_setting(self):
        self.d1421(faults="ignore_set")
        r = self.run_json("--f1", "12M", "--out", "1", code=4)
        self.assertEqual(r["error"]["code"], "verify")
        self.assertEqual(r["changes"][0], {"setting": "f1", "value": 12000000,
                                           "result": "different", "reported": 10000000})
        self.assertEqual(r["changes"][1]["result"], "confirmed")
        self.assertIn("NOT CONFIRMED", self.run_cli("--f1", "12M", code=4))
        self.assertIn("not checked", self.run_cli("--f1", "12M", "--no-verify"))

    def test_crossed_output_bits_are_noticed(self):
        self.d1421(faults="swap_outputs")
        self.run_cli("--out1", "0", code=4)

    def test_write_error(self):
        self.d1421(faults="fail_set")
        r = self.run_json("--f1", "12M", code=1)
        self.assertEqual((r["error"]["code"], r["changes"]), ("io", []))

    def test_blink(self):
        self.d1421()
        self.run_cli("--blink")
        self.assertEqual([c[0] for c in self.sent()], [0x02])


class Files(CliTest):

    def write(self, name, text):
        with self.path(name, "w") as f:
            f.write(text)
        return self.path(name)

    def test_round_trip(self):
        for make, change in ((self.d1421, ["--f1", "1M", "--f2", "2M", "--out1", "1", "--pps", "1",
                                           "--pll", "1", "--pwr1", "1", "--pwr2", "0"]),
                             (self.mini, ["--f1", "1M", "--out", "0", "--drive", "8"])):
            with self.subTest(change=change):
                name = "mini" if make == self.mini else "a"
                kw = {} if make == self.mini else {"status": LOCKED | OUT2, "low2": 1}
                make(name=name, **kw)
                with self.path(name + ".report", "rb") as f:
                    before = f.read()
                backup = self.path(name + ".conf")
                self.run_cli("--backup", backup, *change)
                with self.path(name + ".report", "rb") as f:
                    self.assertNotEqual(f.read(), before)
                self.run_cli("--restore", backup)
                with self.path(name + ".report", "rb") as f:
                    self.assertEqual(f.read(), before)
                self.assertFalse(os.path.exists(backup + ".tmp"))
                os.remove(self.path("devices"))

    def test_other_clock(self):
        self.d1421(serial="G1")
        conf = self.path("c.conf")
        self.run_cli("--backup", conf)
        os.remove(self.path("devices"))
        self.d1421(serial="G2")
        self.run_cli("--restore", conf, code=2)
        self.assertIn("--force", self.err)
        self.assertEqual(self.sent(), [])
        self.run_cli("--restore", conf, "--force")
        os.remove(self.path("devices"))
        self.d1420(serial="G1")
        self.run_cli("--restore", conf, "--force", code=2)

    def test_preset(self):
        self.d1421()
        p = self.write("p.conf", "# shack\nf1 = 10.5 MHz  # LO\n\n  pwr1=1\n")
        self.run_cli("--restore", p)
        self.assertEqual([c[0] for c in self.sent()], [0x06, 0x0D])

    def test_bad_files(self):
        self.d1421()
        for text in ("", "# nothing\n", "f1\n", "f1 = \n", "f1 = 10M\nfrequency = 3\n",
                     "f1 = 10M\nf1 = 11M\n", "f1 = 10M\nout = on\n", "f1 = " + "0" * 400 + "\n"):
            with self.subTest(text=text[:40]):
                self.run_cli("--restore", self.write("bad.conf", text), code=2)
                self.assertIn("bad.conf", self.err)
        self.run_cli("--restore", self.path("missing"), code=1)
        self.run_cli("--backup", self.path("no/such/dir"), "--f1", "12M", code=1)
        self.assertEqual(self.sent(), [])


class Doctor(CliTest):

    def results(self, r):
        return {c["check"]: c["result"] for c in r["devices"][0]["checks"]}

    def test_doctor(self):
        self.assertFalse(self.run_json("--doctor", code=1)["ok"])
        self.run_cli("--doctor", code=1)
        self.d1421()
        r = self.run_json("--doctor")
        self.assertEqual({k: v for k, v in self.results(r).items() if k != "gps port"},
                         dict.fromkeys(("access", "settings", "antenna", "gps", "pll"), "ok"))
        self.assertIn("PASSED: 0 failed", self.run_cli("--doctor"))
        self.assertEqual(self.sent(), [])

    def test_problems(self):
        self.d1421(status=PLL)
        r = self.results(self.run_json("--doctor", code=1))
        self.assertEqual((r["antenna"], r["gps"], r["pll"]), ("fail", "fail", "ok"))
        os.remove(self.path("devices"))
        self.d1421(access=0)
        self.assertEqual(self.results(self.run_json("--doctor", code=1)), {"access": "fail"})


class Monitor(CliTest):

    def test_mini(self):
        # 70 satellites: more than fitted into v1.2's 512-byte limit
        self.mini(name="mini", stream=nav_sat(70) + nav_pvt())
        lines = [json.loads(l) for l in
                 self.run_cli("--monitor", "--json", "--count", "2").splitlines()]
        self.assertEqual(len(lines), 2)
        m = lines[0]
        self.assertEqual((m["utc"], m["fix"], m["satellites_used"]),
                         ("2026-12-24T10:11:12Z", "3D", 9))
        self.assertEqual((m["latitude"], m["longitude"], m["altitude_msl_m"]), (47.205, 8.51, 432.1))
        self.assertEqual(len(m["satellites"]), 64)
        self.assertEqual(sum(s["used"] for s in m["satellites"]), 9)
        self.assertNotIn("47.205", self.run_cli("--monitor", "--json", "--count", "1", "--no-position"))
        self.assertNotIn("47.205", self.run_cli("--monitor", "--count", "1", "--no-position"))
        self.assertIn("47.205", self.run_cli("--monitor", "--count", "1"))

    def test_mini_without_data(self):
        self.mini(name="mini", stream=None)
        self.assertEqual(self.run_json("--monitor", code=1)["error"]["code"], "timeout")

    def test_gps_info(self):
        text = lambda s, n: s.encode().ljust(n, b"\0")
        self.mini(name="mini", stream=ubx(0x0A, 0x04, text("ROM CORE 3.01", 30) + text("00080000", 10) +
                                          text("PROTVER=18.00", 30) + text("GPS;GLO", 30)))
        r = self.run_json("--gps-info")["gps_module"]
        self.assertEqual(r, {"software": "ROM CORE 3.01", "hardware": "00080000",
                             "extensions": ["PROTVER=18.00", "GPS;GLO"]})
        os.remove(self.path("devices"))
        self.d1421()
        self.assertEqual(self.run_json("--gps-info", code=2)["error"]["code"], "unsupported")

    @unittest.skipIf(os.name == "nt", "needs a pseudo terminal")
    def test_nmea_over_serial_port(self):
        import pty
        import tty
        master, slave = pty.openpty()
        tty.setraw(slave)
        port = os.ttyname(slave)
        stop = threading.Event()

        def nmea(body):
            ck = 0
            for c in body.encode():
                ck ^= c
            return b"$%s*%02X\r\n" % (body.encode(), ck)

        def feed():
            sec = 0
            while not stop.wait(0.05):
                sec += 1
                os.write(master, nmea("GPRMC,1011%02d.00,A,4712.3000,N,00830.6000,E,0,,241226,,,A" % sec) +
                         nmea("GPGGA,1011%02d.00,4712.3000,N,00830.6000,E,1,07,1.1,432.1,M,47,M,," % sec) +
                         nmea("GPGSA,A,3,05,,,,,,,,,,,,2.0,1.1,1.6") +
                         nmea("GPGSV,1,1,01,05,45,120,42") + b"$GPGGA,broken*00\r\n")

        for make in (self.d1421, self.d1420):
            with self.subTest(make=make.__name__):
                make()
                stop.clear()
                t = threading.Thread(target=feed)
                t.start()
                try:
                    out = self.run_cli("--monitor", "--port", port, "--count", "2", "--json")
                    m = json.loads(out.splitlines()[1])
                    self.assertEqual((m["fix"], m["satellites_used"], m["latitude"]), ("3D", 7, 47.205))
                    self.assertEqual(m["satellites"], [{"system": "GPS", "id": 5, "cno_dbhz": 42,
                                                        "elevation": 45, "azimuth": 120, "used": True}])
                    self.assertIsNone(m["pps"])  # a pseudo terminal has no DCD line
                    self.assertIn("GPS Monitor", self.run_cli("--monitor", "--port", port, "--count", "1"))
                finally:
                    stop.set()
                    t.join()
                os.remove(self.path("devices"))

        self.d1421()
        closer = threading.Timer(1, lambda: (os.close(slave), os.close(master)))
        closer.start()
        r = self.run_json("--monitor", "--port", port, code=1)
        closer.join()
        self.assertEqual(r["error"]["code"], "io")  # unplugged, not a frozen display

    def test_port_missing(self):
        self.d1421()
        self.run_cli("--monitor", "--port", "/dev/does-not-exist", code=1)


if __name__ == "__main__":
    if not os.path.exists(PROGRAM):
        sys.exit("lbe-142x-sim not found: set LBE_SIM_PROGRAM or run ctest")
    unittest.main()
