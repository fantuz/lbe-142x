# USB protocol notes

What this tool knows about the USB interface of the Leo Bodnar clocks. There is
no public specification: the notes come from the source code of this project and
its contributors, USB captures of the vendor's programs, and the
[lbgpsdo](https://github.com/hamarituc/lbgpsdo) project. The last section says
what is not confirmed. All devices use USB vendor ID `1dd2`.

| Model    | Product ID | HID reports              | GPS data                      |
|----------|------------|--------------------------|-------------------------------|
| LBE-1420 | `2443`     | numbered                 | NMEA on a USB serial port     |
| LBE-1421 | `2444`     | numbered                 | NMEA on a USB serial port     |
| LBE-1423 | `226f`     | taken to be like the 1421 | taken to be like the 1421    |
| LBE-Mini | `2211`     | without report ID        | UBX in the HID input reports  |

Settings are HID feature reports with 60 bytes of data. Numbers are little
endian. The USB release number (`bcdDevice`) is the firmware version in binary
coded decimal: `0109` is 1.09.

## LBE-1420, 1421 and 1423

### Commands

The first byte is the opcode, and it is also the HID report ID. Unused bytes
are 0.

| Opcode | LBE-1420                       | LBE-1421, LBE-1423                      |
|--------|--------------------------------|-----------------------------------------|
| `01`   | byte 1: output on (1) or off (0) | byte 1: outputs, see below            |
| `02`   | blink the LEDs                 | blink the LEDs                          |
| `03`   | bytes 1-4: temporary frequency |                                         |
| `04`   | bytes 1-4: frequency, saved    |                                         |
| `05`   |                                | bytes 5-8: temporary frequency OUT1     |
| `06`   |                                | bytes 5-8: frequency OUT1, saved        |
| `07`   | byte 1: low power (1)          |                                         |
| `09`   |                                | bytes 5-8: temporary frequency OUT2     |
| `0a`   |                                | bytes 5-8: frequency OUT2, saved        |
| `0b`   | byte 1: PLL (0) or FLL (1)     | byte 1: PLL (0) or FLL (1)              |
| `0c`   |                                | byte 1: 1PPS on OUT1                    |
| `0d`   |                                | byte 1: low power OUT1                  |
| `0e`   |                                | byte 1: low power OUT2                  |

For opcode `01` on the 1421, `03` switches both outputs on and `00` both off.
The single bits are crossed: `02` is OUT1 and `01` is OUT2. This was observed on
firmware 1.09 by the author of lbgpsdo.

### Settings report `4b`

| Byte  | LBE-1420              | LBE-1421, LBE-1423      |
|-------|-----------------------|-------------------------|
| 0     | `4b`                  | `4b`                    |
| 1     | status bits           | status bits             |
| 6-9   | frequency             | frequency OUT1          |
| 10    | low power             |                         |
| 14-17 |                       | frequency OUT2          |
| 18    | FLL mode              | FLL mode                |
| 19    |                       | low power OUT1          |
| 20    |                       | low power OUT2          |

Status bits: 0 GPS lock, 1 PLL lock, 2 antenna not short-circuited, 3 and 4 the
LEDs, 5 OUT1 enabled, 6 OUT2 enabled, 7 1PPS enabled. The LBE-1420 does not
report whether its output is enabled.

On Windows, libusb returns one extra byte in front of a numbered report. The
transport layer removes it.

### GPS data

NMEA 0183 on a USB CDC serial port. The 1PPS signal of the receiver is on the
DCD line of that port (LBE-1421, 1423).

## LBE-Mini

### Commands

| Opcode | Data                                                                   |
|--------|------------------------------------------------------------------------|
| `01`   | byte 1: output on (`03`) or off (`00`)                                  |
| `02`   | byte 1: start (1) or stop (0) blinking                                  |
| `03`   | byte 1: drive strength, 0 = 8 mA, 1 = 16 mA, 2 = 24 mA, 3 = 32 mA       |
| `04`   | bytes 1-19: divider plan, see below                                     |
| `08`   | UBX message for the GPS receiver: class, ID, length (2 bytes), payload. The firmware adds the sync bytes and the checksum |
| `0a`   | GPS data stream; the vendor's program sends `04`                        |

### Settings report

Byte 0 is the output state, byte 1 the drive strength, bytes 2-20 the divider
plan as in opcode `04`:

| Plan bytes | Value                | Allowed           |
|------------|----------------------|-------------------|
| 0-2        | `fin` in Hz          | up to 10 MHz      |
| 3-5        | `N3` - 1             | 1 to 2^19         |
| 6          | `N2_HS` - 4          | 4 to 11           |
| 7-9        | `N2_LS` - 1          | even, 2 to 2^20   |
| 10         | `N1_HS` - 4          | 4 to 11           |
| 11-13      | `NC1_LS` - 1         | 1, or even up to 2^20 |
| 14-16      | `NC2_LS` - 1         | same as `NC1_LS`  |
| 17         | skew                 | 0                 |
| 18         | loop bandwidth code  | 9                 |

### Frequency planning

The Mini has a Si5328 clock chip that multiplies a reference `fin` from the GPS
receiver:

```
f3   = fin / N3                    phase detector
fosc = f3 * N2_HS * N2_LS          oscillator, 4.85 to 5.67 GHz (Si53xx manual)
f    = fosc / (N1_HS * NC1_LS)     output
```

`src/si5328.c` first tries the factory reference of 97600 Hz with `fosc` from
5.0 to 6.5 GHz. The upper part of that range is outside the manual, but Leo
Bodnar's firmware uses it as well: 10 MHz runs at 6.1 GHz. If there is no such
plan, it looks for another reference with `fosc` inside the range of the
manual, and with `f3` as close as possible to 97600 Hz, because the loop
bandwidth code was chosen for that.

Up to version 1.2 the second step accepted any `fosc`. The plan for 25 MHz
needed an oscillator at 12.2 GHz, the one for 144.2 MHz at 70 GHz.

Every plan is exact. Above 10 MHz some frequencies have none, for example
14 074 001 Hz. The tool then names the nearest one that has.

### Input reports

64 bytes each:

| Byte | Meaning                                                               |
|------|-----------------------------------------------------------------------|
| 0    | signal loss count                                                     |
| 1    | bit 0: no GPS signal, bit 1: PLL not locked, bit 7: UBX data follows  |
| 2-63 | part of the UBX stream if bit 7 is set, else padding                  |

The tool requests UBX NAV-PVT, NAV-SAT and NAV-CLOCK. These requests change the
running configuration of the receiver and are not saved.

## Not confirmed

- That the LBE-1423 works like the 1421 in every command.
- Crossed output bits (opcode `01`) on 1421 firmware other than 1.09, and on
  the 1423.
- Divider plans with a reference other than 97600 Hz on a real Mini.
- NMEA on the serial port of the LBE-1420. Its data sheet mentions it.
