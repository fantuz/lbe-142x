#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "python"))
from read_nmea import parse_nmea  # noqa: E402


def sentence(body):
    checksum = 0
    for char in body:
        checksum ^= ord(char)
    return "$%s*%02X\r\n" % (body, checksum)


class ReadNmea(unittest.TestCase):

    def test_sentences(self):
        self.assertEqual(parse_nmea(sentence("GPRMC,101112.00,A,4712.3,N,00830.6,E,0.0,,241226,,,A"))["lat"], "4712.3 N")
        self.assertEqual(parse_nmea(sentence("GPRMC,101112.00,V,,,,,,,241226,,,N"))["status"], "no_fix")
        self.assertEqual(parse_nmea(sentence("GPGGA,101112.00,4712.3,N,00830.6,E,1,07,1.1,432.1,M,47.0,M,,"))["sats_used"], "07")
        self.assertEqual(parse_nmea(sentence("GPGSA,A,3,05,12,,,,,,,,,,,2.0,1.1,1.6"))["used_prns"], ["05", "12"])
        gsv = parse_nmea(sentence("GPGSV,1,1,02,05,45,120,42,12,30,200,,1"))
        self.assertEqual([(s["prn"], s["snr"]) for s in gsv["satellites"]], [("05", "42"), ("12", None)])

    def test_rejected(self):
        for line in ("", "GPRMC,1", "$GPRMC,101112.00,A*00", sentence("GPRMC,1"), sentence("GPVTG,,T"), "$*"):
            self.assertIsNone(parse_nmea(line))


if __name__ == "__main__":
    unittest.main()
