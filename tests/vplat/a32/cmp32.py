#!/usr/bin/env python3
"""cmp32.py TAG - compares q<TAG>.txt (the reference) with m<TAG>.txt
(mvplat), block by block, and groups the differences by the instruction
most likely at fault (the last of the block's instructions; a run with
shorter blocks narrows it down)."""
import sys, collections
t = sys.argv[1]
def blocks(f):
    out, cur = {}, None
    for line in open(f).read().split('\n'):
        if line.startswith('B') and len(line) == 5: cur = int(line[1:], 16); out[cur] = []
        elif cur is not None and line and line != 'END': out[cur] += line.split()
    return out
q, m = blocks('q%s.txt' % t), blocks('m%s.txt' % t)
names = ['r%d' % i for i in range(13)] + ['apsr', 'fpscr', 'mem'] + ['d%d' % i for i in range(32)]
listing = open('blocks-%s.txt' % t.replace('arm', 'a').replace('thumb', 't')).read().split('block ')[1:]
bad, by = 0, collections.OrderedDict()
for b in sorted(q):
    if q[b] == m.get(b):
        continue
    bad += 1
    ins = listing[b].strip().split('\n')[1:]
    if b not in m:
        diffs = ['missing on mvplat']
    else:
        diffs = ['%s ref %s mvplat %s' % (names[i], a, c) for i, (a, c) in enumerate(zip(q[b], m[b])) if a != c]
    key = ins[-1].split()[0] if ins else '?'
    by.setdefault(key, []).append((b, ins, diffs))
for k, v in sorted(by.items(), key=lambda kv: -len(kv[1])):
    b, ins, diffs = v[0]
    print('%4d %-14s e.g. block %d: %s' % (len(v), k, b, ' ; '.join(i.strip() for i in ins[-4:])))
    for d in diffs[:4]: print('        ' + d)
print('%s: %d of %d blocks differ' % (t, bad, len(q)))
sys.exit(1 if bad or not q else 0)
