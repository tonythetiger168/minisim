#!/bin/bash
# boot-xnu.sh MVPLAT KERNEL OUTDIR - start a Darwin kernel (XNU, x86-64
# Mach-O) on mvplat's PC and show how far it gets: the serial console's
# last lines, the last thing kprintf printed, a panic if there is one.
set -uo pipefail
MV=${1:?usage: boot-xnu.sh MVPLAT KERNEL OUTDIR}
K=${2:?kernel}
OUT=${3:?outdir}
mkdir -p "$OUT" || exit $?
CYCLES=${XNU_CYCLES:-20000000000}
ARGS=${XNU_ARGS:--v serial=3 debug=0x8 keepsyms=1 cpus=1 -nomsr35h startup_debug=1}
failed=0
for mode in "" nojit; do
  log="$OUT/boot${mode:+-$mode}.log"
  echo "== mvplat -kernel kernel.development ${mode:+(MVPLAT_X86_NOJIT=1)} -append \"$ARGS\""
  unset MVPLAT_X86_NOJIT
  if [ "$mode" = nojit ]; then export MVPLAT_X86_NOJIT=1; fi
  MVPLAT_X86_STATE=1 MVPLAT_X86_MSRLOG=1 perl -e 'alarm shift; exec @ARGV' 3000 "$MV" -kernel "$K" -append "$ARGS" -max-cycles "$CYCLES" < /dev/null > "$log" 2>&1
  rc=$?
  echo "exit $rc, $(wc -l < "$log") lines"
  tr -d '\r' < "$log" | tail -60
  grep -a -m5 -i "panic" "$log" || true
  # with startup_debug=1 the kernel names each startup function it calls
  last=$(tr -d '\r' < "$log" | grep -a "^kernel_startup_initialize_upto\[" | tail -4)
  if [ -n "$last" ]; then
    echo "-- last startup entries:"; echo "$last"
    fns=$(echo "$last" | grep -oE ": 0xffffff[0-9a-f]+" | grep -oE "0x[0-9a-f]+")
    [ -n "$fns" ] && command -v atos > /dev/null && atos -o "$K" -arch x86_64 $fns 2>&1
  fi
  # where the processors stopped, by symbol (the kernel keeps its symbols)
  addrs=$(grep -a "^mvplat: cpu\|^mvplat:   frame" "$log" | grep -oE "(rip=|frame )0x[0-9a-f]+" | grep -oE "0x[0-9a-f]+" | grep "^0xffffff")
  if [ -n "$addrs" ] && command -v atos > /dev/null; then
    echo "-- symbols:"; atos -o "$K" -arch x86_64 $addrs 2>&1 | head -30
  fi
  # A static string from the image or a host-side crash is not guest progress.
  # Exit 4 with the explicit mvplat cycle-cap footer is a bounded probe, not a boot.
  if { [ "$rc" -eq 0 ] || { [ "$rc" -eq 4 ] && grep -aqE '^mvplat: stopped at cycle [0-9]+ \(-max-cycles\)' "$log"; }; } &&
     { grep -aqE '^kernel_startup_initialize_upto\[[0-9]+, rank -?[0-9]+\]:' "$log" ||
       { grep -aqE '^Darwin Kernel Version [0-9]+\.[0-9]+' "$log" &&
         grep -aqE '^panic\(cpu [0-9]+ caller 0x[0-9a-fA-F]+\):' "$log"; }; }; then
    echo "XNU probe: guest kernel progress observed (${mode:-jit}); OS boot not verified"
  else
    echo "XNU probe: no confirmed guest progress or unexpected launcher exit (${mode:-jit}, exit $rc)" >&2
    failed=1
  fi
  unset MVPLAT_X86_NOJIT
  [ "$mode" = "" ] && [ -n "${XNU_ONE:-}" ] && break
done
exit "$failed"
