#!/bin/sh
# build.sh - rebuild the AArch64 test programs in elf/ (checked in, so the
# tests need no cross compiler). Needs clang and ld.lld.
set -e
cd "$(dirname "$0")"
mkdir -p elf
CF="--target=aarch64-none-elf -O2 -nostdlib -ffreestanding -fno-builtin -fno-math-errno -ffp-contract=off -fuse-ld=lld -Wno-main -Wl,-T,link.ld"
for p in ${*:-hello calc trap mmu irq smp smc lse smpmt pac sve sme sme2 sme2cov mte cores a53t}; do
    X=; case $p in lse|smpmt) X="-march=armv8.1-a+crc";; pac|sve|sme|sme2|sme2cov) X="-march=armv8.5-a";; mte) X="-march=armv8.5-a+memtag";; esac
    clang $CF $X -o elf/$p.elf crt0.S $p.c
done
