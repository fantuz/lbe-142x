#!/usr/bin/env python3
"""Print the NMEA sentences of an LBE-1420, 1421 or 1423 as Python dicts.

A starting point for scripts of your own; `lbe-142x --monitor --json` gives
the same data ready-made. Needs pyserial (pip install pyserial).

    python3 read_nmea.py [PORT]     default /dev/ttyACM0, on Windows e.g. COM5
"""

import sys


def checksum_ok(line):
    body, star, checksum = line[1:].partition("*")
    value = 0
    for char in body:
        value ^= ord(char)
    try:
        return bool(star) and int(checksum[:2], 16) == value
    except ValueError:
        return False


def position(value, hemisphere):
    return value + " " + hemisphere if value else None


def parse_rmc(fields):
    return {
        "type": "RMC",
        "utc": fields[1],
        "status": "valid" if fields[2] == "A" else "no_fix",
        "lat": position(fields[3], fields[4]),
        "lon": position(fields[5], fields[6]),
        "speed_knots": fields[7] or None,
        "course": fields[8] or None,
        "date": fields[9] or None,
    }


def parse_gga(fields):
    return {
        "type": "GGA",
        "utc": fields[1],
        "lat": position(fields[2], fields[3]),
        "lon": position(fields[4], fields[5]),
        "fix_quality": fields[6],
        "sats_used": fields[7],
        "hdop": fields[8] or None,
        "altitude_m": fields[9] or None,
    }


def parse_gsa(fields):
    return {
        "type": "GSA",
        "mode": fields[1],
        "fix_type": fields[2],   # 1=no fix, 2=2D, 3=3D
        "used_prns": [f for f in fields[3:15] if f],
        "pdop": fields[15] or None,
        "hdop": fields[16] or None,
        "vdop": fields[17] or None,
    }


def parse_gsv(fields):
    satellites = []
    # Groups of four; NMEA 4.1 adds a single signal ID at the end.
    for i in range(4, len(fields) - 3, 4):
        prn, elevation, azimuth, snr = fields[i:i + 4]
        if prn:
            satellites.append({
                "prn": prn,
                "elevation": elevation or None,
                "azimuth": azimuth or None,
                "snr": snr or None,
            })
    return {
        "type": "GSV",
        "msg_num": fields[2],
        "total_msgs": fields[1],
        "sats_in_view": fields[3],
        "satellites": satellites,
    }


# Sentence: (parser, number of fields it needs)
PARSERS = {
    "RMC": (parse_rmc, 10),
    "GGA": (parse_gga, 10),
    "GSA": (parse_gsa, 18),
    "GSV": (parse_gsv, 4),
}


def parse_nmea(line):
    """Dict for a known sentence with a correct checksum, else None."""
    line = line.strip()
    if not line.startswith("$") or not checksum_ok(line):
        return None
    fields = line.partition("*")[0].split(",")
    parser, count = PARSERS.get(fields[0][3:], (None, 0))   # skip "$" and talker
    if parser is None or len(fields) < count:
        return None
    return parser(fields)


def main():
    import serial   # pyserial

    port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
    with serial.Serial(port, 9600, timeout=1) as ser:
        while True:
            parsed = parse_nmea(ser.readline().decode(errors="ignore"))
            if parsed:
                print(parsed, flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
