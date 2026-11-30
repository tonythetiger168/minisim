#!/bin/sh
# build.sh - rebuild the x86-64 test programs in elf/ (checked in, so the
# tests need no compiler) and alu.expected, the host processor's results for
# alu.c. Needs gcc on an x86-64 Linux host.
set -e
cd "$(dirname "$0")"
mkdir -p elf
CF="-O1 -msse4.2 -ffreestanding -fno-pie -no-pie -nostdlib -mno-red-zone -fno-stack-protector -fcf-protection=none -fno-asynchronous-unwind-tables -static -Wl,--build-id=none,--no-warn-rwx-segments -T link.ld"
python3 genalu.py > alu.c
for p in ${*:-hello alu trap irq smp jit pc}; do
    gcc $CF -o elf/$p.elf $p.c
done
gcc -O1 -msse4.2 -DNATIVE -o /tmp/alu.native.$$ alu.c && /tmp/alu.native.$$ > alu.expected && rm -f /tmp/alu.native.$$
rm -f alu.c
