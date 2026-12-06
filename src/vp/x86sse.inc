// x86sse.inc - SSE, SSE2, SSE3, SSSE3 and SSE4.1 / 4.2 (the 128-bit
// legacy-encoded forms), the 0F 38 and 0F 3A maps, MOVBE and CRC32.
// Floating point follows the SDM's rules exactly, whatever the host: NaN
// results are the first source's NaN (quieted), else the second's, else the
// "QNaN floating-point indefinite"; MXCSR's rounding control, DAZ and FTZ
// are honoured; its flags are the host's IEEE flags. Part of class
// x86::Machine.

union V {
    uint8_t b[16];
    int8_t sb[16];
    uint16_t w[8];
    int16_t sw[8];
    uint32_t d[4];
    int32_t sd[4];
    uint64_t q[2];
    int64_t sq[2];
    float f[4];
    double g[2];
};
static V xr(const Cpu& c, unsigned i) { V v; memcpy(&v, c.xmm[i], 16); return v; }
static void xw(Cpu& c, unsigned i, const V& v) { memcpy(c.xmm[i], &v, 16); }
// The r/m operand: a register, or `n` bytes of memory (the rest zero).
V xsrc(Cpu& c, const Dec& d, unsigned n = 16, bool aligned = false) {
    if (!d.mem) return xr(c, d.rm);
    V v{};
    const uint64_t lin = linEa(c, d);
    if (aligned && (lin & 15)) faultE(X_GP, 0);
    rdBytes(c, lin, &v, n, user(c));
    return v;
}
void sseAvail(Cpu& c, const Dec& d) {
    if ((c.cr0 & CR0_EM) || !(c.cr4 & CR4_OSFXSR)) undefinedOp(c, d);
    if (c.cr0 & CR0_TS) fault(X_NM);
}

// ------------------------------------------------- floating point helpers
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t gbits(double f) { uint64_t u; memcpy(&u, &f, 8); return u; }
static float bitsf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static double bitsg(uint64_t u) { double f; memcpy(&f, &u, 8); return f; }
static bool isSnan(float f) { const uint32_t u = fbits(f); return (u & 0x7f800000) == 0x7f800000 && (u & 0x7fffff) && !(u & 0x400000); }
static bool isSnan(double f) { const uint64_t u = gbits(f); return (u & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (u & 0xfffffffffffffull) && !(u & 0x8000000000000ull); }
static float fquiet(float f) { return bitsf(fbits(f) | 0x400000); }
static double fquiet(double f) { return bitsg(gbits(f) | 0x8000000000000ull); }
static float indef(float) { return bitsf(0xffc00000u); }
static double indef(double) { return bitsg(0xfff8000000000000ull); }
static bool denormal(float f) { const uint32_t u = fbits(f); return !(u & 0x7f800000) && (u & 0x7fffff); }
static bool denormal(double f) { const uint64_t u = gbits(f); return !(u & 0x7ff0000000000000ull) && (u & 0xfffffffffffffull); }

// MXCSR around an operation: rounding in, flags out.
struct FpScope {
    Cpu& c;
    int saved;
    explicit FpScope(Cpu& cpu) : c(cpu), saved(-1) {
        std::feclearexcept(FE_ALL_EXCEPT);
        const unsigned rc = c.mxcsr >> 13 & 3;
        if (rc) {
            saved = std::fegetround();
            static const int modes[4] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
            std::fesetround(modes[rc]);
        }
    }
    ~FpScope() {
        const int e = std::fetestexcept(FE_ALL_EXCEPT);
        uint32_t f = 0;
        if (e & FE_INVALID) f |= 1;
        if (e & FE_DIVBYZERO) f |= 4;
        if (e & FE_OVERFLOW) f |= 8;
        if (e & FE_UNDERFLOW) f |= 0x10;
        if (e & FE_INEXACT) f |= 0x20;
        c.mxcsr |= f;
        if (saved >= 0) std::fesetround(saved);
    }
};
// DAZ: a denormal input is zero. `den` is set when a denormal is used as
// it is (the DE flag, which the caller raises unless the operation was invalid).
template <class T> T daz(Cpu& c, T v, bool& den) {
    if (denormal(v)) {
        if (c.mxcsr & 0x40) return std::copysign(T(0), v);
        den = true;
    }
    return v;
}
template <class T> T daz(Cpu& c, T v) { bool d = false; return daz(c, v, d); }
template <class T> T ftz(Cpu& c, T r) {
    if ((c.mxcsr & 0x8000) && denormal(r)) { c.mxcsr |= 0x30; return std::copysign(T(0), r); }
    return r;
}
// op: 0 add, 1 mul, 2 sub, 3 div, 4 min, 5 max, 6 sqrt (of b)
template <class T> T fpOp(Cpu& c, unsigned op, T a, T b) {
    bool den = false;
    if (op != 6) a = daz(c, a, den);
    b = daz(c, b, den);
    if (op == 4 || op == 5) {
        if (std::isnan(a) || std::isnan(b)) { c.mxcsr |= 1; return b; }
        if (den) c.mxcsr |= 2;
        return op == 4 ? (a < b ? a : b) : (a > b ? a : b);
    }
    T r;
    {
        FpScope s(c);
        struct De {
            Cpu& c;
            bool den;
            ~De() { if (den && !std::fetestexcept(FE_INVALID | FE_DIVBYZERO)) c.mxcsr |= 2; }  // invalid and divide-by-zero come first
        } de{c, den && (op == 6 || !std::isnan(a)) && !std::isnan(b)};
        switch (op) {
            case 0: r = a + b; break;
            case 1: r = a * b; break;
            case 2: r = a - b; break;
            case 3: r = a / b; break;
            default: r = std::sqrt(b); break;
        }
        asm volatile("" : : "m"(r));
    }
    if (std::isnan(r)) {
        if (op == 6) r = std::isnan(b) ? fquiet(b) : indef(b);
        else if (std::isnan(a)) r = fquiet(a);
        else if (std::isnan(b)) r = fquiet(b);
        else r = indef(a);
    }
    return ftz(c, r);
}
// CMPPS / CMPSS predicates 0..7 (and the AVX ones up to 31).
template <class T> bool fpCmp(Cpu& c, unsigned p, T a, T b) {
    bool den = false;
    a = daz(c, a, den);
    b = daz(c, b, den);
    const bool un = std::isnan(a) || std::isnan(b);
    // signalling (invalid on a quiet NaN too): LT LE NLT NLE NGE NGT GE GT, and the
    // other way round for predicates 16..31
    const bool signal = ((0x6666u >> (p & 15)) & 1) ^ ((p >> 4) & 1);
    if (un && (isSnan(a) || isSnan(b) || signal)) c.mxcsr |= 1;
    else if (den && !un) c.mxcsr |= 2;
    bool r;
    switch (p & 7) {
        case 0: r = !un && a == b; break;
        case 1: r = !un && a < b; break;
        case 2: r = !un && a <= b; break;
        case 3: r = un; break;
        case 4: r = un || a != b; break;
        case 5: r = un || !(a < b); break;
        case 6: r = un || !(a <= b); break;
        default: r = !un; break;
    }
    if (p & 8) {  // the AVX predicates 8..15: the other answer for unordered
        switch (p & 7) {
            case 0: r = un || a == b; break;
            case 1: r = un || !(a >= b); break;  // NGE
            case 2: r = un || !(a > b); break;   // NGT
            case 3: r = false; break;
            case 4: r = !un && a != b; break;
            case 5: r = !un && a >= b; break;
            case 6: r = !un && a > b; break;
            default: r = true; break;
        }
    }
    return r;
}
// COMISS / UCOMISS.
template <class T> void fpCompareFlags(Cpu& c, T a, T b, bool signaling) {
    bool den = false;
    a = daz(c, a, den);
    b = daz(c, b, den);
    if (den && !std::isnan(a) && !std::isnan(b)) c.mxcsr |= 2;
    c.fl &= ~F_ARITH;
    if (std::isnan(a) || std::isnan(b)) {
        c.fl |= F_ZF | F_PF | F_CF;
        if (signaling || isSnan(a) || isSnan(b)) c.mxcsr |= 1;
    } else if (a < b) c.fl |= F_CF;
    else if (a == b) c.fl |= F_ZF;
}
// Rounding to an integer by MXCSR.RC (or truncation).
double roundMx(const Cpu& c, double v, bool trunc) {
    if (trunc) return std::trunc(v);
    switch (c.mxcsr >> 13 & 3) {
        case 0: return std::nearbyint(v);  // the host's default: to nearest even
        case 1: return std::floor(v);
        case 2: return std::ceil(v);
        default: return std::trunc(v);
    }
}
// To a signed integer of `bits` bits; out of range or NaN: the integer indefinite.
int64_t fpToInt(Cpu& c, double v, unsigned bits, bool trunc) {
    if (denormal(v) && (c.mxcsr & 0x40)) v = 0;
    if (std::isnan(v)) { c.mxcsr |= 1; return (int64_t)(1ull << (bits - 1)) * (bits == 64 ? 1 : -1) | (bits == 64 ? INT64_MIN : 0); }
    const double r = roundMx(c, v, trunc);
    const double lim = std::ldexp(1.0, (int)bits - 1);
    if (r >= lim || r < -lim) {
        c.mxcsr |= 1;
        return bits == 64 ? INT64_MIN : (int64_t)INT32_MIN;
    }
    if (r != v) c.mxcsr |= 0x20;
    return (int64_t)r;
}
int64_t fpToIntF(Cpu& c, float v, unsigned bits, bool trunc) {
    if (denormal(v) && (c.mxcsr & 0x40)) v = 0;
    return fpToInt(c, (double)v, bits, trunc);
}
template <class T> T fromInt(Cpu& c, int64_t v) {
    FpScope s(c);
    volatile T r = (T)v;
    return r;
}
float toSingle(Cpu& c, double v) {
    bool den = false;
    v = daz(c, v, den);
    if (den) c.mxcsr |= 2;
    float r;
    {
        FpScope s(c);
        volatile float x = (float)v;
        r = x;
    }
    if (std::isnan(v)) r = bitsf((uint32_t)(gbits(v) >> 63) << 31 | 0x7fc00000u | (uint32_t)(gbits(v) >> 29 & 0x3fffff));
    return ftz(c, r);
}
double toDouble(Cpu& c, float v) {
    bool den = false;
    v = daz(c, v, den);
    if (den) c.mxcsr |= 2;
    if (isSnan(v)) c.mxcsr |= 1;
    if (std::isnan(v)) return bitsg((uint64_t)(fbits(v) >> 31) << 63 | 0x7ff8000000000000ull | (uint64_t)(fbits(v) & 0x3fffff) << 29);
    return (double)v;
}
// ROUNDPS / ROUNDSD: imm bit 2 picks MXCSR.RC, bits 1:0 the mode; bit 3 suppresses inexact.
template <class T> T roundImm(Cpu& c, T v, unsigned im) {
    bool den = false;
    v = daz(c, v, den);
    if (std::isnan(v)) { if (isSnan(v)) c.mxcsr |= 1; return fquiet(v); }
    const unsigned rc = (im & 4) ? (c.mxcsr >> 13 & 3) : (im & 3);
    T r;
    switch (rc) {
        case 0: r = std::nearbyint(v); break;
        case 1: r = std::floor(v); break;
        case 2: r = std::ceil(v); break;
        default: r = std::trunc(v); break;
    }
    if (r != v && !(im & 8)) c.mxcsr |= 0x20;
    return r;
}
static int16_t satW(int32_t v) { return (int16_t)std::clamp(v, -32768, 32767); }
static int8_t satB(int32_t v) { return (int8_t)std::clamp(v, -128, 127); }
static uint8_t satUB(int32_t v) { return (uint8_t)std::clamp(v, 0, 255); }
static uint16_t satUW(int32_t v) { return (uint16_t)std::clamp(v, 0, 65535); }

// Packed shifts by a count (PSLL/PSRL/PSRA): kind 0 left, 1 logical right, 2 arithmetic right.
static V pshift(V a, unsigned esz, unsigned kind, uint64_t cnt) {
    V r{};
    const unsigned bits = 8 * esz, n = 16 / esz;
    for (unsigned i = 0; i < n; i++) {
        uint64_t e = 0;
        memcpy(&e, a.b + i * esz, esz);
        uint64_t o;
        if (kind == 2) {
            const int64_t s = sext(e, esz);
            o = (uint64_t)(cnt >= bits ? (s < 0 ? -1 : 0) : s >> cnt);
        } else if (cnt >= bits) o = 0;
        else o = kind ? e >> cnt : e << cnt;
        memcpy(r.b + i * esz, &o, esz);
    }
    return r;
}

// --------------------------------------------- the 0F map's SSE instructions
// pfx: 0 none, 1 66, 2 F2, 3 F3.
static unsigned ssePfx(const Dec& d) { return d.rep == 0xf3 ? 3 : d.rep == 0xf2 ? 2 : d.p66 ? 1 : 0; }
// The immediate byte after a ModRM operand (d.immLeft set before the
// operand was decoded, for RIP-relative addresses).
uint8_t imm8(Cpu& c, Dec& d) { d.immLeft = 0; return fb(c, d); }

bool sse0f(Cpu& c, Dec& d, uint8_t b) {
    const unsigned pf = ssePfx(d);
    // MMX: EMMS empties the x87 tags; the integer ops without a prefix
    if (b == 0x77 && pf == 0) { fpuAvail(c, d); c.ftw = 0; return true; }
    const bool intOp = (b >= 0x60 && b <= 0x7f) || b >= 0xd0 || b == 0xc4 || b == 0xc5;
    if (intOp && pf == 0 && b != 0xd0 && b != 0xf0) return mmx0f(c, d, b);
    if (!((b >= 0x10 && b <= 0x17) || (b >= 0x28 && b <= 0x2f) || (b >= 0x50 && b <= 0x7f) || b == 0xc2 || b == 0xc3 ||
          b == 0xc4 || b == 0xc5 || b == 0xc6 || b >= 0xd0))
        return false;
    if (b == 0xc3) {  // MOVNTI
        modrm(c, d);
        if (!d.mem || pf) undefinedOp(c, d);
        wrM(c, d, d.os == 8 ? 8 : 4, greg(c, d, d.reg, d.os == 8 ? 8 : 4));
        return true;
    }
    if ((b >= 0x70 && b <= 0x73) || b == 0xc2 || (b >= 0xc4 && b <= 0xc6)) d.immLeft = 1;
    sseAvail(c, d);
    modrm(c, d);
    const unsigned R = d.reg;
    switch (b) {
        case 0x10: case 0x11: {  // MOVUPS MOVUPD MOVSS MOVSD
            const unsigned n = pf == 3 ? 4 : pf == 2 ? 8 : 16;
            if (b == 0x10) {
                if (n == 16) { xw(c, R, xsrc(c, d)); return true; }
                V v = xr(c, R);
                if (d.mem) { v = V{}; rdBytes(c, linEa(c, d), &v, n, user(c)); }
                else { V s = xr(c, d.rm); memcpy(&v, &s, n); }
                xw(c, R, v);
            } else {
                V v = xr(c, R);
                if (d.mem) wrBytes(c, linEa(c, d), &v, n, user(c));
                else { V t = xr(c, d.rm); memcpy(&t, &v, n); xw(c, d.rm, t); }
            }
            return true;
        }
        case 0x12: case 0x13: {
            V v = xr(c, R);
            if (b == 0x13) {  // MOVLPS / MOVLPD store
                if (!d.mem) undefinedOp(c, d);
                wrM(c, d, 8, v.q[0]);
                return true;
            }
            if (pf == 2) {  // MOVDDUP
                const V s = xsrc(c, d, 8);
                v.q[0] = v.q[1] = s.q[0];
            } else if (pf == 3) {  // MOVSLDUP
                const V s = xsrc(c, d);
                v.d[0] = v.d[1] = s.d[0];
                v.d[2] = v.d[3] = s.d[2];
            } else if (d.mem) v.q[0] = rdM(c, d, 8);  // MOVLPS / MOVLPD
            else if (pf == 0) v.q[0] = xr(c, d.rm).q[1];  // MOVHLPS
            else undefinedOp(c, d);
            xw(c, R, v);
            return true;
        }
        case 0x14: case 0x15: {  // UNPCKL/HPS, PD
            V a = xr(c, R);
            const V s = xsrc(c, d);
            V r;
            if (pf == 0) {
                const unsigned h = b == 0x15 ? 2 : 0;
                r.d[0] = a.d[h]; r.d[1] = s.d[h]; r.d[2] = a.d[h + 1]; r.d[3] = s.d[h + 1];
            } else if (pf == 1) {
                const unsigned h = b == 0x15 ? 1 : 0;
                r.q[0] = a.q[h]; r.q[1] = s.q[h];
            } else undefinedOp(c, d);
            xw(c, R, r);
            return true;
        }
        case 0x16: case 0x17: {
            V v = xr(c, R);
            if (b == 0x17) {
                if (!d.mem || pf > 1) undefinedOp(c, d);
                wrM(c, d, 8, v.q[1]);
                return true;
            }
            if (pf == 3) {  // MOVSHDUP
                const V s = xsrc(c, d);
                v.d[0] = v.d[1] = s.d[1];
                v.d[2] = v.d[3] = s.d[3];
            } else if (pf > 1) undefinedOp(c, d);
            else if (d.mem) v.q[1] = rdM(c, d, 8);
            else if (pf == 0) v.q[1] = xr(c, d.rm).q[0];  // MOVLHPS
            else undefinedOp(c, d);
            xw(c, R, v);
            return true;
        }
        case 0x28: if (pf > 1) undefinedOp(c, d); xw(c, R, xsrc(c, d, 16, true)); return true;
        case 0x29: case 0x2b: {
            if (pf > 1) undefinedOp(c, d);
            const V v = xr(c, R);
            if (d.mem) {
                const uint64_t lin = linEa(c, d);
                if (lin & 15) faultE(X_GP, 0);
                wrBytes(c, lin, &v, 16, user(c));
            } else if (b == 0x29) xw(c, d.rm, v);
            else undefinedOp(c, d);
            return true;
        }
        case 0x2a: {  // CVTSI2SS / SD (and CVTPI2PS: MMX, not here)
            if (pf < 2) undefinedOp(c, d);
            const unsigned n = d.os == 8 ? 8 : 4;
            const int64_t i = sext(rdRM(c, d, n), n);
            V v = xr(c, R);
            if (pf == 3) v.f[0] = fromInt<float>(c, i);
            else v.g[0] = fromInt<double>(c, i);
            xw(c, R, v);
            return true;
        }
        case 0x2c: case 0x2d: {  // CVTTSS2SI CVTSS2SI CVTTSD2SI CVTSD2SI
            if (pf < 2) undefinedOp(c, d);
            const unsigned n = d.os == 8 ? 8 : 4;
            const V s = xsrc(c, d, pf == 3 ? 4 : 8);
            const int64_t r = pf == 3 ? fpToIntF(c, s.f[0], 8 * n, b == 0x2c) : fpToInt(c, daz(c, s.g[0]), 8 * n, b == 0x2c);
            sreg(c, d, R, n, (uint64_t)r);
            return true;
        }
        case 0x2e: case 0x2f: {
            if (pf > 1) undefinedOp(c, d);
            const V a = xr(c, R), s = xsrc(c, d, pf ? 8 : 4);
            if (pf) fpCompareFlags(c, a.g[0], s.g[0], b == 0x2f);
            else fpCompareFlags(c, a.f[0], s.f[0], b == 0x2f);
            return true;
        }
        case 0x50: {  // MOVMSKPS / PD
            if (d.mem || pf > 1) undefinedOp(c, d);
            const V s = xr(c, d.rm);
            uint32_t m = 0;
            if (pf) m = (uint32_t)(s.q[0] >> 63 | (s.q[1] >> 63) << 1);
            else for (unsigned i = 0; i < 4; i++) m |= (s.d[i] >> 31) << i;
            c.r[R] = m;
            return true;
        }
        case 0x51: case 0x58: case 0x59: case 0x5c: case 0x5d: case 0x5e: case 0x5f: {
            static const uint8_t ops[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 2, 4, 3, 5};
            const unsigned op = b == 0x51 ? 6 : ops[b & 15];
            V a = xr(c, R);
            const V s = xsrc(c, d, pf == 3 ? 4 : pf == 2 ? 8 : 16);
            switch (pf) {
                case 0: for (unsigned i = 0; i < 4; i++) a.f[i] = fpOp(c, op, a.f[i], s.f[i]); break;
                case 1: for (unsigned i = 0; i < 2; i++) a.g[i] = fpOp(c, op, a.g[i], s.g[i]); break;
                case 2: a.g[0] = fpOp(c, op, a.g[0], s.g[0]); break;
                default: a.f[0] = fpOp(c, op, a.f[0], s.f[0]); break;
            }
            xw(c, R, a);
            return true;
        }
        case 0x52: case 0x53: {  // RSQRTPS/SS, RCPPS/SS: correctly rounded (more precise than required)
            if (pf == 1 || pf == 2) undefinedOp(c, d);
            V a = xr(c, R);
            const V s = xsrc(c, d, pf == 3 ? 4 : 16);
            const unsigned n = pf == 3 ? 1 : 4;
            for (unsigned i = 0; i < n; i++) {
                const float x = daz(c, s.f[i]);
                a.f[i] = b == 0x52 ? (x < 0 ? indef(x) : 1.0f / std::sqrt(x)) : 1.0f / x;
                if (std::isnan(x)) a.f[i] = fquiet(x);
            }
            xw(c, R, a);
            return true;
        }
        case 0x54: case 0x55: case 0x56: case 0x57: {
            if (pf > 1) undefinedOp(c, d);
            V a = xr(c, R);
            const V s = xsrc(c, d);
            for (unsigned i = 0; i < 2; i++) {
                switch (b) {
                    case 0x54: a.q[i] &= s.q[i]; break;
                    case 0x55: a.q[i] = ~a.q[i] & s.q[i]; break;
                    case 0x56: a.q[i] |= s.q[i]; break;
                    default: a.q[i] ^= s.q[i]; break;
                }
            }
            xw(c, R, a);
            return true;
        }
        case 0x5a: {  // CVTPS2PD CVTPD2PS CVTSS2SD CVTSD2SS
            V a = xr(c, R);
            switch (pf) {
                case 0: { const V s = xsrc(c, d, 8); a.g[0] = toDouble(c, s.f[0]); a.g[1] = toDouble(c, s.f[1]); break; }
                case 1: { const V s = xsrc(c, d); a.f[0] = toSingle(c, s.g[0]); a.f[1] = toSingle(c, s.g[1]); a.q[1] = 0; break; }
                case 2: { const V s = xsrc(c, d, 8); a.f[0] = toSingle(c, s.g[0]); break; }
                default: { const V s = xsrc(c, d, 4); a.g[0] = toDouble(c, s.f[0]); break; }
            }
            xw(c, R, a);
            return true;
        }
        case 0x5b: {  // CVTDQ2PS, CVTPS2DQ (66), CVTTPS2DQ (F3)
            if (pf == 2) undefinedOp(c, d);
            const V s = xsrc(c, d);
            V r;
            for (unsigned i = 0; i < 4; i++) {
                if (pf == 0) r.f[i] = fromInt<float>(c, s.sd[i]);
                else r.sd[i] = (int32_t)fpToIntF(c, s.f[i], 32, pf == 3);
            }
            xw(c, R, r);
            return true;
        }
        case 0x60: case 0x61: case 0x62: case 0x68: case 0x69: case 0x6a: case 0x6c: case 0x6d: {  // PUNPCK
            if (pf != 1) undefinedOp(c, d);
            const V a = xr(c, R), s = xsrc(c, d, 16, false);
            V r;
            const unsigned lo = (b >= 0x68 && b <= 0x6a) || b == 0x6d ? 1 : 0;
            const unsigned esz = b == 0x6c || b == 0x6d ? 8 : 1u << (b & 3);
            const unsigned half = 8 / esz;
            for (unsigned i = 0; i < half; i++) {
                memcpy(r.b + 2 * i * esz, a.b + (lo * 8) + i * esz, esz);
                memcpy(r.b + (2 * i + 1) * esz, s.b + (lo * 8) + i * esz, esz);
            }
            xw(c, R, r);
            return true;
        }
        case 0x63: case 0x67: case 0x6b: {  // PACKSSWB PACKUSWB PACKSSDW
            if (pf != 1) undefinedOp(c, d);
            const V a = xr(c, R), s = xsrc(c, d);
            V r;
            if (b == 0x6b) for (unsigned i = 0; i < 4; i++) { r.sw[i] = satW(a.sd[i]); r.sw[i + 4] = satW(s.sd[i]); }
            else for (unsigned i = 0; i < 8; i++) {
                if (b == 0x63) { r.sb[i] = satB(a.sw[i]); r.sb[i + 8] = satB(s.sw[i]); }
                else { r.b[i] = satUB(a.sw[i]); r.b[i + 8] = satUB(s.sw[i]); }
            }
            xw(c, R, r);
            return true;
        }
        case 0x64: case 0x65: case 0x66: case 0x74: case 0x75: case 0x76: {  // PCMPGT, PCMPEQ
            if (pf != 1) undefinedOp(c, d);
            V a = xr(c, R);
            const V s = xsrc(c, d);
            const unsigned esz = 1u << (b & 3);
            for (unsigned i = 0; i < 16 / esz; i++) {
                int64_t x = 0, y = 0;
                uint64_t ux = 0, uy = 0;
                memcpy(&ux, a.b + i * esz, esz);
                memcpy(&uy, s.b + i * esz, esz);
                x = sext(ux, esz);
                y = sext(uy, esz);
                const bool t = b >= 0x74 ? ux == uy : x > y;
                const uint64_t o = t ? ~0ull : 0;
                memcpy(a.b + i * esz, &o, esz);
            }
            xw(c, R, a);
            return true;
        }
        case 0x6e: {  // MOVD / MOVQ xmm, r/m
            if (pf != 1) undefinedOp(c, d);
            V v{};
            v.q[0] = rdRM(c, d, d.os == 8 ? 8 : 4);
            xw(c, R, v);
            return true;
        }
        case 0x6f: {
            if (pf == 1) { xw(c, R, xsrc(c, d, 16, true)); return true; }
            if (pf == 3) { xw(c, R, xsrc(c, d)); return true; }
            undefinedOp(c, d);
        }
        case 0x70: {  // PSHUFD PSHUFHW PSHUFLW
            const V s = xsrc(c, d);
            const unsigned im = imm8(c, d);
            V r = s;
            if (pf == 1) for (unsigned i = 0; i < 4; i++) r.d[i] = s.d[im >> (2 * i) & 3];
            else if (pf == 3) for (unsigned i = 0; i < 4; i++) r.w[4 + i] = s.w[4 + (im >> (2 * i) & 3)];
            else if (pf == 2) for (unsigned i = 0; i < 4; i++) r.w[i] = s.w[im >> (2 * i) & 3];
            else undefinedOp(c, d);
            xw(c, R, r);
            return true;
        }
        case 0x71: case 0x72: case 0x73: {  // shifts by an immediate
            if (pf != 1 || d.mem) undefinedOp(c, d);
            const unsigned im = imm8(c, d), op = d.reg & 7;
            V a = xr(c, d.rm);
            if (b == 0x73 && (op == 3 || op == 7)) {  // PSRLDQ / PSLLDQ
                V r{};
                const unsigned k = std::min(im, 16u);
                if (op == 3) memcpy(r.b, a.b + k, 16 - k);
                else memcpy(r.b + k, a.b, 16 - k);
                xw(c, d.rm, r);
                return true;
            }
            const unsigned esz = b == 0x71 ? 2 : b == 0x72 ? 4 : 8;
            unsigned kind;
            if (op == 2) kind = 1;
            else if (op == 4 && b != 0x73) kind = 2;
            else if (op == 6) kind = 0;
            else undefinedOp(c, d);
            xw(c, d.rm, pshift(a, esz, kind, im));
            return true;
        }
        case 0x7c: case 0x7d: {  // HADDPS HADDPD HSUBPS HSUBPD
            if (pf != 1 && pf != 2) undefinedOp(c, d);
            const V a = xr(c, R), s = xsrc(c, d);
            const unsigned op = b == 0x7c ? 0 : 2;
            V r;
            if (pf == 1) { r.g[0] = fpOp(c, op, a.g[0], a.g[1]); r.g[1] = fpOp(c, op, s.g[0], s.g[1]); }
            else {
                r.f[0] = fpOp(c, op, a.f[0], a.f[1]); r.f[1] = fpOp(c, op, a.f[2], a.f[3]);
                r.f[2] = fpOp(c, op, s.f[0], s.f[1]); r.f[3] = fpOp(c, op, s.f[2], s.f[3]);
            }
            xw(c, R, r);
            return true;
        }
        case 0x7e: {
            if (pf == 1) { wrRM(c, d, d.os == 8 ? 8 : 4, xr(c, R).q[0] & (d.os == 8 ? ~0ull : 0xffffffffull)); return true; }  // MOVD/MOVQ r/m, xmm
            if (pf == 3) { V v{}; v.q[0] = xsrc(c, d, 8).q[0]; xw(c, R, v); return true; }  // MOVQ xmm, xmm/m64
            undefinedOp(c, d);
        }
        case 0x7f: {
            if (pf != 1 && pf != 3) undefinedOp(c, d);
            const V v = xr(c, R);
            if (d.mem) {
                const uint64_t lin = linEa(c, d);
                if (pf == 1 && (lin & 15)) faultE(X_GP, 0);
                wrBytes(c, lin, &v, 16, user(c));
            } else xw(c, d.rm, v);
            return true;
        }
        case 0xc2: {  // CMPPS CMPPD CMPSS CMPSD
            V a = xr(c, R);
            const V s = xsrc(c, d, pf == 3 ? 4 : pf == 2 ? 8 : 16);
            const unsigned p = imm8(c, d) & (d.vex ? 31 : 7);
            switch (pf) {
                case 0: for (unsigned i = 0; i < 4; i++) a.d[i] = fpCmp(c, p, a.f[i], s.f[i]) ? ~0u : 0; break;
                case 1: for (unsigned i = 0; i < 2; i++) a.q[i] = fpCmp(c, p, a.g[i], s.g[i]) ? ~0ull : 0; break;
                case 2: a.q[0] = fpCmp(c, p, a.g[0], s.g[0]) ? ~0ull : 0; break;
                default: a.d[0] = fpCmp(c, p, a.f[0], s.f[0]) ? ~0u : 0; break;
            }
            xw(c, R, a);
            return true;
        }
        case 0xc4: {  // PINSRW
            if (pf != 1) undefinedOp(c, d);
            const uint16_t v = (uint16_t)rdRM(c, d, 2);
            const unsigned im = imm8(c, d) & 7;
            V a = xr(c, R);
            a.w[im] = v;
            xw(c, R, a);
            return true;
        }
        case 0xc5: {  // PEXTRW r, xmm
            if (pf != 1 || d.mem) undefinedOp(c, d);
            const unsigned im = imm8(c, d) & 7;
            c.r[R] = xr(c, d.rm).w[im];
            return true;
        }
        case 0xc6: {  // SHUFPS SHUFPD
            if (pf > 1) undefinedOp(c, d);
            const V a = xr(c, R), s = xsrc(c, d);
            const unsigned im = imm8(c, d);
            V r;
            if (pf == 0) { r.d[0] = a.d[im & 3]; r.d[1] = a.d[im >> 2 & 3]; r.d[2] = s.d[im >> 4 & 3]; r.d[3] = s.d[im >> 6 & 3]; }
            else { r.q[0] = a.q[im & 1]; r.q[1] = s.q[im >> 1 & 1]; }
            xw(c, R, r);
            return true;
        }
        case 0xd0: {  // ADDSUBPD / PS
            if (pf != 1 && pf != 2) undefinedOp(c, d);
            V a = xr(c, R);
            const V s = xsrc(c, d);
            if (pf == 1) { a.g[0] = fpOp(c, 2, a.g[0], s.g[0]); a.g[1] = fpOp(c, 0, a.g[1], s.g[1]); }
            else for (unsigned i = 0; i < 4; i++) a.f[i] = fpOp(c, i & 1 ? 0 : 2, a.f[i], s.f[i]);
            xw(c, R, a);
            return true;
        }
        case 0xd6: {  // MOVQ xmm/m64, xmm
            if (pf != 1) undefinedOp(c, d);
            const V v = xr(c, R);
            if (d.mem) wrM(c, d, 8, v.q[0]);
            else { V t{}; t.q[0] = v.q[0]; xw(c, d.rm, t); }
            return true;
        }
        case 0xd7: {  // PMOVMSKB
            if (pf != 1 || d.mem) undefinedOp(c, d);
            const V s = xr(c, d.rm);
            uint32_t m = 0;
            for (unsigned i = 0; i < 16; i++) m |= (uint32_t)(s.b[i] >> 7) << i;
            c.r[R] = m;
            return true;
        }
        case 0xe6: {  // CVTTPD2DQ (66), CVTPD2DQ (F2), CVTDQ2PD (F3)
            V r{};
            if (pf == 3) { const V s = xsrc(c, d, 8); r.g[0] = s.sd[0]; r.g[1] = s.sd[1]; }
            else if (pf == 1 || pf == 2) {
                const V s = xsrc(c, d);
                r.sd[0] = (int32_t)fpToInt(c, daz(c, s.g[0]), 32, pf == 1);
                r.sd[1] = (int32_t)fpToInt(c, daz(c, s.g[1]), 32, pf == 1);
            } else undefinedOp(c, d);
            xw(c, R, r);
            return true;
        }
        case 0xe7: {  // MOVNTDQ
            if (pf != 1 || !d.mem) undefinedOp(c, d);
            const uint64_t lin = linEa(c, d);
            if (lin & 15) faultE(X_GP, 0);
            const V v = xr(c, R);
            wrBytes(c, lin, &v, 16, user(c));
            return true;
        }
        case 0xf0: {  // LDDQU
            if (pf != 2 || !d.mem) undefinedOp(c, d);
            xw(c, R, xsrc(c, d));
            return true;
        }
        case 0xf7: {  // MASKMOVDQU
            if (pf != 1 || d.mem) undefinedOp(c, d);
            const V v = xr(c, R), m = xr(c, d.rm);
            const uint64_t off = d.as == 8 ? c.r[7] : d.as == 4 ? (uint32_t)c.r[7] : (c.r[7] & 0xffff);
            const uint64_t lin = segLin(c, d.seg != SEG_NONE ? d.seg : DS, off, d.m64);
            for (unsigned i = 0; i < 16; i++) if (m.b[i] & 0x80) wrLin(c, lin + i, 1, v.b[i], user(c));
            return true;
        }
        default: break;
    }
    // the rest of the integer ops: 66 0F D1..FE
    if (pf != 1) undefinedOp(c, d);
    V a = xr(c, R);
    const V s = xsrc(c, d);
    V r = a;
    switch (b) {
        case 0xd1: r = pshift(a, 2, 1, s.q[0]); break;
        case 0xd2: r = pshift(a, 4, 1, s.q[0]); break;
        case 0xd3: r = pshift(a, 8, 1, s.q[0]); break;
        case 0xe1: r = pshift(a, 2, 2, s.q[0]); break;
        case 0xe2: r = pshift(a, 4, 2, s.q[0]); break;
        case 0xf1: r = pshift(a, 2, 0, s.q[0]); break;
        case 0xf2: r = pshift(a, 4, 0, s.q[0]); break;
        case 0xf3: r = pshift(a, 8, 0, s.q[0]); break;
        case 0xd4: for (unsigned i = 0; i < 2; i++) r.q[i] = a.q[i] + s.q[i]; break;
        case 0xd5: for (unsigned i = 0; i < 8; i++) r.w[i] = (uint16_t)(a.sw[i] * s.sw[i]); break;
        case 0xd8: for (unsigned i = 0; i < 16; i++) r.b[i] = satUB(a.b[i] - s.b[i]); break;
        case 0xd9: for (unsigned i = 0; i < 8; i++) r.w[i] = satUW(a.w[i] - s.w[i]); break;
        case 0xda: for (unsigned i = 0; i < 16; i++) r.b[i] = std::min(a.b[i], s.b[i]); break;
        case 0xdb: for (unsigned i = 0; i < 2; i++) r.q[i] = a.q[i] & s.q[i]; break;
        case 0xdc: for (unsigned i = 0; i < 16; i++) r.b[i] = satUB(a.b[i] + s.b[i]); break;
        case 0xdd: for (unsigned i = 0; i < 8; i++) r.w[i] = satUW(a.w[i] + s.w[i]); break;
        case 0xde: for (unsigned i = 0; i < 16; i++) r.b[i] = std::max(a.b[i], s.b[i]); break;
        case 0xdf: for (unsigned i = 0; i < 2; i++) r.q[i] = ~a.q[i] & s.q[i]; break;
        case 0xe0: for (unsigned i = 0; i < 16; i++) r.b[i] = (uint8_t)((a.b[i] + s.b[i] + 1) >> 1); break;
        case 0xe3: for (unsigned i = 0; i < 8; i++) r.w[i] = (uint16_t)((a.w[i] + s.w[i] + 1) >> 1); break;
        case 0xe4: for (unsigned i = 0; i < 8; i++) r.w[i] = (uint16_t)((a.w[i] * s.w[i]) >> 16); break;
        case 0xe5: for (unsigned i = 0; i < 8; i++) r.w[i] = (uint16_t)((a.sw[i] * s.sw[i]) >> 16); break;
        case 0xe8: for (unsigned i = 0; i < 16; i++) r.sb[i] = satB(a.sb[i] - s.sb[i]); break;
        case 0xe9: for (unsigned i = 0; i < 8; i++) r.sw[i] = satW(a.sw[i] - s.sw[i]); break;
        case 0xea: for (unsigned i = 0; i < 8; i++) r.sw[i] = std::min(a.sw[i], s.sw[i]); break;
        case 0xeb: for (unsigned i = 0; i < 2; i++) r.q[i] = a.q[i] | s.q[i]; break;
        case 0xec: for (unsigned i = 0; i < 16; i++) r.sb[i] = satB(a.sb[i] + s.sb[i]); break;
        case 0xed: for (unsigned i = 0; i < 8; i++) r.sw[i] = satW(a.sw[i] + s.sw[i]); break;
        case 0xee: for (unsigned i = 0; i < 8; i++) r.sw[i] = std::max(a.sw[i], s.sw[i]); break;
        case 0xef: for (unsigned i = 0; i < 2; i++) r.q[i] = a.q[i] ^ s.q[i]; break;
        case 0xf4: for (unsigned i = 0; i < 2; i++) r.q[i] = (uint64_t)a.d[2 * i] * s.d[2 * i]; break;
        case 0xf5: for (unsigned i = 0; i < 4; i++) r.sd[i] = a.sw[2 * i] * s.sw[2 * i] + a.sw[2 * i + 1] * s.sw[2 * i + 1]; break;
        case 0xf6: {
            for (unsigned h = 0; h < 2; h++) {
                unsigned t = 0;
                for (unsigned i = 0; i < 8; i++) t += (unsigned)std::abs(a.b[8 * h + i] - s.b[8 * h + i]);
                r.q[h] = t;
            }
            break;
        }
        case 0xf8: for (unsigned i = 0; i < 16; i++) r.b[i] = (uint8_t)(a.b[i] - s.b[i]); break;
        case 0xf9: for (unsigned i = 0; i < 8; i++) r.w[i] = (uint16_t)(a.w[i] - s.w[i]); break;
        case 0xfa: for (unsigned i = 0; i < 4; i++) r.d[i] = a.d[i] - s.d[i]; break;
        case 0xfb: for (unsigned i = 0; i < 2; i++) r.q[i] = a.q[i] - s.q[i]; break;
        case 0xfc: for (unsigned i = 0; i < 16; i++) r.b[i] = (uint8_t)(a.b[i] + s.b[i]); break;
        case 0xfd: for (unsigned i = 0; i < 8; i++) r.w[i] = (uint16_t)(a.w[i] + s.w[i]); break;
        case 0xfe: for (unsigned i = 0; i < 4; i++) r.d[i] = a.d[i] + s.d[i]; break;
        default: undefinedOp(c, d);
    }
    xw(c, R, r);
    return true;
}

// MMX (0F map, no prefix): eight 64-bit registers MM0..MM7 that are the
// significands of the x87 physical registers R0..R7. Any MMX instruction
// makes the x87 stack top 0 and every tag valid; a write also sets the
// register's sign and exponent to all ones (SDM vol. 1, 9.5).
static uint64_t mmr(const Cpu& c, unsigned i) { return c.st[i & 7].m; }
static void mmw(Cpu& c, unsigned i, uint64_t v) { c.st[i & 7].m = v; c.st[i & 7].se = 0xffff; }
template <class T> static T lane(uint64_t v, unsigned i) { T t; memcpy(&t, (const uint8_t*)&v + i * sizeof(T), sizeof(T)); return t; }
template <class T> static void setLane(uint64_t& v, unsigned i, T t) { memcpy((uint8_t*)&v + i * sizeof(T), &t, sizeof(T)); }
// a lane-by-lane operation on two 64-bit values
template <class T, class F> static uint64_t lanes(uint64_t a, uint64_t b, F f) {
    uint64_t r = 0;
    for (unsigned i = 0; i < 8 / sizeof(T); i++) setLane<T>(r, i, (T)f(lane<T>(a, i), lane<T>(b, i)));
    return r;
}
static uint64_t mshift(uint64_t a, unsigned esz, unsigned kind, uint64_t cnt) {  // kind 0 left, 1 logical right, 2 arithmetic right
    const unsigned bits = 8 * esz;
    uint64_t r = 0;
    for (unsigned i = 0; i < 8 / esz; i++) {
        uint64_t e = 0;
        memcpy(&e, (const uint8_t*)&a + i * esz, esz);
        uint64_t o;
        if (kind == 2) {
            const int64_t sv = sext(e, esz);
            o = (uint64_t)(cnt >= bits ? (sv < 0 ? -1 : 0) : sv >> cnt);
        } else if (cnt >= bits) o = 0;
        else o = kind ? e >> cnt : e << cnt;
        memcpy((uint8_t*)&r + i * esz, &o, esz);
    }
    return r;
}

bool mmx0f(Cpu& c, Dec& d, uint8_t b) {
    if ((b >= 0x70 && b <= 0x73) || b == 0xc4 || b == 0xc5) d.immLeft = 1;
    fpuAvail(c, d);
    modrm(c, d);
    c.fsw &= (uint16_t)~0x3800;  // TOP = 0
    c.ftw = 0xff;
    const unsigned R = d.reg & 7;
    auto src = [&]() -> uint64_t { return d.mem ? rdM(c, d, 8) : mmr(c, d.rm); };
    switch (b) {
        case 0x6e: mmw(c, R, d.os == 8 ? rdRM(c, d, 8) : rdRM(c, d, 4)); return true;  // MOVD / MOVQ mm, r/m
        case 0x7e: {  // MOVD / MOVQ r/m, mm
            const uint64_t v = mmr(c, R);
            if (d.os == 8) { if (d.mem) wrM(c, d, 8, v); else sreg(c, d, d.rm, 8, v); }
            else if (d.mem) wrM(c, d, 4, (uint32_t)v);
            else sreg(c, d, d.rm, 4, (uint32_t)v);
            return true;
        }
        case 0x6f: mmw(c, R, src()); return true;  // MOVQ mm, mm/m64
        case 0x7f: case 0xe7:  // MOVQ mm/m64, mm; MOVNTQ
            if (d.mem) wrM(c, d, 8, mmr(c, R));
            else if (b == 0x7f) mmw(c, d.rm, mmr(c, R));
            else undefinedOp(c, d);
            return true;
        case 0x70: {  // PSHUFW
            const uint64_t s = src();
            const unsigned im = imm8(c, d);
            uint64_t r = 0;
            for (unsigned i = 0; i < 4; i++) setLane<uint16_t>(r, i, lane<uint16_t>(s, im >> 2 * i & 3));
            mmw(c, R, r);
            return true;
        }
        case 0x71: case 0x72: case 0x73: {  // shifts by an immediate
            if (d.mem) undefinedOp(c, d);
            const unsigned op = d.reg & 7, im = imm8(c, d);
            const unsigned esz = b == 0x71 ? 2 : b == 0x72 ? 4 : 8;
            const unsigned kind = op == 2 ? 1 : op == 4 ? 2 : op == 6 ? 0 : 3;
            if (kind == 3 || (b == 0x73 && kind == 2)) undefinedOp(c, d);
            mmw(c, d.rm, mshift(mmr(c, d.rm), esz, kind, im));
            return true;
        }
        case 0xc4: {  // PINSRW
            const uint16_t v = (uint16_t)rdRM(c, d, 2);
            const unsigned im = imm8(c, d) & 3;
            uint64_t a = mmr(c, R);
            setLane<uint16_t>(a, im, v);
            mmw(c, R, a);
            return true;
        }
        case 0xc5: {  // PEXTRW r, mm
            if (d.mem) undefinedOp(c, d);
            const unsigned im = imm8(c, d) & 3;
            c.r[d.reg] = lane<uint16_t>(mmr(c, d.rm), im);
            return true;
        }
        case 0xd7: {  // PMOVMSKB r, mm
            if (d.mem) undefinedOp(c, d);
            const uint64_t v = mmr(c, d.rm);
            uint64_t m = 0;
            for (unsigned i = 0; i < 8; i++) m |= (uint64_t)(v >> (8 * i + 7) & 1) << i;
            c.r[d.reg] = m;
            return true;
        }
        case 0xf7: {  // MASKMOVQ
            if (d.mem) undefinedOp(c, d);
            const uint64_t v = mmr(c, R), m = mmr(c, d.rm);
            const uint64_t off = d.as == 8 ? c.r[7] : d.as == 4 ? (uint32_t)c.r[7] : (c.r[7] & 0xffff);
            const uint64_t lin = segLin(c, d.seg != SEG_NONE ? d.seg : DS, off, d.m64);
            for (unsigned i = 0; i < 8; i++) if (m >> (8 * i + 7) & 1) wrLin(c, lin + i, 1, (uint8_t)(v >> 8 * i), user(c));
            return true;
        }
        default: break;
    }
    const uint64_t a = mmr(c, R), s = src();
    uint64_t r = 0;
    switch (b) {
        // unpacks: the low (60-62) or high (68-6A) halves, interleaved
        case 0x60: case 0x68: { const unsigned h = b == 0x68 ? 4 : 0; for (unsigned i = 0; i < 4; i++) { setLane<uint8_t>(r, 2 * i, lane<uint8_t>(a, h + i)); setLane<uint8_t>(r, 2 * i + 1, lane<uint8_t>(s, h + i)); } break; }
        case 0x61: case 0x69: { const unsigned h = b == 0x69 ? 2 : 0; for (unsigned i = 0; i < 2; i++) { setLane<uint16_t>(r, 2 * i, lane<uint16_t>(a, h + i)); setLane<uint16_t>(r, 2 * i + 1, lane<uint16_t>(s, h + i)); } break; }
        case 0x62: case 0x6a: { const unsigned h = b == 0x6a ? 1 : 0; setLane<uint32_t>(r, 0, lane<uint32_t>(a, h)); setLane<uint32_t>(r, 1, lane<uint32_t>(s, h)); break; }
        case 0x63:  // PACKSSWB
            for (unsigned i = 0; i < 4; i++) { setLane<int8_t>(r, i, satB(lane<int16_t>(a, i))); setLane<int8_t>(r, 4 + i, satB(lane<int16_t>(s, i))); }
            break;
        case 0x67:  // PACKUSWB
            for (unsigned i = 0; i < 4; i++) { setLane<uint8_t>(r, i, satUB(lane<int16_t>(a, i))); setLane<uint8_t>(r, 4 + i, satUB(lane<int16_t>(s, i))); }
            break;
        case 0x6b:  // PACKSSDW
            for (unsigned i = 0; i < 2; i++) { setLane<int16_t>(r, i, satW((int32_t)std::clamp<int64_t>(lane<int32_t>(a, i), -32768, 32767))); setLane<int16_t>(r, 2 + i, satW((int32_t)std::clamp<int64_t>(lane<int32_t>(s, i), -32768, 32767))); }
            break;
        case 0x64: r = lanes<int8_t>(a, s, [](int8_t x, int8_t y) { return x > y ? -1 : 0; }); break;
        case 0x65: r = lanes<int16_t>(a, s, [](int16_t x, int16_t y) { return x > y ? -1 : 0; }); break;
        case 0x66: r = lanes<int32_t>(a, s, [](int32_t x, int32_t y) { return x > y ? -1 : 0; }); break;
        case 0x74: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return x == y ? 0xff : 0; }); break;
        case 0x75: r = lanes<uint16_t>(a, s, [](uint16_t x, uint16_t y) { return x == y ? 0xffff : 0; }); break;
        case 0x76: r = lanes<uint32_t>(a, s, [](uint32_t x, uint32_t y) { return x == y ? 0xffffffffu : 0; }); break;
        case 0xd1: r = mshift(a, 2, 1, s); break;
        case 0xd2: r = mshift(a, 4, 1, s); break;
        case 0xd3: r = mshift(a, 8, 1, s); break;
        case 0xe1: r = mshift(a, 2, 2, s); break;
        case 0xe2: r = mshift(a, 4, 2, s); break;
        case 0xf1: r = mshift(a, 2, 0, s); break;
        case 0xf2: r = mshift(a, 4, 0, s); break;
        case 0xf3: r = mshift(a, 8, 0, s); break;
        case 0xd4: r = a + s; break;
        case 0xfb: r = a - s; break;
        case 0xd5: r = lanes<int16_t>(a, s, [](int16_t x, int16_t y) { return (int16_t)(x * y); }); break;
        case 0xe5: r = lanes<int16_t>(a, s, [](int16_t x, int16_t y) { return (int16_t)((int32_t)x * y >> 16); }); break;
        case 0xe4: r = lanes<uint16_t>(a, s, [](uint16_t x, uint16_t y) { return (uint16_t)((uint32_t)x * y >> 16); }); break;
        case 0xd8: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return satUB(x - y); }); break;
        case 0xd9: r = lanes<uint16_t>(a, s, [](uint16_t x, uint16_t y) { return satUW(x - y); }); break;
        case 0xdc: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return satUB(x + y); }); break;
        case 0xdd: r = lanes<uint16_t>(a, s, [](uint16_t x, uint16_t y) { return satUW(x + y); }); break;
        case 0xe8: r = lanes<int8_t>(a, s, [](int8_t x, int8_t y) { return satB(x - y); }); break;
        case 0xe9: r = lanes<int16_t>(a, s, [](int16_t x, int16_t y) { return satW(x - y); }); break;
        case 0xec: r = lanes<int8_t>(a, s, [](int8_t x, int8_t y) { return satB(x + y); }); break;
        case 0xed: r = lanes<int16_t>(a, s, [](int16_t x, int16_t y) { return satW(x + y); }); break;
        case 0xda: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return std::min(x, y); }); break;
        case 0xde: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return std::max(x, y); }); break;
        case 0xea: r = lanes<int16_t>(a, s, [](int16_t x, int16_t y) { return std::min(x, y); }); break;
        case 0xee: r = lanes<int16_t>(a, s, [](int16_t x, int16_t y) { return std::max(x, y); }); break;
        case 0xe0: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return (x + y + 1) >> 1; }); break;
        case 0xe3: r = lanes<uint16_t>(a, s, [](uint16_t x, uint16_t y) { return (x + y + 1) >> 1; }); break;
        case 0xdb: r = a & s; break;
        case 0xdf: r = ~a & s; break;
        case 0xeb: r = a | s; break;
        case 0xef: r = a ^ s; break;
        case 0xf4: r = (uint64_t)(uint32_t)a * (uint32_t)s; break;  // PMULUDQ
        case 0xf5:  // PMADDWD
            for (unsigned i = 0; i < 2; i++)
                setLane<int32_t>(r, i, (int32_t)((int64_t)lane<int16_t>(a, 2 * i) * lane<int16_t>(s, 2 * i) + (int64_t)lane<int16_t>(a, 2 * i + 1) * lane<int16_t>(s, 2 * i + 1)));
            break;
        case 0xf6: {  // PSADBW
            unsigned t = 0;
            for (unsigned i = 0; i < 8; i++) t += (unsigned)std::abs((int)lane<uint8_t>(a, i) - lane<uint8_t>(s, i));
            r = t;
            break;
        }
        case 0xf8: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return x - y; }); break;
        case 0xf9: r = lanes<uint16_t>(a, s, [](uint16_t x, uint16_t y) { return x - y; }); break;
        case 0xfa: r = lanes<uint32_t>(a, s, [](uint32_t x, uint32_t y) { return x - y; }); break;
        case 0xfc: r = lanes<uint8_t>(a, s, [](uint8_t x, uint8_t y) { return x + y; }); break;
        case 0xfd: r = lanes<uint16_t>(a, s, [](uint16_t x, uint16_t y) { return x + y; }); break;
        case 0xfe: r = lanes<uint32_t>(a, s, [](uint32_t x, uint32_t y) { return x + y; }); break;
        default: undefinedOp(c, d);
    }
    mmw(c, R, r);
    return true;
}

// --------------------------------------------------------- 0F 38
void exec0f38(Cpu& c, Dec& d) { sse0f38(c, d, fb(c, d)); }
void sse0f38(Cpu& c, Dec& d, uint8_t b) {
    const unsigned pf = ssePfx(d);
    if (b == 0xf0 || b == 0xf1) {
        modrm(c, d);
        if (pf == 2) {  // CRC32 (CRC-32C, reflected)
            if (!feat.sse42) undefinedOp(c, d);
            const unsigned n = b == 0xf0 ? 1 : (d.os == 8 ? 8 : d.os);
            uint64_t v = rdRM(c, d, n);
            uint32_t crc = (uint32_t)c.r[d.reg];
            for (unsigned i = 0; i < n; i++) {
                crc ^= (uint8_t)(v >> 8 * i);
                for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0x82f63b78u & (0u - (crc & 1)));
            }
            c.r[d.reg] = crc;
            return;
        }
        if (!feat.movbe || !d.mem) undefinedOp(c, d);  // MOVBE
        const unsigned n = d.os;
        auto sw = [n](uint64_t v) { return n == 8 ? __builtin_bswap64(v) : n == 4 ? __builtin_bswap32((uint32_t)v) : (uint64_t)__builtin_bswap16((uint16_t)v); };
        if (b == 0xf0) sreg(c, d, d.reg, n, sw(rdM(c, d, n)));
        else wrM(c, d, n, sw(greg(c, d, d.reg, n)));
        return;
    }
    if (pf != 1 || !(feat.ssse3 || feat.sse41)) undefinedOp(c, d);
    sseAvail(c, d);
    modrm(c, d);
    const unsigned R = d.reg;
    V a = xr(c, R);
    const V s = xsrc(c, d);
    V r = a;
    switch (b) {
        case 0x00: for (unsigned i = 0; i < 16; i++) r.b[i] = (s.b[i] & 0x80) ? 0 : a.b[s.b[i] & 15]; break;  // PSHUFB
        case 0x01: for (unsigned i = 0; i < 4; i++) { r.w[i] = (uint16_t)(a.w[2 * i] + a.w[2 * i + 1]); r.w[4 + i] = (uint16_t)(s.w[2 * i] + s.w[2 * i + 1]); } break;
        case 0x02: for (unsigned i = 0; i < 2; i++) { r.d[i] = a.d[2 * i] + a.d[2 * i + 1]; r.d[2 + i] = s.d[2 * i] + s.d[2 * i + 1]; } break;
        case 0x03: for (unsigned i = 0; i < 4; i++) { r.sw[i] = satW(a.sw[2 * i] + a.sw[2 * i + 1]); r.sw[4 + i] = satW(s.sw[2 * i] + s.sw[2 * i + 1]); } break;
        case 0x04: for (unsigned i = 0; i < 8; i++) r.sw[i] = satW(a.b[2 * i] * s.sb[2 * i] + a.b[2 * i + 1] * s.sb[2 * i + 1]); break;
        case 0x05: for (unsigned i = 0; i < 4; i++) { r.w[i] = (uint16_t)(a.w[2 * i] - a.w[2 * i + 1]); r.w[4 + i] = (uint16_t)(s.w[2 * i] - s.w[2 * i + 1]); } break;
        case 0x06: for (unsigned i = 0; i < 2; i++) { r.d[i] = a.d[2 * i] - a.d[2 * i + 1]; r.d[2 + i] = s.d[2 * i] - s.d[2 * i + 1]; } break;
        case 0x07: for (unsigned i = 0; i < 4; i++) { r.sw[i] = satW(a.sw[2 * i] - a.sw[2 * i + 1]); r.sw[4 + i] = satW(s.sw[2 * i] - s.sw[2 * i + 1]); } break;
        case 0x08: for (unsigned i = 0; i < 16; i++) r.sb[i] = s.sb[i] < 0 ? (int8_t)-a.sb[i] : s.sb[i] ? a.sb[i] : 0; break;
        case 0x09: for (unsigned i = 0; i < 8; i++) r.sw[i] = s.sw[i] < 0 ? (int16_t)-a.sw[i] : s.sw[i] ? a.sw[i] : 0; break;
        case 0x0a: for (unsigned i = 0; i < 4; i++) r.sd[i] = s.sd[i] < 0 ? (int32_t)(0u - a.d[i]) : s.sd[i] ? a.sd[i] : 0; break;
        case 0x0b: for (unsigned i = 0; i < 8; i++) r.sw[i] = (int16_t)((((int32_t)a.sw[i] * s.sw[i] >> 14) + 1) >> 1); break;
        case 0x1c: for (unsigned i = 0; i < 16; i++) r.b[i] = (uint8_t)std::abs((int)s.sb[i]); break;
        case 0x1d: for (unsigned i = 0; i < 8; i++) r.w[i] = (uint16_t)std::abs((int)s.sw[i]); break;
        case 0x1e: for (unsigned i = 0; i < 4; i++) r.d[i] = s.sd[i] < 0 ? 0u - s.d[i] : s.d[i]; break;
        default:
            if (!feat.sse41) undefinedOp(c, d);
            switch (b) {
                case 0x10: { const V m = xr(c, 0); for (unsigned i = 0; i < 16; i++) if (m.b[i] & 0x80) r.b[i] = s.b[i]; break; }  // PBLENDVB
                case 0x14: { const V m = xr(c, 0); for (unsigned i = 0; i < 4; i++) if (m.d[i] >> 31) r.d[i] = s.d[i]; break; }
                case 0x15: { const V m = xr(c, 0); for (unsigned i = 0; i < 2; i++) if (m.q[i] >> 63) r.q[i] = s.q[i]; break; }
                case 0x17: {  // PTEST
                    c.fl &= ~F_ARITH;
                    if (!((a.q[0] & s.q[0]) | (a.q[1] & s.q[1]))) c.fl |= F_ZF;
                    if (!((~a.q[0] & s.q[0]) | (~a.q[1] & s.q[1]))) c.fl |= F_CF;
                    return;
                }
                case 0x20: for (unsigned i = 0; i < 8; i++) r.sw[i] = s.sb[i]; break;
                case 0x21: for (unsigned i = 0; i < 4; i++) r.sd[i] = s.sb[i]; break;
                case 0x22: for (unsigned i = 0; i < 2; i++) r.sq[i] = s.sb[i]; break;
                case 0x23: for (unsigned i = 0; i < 4; i++) r.sd[i] = s.sw[i]; break;
                case 0x24: for (unsigned i = 0; i < 2; i++) r.sq[i] = s.sw[i]; break;
                case 0x25: for (unsigned i = 0; i < 2; i++) r.sq[i] = s.sd[i]; break;
                case 0x28: for (unsigned i = 0; i < 2; i++) r.sq[i] = (int64_t)a.sd[2 * i] * s.sd[2 * i]; break;
                case 0x29: for (unsigned i = 0; i < 2; i++) r.q[i] = a.q[i] == s.q[i] ? ~0ull : 0; break;
                case 0x2a: if (!d.mem) undefinedOp(c, d); r = xsrc(c, d, 16, true); break;  // MOVNTDQA
                case 0x2b: for (unsigned i = 0; i < 4; i++) { r.w[i] = satUW(a.sd[i]); r.w[4 + i] = satUW(s.sd[i]); } break;
                case 0x30: for (unsigned i = 0; i < 8; i++) r.w[i] = s.b[i]; break;
                case 0x31: for (unsigned i = 0; i < 4; i++) r.d[i] = s.b[i]; break;
                case 0x32: for (unsigned i = 0; i < 2; i++) r.q[i] = s.b[i]; break;
                case 0x33: for (unsigned i = 0; i < 4; i++) r.d[i] = s.w[i]; break;
                case 0x34: for (unsigned i = 0; i < 2; i++) r.q[i] = s.w[i]; break;
                case 0x35: for (unsigned i = 0; i < 2; i++) r.q[i] = s.d[i]; break;
                case 0x37:
                    if (!feat.sse42) undefinedOp(c, d);
                    for (unsigned i = 0; i < 2; i++) r.q[i] = a.sq[i] > s.sq[i] ? ~0ull : 0;
                    break;
                case 0x38: for (unsigned i = 0; i < 16; i++) r.sb[i] = std::min(a.sb[i], s.sb[i]); break;
                case 0x39: for (unsigned i = 0; i < 4; i++) r.sd[i] = std::min(a.sd[i], s.sd[i]); break;
                case 0x3a: for (unsigned i = 0; i < 8; i++) r.w[i] = std::min(a.w[i], s.w[i]); break;
                case 0x3b: for (unsigned i = 0; i < 4; i++) r.d[i] = std::min(a.d[i], s.d[i]); break;
                case 0x3c: for (unsigned i = 0; i < 16; i++) r.sb[i] = std::max(a.sb[i], s.sb[i]); break;
                case 0x3d: for (unsigned i = 0; i < 4; i++) r.sd[i] = std::max(a.sd[i], s.sd[i]); break;
                case 0x3e: for (unsigned i = 0; i < 8; i++) r.w[i] = std::max(a.w[i], s.w[i]); break;
                case 0x3f: for (unsigned i = 0; i < 4; i++) r.d[i] = std::max(a.d[i], s.d[i]); break;
                case 0x40: for (unsigned i = 0; i < 4; i++) r.d[i] = a.d[i] * s.d[i]; break;
                case 0x41: {  // PHMINPOSUW
                    unsigned best = 0;
                    for (unsigned i = 1; i < 8; i++) if (s.w[i] < s.w[best]) best = i;
                    r = V{};
                    r.w[0] = s.w[best];
                    r.w[1] = (uint16_t)best;
                    break;
                }
                default: undefinedOp(c, d);
            }
    }
    xw(c, R, r);
}

// --------------------------------------------------------- 0F 3A
void exec0f3a(Cpu& c, Dec& d) { sse0f3a(c, d, imm8(c, d)); }
void sse0f3a(Cpu& c, Dec& d, uint8_t b) {
    const unsigned pf = ssePfx(d);
    d.immLeft = 1;
    if (pf != 1 || !(feat.ssse3 || feat.sse41)) undefinedOp(c, d);
    sseAvail(c, d);
    modrm(c, d);
    const unsigned R = d.reg;
    if (b == 0x0f) {  // PALIGNR
        const V a = xr(c, R), s = xsrc(c, d);
        const unsigned im = imm8(c, d);
        uint8_t t[32];
        memcpy(t, s.b, 16);
        memcpy(t + 16, a.b, 16);
        V r{};
        for (unsigned i = 0; i < 16; i++) r.b[i] = i + im < 32 ? t[i + im] : 0;
        xw(c, R, r);
        return;
    }
    if (!feat.sse41) undefinedOp(c, d);
    switch (b) {
        case 0x14: case 0x15: case 0x16: case 0x17: {  // PEXTRB PEXTRW PEXTRD/Q EXTRACTPS
            const V a = xr(c, R);
            const unsigned im = imm8(c, d);
            if (b == 0x14) { const uint64_t v = a.b[im & 15]; if (d.mem) wrM(c, d, 1, v); else c.r[d.rm] = v; }
            else if (b == 0x15) { const uint64_t v = a.w[im & 7]; if (d.mem) wrM(c, d, 2, v); else c.r[d.rm] = v; }
            else if (b == 0x16 && d.os == 8) wrRM(c, d, 8, a.q[im & 1]);
            else { const uint64_t v = a.d[im & 3]; if (d.mem) wrM(c, d, 4, v); else c.r[d.rm] = v; }
            return;
        }
        case 0x20: case 0x22: {  // PINSRB PINSRD/Q
            const unsigned n = b == 0x20 ? 1 : d.os == 8 ? 8 : 4;
            const uint64_t v = d.mem ? rdM(c, d, n) : c.r[d.rm];
            const unsigned im = imm8(c, d);
            V a = xr(c, R);
            if (n == 1) a.b[im & 15] = (uint8_t)v;
            else if (n == 4) a.d[im & 3] = (uint32_t)v;
            else a.q[im & 1] = v;
            xw(c, R, a);
            return;
        }
        case 0x21: {  // INSERTPS
            V a = xr(c, R);
            uint32_t v;
            if (d.mem) v = (uint32_t)rdM(c, d, 4);
            const unsigned im = imm8(c, d);
            if (!d.mem) v = xr(c, d.rm).d[im >> 6 & 3];
            a.d[im >> 4 & 3] = v;
            for (unsigned i = 0; i < 4; i++) if (im >> i & 1) a.d[i] = 0;
            xw(c, R, a);
            return;
        }
        default: break;
    }
    V a = xr(c, R);
    const V s = xsrc(c, d, b == 0x0a ? 4 : b == 0x0b ? 8 : 16);
    const unsigned im = imm8(c, d);
    V r = a;
    switch (b) {
        case 0x08: for (unsigned i = 0; i < 4; i++) r.f[i] = roundImm(c, s.f[i], im); break;
        case 0x09: for (unsigned i = 0; i < 2; i++) r.g[i] = roundImm(c, s.g[i], im); break;
        case 0x0a: r.f[0] = roundImm(c, s.f[0], im); break;
        case 0x0b: r.g[0] = roundImm(c, s.g[0], im); break;
        case 0x0c: for (unsigned i = 0; i < 4; i++) if (im >> i & 1) r.d[i] = s.d[i]; break;
        case 0x0d: for (unsigned i = 0; i < 2; i++) if (im >> i & 1) r.q[i] = s.q[i]; break;
        case 0x0e: for (unsigned i = 0; i < 8; i++) if (im >> i & 1) r.w[i] = s.w[i]; break;
        case 0x40: {  // DPPS
            float t[4];
            for (unsigned i = 0; i < 4; i++) t[i] = (im >> (4 + i) & 1) ? fpOp(c, 1, a.f[i], s.f[i]) : 0.0f;
            // Result i adds the products in the order j ^ i ^ 1 (pairs first): it
            // shows in which NaN comes out.
            for (unsigned i = 0; i < 4; i++) {
                const unsigned x = i ^ 1;
                r.f[i] = (im >> i & 1) ? fpOp(c, 0, fpOp(c, 0, t[x], t[x ^ 1]), fpOp(c, 0, t[x ^ 2], t[x ^ 3])) : 0.0f;
            }
            break;
        }
        case 0x41: {  // DPPD
            double t0 = (im >> 4 & 1) ? fpOp(c, 1, a.g[0], s.g[0]) : 0.0, t1 = (im >> 5 & 1) ? fpOp(c, 1, a.g[1], s.g[1]) : 0.0;
            const double sum = fpOp(c, 0, t0, t1);
            for (unsigned i = 0; i < 2; i++) r.g[i] = (im >> i & 1) ? sum : 0.0;
            break;
        }
        case 0x42: {  // MPSADBW
            const unsigned ao = (im >> 2 & 1) * 4, so = (im & 3) * 4;
            for (unsigned i = 0; i < 8; i++) {
                unsigned t = 0;
                for (unsigned k = 0; k < 4; k++) t += (unsigned)std::abs(a.b[ao + i + k] - s.b[so + k]);
                r.w[i] = (uint16_t)t;
            }
            break;
        }
        case 0x60: case 0x61: case 0x62: case 0x63:
            if (!feat.sse42) undefinedOp(c, d);
            pcmpstr(c, d, b, a, s, im);
            return;
        default: undefinedOp(c, d);
    }
    xw(c, R, r);
}

// PCMPESTRM / PCMPESTRI / PCMPISTRM / PCMPISTRI (SDM vol. 2, 4.1).
void pcmpstr(Cpu& c, Dec& d, uint8_t op, const V& a, const V& b, unsigned im) {
    const bool words = im & 1, sgn = im & 2;
    const unsigned n = words ? 8 : 16;
    const unsigned agg = im >> 2 & 3, pol = im >> 4 & 3;
    auto elem = [&](const V& v, unsigned i) -> int32_t {
        if (words) return sgn ? v.sw[i] : v.w[i];
        return sgn ? v.sb[i] : v.b[i];
    };
    unsigned la, lb;
    const bool explicitLen = op <= 0x61;
    if (explicitLen) {
        auto len = [&](uint64_t r) {
            const int64_t v = d.os == 8 ? (int64_t)r : (int64_t)(int32_t)r;
            const int64_t m = v < 0 ? -v : v;
            return (unsigned)std::min<int64_t>(m, n);
        };
        la = len(c.r[0]);
        lb = len(c.r[2]);
    } else {
        la = n;
        lb = n;
        for (unsigned i = 0; i < n; i++) if (!elem(a, i)) { la = i; break; }
        for (unsigned i = 0; i < n; i++) if (!elem(b, i)) { lb = i; break; }
    }
    // the boolean matrix bm[i][j]: a[j] against b[i]
    unsigned res1 = 0;
    for (unsigned i = 0; i < n; i++) {
        bool r = false;
        switch (agg) {
            case 0: {  // equal any
                for (unsigned j = 0; j < la; j++) if (i < lb && elem(b, i) == elem(a, j)) r = true;
                break;
            }
            case 1: {  // ranges
                for (unsigned j = 0; j + 1 < la; j += 2)
                    if (i < lb && elem(b, i) >= elem(a, j) && elem(b, i) <= elem(a, j + 1)) r = true;
                break;
            }
            case 2: {  // equal each
                const bool va = i < la, vb = i < lb;
                r = (va && vb) ? elem(a, i) == elem(b, i) : (!va && !vb);
                break;
            }
            default: {  // equal ordered
                r = true;
                for (unsigned j = 0; j < la - (la ? 0 : 0) && i + j < n; j++) {
                    const bool va = j < la, vb = i + j < lb;
                    bool m;
                    if (!va) m = true;
                    else if (!vb) m = false;
                    else m = elem(a, j) == elem(b, i + j);
                    if (!m) { r = false; break; }
                }
                break;
            }
        }
        if (r) res1 |= 1u << i;
    }
    unsigned res2 = res1;
    if (pol == 1) res2 = ~res1 & ((1u << n) - 1);
    else if (pol == 3) res2 = res1 ^ ((1u << lb) - 1);
    c.fl &= ~F_ARITH;
    if (res2) c.fl |= F_CF;
    if (lb < n) c.fl |= F_ZF;
    if (la < n) c.fl |= F_SF;
    if (res2 & 1) c.fl |= F_OF;
    if (op & 1) {  // index
        unsigned idx = n;
        if (res2) idx = (im & 0x40) ? 31 - __builtin_clz(res2) : __builtin_ctz(res2);
        c.r[1] = idx;
    } else {  // mask
        V m{};
        if (im & 0x40) {
            for (unsigned i = 0; i < n; i++)
                if (res2 >> i & 1) { if (words) m.w[i] = 0xffff; else m.b[i] = 0xff; }
        } else m.d[0] = res2;
        xw(c, 0, m);
    }
}
