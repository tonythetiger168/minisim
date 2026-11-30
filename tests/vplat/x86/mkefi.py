#!/usr/bin/env python3
# mkefi.py - a minimal UEFI application (PE32+, x86-64) for the boot tests:
# it prints TEXT on the console (ConOut) and shuts the machine down with
# ResetSystem(EfiResetShutdown).   mkefi.py OUT TEXT
# The code (position-independent, no relocations), as assembled:
#   push rbx; sub rsp, 32; mov rbx, rdx         ; rdx = EFI_SYSTEM_TABLE
#   mov rcx, [rbx+64]                           ; ConOut
#   lea rdx, [rip+msg]; call [rcx+8]            ; OutputString(ConOut, msg)
#   mov rax, [rbx+88]                           ; RuntimeServices
#   mov ecx, 2; xor edx, edx; xor r8d, r8d; xor r9d, r9d
#   call [rax+104]                              ; ResetSystem(shutdown, 0, 0, NULL)
#   1: hlt; jmp 1b
#   msg: UTF-16 TEXT, CR LF, NUL
import struct, sys

CODE = bytes.fromhex("534883ec204889d3488b4b40488d151a000000ff5108488b4358b90200000031d24531c04531c9ff5068f4ebfd")
out, text = sys.argv[1], sys.argv[2]
body = CODE + (text + "\r\n").encode("utf-16-le") + b"\0\0"
FA, SA, RVA = 0x200, 0x1000, 0x1000
raw = (len(body) + FA - 1) // FA * FA
mz = bytearray(0x40)
mz[0:2] = b"MZ"
struct.pack_into("<I", mz, 0x3c, 0x40)
coff = struct.pack("<4sHHIIIHH", b"PE\0\0", 0x8664, 1, 0, 0, 0, 240, 0x0022)
opt = struct.pack("<HBBIIIII", 0x20b, 0, 0, raw, 0, 0, RVA, RVA)
opt += struct.pack("<QIIHHHHHHIIIIHHQQQQII", 0x400000, SA, FA, 0, 0, 0, 0, 0, 0, 0,
                   RVA + (raw + SA - 1) // SA * SA, FA, 0, 10, 0, 0x100000, 0x1000, 0x100000, 0x1000, 0, 16)
opt += bytes(16 * 8)
sec = struct.pack("<8sIIIIIIHHI", b".text", len(body), RVA, raw, FA, 0, 0, 0, 0, 0x60000020)
hdr = bytes(mz) + coff + opt + sec
img = hdr.ljust(FA, b"\0") + body.ljust(raw, b"\0")
open(out, "wb").write(img)
