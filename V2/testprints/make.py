#!/usr/bin/env python3
"""Draws the two test pictures in this folder. Copy them to /prints on the SD card. Black = most UV (invert_image=1).

led_match.bmp  104 x 72 mm. Left to right: lines printed by LED 1 only, LED 2, LED 3, LED 4, then a solid patch by all
               four. Top to bottom three gray levels. Needs passes=1 and the default led_y_mm (0, 2, 4, 6).
squares.bmp    80 x 80 mm. Single 2 mm squares, each row of them by the next LED; at the bottom, pairs of touching
               squares side by side and one above the other, to see the seam.
"""
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))


def save(name, w, h, at):
    pad = b"\0" * (-w % 4)
    px = b"".join(bytes(at(c, r) for c in range(w)) + pad for r in reversed(range(h)))
    pal = b"".join(bytes((i, i, i, 0)) for i in range(256))
    off = 54 + len(pal)
    with open(os.path.join(HERE, name), "wb") as f:
        f.write(b"BM" + struct.pack("<IHHI", off + len(px), 0, 0, off))
        f.write(struct.pack("<IiiHHIIiiII", 40, w, h, 1, 8, 0, len(px), 2835, 2835, 256, 0) + pal + px)


def led_match(c, r):
    gray = (0, 90, 150)[r // 12]
    if c >= 40:
        return gray
    led = c // 10                                   # 0 to 3; LED 1 prints rows 1, 5, 9 ..., LED 4 rows 0, 4, 8 ...
    return gray if c % 10 < 9 and r % 4 == (led + 1) % 4 else 255


def squares(c, r):
    gray = 0 if c < 20 else 110
    if r < 31:
        return gray if r % 5 == 1 and c % 4 == 1 else 255
    beside = r == 33 and c % 5 in (1, 2)
    above = r in (36, 37) and c % 5 == 1
    return gray if beside or above else 255


save("led_match.bmp", 52, 36, led_match)
save("squares.bmp", 40, 40, squares)
