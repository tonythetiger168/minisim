import sys, collections, re
s = sys.argv[1]
q = open('q%s.txt' % s).read().split('\n'); m = open('m%s.txt' % s).read().split('\n')
import os
SME = bool(os.environ.get('SME'))
SVE = bool(os.environ.get('SVE')) or SME
L = 10 if SME else 6 if SVE else 5  # lines per block
names = ['x%d' % i for i in range(29)] + ['nzcv', 'fpsr'] + [('z%d' if SVE else 'v%d') % i for i in range(32)] + ['p%d' % i for i in range(16)] + ['ffr'] + ['za%d' % i for i in range(16)]
blocks = open('blocks-%s.txt' % s).read().split('block ')[1:]
bad = 0
by = collections.OrderedDict()
for b in range(len(blocks)):
    qa = ' '.join(q[L * b:L * b + L]).split(); ma = ' '.join(m[L * b:L * b + L]).split()
    if qa != ma:
        bad += 1
        ins = blocks[b].strip().split('\n')[1:]
        key = ins[-1].split()[0] if ins else '?'
        # SME: the ZA floating-point arithmetic sets no FPSR flags (FPMulAdd_ZA ..), QEMU 8.2 sets them
        nofpsr = SME and any(re.match(r'b?fmop', i.strip()) for i in ins)
        diffs = ['%s ref %s mvplat %s' % (names[i], a, c) for i, (a, c) in enumerate(zip(qa, ma)) if a != c and not (nofpsr and names[i] == 'fpsr')]
        if not diffs: bad -= 1; continue
        if len(ma) < len(qa): diffs.append('mvplat output short')
        onlyfpsr = all(d.startswith('fpsr') for d in diffs)
        by.setdefault(key + (' (fpsr only)' if onlyfpsr else ''), []).append((ins, diffs))
for k, v in sorted(by.items(), key=lambda kv: -len(kv[1])):
    ins, diffs = v[0]
    print('%4d %-22s e.g. %s' % (len(v), k, ' ; '.join(i.strip() for i in ins)))
    for d in diffs[:3]: print('        ' + d)
print('seed %s: %d of %d blocks differ' % (s, bad, len(blocks)))
sys.exit(1 if bad else 0)
