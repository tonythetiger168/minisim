#!/usr/bin/env python3
# mkfat.py - a 1.44 MB FAT12 image (no partition table) with files in its
# root directory, for the SATA and UEFI tests: mkfat.py OUT NAME=FILE ...
# (NAME in 8.3 form, e.g. STARTUP.NSH). Each file is at most 64 KiB.
import struct, sys

SECT, TOTAL, SPF, ROOT = 512, 2880, 9, 224
out, files = sys.argv[1], [a.split("=", 1) for a in sys.argv[2:]]
img = bytearray(SECT * TOTAL)
bs = struct.pack("<3s8sHBHBHHBHHHII", b"\xeb\x3c\x90", b"MVPLAT  ", SECT, 1, 1, 2, ROOT, TOTAL, 0xF0, SPF, 18, 2, 0, 0)
bs += struct.pack("<BBBI11s8s", 0, 0, 0x29, 0x4D56504C, b"MVPLAT     ", b"FAT12   ")
img[0:len(bs)] = bs
img[510:512] = b"\x55\xaa"
fat = [0xFF0, 0xFFF]
root = 1 + 2 * SPF
data = root + ROOT * 32 // SECT
for i, (name, path) in enumerate(files):
    body = open(path, "rb").read()
    base, _, ext = name.upper().partition(".")
    first = len(fat)
    n = max(1, (len(body) + SECT - 1) // SECT)
    for k in range(n):
        fat.append(first + k + 1 if k + 1 < n else 0xFFF)
    off = (data + first - 2) * SECT
    img[off:off + len(body)] = body
    e = struct.pack("<8s3sB10xHHHI", base.ljust(8).encode(), ext.ljust(3).encode(), 0x20, 0, 0x21, first, len(body))
    img[root * SECT + 32 * i:root * SECT + 32 * i + 32] = e
fb = bytearray(SPF * SECT)
for i, v in enumerate(fat):
    o = i * 3 // 2
    if i % 2 == 0:
        fb[o] = v & 0xFF
        fb[o + 1] = (fb[o + 1] & 0xF0) | (v >> 8)
    else:
        fb[o] = (fb[o] & 0x0F) | ((v & 0xF) << 4)
        fb[o + 1] = v >> 4
for f in range(2):
    s = (1 + f * SPF) * SECT
    img[s:s + len(fb)] = fb
open(out, "wb").write(img)
