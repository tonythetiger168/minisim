#!/usr/bin/env python3
"""genavx.py - writes avx.c: the VEX-encoded instructions (AVX, AVX2, FMA,
F16C, BMI1, BMI2) at 128 and 256 bits, with register and memory operands
(some RIP-relative with an immediate after them), each run on random and
boundary inputs. Like alu.c it runs on mvplat (bare metal) and natively on
an x86-64 host with these extensions (-DNATIVE): the host processor is the
reference and the two outputs must be identical.
Inputs: ymm0 (the destination), ymm1, ymm2, ymm3, a 256-byte buffer at %[m]
(and avx_mem, the same buffer, for RIP-relative operands), rax, rcx, rdx.
Each case hashes ymm0-ymm3, the buffer, rax, rcx, rdx, MXCSR and the flags."""
import sys

CF, PF, AF, ZF, SF, OF = 1, 4, 0x10, 0x40, 0x80, 0x800
ALL = CF | PF | AF | ZF | SF | OF
A = []  # (name, asm, flag mask, fix)


def a(name, asm, mask=0, fix=""):
    A.append((name, asm, mask, fix))


def both(name, asm, fix=""):
    """the 256-bit form, and the 128-bit one (ymm -> xmm)"""
    a(name + "_y", asm, 0, fix)
    a(name + "_x", asm.replace("%ymm", "%xmm"), 0, fix)


# ---- floating point, packed
for p in ["ps", "pd"]:
    for op in ["add", "sub", "mul", "div", "min", "max", "and", "andn", "or", "xor", "hadd", "hsub", "addsub", "unpckl", "unpckh"]:
        both(f"v{op}{p}", f"v{op}{p} %ymm2,%ymm1,%ymm0")
    both(f"vsqrt{p}", f"vsqrt{p} %ymm1,%ymm0")
    both(f"vadd{p}_m", f"vadd{p} (%[m]),%ymm1,%ymm0")
    both(f"vround{p}", f"vround{p} $9,%ymm1,%ymm0")
    both(f"vround{p}_mx", f"vround{p} $4,%ymm1,%ymm0")
    both(f"vblendv{p}", f"vblendv{p} %ymm3,%ymm2,%ymm1,%ymm0")
    both(f"vmovmsk{p}", f"vmovmsk{p} %ymm1,%eax")
    both(f"vtest{p}", f"vtest{p} %ymm2,%ymm1", )
    A[-1] = (A[-1][0], A[-1][1], CF | ZF | SF | OF | AF | PF, "")
    A[-2] = (A[-2][0], A[-2][1], CF | ZF | SF | OF | AF | PF, "")
    both(f"vmaskmov{p}_ld", f"vmaskmov{p} (%[m]),%ymm1,%ymm0")
    both(f"vmaskmov{p}_st", f"vmaskmov{p} %ymm2,%ymm1,(%[m])")
    for k in [0, 1, 2, 3, 4, 7, 8, 0xd, 0x11, 0x13, 0x18, 0x1d, 0x1f]:
        both(f"vcmp{p}_{k}", f"vcmp{p} ${k},%ymm2,%ymm1,%ymm0")
    both(f"vcmp{p}_rip", f"vcmp{p} $1,avx_mem(%%rip),%ymm1,%ymm0")
for k in [0x1b, 0xe4, 0x4e, 0x00, 0xff]:
    both(f"vshufps{k}", f"vshufps ${k},%ymm2,%ymm1,%ymm0")
    both(f"vpermilps{k}", f"vpermilps ${k},%ymm1,%ymm0")
    both(f"vblendps{k}", f"vblendps ${k},%ymm2,%ymm1,%ymm0")
    both(f"vdpps{k}", f"vdpps ${k},%ymm2,%ymm1,%ymm0")
for k in [0, 5, 0xa, 0xf]:
    both(f"vshufpd{k}", f"vshufpd ${k},%ymm2,%ymm1,%ymm0")
    both(f"vpermilpd{k}", f"vpermilpd ${k},%ymm1,%ymm0")
    both(f"vblendpd{k}", f"vblendpd ${k},%ymm2,%ymm1,%ymm0")
both("vpermilps_v", "vpermilps %ymm2,%ymm1,%ymm0")
both("vpermilpd_v", "vpermilpd %ymm2,%ymm1,%ymm0")
a("vdppd", "vdppd $0x31,%xmm2,%xmm1,%xmm0")
for k in [0x20, 0x31, 0x13, 0x02, 0x88, 0x08]:
    a(f"vperm2f128_{k:x}", f"vperm2f128 ${k},%ymm2,%ymm1,%ymm0")
    a(f"vperm2i128_{k:x}", f"vperm2i128 ${k},%ymm2,%ymm1,%ymm0")
for k in [0, 1]:
    a(f"vinsertf128_{k}", f"vinsertf128 ${k},%xmm2,%ymm1,%ymm0")
    a(f"vinserti128_m{k}", f"vinserti128 ${k},(%[m]),%ymm1,%ymm0")
    a(f"vextractf128_{k}", f"vextractf128 ${k},%ymm1,%xmm0")
    a(f"vextracti128_m{k}", f"vextracti128 ${k},%ymm1,(%[m])")
a("vbroadcastss_m", "vbroadcastss (%[m]),%ymm0")
a("vbroadcastss_r", "vbroadcastss %xmm1,%ymm0")
a("vbroadcastss_x", "vbroadcastss %xmm1,%xmm0")
a("vbroadcastsd", "vbroadcastsd %xmm1,%ymm0")
a("vbroadcastf128", "vbroadcastf128 (%[m]),%ymm0")
a("vbroadcasti128", "vbroadcasti128 16(%[m]),%ymm0")
for p in ["ss", "sd"]:
    for op in ["add", "sub", "mul", "div", "min", "max", "sqrt"]:
        a(f"v{op}{p}", f"v{op}{p} %xmm2,%xmm1,%xmm0")
    a(f"vadd{p}_m", f"vadd{p} (%[m]),%xmm1,%xmm0")
    a(f"vround{p}", f"vround{p} $1,%xmm2,%xmm1,%xmm0")
    a(f"vcmp{p}", f"vcmp{p} $0x1d,%xmm2,%xmm1,%xmm0")
    a(f"vcomi{p}", f"vcomi{p} %xmm2,%xmm1", ALL)
    a(f"vucomi{p}", f"vucomi{p} %xmm2,%xmm1", ALL)
    a(f"vmov{p}_rr", f"vmov{p} %xmm2,%xmm1,%xmm0")
    a(f"vmov{p}_ld", f"vmov{p} (%[m]),%xmm0")
    a(f"vmov{p}_st", f"vmov{p} %xmm1,(%[m])")
    a(f"vcvtsi2{p}q", f"vcvtsi2{p}q %rax,%xmm1,%xmm0")
    a(f"vcvtsi2{p}l", f"vcvtsi2{p}l %ecx,%xmm1,%xmm0")
    a(f"vcvtt{p}2si", f"vcvtt{p}2si %xmm1,%rax")
    a(f"vcvt{p}2si", f"vcvt{p}2si %xmm1,%eax")
a("vcvtss2sd", "vcvtss2sd %xmm2,%xmm1,%xmm0")
a("vcvtsd2ss", "vcvtsd2ss %xmm2,%xmm1,%xmm0")
for op, s, d in [("vcvtps2pd", "%xmm1", "%ymm0"), ("vcvtps2pd", "%xmm1", "%xmm0"), ("vcvtpd2ps", "%ymm1", "%xmm0"), ("vcvtpd2psx", "%xmm1", "%xmm0"),
                 ("vcvtdq2pd", "%xmm1", "%ymm0"), ("vcvtdq2pd", "%xmm1", "%xmm0"), ("vcvtpd2dq", "%ymm1", "%xmm0"), ("vcvttpd2dq", "%ymm1", "%xmm0"),
                 ("vcvtdq2ps", "%ymm1", "%ymm0"), ("vcvtps2dq", "%ymm1", "%ymm0"), ("vcvttps2dq", "%ymm1", "%ymm0"), ("vcvttps2dq", "%xmm1", "%xmm0")]:
    a(f"{op}_{s[1]}{d[1]}", f"{op} {s},{d}")
a("vcvtps2pd_m", "vcvtps2pd (%[m]),%ymm0")
a("vcvtpd2psy_m", "vcvtpd2psy (%[m]),%xmm0")
for p, ld in [("movaps", "(%[m])"), ("movups", "8(%[m])"), ("movapd", "32(%[m])"), ("movdqa", "(%[m])"), ("movdqu", "1(%[m])"), ("lddqu", "3(%[m])"), ("movntdqa", "(%[m])")]:
    both(f"v{p}_ld", f"v{p} {ld},%ymm0")
for p, st in [("movaps", "(%[m])"), ("movups", "8(%[m])"), ("movdqa", "32(%[m])"), ("movdqu", "5(%[m])"), ("movntps", "(%[m])"), ("movntdq", "32(%[m])")]:
    both(f"v{p}_st", f"v{p} %ymm1,{st}")
both("vmovaps_rr", "vmovaps %ymm1,%ymm0")
both("vmovsldup", "vmovsldup %ymm1,%ymm0")
both("vmovshdup", "vmovshdup %ymm1,%ymm0")
both("vmovddup", "vmovddup %ymm1,%ymm0")
a("vmovlps_ld", "vmovlps (%[m]),%xmm1,%xmm0")
a("vmovhpd_ld", "vmovhpd 8(%[m]),%xmm1,%xmm0")
a("vmovhlps", "vmovhlps %xmm2,%xmm1,%xmm0")
a("vmovlhps", "vmovlhps %xmm2,%xmm1,%xmm0")
a("vmovhps_st", "vmovhps %xmm1,(%[m])")
a("vmovd_r2x", "vmovd %ecx,%xmm0")
a("vmovq_r2x", "vmovq %rcx,%xmm0")
a("vmovq_x2r", "vmovq %xmm1,%rax")
a("vmovd_x2m", "vmovd %xmm1,4(%[m])")
a("vmovq_xx", "vmovq %xmm1,%xmm0")
a("vmovq_m", "vmovq 8(%[m]),%xmm0")
a("vzeroupper", "vzeroupper")
a("vzeroall", "vzeroall")
a("xsave_ymm", "xsave (%[m]); vxorps %ymm0,%ymm0,%ymm0; vxorps %ymm1,%ymm1,%ymm1; xrstor (%[m])", 0, "XS;ra = 7; rd = 0;")

# ---- integer (AVX2 at 256 bits)
for op in ["vpaddb", "vpaddw", "vpaddd", "vpaddq", "vpsubb", "vpsubq", "vpaddsb", "vpaddusw", "vpsubsw", "vpsubusb", "vpmullw", "vpmulld", "vpmulhw",
           "vpmulhuw", "vpmuludq", "vpmuldq", "vpmaddwd", "vpmaddubsw", "vpmulhrsw", "vpsadbw", "vpavgb", "vpavgw", "vpcmpeqb", "vpcmpeqw",
           "vpcmpeqd", "vpcmpeqq", "vpcmpgtb", "vpcmpgtw", "vpcmpgtd", "vpcmpgtq", "vpminsb", "vpminsw", "vpminsd", "vpminub", "vpminuw", "vpminud",
           "vpmaxsb", "vpmaxsd", "vpmaxub", "vpmaxud", "vpsignb", "vpsignw", "vpsignd", "vpshufb", "vphaddw", "vphaddd", "vphaddsw", "vphsubw",
           "vphsubd", "vpunpcklbw", "vpunpckhbw", "vpunpcklwd", "vpunpckhdq", "vpunpcklqdq", "vpunpckhqdq", "vpacksswb", "vpackuswb", "vpackssdw",
           "vpackusdw", "vpand", "vpandn", "vpor", "vpxor", "vpsllw", "vpslld", "vpsllq", "vpsrlw", "vpsrld", "vpsrlq", "vpsraw", "vpsrad",
           "vpsllvd", "vpsllvq", "vpsrlvd", "vpsrlvq", "vpsravd", "vpermd", "vpermps"]:
    if op in ("vpsllw", "vpslld", "vpsllq", "vpsrlw", "vpsrld", "vpsrlq", "vpsraw", "vpsrad"):
        both(op, f"{op} %xmm2,%ymm1,%ymm0", "z[0] &= 0x3f;")
        both(op + "_m", f"{op} 8(%[m]),%ymm1,%ymm0", "mm[1] &= 0x1f;")
        both(op + "_i", f"{op} $5,%ymm1,%ymm0")
        continue
    if op in ("vpermd", "vpermps"):
        a(op, f"{op} %ymm2,%ymm1,%ymm0")
        continue
    both(op, f"{op} %ymm2,%ymm1,%ymm0")
both("vpaddd_m", "vpaddd 4(%[m]),%ymm1,%ymm0")
both("vpsllvd_big", "vpsllvd %ymm2,%ymm1,%ymm0", "for (int k = 0; k < 4; k++) z[k] &= 0x0000003f0000001full;")
both("vpsravd_big", "vpsravd %ymm2,%ymm1,%ymm0", "for (int k = 0; k < 4; k++) z[k] &= 0x0000003f0000001full;")
both("vpsrlvq_big", "vpsrlvq %ymm2,%ymm1,%ymm0", "for (int k = 0; k < 4; k++) z[k] &= 0x7f;")
for op in ["vpabsb", "vpabsw", "vpabsd"]:
    both(op, f"{op} %ymm1,%ymm0")
for k in [0, 3, 7, 13, 16, 17]:
    both(f"vpslldq{k}", f"vpslldq ${k},%ymm1,%ymm0")
    both(f"vpsrldq{k}", f"vpsrldq ${k},%ymm1,%ymm0")
    both(f"vpsrlq_i{k}", f"vpsrlq ${k * 4},%ymm1,%ymm0")
    both(f"vpalignr{k}", f"vpalignr ${k},%ymm2,%ymm1,%ymm0")
for k in [0x1b, 0xe4, 0x4e, 0x00]:
    both(f"vpshufd{k}", f"vpshufd ${k},%ymm1,%ymm0")
    both(f"vpshufhw{k}", f"vpshufhw ${k},%ymm1,%ymm0")
    both(f"vpshuflw{k}", f"vpshuflw ${k},%ymm1,%ymm0")
    both(f"vpblendw{k}", f"vpblendw ${k},%ymm2,%ymm1,%ymm0")
    both(f"vpblendd{k}", f"vpblendd ${k},%ymm2,%ymm1,%ymm0")
    a(f"vpermq{k}", f"vpermq ${k},%ymm1,%ymm0")
    a(f"vpermpd{k}", f"vpermpd ${k},%ymm1,%ymm0")
for k in [0, 5, 0x2a, 0x3f]:
    both(f"vmpsadbw{k}", f"vmpsadbw ${k},%ymm2,%ymm1,%ymm0")
both("vpblendvb", "vpblendvb %ymm3,%ymm2,%ymm1,%ymm0")
both("vpshufd_rip", "vpshufd $0x1b,avx_mem(%%rip),%ymm0")
both("vpalignr_rip", "vpalignr $5,avx_mem(%%rip),%ymm1,%ymm0")
a("vpermq_rip", "vpermq $0x1b,avx_mem(%%rip),%ymm0")
both("vptest", "vptest %ymm2,%ymm1")
A[-1] = (A[-1][0], A[-1][1], ALL, "")
A[-2] = (A[-2][0], A[-2][1], ALL, "")
both("vpmovmskb", "vpmovmskb %ymm1,%eax")
for op in ["vpmovsxbw", "vpmovsxbd", "vpmovsxbq", "vpmovsxwd", "vpmovsxwq", "vpmovsxdq", "vpmovzxbw", "vpmovzxbd", "vpmovzxbq", "vpmovzxwd",
           "vpmovzxwq", "vpmovzxdq"]:
    a(op + "_y", f"{op} %xmm1,%ymm0")
    a(op + "_x", f"{op} %xmm1,%xmm0")
    a(op + "_m", f"{op} 8(%[m]),%ymm0")
for op, s in [("vpbroadcastb", "%xmm1"), ("vpbroadcastw", "%xmm1"), ("vpbroadcastd", "%xmm1"), ("vpbroadcastq", "%xmm1"),
              ("vpbroadcastb", "3(%[m])"), ("vpbroadcastd", "4(%[m])")]:
    both(f"{op}_{s[1]}", f"{op} {s},%ymm0")
both("vpmaskmovd_ld", "vpmaskmovd (%[m]),%ymm1,%ymm0")
both("vpmaskmovq_st", "vpmaskmovq %ymm2,%ymm1,(%[m])")
a("vphminposuw", "vphminposuw %xmm1,%xmm0")
a("vpinsrb", "vpinsrb $9,%ecx,%xmm1,%xmm0")
a("vpinsrw", "vpinsrw $3,%ecx,%xmm1,%xmm0")
a("vpinsrd", "vpinsrd $2,%ecx,%xmm1,%xmm0")
a("vpinsrq", "vpinsrq $1,%rcx,%xmm1,%xmm0")
a("vpinsrw_rip", "vpinsrw $5,avx_mem(%%rip),%xmm1,%xmm0")
a("vinsertps", "vinsertps $0x5a,%xmm2,%xmm1,%xmm0")
a("vpextrb", "vpextrb $9,%xmm1,%eax")
a("vpextrw", "vpextrw $5,%xmm1,%eax")
a("vpextrd_m", "vpextrd $2,%xmm1,4(%[m])")
a("vpextrq", "vpextrq $1,%xmm1,%rax")
a("vextractps", "vextractps $3,%xmm1,%eax")
a("vpcmpistri", "vpcmpistri $0x0c,%xmm2,%xmm1", ALL)
a("vpcmpestrm", "vpcmpestrm $0x44,%xmm2,%xmm1", ALL, "ra %= 20; rd %= 20;")
# (index kind, element size): the destination and mask are 128 bits for a
# qword index with dword elements, and a dword index with qword elements
# takes the index from an xmm register
for op, qi, n in [("vpgatherdd", 0, 4), ("vpgatherdq", 0, 8), ("vpgatherqd", 1, 4), ("vpgatherqq", 1, 8), ("vgatherdps", 0, 4),
                  ("vgatherdpd", 0, 8), ("vgatherqps", 1, 4), ("vgatherqpd", 1, 8)]:
    idx = "%xmm2" if (not qi and n == 8) else "%ymm2"
    dst, msk = ("%xmm0", "%xmm1") if (qi and n == 4) else ("%ymm0", "%ymm1")
    fix = "for (int k = 0; k < 4; k++) z[k] = " + ("rnd() % 24;" if qi else "(rnd() % 24) | (rnd() % 24) << 32;")
    a(op + "_y", f"{op} {msk},8(%[m],{idx},8),{dst}", 0, fix)
    a(op + "_x", f"{op} %xmm1,(%[m],%xmm2,4),%xmm0", 0, fix)
# legacy SSE with a RIP-relative operand and an immediate after it
a("cmpps_rip", "cmpps $2,avx_mem(%%rip),%xmm0")
a("pshufd_rip", "pshufd $0x39,avx_mem(%%rip),%xmm0")
a("roundpd_rip", "roundpd $1,avx_mem(%%rip),%xmm0")
a("palignr_rip", "palignr $3,avx_mem(%%rip),%xmm0")
a("shufps_rip", "shufps $0x8d,avx_mem(%%rip),%xmm0")
a("pinsrw_rip", "pinsrw $6,avx_mem(%%rip),%xmm0")
a("pextrd_rip", "pextrd $1,%xmm1,avx_mem(%%rip)")
a("insertps_rip", "insertps $0x30,avx_mem(%%rip),%xmm0")

# ---- FMA
for kind in ["fmadd", "fmsub", "fnmadd", "fnmsub", "fmaddsub", "fmsubadd"]:
    for order in ["132", "213", "231"]:
        for p in ["ps", "pd"]:
            both(f"v{kind}{order}{p}", f"v{kind}{order}{p} %ymm2,%ymm1,%ymm0")
        if "sub" in kind[-3:] or kind in ("fmadd", "fnmadd", "fmsub", "fnmsub"):
            if kind in ("fmaddsub", "fmsubadd"):
                continue
            for p in ["ss", "sd"]:
                a(f"v{kind}{order}{p}", f"v{kind}{order}{p} %xmm2,%xmm1,%xmm0")
    both(f"v{kind}231ps_m", f"v{kind}231ps (%[m]),%ymm1,%ymm0")

# ---- F16C
a("vcvtph2ps_y", "vcvtph2ps %xmm1,%ymm0")
a("vcvtph2ps_x", "vcvtph2ps %xmm1,%xmm0")
a("vcvtph2ps_m", "vcvtph2ps 2(%[m]),%ymm0")
for k in [0, 1, 2, 3, 4]:
    a(f"vcvtps2ph{k}_y", f"vcvtps2ph ${k},%ymm1,%xmm0")
    a(f"vcvtps2ph{k}_x", f"vcvtps2ph ${k},%xmm1,%xmm0")
a("vcvtps2ph_m", "vcvtps2ph $0,%ymm1,8(%[m])")
a("vcvtps2ph_small", "vcvtps2ph $0,%ymm1,%xmm0", 0, "for (int k = 0; k < 4; k++) y[k] = ((rnd() % 0x30000000u) + 0x30000000u) | ((rnd() % 0x10000000u) + 0x38000000u) << 32 | (rnd() & 1 ? 0x8000000000000000ull : 0);")

# ---- BMI1, BMI2, LZCNT, TZCNT (general registers; rax = rcx op rdx)
for s, rc, ra, rd in [("q", "%rcx", "%rax", "%rdx"), ("l", "%ecx", "%eax", "%edx")]:
    a(f"andn{s}", f"andn {rd},{rc},{ra}", ZF | SF | CF | OF)
    a(f"bextr{s}", f"bextr {rd},{rc},{ra}", ZF | CF | OF, "rd = (rd & 0xffff) % 0x5050;")
    a(f"bextr{s}_any", f"bextr {rd},{rc},{ra}", ZF | CF | OF)
    a(f"blsi{s}", f"blsi {rc},{ra}", ZF | SF | CF | OF)
    a(f"blsmsk{s}", f"blsmsk {rc},{ra}", ZF | SF | CF | OF)
    a(f"blsr{s}", f"blsr {rc},{ra}", ZF | SF | CF | OF)
    a(f"bzhi{s}", f"bzhi {rd},{rc},{ra}", ZF | SF | CF | OF, "rd &= 0x7f;")
    a(f"pdep{s}", f"pdep {rd},{rc},{ra}")
    a(f"pext{s}", f"pext {rd},{rc},{ra}")
    a(f"mulx{s}", f"mulx {rc},{ra},%r8; mov %r8,%rcx" if s == "q" else f"mulx {rc},{ra},%r8d; mov %r8,%rcx")
    a(f"rorx{s}", f"rorx $13,{rc},{ra}")
    a(f"sarx{s}", f"sarx {rd},{rc},{ra}")
    a(f"shlx{s}", f"shlx {rd},{rc},{ra}")
    a(f"shrx{s}", f"shrx {rd},{rc},{ra}")
    a(f"lzcnt{s}", f"lzcnt {rc},{ra}", ZF | CF)
    a(f"tzcnt{s}", f"tzcnt {rc},{ra}", ZF | CF)
    a(f"andn{s}_m", f"andn (%[m]),{rc},{ra}", ZF | SF | CF | OF)

out = sys.stdout
out.write("// Generated by genavx.py: do not edit.\n#include \"rt.h\"\n\n")
out.write(r'''
static uint64_t rs = 0x2545f4914f6cdd1dull;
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
static const uint32_t fsp[] = {0, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00001u,
    0x7f800001u, 0x00000001u, 0x807fffffu, 0x7f7fffffu, 0x40490fdbu, 0x4f000000u, 0xcf000000u, 0x3f000000u, 0x4b000001u,
    0x477fe000u, 0x477ff000u, 0x38800000u, 0x33800000u, 0x387fc000u};
static const uint64_t dsp[] = {0, 0x8000000000000000ull, 0x3ff0000000000000ull, 0xbff0000000000000ull, 0x7ff0000000000000ull,
    0xfff0000000000000ull, 0x7ff8000000000000ull, 0xfff8000000000001ull, 0x7ff0000000000001ull, 1, 0x800fffffffffffffull,
    0x7fefffffffffffffull, 0x400921fb54442d18ull, 0x43e0000000000000ull, 0xc3e0000000000000ull, 0x3fe0000000000000ull,
    0x4330000000000001ull, 0x41dfffffffc00000ull};
static void fpick(uint64_t* v) {
    for (int h = 0; h < 4; h += 2) {
        unsigned k = rnd() % 5;
        if (k == 0) { for (int i = h; i < h + 2; i++) v[i] = (uint64_t)fsp[rnd() % 22] | (uint64_t)fsp[rnd() % 22] << 32; }
        else if (k == 1) { for (int i = h; i < h + 2; i++) v[i] = dsp[rnd() % 18]; }
        else if (k == 2) { for (int i = h; i < h + 2; i++) { uint32_t a = 0x3c000000u + (uint32_t)(rnd() % 0x8000000u), b = 0x3c000000u + (uint32_t)(rnd() % 0x8000000u); if (rnd() & 1) a |= 0x80000000u; v[i] = a | (uint64_t)b << 32; } }
        else if (k == 3) { for (int i = h; i < h + 2; i++) { uint64_t e = 0x3f0 + rnd() % 0x20; v[i] = e << 52 | (rnd() & 0xfffffffffffffull) | (rnd() & 1) << 63; } }
        else { for (int i = h; i < h + 2; i++) v[i] = pick(); }
    }
}
uint64_t avx_mem[32] __attribute__((aligned(64)));
static uint8_t xsbuf[1088] __attribute__((aligned(64)));
static uint64_t h = 0xcbf29ce484222325ull;
static void mix(uint64_t v) { for (int k = 0; k < 8; k++) { h ^= (v >> (8 * k)) & 0xff; h *= 0x100000001b3ull; } }
static void done(const char* n) {
#ifdef FULL
    (void)n; return;
#endif
    puts_(n); putch(' '); puthex(h, 16); putch('\n');
    h = 0xcbf29ce484222325ull;
}
#define N 40
''')
for i, (name, asm, mask, fix) in enumerate(A):
    asm = asm.replace("%", "%%").replace("%%[m]", "%[m]").replace("%%%%rip", "%%rip")
    xs = fix.startswith("XS;")
    if xs:
        fix = fix[3:]
    out.write(f'''static void a{i}(void) {{
    for (int i = 0; i < N; i++) {{
        uint64_t x[4], y[4], z[4], w[4], r[16], fl;
        uint64_t* mm = avx_mem;
        fpick(x); fpick(y); fpick(z); fpick(w);
        for (int k = 0; k < 32; k += 4) fpick(mm + k);
        uint64_t ra = pick(), rc = pick(), rd = pick();
        {fix}
        uint32_t mx = 0x1f80, mo;
        if (i % 5 == 4) mx |= (uint32_t)(rnd() % 4) << 13;
        if (i % 7 == 6) mx |= 0x8040;
        uint8_t* m = {"xsbuf" if xs else "(uint8_t*)mm"};
        __asm__ volatile("ldmxcsr %[mx]\\n vmovdqu %[x],%%ymm0\\n vmovdqu %[y],%%ymm1\\n vmovdqu %[z],%%ymm2\\n vmovdqu %[w],%%ymm3\\n push $0\\n popfq\\n"
                         " {asm}\\n pushfq\\n pop %[fl]\\n vmovdqu %%ymm0,(%[r])\\n vmovdqu %%ymm1,32(%[r])\\n vmovdqu %%ymm2,64(%[r])\\n vmovdqu %%ymm3,96(%[r])\\n"
                         " stmxcsr %[mo]\\n mov $0x1f80,%%r8d\\n push %%r8\\n ldmxcsr (%%rsp)\\n pop %%r8\\n vzeroupper"
                         : "+a"(ra), "+c"(rc), "+d"(rd), [fl] "=&r"(fl), [mo] "=m"(mo)
                         : [x] "m"(x), [y] "m"(y), [z] "m"(z), [w] "m"(w), [mx] "m"(mx), [m] "r"(m), [r] "r"(r)
                         : "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "r8", "cc", "memory");
#ifdef FULL
        puts_("{name} "); putdec(i);
        for (int k = 0; k < 16; k++) {{ putch(k % 4 ? '.' : ' '); puthex(r[k], 16); }}
        h = 0xcbf29ce484222325ull; for (int k = 0; k < 32; k++) mix(mm[k]);
        putch(' '); puthex(h, 16); putch(' '); puthex(ra, 16); putch(' '); puthex(rc, 16); putch(' '); puthex(rd, 16);
        putch(' '); puthex(mo, 4); putch(' '); puthex(fl & {mask:#x}, 4); putch('\\n');
#else
        for (int k = 0; k < 16; k++) mix(r[k]);
        for (int k = 0; k < 32; k++) mix(mm[k]);
        mix(ra); mix(rc); mix(rd); mix(mo); mix(fl & {mask:#x});
#endif
    }}
    done("{name}");
}}
''')
out.write("int main(void) {\n")
out.write('''#ifndef NATIVE
    {   // AVX on: CR4.OSXSAVE, XCR0 = x87 | SSE | AVX
        uint64_t cr4;
        __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
        cr4 |= 1u << 18;
        __asm__ volatile("mov %0,%%cr4" : : "r"(cr4));
        __asm__ volatile("xsetbv" : : "c"(0), "a"(7), "d"(0));
    }
#endif
''')
for i in range(len(A)):
    out.write(f"    a{i}();\n")
out.write('    puts_("avx: done\\n");\n    return 0;\n}\n')
