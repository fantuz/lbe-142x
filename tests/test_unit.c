/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 lbe-142x contributors
 */
#include "lbe_common.h"
#include "gnss_view.h"
#include "lbe_error.h"
#include "lbe_json.h"
#include "lbe_platform.h"
#include "lbe_serial.h"
#include "lbe_settings.h"
#include "lbe_windows.h"
#include "nmea.h"
#include "si5328.h"
#ifdef __linux__
#include "lbe_linux.h"
#include <stdlib.h>
#include <unistd.h>
#endif

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond) do { if (!(cond)) { failures++; \
	printf("%s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void check_frequency(const char *text, int ok, uint32_t want) {
	uint32_t hz = 0;
	int rc = lbe_parse_frequency(text, &hz);
	if ((rc == LBE_OK) != ok || (ok && hz != want)) {
		failures++;
		printf("lbe_parse_frequency(\"%s\"): %d, %u Hz\n", text, rc, hz);
	}
}

static void test_parse_frequency(void) {
	check_frequency("10000000", 1, 10000000);
	check_frequency("10e6", 1, 10000000);        /* v1.2: 10 Hz */
	check_frequency("10M", 1, 10000000);         /* v1.2: 10 Hz */
	check_frequency("10.5MHz", 1, 10500000);
	check_frequency("10.5 MHz", 1, 10500000);
	check_frequency("440k", 1, 440000);
	check_frequency("1.4g", 1, 1400000000);
	check_frequency("1.40E9", 1, 1400000000);
	check_frequency("1", 1, 1);
	check_frequency("0", 1, 0);
	check_frequency("100Hz", 1, 100);
	check_frequency("4294967295", 1, 4294967295u);
	check_frequency("4294967296", 0, 0);
	check_frequency("14.0740001M", 0, 0);        /* not a whole Hz */
	check_frequency("10e99", 0, 0);
	check_frequency("0e99", 1, 0);
	check_frequency("99999999999999999999999", 0, 0);
	check_frequency("-5", 0, 0);
	check_frequency("0x10", 0, 0);
	check_frequency("10,5M", 0, 0);
	check_frequency("10 000 000", 0, 0);
	check_frequency("10MM", 0, 0);
	check_frequency("1.2.3", 0, 0);
	check_frequency("10e", 0, 0);
	check_frequency("10e-3", 0, 0);
	check_frequency(".", 0, 0);
	check_frequency("M", 0, 0);
	check_frequency("", 0, 0);
}

static int valid_plan(uint32_t f, const struct si5328_plan *p) {
	int exact;
	uint64_t fosc = si5328_fosc(p);
	return si5328_fout(p, &exact) == f && exact &&
	       p->fin >= SI5328_F3_MIN && p->fin <= SI5328_FIN_MAX &&
	       p->n3 >= 1 && p->n3 <= 1u << 19 &&
	       p->fin >= (uint64_t)p->n3 * SI5328_F3_MIN &&
	       p->fin <= (uint64_t)p->n3 * SI5328_F3_MAX &&
	       p->n2_hs >= 4 && p->n2_hs <= 11 && p->n1_hs >= 4 && p->n1_hs <= 11 &&
	       p->n2_ls >= 2 && p->n2_ls <= 1u << 20 && p->n2_ls % 2 == 0 &&
	       (p->nc1_ls == 1 || (p->nc1_ls <= 1u << 20 && p->nc1_ls % 2 == 0)) &&
	       fosc >= SI5328_FOSC_MIN && fosc <= 6500000000ULL &&
	       (p->fin == SI5328_FIN_DEFAULT || fosc <= SI5328_FOSC_MAX);
}

static void test_si5328(void) {
	/* Plans v1.2 sent for frequencies it could handle: unchanged. */
	static const struct { uint32_t f, n2_hs, n2_ls, n1_hs, nc1_ls; } same[] = {
		{ 10000000, 10, 6250, 5, 122 }, { 1000000, 10, 5250, 7, 732 },
		{ 12288000, 10, 6144, 4, 122 }, { 60000, 10, 5130, 9, 9272 },
	};
	/* Usual references and band edges. v1.2 planned oscillators of 7.8 to
	 * 395 GHz for most of them; the chip stops around 6 GHz. */
	static const uint32_t common[] = {
		450, 1000, 32768, 60000, 77500, 100000, 1000003, 5000000, 7074000,
		10000000, 12000000, 13000000, 14074000, 15360000, 16000000, 19200000,
		20000000, 24000000, 24576000, 25000000, 26000000, 27000000, 28800000,
		30720000, 38400000, 40000000, 48000000, 50000000, 52000000, 61440000,
		100000000, 116640000, 122880000, 125000000, 144200000, 156250000,
		432100000, 500000000, 803999993, 810000000,
	};
	struct si5328_plan p;
	for (size_t i = 0; i < sizeof same / sizeof same[0]; i++) {
		CHECK(si5328_solve(same[i].f, &p) == 0);
		CHECK(p.fin == SI5328_FIN_DEFAULT && p.n3 == 1);
		CHECK(p.n2_hs == same[i].n2_hs && p.n2_ls == same[i].n2_ls);
		CHECK(p.n1_hs == same[i].n1_hs && p.nc1_ls == same[i].nc1_ls);
	}
	for (size_t i = 0; i < sizeof common / sizeof common[0]; i++) {
		if (si5328_solve(common[i], &p) < 0 || !valid_plan(common[i], &p)) {
			failures++;
			printf("si5328: no valid plan for %u Hz\n", common[i]);
		}
	}
	/* Any plan that is returned has to be valid. */
	uint32_t f = 12345, solved = 0;
	for (int i = 0; i < 4000; i++) {
		f = f * 1103515245u + 12345u;
		uint32_t hz = LBE_MINI_MIN_FREQ + (f >> 2) % (LBE_MINI_MAX_FREQ - LBE_MINI_MIN_FREQ);
		if (i % 3 == 0) hz -= hz % 1000;
		if (hz < LBE_MINI_MIN_FREQ || si5328_solve(hz, &p) < 0) continue;
		solved++;
		if (!valid_plan(hz, &p)) {
			failures++;
			printf("si5328: invalid plan for %u Hz\n", hz);
		}
	}
	CHECK(solved > 3000);

	CHECK(si5328_solve(0, &p) < 0);
	CHECK(si5328_solve(14074001, &p) < 0);
	CHECK(si5328_nearest(14074001, 1000) == 14074000);
	CHECK(si5328_nearest(10000000, 0) == 10000000);
}

static void feed(struct nmea_state *s, struct gnss_pvt *p, struct gnss_svinfo *sv,
                 const char *body) {
	uint8_t ck = 0;
	char line[128];
	for (const char *c = body; *c; c++) ck ^= (uint8_t)*c;
	snprintf(line, sizeof line, "$%s*%02X", body, ck);
	nmea_feed(s, line, p, sv);
}

static int used(const struct gnss_svinfo *sv, uint8_t gnss_id, uint8_t svid) {
	for (int i = 0; i < sv->num_ch; i++)
		if (sv->sats[i].gnss_id == gnss_id && sv->sats[i].svid == svid)
			return sv->sats[i].used;
	return -1;
}

static void test_nmea(void) {
	struct nmea_state s;
	struct gnss_pvt p;
	struct gnss_svinfo sv;
	memset(&p, 0, sizeof p);
	memset(&sv, 0, sizeof sv);
	nmea_state_init(&s);

	/* The order of a u-blox receiver: GSA before the GSV it refers to. */
	feed(&s, &p, &sv, "GNRMC,101112.00,A,4712.3000,N,00830.6000,W,0.0,,241226,,,A");
	feed(&s, &p, &sv, "GNGGA,101112.00,4712.3000,N,00830.6000,W,1,07,1.1,432.1,M,47.0,M,,");
	CHECK(p.fix_type == 3);
	feed(&s, &p, &sv, "GNGSA,A,2,05,12,33,,,,,,,,,,2.0,1.1,1.6");
	feed(&s, &p, &sv, "GNGSA,A,2,71,,,,,,,,,,,,2.0,1.1,1.6");
	feed(&s, &p, &sv, "GPGSV,1,1,04,05,45,120,42,12,30,200,38,13,10,300,,33,31,210,35");
	feed(&s, &p, &sv, "GLGSV,1,1,02,71,50,090,40,72,20,010,22");
	CHECK(p.year == 2026 && p.month == 12 && p.day == 24);
	CHECK(p.hour == 10 && p.min == 11 && p.sec == 12);
	CHECK(p.has_pos && p.lat_1e7 == 472050000 && p.lon_1e7 == -85100000);
	CHECK(p.hmsl_mm == 432100 && p.num_sv == 7);
	CHECK(p.fix_type == 2);  /* from GSA; GGA only says "fix" */
	CHECK(sv.num_ch == 6);
	CHECK(used(&sv, 0, 5) == 1 && used(&sv, 0, 12) == 1 && used(&sv, 0, 13) == 0);
	CHECK(used(&sv, 1, 33) == 1);                             /* SBAS */
	CHECK(used(&sv, 6, 71) == 1 && used(&sv, 6, 72) == 0);    /* GLONASS */

	/* With NMEA 4.1 system IDs, an empty GSA clears that system only. */
	feed(&s, &p, &sv, "GNGSA,A,3,,,,,,,,,,,,,2.0,1.1,1.6,2");
	CHECK(used(&sv, 6, 71) == 0 && used(&sv, 0, 5) == 1);
	CHECK(p.fix_type == 3);

	/* A lost fix must not keep showing the old position. */
	feed(&s, &p, &sv, "GNRMC,101113.00,V,,,,,,,241226,,,N");
	CHECK(!p.has_pos && p.fix_type == 0 && p.sec == 13);
	feed(&s, &p, &sv, "GNGGA,101113.00,,,,,0,00,99.9,,,,,,");
	CHECK(!p.has_pos && p.fix_type == 0);

	/* Broken input is ignored. */
	struct gnss_pvt before = p;
	nmea_feed(&s, "$GNGGA,101114.00,4712.3000,N,00830.6000,E,1,07*00", &p, &sv);
	nmea_feed(&s, "$", &p, &sv);
	nmea_feed(&s, "$GPGSV,9,9*", &p, &sv);
	nmea_feed(&s, "garbage", &p, &sv);
	CHECK(memcmp(&before, &p, sizeof p) == 0);
}

static void test_json(void) {
	char buf[256] = {0};
	FILE *f = tmpfile();
	CHECK(f != NULL);
	if (!f) return;
	struct lbe_json j;
	json_init(&j, f);
	json_obj(&j, NULL);
	json_str(&j, "s", "a\"b\\c\n");
	json_str(&j, "empty", "");
	json_arr(&j, "a");
	json_int(&j, NULL, -1);
	json_obj(&j, NULL);
	json_obj_end(&j);
	json_tri(&j, NULL, LBE_UNKNOWN);
	json_arr_end(&j);
	json_fixed(&j, "lat", -5000001, 7);
	json_tri(&j, "t", 1);
	json_obj_end(&j);
	json_end_line(&j);
	rewind(f);
	CHECK(fgets(buf, sizeof buf, f) != NULL);
	fclose(f);
	CHECK(strcmp(buf, "{\"s\": \"a\\\"b\\\\c\\u000a\", \"empty\": null, "
	                  "\"a\": [-1, {}, null], \"lat\": -0.5000001, \"t\": true}\n") == 0);
}

/* What Windows calls a clock, its serial port, and other devices. */
static void test_windows_ids(void) {
	static const struct { const char *id, *serial; enum lbe_port_match want; } cases[] = {
		{ "USB\\VID_1DD2&PID_2444\\G111", "G111", LBE_PORT_SURE },
		{ "usb\\vid_1dd2&pid_2444\\g111", "G111", LBE_PORT_SURE },
		{ "USB\\VID_1DD2&PID_2444\\G112", "G111", LBE_PORT_OTHER },
		{ "USB\\VID_1DD2&PID_2444\\G1112", "G111", LBE_PORT_OTHER },
		{ "USB\\VID_1DD2&PID_2444\\G111", "", LBE_PORT_LIKELY },
		/* An interface, and a clock without a serial number of its own. */
		{ "USB\\VID_1DD2&PID_2444&MI_01\\7&1A2B3C&0&0001", "G111", LBE_PORT_LIKELY },
		{ "USB\\VID_1DD2&PID_2444\\5&2F8E1&0&3", "G111", LBE_PORT_LIKELY },
		{ "USB\\VID_1DD2&PID_2211\\G111", "G111", LBE_PORT_OTHER },
		{ "USB\\VID_0403&PID_6001\\G111", "G111", LBE_PORT_OTHER },
		{ "FTDIBUS\\VID_0403+PID_6001+A1\\0000", "A1", LBE_PORT_OTHER },
		{ "ACPI\\PNP0501\\1", "G111", LBE_PORT_OTHER },
		{ "", "G111", LBE_PORT_OTHER },
	};
	for (size_t i = 0; i < sizeof cases / sizeof *cases; i++)
		CHECK(lbe_windows_match_id(cases[i].id, VID_LBE, PID_LBE_1421,
		                           cases[i].serial) == cases[i].want);
}

#ifdef __linux__
/* A copy of what sysfs shows for two clocks and a mouse. */
static void test_linux_scan(void) {
	static const uint16_t pids[] = { PID_LBE_1421, PID_LBE_MINI, 0 };
	char root[] = "/tmp/lbe-sysfs-XXXXXX";
	char cmd[2048], out[128];
	if (!mkdtemp(root)) { failures++; return; }
	snprintf(cmd, sizeof cmd,
	         "set -e; cd %s; mkdir -p dev class/hidraw class/tty\n"
	         "mk() { mkdir -p usb/$1/if0/hid/hidraw/$2; ln -s ../../usb/$1/if0/hid/hidraw/$2 class/hidraw/$2\n"
	         "ln -s ../../../hid usb/$1/if0/hid/hidraw/$2/device; echo $5 > usb/$1/bcdDevice; touch dev/$2\n"
	         "echo 1dd2 > usb/$1/idVendor; echo $3 > usb/$1/idProduct; echo $4 > usb/$1/serial\n"
	         "printf 'DRIVER=hid-generic\\nHID_ID=0003:0000%%s:0000%%s\\nHID_NAME=Leo Bodnar\\nHID_UNIQ=%%s\\n' $6 $3 $4 > usb/$1/if0/hid/uevent; }\n"
	         "mk 1-1 hidraw10 2444 G111 0109 1DD2; mk 1-2 hidraw2 2211 M222 0117 1DD2; mk 1-3 hidraw3 2444 X 0100 046D\n"
	         "mkdir -p usb/1-1/if1/tty/ttyACM3 usb/1-4/if1/tty/ttyACM0; echo 2341 > usb/1-4/idVendor; echo 0043 > usb/1-4/idProduct\n"
	         "for t in 1-1/if1/tty/ttyACM3 1-4/if1/tty/ttyACM0; do ln -s ../../usb/$t class/tty/$(basename $t); ln -s ../../../if1 usb/$t/device; done\n",
	         root);
	CHECK(system(cmd) == 0);

	char dev[64], want[128];
	snprintf(dev, sizeof dev, "%s/dev", root);
	struct lbe_usb_info found[LBE_MAX_DEVICES];
	CHECK(lbe_linux_scan(root, dev, VID_LBE, pids, found, LBE_MAX_DEVICES) == 2);
	CHECK(found[0].pid == PID_LBE_MINI && strcmp(found[0].serial, "M222") == 0);
	CHECK(found[1].pid == PID_LBE_1421 && strcmp(found[1].serial, "G111") == 0);
	CHECK(found[1].bcd_device == 0x0109 && found[1].accessible);
	CHECK(strcmp(found[1].product, "Leo Bodnar") == 0);
	snprintf(want, sizeof want, "%s/hidraw10", dev);
	CHECK(strcmp(found[1].path, want) == 0);
	CHECK(lbe_linux_scan("/nonexistent", dev, VID_LBE, pids, found, 8) == 0);

	CHECK(lbe_linux_find_tty(root, dev, VID_LBE, PID_LBE_1421, "G111", out, sizeof out) == 0);
	snprintf(want, sizeof want, "%s/ttyACM3", dev);
	CHECK(strcmp(out, want) == 0);
	CHECK(lbe_linux_find_tty(root, dev, VID_LBE, PID_LBE_1421, "other", out, sizeof out) < 0);
	CHECK(lbe_linux_find_tty(root, dev, VID_LBE, PID_LBE_MINI, "M222", out, sizeof out) < 0);

	snprintf(cmd, sizeof cmd, "rm -rf %s", root);
	CHECK(system(cmd) == 0);
}
#endif

#ifdef __linux__
static int json_has(const struct gnss_pps *pps, const char *want) {
	static const struct gnss_pvt pvt;
	static const struct gnss_svinfo sv;
	char buf[512] = "";
	FILE *f = tmpfile();
	if (!f) return 0;
	fflush(stdout);
	int keep = dup(1);
	dup2(fileno(f), 1);
	gnss_json(&pvt, &sv, pps, 0);
	fflush(stdout);
	dup2(keep, 1);
	close(keep);
	rewind(f);
	if (!fgets(buf, sizeof buf, f)) buf[0] = '\0';
	fclose(f);
	return strstr(buf, want) != NULL;
}

static void test_pps_json(void) {
	struct gnss_pps none = {0};
	struct gnss_pps some = { 12, 11, 1000, 998, 1003, 640 };
	CHECK(json_has(NULL, "\"pps\": null, "));
	CHECK(json_has(&none, "\"pps\": {\"edges\": 0, \"intervals\": 0, "
	                      "\"interval_avg_ms\": null, "));
	CHECK(json_has(&some, "\"pps\": {\"edges\": 12, \"intervals\": 11, "
	                      "\"interval_avg_ms\": 1000, \"interval_min_ms\": 998, "
	                      "\"interval_max_ms\": 1003, \"nmea_to_edge_ms\": 640}, "));
}
#endif

/* On any system: a clock that is not there has no port, and that is said at once. */
static void test_no_port(void) {
	struct lbe_usb_info info = { .pid = PID_LBE_1421, .serial = "not there" };
	char out[64] = "";
	uint32_t start = lbe_millis();
	CHECK(lbe_serial_find(&info, out, sizeof out) == LBE_E_NOT_FOUND);
	CHECK(out[0] == '\0' && lbe_millis() - start < 1000);
}

int main(void) {
	test_windows_ids();
	test_no_port();
#ifdef __linux__
	test_pps_json();
#endif
	test_parse_frequency();
	test_si5328();
	test_nmea();
	test_json();
#ifdef __linux__
	test_linux_scan();
#endif
	printf("%s\n", failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
