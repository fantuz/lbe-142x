# LBE-142x GPS Locked Clock Source Configuration Tool

Command line tool for Leo Bodnar GPS-disciplined clocks, on Windows and GNU/Linux.
It sets frequencies and outputs, checks the lock, and shows live GPS data.

| Model    | USB ID      | Outputs | Range of this tool | GPS data for `--monitor` |
|----------|-------------|---------|--------------------|--------------------------|
| LBE-1420 | `1dd2:2443` | 1       | 1 Hz to 1600 MHz   | NMEA, USB serial port    |
| LBE-1421 | `1dd2:2444` | 2       | 1 Hz to 1400 MHz   | NMEA, USB serial port    |
| LBE-1423 | `1dd2:226f` | 2       | 1 Hz to 1400 MHz   | NMEA, USB serial port    |
| LBE-Mini | `1dd2:2211` | 1       | 450 Hz to 810 MHz  | UBX, HID                 |

The [data sheet of the LBE-1420](https://leobodnar.com/files/datasheets/LBE-1420-Datasheet-v1.1.pdf)
specifies it up to 1400 MHz. The older dual-output clock LBE-1418 (`1dd2:2210`) is
not supported, use [lbgpsdo](https://github.com/fantuz/lbgpsdo) for it.

This is a fork of [bvernoux/lbe-142x](https://github.com/bvernoux/lbe-142x), where
the tool and its protocol support come from. Version 1.3 adds the changes listed in
the [release notes](docs/releases/v1.3.0.md).

> **Test status:** version 1.2 was tested on real devices by its authors. The changes
> in 1.3 have been tested against [simulated clocks](#tests) only. Every setting is
> read back after it was sent, so a clock that behaves differently is noticed.
> [docs/protocol.md](docs/protocol.md#not-confirmed) lists what is not confirmed.

## Quick start

```
$ lbe-142x --list
LBE-1421  serial G12345       firmware 1.09   /dev/hidraw0

$ lbe-142x --f1 10M --out1 1
Connected to LBE-1421  serial G12345       firmware 1.09   /dev/hidraw0
  Setting OUT1 frequency and saving to flash: 10000000 Hz - confirmed
  Set OUT1 to enabled - confirmed

$ lbe-142x --check && echo "locked"
```

If a clock is not found or cannot be opened, run `lbe-142x --doctor`.

## Installation

**Debian, Ubuntu, Raspberry Pi OS (64 bit):** install the `.deb` package. It includes
the udev rule for access without root. Replug the clock afterwards.

```
sudo apt install ./lbe-142x_1.3.0_amd64.deb
```

**Other GNU/Linux:** unpack the `.tar.gz` or [build from source](#building), then
install the [udev rule](#gnulinux-permissions).

**Windows:** unpack the `.zip` and keep `libusb-1.0.dll` next to `lbe-142x.exe`.

Packages are attached to the [releases](https://github.com/fantuz/lbe-142x/releases)
and, for every change, to the runs under
[Actions](https://github.com/fantuz/lbe-142x/actions).

## Usage

`lbe-142x --help` lists the options. With one clock attached it shows only those the
model supports.

### Settings

| Option                  | Setting                                       | Models         |
|-------------------------|-----------------------------------------------|----------------|
| `--f1 <freq>`           | OUT1 frequency, saved to flash                | all            |
| `--f1t <freq>`          | OUT1 frequency until power-off                | not Mini       |
| `--f2`, `--f2t <freq>`  | the same for OUT2                             | 1421, 1423     |
| `--out <0\|1>`          | all outputs off or on                         | all            |
| `--out1`, `--out2 <0\|1>` | one output off or on                        | 1421, 1423     |
| `--pwr1 <0\|1>`         | OUT1 power: normal (0) or low (1)             | all            |
| `--pwr2 <0\|1>`         | OUT2 power                                    | 1421, 1423     |
| `--drive <8\|16\|24\|32>` | OUT1 drive strength in mA                   | Mini           |
| `--pps <0\|1>`          | 1PPS on OUT1                                  | 1421, 1423     |
| `--pll <0\|1>`          | PLL (0) or FLL (1) mode                       | not Mini       |

On the Mini, `--pwr1` selects the lowest (8 mA) or highest (32 mA) drive strength.

Frequencies are whole Hz and can be written as `10000000`, `10M`, `10.5MHz` or
`10e6`. The Mini cannot generate every frequency above 10 MHz exactly; the tool then
names the nearest one it can.

How a change is made:

1. All options are checked against the model first. If one is wrong, nothing is sent.
2. Outputs that go off are switched first, outputs that go on last.
3. The settings are read back and compared. The LBE-1420 does not report whether its
   output is on, which the tool then says.

`--dry-run` stops after step 1. `--no-verify` skips step 3.

### Backup, restore and presets

```
lbe-142x --backup before.conf --f1 27M     # saves the old settings, then changes them
lbe-142x --restore before.conf
```

The file has one setting per line, named like the options:

```
model = LBE-1421
serial = G12345
firmware = 1.09
f1 = 10000000
out1 = 1
pwr1 = 0
```

A preset is the same file with only the lines you want; leave out `model` and
`serial` to use it on any clock. A backup is refused on another model, and on another
clock unless you add `--force`.

- `--restore` saves the frequencies to flash. A temporary frequency that was active
  during the backup becomes the saved one.
- The LBE-1420 does not report its output state, so its backup does not contain it.
- For the Mini the frequency is saved, not the dividers of the clock chip.

### Several clocks

Choose one with `--serial`, or `--device` with the path from `--list` for clocks
without a serial number. `--pid 0x2211` selects by model. If more than one clock
matches, the tool lists them and does nothing.

### Status and monitoring

`--status` shows the state and the settings:

```
Device Status (0x67):
  GPS Lock: Yes
  PLL Lock: Yes
  Antenna: OK
  Output(s) Enabled: Yes
  OUT1 Frequency: 10000000 Hz
  OUT1 Power Level: Normal
  OUT2 Frequency: 25000000 Hz
  OUT2 Power Level: Normal
  1PPS on OUT1: Disabled
  Mode: PLL
```

The Mini shows its drive strength and signal loss count instead of the power level,
and no antenna state or mode. Reading its lock takes up to 3 seconds.

- `--check` does the same and exits with 3 unless both GPS and PLL are locked.
- `--watch 60` prints one line every 60 seconds. It reports a clock that was unplugged
  and continues when it is back.
- `--doctor` checks access, settings, antenna and lock of every clock, without
  changing anything. It exits with 1 if a check failed.

`--monitor` shows live GPS data: UTC, position, altitude, fix, and a signal bar for
each satellite. Press Ctrl-C to exit. On the LBE-1421 and 1423 it adds the
sub-second time and the interval statistics of the 1PPS signal, which arrives on the
DCD line of the serial port. Their precision is limited by the system clock
(1 ms on GNU/Linux, about 15 ms on Windows) and the 20 ms polling interval, so they
are no substitute for a real timing measurement. With `--json` they are in `pps`, which
is `null` if the port has no DCD line, as on the Mini.

- `--count <n>` stops `--watch` or `--monitor` after n updates.
- `--no-position` leaves out the position, for screenshots and logs.
- `--port` names the serial port if it is not found (`COM12`, `/dev/ttyACM0`). The tool
  looks for the port with the USB ID and serial number of the clock, and opens no other.
- `--gps-info` prints the version of the u-blox receiver (Mini only).

### Scripts

`--json` prints one JSON object per line. Values the clock does not report are `null`.

```
$ lbe-142x --status --json | jq .status
{
  "locked": true,
  "gps_lock": true,
  "pll_lock": true,
  "antenna_ok": true,
  "mode": "PLL",
  "raw": 103
}
```

Errors look like `{"ok": false, "error": {"code": "not_found", "message": "..."}}`.

| Exit code | Meaning                                                             |
|-----------|---------------------------------------------------------------------|
| 0         | ok                                                                  |
| 1         | no clock, no access, USB or file error, `--doctor` found a problem  |
| 2         | invalid option or value, not supported by the model, several clocks |
| 3         | `--check`: not locked                                               |
| 4         | the clock reports other settings than those that were sent          |

With exit code 1 after a change, some settings may have been sent. The output lists
them; check with `--status`.

[python/read_nmea.py](python/read_nmea.py) is a small example that reads the serial
port directly.

## GNU/Linux permissions

The `.deb` package does this for you. Otherwise:

```
sudo cp contrib/70-lbe-142x.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
```

Then replug the clock. The rule gives access to the user logged in at the computer.
For remote logins, join the groups and log in again:

```
sudo usermod -aG plugdev,dialout $(whoami)
```

`plugdev` is for the settings, `dialout` for the serial port that `--monitor` uses.

## Building

You need CMake 3.15 or later and a C compiler. Python 3 is used for the tests.

**GNU/Linux** (GCC or Clang, no further libraries):

```
git clone https://github.com/fantuz/lbe-142x.git
cd lbe-142x
cmake -B build
cmake --build build
sudo cmake --install build
```

**Windows, Visual Studio** (CMake 3.18 or later). libusb is downloaded and its checksum
verified. The program needs no Visual C++ runtime; `-DLBE_MSVC_STATIC_CRT=OFF` links
the DLL runtime instead.

```
cmake -B build -A x64
cmake --build build --config Release
```

**Windows, MinGW-w64** (UCRT64 shell of MSYS2, with
`mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,libusb}`; MSYS2 no longer has libusb for its
MINGW64 shell):

```
cmake -B build -G Ninja
cmake --build build
```

Warnings are errors in all builds. `cpack` in the build directory makes the packages.
macOS is not supported.

### Tests

```
ctest --test-dir build -j8 --output-on-failure      # add -C Release for Visual Studio
```

They need no clock. The complete command line runs against simulated clocks, which
follow [docs/protocol.md](docs/protocol.md) and can also ignore commands or fail. This
finds mistakes in the tool, but not in our knowledge of the protocol, and it does not
cover the USB drivers.

## Contributing

Reports from real devices are the most useful contribution right now, see the
[open issues](https://github.com/fantuz/lbe-142x/issues). `lbe-142x --doctor` shows
what to include; leave out the serial number if you prefer.

## License

MIT License, see [LICENSE](LICENSE). The Windows download contains libusb, see
[THIRD-PARTY.md](THIRD-PARTY.md).

## Acknowledgments

- Benjamin Vernoux for [lbe-142x](https://github.com/bvernoux/lbe-142x), and its contributors
- Leo Bodnar Electronics for the devices and documentation / protocol
- Simon Unsworth (https://github.com/simontheu/lbe-1420) for the initial implementation reference
- Mario Haustein for [lbgpsdo](https://github.com/hamarituc/lbgpsdo). The output bits of the
  LBE-1421 and the limits of the clock chip were documented there; no code was copied
