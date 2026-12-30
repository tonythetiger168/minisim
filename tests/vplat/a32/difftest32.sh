#!/bin/bash
# difftest32.sh - random AArch32 instruction blocks (gen32.py; A32 or T32)
# run on mvplat and on a reference, register by register. The reference is
# QEMU's user-mode emulator (qemu-arm, from the distribution; no QEMU code
# is part of minisim), run as a separate program. On mvplat the same static
# armhf program runs under an arm64 Linux kernel with -cpu a53 (AArch32 at
# EL0), with the kernel and BusyBox of tests/vplat/get-linux-arm64.sh.
#   difftest32.sh MVPLAT QEMU KERNEL BUSYBOX WORK SEED BLOCKS INSNS arm|thumb [a7]
# With a7 the instructions are Armv7-A only, the reference is qemu-arm -cpu
# cortex-a7 and mvplat runs -cpu a7 under a 32-bit ARM kernel (KERNEL is
# then that kernel's zImage, BUSYBOX an armhf one).
# Needs clang and ld.lld. Exit 1 when a block differs.
set -e
MVPLAT=$1 QEMU=$2 KERNEL=$3 BB=$4 W=$5 S=$6 NB=$7 NI=$8 MODE=$9 CORE=${10:-a53}
D=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$W"
cd "$W"
V7=; QCPU=max
[ "$CORE" = a7 ] && { V7=v7; QCPU=cortex-a7; }
python3 "$D/gen32.py" "$S" "$NB" "$NI" "$MODE" $V7 > p$S$MODE.S
TG="--target=armv8a-linux-gnueabihf -mfloat-abi=hard -mfpu=neon-fp-armv8"
clang $TG -Wa,-mimplicit-it=always -c -o p$S$MODE.o p$S$MODE.S
clang $TG -marm -O1 -nostdlib -ffreestanding -fno-builtin -fuse-ld=lld -static -Wl,-e,_start -o t$S$MODE.elf "$D/harness32.c" p$S$MODE.o
"$QEMU" -cpu $QCPU t$S$MODE.elf > q$S$MODE.txt || true
python3 "$D/../mkcpio.py" t$S$MODE.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin "f:bin/busybox:$BB" "f:t:t$S$MODE.elf" "f:init:$D/../busybox_init.sh"
"$MVPLAT" -kernel "$KERNEL" -initrd t$S$MODE.cpio -append "console=ttyAMA0 rdinit=/init quiet" -cpu $CORE -q -max-cycles 20000000000 \
  -input "/t > /dev/console; poweroff -f
" 2>&1 | tr -d '\r' | sed -n '/^B0000$/,/^END$/p' > m$S$MODE.txt || true
python3 "$D/cmp32.py" "$S$MODE"
