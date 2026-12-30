#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Parrot Cart contributors
# mkfiles.py FOLDER: small files of our own in every kind the plugin opens,
# each with the same program, which draws the same picture whichever way it
# came, and stand-in ROMs that load them (FOLDER/BIOS). None of it is
# Sinclair's or Amstrad's.
import os, struct, sys, zipfile, zlib

out = sys.argv[1]
os.makedirs(out + "/BIOS", exist_ok=True)
os.makedirs(out + "/ZX", exist_ok=True)
os.makedirs(out + "/ZX Spectrum", exist_ok=True)


def le(v):
    return bytes([v & 255, v >> 8 & 255])


class Code:
    """a few instructions, by hand, with labels"""

    def __init__(self, org):
        self.org, self.b, self.at, self.fix = org, bytearray(), {}, []

    def put(self, *v):
        for x in v:
            if isinstance(x, bytes):
                self.b += x
            elif isinstance(x, int):
                self.b.append(x)
            elif x[0] == "-":                           # a jump of one byte
                self.fix.append((len(self.b), x[1:], True))
                self.b.append(0)
            else:                                       # an address
                self.fix.append((len(self.b), x, False))
                self.b += b"\0\0"
        return self

    def label(self, n):
        self.at[n] = self.org + len(self.b)
        return self

    def done(self):
        for p, n, rel in self.fix:
            if rel:
                d = self.at[n] - (self.org + p + 1)
                assert -128 <= d < 128, n
                self.b[p] = d & 255
            else:
                self.b[p:p + 2] = le(self.at[n])
        return bytes(self.b)


# ---- the program, at 49152: stripes of dots, every colour, a white border, then it waits ----
p = Code(0xC000)
p.put(0xF3, 0x31, le(0xBFF0), 0x3E, 7, 0xD3, 0xFE)                       # DI, SP, border 7
p.put(0x21, le(0x4000), 0x01, le(0x1800)).label("dots")
p.put(0x7D, 0xAC, 0x77, 0x23, 0x0B, 0x78, 0xB1, 0x20, "-dots")          # (HL) = L ^ H
p.put(0x01, le(0x0300)).label("colours")
p.put(0x7D, 0xE6, 0x7F, 0x77, 0x23, 0x0B, 0x78, 0xB1, 0x20, "-colours") # (HL) = L, without FLASH
p.put(0x3E, 0x3F, 0xED, 0x47).label("wait").put(0x18, "-wait")
program = p.done()

# ---- a loader of its own, at 32768: a tone, two short pulses, then bits at twice the ROM's speed ----
z = Code(0x8000)
z.put(0xF3, 0x21, le(0xC000), 0x11, le(len(program)), 0x0E, 0)
z.label("pilot").put(0x06, 0x00, 0xD9, 0x06, 0, 0xD9).label("tone")
z.put(0xCD, "edge", 0x78, 0xFE, 30, 0x38, "-pilot", 0xD9, 0x04, 0xD9, 0x20, "-tone")
z.label("sync").put(0xCD, "edge", 0x78, 0xFE, 20, 0x30, "-sync", 0xCD, "edge")
z.label("byte").put(0x36, 1).label("bit")
z.put(0xCD, "edge", 0xCD, "edge", 0x78, 0xFE, 13, 0x3F, 0xCB, 0x16, 0x30, "-bit")
z.put(0x23, 0x1B, 0x7A, 0xB3, 0x20, "-byte", 0xC3, le(0xC000))
z.label("edge").put(0x06, 0).label("more")
z.put(0x04, 0xC8, 0x3E, 0x7F, 0xDB, 0xFE, 0xE6, 0x40, 0xB9, 0x28, "-more", 0x4F, 0xC9)
loader = z.done()

# ---- tapes ----
VAL = lambda n: b'\xb0"' + str(n).encode() + b'"'
basic = b"\xfd" + VAL(32767) + b':\xef""\xaf:\xf9\xc0'                     # CLEAR, LOAD "" CODE, RANDOMIZE USR


def lines(usr):
    t = basic + VAL(usr) + b"\r"
    return b"\x00\x0a" + le(len(t)) + t


def block(flag, data):
    b = bytes([flag]) + data
    x = 0
    for v in b:
        x ^= v
    return b + bytes([x])


def head(kind, name, n, a, b):
    return block(0, bytes([kind]) + name.ljust(10)[:10] + le(n) + le(a) + le(b))


def program_blocks(usr, code, at):
    t = lines(usr)
    return [head(0, b"test", len(t), 10, len(t)), block(255, t), head(3, b"code", len(code), at, 32768), block(255, code)]


tap = program_blocks(0xC000, program, 0xC000)
tapes = {"Tape.tap": b"".join(le(len(b)) + b for b in tap)}
TZX = b"ZXTape!\x1a\x01\x14"
std = lambda b: b"\x10" + le(1000) + le(len(b)) + b
text = b"\x30\x05hello"
tapes["Tape.tzx"] = TZX + text + b"".join(std(b) for b in tap)
custom = b"".join(std(b) for b in program_blocks(0x8000, loader, 0x8000))
n3 = lambda n: le(n) + bytes([n >> 16])
turbo = b"\x11" + le(2168) + le(667) + le(735) + le(500) + le(1000) + le(2000) + bytes([8]) + le(500) + n3(len(program)) + program
tapes["Custom.tzx"] = TZX + custom + turbo
# the same as a tone, pulses and pure data, and with the last block recorded as samples
tapes["Pieces.tzx"] = (TZX + custom + b"\x12" + le(2168) + le(2000) + b"\x13\x02" + le(667) + le(735) +
                       b"\x14" + le(500) + le(1000) + bytes([8]) + le(500) + n3(len(program)) + program)
lv, bits = 0, []
for n, w in [(2000, 28), (1, 9), (1, 9)]:
    for _ in range(n):
        lv ^= 1
        bits += [lv] * w
for v in program:
    for k in range(7, -1, -1):
        for _ in range(2):
            lv ^= 1
            bits += [lv] * (13 if v >> k & 1 else 6)
bits += [lv ^ 1] * 40
bits += [0] * (-len(bits) % 8)
raw = bytes(int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, len(bits), 8))
tapes["Samples.tzx"] = TZX + custom + b"\x15" + le(79) + le(500) + bytes([8]) + n3(len(raw)) + raw
for n, b in tapes.items():
    open(out + "/ZX/" + n, "wb").write(b)

# ---- snapshots: the program loaded and about to run ----
ram = bytearray(49152)
ram[0x8000:0x8000 + len(program)] = program
ram[0x7F00:0x7F02] = le(0xC000)                          # (.sna 48K: the address on the stack)
sna = bytes([0x3F]) + bytes(18) + bytes([0, 0]) + bytes(2) + le(0xBF00) + bytes([1, 7])
open(out + "/ZX/Snap48.sna", "wb").write(sna + ram)
banks = {5: ram[:0x4000], 2: ram[0x4000:0x8000], 0: ram[0x8000:]}
sna = sna[:23] + le(0xBFF0) + sna[25:]
open(out + "/ZX/Snap128.sna", "wb").write(sna + ram + le(0xC000) + bytes([0x10, 0]) + b"".join(bytes(banks.get(i, bytes(0x4000))) for i in (1, 3, 4, 6, 7)))


def pack(b, end=False):
    r, i = bytearray(), 0
    while i < len(b):
        n = 1
        while i + n < len(b) and b[i + n] == b[i] and n < 255:
            n += 1
        if n >= 5 or (b[i] == 0xED and n >= 2):
            r += bytes([0xED, 0xED, n, b[i]])
            i += n
        else:
            r.append(b[i])
            i += 1
            if b[i - 1] == 0xED and i < len(b):
                r.append(b[i])
                i += 1
    return bytes(r) + (b"\0\xed\xed\0" if end else b"")


z80 = bytes(6) + le(0xC000) + le(0xBFF0) + bytes([0x3F, 0, 0x2E]) + bytes(14) + bytes([0, 0, 1])
open(out + "/ZX/Snap.z80", "wb").write(z80 + pack(ram, True))
page = lambda i, b: le(len(pack(b))) + bytes([i]) + pack(b)
v3 = z80[:6] + le(0) + z80[8:]
open(out + "/ZX/Snap3.z80", "wb").write(v3 + le(54) + le(0xC000) + bytes([0, 0, 0, 0]) + bytes(48) + page(8, bytes(ram[:0x4000])) + page(4, bytes(ram[0x4000:0x8000])) + page(5, bytes(ram[0x8000:])))
v2 = v3 + le(23) + le(0xC000) + bytes([3, 0x10, 0, 0]) + bytes(17)
open(out + "/ZX/Snap2.z80", "wb").write(v2 + b"".join(page(i + 3, bytes(banks.get(i, bytes(0x4000)))) for i in range(8)))
chunk = lambda n, b: n + struct.pack("<I", len(b)) + b
z80r = bytes(20) + le(0) + le(0xBFF0) + le(0xC000) + bytes([0x3F, 0, 0, 0, 1]) + bytes(8)
szx = b"ZXST\x01\x04\x01\x00" + chunk(b"Z80R", z80r) + chunk(b"SPCR", bytes([7, 0, 0, 7]) + bytes(4))
for i in banks:
    szx += chunk(b"RAMP", le(1) + bytes([i]) + zlib.compress(bytes(banks[i])))
open(out + "/ZX/Snap.szx", "wb").write(szx)

# ---- a disk: its first sector is the program's loader ----
b = Code(0xFE00)                                        # (where the +3 puts a boot sector)
b.put(bytes([0, 0, 40, 9, 2, 1, 3, 2, 0x2A, 0x52]) + bytes(6))
b.put(0xF3, 0x01, le(0x1FFD), 0xAF, 0xED, 0x79, 0x01, le(0x7FFD), 0x3E, 0x13, 0xED, 0x79)     # (the usual memory, bank 3 still at the top)
b.put(0x21, "body", 0x11, le(0xC000), 0x01, le(len(program)), 0xED, 0xB0, 0xC3, le(0xC000)).label("body").put(program)
boot = bytearray(b.done().ljust(512, b"\0"))
boot[15] = (3 - sum(boot)) & 255
sectors = {(0, 1): bytes(boot)}
dsk = b"MV - CPCEMU Disk-File\r\nDisk-Info\r\n".ljust(0x30, b"\0") + bytes([40, 1]) + le(0x1300)
dsk = dsk.ljust(0x100, b"\0")
ORDER = [1, 6, 2, 7, 3, 8, 4, 9, 5]
for t in range(40):
    h = b"Track-Info\r\n".ljust(0x10, b"\0") + bytes([t, 0, 0, 0, 2, 9, 0x2A, 0xE5])
    for s in ORDER:
        h += bytes([t, 0, s, 2, 0, 0, 0, 2])
    dsk += h.ljust(0x100, b"\0") + b"".join(sectors.get((t, s), b"\xe5" * 512) for s in ORDER)
open(out + "/ZX/Disk.dsk", "wb").write(dsk)


# its first tracks as an SPS image: one block a sector, its gaps and marks written out
def ipf():
    def crc(b, c=0xFFFF):
        for v in b:
            c ^= v << 8
            for _ in range(8):
                c = (c << 1 ^ (0x1021 if c & 0x8000 else 0)) & 0xFFFF
        return bytes([c >> 8, c & 255])

    def rec(n, b, extra=b""):
        r = n + struct.pack(">I", 12 + len(b)) + b"\0\0\0\0" + b
        return r[:8] + struct.pack(">I", zlib.crc32(r)) + r[12:] + extra

    def el(kind, b):                                    # sync 1, data 2, gap 3: a size in 2 bytes
        return bytes([2 << 5 | kind]) + struct.pack(">H", len(b)) + b

    images = tracks = b""
    for t in range(6):
        blocks, cells = [], 0
        for s in ORDER:
            d = sectors.get((t, s), b"\xe5" * 512)
            i = b"\xa1\xa1\xa1\xfe" + bytes([t, 0, s, 2])
            m = b"\xa1\xa1\xa1\xfb" + d
            S = b"\x44\x89" * 3
            st = (el(2, bytes(12)) + el(1, S) + el(2, i[3:] + crc(i)) + el(3, b"\x4e" * 22) + el(2, bytes(12)) + el(1, S) + el(2, m[3:] + crc(m)) + b"\0")
            nb = (12 + 3 + 7 + 22 + 12 + 3 + 515) * 16
            gap = 54 * 16
            g = bytes([1 << 5 | 1, 54, 1 << 5 | 2, 8, 0x4E, 0])
            blocks.append((nb, gap, st, g))
            cells += nb + gap
        # the descriptors: 32 bytes a block, then every block's gap and data streams
        at = 32 * len(blocks)
        desc, body = b"", b""
        for nb, gap, st, g in blocks:
            go = at + len(body)
            body += g
            do = at + len(body)
            body += st
            desc += struct.pack(">8I", nb, gap, go, 1, 1, 1, 0x4E, do)
        data = desc + body
        images += rec(b"IMGE", struct.pack(">17I", t, 0, 2, 1, (cells + 7) // 8, 0, 0, cells, 0, cells, len(blocks), 0, 0, t + 1, 0, 0, 0))
        dt = b"DATA" + struct.pack(">I", 28) + b"\0\0\0\0" + struct.pack(">4I", len(data), 8 * len(data), zlib.crc32(data), t + 1)
        tracks += dt[:8] + struct.pack(">I", zlib.crc32(dt)) + dt[12:] + data
    head = rec(b"INFO", struct.pack(">21I", 1, 2, 1, 1, 1, 0, 0, 5, 0, 0, 0, 20260101, 0, 1, 0, 0, 0, 0, 0, 0, 0))
    return rec(b"CAPS", b"") + head + images + tracks


open(out + "/ZX/Disk.ipf", "wb").write(ipf())
with zipfile.ZipFile(out + "/ZX Spectrum/Zipped (Europe).zip", "w", zipfile.ZIP_DEFLATED) as f:
    f.writestr(zipfile.ZipInfo("Zipped (Europe).dsk"), dsk, zipfile.ZIP_DEFLATED)

# ---- stand-in ROMs. The 48K's asks its loader for a tape's blocks and runs the code in them ----
r = Code(0)
r.put(0xF3, 0x31, le(0x7FF0)).label("next")
r.put(0xAF, 0x37, 0x11, le(17), 0xDD, 0x21, le(0x7000), 0xCD, le(0x0556))       # a header
r.put(0x2A, le(0x700B), 0xEB, 0x3A, le(0x7000), 0xFE, 3, 0xDD, 0x21, le(0x7100), 0x20, "-load", 0xDD, 0x2A, le(0x700D)).label("load")
r.put(0x3E, 0xFF, 0x37, 0xCD, le(0x0556), 0x3A, le(0x7000), 0xFE, 3, 0x20, "-next", 0x2A, le(0x700D), 0xE9)
rom = bytearray(r.done().ljust(0x4000, b"\xff"))
rom[0x38:0x3A] = b"\xfb\xc9"
rom[0x53F] = 0xC9
rom[0x556:0x55E] = bytes([0x14, 0x08, 0x15, 0xF3, 0x3E, 0x0F, 0xD3, 0xFE])      # (how the plugin knows the loader)
rom[0x55E:0x561] = b"\x18\xfe\xc9"
open(out + "/BIOS/48.rom", "wb").write(rom)

# The +3's: writes a sector of track 5, then starts the disk by its first sector
r = Code(0)
send = lambda *v: r.put(0x21, "c%d" % len(cmds), 0x1E, len(v), 0xCD, "send") and cmds.append(bytes(v))
cmds = []
r.put(0xF3, 0x31, le(0x7FF0), 0x01, le(0x1FFD), 0x3E, 8, 0xED, 0x79, 0x01, le(0x7FFD), 0x3E, 0x03, 0xED, 0x79)
r.put(0x16, 6, 0x01, le(0)).label("spin").put(0x0B, 0x78, 0xB1, 0x20, "-spin", 0x15, 0x20, "-spin")
send(3, 0xAF, 3)
send(0x0F, 0, 5)
r.put(0xCD, "sense")
r.put(0x21, le(0xC000)).label("fill").put(0x75, 0x23, 0x7C, 0xFE, 0xC2, 0x20, "-fill")     # 512 bytes: L
send(0x45, 0, 5, 0, 1, 2, 1, 0x2A, 0xFF)
r.put(0x21, le(0xC000)).label("w").put(0x01, le(0x2FFD), 0xED, 0x78, 0xF2, "w", 0xE6, 0x20, 0x28, "-we", 0x06, 0x40, 0xED, 0xA3, 0x18, "-w")
r.label("we").put(0xCD, "result")
send(0x0F, 0, 0)
r.put(0xCD, "sense")
send(0x46, 0, 0, 0, 1, 2, 1, 0x2A, 0xFF)
r.put(0x21, le(0xFE00)).label("r").put(0x01, le(0x2FFD), 0xED, 0x78, 0xF2, "r", 0xE6, 0x20, 0x28, "-re", 0x06, 0x3F, 0xED, 0xA2, 0x18, "-r")
r.label("re").put(0xCD, "result", 0xC3, le(0xFE10))
r.label("send").put(0x01, le(0x2FFD), 0xED, 0x78, 0xE6, 0xC0, 0xFE, 0x80, 0x20, "-send", 0x06, 0x3F, 0x7E, 0xED, 0x79, 0x23, 0x1D, 0x20, "-send", 0xC9)
r.label("result").put(0x01, le(0x2FFD), 0xED, 0x78, 0xF2, "result", 0xE6, 0x10, 0xC8, 0x06, 0x3F, 0xED, 0x78, 0x18, "-result")
r.label("sense").put(0x21, "eight", 0x1E, 1, 0xCD, "send").label("s2").put(0x01, le(0x2FFD), 0xED, 0x78, 0xF2, "s2", 0x06, 0x3F, 0xED, 0x50, 0xCD, "result")
r.put(0xCB, 0x6A, 0x28, "-sense", 0xC9).label("eight").put(8)
for i, c in enumerate(cmds):
    r.label("c%d" % i).put(c)
rom = r.done().ljust(0x4000, b"\xff")
open(out + "/BIOS/plus3.rom", "wb").write(rom + b"\xff" * 0xC000)
