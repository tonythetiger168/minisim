#!/usr/bin/env python3
# mkfat.py - a 1.44 MB FAT12 image (no partition table) with files in its
# root directory or in directories, for the SATA and UEFI tests:
#   mkfat.py OUT NAME=FILE ...
# NAME is a path of 8.3 names, e.g. STARTUP.NSH or EFI/BOOT/BOOTX64.EFI
# (a directory holds at most 14 entries).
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


def alloc(n):
    first = len(fat)
    for k in range(n):
        fat.append(first + k + 1 if k + 1 < n else 0xFFF)
    return first


def entry(name, attr, first, size):
    base, _, ext = name.upper().partition(".")
    return struct.pack("<8s3sB10xHHHI", base.ljust(8).encode(), ext.ljust(3).encode(), attr, 0, 0x21, first, size)


dirs = {"": [root * SECT, 0, 0]}  # path -> [byte offset of its entries, entries used, cluster]


def add(parent, e):
    d = dirs[parent]
    if parent and d[1] >= SECT // 32:
        sys.exit("mkfat.py: too many entries in " + parent)
    img[d[0] + 32 * d[1]:d[0] + 32 * d[1] + 32] = e
    d[1] += 1


for name, path in files:
    parts = name.split("/")
    for i in range(1, len(parts)):
        p = "/".join(parts[:i])
        if p not in dirs:
            c = alloc(1)
            dirs[p] = [(data + c - 2) * SECT, 0, c]
            parent = "/".join(parts[:i - 1])
            add(parent, entry(parts[i - 1], 0x10, c, 0))
            add(p, struct.pack("<11sB10xHHHI", b".          ", 0x10, 0, 0x21, c, 0))
            add(p, struct.pack("<11sB10xHHHI", b"..         ", 0x10, 0, 0x21, dirs[parent][2], 0))
    body = open(path, "rb").read()
    first = alloc(max(1, (len(body) + SECT - 1) // SECT))
    off = (data + first - 2) * SECT
    img[off:off + len(body)] = body
    add("/".join(parts[:-1]), entry(parts[-1], 0x20, first, len(body)))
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
