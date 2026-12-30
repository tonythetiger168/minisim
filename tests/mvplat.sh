#!/bin/bash
# mvplat.sh - the virtual platform's own tests: programs on the built-in board
# and on platform files, interrupts, PMP, several harts on several threads
# (the result must not depend on the thread count), the commit log, and the
# errors a platform file or the command line can make.
#   tests/mvplat.sh MVPLAT SRC OUT
set -u
MVPLAT=$1 SRC=$2 OUT=$3
T=$SRC/tests/vplat
E=$T/elf
rm -rf "$OUT"; mkdir -p "$OUT"; cd "$OUT"
fail=0
ok()  { echo "ok    $1"; }
bad() { echo "FAIL  $1"; fail=1; }
# expect NAME CODE FILE PATTERN: exit code and a line in the output
expect() {
  local name=$1 code=$2 file=$3 pat=$4
  if [ "$rc" != "$code" ]; then bad "$name: exit $rc, expected $code"; sed 's/^/      /' "$file"; return; fi
  if ! grep -q -- "$pat" "$file"; then bad "$name: no '$pat' in the output"; sed 's/^/      /' "$file"; return; fi
  ok "$name"
}

"$MVPLAT" "$E/hello.elf" > hello.out 2>&1; rc=$?
expect "hello on the built-in board" 0 hello.out "hello from mvplat"

"$MVPLAT" "$E/hello.elf" -map -q > map.out 2>&1; rc=$?
expect "-map" 0 map.out "0x80000000..0x87ffffff  ram        dram"

"$MVPLAT" "$E/irq.elf" -input abc -q > irq.out 2>&1; rc=$?
expect "timer, software and external interrupts" 0 irq.out "timer ticks 5, software 1, received 'abc'"
# Input later on: at a simulated time (the harts wait in WFI until then),
# and from standard input.
"$MVPLAT" "$E/irq.elf" -input-at "0.002:ab" -input-at "0.003:c" -q > irqat.out 2>&1; rc=$?
expect "-input-at: text at a simulated time" 0 irqat.out "received 'abc'"
printf abc | "$MVPLAT" "$E/irq.elf" -stdin -q > irqin.out 2>&1; rc=$?
expect "-stdin: what standard input brings" 0 irqin.out "received 'abc'"
"$MVPLAT" "$E/irq.elf" -input-at "soon:abc" -q > irqbad.out 2>&1; rc=$?
expect "-input-at refuses a time that is not a number" 2 irqbad.out "SECONDS:TEXT"

"$MVPLAT" "$E/pmp.elf" -q > pmp.out 2>&1; rc=$?
expect "PMP: NAPOT, NA4, TOR, partial match, MPRV, locked entries" 0 pmp.out "pmp: all checks passed"

# Several harts: the commit log and the console are the same on
# one thread and on four.
for t in 1 4; do
  "$MVPLAT" "$E/smp.elf" -harts 4 -threads $t -q -trace smp$t.log > smp$t.out 2>&1; rc=$?
  expect "4 harts on $t thread(s): atomics and LR/SC" 0 smp$t.out "harts 4 atomic 8000 locked 8000"
done
cmp -s smp1.out smp4.out && cmp -s smp1.log smp4.log \
  && ok "1 thread and 4 threads give the same run, instruction for instruction" \
  || bad "the run depends on the thread count"
for t in 1 3; do
  "$MVPLAT" "$E/bench.elf" -harts 3 -threads $t -q > bench$t.out 2>&1; rc=$?
  expect "compute on 3 harts, $t thread(s)" 0 bench$t.out "hart 2 "
done
cmp -s bench1.out bench3.out && ok "bench: the same on 1 and 3 threads" || bad "bench depends on the thread count"

# -cpumodel xj-e2: the Xianji-E2 timing model. Each micro-benchmark's cycle
# count is the one the E2 timing rules give by hand (xje2.c); four harts
# share its L2 and give the same run twice.
"$MVPLAT" "$E/xje2.elf" -cpumodel xj-e2 -q > xje2.out 2>&1; rc=$?
expect "xj-e2: micro-benchmark cycle counts (dual issue, load use, MUL, FPU, L2, memory)" 0 xje2.out "xje2: all cycle counts exact"
"$MVPLAT" "$E/xje2.elf" -q > xje2nm.out 2>&1; rc=$?
expect "without -cpumodel every instruction is one cycle" 0 xje2nm.out "xje2: cycle counts differ"
for r in 1 2; do
  "$MVPLAT" "$E/smp64.elf" -harts 4 -cpumodel xj-e2 -cpumodel-stats tm$r.txt -q -trace tm$r.log > tm$r.out 2>&1; rc=$?
  expect "xj-e2: 4 cores, atomics and LR/SC through the shared L2 (run $r)" 0 tm$r.out "harts 4 atomic 8000 locked 8000"
done
cmp -s tm1.log tm2.log && cmp -s tm1.txt tm2.txt && grep -q "snoops [1-9]" tm1.txt \
  && ok "xj-e2: the same run twice, with snoops between the cores" || bad "xj-e2: runs differ or no coherence traffic"
"$MVPLAT" "$E/xje2.elf" -cpumodel xj-e2,l2lat=20 -q > xje2l2.out 2>&1; rc=$?
expect "xj-e2: a setting changes the timing (l2lat=20)" 0 xje2l2.out "^l2 176 (want 112)"
"$MVPLAT" "$E/xje2.elf" -cpumodel xj-e2,loaduse=1,issue=3 -cpumodel-stats xje2w.txt -q > xje2w.out 2>&1; rc=$?
expect "xj-e2: sizing settings (loaduse=1: a load chain at one cycle a load)" 0 xje2w.out "^ldchain 33 (want 64)"
grep -q "no issue .* load use [1-9]" tm1.txt && grep -q "not paired: dependence [1-9]" tm1.txt \
  && ok "xj-e2: stall and pairing reasons in -cpumodel-stats" || bad "xj-e2: no stall reasons"
# The L1 D prefetcher speeds up streaming (memcpy over 1 MiB) and leaves a
# random chase as it was; the branch predictors run the SMP program alike.
"$MVPLAT" "$E/xje2mem.elf" -cpumodel xj-e2 -q > pf0.out 2>&1
"$MVPLAT" "$E/xje2mem.elf" -cpumodel xj-e2,prefetch=1,pfdegree=4,pfqueue=8 -cpumodel-stats pf1.txt -q > pf1.out 2>&1
a=$(awk '/^memcpy1m/{print $2}' pf0.out); b=$(awk '/^memcpy1m/{print $2}' pf1.out)
[ -n "$a" ] && [ -n "$b" ] && [ "$b" -lt $((a / 3)) ] && grep -q "prefetches [1-9]" pf1.txt \
  && ok "xj-e2: next-line prefetch, memcpy 1 MiB in $b cycles instead of $a" || { bad "xj-e2: prefetch"; cat pf0.out pf1.out; }
for bp in "bp=0" "bp=2,loop=1" "bp=3,itc=256" "ras=0"; do
  "$MVPLAT" "$E/smp64.elf" -harts 4 -cpumodel xj-e2,$bp -q > bp.out 2>&1; rc=$?
  expect "xj-e2: 4 cores with $bp" 0 bp.out "harts 4 atomic 8000 locked 8000"
done
"$MVPLAT" "$E/hello64.elf" -cpumodel xj-e2 -cpumodel-from 100000 -cpumodel-stats - -q > tmfrom.out 2>&1; rc=$?
expect "-cpumodel-from: the model waits for N instructions" 0 tmfrom.out "never turned on"
"$MVPLAT" "$E/hello64.elf" -cpumodel xj-e3 -q > tmbad.out 2>&1; rc=$?
expect "-cpumodel refuses an unknown model" 2 tmbad.out "no model 'xj-e3'"
"$MVPLAT" "$E/hello64.elf" -cpumodel xj-e2,l2kib=300 -q > tmbad2.out 2>&1; rc=$?
expect "-cpumodel refuses a cache size that is not a power of two" 2 tmbad2.out "powers of two"
"$MVPLAT" "$E/smp64.elf" -harts 2 -mt -cpumodel xj-e2 -q > tmbad3.out 2>&1; rc=$?
expect "-cpumodel and -mt do not go together" 2 tmbad3.out "do not go together"

# RV64: the same programs built as 64-bit ELF files run on 64-bit harts.
"$MVPLAT" "$E/hello64.elf" -q > hello64.out 2>&1; rc=$?
expect "RV64: hello" 0 hello64.out "hello from mvplat"
"$MVPLAT" "$E/irq64.elf" -input abc -q > irq64.out 2>&1; rc=$?
expect "RV64: timer, software and external interrupts" 0 irq64.out "timer ticks 5, software 1, received 'abc'"
for t in 1 4; do
  "$MVPLAT" "$E/smp64.elf" -harts 4 -threads $t -q -trace smp64_$t.log > smp64_$t.out 2>&1; rc=$?
  expect "RV64: 4 harts on $t thread(s)" 0 smp64_$t.out "harts 4 atomic 8000 locked 8000"
done
cmp -s smp64_1.log smp64_4.log && ok "RV64: the same run on 1 and 4 threads" || bad "RV64: the run depends on the thread count"
head -1 smp64_1.log | grep -q "^core   0: 3 0x0000000080000000 (0x" && ok "RV64: 64-bit commit log" || { bad "RV64 -trace"; head -3 smp64_1.log; }
# -serial: the harts take turns on one thread, storing to memory directly.
for e in smp smp64; do
  for o in "" "-quantum 7" -nojit; do
    "$MVPLAT" "$E/$e.elf" -harts 4 -serial -q $o > ser.out 2>&1; rc=$?
    expect "-serial $e $o: atomics and LR/SC" 0 ser.out "harts 4 atomic 8000 locked 8000"
  done
done
"$MVPLAT" "$E/smp64.elf" -harts 4 -serial -q -trace ser1.log > /dev/null 2>&1
"$MVPLAT" "$E/smp64.elf" -harts 4 -serial -q -trace ser2.log > /dev/null 2>&1
cmp -s ser1.log ser2.log && ok "-serial: the same run twice" || bad "-serial: two runs differ"
"$MVPLAT" "$E/smp64.elf" -harts 4 -q -trace ser3.log > /dev/null 2>&1
cmp -s ser1.log ser3.log && ok "several harts take turns by default (the same as -serial)" || bad "the default with several harts is not -serial"
# -mt: each hart on a thread of its own, at once; AMOs and LR/SC as host
# atomics (smpmt64 waits for all four harts: they may start far apart).
for o in "" "-threads 2" -nojit "-quantum 1000"; do
  for i in 1 2 3; do
    "$MVPLAT" "$E/smpmt64.elf" -harts 4 -mt -q $o > mt.out 2>&1; rc=$?
    grep -q "harts 4 atomic 8000 locked 8000" mt.out && [ $rc = 0 ] || break
  done
  expect "-mt $o: atomics and LR/SC across threads (3 runs)" 0 mt.out "harts 4 atomic 8000 locked 8000"
done

# The V extension: clang's vectorized loops agree with its scalar ones
# (RV32 and RV64, at the smallest and largest VLEN), and single
# instructions agree with scalar models of the specification.
for x in 32 64; do
  for v in 128 1024; do
    "$MVPLAT" "$E/vec$x.elf" -vlen $v -q > vec${x}_$v.out 2>&1; rc=$?
    expect "V, RV$x, VLEN $v: vectorized loops agree with scalar ones" 0 vec${x}_$v.out "17 of 17 kernels agree"
    "$MVPLAT" "$E/vec${x}m8.elf" -vlen $v -q > vec${x}m8_$v.out 2>&1; rc=$?
    expect "V, RV$x, VLEN $v: the same with LMUL 8 groups" 0 vec${x}m8_$v.out "17 of 17 kernels agree"
  done
  for v in 128 512; do
    "$MVPLAT" "$E/vops$x.elf" -vlen $v -q > vops${x}_$v.out 2>&1; rc=$?
    expect "V, RV$x, VLEN $v: single instructions, traps, vstart" 0 vops${x}_$v.out "vops: all checks passed"
    "$MVPLAT" "$E/zvbb$x.elf" -vlen $v -q > zvbb${x}_$v.out 2>&1; rc=$?
    expect "Zvbb, RV$x, VLEN $v: every instruction at SEW 8 to 64" 0 zvbb${x}_$v.out "checks passed, all"
    "$MVPLAT" "$E/zvfh$x.elf" -vlen $v -q > zvfh${x}_$v.out 2>&1; rc=$?
    expect "Zvfh, RV$x, VLEN $v: half precision against Zfh, five rounding modes" 0 zvfh${x}_$v.out "checks passed, all"
    "$MVPLAT" "$E/bf16$x.elf" -vlen $v -q > bf16${x}_$v.out 2>&1; rc=$?
    expect "Zfbfmin/Zvfbfmin/Zvfbfwma, RV$x, VLEN $v: BFloat16 conversions and widening multiply-add" 0 bf16${x}_$v.out "checks passed, all"
    "$MVPLAT" "$E/zvk$x.elf" -vlen $v -q > zvk${x}_$v.out 2>&1; rc=$?
    expect "Zvkned/Zvknhb/Zvkg/Zvbc, RV$x, VLEN $v: AES, SHA-2, GHASH known answers" 0 zvk${x}_$v.out "checks passed, all"
  done
done
"$MVPLAT" "$E/jit64.elf" -q > jit.out 2>&1; rc=$?
expect "translator, RV64: M-extension corner cases, translated; machine mode and supervisor mode with Sv39" 0 jit.out "checks passed, all"
"$MVPLAT" "$E/jit64.elf" -q -nojit > jit_nojit.out 2>&1
"$MVPLAT" "$E/jit64.elf" -q -quantum 7 > jit_q7.out 2>&1
"$MVPLAT" "$E/jit64.elf" > jit_count.out 2>&1
"$MVPLAT" "$E/jit64.elf" -nojit > jit_count_nojit.out 2>&1
cmp -s jit.out jit_nojit.out && cmp -s jit.out jit_q7.out && \
  [ "$(grep -o '[0-9]* instructions' jit_count.out)" = "$(grep -o '[0-9]* instructions' jit_count_nojit.out)" ] \
  && ok "translator: the same checksum and instruction count as -nojit, and with a 7-cycle quantum" \
  || bad "translator: differs from -nojit"
for o in "" -nojit "-quantum 7" "-harts 2" "-harts 2 -parallel"; do
  "$MVPLAT" "$E/smc64.elf" -q $o > smc.out 2>&1; rc=$?
  expect "self-modifying code and FENCE.I, machine and supervisor mode (Sv39, an alias) ${o:-(translated)}" 0 smc.out "checks passed, all"
done
# the same with code pages compared at every FENCE.I instead of watched
MVPLAT_NO_WTRACK=1 "$MVPLAT" "$E/smc64.elf" -q > smc.out 2>&1; rc=$?
expect "self-modifying code, pages not watched" 0 smc.out "checks passed, all"
"$MVPLAT" "$E/svpbmt64.elf" -q > svpbmt.out 2>&1; rc=$?
expect "Svpbmt (PBMT, menvcfg.PBMTE) and Zalasr (load-acquire, store-release)" 0 svpbmt.out "checks passed, all"
"$MVPLAT" "$E/hyp64.elf" -q > hyp.out 2>&1; rc=$?
expect "H extension: two-stage translation, VS-mode, guest-page faults, HLV/HSV" 0 hyp.out "checks passed, all"

"$MVPLAT" "$E/irq.elf" -input abc -q -max-cycles 20000 > part1.out 2>&1; rc=$?
expect "-max-cycles stops with exit code 4" 4 part1.out "stopped at cycle 20000"

# The commit log, in spike's format.
"$MVPLAT" "$E/hello.elf" -q -trace hello.log > /dev/null 2>&1
head -1 hello.log | grep -q "^core   0: 3 0x80000000 (0x" && ok "-trace: spike-style commit log" || { bad "-trace"; head -3 hello.log; }

# Options and devices of the extension library, when none is installed.
if [ -z "${MVPLAT_EXT:-}" ]; then
  "$MVPLAT" "$E/hello.elf" -gdb 0 > p.out 2>&1; rc=$?
  expect "-gdb without the extension library" 2 p.out "needs the mvplat extension library"
  printf '%s\n' '{"devices": [{"type":"ram","base":"0x80000000","size":"1M"},{"type":"rtl","base":"0x40000000","size":"4K"}]}' > p.json
  "$MVPLAT" -platform p.json "$E/hello.elf" -q > p.out 2>&1; rc=$?
  expect "an rtl device without the extension library" 2 p.out "mvp and rtl need the mvplat extension library"
fi

# The devices an Android guest needs beyond Linux's: goldfish-rtc (time,
# setting it, an alarm and its interrupt) and virtio-rng (the same bytes for
# the same seed).
"$MVPLAT" -platform "$T/androiddev.json" "$E/androiddev.elf" -q > adev.out 2>&1; rc=$?
expect "goldfish-rtc and virtio-rng" 0 adev.out "android devices: all checks passed"
"$MVPLAT" -platform "$T/androiddev.json" "$E/androiddev.elf" -q > adev2.out 2>&1
cmp -s adev.out adev2.out && ok "virtio-rng gives the same bytes for the same seed" || bad "virtio-rng differs between runs"

# A PCIe host (ECAM) with virtio devices behind it: enumeration, BAR
# sizing, the virtio PCI capabilities, a request, and INTx shared by two
# devices; the device tree describes the host as QEMU's virt board does.
"$MVPLAT" -platform "$T/pcie.json" "$E/pcie.elf" -q > pcie.out 2>&1; rc=$?
expect "PCIe host and virtio over PCI" 0 pcie.out "pcie: all checks passed"
"$MVPLAT" -platform "$T/pcie.json" -dump-dtb pcie.dtb "$E/pcie.elf" -q > /dev/null 2>&1
grep -q "pci-host-ecam-generic" pcie.dtb && grep -q "interrupt-map" pcie.dtb &&
  ok "the device tree has the ECAM host and its interrupt-map" || bad "PCIe host in the device tree"

# virtio-gpu: a bare-metal driver draws through the 2D commands; the
# picture the device writes at the end ("screen") is what it drew.
sed 's/"height": 32}/"height": 32, "screen": "gpu.ppm"}/' "$T/gpu.json" > gpu.json
rm -f gpu.ppm
"$MVPLAT" -platform gpu.json "$E/gpu.elf" -q > gpu.out 2>&1; rc=$?
expect "virtio-gpu: display info, resources, transfers, scanout, flush" 0 gpu.out "gpu: all checks passed"
if command -v python3 > /dev/null 2>&1; then
  python3 - <<'P' && ok "virtio-gpu: the screen file holds the picture" || bad "virtio-gpu screen file"
import sys
b = open('gpu.ppm', 'rb').read()
h = b'P6\n64 32\n255\n'
assert b[:len(h)] == h and len(b) == len(h) + 64 * 32 * 3, b[:20]
p = b[len(h):]
for y in range(32):
    for x in range(64):
        want = (0x80, 8 * y, 4 * x)
        if 10 <= x < 14 and 5 <= y < 8: want = (255, 255, 255)
        got = tuple(p[3 * (y * 64 + x):3 * (y * 64 + x) + 3])
        assert got == want, (x, y, got, want)
P
fi

# "frames": the screen every frame_ms of simulated time while it changes.
sed 's/"height": 32}/"height": 32, "frames": "fr\/s", "frame_ms": 1}/' "$T/gpu.json" > gpuf.json
rm -rf fr; mkdir fr
"$MVPLAT" -platform gpuf.json "$E/gpu.elf" -q > gpuf.out 2>&1; rc=$?
expect "virtio-gpu frames: the run" 0 gpuf.out "gpu: all checks passed"
nf=$(ls fr | grep -c '^s-[0-9]\{9\}\.ppm$')
[ "$nf" -ge 1 ] && cmp -s "fr/$(ls fr | tail -1)" gpu.ppm && ok "virtio-gpu frames: $nf frame(s), the last one the final picture" \
  || { bad "virtio-gpu frames"; ls fr; }

# virtio-gpu 3D over PCI, with a stand-in for the gfxstream renderer
# (fakegfx.c, built here): capability sets, a context, command buffers, a
# fenced reply that waits for the renderer's fence, a blob mapped into the
# host-visible region (BAR2) that guest and renderer share, and a 3D
# resource on the scanout, read back for the screen file.
CC_=${CC:-cc}
if command -v "$CC_" > /dev/null 2>&1 && "$CC_" -O2 -shared -fPIC "$T/fakegfx.c" -o libfakegfx.so -lpthread 2> fakegfx.err; then
  sed "s|\"LIB\"|\"$PWD/libfakegfx.so\"|; s|\"height\": 32,|\"height\": 32, \"screen\": \"gpu3d.ppm\",|" "$T/gpu3d.json" > gpu3d.json
  # (bounded: a binary without the 3D device would wait for it forever)
  "$MVPLAT" -platform gpu3d.json "$E/gpu3d64.elf" -q -max-cycles 1000000000 > gpu3d.out 2>&1; rc=$?
  expect "virtio-gpu 3D: capsets, contexts, fences, host-visible blobs, 3D scanout" 0 gpu3d.out "gpu3d: all checks passed"
  if command -v python3 > /dev/null 2>&1; then
    python3 - <<'P' && ok "virtio-gpu 3D: the screen is the renderer's picture" || bad "virtio-gpu 3D screen file"
b = open('gpu3d.ppm', 'rb').read()
h = b'P6\n64 32\n255\n'
assert b[:len(h)] == h, b[:20]
p = b[len(h):]
for y in range(32):
    for x in range(64):
        got = tuple(p[3 * (y * 64 + x):3 * (y * 64 + x) + 3])
        assert got == (0x40, 4 * y, 2 * x), (x, y, got)
P
  fi
  "$MVPLAT" -platform gpu3d.json -dump-dtb gpu3d.dtb "$E/gpu3d64.elf" -q > /dev/null 2>&1
  python3 -c "import sys; sys.exit(b'\x43\x00\x00\x00\x00\x00\x00\x02' not in open('gpu3d.dtb','rb').read())" &&
    ok "the device tree has the 64-bit prefetchable window" || bad "the 64-bit window in the device tree"
  sed 's/"renderer_lib": "[^"]*"/"renderer_lib": "nonexistent-gfx.so"/' gpu3d.json > gpu3dno.json
  "$MVPLAT" -platform gpu3dno.json "$E/gpu3d64.elf" -q -max-cycles 1000000000 > gpu3dno.out 2>&1; rc=$?
  expect "virtio-gpu 3D: a missing renderer is an error that says what to do" 2 gpu3dno.out "github.com/google/gfxstream"
  sed 's/"mmio64": "[^"]*", "mmio64_size": "[^"]*",//' gpu3d.json > gpu3dnw.json
  "$MVPLAT" -platform gpu3dnw.json "$E/gpu3d64.elf" -q -max-cycles 1000000000 > gpu3dnw.out 2>&1; rc=$?
  expect "virtio-gpu 3D: refused without a 64-bit window" 2 gpu3dnw.out "mmio64"
else
  ok "virtio-gpu 3D: skipped (no C compiler for the stand-in renderer)"
fi

# The Android recipe's image tools (tests/vplat/android), on small made-up
# images: the initrd is vendor ramdisk + ramdisk + a bootconfig trailer, and
# the disk is a GPT with the images at their partitions.
if command -v python3 > /dev/null; then
  mkdir -p aimg
  python3 - <<'P' || bad "android: made-up boot images"
import struct
def page(b): return b + b'\0' * (-len(b) % 4096)
# init_boot: a v4 boot image with no kernel and a 5-byte ramdisk.
h = b'ANDROID!' + struct.pack('<4I', 0, 5, 0, 4096) + b'\0' * 20 + struct.pack('<I', 4)
open('aimg/init_boot.img', 'wb').write(page(h) + page(b'RAMDK'))
# vendor_boot v4: a 3-byte vendor ramdisk, no dtb, no table, a bootconfig.
bc = b'androidboot.hardware=cutf_cvm\nandroidboot.slot_suffix=_b\n'
h = b'VNDRBOOT' + struct.pack('<5I', 4, 4096, 0, 0, 3) + b'\0' * 2048 + b'\0' * 20
h += struct.pack('<II', 2128, 0) + struct.pack('<Q', 0) + struct.pack('<4I', 0, 0, 0, len(bc))
open('aimg/vendor_boot.img', 'wb').write(page(h) + page(b'VRD') + page(bc))
for n in ['boot', 'vbmeta', 'vbmeta_system', 'vbmeta_system_dlkm', 'vbmeta_vendor_dlkm', 'userdata']:
    open('aimg/%s.img' % n, 'wb').write(n.encode())
# super as an Android sparse image: 1 raw block, 1 fill block.
blk = 4096
sp = struct.pack('<IHHHHIIII', 0xed26ff3a, 1, 0, 28, 12, blk, 2, 2, 0)
sp += struct.pack('<HHII', 0xcac1, 0, 1, 12 + blk) + b'S' * blk
sp += struct.pack('<HHII', 0xcac2, 0, 1, 16) + b'\x01\x02\x03\x04'
open('aimg/super.img', 'wb').write(sp)
P
  python3 -I "$T/android/mkinitrd.py" a.initrd aimg/init_boot.img aimg/vendor_boot.img androidboot.lcd_density=240 > /dev/null &&
  python3 -I "$T/android/mkinitrd.py" a.initrd - - androidboot.serialconsole=0 > /dev/null &&
  python3 -I "$T/android/mkdisk.py" a.disk aimg > /dev/null &&
  python3 - <<'P' && ok "android: initrd and GPT disk from boot images" || bad "android image tools"
import struct, zlib
d = open('a.initrd', 'rb').read()
assert d.endswith(b'#BOOTCONFIG\n')
size, csum = struct.unpack('<II', d[-20:-12])
body = d[-20 - size:-20]
assert sum(body) & 0xffffffff == csum
assert d[:-20 - size] == b'VRD\0RAMDK\0\0\0', d[:16]
kv = dict(l.split('=', 1) for l in body.rstrip(b'\0').decode().split('\n') if l)
assert kv['androidboot.hardware'] == 'cutf_cvm'
assert kv['androidboot.slot_suffix'] == '_a'          # the recipe's entry wins
assert kv['androidboot.lcd_density'] == '240'         # then the arguments
assert kv['androidboot.serialconsole'] == '0'         # a rewrite keeps the rest
assert kv['androidboot.hw_timeout_multiplier'] == '20'
g = open('a.disk', 'rb').read()
assert g[510:512] == b'\x55\xaa' and g[512:520] == b'EFI PART'
hdr = g[512:512 + 92]
assert zlib.crc32(hdr[:16] + b'\0' * 4 + hdr[20:]) & 0xffffffff == struct.unpack('<I', hdr[16:20])[0]
ents = g[1024:1024 + 128 * 128]
assert zlib.crc32(ents) & 0xffffffff == struct.unpack('<I', hdr[88:92])[0]
parts = {}
for i in range(128):
    e = ents[128 * i:128 * i + 128]
    if e[:16] == b'\0' * 16: continue
    first, last = struct.unpack('<QQ', e[32:48])
    parts[e[56:].decode('utf-16-le').rstrip('\0')] = (first, last)
assert list(parts)[:3] == ['misc', 'frp', 'boot_a'] and 'super' in parts and 'userdata' in parts, parts
s = parts['super'][0] * 512
assert g[s:s + 4096] == b'S' * 4096 and g[s + 4096:s + 8192] == b'\x01\x02\x03\x04' * 1024
b = parts['boot_a'][0] * 512
assert g[b:b + 4] == b'boot'
alt = struct.unpack('<Q', hdr[32:40])[0]
assert g[alt * 512:alt * 512 + 8] == b'EFI PART'
P
fi
# cfhost.py, the host end of an Android guest's console ports: the sensors
# HAL's list-sensors and the OEM lock HAL's reads and writes.
mkdir -p cf
python3 -I "$T/android/cfhost.py" "$PWD/cf" > cfhost.out 2>&1 &
cfpid=$!
for i in $(seq 50); do [ -S cf/hvc19.sock ] && break; sleep 0.1; done
python3 - "$PWD/cf" <<'P' && ok "android: cfhost.py answers the sensors and OEM lock HALs" || bad "android: cfhost.py"
import socket, struct, sys
def talk(port, cmd, payload):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect('%s/hvc%d.sock' % (sys.argv[1], port))
    s.settimeout(10)
    s.sendall(struct.pack('<II', cmd, len(payload)) + payload)
    w0, n = struct.unpack('<II', s.recv(8))
    r = s.recv(n) if n else b''
    s.close()
    return w0, r
assert talk(18, 0, b'list-sensors') == (1 << 31, b'0')
assert talk(10, 1, b'\x01') == (1 << 31 | 1, b'\x01')
assert talk(10, 1, b'') == (1 << 31 | 1, b'\x01')
assert talk(10, 3, b'') == (1 << 31 | 3, b'\x00')
P
kill $cfpid 2> /dev/null; wait $cfpid 2> /dev/null

# virtio-blk (-disk): a bare-metal driver reads, writes and flushes a raw
# image; the file changes only with -disk-write.
if command -v python3 > /dev/null 2>&1; then
  python3 - <<'P'
d = bytearray(64 * 512)
for s in range(64):
    d[s * 512:(s + 1) * 512] = bytes([s]) * 512
d[0:11] = b"MVPLAT-DISK"
open("disk.img", "wb").write(d)
open("disk0.img", "wb").write(d)
P
  for e in virtio virtio64; do
    "$MVPLAT" "$E/$e.elf" -disk disk.img -q > $e.out 2>&1; rc=$?
    expect "$e: virtio-blk read, write, flush, errors and interrupts" 0 $e.out "virtio-blk: all checks passed"
  done
  cmp -s disk.img disk0.img && ok "-disk keeps the guest's writes out of the image" || bad "-disk changed the image"
  "$MVPLAT" "$E/virtio.elf" -disk disk.img -disk-write -q > vw.out 2>&1; rc=$?
  if [ $rc = 0 ] && [ "$(dd if=disk.img bs=512 skip=2 count=1 2> /dev/null | head -c 20)" = "written by the guest" ]; then
    ok "-disk-write writes to the image"
  else bad "-disk-write (exit $rc)"; fi
  printf '%s\n' '{"devices": [{"type":"finisher","base":"0x100000"},{"type":"uart16550","base":"0x10000000"},{"type":"ram","base":"0x80000000","size":"1M"},{"type":"virtio-blk","name":"vd","base":"0x10001000","irq":1,"file":"disk0.img","readonly":true}]}' > vd.json
  "$MVPLAT" -platform vd.json "$E/virtio.elf" -q -max-cycles 10000000 > vd.out 2>&1; rc=$?
  if [ $rc != 0 ] && grep -q "FAIL write sector 2" vd.out && ! grep -q "FAIL read sector 0" vd.out; then
    ok "a read-only virtio-blk from the platform file reads and refuses writes"
  else bad "read-only virtio-blk (exit $rc)"; sed 's/^/      /' vd.out; fi
fi
"$MVPLAT" "$E/virtio.elf" -disk no_such.img -q > p.out 2>&1; rc=$?
expect "-disk with a missing image" 2 p.out "cannot open the disk image"

# virtio-net (-net): a bare-metal driver asks the built-in gateway for its
# MAC address and pings it; -net-pcap records the four frames. Over -net
# dgram a peer on the host sends the frame back.
"$MVPLAT" "$E/vnet.elf" -net user -net-pcap vnet.pcap -q > vnet.out 2>&1; rc=$?
expect "virtio-net: ARP and ping to the built-in gateway" 0 vnet.out "vnet: gateway answered ARP and ping"
if command -v python3 > /dev/null 2>&1; then
  n=$(python3 -c "
import struct, sys
d = open('vnet.pcap', 'rb').read()
assert struct.unpack_from('<I', d)[0] == 0xa1b2c3d4
o, n = 24, 0
while o < len(d):
    o += 16 + struct.unpack_from('<I', d, o + 8)[0]; n += 1
print(n)" 2> /dev/null)
  [ "$n" = 4 ] && ok "-net-pcap records the frames both ways" || bad "-net-pcap: $n frames, expected 4"
  rm -f peer.sock vm.sock
  python3 "$T/echo_peer.py" "$PWD/peer.sock" "$PWD/vm.sock" > peer.out 2>&1 &
  for i in $(seq 50); do [ -S peer.sock ] && break; sleep 0.1; done
  "$MVPLAT" "$E/vnet.elf" -net "dgram:$PWD/vm.sock,$PWD/peer.sock" -q > dgram.out 2>&1; rc=$?
  wait
  expect "virtio-net over -net dgram to a peer on the host" 0 dgram.out "vnet: echo peer ok"
fi
# virtio-console (-vcon): a bare-metal driver prints through it, and -input
# arrives once the console has been quiet.
"$MVPLAT" "$E/vcon.elf" -vcon -q -input "typed line
" > vcon.out 2>&1; rc=$?
expect "virtio-console: output, and -input once the console is quiet" 0 vcon.out "^vcon: got typed line"
grep -q "^vcon: hello over virtio-console" vcon.out && ok "virtio-console output reaches the console" || bad "virtio-console output"
# virtio-console "socket": the console is a Unix stream socket a host
# program listens on; "output": its output goes to a file instead.
vcon_json() {
  cat > vs.json <<EOF
{"name": "virt32+console", "devices": [
  {"type": "finisher", "base": "0x00100000"}, {"type": "clint", "base": "0x02000000"},
  {"type": "plic", "base": "0x0c000000", "sources": 31},
  {"type": "uart16550", "name": "uart0", "base": "0x10000000", "irq": 10},
  {"type": "virtio-console", "name": "vcon", "base": "0x10001000", "irq": 1, $1},
  {"type": "ram", "name": "dram", "base": "0x80000000", "size": "16M"}]}
EOF
}
vcon_json '"socket": "vcon.sock"'
rm -f vcon.sock
python3 "$T/vcon_peer.py" "$PWD/vcon.sock" > vpeer.out 2>&1 &
for i in $(seq 50); do [ -S vcon.sock ] && break; sleep 0.1; done
"$MVPLAT" -platform vs.json "$E/vcon.elf" -q > vsock.out 2>&1; rc=$?
wait
[ "$rc" = 0 ] && ok "virtio-console socket: the guest runs to the end" || bad "virtio-console socket: exit $rc"
grep -q "^vcon: got line from the host" vpeer.out && ok "virtio-console socket: the host reads the output and types the input" || bad "virtio-console socket: $(head -c 300 vpeer.out)"
vcon_json '"output": "vcon.txt", "input": "typed\n"'
"$MVPLAT" -platform vs.json "$E/vcon.elf" -q > vfile.out 2>&1; rc=$?
grep -q "^vcon: got typed" vcon.txt && ! grep -q "^vcon:" vfile.out && ok "virtio-console output to a file" || bad "virtio-console output to a file (rc $rc)"
"$MVPLAT" "$E/vnet.elf" -net tap0 -q > p.out 2>&1; rc=$?
expect "-net with an unknown back end" 2 p.out "unknown back end 'tap0'"

# Platform files that are wrong say what is wrong.
platform_err() {
  local name=$1 json=$2 pat=$3
  printf '%s\n' "$json" > p.json
  "$MVPLAT" -platform p.json "$E/hello.elf" -q > p.out 2>&1; rc=$?
  expect "$name" 2 p.out "$pat"
}
platform_err "overlapping devices" '{"devices": [{"type":"ram","name":"a","base":"0x80000000","size":"1M"},{"type":"ram","name":"b","base":"0x80080000","size":"1M"}]}' "overlaps 'a'"
platform_err "unknown device type" '{"devices": [{"type":"gpu","base":0}]}' "unknown device type 'gpu'"
platform_err "JSON syntax" '{"devices": [}' "line 1"
platform_err "no memory for the program" '{"devices": [{"type":"ram","base":"0x1000","size":"4K"}]}' "no memory at 0x80000000"
printf '%s\n' '{"harts": 2, "devices": [{"type":"ram","base":"0x80000000","size":"0x100800"}]}' > p.json
"$MVPLAT" -platform p.json "$E/hello.elf" -q > p.out 2>&1; rc=$?
expect "several harts need page-aligned memory" 2 p.out "4 KiB boundary"
"$MVPLAT" "$E/hello.elf" -no_such_option > p.out 2>&1; rc=$?
expect "an unknown option" 2 p.out "unknown option"

# A program that waits for an interrupt nobody will send ends rather than hangs.
cat > wfi.json <<'J'
{"devices": [{"type":"ram","base":"0x80000000","size":"1M"}]}
J
"$MVPLAT" -platform wfi.json "$E/irq.elf" -q -max-cycles 100000000 > wfi.out 2>&1; rc=$?
[ $rc -ne 0 ] && ok "a program with no CLINT does not hang (exit $rc)" || bad "wfi with no interrupt source"

# The device tree made from the platform, as firmware and Linux read it.
"$MVPLAT" "$E/hello.elf" -harts 2 -disk "$E/hello.elf" -net user -vcon -dump-dtb board.dtb > dtb.out 2>&1; rc=$?
if [ $rc = 0 ] && [ "$(od -An -tx1 -N4 board.dtb | tr -d ' ')" = d00dfeed ]; then ok "-dump-dtb writes a device tree blob"
else bad "-dump-dtb (exit $rc)"; fi
# /chosen/rng-seed gives Linux its first entropy (fixed bytes by default).
"$MVPLAT" "$E/hello.elf" -rng-seed 00112233445566778899aabbccddeeff -dump-dtb seed.dtb > /dev/null 2>&1
"$MVPLAT" "$E/hello.elf" -rng-seed none -dump-dtb noseed.dtb > /dev/null 2>&1
if grep -q rng-seed board.dtb && od -An -tx1 seed.dtb | tr -d ' \n' | grep -q 00112233445566778899aabbccddeeff && ! grep -q rng-seed noseed.dtb \
   && ! "$MVPLAT" "$E/hello.elf" -rng-seed 123 -q > /dev/null 2>&1; then ok "-rng-seed sets /chosen/rng-seed (hex, none; odd hex refused)"
else bad "-rng-seed"; fi

# AArch64 (tests/vplat/a64, built by its build.sh): the built-in arm board
# is chosen from the ELF's machine.
A=$T/a64/elf
"$MVPLAT" "$A/hello.elf" -input xyz -q > a64hello.out 2>&1; rc=$?
expect "aarch64: hello and PL011 input" 0 a64hello.out "received 'xyz'"
"$MVPLAT" "$A/hello.elf" -map -q > a64map.out 2>&1; rc=$?
expect "aarch64: -map shows the arm board" 0 a64map.out "0x080a0000..0x080bffff  gicv3-redist"
"$MVPLAT" "$A/calc.elf" -q > a64calc.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q a64calc.out "$T/a64/calc.expected" > /dev/null; then ok "aarch64: integer, floating-point and NEON results match the host's"
else bad "aarch64: calc (exit $rc)"; diff a64calc.out "$T/a64/calc.expected" | sed 's/^/      /'; fi
"$MVPLAT" "$A/trap.elf" -q > a64trap.out 2>&1; rc=$?
expect "aarch64: SVC, undefined, aborts, EL0, PSCI" 0 a64trap.out "trap: all passed"
"$MVPLAT" "$A/mmu.elf" -q > a64mmu.out 2>&1; rc=$?
expect "aarch64: stage 1 translation, faults, AT, TLBI" 0 a64mmu.out "mmu: all passed"
"$MVPLAT" "$A/irq.elf" -q > a64irq.out 2>&1; rc=$?
expect "aarch64: GICv3, timers, SGI, priority mask" 0 a64irq.out "irq: all passed"
"$MVPLAT" "$A/smp.elf" -harts 4 -q > a64smp.out 2>&1; rc=$?
expect "aarch64: PSCI CPU_ON, exclusives and a spin lock on 4 processors" 0 a64smp.out "smp: all passed"
"$MVPLAT" "$A/smc.elf" -q > a64smc.out 2>&1; rc=$?
expect "aarch64: code rewritten while it runs; the decoded load and store forms" 0 a64smc.out "smc: all passed"
"$MVPLAT" "$A/smpmt.elf" -harts 4 -q > a64smpmt.out 2>&1; rc=$?
expect "aarch64: shared counters by LDXR/STXR, LDADD, CAS, CASP and a lock on 4 processors" 0 a64smpmt.out "smpmt: all passed"
"$MVPLAT" "$A/smpmt.elf" -harts 4 -mt -q > a64smpmt2.out 2>&1; rc=$?
expect "aarch64: the same with -mt (4 host threads, the host's atomics)" 0 a64smpmt2.out "smpmt: all passed"
"$MVPLAT" "$A/smp.elf" -harts 4 -mt -q > a64smp2.out 2>&1; rc=$?
expect "aarch64: PSCI, exclusives and WFE/SEV with -mt" 0 a64smp2.out "smp: all passed"
"$MVPLAT" "$A/lse.elf" -q > a64lse.out 2>&1; rc=$?
expect "aarch64: Armv8.1 atomics (LDADD .. SWP, CAS, CASP) and CRC32" 0 a64lse.out "lse: all passed"
"$MVPLAT" "$A/pac.elf" -q > a64pac.out 2>&1; rc=$?
expect "aarch64: pointer authentication (PACIA .. LDRAA, RETAA, BLRAA) and BTI on guarded pages" 0 a64pac.out "pac: all passed"
"$MVPLAT" "$A/sve.elf" -q > a64sve.out 2>&1; rc=$?
expect "aarch64: SVE2 at 128 bits: the ZEN trap, ZCR_EL1, first-faulting and non-faulting loads, WHILERW / WHILEWR" 0 a64sve.out "sve: all passed"
"$MVPLAT" "$A/sme.elf" -q > a64sme.out 2>&1; rc=$?
expect "aarch64: SME: SMEN, streaming and ZA traps, SMSTART / SMSTOP, ZA loads and stores, integer and FP outer products" 0 a64sme.out "sme: all passed"
"$MVPLAT" "$A/sme2.elf" -q > a64sme2.out 2>&1; rc=$?
expect "aarch64: SME2: ZT0, LUTI, multi-vector MOVA, ZA vector groups, counter predicates, multi-vector ops and loads" 0 a64sme2.out "sme2: all passed"
"$MVPLAT" "$A/sme2cov.elf" -q > a64sme2cov.out 2>&1; rc=$?
expect "aarch64: every SME2 encoding form decodes (about 520 forms)" 0 a64sme2cov.out "sme2cov: all passed"
"$MVPLAT" "$A/mte.elf" -q -mte > a64mte.out 2>&1; rc=$?
expect "aarch64: MTE (-mte): IRG .. SUBPS, LDG .. STZGM, DC GVA / GZVA, synchronous, asynchronous and asymmetric tag checks, TCO" 0 a64mte.out "mte: all passed"
"$MVPLAT" "$A/mte.elf" -q > a64nomte.out 2>&1; rc=$?
expect "aarch64: no MTE without -mte" 0 a64nomte.out "mte: not implemented"
# -cpu a53 / a35: the instruction-level core models (Armv8.0-A ID registers,
# own MIDR, cache geometry; later instructions UNDEFINED, hints NOPs)
"$MVPLAT" "$A/cores.elf" -q > a64cores.out 2>&1; rc=$?
expect "aarch64: the default processor has LSE and PAuth" 0 a64cores.out "pacia ran"
"$MVPLAT" "$A/cores.elf" -cpu a53 -q > a64a53.out 2>&1; rc=$?
if [ $rc = 0 ] && grep -q "midr 00000000000fa530" a64a53.out && grep -q "isar0 0000000000010000" a64a53.out \
   && grep -q "clidr 000000000a200023" a64a53.out && grep -q "ccsidr-l1d 00000000700fe01a" a64a53.out \
   && grep -q "ccsidr-l2 00000000703fe07a" a64a53.out && grep -q "lse undefined" a64a53.out \
   && grep -q "pacia undefined" a64a53.out && grep -q "hints nop" a64a53.out; then ok "aarch64: -cpu a53: Armv8.0-A ID registers, caches, LSE and PAuth UNDEFINED, hints NOPs"
else bad "aarch64: -cpu a53 (exit $rc)"; sed 's/^/      /' a64a53.out; fi
"$MVPLAT" "$A/cores.elf" -cpu a35 -q > a64a35.out 2>&1; rc=$?
if [ $rc = 0 ] && grep -q "midr 00000000000fa350" a64a35.out && grep -q "ccsidr-l2 00000000703fe03a" a64a35.out \
   && grep -q "lse undefined" a64a35.out; then ok "aarch64: -cpu a35: its MIDR and a 256 KiB 8-way L2"
else bad "aarch64: -cpu a35 (exit $rc)"; sed 's/^/      /' a64a35.out; fi
"$MVPLAT" "$A/trap.elf" -cpu a53 -q > a64a53trap.out 2>&1; rc=$?
expect "aarch64: -cpu a53 runs the exception tests" 0 a64a53trap.out "trap: all passed"
"$MVPLAT" "$A/cores.elf" -cpu a99 -q > a64nocore.out 2>&1; rc=$?
expect "aarch64: -cpu names a processor that exists" 2 a64nocore.out "no Arm processor 'a99'"
# -cpumodel a53 / a35: the cycle models. a53t's kernels give the model's
# rules in hundredths of a cycle per instruction (pair for indep2).
"$MVPLAT" -platform "$T/a64/timed.json" "$A/a53t.elf" -cpumodel a53 -q > a53t.out 2>&1; rc=$?
if [ $rc = 0 ] && [ "$(tr '\n' ' ' < a53t.out)" = "indep2 100 dep 100 load 300 mul 300 div 1200 fadd 400 fmadd 800 fdiv 2200 ldst 200 a53t: done " ]; then
  ok "a53: micro-benchmark cycle counts (dual issue, ALU, load use 3, MAC 3, SDIV 12, FP 4, FMA 8, FDIV 22, one memory pipe)"
else bad "a53: micro-benchmarks (exit $rc)"; sed 's/^/      /' a53t.out; fi
"$MVPLAT" -platform "$T/a64/timed.json" "$A/a53t.elf" -cpumodel a35 -q > a35t.out 2>&1; rc=$?
expect "a35: its FDIV D is 29 cycles" 0 a35t.out "fdiv 2900"
"$MVPLAT" -platform "$T/a64/timed.json" "$A/a53t.elf" -cpumodel a53,loaduse=2,fmalat=6 -q > a53s.out 2>&1; rc=$?
expect "a53: a setting changes the timing (loaduse=2)" 0 a53s.out "load 200"
grep -q "fmadd 600" a53s.out && ok "a53: fmalat=6" || bad "a53: fmalat=6 ignored"
"$MVPLAT" -platform "$T/a64/timed.json" "$A/a53t.elf" -cpu a53 -q > a53f.out 2>&1; rc=$?
expect "aarch64: without -cpumodel every instruction is one cycle" 0 a53f.out "fdiv 100"
# The a7 (Armv7-A, 32-bit; tests/vplat/a32, built by its build.sh): the
# privileged AArch32 state on the bare board, then the AArch32 cycle model.
A7=$T/a32/elf
"$MVPLAT" "$A7/a7sys.elf" -q > a7sys.out 2>&1; rc=$?
expect "a7: modes, banked registers, exceptions, short-descriptor and LPAE translation, FPEXC" 0 a7sys.out "a7sys: all checks passed"
"$MVPLAT" "$A7/a7sys.elf" -cpumodel a7 -q > a7sysm.out 2>&1; rc=$?
expect "a7: the same under -cpumodel a7" 0 a7sysm.out "a7sys: all checks passed"
"$MVPLAT" -platform "$T/a32/timed7.json" "$A7/a7t.elf" -cpumodel a7 -q > a7t.out 2>&1; rc=$?
if [ $rc = 0 ] && [ "$(tr '\n' ' ' < a7t.out)" = "indep2 100 dep 100 load 300 mul 300 div 1200 fadd 400 fmla 800 fdiv 3200 ldst 200 tdep 100 a7t: done " ]; then
  ok "a7: micro-benchmark cycle counts (dual issue, ALU, load use 3, MUL 3, SDIV 12, VFP 4, VMLA 8, VDIV 32, one memory pipe, T32)"
else bad "a7: micro-benchmarks (exit $rc)"; sed 's/^/      /' a7t.out; fi
"$MVPLAT" "$A/hello.elf" -cpu a7 -q > a7a64.out 2>&1; rc=$?
expect "-cpu a7 refuses an AArch64 program" 2 a7a64.out "is a 32-bit (Armv7-A) processor"
"$MVPLAT" "$A7/a7sys.elf" -cpu a53 -q > a53a32.out 2>&1; rc=$?
expect "a 32-bit Arm program needs -cpu a7" 2 a53a32.out "runs on -cpu a7"
for r in 1 2; do
  "$MVPLAT" "$A/smp.elf" -harts 4 -cpumodel a53 -cpumodel-stats a53smp$r.txt -q > a53smp$r.out 2>&1; rc=$?
  expect "a53: 4 cores, PSCI, exclusives and a spin lock through the shared L2 (run $r)" 0 a53smp$r.out "smp: all passed"
done
cmp -s a53smp1.txt a53smp2.txt && grep -q "snoops [1-9]" a53smp1.txt && ok "a53: the same run twice, with snoops between the cores" \
  || bad "a53: runs differ or no coherence traffic"
"$MVPLAT" "$A/lse.elf" -cpumodel a53 -q > a53lse.out 2>&1; rc=$?
expect "a53: the cycle model implies -cpu a53 (LSE UNDEFINED)" 1 a53lse.out "esr 0000000002000000"
"$MVPLAT" "$A/lse.elf" -cpumodel a53 -cpu default -q > a53lse2.out 2>&1; rc=$?
expect "a53: -cpu default keeps the full processor under the a53 timing" 0 a53lse2.out "lse: all passed"
"$MVPLAT" "$A/hello.elf" -cpumodel xj-e2 -q > a64xj.out 2>&1; rc=$?
expect "aarch64: xj-e2 is a RISC-V model" 2 a64xj.out "xj-e2 is a RISC-V model"
"$MVPLAT" "$E/hello.elf" -cpumodel a53 -q > rva53.out 2>&1; rc=$?
expect "RISC-V: a53 is an AArch64 model" 2 rva53.out "a53 is an AArch64 model"
# x86-64 (tests/vplat/x86, built by its build.sh): the built-in PC is chosen
# from the ELF's machine. alu.expected is the host processor's own results.
X=$T/x86/elf
"$MVPLAT" "$X/hello.elf" -input xyz -q > x86hello.out 2>&1; rc=$?
expect "x86-64: hello on COM1 and its input" 0 x86hello.out "received 'xyz'"
"$MVPLAT" "$X/hello.elf" -map -q > x86map.out 2>&1; rc=$?
expect "x86-64: -map shows the PC" 0 x86map.out "ioapic"
"$MVPLAT" "$X/alu.elf" -q > x86alu.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q x86alu.out "$T/x86/alu.expected" > /dev/null; then ok "x86-64: integer, SSE to SSE4.2 and x87 results match the host's (736 instructions, 35000 cases)"
else bad "x86-64: alu (exit $rc)"; diff x86alu.out "$T/x86/alu.expected" | head -20 | sed 's/^/      /'; fi
MVPLAT_X86_NOCACHE=1 "$MVPLAT" "$X/alu.elf" -q > x86alu2.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q x86alu2.out "$T/x86/alu.expected" > /dev/null; then ok "x86-64: the same without the decoded-instruction cache"
else bad "x86-64: alu without the cache (exit $rc)"; fi
MVPLAT_X86_NOJIT=1 "$MVPLAT" "$X/alu.elf" -q > x86alu3.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q x86alu3.out "$T/x86/alu.expected" > /dev/null; then ok "x86-64: the same without the translator"
else bad "x86-64: alu without the translator (exit $rc)"; fi
# AVX, AVX2, FMA, F16C, BMI1 and BMI2 (the VEX encodings, 128 and 256 bits):
# avx.expected is the host processor's results, as for alu
"$MVPLAT" "$X/avx.elf" -q > x86avx.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q x86avx.out "$T/x86/avx.expected" > /dev/null; then ok "x86-64: AVX, AVX2, FMA, F16C, BMI1 and BMI2 results match the host's ($(grep -c . "$T/x86/avx.expected") instruction forms)"
else bad "x86-64: avx (exit $rc)"; diff x86avx.out "$T/x86/avx.expected" | head -20 | sed 's/^/      /'; fi
MVPLAT_X86_NOJIT=1 "$MVPLAT" "$X/avx.elf" -q > x86avx2.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q x86avx2.out "$T/x86/avx.expected" > /dev/null; then ok "x86-64: the same without the translator"
else bad "x86-64: avx without the translator (exit $rc)"; fi
# MMX: mvplat's results against the host's (mmx.expected), with and without the translator
"$MVPLAT" "$X/mmx.elf" -q > x86mmx.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q x86mmx.out "$T/x86/mmx.expected" > /dev/null; then ok "x86-64: MMX results match the host's ($(grep -vc done "$T/x86/mmx.expected") instruction forms)"
else bad "x86-64: mmx (exit $rc)"; diff x86mmx.out "$T/x86/mmx.expected" | head -20 | sed 's/^/      /'; fi
MVPLAT_X86_NOJIT=1 "$MVPLAT" "$X/mmx.elf" -q > x86mmx2.out 2>&1; rc=$?
if [ $rc = 0 ] && diff -q x86mmx2.out "$T/x86/mmx.expected" > /dev/null; then ok "x86-64: MMX without the translator"
else bad "x86-64: mmx without the translator (exit $rc)"; fi
"$MVPLAT" "$X/jit.elf" -q > x86jit.out 2>&1; rc=$?
expect "x86-64 translator: interpreted and translated results agree, faults in a block, code rewritten in its block" 0 x86jit.out "jit: all passed"
MVPLAT_X86_NOJIT=1 "$MVPLAT" "$X/jit.elf" -q > x86jit2.out 2>&1
if diff -q x86jit.out x86jit2.out > /dev/null; then ok "x86-64: the translator's results are the interpreter's"
else bad "x86-64: translated and interpreted runs differ"; diff x86jit.out x86jit2.out | head -5 | sed 's/^/      /'; fi
# a Darwin kernel's boot: a tiny Mach-O stands in for XNU and checks the
# boot_args, the EFI system table and the device tree the loader leaves
if command -v python3 > /dev/null 2>&1 && python3 "$T/x86/mkmacho.py" x86k.macho; then
  "$MVPLAT" -kernel x86k.macho -append "xnu-args-ok" -q -max-cycles 1000000 < /dev/null > x86macho.out 2>&1; rc=$?
  if [ $rc = 0 ] && grep -q "^xnu-args-ok" x86macho.out && grep -q "^K" x86macho.out; then
    ok "x86-64: a Mach-O kernel starts in 32-bit protected mode with boot_args, EFI tables and a device tree"
  else bad "x86-64: Mach-O kernel loader (exit $rc)"; sed 's/^/      /' x86macho.out | head; fi
fi
"$MVPLAT" "$X/trap.elf" -q > x86trap.out 2>&1; rc=$?
expect "x86-64: #DE #UD #BP #GP #PF (CR2, error codes, NX, WP), IST, ring 3, SYSCALL and INT, rewritten code" 0 x86trap.out "trap: all passed"
"$MVPLAT" "$X/irq.elf" -q > x86irq.out 2>&1; rc=$?
expect "x86-64: local APIC timer (periodic, one-shot, TSC deadline), IPIs, TPR, PIT and HPET through the I/O APIC, x2APIC" 0 x86irq.out "irq: all passed"
"$MVPLAT" "$X/smp.elf" -harts 4 -q > x86smp.out 2>&1; rc=$?
expect "x86-64: INIT and STARTUP to real mode and long mode, LOCK XADD, a spin lock, CMPXCHG16B, IPIs on 4 processors" 0 x86smp.out "smp: all passed"
"$MVPLAT" "$X/smp.elf" -harts 4 -mt -q > x86smp2.out 2>&1; rc=$?
expect "x86-64: the same with -mt (host threads, the host's atomics)" 0 x86smp2.out "smp: all passed"
"$MVPLAT" "$X/pc.elf" -q > x86pc.out 2>&1; rc=$?
expect "x86-64: the 8259s through LINT0 (PIT, HPET on the slave), PCI configuration through 0xcf8 and ECAM, fw_cfg with DMA" 0 x86pc.out "pc: all passed"
MVPLAT_X86_NOJIT=1 "$MVPLAT" "$X/pc.elf" -q > x86pc2.out 2>&1; rc=$?
expect "x86-64: the same without the translator" 0 x86pc2.out "pc: all passed"
# UEFI firmware (EDK2's OVMF, the distribution's or $MVPLAT_X86_OVMF): from
# the reset vector to the UEFI shell on COM1
OVMF=${MVPLAT_X86_OVMF:-}
for f in /usr/share/ovmf/OVMF.fd /usr/share/OVMF/OVMF.fd /usr/share/qemu/OVMF.fd; do
  [ -z "$OVMF" ] && [ -f "$f" ] && OVMF=$f
done
if [ -n "$OVMF" ]; then
  "$MVPLAT" -bios "$OVMF" -q -max-cycles 9000000000 -keys-at "7:ver
" < /dev/null > x86ovmf.out 2>&1; rc=$?
  if grep -aq "UEFI Interactive Shell" x86ovmf.out; then ok "x86-64: OVMF (UEFI) starts at the reset vector and reaches the UEFI shell"
  else bad "x86-64: OVMF (exit $rc)"; tail -c 1500 x86ovmf.out | sed 's/^/      /'; fi
  [ "$(grep -ac "UEFI Interactive Shell" x86ovmf.out)" -ge 2 ] && ok "x86-64: the UEFI shell runs 'ver' typed on the PS/2 keyboard" ||
    bad "x86-64: PS/2 keys to the UEFI shell"
  # named keys: "echo AC", the left arrow, a shifted "b" between them
  "$MVPLAT" -bios "$OVMF" -q -max-cycles 9000000000 -keys-at "8:echo AC{left}{shift+b}{enter}" < /dev/null > x86keys.out 2>&1
  grep -aq "ABC" x86keys.out && ok "x86-64: -keys-at named keys (an arrow, Shift) edit a UEFI shell line" ||
    { bad "x86-64: named keys"; tail -c 600 x86keys.out | sed 's/^/      /'; }
  # -vnc: a VNC client sees the firmware's picture and types into its shell
  if command -v python3 > /dev/null; then
    VPORT=$((20000 + RANDOM % 20000))
    "$MVPLAT" -bios "$OVMF" -q -max-cycles 200000000000 -vnc "$VPORT" < /dev/null > x86vnc.out 2>&1 &
    VPID=$!
    timeout 300 python3 "$T/vnc-client.py" "$VPORT" "echo VncTyped" 240 x86vnc.out > x86vnc.client 2>&1; vrc=$?
    kill "$VPID" 2> /dev/null; wait "$VPID" 2> /dev/null
    if [ $vrc = 0 ] && grep -q "lit pixels" x86vnc.client && sed 's/\x1b\[[0-9;]*[A-Za-z]//g' x86vnc.out | grep -aq "^VncTyped"; then
      ok "x86-64: -vnc serves the display to a VNC client (RFB 3.8, Raw, DesktopSize, 16-bit) and takes its keys"
    else bad "x86-64: -vnc (client exit $vrc)"; cat x86vnc.client | sed 's/^/      /'; tail -c 600 x86vnc.out | sed 's/^/      /'; fi
  fi
  # a FAT disk on the SATA controller with startup.nsh, which the shell runs;
  # a CD on the last port; the GOP picture
  printf 'echo SATA-FAT-OK\r\ntype fs0:\\hello.txt\r\nreset -s\r\n' > startup.nsh
  printf 'read from the SATA disk\r\n' > hello.txt
  head -c 2097152 /dev/zero > x86cd.iso
  if command -v python3 > /dev/null 2>&1 && python3 "$T/x86/mkfat.py" x86fat.img STARTUP.NSH=startup.nsh HELLO.TXT=hello.txt; then
    "$MVPLAT" -bios "$OVMF" -q -max-cycles 15000000000 -sata x86fat.img -cdrom x86cd.iso -screen x86gop.ppm < /dev/null > x86sata.out 2>&1; rc=$?
    if [ $rc = 0 ] && grep -aq "^read from the SATA disk" x86sata.out; then
      ok "x86-64: OVMF reads a FAT disk on the AHCI controller, runs its startup.nsh and powers off"
    else bad "x86-64: AHCI disk under OVMF (exit $rc)"; tail -c 1500 x86sata.out | sed 's/^/      /'; fi
    if [ "$(head -c 16 x86gop.ppm 2>/dev/null | tr '\n' ' ')" = "P6 1280 800 255 " ] && [ "$(tail -c +17 x86gop.ppm | tr -d '\000' | wc -c)" -gt 1000 ]; then
      ok "x86-64: the display adapter gives OVMF a GOP; its picture is written with -screen"
    else bad "x86-64: the GOP picture"; fi
    # the same FAT disk as an NVMe namespace
    "$MVPLAT" -bios "$OVMF" -q -max-cycles 15000000000 -nvme x86fat.img < /dev/null > x86nvme.out 2>&1; rc=$?
    if [ $rc = 0 ] && grep -aq "^read from the SATA disk" x86nvme.out; then
      ok "x86-64: OVMF reads the FAT disk on an NVMe controller (-nvme) and runs its startup.nsh"
    else bad "x86-64: NVMe disk under OVMF (exit $rc)"; tail -c 1500 x86nvme.out | sed 's/^/      /'; fi
    # booting a UEFI application from a CD (El Torito) and from the NVMe
    # disk's \EFI\BOOT\BOOTX64.EFI; it prints and shuts the machine down
    python3 "$T/x86/mkefi.py" x86boot.efi EFI-APP-OK && python3 "$T/x86/mkfat.py" x86esp.img EFI/BOOT/BOOTX64.EFI=x86boot.efi &&
      python3 "$T/x86/mkiso.py" x86boot.iso x86esp.img
    "$MVPLAT" -bios "$OVMF" -q -max-cycles 15000000000 -cdrom x86boot.iso < /dev/null > x86cdboot.out 2>&1; rc=$?
    if [ $rc = 0 ] && grep -aq "DVD-ROM" x86cdboot.out && grep -aq "^EFI-APP-OK" x86cdboot.out; then
      ok "x86-64: OVMF boots a UEFI application from a CD (El Torito) on the SATA CD drive"
    else bad "x86-64: CD boot (exit $rc)"; tail -c 1500 x86cdboot.out | sed 's/^/      /'; fi
    "$MVPLAT" -bios "$OVMF" -q -max-cycles 15000000000 -nvme x86esp.img < /dev/null > x86nvboot.out 2>&1; rc=$?
    if [ $rc = 0 ] && grep -aq "NVME DISK" x86nvboot.out && grep -aq "^EFI-APP-OK" x86nvboot.out; then
      ok "x86-64: OVMF boots \\EFI\\BOOT\\BOOTX64.EFI from an NVMe disk"
    else bad "x86-64: NVMe boot (exit $rc)"; tail -c 1500 x86nvboot.out | sed 's/^/      /'; fi
    # the SMBIOS tables (fw_cfg etc/smbios/*) as the UEFI shell shows them
    printf 'smbiosview -t 1\r\nsmbiosview -t 4\r\nsmbiosview -t 17\r\nreset -s\r\n' > startup.nsh
    python3 "$T/x86/mkfat.py" x86sm.img STARTUP.NSH=startup.nsh
    "$MVPLAT" -bios "$OVMF" -q -max-cycles 20000000000 -harts 2 -sata x86sm.img < /dev/null > x86sm.raw 2>&1; rc=$?
    tr -d '\r' < x86sm.raw > x86sm.out
    if [ $rc = 0 ] && grep -aq "_SM3_" x86sm.out && grep -aq "ProductName: mvplat x86-64 PC" x86sm.out &&
       grep -aq "Socket Designation: CPU 1" x86sm.out && grep -aq "Processor Version: MvplatX86CPU" x86sm.out &&
       grep -aq "Device Locator: DIMM 0" x86sm.out; then
      ok "x86-64: SMBIOS 3.0 tables (system, a processor per CPU, memory) reach the firmware"
    else bad "x86-64: SMBIOS (exit $rc)"; tail -c 1500 x86sm.out | sed 's/^/      /'; fi
    # a reset restarts the firmware: the first boot sets a UEFI variable and
    # leaves a file on the disk, then resets; the second finds both
    G=7d3e5c1a-2b4f-4c6d-9e8f-0a1b2c3d4e5f
    printf 'if exist fs0:\\mark.txt then\r\n  echo SECOND-BOOT\r\n  setvar MvTest -guid %s\r\n  reset -s\r\nendif\r\nsetvar MvTest -guid %s -nv -bs =4D56504C4154\r\necho x > fs0:\\mark.txt\r\nreset\r\n' $G $G > startup.nsh
    python3 "$T/x86/mkfat.py" x86rb.img STARTUP.NSH=startup.nsh
    "$MVPLAT" -bios "$OVMF" -max-cycles 30000000000 -sata x86rb.img < /dev/null > x86rb.out 2>&1; rc=$?
    if [ $rc = 0 ] && grep -aq "the system resets" x86rb.out && grep -aq "^SECOND-BOOT" x86rb.out; then
      ok "x86-64: a reset restarts the firmware (the disk's writes kept)"
    else bad "x86-64: reboot (exit $rc)"; tail -c 1500 x86rb.out | sed 's/^/      /'; fi
    grep -aq "^4D 56 50 4C 41 54" x86rb.out && ok "x86-64: a UEFI variable in the flash lasts across the reset" || bad "x86-64: UEFI variable across a reset"
    # OVMF_CODE with a variable store file (-bios-vars): kept from one run to the next
    CODE=$(dirname "$OVMF")/../OVMF/OVMF_CODE_4M.fd; VARS=$(dirname "$OVMF")/../OVMF/OVMF_VARS_4M.fd
    if [ -f "$CODE" ] && [ -f "$VARS" ]; then
      cp "$VARS" x86vars.fd
      printf 'setvar MvTest -guid %s -nv -bs =4D56504C4154\r\nreset -s\r\n' $G > startup.nsh; python3 "$T/x86/mkfat.py" x86v1.img STARTUP.NSH=startup.nsh
      printf 'setvar MvTest -guid %s\r\nreset -s\r\n' $G > startup.nsh; python3 "$T/x86/mkfat.py" x86v2.img STARTUP.NSH=startup.nsh
      "$MVPLAT" -bios "$CODE" -bios-vars x86vars.fd -q -max-cycles 30000000000 -sata x86v1.img < /dev/null > x86v1.out 2>&1
      "$MVPLAT" -bios "$CODE" -bios-vars x86vars.fd -q -max-cycles 30000000000 -sata x86v2.img < /dev/null > x86v2.out 2>&1; rc=$?
      grep -aq "^4D 56 50 4C 41 54" x86v2.out && ok "x86-64: OVMF_CODE with -bios-vars keeps a UEFI variable from one run to the next" ||
        { bad "x86-64: -bios-vars (exit $rc)"; tail -c 1500 x86v2.out | sed 's/^/      /'; }
    fi
  fi
else
  echo "skip  x86-64 UEFI: install ovmf or set MVPLAT_X86_OVMF"
fi

# Every block translated to host code at its first run (MVPLAT_JIT_HOT=1):
# the same results and the same instruction counts as with -nojit.
jitok=1
for t in calc trap mmu irq smc lse pac sve sme sme2; do
  MVPLAT_JIT_HOT=1 "$MVPLAT" "$A/$t.elf" > a64jit-$t.out 2>&1 || jitok=0
  "$MVPLAT" "$A/$t.elf" -nojit > a64nojit-$t.out 2>&1 || jitok=0
  [ "$(sed 's/ in [0-9.]* s.*//' a64jit-$t.out)" = "$(sed 's/ in [0-9.]* s.*//' a64nojit-$t.out)" ] || { jitok=0; echo "      $t differs"; }
done
MVPLAT_JIT_HOT=1 "$MVPLAT" "$A/smpmt.elf" -harts 4 -mt -q > a64jit-smpmt.out 2>&1 && grep -q "smpmt: all passed" a64jit-smpmt.out || jitok=0
MVPLAT_JIT_HOT=1 "$MVPLAT" "$A/mte.elf" -mte > a64jit-mte.out 2>&1 || jitok=0
"$MVPLAT" "$A/mte.elf" -mte -nojit > a64nojit-mte.out 2>&1 || jitok=0
[ "$(sed 's/ in [0-9.]* s.*//' a64jit-mte.out)" = "$(sed 's/ in [0-9.]* s.*//' a64nojit-mte.out)" ] || { jitok=0; echo "      mte differs"; }
[ $jitok = 1 ] && ok "aarch64: translated to host code, the same results and instruction counts as -nojit" ||
  bad "aarch64: translated blocks differ from -nojit"
MVPLAT_NO_DECODE=1 "$MVPLAT" "$A/smc.elf" -q > a64smc2.out 2>&1; rc=$?
expect "aarch64: the same with nothing decoded ahead (MVPLAT_NO_DECODE)" 0 a64smc2.out "smc: all passed"
"$MVPLAT" "$A/hello.elf" -bios "$A/hello.elf" -q > a64bios.out 2>&1; rc=$?
expect "aarch64: -bios is refused" 2 a64bios.out "bios"
# Random instruction blocks against QEMU's user-mode emulator, run as a
# separate program (when qemu-aarch64, clang and ld.lld are installed).
QEMU_A64=$(command -v qemu-aarch64 || command -v qemu-aarch64-static || true)
if [ -n "$QEMU_A64" ] && command -v clang > /dev/null 2>&1 && command -v ld.lld > /dev/null 2>&1; then
  if bash "$T/a64/difftest/difftest.sh" "$MVPLAT" "$QEMU_A64" difftest 1 1500 4 > difftest.out 2>&1; then
    ok "aarch64: 1500 random integer, NEON and floating-point blocks agree with qemu-aarch64"
  else bad "aarch64: random blocks differ from qemu-aarch64"; tail -30 difftest.out | sed 's/^/      /'; fi
  if MVPLAT_JIT_HOT=1 bash "$T/a64/difftest/difftest.sh" "$MVPLAT" "$QEMU_A64" difftest-jit 2 500 4 > difftest-jit.out 2>&1; then
    ok "aarch64: 500 random blocks translated to host code agree with qemu-aarch64"
  else bad "aarch64: translated random blocks differ from qemu-aarch64"; tail -30 difftest-jit.out | sed 's/^/      /'; fi
  if SVE=1 bash "$T/a64/difftest/difftest.sh" "$MVPLAT" "$QEMU_A64" difftest-sve 41 800 8 > difftest-sve.out 2>&1; then
    ok "aarch64: 800 random SVE / SVE2 blocks (integer, predicates, loads and stores, gathers, floating point) agree with qemu-aarch64"
  else bad "aarch64: random SVE blocks differ from qemu-aarch64"; tail -30 difftest-sve.out | sed 's/^/      /'; fi
  if SME=1 bash "$T/a64/difftest/difftest.sh" "$MVPLAT" "$QEMU_A64" difftest-sme 51 800 8 > difftest-sme.out 2>&1; then
    ok "aarch64: 800 random blocks in streaming mode (SME outer products, MOVA, tile loads and stores, streaming SVE) agree with qemu-aarch64"
  else bad "aarch64: random SME blocks differ from qemu-aarch64"; tail -30 difftest-sme.out | sed 's/^/      /'; fi
  if bash "$T/a64/difftest/fa64.sh" "$MVPLAT" "$QEMU_A64" difftest-fa64 7 4000 > difftest-fa64.out 2>&1; then
    ok "aarch64: the instructions illegal in streaming mode without FA64 (SMTC 1) are the ones qemu-aarch64 refuses"
  else bad "aarch64: streaming-mode legality differs from qemu-aarch64"; tail -30 difftest-fa64.out | sed 's/^/      /'; fi
else
  echo "skip  aarch64 random blocks: needs qemu-aarch64, clang and ld.lld"
fi
if command -v dtc > /dev/null 2>&1; then
  dtc -I dtb -O dts board.dtb > board.dts 2> dtc.err; rc=$?
  if [ $rc = 0 ] && ! [ -s dtc.err ] && grep -q 'cpu@1' board.dts && grep -q 'riscv,sv32' board.dts &&
     grep -q 'ns16550a' board.dts && grep -q 'riscv,plic0' board.dts && grep -q 'syscon-poweroff' board.dts && grep -q 'virtio,mmio' board.dts; then
    ok "the device tree decompiles cleanly with dtc and has the harts and devices"
  else bad "dtc on the device tree"; cat dtc.err; fi
fi
"$MVPLAT" "$E/hello.elf" -initrd x > p.out 2>&1; rc=$?
expect "-initrd without -kernel" 2 p.out "need -kernel or -bios"

# OpenSBI (the distribution's fw_dynamic) starts a supervisor-mode payload;
# the payload starts the other harts through SBI HSM and shuts down via SRST.
BIOS=${MVPLAT_BIOS:-}
for b in /usr/lib/riscv64-linux-gnu/opensbi/generic/fw_dynamic.elf /usr/share/opensbi/lp64/generic/firmware/fw_dynamic.elf; do
  [ -z "$BIOS" ] && [ -f "$b" ] && BIOS=$b
done
if [ -n "$BIOS" ]; then
  for n in 1 4; do
    "$MVPLAT" -bios "$BIOS" -kernel "$E/sbi64.elf" -harts $n -q > sbi$n.out 2>&1; rc=$?
    expect "OpenSBI boots an S-mode payload on $n hart(s)" 0 sbi$n.out "sbi: harts running: $n"
    grep -q "sbi: PASS" sbi$n.out || bad "S-mode payload on $n hart(s) did not pass"
  done
  grep -q "Platform Name *: minisim mvplat" sbi1.out && ok "OpenSBI read the platform's device tree" || bad "OpenSBI platform name"
else
  echo "skip  OpenSBI tests: no fw_dynamic.elf (apt install opensbi, or set MVPLAT_BIOS)"
fi

# A stock Linux kernel to user space and power-off (tests/vplat/get-linux.sh
# fetches one): MVPLAT_LINUX_KERNEL=.../Image.
if [ -n "${MVPLAT_LINUX_KERNEL:-}" ] && [ -n "$BIOS" ]; then
  printf '%s\n' '{"devices": [{"type":"finisher","base":"0x100000"},{"type":"clint","base":"0x2000000"},{"type":"plic","base":"0xc000000"},{"type":"uart16550","base":"0x10000000","irq":10},{"type":"ram","base":"0x80000000","size":"512M"}]}' > linux.json
  "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd "$E/initramfs64.cpio" \
    -append "console=ttyS0 rdinit=/init" -harts 2 -parallel -q > linux.out 2>&1; rc=$?
  expect "Linux boots to /init on 2 harts in parallel rounds and powers off" 0 linux.out "mvplat-init: powering off"
  "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd "$E/initramfs64.cpio" \
    -append "console=ttyS0 rdinit=/init" -harts 4 -q > linux_serial.out 2>&1; rc=$?
  expect "Linux on 4 harts (taking turns, the default)" 0 linux_serial.out "mvplat-init: powering off"
  grep -q "smp: Brought up 1 node, 4 CPUs" linux_serial.out && ok "Linux -serial brought up 4 harts" || bad "Linux -serial SMP bring-up"
  "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd "$E/initramfs64.cpio" \
    -append "console=ttyS0 rdinit=/init" -harts 4 -mt -q > linux_mt.out 2>&1; rc=$?
  expect "Linux on 4 harts with -mt (a thread each, one shared translator)" 0 linux_mt.out "mvplat-init: powering off"
  grep -q "smp: Brought up 1 node, 4 CPUs" linux_mt.out && ok "Linux -mt brought up 4 harts" || bad "Linux -mt SMP bring-up"
  # The whole boot on the xj-e2 timing model: 4 cores, every instruction
  # timed (about 40 s).
  "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd "$E/initramfs64.cpio" \
    -append "console=ttyS0 rdinit=/init" -harts 4 -mhz 1200 -cpumodel xj-e2 -cpumodel-stats linux_tm.txt -q > linux_tm.out 2>&1; rc=$?
  expect "Linux on 4 xj-e2 cores, cycle by cycle" 0 linux_tm.out "mvplat-init: powering off"
  [ "$(grep -c "^xj-e2 core.*IPC" linux_tm.txt)" = 4 ] && ok "xj-e2 counted all 4 cores under Linux" || bad "xj-e2 statistics under Linux"
  grep -q "^Linux version" linux.out && grep -q "smp: Brought up 1 node, 2 CPUs" linux.out &&
    ok "Linux brought up both harts and printed /proc/version" || bad "Linux SMP bring-up"
  # An rv64gc user space (floating point included): BusyBox's shell runs
  # what is typed on the console once the kernel's driver is up.
  if [ -n "${MVPLAT_BUSYBOX:-}" ] && command -v python3 > /dev/null 2>&1; then
    python3 "$T/mkcpio.py" bb.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin d:mnt "f:bin/busybox:$MVPLAT_BUSYBOX" \
      "f:init:$T/busybox_init.sh" "f:bin/vec:$E/vec_linux64"
    "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd bb.cpio \
      -append "console=ttyS0 rdinit=/init quiet" -harts 2 -q \
      -input "echo typed \$((6*7)); busybox printf '%.3f\n' 3.14159; poweroff -f
" > bb.out 2>&1; rc=$?
    expect "BusyBox shell on Linux: rv64gc user space and console input" 0 bb.out "^typed 42"
    grep -q "^3.142" bb.out && ok "floating point in user space (printf %.3f)" || bad "user-space floating point"
    # A disk: Linux's virtio-blk driver on -disk, an ext4 file system made
    # here (mkfs.ext4 -d), mounted, read and written back to the image; then
    # the same kind of disk as the root file system, with no initramfs.
    if command -v mkfs.ext4 > /dev/null 2>&1 && command -v debugfs > /dev/null 2>&1; then
      rm -rf fsroot; mkdir -p fsroot; echo "hello from the disk" > fsroot/hello.txt
      mkfs.ext4 -q -F -d fsroot data.img 8M > /dev/null 2>&1
      "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd bb.cpio \
        -append "console=ttyS0 rdinit=/init quiet" -disk data.img -disk-write -q \
        -input "mount -t devtmpfs d /dev; mount /dev/vda /mnt; cat /mnt/hello.txt; echo written > /mnt/new.txt; umount /mnt; poweroff -f
" > ext4.out 2>&1; rc=$?
      expect "Linux mounts an ext4 disk on virtio-blk and reads a file" 0 ext4.out "^hello from the disk"
      [ "$(debugfs -R 'cat /new.txt' data.img 2> /dev/null)" = written ] &&
        ok "a file Linux wrote is in the image (-disk-write)" || bad "the file Linux wrote is not in the image"
      rm -rf rootfs; mkdir -p rootfs/bin rootfs/dev rootfs/proc
      cp "$MVPLAT_BUSYBOX" rootfs/bin/busybox; ln -s busybox rootfs/bin/sh
      mkfs.ext4 -q -F -d rootfs root.img 16M > /dev/null 2>&1
      "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -disk root.img -q \
        -append "console=ttyS0 root=/dev/vda rw init=/bin/sh quiet" \
        -input "/bin/busybox echo root on disk: \$(/bin/busybox ls /bin); /bin/busybox poweroff -f
" > rootfs.out 2>&1; rc=$?
      expect "Linux boots with its root file system on virtio-blk" 0 rootfs.out "^root on disk: busybox sh"
      # The same disk behind a PCIe host: Linux's pci-host-generic finds the
      # device, assigns its BAR, and virtio-pci drives it with INTx.
      printf '%s\n' '{"devices": [{"type":"finisher","base":"0x100000"},{"type":"clint","base":"0x2000000"},{"type":"plic","base":"0xc000000","sources":95},{"type":"uart16550","base":"0x10000000","irq":10},{"type":"ram","base":"0x80000000","size":"512M"},{"type":"pcie","base":"0x30000000","irq":32,"devices":[{"type":"virtio-blk","file":"data.img"}]}]}' > linux_pci.json
      "$MVPLAT" -platform linux_pci.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd bb.cpio \
        -append "console=ttyS0 rdinit=/init quiet" -q \
        -input "mount -t devtmpfs d /dev; cat /sys/bus/pci/devices/0000:00:01.0/vendor; mount /dev/vda /mnt; cat /mnt/hello.txt; poweroff -f
" > pcidisk.out 2>&1; rc=$?
      expect "Linux mounts a virtio-blk disk behind the PCIe host" 0 pcidisk.out "^hello from the disk"
      grep -q "^0x1af4" pcidisk.out && ok "Linux enumerated the virtio device at 00:01.0" || bad "PCI enumeration under Linux"
    else
      echo "skip  ext4 disk: no mkfs.ext4 and debugfs (e2fsprogs)"
    fi
    # Sv48: with the device tree offering it, Linux pages with 4 levels.
    "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd bb.cpio -q \
      -append "console=ttyS0 rdinit=/init quiet" -mmu sv48 -input "grep -m1 mmu /proc/cpuinfo; poweroff -f
" > sv48.out 2>&1; rc=$?
    expect "Linux runs with Sv48 paging (-mmu sv48)" 0 sv48.out "^mmu.*: sv48"
    # Vector code in three processes at once on one hart: Linux turns the
    # vector unit on for each and switches their vector registers.
    "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd bb.cpio -q \
      -append "console=ttyS0 rdinit=/init quiet" -input "grep -m1 isa /proc/cpuinfo; /bin/vec & /bin/vec & /bin/vec; wait; poweroff -f
" > vlinux.out 2>&1; rc=$?
    expect "Linux runs vector code in three processes" 0 vlinux.out "^isa.*: rv64imafdcv_"
    [ "$(grep -c '51 of 51 kernel runs agree under Linux' vlinux.out)" = 3 ] &&
      ok "each process's vector results agree with its scalar ones" || { bad "vector code under Linux"; sed 's/^/      /' vlinux.out; }
    # A network: Linux's virtio-net driver brings eth0 up and pings the
    # built-in gateway.
    "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd bb.cpio -q \
      -append "console=ttyS0 rdinit=/init quiet" -net user \
      -input "ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up; ping -c 2 10.0.2.2; poweroff -f
" > net.out 2>&1; rc=$?
    expect "Linux pings the gateway over virtio-net" 0 net.out "2 packets transmitted, 2 packets received"
    # Linux's console on virtio-console (hvc0) instead of the 16550.
    "$MVPLAT" -platform linux.json -bios "$BIOS" -kernel "$MVPLAT_LINUX_KERNEL" -initrd bb.cpio -q \
      -append "console=hvc0 rdinit=/init quiet" -vcon -input "echo on hvc \$((6*7)); poweroff -f
" > hvc.out 2>&1; rc=$?
    expect "Linux runs a shell on hvc0 (virtio-console)" 0 hvc.out "^on hvc 42"
  else
    echo "skip  BusyBox: set MVPLAT_BUSYBOX (tests/vplat/get-linux.sh fetches it)"
  fi
else
  echo "skip  Linux boot: set MVPLAT_LINUX_KERNEL (tests/vplat/get-linux.sh fetches a kernel)"
fi

# Linux on AArch64: Ubuntu's arm64 kernel and BusyBox on 2 processors, on
# the built-in arm board (tests/vplat/get-linux-arm64.sh fetches them).
if [ -n "${MVPLAT_ARM64_KERNEL:-}" ] && [ -n "${MVPLAT_ARM64_BUSYBOX:-}" ] && command -v python3 > /dev/null 2>&1; then
  python3 "$T/mkcpio.py" bb64.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin d:mnt "f:bin/busybox:$MVPLAT_ARM64_BUSYBOX" \
    "f:init:$T/busybox_init.sh"
  "$MVPLAT" -kernel "$MVPLAT_ARM64_KERNEL" -initrd bb64.cpio -append "console=ttyAMA0 rdinit=/init quiet" -harts 2 -q \
    -input "echo arm \$((6*7)); uname -m; poweroff -f
" > linux-arm64.out 2>&1; rc=$?
  expect "Linux arm64 and a BusyBox shell on 2 AArch64 processors" 0 linux-arm64.out "shell on aarch64, 2 harts"
  grep -q "^arm 42" linux-arm64.out && ok "the arm64 shell runs what is typed" || { bad "the arm64 shell"; sed 's/^/      /' linux-arm64.out | tail -20; }
  "$MVPLAT" -kernel "$MVPLAT_ARM64_KERNEL" -initrd bb64.cpio -append "console=ttyAMA0 rdinit=/init quiet" -harts 2 -cpu a53 -q \
    -input "grep -m1 Features /proc/cpuinfo; grep -m1 'CPU part' /proc/cpuinfo; poweroff -f
" > linux-a53.out 2>&1; rc=$?
  expect "Linux arm64 on -cpu a53 sees an Armv8.0 processor" 0 linux-a53.out "Features.*: fp asimd evtstrm crc32 cpuid"
  grep -q "CPU part.*0xa53" linux-a53.out && ok "Linux arm64: -cpu a53's CPU part" || bad "Linux arm64: -cpu a53's CPU part"
  "$MVPLAT" -kernel "$MVPLAT_ARM64_KERNEL" -initrd bb64.cpio -append "console=ttyAMA0 rdinit=/init quiet" -harts 4 -mt -q \
    -input "echo mt \$((6*7)); poweroff -f
" > linux-arm64-mt.out 2>&1; rc=$?
  expect "Linux arm64 on 4 processors with -mt" 0 linux-arm64-mt.out "^mt 42"
  # virtio-mmio from -disk, -net and -vcon; virtio over PCIe from a platform file
  head -c 65536 /dev/zero > a64disk.img; printf MVPLATDISK | dd of=a64disk.img conv=notrunc 2> /dev/null
  "$MVPLAT" -kernel "$MVPLAT_ARM64_KERNEL" -initrd bb64.cpio -append "console=ttyAMA0 rdinit=/init quiet" -q \
    -disk a64disk.img -net user -input "mount -t devtmpfs d /dev; head -c 10 /dev/vda; echo; ip link set eth0 up; ip addr add 10.0.2.15/24 dev eth0; ping -c 2 10.0.2.2; poweroff -f
" > linux-arm64-virtio.out 2>&1; rc=$?
  expect "arm64: Linux reads virtio-blk (-disk)" 0 linux-arm64-virtio.out "^MVPLATDISK"
  grep -q "2 packets transmitted, 2 packets received" linux-arm64-virtio.out && ok "arm64: Linux pings the gateway over virtio-net (-net user)" ||
    { bad "arm64: virtio-net"; tail -20 linux-arm64-virtio.out | sed 's/^/      /'; }
  "$MVPLAT" -kernel "$MVPLAT_ARM64_KERNEL" -initrd bb64.cpio -append "console=hvc0 rdinit=/init quiet" -q -vcon \
    -input "echo on hvc \$((6*7)); poweroff -f
" > linux-arm64-hvc.out 2>&1; rc=$?
  expect "arm64: a shell on hvc0 (-vcon)" 0 linux-arm64-hvc.out "^on hvc 42"
  cp "$T/a64/pcie.json" a64pcie.json; cp a64disk.img disk.img
  "$MVPLAT" -platform a64pcie.json -kernel "$MVPLAT_ARM64_KERNEL" -initrd bb64.cpio -append "console=ttyAMA0 rdinit=/init quiet" -q \
    -input "mount -t devtmpfs d /dev; head -c 10 /dev/vda; echo; ls /sys/bus/pci/devices; poweroff -f
" > linux-arm64-pcie.out 2>&1; rc=$?
  expect "arm64: virtio-blk behind the PCIe host (2 processors)" 0 linux-arm64-pcie.out "^MVPLATDISK"
  grep -q "0000:00:01.0  0000:00:02.0" linux-arm64-pcie.out && ok "arm64: both PCIe devices enumerated" || bad "arm64: PCIe enumeration"
  # AArch32 at EL0 on the a53 and a35: Ubuntu's armhf BusyBox (32-bit A32 / T32 with VFP and
  # Advanced SIMD) under the arm64 kernel; then random A32 and T32 blocks against qemu-arm
  BB32=${MVPLAT_ARM32_BUSYBOX:-$(dirname "$MVPLAT_ARM64_BUSYBOX")/busybox-armhf}
  if [ -f "$BB32" ]; then
    python3 "$T/mkcpio.py" bb32.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin d:mnt "f:bin/busybox:$MVPLAT_ARM64_BUSYBOX" \
      "f:bin/busybox32:$BB32" "f:init:$T/busybox_init.sh"
    for core in a53 a35; do
      "$MVPLAT" -kernel "$MVPLAT_ARM64_KERNEL" -initrd bb32.cpio -append "console=ttyAMA0 rdinit=/init quiet" -cpu $core -q \
        -input "busybox32 sh -c 'echo a32 \$((6*7))'; busybox32 linux32 busybox32 uname -m; busybox32 linux32 busybox32 grep -m1 Features /proc/cpuinfo; busybox32 md5sum /bin/busybox; busybox md5sum /bin/busybox; busybox32 awk 'BEGIN { printf \"%.4f\\n\", 2/3 }'; busybox32 sh -c 'kill -SEGV \$\$'; echo rc=\$?; poweroff -f
" > linux-a32-$core.out 2>&1; rc=$?
      expect "arm64 Linux runs 32-bit (armhf) BusyBox on -cpu $core" 0 linux-a32-$core.out "^a32 42"
      grep -q "^armv8l" linux-a32-$core.out && grep -q "Features.*half thumb fastmult vfp edsp neon vfpv3 tls vfpv4 idiva idivt" linux-a32-$core.out &&
        [ "$(grep -c "  /bin/busybox" linux-a32-$core.out)" = 2 ] && [ "$(grep "  /bin/busybox" linux-a32-$core.out | cut -d' ' -f1 | sort -u | wc -l)" = 1 ] &&
        grep -q "^0.6667" linux-a32-$core.out && grep -q "^rc=139" linux-a32-$core.out &&
        ok "AArch32 EL0 on $core: compat hwcaps, md5sum, floating point, a signal" || { bad "AArch32 EL0 on $core"; tail -20 linux-a32-$core.out | sed 's/^/      /'; }
    done
    QEMU_A32=$(command -v qemu-arm || true)
    if [ -n "$QEMU_A32" ] && command -v clang > /dev/null 2>&1 && command -v ld.lld > /dev/null 2>&1; then
      for m in arm thumb; do
        if bash "$T/a32/difftest32.sh" "$MVPLAT" "$QEMU_A32" "$MVPLAT_ARM64_KERNEL" "$MVPLAT_ARM64_BUSYBOX" difftest32 3 400 24 $m > difftest32-$m.out 2>&1; then
          ok "aarch32: 400 random $m blocks match qemu-arm"
        else bad "aarch32: random $m blocks differ from qemu-arm"; tail -30 difftest32-$m.out | sed 's/^/      /'; fi
      done
    else
      echo "skip  aarch32 random blocks: needs qemu-arm, clang and ld.lld"
    fi
  else
    echo "skip  AArch32 EL0: no $BB32 (tests/vplat/get-linux-arm64.sh fetches it)"
  fi
  # The a7: Ubuntu's armhf kernel (its zImage) and BusyBox, 2 processors, then 4 on host
  # threads; random A32 and T32 blocks (Armv7-A only) against qemu-arm -cpu cortex-a7
  ZI=${MVPLAT_ARM32_KERNEL:-$(dirname "$MVPLAT_ARM64_BUSYBOX")/zImage-armhf}
  if [ -f "$ZI" ] && [ -f "$BB32" ]; then
    python3 "$T/mkcpio.py" bb7.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin d:mnt "f:bin/busybox:$BB32" "f:init:$T/busybox_init.sh"
    "$MVPLAT" -kernel "$ZI" -initrd bb7.cpio -append "console=ttyAMA0 rdinit=/init quiet" -harts 2 -q -max-cycles 30000000000 \
      -input "echo a7 \$((6*7)); uname -m; grep -m2 -e Features -e 'CPU part' /proc/cpuinfo; busybox awk 'BEGIN { printf \"%.4f\\n\", 2/3 }'; busybox md5sum /bin/busybox; busybox sh -c 'kill -SEGV \$\$'; echo rc=\$?; poweroff -f
" > linux-a7.out 2>&1; rc=$?
    expect "a7: Ubuntu's 32-bit ARM kernel boots to a BusyBox shell (2 processors)" 0 linux-a7.out "^a7 42"
    grep -q "^armv7l" linux-a7.out && grep -q "Features.*half thumb fastmult vfp edsp neon vfpv3 tls vfpv4 idiva idivt vfpd32 lpae" linux-a7.out &&
      ! grep -q "Features.*crc32" linux-a7.out && grep -q "CPU part.*0xa07" linux-a7.out && grep -q "^0.6667" linux-a7.out &&
      grep -q "^$(md5sum < "$BB32" | cut -d' ' -f1)  /bin/busybox" linux-a7.out && grep -q "^rc=139" linux-a7.out &&
      ok "a7 Linux: hwcaps (no Armv8 ones), CPU part, floating point, md5sum, a signal" || { bad "a7 Linux"; tail -20 linux-a7.out | sed 's/^/      /'; }
    "$MVPLAT" -kernel "$ZI" -initrd bb7.cpio -append "console=ttyAMA0 rdinit=/init quiet" -harts 4 -mt -q -max-cycles 60000000000 \
      -input "nproc; busybox sh -c 'for i in 1 2 3 4; do (busybox seq 1 20000 | busybox md5sum) & done; wait'; poweroff -f
" 2>&1 | tr -d '\r' > linux-a7mt.out; rc=${PIPESTATUS[0]}
    [ $rc = 0 ] && grep -q "^4$" linux-a7mt.out && [ "$(grep -c "^e071f707df7bbeee2a6a1eb48011ddd0  -" linux-a7mt.out)" = 4 ] &&
      ok "a7 Linux on 4 processors on host threads (-mt)" || { bad "a7 Linux -mt (exit $rc)"; tail -20 linux-a7mt.out | sed 's/^/      /'; }
    QEMU_A32=${QEMU_A32:-$(command -v qemu-arm || true)}
    if [ -n "$QEMU_A32" ] && command -v clang > /dev/null 2>&1 && command -v ld.lld > /dev/null 2>&1; then
      for m in arm thumb; do
        if bash "$T/a32/difftest32.sh" "$MVPLAT" "$QEMU_A32" "$ZI" "$BB32" difftest7 3 400 24 $m a7 > difftest7-$m.out 2>&1; then
          ok "a7: 400 random Armv7-A $m blocks match qemu-arm -cpu cortex-a7"
        else bad "a7: random $m blocks differ from qemu-arm"; tail -30 difftest7-$m.out | sed 's/^/      /'; fi
      done
    fi
  else
    echo "skip  a7 Linux: no $ZI (tests/vplat/get-linux-arm64.sh fetches it)"
  fi
else
  echo "skip  Linux arm64: set MVPLAT_ARM64_KERNEL and MVPLAT_ARM64_BUSYBOX (tests/vplat/get-linux-arm64.sh fetches them)"
fi

# Linux on x86-64: Ubuntu's amd64 kernel and BusyBox on the built-in PC
# (tests/vplat/get-linux-x86.sh fetches them). The input waits for the shell
# (-input-at): the 8250 driver's probe turns the receive interrupt on and
# then empties the FIFO, which would drop text given with -input.
if [ -n "${MVPLAT_X86_KERNEL:-}" ] && [ -n "${MVPLAT_X86_BUSYBOX:-}" ] && command -v python3 > /dev/null 2>&1; then
  python3 "$T/mkcpio.py" bbx86.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin d:mnt "f:bin/busybox:$MVPLAT_X86_BUSYBOX" \
    "f:init:$T/busybox_init.sh"
  head -c 65536 /dev/zero > x86disk.img; printf MVPLATDISK | dd of=x86disk.img conv=notrunc 2> /dev/null
  "$MVPLAT" -kernel "$MVPLAT_X86_KERNEL" -initrd bbx86.cpio -append "console=ttyS0 rdinit=/init quiet" -harts 2 -q -disk x86disk.img \
    -max-cycles 20000000000 -input-at 3:"echo x86 \$((6*7)); mount -t devtmpfs d /dev; head -c 10 /dev/vda; echo; dd if=/dev/input/event0 bs=24 count=2 2>/dev/null | od -An -tx1; poweroff -f
" -keys-at 3.5:a > linux-x86.out 2>&1; rc=$?
  expect "Linux x86-64 and a BusyBox shell on 2 processors" 0 linux-x86.out "shell on x86_64, 2 harts"
  grep -q "^x86 42" linux-x86.out && ok "the x86-64 shell runs what is typed" || { bad "the x86-64 shell"; sed 's/^/      /' linux-x86.out | tail -20; }
  grep -q "^MVPLATDISK" linux-x86.out && ok "x86-64: Linux reads virtio-blk (-disk)" || bad "x86-64: virtio-blk"
  grep -q "01 00 1e 00 01 00 00 00" linux-x86.out && ok "x86-64: Linux's atkbd gets the key typed on the PS/2 keyboard (KEY_A pressed)" ||
    { bad "x86-64: PS/2 keyboard in Linux"; grep -a "i8042\|serio\|input:" linux-x86.out | sed 's/^/      /'; }
  # the AHCI and NVMe drivers (modules of this kernel): read, write back, read
  # again after dropping the page cache; interrupts are MSIs
  if [ -n "${MVPLAT_X86_MODULES:-}" ]; then
    python3 "$T/mkcpio.py" bbx86m.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin d:mnt d:lib "f:bin/busybox:$MVPLAT_X86_BUSYBOX" \
      "f:init:$T/busybox_init.sh" $(for m in nvme-auth nvme-core nvme libahci ahci; do echo "f:lib/$m.ko:$MVPLAT_X86_MODULES/$m.ko"; done)
    cp x86disk.img x86nv.img; printf NVMEDISK1 | dd of=x86nv.img conv=notrunc 2> /dev/null
    "$MVPLAT" -kernel "$MVPLAT_X86_KERNEL" -initrd bbx86m.cpio -append "console=ttyS0 rdinit=/init quiet" -harts 2 -q \
      -nvme x86nv.img -sata x86disk.img -max-cycles 30000000000 -input-at 3:"mount -t devtmpfs d /dev; for m in nvme-auth nvme-core nvme libahci ahci; do insmod /lib/\$m.ko; done; sleep 1; echo N=\$(head -c 9 /dev/nvme0n1) S=\$(head -c 10 /dev/sda); echo hello > /mnt/x; for d in nvme0n1 sda; do dd if=/mnt/x of=/dev/\$d bs=512 seek=5 conv=sync 2>/dev/null; done; sync; echo 3 > /proc/sys/vm/drop_caches; for d in nvme0n1 sda; do echo \$d=\$(dd if=/dev/\$d bs=512 skip=5 count=1 2>/dev/null | head -c 5); done; grep -c MSI /proc/interrupts; poweroff -f
" > linux-x86-disks.out 2>&1; rc=$?
    grep -q "^N=NVMEDISK1 S=MVPLATDISK" linux-x86-disks.out && ok "x86-64: Linux's nvme and ahci drivers read their disks" ||
      { bad "x86-64: Linux nvme/ahci (exit $rc)"; tail -20 linux-x86-disks.out | sed 's/^/      /'; }
    grep -q "^nvme0n1=hello" linux-x86-disks.out && grep -q "^sda=hello" linux-x86-disks.out &&
      ok "x86-64: Linux writes both disks and reads the data back from them" || bad "x86-64: Linux disk writes"
    # -nic: Linux's e1000e on the 82574L gets an address by DHCP from the user
    # gateway and pings it; -net-fwd brings a host connection to an echo
    # server in the guest (checksum offload and TSO both ways)
    if [ -f "$MVPLAT_X86_MODULES/e1000e.ko" ] && command -v python3 > /dev/null; then
      python3 "$T/mkcpio.py" bbx86e.cpio d:dev c:dev/console:5:1 c:dev/null:1:3 d:bin d:mnt d:lib "f:bin/busybox:$MVPLAT_X86_BUSYBOX" \
        "f:init:$T/busybox_init.sh" "f:lib/e1000e.ko:$MVPLAT_X86_MODULES/e1000e.ko"
      NPORT=$((20000 + RANDOM % 20000))
      "$MVPLAT" -kernel "$MVPLAT_X86_KERNEL" -initrd bbx86e.cpio -append "console=ttyS0 rdinit=/init quiet" -q \
        -nic user -net-fwd "$NPORT:5555" -max-cycles 4000000000000 -input-at 3:"mount -t devtmpfs d /dev; insmod /lib/e1000e.ko; sleep 1; ip link set eth0 up; udhcpc -i eth0 -n -q -s /bin/true; ip addr add 10.0.2.15/24 dev eth0; ping -c 2 10.0.2.2; grep -c eth0 /proc/interrupts; nc -l -p 5555 -e /bin/cat; poweroff -f
" > linux-x86-nic.out 2>&1 &
      NPID=$!
      timeout 300 python3 "$T/net-echo.py" "$NPORT" 300000 240 > linux-x86-nic.client 2>&1; nrc=$?
      wait "$NPID" 2> /dev/null
      grep -q "lease of 10.0.2.15 obtained" linux-x86-nic.out && grep -q "2 packets received" linux-x86-nic.out &&
        ok "x86-64: -nic: Linux's e1000e drives the 82574L, gets 10.0.2.15 by DHCP and pings the gateway" ||
        { bad "x86-64: -nic e1000e"; tail -20 linux-x86-nic.out | sed 's/^/      /'; }
      [ $nrc = 0 ] && ok "x86-64: -net-fwd: 300 kB through a host port to a guest echo server and back, unchanged" ||
        { bad "x86-64: -net-fwd (client exit $nrc)"; cat linux-x86-nic.client | sed 's/^/      /'; }
    fi
  fi
  if [ -n "$OVMF" ]; then
    "$MVPLAT" -bios "$OVMF" -kernel "$MVPLAT_X86_KERNEL" -initrd bbx86.cpio -append "console=ttyS0 rdinit=/init quiet" -harts 2 -q \
      -max-cycles 30000000000 -input-at 8:"echo uefi \$((6*7)); echo dmi=\$(cat /sys/class/dmi/id/sys_vendor)/\$(cat /sys/class/dmi/id/product_name); poweroff -f
" > linux-x86-uefi.out 2>&1; rc=$?
    grep -aq "^uefi 42" linux-x86-uefi.out && ok "x86-64: OVMF boots the same Linux through its EFI stub (ACPI tables from fw_cfg)" ||
      { bad "x86-64: Linux through OVMF (exit $rc)"; tail -20 linux-x86-uefi.out | sed 's/^/      /'; }
    grep -aq "^dmi=minisim/mvplat x86-64 PC" linux-x86-uefi.out && ok "x86-64: Linux reads the machine's name from the SMBIOS tables (DMI)" ||
      { bad "x86-64: SMBIOS in Linux"; grep -a "DMI\|SMBIOS\|dmi=" linux-x86-uefi.out | sed 's/^/      /'; }
  fi
else
  echo "skip  Linux x86-64: set MVPLAT_X86_KERNEL and MVPLAT_X86_BUSYBOX (tests/vplat/get-linux-x86.sh fetches them)"
fi

exit $fail
