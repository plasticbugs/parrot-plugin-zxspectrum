#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# checksav.py TEST.sav TEST.dsk ORIGINAL.dsk: the sector the stand-in ROM
# wrote (track 5's first, 512 different bytes) is in the .sav, as the MFM
# cells a disk has, and the image is as it was
import sys

sav, dsk, was = (open(f, "rb").read() for f in sys.argv[1:4])
BLOCK, HEAD = 14336, 512
block = 10                                              # track 5, side 0
ok = sav[:8] == b"ZXDSK_1\0" and int.from_bytes(sav[8:12], "little") == len(was) and len(sav) == 1024 + 43 * BLOCK
ok = ok and sav[512:534] == bytes([0, 4]) + bytes(20)   # (that track and no other)
t = sav[1024 + block // 2 * BLOCK:][:BLOCK]
cells = t[HEAD:]
data = bytes(sum((cells[i + (b >> 2)] >> (6 - 2 * (b & 3)) & 1) << (7 - b) for b in range(8)) for i in range(0, 12000, 2))
ok = ok and bytes(range(256)) * 2 in data
print("  the .sav has the sector, the image is untouched" if ok and dsk == was else "  FAIL: %s, image %s" % (sav[:16], "untouched" if dsk == was else "CHANGED"))
sys.exit(0 if ok and dsk == was else 1)
