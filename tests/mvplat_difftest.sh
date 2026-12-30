#!/bin/bash
# mvplat_difftest.sh - libmvplat_ref.so, mvplat as DiffTest's reference model
# (src/vp/difftest_ref.cpp), driven as DiffTest drives it.
#   tests/mvplat_difftest.sh DIFFTEST_CHECK LIBMVPLAT_REF SRC
# With $MVPLAT_DIFFTEST_OTHER set to another reference library (Spike's
# riscv64-spike-so built with CPU=ROCKET_CHIP), the floating-point program
# also runs on both in lockstep, compared after every instruction.
set -u
CHECK=$1 REF=$2 SRC=$3
E=$SRC/tests/vplat/elf
fail=0
run() { echo "== $*"; "$@" || { echo "FAIL: $*"; fail=1; }; }
run "$CHECK" "$REF" "$E/difftest64.elf"          # NutShell's block: no floating point
run "$CHECK" -fp "$REF" "$E/difftest64fd.elf"     # Rocket Chip's: with it
if [ -n "${MVPLAT_DIFFTEST_OTHER:-}" ]; then
  run "$CHECK" -fp -other "$MVPLAT_DIFFTEST_OTHER" "$REF" "$E/difftest64fd.elf"
fi
exit $fail
