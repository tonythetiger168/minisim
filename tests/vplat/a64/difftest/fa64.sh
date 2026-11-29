#!/bin/bash
# fa64.sh - which instructions are illegal in streaming mode when
# FEAT_SME_FA64 is off (SMCR_EL1.FA64 0): random lines of gen.py and
# svegen.py, and the directed ones of fa64.txt, run in streaming mode on
# mvplat and on QEMU's user-mode emulator (qemu-aarch64 -cpu max,sme_fa64=off,
# a separate program). An instruction one of them refuses and the other
# runs is a difference; instructions either takes as undefined anyway are
# left out.
#   fa64.sh MVPLAT QEMU WORK SEED LINES
# Needs clang and ld.lld. Exit 1 when they differ.
set -e
MVPLAT=$1 QEMU=$2 W=$3 S=$4 N=$5
D=$(cd "$(dirname "$0")" && pwd)
A=$D/..
mkdir -p "$W"
cd "$W"
MARCH=armv9-a+sve2+sme
{ python3 "$D/gen.py" "$S" 1 "$N"; SVE=1 python3 "$D/svegen.py" "$S" 1 "$N"; cat "$D/fa64.txt"; } |
  grep '^    ' | grep -v ' ret$' | tr '|' '\n' | sed 's/^ *//; s/^/    /' > f$S.txt
clang --target=aarch64-none-elf -march=$MARCH -c -x assembler -o /dev/null f$S.txt 2> fe$S.txt || true
python3 - "$S" <<'P'
import re, sys
s = sys.argv[1]
bad = {int(m) - 1 for m in re.findall(r'f%s.txt:(\d+):\d+: error' % s, open('fe%s.txt' % s).read())}
L = [l for k, l in enumerate(open('f%s.txt' % s).read().split('\n')) if k not in bad and l.strip()]
L = [l for l in L if not re.search(r'\bsp\b|movprfx', l)]  # keep the stack; no MOVPRFX pairs to break
out = ['.text', '.global body', 'body:', '    adrp x28, scratch', '    add x28, x28, :lo12:scratch', '    mov x26, #0',
       '    smstart sm'] + L + ['    smstop sm', '    ret']
open('fb%s.S' % s, 'w').write('\n'.join(out) + '\n')
P
clang --target=aarch64-none-elf -march=$MARCH -c -o fb$S.o fb$S.S
CF="--target=aarch64-none-elf -O1 -nostdlib -ffreestanding -fno-builtin -fuse-ld=lld -Wno-main -mgeneral-regs-only"
clang $CF -Wl,-Ttext=0x400000 -Wl,-e,_start -static -o fl$S.elf "$D/fa64lin.c" fb$S.o
clang $CF -I"$A" -DFA64=0 -Wl,-T,"$A/link.ld" -o fm$S.elf "$A/crt0.S" "$D/fa64bare.c" fb$S.o
Q="$QEMU -cpu max,sve-default-vector-length=16,sme-default-vector-length=16"
$Q,sme_fa64=off fl$S.elf > fqoff$S.txt
$Q fl$S.elf > fqon$S.txt
"$MVPLAT" fm$S.elf -q > fm$S.txt
llvm-objdump -d fb$S.o | grep -E '^ +[0-9a-f]+:' > fd$S.txt
python3 - "$S" <<'P'
import re, sys
s = sys.argv[1]
def rd(f):
    r = {}
    for l in open(f):
        m = re.match(r'([ISU]) ([0-9a-f]{8})$', l.strip())
        if m: r[int(m.group(2), 16)] = m.group(1)
    return r
qoff, qon, mv = rd('fqoff%s.txt' % s), rd('fqon%s.txt' % s), rd('fm%s.txt' % s)
dis = {}
for l in open('fd%s.txt' % s):
    a, rest = l.split(':', 1)
    dis[int(a, 16)] = rest.strip()
bad = 0
for off in sorted(dis):
    if qon.get(off) == 'I' or mv.get(off) == 'U': continue  # undefined anyway
    q, m = qoff.get(off) == 'I', mv.get(off) == 'I'
    if q != m:
        bad += 1
        if bad <= 30: print('%s: %s' % ('only the reference refuses' if q else 'only mvplat refuses', dis[off]))
print('seed %s: %d instructions, %d illegal in streaming mode, %d differ' % (s, len(dis), sum(1 for v in qoff.values() if v == 'I'), bad))
sys.exit(1 if bad else 0)
P
