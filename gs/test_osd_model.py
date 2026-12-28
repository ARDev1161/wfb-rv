#!/usr/bin/env python3
"""Unit tests for gs/osd_model.py:  python3 gs/test_osd_model.py"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from osd_model import Screen, iter_msp_frames, glyph_text, _crc8_dvb_s2  # noqa: E402

fails = 0


def check(cond, msg):
    global fails
    print(("ok    " if cond else "FAIL  ") + msg)
    if not cond:
        fails += 1


def v1(cmd, payload, d=b">"):
    ck = len(payload) ^ cmd
    for b in payload:
        ck ^= b
    return b"$M" + d + bytes([len(payload), cmd]) + payload + bytes([ck])


def v2(cmd, payload, d=b">"):
    body = bytes([0, cmd & 0xFF, cmd >> 8, len(payload) & 0xFF, len(payload) >> 8]) + payload
    return b"$X" + d + body + bytes([_crc8_dvb_s2(body)])


def write(row, col, attr, text):
    return v1(182, bytes([3, row, col, attr]) + text)


CLEAR, DRAW = v1(182, bytes([2])), v1(182, bytes([4]))

check(_crc8_dvb_s2(b"123456789") == 0xBC, "DVB-S2 CRC check value")

s = Screen()
s.feed_packet(b"OSD" + CLEAR + write(1, 2, 0, b"BAT 16.8V"))
check(s.text_rows()[1].strip() == "", "writes stay in the back buffer until draw")
s.feed_packet(b"OSD" + DRAW)
check(s.text_rows()[1][2:11] == "BAT 16.8V" and s.draws == 1, "draw shows the written string")

n = s.feed_packet(b"OSD" + CLEAR + write(0, 0, 2, b"WARN") + write(19, 45, 3, b"CRIT") + DRAW)
check(n == 4 and s.text_rows()[1].strip() == "", "clear removes old text after the next draw")
check(s.front[(0, 0)] == (ord("W"), 2) and s.front[(19, 45)] == (ord("C"), 3), "attributes (font page) kept")

s.feed_packet(b"OSD" + write(25, 60, 0, b"XYZ") + DRAW)
check(s.rows == 26 and s.cols == 63, "canvas grows to fit (%dx%d)" % (s.cols, s.rows))

bad = bytearray(write(5, 5, 0, b"BAD"))
bad[-1] ^= 0xFF
s2 = Screen()
k = s2.feed_packet(b"OSD" + bytes(bad) + write(6, 0, 0, b"GOOD") + DRAW)
check(k == 2 and s2.text_rows()[6].startswith("GOOD") and "BAD" not in "".join(s2.text_rows()),
      "bad checksum skipped, following frames still parsed")

s3 = Screen()
s3.feed_packet(b"OSD" + v2(182, bytes([3, 2, 3, 0]) + b"V2") + v2(182, bytes([4])))
check(s3.text_rows()[2][3:5] == "V2", "MSPv2 frames")

s3.feed_packet(b"OSD" + v1(182, bytes([1])))
check(not s3.front and s3.released, "release clears the screen")
s3.feed_packet(b"OSD" + v1(182, bytes([5, 0, 1])))
check(s3.options == (0, 1), "options recorded")

s4 = Screen()
s4.feed_packet(b"OSD" + v1(105, bytes(32)) + write(0, 0, 0, b"OK") + DRAW)
check(s4.text_rows()[0].startswith("OK"), "non-DisplayPort frames ignored")

frames = list(iter_msp_frames(b"junk$M>" + write(0, 0, 0, b"A")[3:] + b"$$" + write(1, 1, 0, b"B")))
check(len(frames) == 2, "resync after junk (%d frames)" % len(frames))

check(glyph_text(ord("A")) == "A" and glyph_text(0x06) == "V" and glyph_text(0xFE) == "·", "text-mode glyphs")

print("osd_model: %s" % ("all OK" if not fails else "%d FAILED" % fails))
sys.exit(1 if fails else 0)
