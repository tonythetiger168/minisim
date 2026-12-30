#!/usr/bin/env python3
"""gen32.py SEED BLOCKS INSNS MODE [v7] > p.S - random AArch32 instruction
blocks (A32 when MODE is arm, T32 when thumb) for differential testing of
mvplat's AArch32 state against an external reference (QEMU's user-mode
emulator). With v7: only Armv7-A instructions (with the virtualization
extensions' divide and VFPv4/NEONv2), for the a7.

Each block is a function taking a pointer to a state (r0-r12, APSR, FPSCR,
d0-d31): it loads the state, runs the random instructions and stores the
state back. r11 holds the address of a 4 KiB scratch buffer that the loads
and stores use; r13, r14, r15 and r11 are never written. Also writes
blocks-SEED.txt (the instructions of each block, for the report)."""
import random, sys
seed, nblocks, ninsn, mode = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
R = random.Random(seed * 7 + (1 if mode == 'thumb' else 0))
T = mode == 'thumb'
V7 = len(sys.argv) > 5 and sys.argv[5] == 'v7'
import re
# the instructions Armv8 added to AArch32 (left out with v7)
V8 = re.compile(r'^(crc32|lda|stl|vsel|vmaxnm|vminnm|vrint|vcvt[anpm]\.|sevl)|vcvt[bt]\w*\.f16\.f64|vcvt[bt]\w*\.f64\.f16')
WR = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12]          # writable
def r(): return 'r%d' % R.choice(WR)
def rs(): return 'r%d' % R.choice(WR + [11])        # readable
def rlo(): return 'r%d' % R.randrange(8)
COND = 'eq ne cs cc mi pl vs vc hi ls ge lt gt le'.split()
def cc():
    return R.choice(COND) if R.random() < .3 else ''
def armimm():
    v = R.randrange(256); rot = 2 * R.randrange(16)
    return ((v >> rot) | (v << (32 - rot))) & 0xffffffff
def thumbimm():
    k = R.randrange(5); b = R.randrange(256)
    if k == 0: return b
    if k == 1: return b * 0x00010001
    if k == 2: return b * 0x01000100
    if k == 3: return b * 0x01010101
    v = 0x80 | R.randrange(128); rot = R.randrange(8, 32)
    return ((v >> rot) | (v << (32 - rot))) & 0xffffffff
def modimm(): return '#0x%x' % (thumbimm() if T else armimm())
def shift():
    t = R.choice(['lsl', 'lsr', 'asr', 'ror', 'rrx', ''])
    if t == '': return ''
    if t == 'rrx': return ', rrx'
    lo, hi = (1, 31) if t in ('lsl', 'ror') else (1, 32)
    return ', %s #%d' % (t, R.randint(lo, hi))

def integer():
    k = R.randrange(40)
    c = cc()
    if k < 6:  # data processing
        op = R.choice(['and', 'eor', 'sub', 'rsb', 'add', 'adc', 'sbc', 'orr', 'bic'] + (['orn'] if T else ['rsc']))
        s = R.choice(['', 's'])
        if R.random() < .4: return '%s%s%s %s, %s, %s' % (op, s, c, r(), rs(), modimm())
        if not T and R.random() < .25:
            return '%s%s%s %s, %s, %s, %s %s' % (op, s, c, r(), rs(), rs(), R.choice(['lsl', 'lsr', 'asr', 'ror']), rs())
        return '%s%s%s %s, %s, %s%s' % (op, s, c, r(), rs(), rs(), shift())
    if k < 8:
        op = R.choice(['mov', 'mvn']); s = R.choice(['', 's'])
        if R.random() < .4: return '%s%s%s %s, %s' % (op, s, c, r(), modimm())
        if not T and R.random() < .25:
            return '%s%s%s %s, %s, %s %s' % (op, s, c, r(), rs(), R.choice(['lsl', 'lsr', 'asr', 'ror']), rs())
        return '%s%s%s %s, %s%s' % (op, s, c, r(), rs(), shift())
    if k < 9:
        op = R.choice(['tst', 'teq', 'cmp', 'cmn'])
        if R.random() < .4: return '%s%s %s, %s' % (op, c, rs(), modimm())
        return '%s%s %s, %s%s' % (op, c, rs(), rs(), shift())
    if k < 10:
        op = R.choice(['lsl', 'lsr', 'asr', 'ror']); s = R.choice(['', 's'])
        return '%s%s%s %s, %s, %s' % (op, s, c, r(), rs(), rs())
    if k < 11: return '%s%s %s, #%d' % (R.choice(['movw', 'movt']), c, r(), R.randrange(65536))
    if k < 13:
        op = R.choice(['mul', 'mla', 'mls', 'umull', 'umlal', 'smull', 'smlal', 'umaal'])
        if op == 'mul': return 'mul%s %s, %s, %s' % (c, r(), rs(), rs())
        if op in ('mla', 'mls'): return '%s%s %s, %s, %s, %s' % (op, c, r(), rs(), rs(), rs())
        a, b = R.sample(WR, 2)
        return '%s%s r%d, r%d, %s, %s' % (op, c, a, b, rs(), rs())
    if k < 14:
        if T: return '%s%s %s, %s, %s' % (R.choice(['sdiv', 'udiv']), c, r(), rs(), rs())
        return 'muls %s, %s, %s' % (r(), rs(), rs())
    if k < 16:
        op = R.choice(['smul', 'smla', 'smulw', 'smlaw', 'smlal'])
        xy = R.choice('bt') + R.choice('bt') if op in ('smul', 'smla', 'smlal') else R.choice('bt')
        if op == 'smul' or op == 'smulw': return '%s%s%s %s, %s, %s' % (op, xy, c, r(), rs(), rs())
        if op == 'smlal':
            a, b = R.sample(WR, 2)
            return 'smlal%s%s r%d, r%d, %s, %s' % (xy, c, a, b, rs(), rs())
        return '%s%s%s %s, %s, %s, %s' % (op, xy, c, r(), rs(), rs(), rs())
    if k < 18:
        op = R.choice(['smuad', 'smusd', 'smlad', 'smlsd', 'smlald', 'smlsld', 'smmul', 'smmla', 'smmls'])
        x = R.choice(['', 'x']) if op[:5] in ('smuad', 'smusd', 'smlad', 'smlsd') or op[:6] in ('smlald', 'smlsld') else R.choice(['', 'r'])
        if op in ('smuad', 'smusd', 'smmul'): return '%s%s%s %s, %s, %s' % (op, x, c, r(), rs(), rs())
        if op in ('smlald', 'smlsld'):
            a, b = R.sample(WR, 2)
            return '%s%s%s r%d, r%d, %s, %s' % (op, x, c, a, b, rs(), rs())
        return '%s%s%s %s, %s, %s, %s' % (op, x, c, r(), rs(), rs(), rs())
    if k < 19: return '%s%s %s, %s, %s' % (R.choice(['qadd', 'qsub', 'qdadd', 'qdsub']), c, r(), rs(), rs())
    if k < 20:
        u = R.random() < .5
        if R.random() < .5:
            return '%s%s %s, #%d, %s%s' % ('usat' if u else 'ssat', c, r(), R.randint(0, 31) if u else R.randint(1, 32), rs(), R.choice(['', ', lsl #%d' % R.randrange(32), ', asr #%d' % R.randint(1, 31 if T else 32)]))
        return '%s%s %s, #%d, %s' % ('usat16' if u else 'ssat16', c, r(), R.randint(0, 15) if u else R.randint(1, 16), rs())
    if k < 23:
        p = R.choice(['s', 'q', 'sh', 'u', 'uq', 'uh'])
        op = R.choice(['add16', 'asx', 'sax', 'sub16', 'add8', 'sub8'])
        return '%s%s%s %s, %s, %s' % (p, op, c, r(), rs(), rs())
    if k < 24: return 'sel%s %s, %s, %s' % (c, r(), rs(), rs())
    if k < 25:
        if R.random() < .5: return 'pkhbt%s %s, %s, %s, lsl #%d' % (c, r(), rs(), rs(), R.randrange(32))
        return 'pkhtb%s %s, %s, %s, asr #%d' % (c, r(), rs(), rs(), R.randint(1, 32))
    if k < 27:
        op = R.choice(['sxtb', 'sxth', 'uxtb', 'uxth', 'sxtb16', 'uxtb16', 'sxtab', 'sxtah', 'uxtab', 'uxtah', 'sxtab16', 'uxtab16'])
        rot = R.choice(['', ', ror #8', ', ror #16', ', ror #24'])
        if 'a' in op[3:]: return '%s%s %s, %s, %s%s' % (op, c, r(), rs(), rs(), rot)
        return '%s%s %s, %s%s' % (op, c, r(), rs(), rot)
    if k < 28: return '%s%s %s, %s' % (R.choice(['rev', 'rev16', 'revsh', 'rbit', 'clz']), c, r(), rs())
    if k < 29:
        lsb = R.randrange(32); w = R.randint(1, 32 - lsb)
        op = R.choice(['sbfx', 'ubfx', 'bfi', 'bfc'])
        if op == 'bfc': return 'bfc%s %s, #%d, #%d' % (c, r(), lsb, w)
        return '%s%s %s, %s, #%d, #%d' % (op, c, r(), rs(), lsb, w)
    if k < 30:
        if R.random() < .5: return 'usad8%s %s, %s, %s' % (c, r(), rs(), rs())
        return 'usada8%s %s, %s, %s, %s' % (c, r(), rs(), rs(), rs())
    if k < 31: return '%s%s %s, %s, %s' % (R.choice(['crc32b', 'crc32h', 'crc32w', 'crc32cb', 'crc32ch', 'crc32cw']), '', r(), rs(), rs())
    # loads and stores off r11 (the scratch buffer)
    k = R.randrange(10)
    if k < 4:
        op = R.choice(['ldr', 'str', 'ldrb', 'strb', 'ldrh', 'strh', 'ldrsb', 'ldrsh'])
        al = 4 if op in ('ldr', 'str') else 2 if 'h' in op else 1
        return '%s%s %s, [r11, #%d]' % (op, c, r(), R.randrange(0, 255) // al * al)
    if k < 5:
        op = R.choice(['ldrd', 'strd'])
        a = R.choice([0, 2, 4, 6, 8]) if not T else R.choice(WR)
        b = a + 1 if not T else R.choice([x for x in WR if x != a])
        if not T and b == 11: a, b = 8, 9
        return '%s%s r%d, r%d, [r11, #%d]' % (op, c, a, b, R.randrange(0, 128) * 4 // 4 // 4 * 4 if T else R.randrange(0, 255) // 4 * 4)
    if k < 6:
        regs = sorted(R.sample(WR, R.randint(1, 6)))
        op = R.choice(['ldm', 'stm', 'ldmib', 'stmib', 'ldmda', 'stmda', 'ldmdb', 'stmdb'] if not T else ['ldm', 'stm', 'ldmdb', 'stmdb'])
        # (r11 stays the base; DA / DB need room below: use r11 + 64 through a temporary? keep IA / IB from r11 only)
        if op.endswith('da') or op.endswith('db'): op = op[:-2] + ('ib' if not T else '')
        return '%s%s r11, {%s}' % (op, c, ', '.join('r%d' % x for x in regs))
    if k < 7:
        op = R.choice(['ldr', 'str', 'ldrb', 'strb', 'ldrh', 'strh'])
        al = 4 if op in ('ldr', 'str') else 2 if 'h' in op else 1
        rr = R.choice(WR)
        return 'and r%d, r%d, #0x3fc\n    %s %s, [r11, r%d]' % (rr, rr, op, r(), rr)
    if k < 8:  # exclusives on the scratch buffer
        rr = R.choice([x for x in WR if x not in (0, 1)])
        return 'ldrex r0, [r11]\n    add r0, r0, #%d\n    strex r%d, r0, [r11]%s' % (R.randrange(256), rr, R.choice(['', '\n    clrex']))
    if k < 9: return 'ldrexb r1, [r11]\n    add r1, r1, #1\n    strexb r2, r1, [r11]' if R.random() < .5 else 'ldrexh r1, [r11]\n    strexh r2, r1, [r11]'
    return 'lda r3, [r11]\n    stlh r3, [r11]' if R.random() < .5 else 'ldaex r4, [r11]\n    stlex r5, r4, [r11]'

# ---------------------------------------------------------------- VFP
def sreg(): return 's%d' % R.randrange(32)
def dreg(): return 'd%d' % R.randrange(32)
def qreg(): return 'q%d' % R.randrange(16)
def fop(dbl): return dreg() if dbl else sreg()
def vfp():
    k = R.randrange(24)
    dbl = R.random() < .5
    sz = '.f64' if dbl else '.f32'
    f = lambda: fop(dbl)
    c = cc()
    if k < 6: return '%s%s%s %s, %s, %s' % (R.choice(['vadd', 'vsub', 'vmul', 'vdiv', 'vnmul', 'vmla', 'vmls', 'vnmla', 'vnmls', 'vfma', 'vfms', 'vfnma', 'vfnms']), c, sz, f(), f(), f())
    if k < 8: return '%s%s%s %s, %s' % (R.choice(['vabs', 'vneg', 'vsqrt', 'vmov']), c, sz, f(), f())
    if k < 9:
        imm = R.choice(['1.0', '-2.0', '0.5', '31.0', '-0.125', '1.9375', '16.0', '-0.1875'])
        return 'vmov%s%s %s, #%s' % (c, sz, f(), imm)
    if k < 10:
        op = R.choice(['vcmp', 'vcmpe'])
        if R.random() < .3: return '%s%s%s %s, #0\n    vmrs APSR_nzcv, fpscr' % (op, c, sz, f())
        return '%s%s%s %s, %s\n    vmrs APSR_nzcv, fpscr' % (op, c, sz, f(), f())
    if k < 11: return ('vcvt%s.f64.f32 %s, %s' % (c, dreg(), sreg())) if R.random() < .5 else ('vcvt%s.f32.f64 %s, %s' % (c, sreg(), dreg()))
    if k < 13:
        t = R.choice(['s32', 'u32'])
        if R.random() < .5: return 'vcvt%s%s.%s %s, %s' % (c, sz, t, f(), sreg())
        return '%s%s.%s%s %s, %s' % (R.choice(['vcvt', 'vcvtr']), c, t, sz, sreg(), f())
    if k < 14:
        t = R.choice(['s16', 'u16', 's32', 'u32']); bits = int(t[1:])
        reg = f()
        if R.random() < .5: return 'vcvt%s%s.%s %s, %s, #%d' % (c, sz, t, reg, reg, R.randint(1, bits))
        return 'vcvt%s.%s%s %s, %s, #%d' % (c, t, sz, reg, reg, R.randint(1, bits))
    if k < 15:
        op = R.choice(['vcvtb', 'vcvtt'])
        if R.random() < .5: return '%s%s%s.f16 %s, %s' % (op, c, sz, f(), sreg())
        return '%s%s.f16%s %s, %s' % (op, c, sz, sreg(), f())
    if k < 16:
        op = R.choice(['vrintr', 'vrintz', 'vrintx'])
        return '%s%s%s %s, %s' % (op, c, sz, f(), f())
    if k < 17: return '%s%s %s, %s' % (R.choice(['vrinta', 'vrintn', 'vrintp', 'vrintm']), sz, f(), f())
    if k < 18: return 'vsel%s%s %s, %s, %s' % (R.choice(['eq', 'vs', 'ge', 'gt']), sz, f(), f(), f())
    if k < 19: return '%s%s %s, %s, %s' % (R.choice(['vmaxnm', 'vminnm']), sz, f(), f(), f())
    if k < 20: return '%s.%s%s %s, %s' % (R.choice(['vcvta', 'vcvtn', 'vcvtp', 'vcvtm']), R.choice(['s32', 'u32']), sz, sreg(), f())
    if k < 21:
        if R.random() < .5: return 'vmov%s %s, %s' % (c, r(), sreg())
        return 'vmov%s %s, %s' % (c, sreg(), rs())
    if k < 22:
        a, b = R.sample(WR, 2)
        if R.random() < .5: return 'vmov%s r%d, r%d, %s' % (c, a, b, dreg())
        return 'vmov%s %s, %s, %s' % (c, dreg(), rs(), rs())
    if k < 23:
        es = R.choice([8, 16, 32]); idx = R.randrange(64 // es)
        if R.random() < .5: return 'vmov%s.%s%d %s, %s[%d]' % (c, R.choice('su') if es < 32 else '', es, r(), dreg(), idx)
        return 'vmov%s.%d %s[%d], %s' % (c, es, dreg(), idx, rs())
    return 'vdup%s.%d %s, %s' % (c, R.choice([8, 16, 32]), R.choice([dreg(), qreg()]), rs())

# --------------------------------------------------------- Advanced SIMD
def vq(q): return qreg() if q else dreg()
def neon():
    k = R.randrange(40)
    q = R.random() < .5
    v = lambda: vq(q)
    if k < 8:  # three registers of the same length, integer
        op = R.choice(['vhadd', 'vqadd', 'vrhadd', 'vhsub', 'vqsub', 'vcgt', 'vcge', 'vshl', 'vqshl', 'vrshl', 'vqrshl', 'vmax', 'vmin', 'vabd', 'vaba'])
        t = R.choice(['s', 'u']) + R.choice(['8', '16', '32'])
        if op in ('vqadd', 'vqsub', 'vshl', 'vqshl', 'vrshl', 'vqrshl') and R.random() < .2: t = t[0] + '64'
        return '%s.%s %s, %s, %s' % (op, t, v(), v(), v())
    if k < 10:
        op = R.choice(['vadd', 'vsub', 'vtst', 'vceq', 'vmla', 'vmls', 'vmul', 'vpadd', 'vpmax', 'vpmin', 'vqdmulh', 'vqrdmulh'])
        if op in ('vpadd', 'vpmax', 'vpmin'):
            return '%s.%s %s, %s, %s' % (op, ('i' if op == 'vpadd' else R.choice('su')) + R.choice(['8', '16', '32']), dreg(), dreg(), dreg())
        if op in ('vqdmulh', 'vqrdmulh'): return '%s.s%s %s, %s, %s' % (op, R.choice(['16', '32']), v(), v(), v())
        if op == 'vmul' and R.random() < .3: return 'vmul.p8 %s, %s, %s' % (v(), v(), v())
        sz = R.choice(['8', '16', '32'] + (['64'] if op in ('vadd', 'vsub') else []))
        return '%s.i%s %s, %s, %s' % (op, sz, v(), v(), v())
    if k < 12: return '%s %s, %s, %s' % (R.choice(['vand', 'vbic', 'vorr', 'vorn', 'veor', 'vbsl', 'vbit', 'vbif']), v(), v(), v())
    if k < 16:  # floating point
        op = R.choice(['vadd', 'vsub', 'vmul', 'vmla', 'vmls', 'vfma', 'vfms', 'vabd', 'vceq', 'vcge', 'vcgt', 'vacge', 'vacgt', 'vmax', 'vmin', 'vrecps', 'vrsqrts', 'vmaxnm', 'vminnm'])
        return '%s.f32 %s, %s, %s' % (op, v(), v(), v())
    if k < 17: return '%s.f32 %s, %s, %s' % (R.choice(['vpadd', 'vpmax', 'vpmin']), dreg(), dreg(), dreg())
    if k < 20:  # three registers of different lengths
        op = R.choice(['vaddl', 'vaddw', 'vsubl', 'vsubw', 'vaddhn', 'vraddhn', 'vsubhn', 'vrsubhn', 'vabal', 'vabdl', 'vmlal', 'vmlsl', 'vmull', 'vqdmlal', 'vqdmlsl', 'vqdmull'])
        if op in ('vaddhn', 'vraddhn', 'vsubhn', 'vrsubhn'): return '%s.i%s %s, %s, %s' % (op, R.choice(['16', '32', '64']), dreg(), qreg(), qreg())
        if op in ('vqdmlal', 'vqdmlsl', 'vqdmull'): return '%s.s%s %s, %s, %s' % (op, R.choice(['16', '32']), qreg(), dreg(), dreg())
        t = R.choice('su') + R.choice(['8', '16', '32'])
        if op == 'vmull' and R.random() < .2: t = 'p8'
        if op in ('vaddw', 'vsubw'): return '%s.%s %s, %s, %s' % (op, t, qreg(), qreg(), dreg())
        return '%s.%s %s, %s, %s' % (op, t, qreg(), dreg(), dreg())
    if k < 22:  # scalar
        op = R.choice(['vmla', 'vmls', 'vmul', 'vqdmulh', 'vqrdmulh', 'vmlal', 'vmlsl', 'vmull', 'vqdmlal', 'vqdmlsl', 'vqdmull', 'vmla.f32', 'vmls.f32', 'vmul.f32'])
        es = R.choice([16, 32])
        sc = 'd%d[%d]' % ((R.randrange(8), R.randrange(4)) if es == 16 else (R.randrange(16), R.randrange(2)))
        if op.endswith('.f32'): return '%s %s, %s, d%d[%d]' % (op, v(), v(), R.randrange(16), R.randrange(2))
        if op in ('vmla', 'vmls', 'vmul'): return '%s.i%d %s, %s, %s' % (op, es, v(), v(), sc)
        if op in ('vqdmulh', 'vqrdmulh'): return '%s.s%d %s, %s, %s' % (op, es, v(), v(), sc)
        if op in ('vqdmlal', 'vqdmlsl', 'vqdmull'): return '%s.s%d %s, %s, %s' % (op, es, qreg(), dreg(), sc)
        return '%s.%s%d %s, %s, %s' % (op, R.choice('su'), es, qreg(), dreg(), sc)
    if k < 23:  # one register and an immediate
        op = R.choice(['vmov.i8 %s, #0x%x' % (v(), R.randrange(256)), 'vmov.i16 %s, #0x%x' % (v(), R.randrange(256) << R.choice([0, 8])),
                       'vmov.i32 %s, #0x%x' % (v(), R.randrange(256) << R.choice([0, 8, 16, 24])), 'vmvn.i32 %s, #0x%x' % (v(), R.randrange(256) << R.choice([0, 8, 16, 24])),
                       'vorr.i32 %s, #0x%x' % (v(), R.randrange(1, 256) << R.choice([0, 8, 16, 24])), 'vbic.i16 %s, #0x%x' % (v(), R.randrange(1, 256) << R.choice([0, 8])),
                       'vmov.i64 %s, #0xff00ff0000ffff00' % v(), 'vmov.f32 %s, #%s' % (v(), R.choice(['1.0', '-0.5', '12.0'])), 'vmov.i32 %s, #0x%xffff' % (v(), R.randrange(1, 256))])
        return op
    if k < 27:  # shifts by an immediate
        op = R.choice(['vshr', 'vsra', 'vrshr', 'vrsra', 'vsri', 'vshl', 'vsli', 'vqshl', 'vqshlu', 'vshrn', 'vrshrn', 'vqshrn', 'vqrshrn', 'vqshrun', 'vqrshrun', 'vshll', 'vmovl'])
        es = R.choice([8, 16, 32, 64])
        if op in ('vshrn', 'vrshrn'): es = R.choice([16, 32, 64]); return '%s.i%d %s, %s, #%d' % (op, es, dreg(), qreg(), R.randint(1, es // 2))
        if op in ('vqshrn', 'vqrshrn'): es = R.choice([16, 32, 64]); return '%s.%s%d %s, %s, #%d' % (op, R.choice('su'), es, dreg(), qreg(), R.randint(1, es // 2))
        if op in ('vqshrun', 'vqrshrun'): es = R.choice([16, 32, 64]); return '%s.s%d %s, %s, #%d' % (op, es, dreg(), qreg(), R.randint(1, es // 2))
        if op == 'vshll': es = R.choice([8, 16, 32]); return 'vshll.%s%d %s, %s, #%d' % (R.choice('su'), es, qreg(), dreg(), R.randint(1, es))
        if op == 'vmovl': return 'vmovl.%s%d %s, %s' % (R.choice('su'), R.choice([8, 16, 32]), qreg(), dreg())
        if op in ('vshr', 'vsra', 'vrshr', 'vrsra'): return '%s.%s%d %s, %s, #%d' % (op, R.choice('su'), es, v(), v(), R.randint(1, es))
        if op == 'vsri': return 'vsri.%d %s, %s, #%d' % (es, v(), v(), R.randint(1, es))
        if op in ('vshl', 'vsli'): return '%s.%s %s, %s, #%d' % (op, ('i%d' % es) if op == 'vshl' else str(es), v(), v(), R.randrange(es))
        if op == 'vqshlu': return 'vqshlu.s%d %s, %s, #%d' % (es, v(), v(), R.randrange(es))
        return 'vqshl.%s%d %s, %s, #%d' % (R.choice('su'), es, v(), v(), R.randrange(es))
    if k < 28: return 'vcvt.%s %s, %s, #%d' % (R.choice(['f32.s32', 'f32.u32', 's32.f32', 'u32.f32']), v(), v(), R.randint(1, 32))
    if k < 34:  # two registers, miscellaneous
        op = R.choice(['vrev64', 'vrev32', 'vrev16', 'vpaddl', 'vpadal', 'vcls', 'vclz', 'vcnt', 'vmvn', 'vqabs', 'vqneg', 'vcgt0', 'vabs', 'vneg', 'vswp', 'vtrn', 'vuzp', 'vzip',
                       'vmovn', 'vqmovun', 'vqmovn', 'vshllmax', 'vrint', 'vcvtf16', 'vcvta', 'vrecpe', 'vrsqrte', 'vcvtint'])
        es = R.choice([8, 16, 32])
        if op == 'vrev64': return 'vrev64.%d %s, %s' % (es, v(), v())
        if op == 'vrev32': return 'vrev32.%d %s, %s' % (R.choice([8, 16]), v(), v())
        if op == 'vrev16': return 'vrev16.8 %s, %s' % (v(), v())
        if op in ('vpaddl', 'vpadal'): return '%s.%s%d %s, %s' % (op, R.choice('su'), es, v(), v())
        if op in ('vcls', 'vqabs', 'vqneg'): return '%s.s%d %s, %s' % (op, es, v(), v())
        if op == 'vclz': return 'vclz.i%d %s, %s' % (es, v(), v())
        if op == 'vcnt': return 'vcnt.8 %s, %s' % (v(), v())
        if op == 'vmvn': return 'vmvn %s, %s' % (v(), v())
        if op == 'vcgt0':
            o = R.choice(['vcgt', 'vcge', 'vceq', 'vcle', 'vclt'])
            t = R.choice(['s8', 's16', 's32', 'f32']) if o != 'vceq' else R.choice(['i8', 'i16', 'i32', 'f32'])
            return '%s.%s %s, %s, #0' % (o, t, v(), v())
        if op in ('vabs', 'vneg'): return '%s.%s %s, %s' % (op, R.choice(['s8', 's16', 's32', 'f32']), v(), v())
        if op == 'vswp': return 'vswp %s, %s' % (v(), v())
        if op in ('vtrn', 'vuzp', 'vzip'):
            es = R.choice([8, 16, 32] if (q or op == 'vtrn') else [8, 16])
            a = v(); b = v()
            while b == a: b = v()
            return '%s.%d %s, %s' % (op, es, a, b)
        if op == 'vmovn': return 'vmovn.i%d %s, %s' % (R.choice([16, 32, 64]), dreg(), qreg())
        if op == 'vqmovun': return 'vqmovun.s%d %s, %s' % (R.choice([16, 32, 64]), dreg(), qreg())
        if op == 'vqmovn': return 'vqmovn.%s%d %s, %s' % (R.choice('su'), R.choice([16, 32, 64]), dreg(), qreg())
        if op == 'vshllmax': return 'vshll.i%d %s, %s, #%d' % (es, qreg(), dreg(), es)
        if op == 'vrint': return '%s.f32 %s, %s' % (R.choice(['vrintn', 'vrintx', 'vrinta', 'vrintz', 'vrintm', 'vrintp']), v(), v())
        if op == 'vcvtf16': return 'vcvt.f16.f32 %s, %s' % (dreg(), qreg()) if R.random() < .5 else 'vcvt.f32.f16 %s, %s' % (qreg(), dreg())
        if op == 'vcvta': return '%s.%s.f32 %s, %s' % (R.choice(['vcvta', 'vcvtn', 'vcvtp', 'vcvtm']), R.choice(['s32', 'u32']), v(), v())
        if op in ('vrecpe', 'vrsqrte'): return '%s.%s %s, %s' % (op, R.choice(['f32', 'u32']), v(), v())
        return 'vcvt.%s %s, %s' % (R.choice(['f32.s32', 'f32.u32', 's32.f32', 'u32.f32']), v(), v())
    if k < 35: return 'vext.8 %s, %s, %s, #%d' % ((qreg(), qreg(), qreg(), R.randrange(16)) if q else (dreg(), dreg(), dreg(), R.randrange(8)))
    if k < 36:
        n = R.randint(1, 4); base = R.randrange(32 - n + 1)
        return '%s.8 %s, {%s}, %s' % (R.choice(['vtbl', 'vtbx']), dreg(), ', '.join('d%d' % (base + j) for j in range(n)), dreg())
    if k < 37:
        es = R.choice([8, 16, 32])
        return 'vdup.%d %s, d%d[%d]' % (es, v(), R.randrange(32), R.randrange(64 // es))
    # element and structure loads and stores off r11
    es = R.choice([8, 16, 32])
    k = R.randrange(6)
    if k == 0:
        n = R.randint(1, 4); b = R.randrange(32 - n + 1)
        return '%s.%d {%s}, [r11]' % (R.choice(['vld1', 'vst1']), R.choice([8, 16, 32, 64]), ', '.join('d%d' % (b + j) for j in range(n)))
    if k == 1:
        n = R.choice([2, 3, 4]); inc = R.choice([1, 2]); b = R.randrange(32 - (n - 1) * inc)
        return '%s%d.%d {%s}, [r11]' % (R.choice(['vld', 'vst']), n, es, ', '.join('d%d' % (b + j * inc) for j in range(n)))
    if k == 2:
        n = R.randint(1, 4); inc = R.choice([1, 2]) if es > 8 and n > 1 else 1; b = R.randrange(32 - (n - 1) * inc)
        idx = R.randrange(64 // es)
        return '%s%d.%d {%s}, [r11]' % (R.choice(['vld', 'vst']), n, es, ', '.join('d%d[%d]' % (b + j * inc, idx) for j in range(n)))
    if k == 3:
        n = R.randint(1, 4); b = R.randrange(29)
        if n == 1: return 'vld1.%d {d%d[]}, [r11]' % (es, b)
        return 'vld%d.%d {%s}, [r11]' % (n, es, ', '.join('d%d[]' % (b + j) for j in range(n)))
    if k == 4:
        b = R.randrange(31)
        return '%s.%s {d%d-d%d}, [r11]' % (R.choice(['vld1', 'vst1']), R.choice(['8', '16', '32', '64']), b, b + 1)
    if R.random() < .5:
        n = R.randint(1, 8); b = R.randrange(32 - n + 1)
        return '%s r11, {%s}' % (R.choice(['vldmia', 'vstmia']), ', '.join('d%d' % (b + j) for j in range(n)))
    return '%s %s, [r11, #%d]' % (R.choice(['vldr', 'vstr']), R.choice([sreg(), dreg()]), 4 * R.randrange(200))

out = []
listing = []
out.append('    .syntax unified')
out.append('    .fpu neon-fp-armv8')
out.append('    .text')
for b in range(nblocks):
    out.append('    .p2align 2')
    out.append('    .global blk%d' % b)
    if T: out.append('    .thumb\n    .thumb_func')
    else: out.append('    .arm')
    out.append('blk%d:' % b)
    out.append('    push {r4-r11, lr}\n    push {r0}')
    out.append('    add r1, r0, #64\n    vldmia r1!, {d0-d15}\n    vldmia r1, {d16-d31}')
    out.append('    ldr r1, [r0, #52]\n    msr APSR_nzcvqg, r1\n    ldr r1, [r0, #56]\n    vmsr fpscr, r1')
    out.append('    ldm r0, {r0-r12}')
    body = []
    for j in range(ninsn):
        x = R.random()
        ins = integer() if x < .45 else vfp() if x < .7 else neon()
        while V7 and any(V8.search(l.strip()) for l in ins.split('\n')):
            x = R.random()
            ins = integer() if x < .45 else vfp() if x < .7 else neon()
        body.append(ins)
        out.append('    ' + ins)
    out.append('    push {r0-r12}\n    ldr r0, [sp, #52]')
    for k in range(13): out.append('    ldr r1, [sp, #%d]\n    str r1, [r0, #%d]' % (4 * k, 4 * k))
    out.append('    mrs r1, apsr\n    str r1, [r0, #52]\n    vmrs r1, fpscr\n    str r1, [r0, #56]')
    out.append('    add r1, r0, #64\n    vstmia r1!, {d0-d15}\n    vstmia r1, {d16-d31}')
    out.append('    add sp, sp, #56\n    pop {r4-r11, pc}')
    listing.append('block %d\n%s\n' % (b, '\n'.join(body)))
out.append('    .section .rodata\n    .p2align 2\n    .global blocks\nblocks:')
for b in range(nblocks): out.append('    .word blk%d' % b)  # (.thumb_func makes a T32 block's address odd)
out.append('    .global nblocks\nnblocks:\n    .word %d' % nblocks)
print('\n'.join(out))
open('blocks-%d%s.txt' % (seed, 't' if T else 'a'), 'w').write(''.join(listing))
