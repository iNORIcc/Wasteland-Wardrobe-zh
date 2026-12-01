#!/usr/bin/env python3
"""Writes package/Interface/WastelandWardrobe.swf: an empty AS3 movie (1280x720, 30 fps, one frame, no code).

The menu builds every control from the DLL with Scaleform calls, so the movie needs nothing of its own.
Run from the mod folder: python tools/make_swf.py
"""
import os
import struct


def rect(xmin, xmax, ymin, ymax, nbits=16):
    bits = format(nbits, "05b")
    for v in (xmin, xmax, ymin, ymax):
        bits += format(v & ((1 << nbits) - 1), "0{}b".format(nbits))
    bits += "0" * (-len(bits) % 8)
    return bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))


def tag(code, body=b""):
    if len(body) < 63:
        return struct.pack("<H", (code << 6) | len(body)) + body
    return struct.pack("<HI", (code << 6) | 0x3F, len(body)) + body


body = rect(0, 1280 * 20, 0, 720 * 20)
body += struct.pack("<BB", 0, 30)          # frame rate 30.0 (8.8 fixed)
body += struct.pack("<H", 1)               # one frame
body += tag(69, struct.pack("<I", 0x08))   # FileAttributes: ActionScript 3
body += tag(9, bytes((0, 0, 0)))           # SetBackgroundColor (the menu draws no background; alpha 0 at load)
body += tag(1)                             # ShowFrame
body += tag(0)                             # End

version = 10
data = b"FWS" + bytes((version,)) + struct.pack("<I", 8 + len(body)) + body
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "package", "Interface", "WastelandWardrobe.swf")
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, "wb") as f:
    f.write(data)
print(out, len(data), "bytes")
