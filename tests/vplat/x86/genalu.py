#!/usr/bin/env python3
"""genalu.py - writes alu.c: integer and SSE instructions with random and
boundary inputs, each followed by its registers and flags. The same file
runs on mvplat (bare metal) and natively on an x86-64 host (-DNATIVE): the
host processor is the reference, and the two outputs must be identical.
Flags an instruction leaves undefined are masked out of the comparison."""
import sys

CF, PF, AF, ZF, SF, OF = 1, 4, 0x10, 0x40, 0x80, 0x800
ALL = CF | PF | AF | ZF | SF | OF

T = []  # (name, asm, flag mask, input fixup)


def t(name, asm, mask=ALL, fix=""):
    T.append((name, asm, mask, fix))


SZ = [("q", "%rcx", "%rax", "%rdx"), ("l", "%ecx", "%eax", "%edx"), ("w", "%cx", "%ax", "%dx"), ("b", "%cl", "%al", "%dl")]
for op in ["add", "adc", "sub", "sbb", "and", "or", "xor", "cmp", "test"]:
    for s, rc, ra, rd in SZ:
        m = ALL if op in ("add", "adc", "sub", "sbb", "cmp") else ALL & ~AF
        t(f"{op}{s}", f"{op}{s} {rc},{ra}", m)
    t(f"{op}b_ah", f"{op}b %ch,%ah", ALL if op in ("add", "adc", "sub", "sbb", "cmp") else ALL & ~AF)
    t(f"{op}q_imm8", f"{op}q $-3,%rax", ALL if op in ("add", "adc", "sub", "sbb", "cmp") else ALL & ~AF)
    t(f"{op}l_imm32", f"{op}l $0x12345678,%eax", ALL if op in ("add", "adc", "sub", "sbb", "cmp") else ALL & ~AF)
    t(f"{op}w_imm16", f"{op}w $0x8001,%ax", ALL if op in ("add", "adc", "sub", "sbb", "cmp") else ALL & ~AF)
for op in ["inc", "dec", "neg", "not"]:
    for s, rc, ra, rd in SZ:
        t(f"{op}{s}", f"{op}{s} {ra}", 0 if op == "not" else ALL)
# shifts and rotates: by 1, by an immediate, by CL
for op in ["shl", "shr", "sar", "rol", "ror", "rcl", "rcr"]:
    for s, rc, ra, rd in SZ:
        rot = op in ("rol", "ror", "rcl", "rcr")
        m1 = (CF | OF) if rot else (ALL & ~AF)
        mn = CF if rot else (ALL & ~AF & ~OF)
        t(f"{op}{s}_1", f"{op}{s} $1,{ra}", m1)
        t(f"{op}{s}_imm", f"{op}{s} $5,{ra}", mn)
        # by CL: counts of 0..63; OF only defined for 1, so masked; CF undefined
        # past the operand width for SHL/SHR (masked below by limiting the count)
        bits = {"q": 64, "l": 32, "w": 16, "b": 8}[s]
        lim = bits if not rot else 64
        t(f"{op}{s}_cl", f"{op}{s} %cl,{ra}", mn if op in ('rol', 'ror', 'rcl', 'rcr') else (mn & ~CF), f"b = b % {min(lim, 32 if bits < 64 else 64)};")
for s, rc, ra, rd in SZ[:3]:
    t(f"shld{s}", f"shld{s} $7,{rd},{ra}", ALL & ~AF & ~OF)
    t(f"shrd{s}", f"shrd{s} $7,{rd},{ra}", ALL & ~AF & ~OF)
    bits = {"q": 64, "l": 32, "w": 16}[s]
    t(f"shld{s}_cl", f"shld{s} %cl,{rd},{ra}", ALL & ~AF & ~OF & ~CF, f"b = b % {bits};")
    t(f"shrd{s}_cl", f"shrd{s} %cl,{rd},{ra}", ALL & ~AF & ~OF & ~CF, f"b = b % {bits};")
for s, rc, ra, rd in SZ:
    t(f"mul{s}", f"mul{s} {rc}", CF | OF)
    t(f"imul{s}_1", f"imul{s} {rc}", CF | OF)
    if s != "b":
        t(f"imul{s}_2", f"imul{s} {rc},{ra}", CF | OF)
        t(f"imul{s}_3", f"imul{s} $-77,{rc},{ra}", CF | OF)
    bits = {"q": 64, "l": 32, "w": 16, "b": 8}[s]
    if s == "b":
        t("divb", "divb %cl", 0, "b &= 0xff; if (!b) b = 1; a = (a & ~0xffffull) | ((a & 0xffff) % (b << 8));")
        t("idivb", "idivb %cl", 0, "b &= 0xff; if (!b || b == 0xff) b = 3; a = (uint64_t)(int64_t)(int8_t)a;")
    else:
        mk = (1 << bits) - 1
        t(f"div{s}", f"div{s} {rc}", 0, f"b &= {mk:#x}ull; if (!b) b = 1; d = (d & {mk:#x}ull) % b;")
        t(f"idiv{s}", f"idiv{s} {rc}", 0,
          f"b &= {mk:#x}ull; if (!b || b == {mk:#x}ull) b = 3; d = (a >> {bits - 1}) & 1 ? {mk:#x}ull : 0;")
for s, rc, ra, rd in SZ[:3]:
    t(f"bsf{s}", f"bsf{s} {rc},{ra}", ZF, "if (!b) b = 1;")
    t(f"bsr{s}", f"bsr{s} {rc},{ra}", ZF, "if (!b) b = 1;")
    t(f"bt{s}", f"bt{s} {rc},{ra}", CF)
    t(f"bts{s}", f"bts{s} {rc},{ra}", CF)
    t(f"btr{s}", f"btr{s} {rc},{ra}", CF)
    t(f"btc{s}", f"btc{s} {rc},{ra}", CF)
    t(f"bt{s}_imm", f"bt{s} $13,{ra}", CF)
    t(f"popcnt{s}", f"popcnt{s} {rc},{ra}", ALL)
    t(f"xadd{s}", f"xadd{s} {rc},{ra}", ALL)
    t(f"cmpxchg{s}", f"cmpxchg{s} {rd},{rc}", ALL, "if (b & 1) a = b;")
    t(f"xchg{s}", f"xchg{s} {rc},{ra}", 0)
    t(f"movzb{s}", f"movzb{s if s != 'w' else 'w'} %cl,{ra}", 0)
    t(f"movsb{s}", f"movsb{s if s != 'w' else 'w'} %cl,{ra}", 0)
t("movzwl", "movzwl %cx,%eax", 0)
t("movswq", "movswq %cx,%rax", 0)
t("movslq", "movslq %ecx,%rax", 0)
t("bswapq", "bswapq %rax", 0)
t("bswapl", "bswapl %eax", 0)
t("cbw", "cbtw", 0)
t("cwde", "cwtl", 0)
t("cdqe", "cltq", 0)
t("cwd", "cwtd", 0)
t("cdq", "cltd", 0)
t("cqo", "cqto", 0)
t("lahf", "lahf", ALL)
t("sahf", "sahf", ALL)
t("cmc", "cmc", ALL)
t("stc", "stc", ALL)
t("clc", "clc", ALL)
t("leaq", "leaq 0x7f(%rax,%rcx,4),%rdx", 0)
t("leal", "leal -9(%eax,%ecx,8),%edx", 0)
t("leaw", "leaw 0x7fff(%rax,%rcx),%dx", 0)
for cc in ["o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"]:
    t(f"set{cc}", f"set{cc} %al", 0)
    t(f"cmov{cc}q", f"cmov{cc}q %rcx,%rax", 0)
    t(f"cmov{cc}l", f"cmov{cc}l %ecx,%eax", 0)
    t(f"cmov{cc}w", f"cmov{cc}w %cx,%ax", 0)
t("adcx_sbb", "sbbq %rax,%rax", ALL)
t("salc_like", "setc %dl; negb %dl", ALL)

# SSE: xmm0 op xmm1 (both from the inputs a,b,c,d), then xmm0 and MXCSR
S = []


def s(name, asm, fix=""):
    S.append((name, asm, fix))


for p in ["ps", "pd", "ss", "sd"]:
    for op in ["add", "sub", "mul", "div", "min", "max", "sqrt"]:
        s(f"{op}{p}", f"{op}{p} %xmm1,%xmm0")
    for k in range(8):
        s(f"cmp{k}{p}", f"cmp{p} ${k},%xmm1,%xmm0")
for p in ["ps", "pd"]:
    for op in ["and", "andn", "or", "xor", "unpckl", "unpckh"]:
        s(f"{op}{p}", f"{op}{p} %xmm1,%xmm0")
    s(f"shuf{p}", f"shuf{p} $0x1b,%xmm1,%xmm0")
for op in ["comiss", "ucomiss", "comisd", "ucomisd"]:
    s(op, f"{op} %xmm1,%xmm0")
for op in ["cvtps2pd", "cvtpd2ps", "cvtss2sd", "cvtsd2ss", "cvtdq2ps", "cvtps2dq", "cvttps2dq", "cvtdq2pd", "cvtpd2dq", "cvttpd2dq",
           "movsldup", "movshdup", "movddup", "haddps", "haddpd", "hsubps", "hsubpd", "addsubps", "addsubpd", "movhlps", "movlhps",
           "rcpps_skip"]:
    if op.endswith("_skip"):
        continue
    s(op, f"{op} %xmm1,%xmm0")
s("cvtsi2sdq", "cvtsi2sdq %rax,%xmm0")
s("cvtsi2ssl", "cvtsi2ssl %eax,%xmm0")
s("cvttsd2si", "cvttsd2si %xmm1,%rax")
s("cvtsd2si", "cvtsd2si %xmm1,%rax")
s("cvttss2si", "cvttss2si %xmm1,%eax")
s("cvtss2si", "cvtss2si %xmm1,%rax")
for op in ["paddb", "paddw", "paddd", "paddq", "psubb", "psubw", "psubd", "psubq", "paddsb", "paddsw", "paddusb", "paddusw",
           "psubsb", "psubsw", "psubusb", "psubusw", "pmullw", "pmulhw", "pmulhuw", "pmuludq", "pmaddwd", "pavgb", "pavgw",
           "pminub", "pmaxub", "pminsw", "pmaxsw", "psadbw", "pcmpeqb", "pcmpeqw", "pcmpeqd", "pcmpgtb", "pcmpgtw", "pcmpgtd",
           "pand", "pandn", "por", "pxor", "psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad",
           "packsswb", "packuswb", "packssdw", "punpcklbw", "punpcklwd", "punpckldq", "punpcklqdq", "punpckhbw", "punpckhwd",
           "punpckhdq", "punpckhqdq",
           "pshufb", "phaddw", "phaddd", "phaddsw", "pmaddubsw", "phsubw", "phsubd", "phsubsw", "psignb", "psignw", "psignd",
           "pmulhrsw", "pabsb", "pabsw", "pabsd",
           "pmuldq", "pcmpeqq", "packusdw", "pminsb", "pminsd", "pminuw", "pminud", "pmaxsb", "pmaxsd", "pmaxuw", "pmaxud",
           "pmulld", "phminposuw", "pmovsxbw", "pmovsxbd", "pmovsxbq", "pmovsxwd", "pmovsxwq", "pmovsxdq", "pmovzxbw",
           "pmovzxbd", "pmovzxbq", "pmovzxwd", "pmovzxwq", "pmovzxdq", "pcmpgtq", "ptest"]:
    fix = ""
    if op in ("psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad"):
        fix = "y[0] %= 70; y[1] = 0;"
    s(op, f"{op} %xmm1,%xmm0", fix)
for k in [0, 1, 3, 8, 15]:
    s(f"pshufd{k}", f"pshufd ${k * 17},%xmm1,%xmm0")
    s(f"pshuflw{k}", f"pshuflw ${k * 17},%xmm1,%xmm0")
    s(f"pshufhw{k}", f"pshufhw ${k * 17},%xmm1,%xmm0")
    s(f"palignr{k}", f"palignr ${k},%xmm1,%xmm0")
    s(f"pslldq{k}", f"pslldq ${k},%xmm0")
    s(f"psrldq{k}", f"psrldq ${k},%xmm0")
    s(f"psllwi{k}", f"psllw ${k},%xmm0")
    s(f"psradi{k}", f"psrad ${k * 2},%xmm0")
    s(f"psrlqi{k}", f"psrlq ${k * 4},%xmm0")
    s(f"roundps{k}", f"roundps ${k & 0xf},%xmm1,%xmm0")
    s(f"roundsd{k}", f"roundsd ${k & 0xf},%xmm1,%xmm0")
    s(f"blendps{k}", f"blendps ${k},%xmm1,%xmm0")
    s(f"pblendw{k}", f"pblendw ${k * 17},%xmm1,%xmm0")
    s(f"insertps{k}", f"insertps ${k * 17},%xmm1,%xmm0")
    s(f"mpsadbw{k}", f"mpsadbw ${k & 7},%xmm1,%xmm0")
    s(f"dpps{k}", f"dpps ${(k * 37) & 0xff},%xmm1,%xmm0")
for k in [0x00, 0x04, 0x08, 0x0c, 0x01, 0x0d, 0x10, 0x34, 0x40, 0x4c, 0x1a, 0x30, 0x0a, 0x45]:
    s(f"pcmpistri{k:02x}", f"pcmpistri ${k},%xmm1,%xmm0")
    s(f"pcmpistrm{k:02x}", f"pcmpistrm ${k},%xmm1,%xmm0")
    s(f"pcmpestri{k:02x}", f"pcmpestri ${k},%xmm1,%xmm0", "a %= 20; d %= 20; if (a & 1) a = -a; ")
    s(f"pcmpestrm{k:02x}", f"pcmpestrm ${k},%xmm1,%xmm0", "a %= 20; d %= 20;")
s("pmovmskb", "pmovmskb %xmm1,%eax")
s("movmskps", "movmskps %xmm1,%eax")
s("movmskpd", "movmskpd %xmm1,%eax")
s("pextrw", "pextrw $5,%xmm1,%eax")
s("pinsrw", "pinsrw $3,%ecx,%xmm0")
s("pextrb", "pextrb $9,%xmm1,%eax")
s("pextrd", "pextrd $2,%xmm1,%eax")
s("pextrq", "pextrq $1,%xmm1,%rax")
s("pinsrb", "pinsrb $11,%ecx,%xmm0")
s("pinsrd", "pinsrd $1,%ecx,%xmm0")
s("pinsrq", "pinsrq $1,%rcx,%xmm0")
s("extractps", "extractps $3,%xmm1,%eax")
s("movq_x2r", "movq %xmm1,%rax")
s("movd_r2x", "movd %ecx,%xmm0")
s("movq_xx", "movq %xmm1,%xmm0")
s("movss_xx", "movss %xmm1,%xmm0")
s("movsd_xx", "movsd %xmm1,%xmm0")
s("crc32b", "crc32b %cl,%eax")
s("crc32q", "crc32q %rcx,%rax")
s("blendvps", "movdqa %xmm1,%xmm2; pxor %xmm0,%xmm2; movaps %xmm2,%xmm0; blendvps %xmm0,%xmm1,%xmm2; movaps %xmm2,%xmm0")
s("pblendvb", "movdqa %xmm1,%xmm2; pblendvb %xmm0,%xmm1,%xmm2; movaps %xmm2,%xmm0")

# x87: st0 = x, st1 = y (doubles from the inputs), under a control word
# (rounding, precision); then st0 as 80 bits and the status word
X = []


def x(name, asm, fix=""):
    X.append((name, asm, fix))


for op in ["fadd", "fsub", "fsubr", "fmul", "fdiv", "fdivr"]:
    x(op, f"{op} %st(1),%st")
    x(op + "p", f"{op}p %st,%st(1)")
# The transcendental instructions (FSIN FCOS FSINCOS FPTAN FPATAN FYL2X
# FYL2XP1 F2XM1) are left out: their last bits differ between Intel and AMD
# processors, and mvplat gives the host's.
for op in ["fsqrt", "fabs", "fchs", "frndint", "fxtract", "fprem", "fprem1", "fscale", "fxam", "ftst", "fcom", "fucom", "fcomp", "fucompp", "fld1", "fldpi",
           "fldl2e", "fldl2t", "fldlg2", "fldln2", "fldz"]:
    x(op, op)
x("fcomi", "fcomi %st(1),%st")
x("fucomi", "fucomi %st(1),%st")
x("fcmovb", "fcmovb %st(1),%st")
x("fistpll", "fistpll (%[m]); fldz")
x("fistpl", "fistpl (%[m]); fldz")
x("fisttpll", "fisttpll (%[m]); fldz")
x("fstps", "fstps (%[m]); flds (%[m])")
x("fstpl", "fstpl (%[m]); fldl (%[m])")
x("fbstp", "fbstp (%[m]); fbld (%[m])", "xa = (double)(int64_t)(xa * 1000); ")
x("fxch_sub", "fxch %st(1); fsub %st(1),%st")
x("frstor", "fnsave (%[m]); frstor (%[m]); faddp")

out = sys.stdout
out.write("// Generated by genalu.py: do not edit.\n#include \"rt.h\"\n\n")
out.write(r'''
static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static const uint64_t special[] = {0, 1, 2, 3, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff, 0x80000000,
    0xffffffff, 0x100000000ull, 0x7fffffffffffffffull, 0x8000000000000000ull, ~0ull, 0x1f, 0x20, 0x3f, 0x40, 0x41, 0xfffffffffffffffeull};
static uint64_t pick(void) {
    unsigned k = rnd() % 8;
    if (k < 2) return special[rnd() % (sizeof special / sizeof special[0])];
    if (k == 2) return rnd() & 0xff;
    if (k == 3) return rnd() & 0xffff;
    if (k == 4) return rnd() & 0xffffffff;
    return rnd();
}
// floating-point inputs: zeros, infinities, NaNs (quiet and signalling), denormals, ordinary values
static const uint32_t fsp[] = {0, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00001u,
    0x7f800001u, 0x00000001u, 0x807fffffu, 0x7f7fffffu, 0x40490fdbu, 0x4f000000u, 0xcf000000u, 0x3f000000u, 0x4b000001u};
static const uint64_t dsp[] = {0, 0x8000000000000000ull, 0x3ff0000000000000ull, 0xbff0000000000000ull, 0x7ff0000000000000ull,
    0xfff0000000000000ull, 0x7ff8000000000000ull, 0xfff8000000000001ull, 0x7ff0000000000001ull, 1, 0x800fffffffffffffull,
    0x7fefffffffffffffull, 0x400921fb54442d18ull, 0x43e0000000000000ull, 0xc3e0000000000000ull, 0x3fe0000000000000ull,
    0x4330000000000001ull, 0x41dfffffffc00000ull};
static void fpick(uint64_t* v) {
    unsigned k = rnd() % 4;
    if (k == 0) { for (int i = 0; i < 2; i++) v[i] = (uint64_t)fsp[rnd() % 17] | (uint64_t)fsp[rnd() % 17] << 32; }
    else if (k == 1) { for (int i = 0; i < 2; i++) v[i] = dsp[rnd() % 18]; }
    else if (k == 2) { for (int i = 0; i < 2; i++) { uint32_t a = 0x3c000000u + (uint32_t)(rnd() % 0x8000000u), b = 0x3c000000u + (uint32_t)(rnd() % 0x8000000u); if (rnd() & 1) a |= 0x80000000u; v[i] = a | (uint64_t)b << 32; } }
    else { v[0] = pick(); v[1] = pick(); }
}
// Each instruction's results fold into one FNV-1a hash per instruction
// (-DFULL prints every line instead, to find the input that differs).
static uint64_t h = 0xcbf29ce484222325ull;
static void mix(uint64_t v) { for (int k = 0; k < 8; k++) { h ^= (v >> (8 * k)) & 0xff; h *= 0x100000001b3ull; } }
static void line(const char* n, int i, uint64_t a, uint64_t b, uint64_t d, uint64_t f) {
#ifdef FULL
    puts_(n); putch(' '); putdec(i); putch(' ');
    puthex(a, 16); putch(' '); puthex(b, 16); putch(' '); puthex(d, 16); putch(' '); puthex(f, 4); putch('\n');
#else
    (void)n; (void)i; mix(a); mix(b); mix(d); mix(f);
#endif
}
static void xline(const char* n, int i, const uint64_t* x, uint64_t a, uint64_t c, uint32_t mx, uint64_t f) {
#ifdef FULL
    puts_(n); putch(' '); putdec(i); putch(' ');
    puthex(x[1], 16); puthex(x[0], 16); putch(' '); puthex(a, 16); putch(' '); puthex(c, 16); putch(' '); puthex(mx, 4); putch(' '); puthex(f, 4); putch('\n');
#else
    (void)n; (void)i; mix(x[0]); mix(x[1]); mix(a); mix(c); mix(mx); mix(f);
#endif
}
static void done(const char* n) {
#ifndef FULL
    puts_(n); putch(' '); puthex(h, 16); putch('\n');
    h = 0xcbf29ce484222325ull;
#else
    (void)n;
#endif
}
#define N 48
''')
for i, (name, asm, mask, fix) in enumerate(T):
    asm = asm.replace("%", "%%")
    out.write(f'''static void t{i}(void) {{
    for (int i = 0; i < N; i++) {{
        uint64_t a = pick(), b = pick(), d = pick(), f = rnd() & 0x8d5, fl;
        {fix}
        uint64_t ra = a, rb = b, rd = d;
        __asm__ volatile("push %[f]\\n popfq\\n {asm}\\n pushfq\\n pop %[fl]" : "+a"(ra), "+c"(rb), "+d"(rd), [fl] "=&r"(fl) : [f] "r"(f) : "cc", "memory");
        line("{name}", i, ra, rb, rd, fl & {mask:#x});
    }}
    done("{name}");
}}
''')
for i, (name, asm, fix) in enumerate(S):
    asm = asm.replace("%", "%%")
    out.write(f'''static void s{i}(void) {{
    for (int i = 0; i < N; i++) {{
        uint64_t x[2], y[2], r[2], fl;
        fpick(x); fpick(y);
        uint64_t a = pick(), c = pick(), d = pick();
        {fix}
        uint32_t mx = 0x1f80, mo;
        if (i % 5 == 4) mx |= (uint32_t)(rnd() % 4) << 13;
        if (i % 7 == 6) mx |= 0x8040;
        uint64_t ra = a, rc = c, rd = d;
        __asm__ volatile("ldmxcsr %[mx]\\n movdqu %[x],%%xmm0\\n movdqu %[y],%%xmm1\\n push $0\\n popfq\\n {asm}\\n pushfq\\n pop %[fl]\\n movdqu %%xmm0,%[r]\\n stmxcsr %[mo]\\n mov $0x1f80,%%r8d\\n push %%r8\\n ldmxcsr (%%rsp)\\n pop %%r8"
                         : "+a"(ra), "+c"(rc), "+d"(rd), [fl] "=&r"(fl), [r] "=m"(r), [mo] "=m"(mo)
                         : [x] "m"(x), [y] "m"(y), [mx] "m"(mx) : "xmm0", "xmm1", "xmm2", "r8", "cc", "memory");
        xline("{name}", i, r, ra, rc, mo, fl & 0x8d5);
    }}
    done("{name}");
}}
''')
for i, (name, asm, fix) in enumerate(X):
    asm = asm.replace("%", "%%").replace("%%[m]", "%[m]")
    out.write(f'''static void x{i}(void) {{
    for (int i = 0; i < N; i++) {{
        uint64_t p[2], q[2];
        fpick(p); fpick(q);
        double xa, ya;
        __builtin_memcpy(&xa, &p[0], 8); __builtin_memcpy(&ya, &q[0], 8);
        if (i % 3 == 1) {{ xa = (double)(int64_t)(rnd() % 2001) - 1000; ya = (double)(int64_t)(rnd() % 41) - 20; }}
        {fix}
        uint16_t cw = 0x37f, sw;
        if (i % 4 == 3) cw = (uint16_t)(0x37f & ~0x300) | (uint16_t)(rnd() % 4) << 8 | (uint16_t)(rnd() % 4) << 10;
        uint8_t r80[16] = {{0}}, m[112] = {{0}};
        __asm__ volatile("fninit\\n fldcw %[cw]\\n fldl %[y]\\n fldl %[x]\\n {asm}\\n fstpt %[r]\\n fnstsw %%ax\\n mov %%ax,%[sw]\\n fninit"
                         : [r] "=m"(r80), [sw] "=m"(sw) : [x] "m"(xa), [y] "m"(ya), [cw] "m"(cw), [m] "r"(m) : "rax", "memory", "cc");
        uint64_t lo, hi = 0, mm;
        __builtin_memcpy(&lo, r80, 8); __builtin_memcpy(&hi, r80 + 8, 2); __builtin_memcpy(&mm, m, 8);
        line("{name}", i, lo, hi, mm, sw);
    }}
    done("{name}");
}}
''')
out.write("int main(void) {\n")
for i in range(len(T)):
    out.write(f"    t{i}();\n")
for i in range(len(S)):
    out.write(f"    s{i}();\n")
for i in range(len(X)):
    out.write(f"    x{i}();\n")
out.write('    puts_("alu: done\\n");\n    return 0;\n}\n')
