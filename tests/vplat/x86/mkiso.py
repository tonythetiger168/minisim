#!/usr/bin/env python3
# mkiso.py - an ISO 9660 CD image that boots on UEFI through El Torito: the
# boot catalog has one no-emulation entry for the EFI platform (0xEF) whose
# image is a FAT file system (from mkfat.py) holding \EFI\BOOT\BOOTX64.EFI.
#   mkiso.py OUT FATIMAGE
import struct, sys

S = 2048
out, fat = sys.argv[1], open(sys.argv[2], "rb").read()
fat += bytes(-len(fat) % S)
PVD, BRVD, TERM, ROOT, CAT, IMG = 16, 17, 18, 19, 20, 21
total = IMG + len(fat) // S


def both16(v): return struct.pack("<H", v) + struct.pack(">H", v)
def both32(v): return struct.pack("<I", v) + struct.pack(">I", v)


def dirrec(lba, size, name, flags):
    r = struct.pack("<BB", 0, 0) + both32(lba) + both32(size) + bytes(7) + struct.pack("<BBB", flags, 0, 0) + both16(1)
    r += struct.pack("<B", len(name)) + name
    r += bytes(len(r) % 2)
    return bytes([len(r)]) + r[1:]


img = bytearray(total * S)
rootrec = dirrec(ROOT, S, b"\0", 2)
pvd = bytearray(S)
pvd[0:8] = b"\x01CD001\x01\x00"
pvd[8:40] = b" " * 32
pvd[40:72] = b"MVPLAT_EFI".ljust(32)
pvd[80:88] = both32(total)
pvd[120:124] = both16(1)
pvd[124:128] = both16(1)
pvd[128:132] = both16(S)
pvd[156:156 + len(rootrec)] = rootrec
pvd[881] = 1
img[PVD * S:PVD * S + S] = pvd
br = bytearray(S)
br[0:7] = b"\x00CD001\x01"
br[7:39] = b"EL TORITO SPECIFICATION".ljust(32, b"\0")
struct.pack_into("<I", br, 0x47, CAT)
img[BRVD * S:BRVD * S + S] = br
img[TERM * S:TERM * S + 7] = b"\xffCD001\x01"
d = dirrec(ROOT, S, b"\0", 2) + dirrec(ROOT, S, b"\1", 2)
img[ROOT * S:ROOT * S + len(d)] = d
val = bytearray(struct.pack("<BBH24sHBB", 1, 0xEF, 0, b"MVPLAT".ljust(24, b"\0"), 0, 0x55, 0xAA))
struct.pack_into("<H", val, 28, -sum(struct.unpack("<16H", val)) & 0xFFFF)
ent = struct.pack("<BBHBBHI20x", 0x88, 0, 0, 0, 0, min(len(fat) // 512, 0xFFFF), IMG)
img[CAT * S:CAT * S + 64] = bytes(val) + ent
img[IMG * S:IMG * S + len(fat)] = fat
open(out, "wb").write(img)
