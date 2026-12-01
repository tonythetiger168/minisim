#!/usr/bin/env python3
"""mkmacho.py OUT - a tiny x86-64 Mach-O "kernel" for mvplat's Darwin kernel
loader (src/mvplat_xnu.inc): an MH_EXECUTE with one segment linked as XNU
links its __HIB (0xffffff8000100000) and an LC_UNIXTHREAD entry there.

Its 32-bit code checks what a boot loader leaves: EAX = boot_args with
version 2 and efiMode 64, prints the command line on COM1, checks the EFI
system table's signature ("IBI SYST") and that the device tree's root has
three properties, prints "K" and exits through port 0xf4 (code 0; 1 when
a check fails)."""
import struct
import sys

# .code32: mov esi,eax; cmp word [esi+2],2; jne fail; cmp byte [esi+4],64;
# jne fail; print the string at esi+8 on port 0x3f8 and a newline;
# mov edi,[esi+1104]; cmp dword [edi],"IBI "; jne fail; mov edi,[esi+1072];
# cmp dword [edi],3; jne fail; print "K\n"; out 0xf4,0; fail: out 0xf4,1
CODE = bytes.fromhex(
    "89c666837e0202753e807e044075388d5e0866baf8038a0384c07404ee43ebf6b00aee"
    "8bbe50040000813f4942492075168bbe30040000833f03750bb04beeb00aee30c0e6f4"
    "f4b001e6f4f4")

KBASE = 0xffffff8000000000
VA = KBASE + 0x100000
PAGE = 0x1000


def main():
    out = sys.argv[1]
    seg = struct.pack("<II16sQQQQiiII", 0x19, 72, b"__HIB", VA, PAGE, PAGE, PAGE, 7, 5, 0, 0)
    regs = [0] * 21
    regs[16] = VA  # rip
    thread = struct.pack("<IIII", 0x5, 16 + 21 * 8, 4, 42) + struct.pack("<21Q", *regs)
    cmds = seg + thread
    hdr = struct.pack("<IiiIIIII", 0xfeedfacf, 0x01000007, 3, 2, 2, len(cmds), 1, 0)
    img = bytearray(hdr + cmds)
    img += bytes(PAGE - len(img))
    img += CODE + bytes(PAGE - len(CODE))
    with open(out, "wb") as f:
        f.write(img)


if __name__ == "__main__":
    main()
