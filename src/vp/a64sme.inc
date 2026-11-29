// a64sme.inc - the Scalable Matrix Extension (FEAT_SME, with FEAT_SME_I16I64,
// FEAT_SME_F64F64 and FEAT_SME_FA64) for the AArch64 processors, with a
// streaming vector length of 128 bits: PSTATE.SM and PSTATE.ZA (SVCR,
// SMSTART, SMSTOP), the SME traps (CPACR_EL1.SMEN, EC 0x1d), the ZA array
// (16 rows of 16 bytes) and its tiles, tile slice loads and stores, LDR /
// STR of ZA, MOVA, ZERO, ADDHA / ADDVA, the outer products (FMOPA, FMOPS,
// BFMOPA, BFMOPS, SMOPA, UMOPA, SUMOPA, USMOPA and the subtracting forms),
// RDSVL / ADDSVL / ADDSPL, and the streaming SVE instructions REVD, SCLAMP,
// UCLAMP and PSEL. Written from the Arm Architecture Reference Manual's
// descriptions and pseudocode (DDI 0487, the SME chapters); the encodings
// were checked against an assembler. Part of a64machine.hpp.
//
// The outer products that accumulate into ZA use FPCR's rounding mode and
// flushing, make default NaNs and set no FPSR flags (FPMulAdd_ZA and the
// other _ZA functions). The BFloat16 ones follow BFDotAdd without
// FEAT_EBF16: single precision rounded to odd, denormals flushed, overflow
// to infinity, default NaNs, no flags.
#pragma once

namespace vp {
namespace a64 {

namespace sme {

constexpr unsigned SVL = 16;  // bytes
// a ZA tile slice of elements of 1 << sz bytes (sz 0..4): the address of
// element j of slice s of tile t, horizontal or vertical
inline uint8_t* tileElem(Cpu& c, unsigned sz, unsigned t, unsigned s, bool vert, unsigned j) {
    const unsigned tiles = 1u << sz, dim = SVL >> sz;
    s %= dim;
    if (!vert) return (uint8_t*)&c.za[s * tiles + t] + (j << sz);
    return (uint8_t*)&c.za[j * tiles + t] + (s << sz);
}
inline uint64_t ld(const uint8_t* p, unsigned sz) { uint64_t v = 0; memcpy(&v, p, 1u << sz); return v; }
inline void st(uint8_t* p, unsigned sz, uint64_t v) { memcpy(p, &v, 1u << sz); }

// BFloat16 arithmetic without FEAT_EBF16 (BFMul, BFAdd, BFRound): values in
// single precision
inline uint32_t bfRound(bool sign, uint64_t m, int e) {  // sign * m * 2^e, m != 0
    const int lz = __builtin_clzll(m);
    m <<= lz;
    const int x = e + 63 - lz;
    const uint32_t s = sign ? 0x80000000u : 0;
    if (x < -126) return s;
    if (x > 127) return s | 0x7f800000u;
    uint32_t im = (uint32_t)(m >> 40);
    if (m & ((1ull << 40) - 1)) im |= 1;
    return s | (uint32_t)(x + 127) << 23 | (im & 0x7fffff);
}
inline uint32_t bfFlush(uint32_t a) { return (a & 0x7f800000u) ? a : a & 0x80000000u; }
inline bool bfNaN(uint32_t a) { return (a & 0x7f800000u) == 0x7f800000u && (a & 0x7fffff); }
inline bool bfInf(uint32_t a) { return (a & 0x7fffffffu) == 0x7f800000u; }
inline bool bfZero(uint32_t a) { return !(a & 0x7fffffffu); }
inline uint64_t bfMant(uint32_t a, int& e) { e = (int)(a >> 23 & 255) - 150; return (a & 0x7fffff) | 0x800000; }  // normal a
inline uint32_t bfMul(uint32_t a, uint32_t b) {
    a = bfFlush(a), b = bfFlush(b);
    const uint32_t s = (a ^ b) & 0x80000000u;
    if (bfNaN(a) || bfNaN(b)) return 0x7fc00000u;
    if ((bfInf(a) && bfZero(b)) || (bfZero(a) && bfInf(b))) return 0x7fc00000u;
    if (bfInf(a) || bfInf(b)) return s | 0x7f800000u;
    if (bfZero(a) || bfZero(b)) return s;
    int ea, eb;
    const uint64_t ma = bfMant(a, ea), mb = bfMant(b, eb);
    return bfRound(s, ma * mb, ea + eb);
}
inline uint32_t bfAdd(uint32_t a, uint32_t b) {
    a = bfFlush(a), b = bfFlush(b);
    if (bfNaN(a) || bfNaN(b)) return 0x7fc00000u;
    if (bfInf(a) && bfInf(b)) return (a ^ b) >> 31 ? 0x7fc00000u : a;
    if (bfInf(a)) return a;
    if (bfInf(b)) return b;
    if (bfZero(a) && bfZero(b)) return a & b;
    if (bfZero(a)) return b;
    if (bfZero(b)) return a;
    if ((a & 0x7fffffffu) < (b & 0x7fffffffu)) std::swap(a, b);
    int ea, eb;
    const uint64_t ma = bfMant(a, ea) << 39, mb0 = bfMant(b, eb) << 39;
    const unsigned d = (unsigned)(ea - eb);
    const uint64_t mb = d > 62 ? 1 : (mb0 >> d) | ((mb0 & ((1ull << d) - 1)) ? 1 : 0);
    const bool same = !((a ^ b) >> 31);
    const uint64_t r = same ? ma + mb : ma - mb;
    if (!r) return 0;
    return bfRound(a >> 31, r, ea - 39);
}
// BFDotAdd: addend + (a0 * b0 + a1 * b1), the operands BFloat16
inline uint32_t bfDotAdd(uint32_t addend, uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1) {
    return bfAdd(addend, bfAdd(bfMul(a0 << 16, b0 << 16), bfMul(a1 << 16, b1 << 16)));
}

// FPDot: a0 * b0 + a1 * b1 for half-precision operands, rounded once into
// single precision (DN set: any NaN gives the default NaN)
inline uint32_t fpDotH(FpCore& fp, uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1) {
    a0 = (uint32_t)fp.flushIn(a0, 3), a1 = (uint32_t)fp.flushIn(a1, 3);
    b0 = (uint32_t)fp.flushIn(b0, 3), b1 = (uint32_t)fp.flushIn(b1, 3);
    const uint32_t ops[4] = {a0, a1, b0, b1};
    for (uint32_t o : ops)
        if (FpCore::isNaN(o, 3)) return 0x7fc00000u;
    auto inf = [](uint32_t h) { return FpCore::isInf(h, 3); };
    auto zero = [](uint32_t h) { return FpCore::isZero(h, 3); };
    if ((inf(a0) && zero(b0)) || (zero(a0) && inf(b0)) || (inf(a1) && zero(b1)) || (zero(a1) && inf(b1))) return 0x7fc00000u;
    const bool sa = (a0 ^ b0) >> 15 & 1, sb = (a1 ^ b1) >> 15 & 1;
    const bool ia = inf(a0) || inf(b0), ib = inf(a1) || inf(b1);
    if (ia && ib && sa != sb) return 0x7fc00000u;
    if (ia) return sa ? 0xff800000u : 0x7f800000u;
    if (ib) return sb ? 0xff800000u : 0x7f800000u;
    // the products exactly, as multiples of 2^-48
    auto prod = [](uint32_t x, uint32_t y) -> __int128 {
        int ex, ey;
        const uint64_t mx = FpCore::mantissa(x, 3, ex), my = FpCore::mantissa(y, 3, ey);
        const __int128 p = (__int128)(mx * my) << (ex + ey + 48);
        return ((x ^ y) >> 15 & 1) ? -p : p;
    };
    const __int128 s = prod(a0, b0) + prod(a1, b1);
    const bool za = zero(a0) || zero(b0), zb = zero(a1) || zero(b1);
    if (s == 0) {
        if (za && zb) {  // zeros: the sign of their sum
            const bool neg = (sa && sb) || (sa != sb && fp.rmode() == 2);
            return neg ? 0x80000000u : 0;
        }
        return fp.rmode() == 2 ? 0x80000000u : 0;
    }
    unsigned __int128 mag = (unsigned __int128)(s < 0 ? -s : s);
    int e = -48;
    while (mag >> 64) { mag = (mag >> 1) | (mag & 1); e++; }
    return (uint32_t)fp.round(s < 0, (uint64_t)mag, e, 0);
}

}  // namespace sme

// SME instructions trap by CPACR_EL1.SMEN (EC 0x1d, SMTC 0), then FPEN.
inline bool Machine::smeAllowed(Cpu& c, uint64_t pc, bool fp) {
    const unsigned smen = (unsigned)(c.cpacr >> 24) & 3;
    if (!(smen == 3 || (smen == 1 && c.el == 1))) {
        exception(c, EC_SME, 0, pc);
        return false;
    }
    return !fp || fpAllowed(c, pc);
}
// The SME checks of an instruction: enabled, then streaming mode (SMTC 2)
// and ZA (SMTC 3) when it needs them.
inline bool Machine::smeCheck(Cpu& c, uint64_t pc, bool needSm, bool needZa) {
    if (!smeAllowed(c, pc, true)) return false;
    if (needSm && !(c.svcr & 1)) { exception(c, EC_SME, 2, pc); return false; }
    if (needZa && !(c.svcr & 2)) { exception(c, EC_SME, 3, pc); return false; }
    return true;
}
// PSTATE.SM and PSTATE.ZA (SVCR) set: entering or leaving streaming mode
// resets the SVE state (ResetSVEState), enabling ZA zeros it.
inline void Machine::setSvcr(Cpu& c, unsigned v) {
    v &= 3;
    if ((v ^ c.svcr) & 1) {
        for (auto& r : c.v) r = 0;
        for (auto& r : c.p) r = 0;
        c.ffr = 0;
        c.fpsr = 0x0800009f;
    }
    if ((v & 2) && !(c.svcr & 2)) {
        for (auto& r : c.za) r = 0;
        memset(c.zt0, 0, sizeof c.zt0);
    }
    c.svcr = (uint8_t)v;
}

// Instructions illegal in streaming mode when FEAT_SME_FA64 is off
// (SMCR_EL1.FA64 0): the Advanced SIMD ones other than the scalar
// floating-point ones (FMULX, FRECPS, FRSQRTS, FRECPE, FRSQRTE, FRECPX),
// SMOV / UMOV of element 0 and the loads and stores of whole registers; FJCVTZS; and the SVE ones
// that use FFR, gather or scatter, or are ADR, COMPACT, FADDA, FEXPA,
// FTMAD, FTSMUL, FTSSEL, HISTCNT, HISTSEG, MATCH, NMATCH.
inline bool streamingIllegal(uint32_t i) {
    const unsigned top = i >> 24;
    if (((i >> 25) & 7) == 7) {  // floating point and Advanced SIMD
        if ((i & 0x5e000000) == 0x1e000000) return (i & 0xfffffc00) == 0x1e7e0000;  // floating point; FJCVTZS
        if ((i & 0xffa0fc00) == 0x5e20dc00 || (i & 0xffe0fc00) == 0x5e401c00) return false;  // FMULX
        if ((i & 0xff20fc00) == 0x5e20fc00 || (i & 0xff60fc00) == 0x5e403c00) return false;  // FRECPS, FRSQRTS
        if ((i & 0xdfbffc00) == 0x5ea1d800 || (i & 0xdffffc00) == 0x5ef9d800) return false;  // FRECPE, FRSQRTE
        if ((i & 0xffbffc00) == 0x5ea1f800 || (i & 0xfffffc00) == 0x5ef9f800) return false;  // FRECPX
        if ((i & 0xbfe0ec00) == 0x0e002c00 && __builtin_popcount((i >> 16) & 31) == 1) return false;  // SMOV, UMOV of element 0
        return true;
    }
    if ((i & 0xbe000000) == 0x0c000000) return true;  // Advanced SIMD structure loads and stores
    if (((i >> 25) & 0xf) != 2) return false;
    if ((i & 0xff20f000) == 0x0420a000 || (i & 0xff3ffc00) == 0x0420b800 || (i & 0xff20fc00) == 0x0420b000) return true;  // ADR, FEXPA, FTSSEL
    if ((i & 0xffbfe000) == 0x05a18000) return true;                                                                     // COMPACT
    if ((i & 0xff3fe000) == 0x65182000 || (i & 0xff38fc00) == 0x65108000 || (i & 0xff20fc00) == 0x65000c00) return true;  // FADDA, FTMAD, FTSMUL
    if ((i & 0xffa0e000) == 0x45a0c000 || (i & 0xffe0fc00) == 0x4520a000 || (i & 0xffa0e000) == 0x45208000) return true;  // HISTCNT, HISTSEG, MATCH
    if ((i & 0xfffffff0) == 0x2519f000 || (i & 0xffbffe10) == 0x2518f000 || (i & 0xfffffe1f) == 0x25289000 || i == 0x252c9000) return true;  // FFR
    if ((i & 0xfe00e000) == 0xa4006000 || (i & 0xfe10e000) == 0xa410a000) return true;  // LDFF1, LDNF1
    if (top == 0xc4 || top == 0xc5) return true;                                         // 64-bit gathers
    if (top == 0x84 || top == 0x85)                                                      // 32-bit gathers: not LD1R, LDR, contiguous PRF
        return !((i & 0xfe408000) == 0x84408000 || (i & 0xffc0a000) == 0x85800000 || (i & 0xffc08010) == 0x85c00000 ||
                 (i & 0xfe60e010) == 0x8400c000);
    if (top == 0xe4 || top == 0xe5) {                                                    // scatters, STNT1 (vector)
        const unsigned g = (i >> 13) & 7;
        return g == 1 || g == 4 || g == 5 || g == 6;
    }
    return false;
}
// The SMTC 1 trap of such an instruction, after the FP / SVE enables
inline bool Machine::streamingTrap(Cpu& c, uint32_t i, uint64_t pc) {
    if (!streamingIllegal(i)) return false;
    if (((i >> 25) & 0xf) == 2 ? smeAllowed(c, pc, true) : fpAllowed(c, pc)) exception(c, EC_SME, 1, pc);
    return true;
}

// The SME encoding space (bit 31 set, bits 28:25 = 0000).
inline void Machine::sme(Cpu& c, uint32_t i, uint64_t pc) {
    if (sme2(c, i, pc)) return;
    using namespace sme;
    using sve::act;
    auto undef = [&] { undefined(c, i, pc); };
    const unsigned top = i >> 24;
    const unsigned zn = (i >> 5) & 31, rn = (i >> 5) & 31, rs = (i >> 13) & 3, pg = (i >> 10) & 7;
    auto xsp = [&](unsigned r) -> uint64_t { return r == 31 ? c.spRef() : c.x[r]; };
    auto xr = [&](unsigned r) -> uint64_t { return r == 31 ? 0 : c.x[r]; };
    const uint32_t wv = (uint32_t)c.x[12 + rs];

    if (top == 0xe1 && (i & 0xffdf9c10) == 0xe1000000) {  // LDR, STR (ZA array vector)
        if (!smeCheck(c, pc, false, true)) return;
        const unsigned off = i & 15;
        const uint64_t a = xsp(rn) + off * SVL;
        uint8_t* row = (uint8_t*)&c.za[(wv + off) % SVL];
        if (i >> 21 & 1) {
            for (unsigned k = 0; k < SVL; k += 8) {
                uint64_t v;
                memcpy(&v, row + k, 8);
                if (!wr(c, a + k, 8, v)) return;
            }
        } else {
            uint8_t buf[SVL];
            for (unsigned k = 0; k < SVL; k += 8) {
                uint64_t v;
                if (!rd(c, a + k, 8, v)) return;
                memcpy(buf + k, &v, 8);
            }
            memcpy(row, buf, SVL);
        }
        return;
    }
    if ((top == 0xe0 || (top == 0xe1 && (i >> 22 & 3) == 3)) && !(i & 0x10)) {  // LD1x / ST1x (tile slice)
        if (!smeCheck(c, pc, true, true)) return;
        const unsigned sz = top == 0xe1 ? 4 : (i >> 22) & 3, rm = (i >> 16) & 31, f = i & 15;
        const bool st = i >> 21 & 1, vert = i >> 15 & 1;
        const unsigned dim = SVL >> sz, t = f >> (4 - sz), s = (wv + (f & (dim - 1))) % dim;
        const uint64_t a0 = xsp(rn) + (xr(rm) << sz);
        const uint16_t m = c.p[pg];
        const unsigned eb = 1u << sz;
        uint8_t buf[SVL];
        for (unsigned e = 0; e < dim; e++) {
            uint8_t* el = tileElem(c, sz, t, s, vert, e);
            const bool on = act(m, e, sz);
            const uint64_t a = a0 + (uint64_t)e * eb;
            if (st) {
                if (!on) continue;
                for (unsigned k = 0; k < eb; k += (eb < 8 ? eb : 8)) {
                    const unsigned n = eb < 8 ? eb : 8;
                    uint64_t v = 0;
                    memcpy(&v, el + k, n);
                    if (!wr(c, a + k, n, v)) return;
                }
            } else {
                uint8_t* b = buf + e * eb;
                if (!on) { memset(b, 0, eb); continue; }
                for (unsigned k = 0; k < eb; k += (eb < 8 ? eb : 8)) {
                    const unsigned n = eb < 8 ? eb : 8;
                    uint64_t v;
                    if (!rd(c, a + k, n, v)) return;
                    memcpy(b + k, &v, n);
                }
            }
        }
        if (!st)
            for (unsigned e = 0; e < dim; e++) memcpy(tileElem(c, sz, t, s, vert, e), buf + e * eb, eb);
        return;
    }
    if (top == 0xc0) {
        if ((i & 0xff3e0010) == 0xc0000000 || (i & 0xff3e0200) == 0xc0020000) {  // MOVA (vector to tile, tile to vector)
            const bool toVec = i >> 17 & 1, q = i >> 16 & 1;
            if (q && (i >> 22 & 3) != 3) { undef(); return; }
            if (!smeCheck(c, pc, true, true)) return;
            const unsigned sz = q ? 4 : (i >> 22) & 3, dim = SVL >> sz, eb = 1u << sz;
            const unsigned f = toVec ? (i >> 5) & 15 : i & 15, t = f >> (4 - sz), s = (wv + (f & (dim - 1))) % dim;
            const bool vert = i >> 15 & 1;
            const uint16_t m = c.p[pg];
            if (toVec) {
                uint8_t* d = (uint8_t*)&c.v[i & 31];
                for (unsigned e = 0; e < dim; e++)
                    if (act(m, e, sz)) memcpy(d + e * eb, tileElem(c, sz, t, s, vert, e), eb);
            } else {
                const u128 src = c.v[zn];
                for (unsigned e = 0; e < dim; e++)
                    if (act(m, e, sz)) memcpy(tileElem(c, sz, t, s, vert, e), (const uint8_t*)&src + e * eb, eb);
            }
            return;
        }
        if ((i & 0xffffff00) == 0xc0080000) {  // ZERO {mask}: 64-bit tiles
            if (!smeCheck(c, pc, false, true)) return;
            for (unsigned r = 0; r < SVL; r++)
                if (i >> (r & 7) & 1) c.za[r] = 0;
            return;
        }
        if ((i & 0xffbe0018) == 0xc0900000) {  // ADDHA, ADDVA
            const bool d64 = i >> 22 & 1, vert = i >> 16 & 1;
            if (!d64 && (i & 4)) { undef(); return; }
            if (!smeCheck(c, pc, true, true)) return;
            const unsigned sz = d64 ? 3 : 2, dim = SVL >> sz, t = i & (d64 ? 7 : 3);
            const uint16_t pn = c.p[pg], pm = c.p[(i >> 13) & 7];
            const u128 src = c.v[zn];
            for (unsigned r = 0; r < dim; r++)
                for (unsigned col = 0; col < dim; col++) {
                    if (!act(pn, r, sz) || !act(pm, col, sz)) continue;
                    uint8_t* el = tileElem(c, sz, t, r, false, col);
                    st(el, sz, ld(el, sz) + sve::get(src, vert ? r : col, sz));
                }
            return;
        }
        undef();
        return;
    }
    if ((top == 0x80 || top == 0x81 || top == 0xa0 || top == 0xa1) && (i >> 23 & 1)) {  // outer products
        const unsigned zm = (i >> 16) & 31, pn = pg, pm = (i >> 13) & 7;
        const bool sub = i >> 4 & 1, b3 = i >> 3 & 1;
        const uint16_t mn = c.p[pn], mm = c.p[pm];
        const u128 vn = c.v[zn], vm = c.v[zm];
        if (top == 0x80) {
            const unsigned k = (i >> 21) & 3;  // 0 single, 2 double
            if ((k != 0 && k != 2) || (k == 0 && (i & 4)) || (k == 2 && b3)) { undef(); return; }
            if (b3) { undef(); return; }  // BMOPA: SME2
            if (!smeCheck(c, pc, true, true)) return;
            const unsigned ft = k ? 1 : 0, sz = k ? 3 : 2, dim = SVL >> sz, t = i & (k ? 7 : 3);
            uint32_t junk = 0;
            FpCore fp(c.fpcr | 1u << 25, junk);
            const uint64_t sgn = FpCore::signBit(ft);
            for (unsigned r = 0; r < dim; r++) {
                if (!act(mn, r, sz)) continue;
                uint64_t a = sve::get(vn, r, sz);
                if (sub) a ^= sgn;
                for (unsigned col = 0; col < dim; col++) {
                    if (!act(mm, col, sz)) continue;
                    uint8_t* el = tileElem(c, sz, t, r, false, col);
                    st(el, sz, fp.fma(ld(el, sz), a, sve::get(vm, col, sz), ft));
                }
            }
            return;
        }
        if (top == 0x81) {  // FMOPA (widening, half), BFMOPA
            if ((i >> 22 & 1) || b3 || (i & 4)) { undef(); return; }
            if (!smeCheck(c, pc, true, true)) return;
            const bool half = i >> 21 & 1;
            const unsigned t = i & 3;
            uint32_t junk = 0;
            FpCore fp(c.fpcr | 1u << 25, junk);
            for (unsigned r = 0; r < 4; r++)
                for (unsigned col = 0; col < 4; col++) {
                    uint32_t a[2], b[2];
                    bool any = false;
                    for (unsigned k = 0; k < 2; k++) {
                        const bool pr = act(mn, 2 * r + k, 1), pcol = act(mm, 2 * col + k, 1);
                        any |= pr && pcol;
                        a[k] = pr ? (uint32_t)sve::get(vn, 2 * r + k, 1) : 0;
                        b[k] = pcol ? (uint32_t)sve::get(vm, 2 * col + k, 1) : 0;
                        if (sub && pr) a[k] ^= 0x8000;
                    }
                    if (!any) continue;  // no pair with both elements active
                    uint8_t* el = tileElem(c, 2, t, r, false, col);
                    const uint32_t acc = (uint32_t)ld(el, 2);
                    uint32_t res;
                    if (half) res = (uint32_t)fp.add(acc, fpDotH(fp, a[0], a[1], b[0], b[1]), 0);
                    else res = bfDotAdd(acc, a[0], a[1], b[0], b[1]);
                    st(el, 2, res);
                }
            return;
        }
        // SMOPA, UMOPA, SUMOPA, USMOPA: 8-bit into 32-bit (four products),
        // 16-bit into 64-bit (FEAT_SME_I16I64)
        const bool d64 = i >> 22 & 1, un = top == 0xa1, um = i >> 21 & 1;
        if ((!d64 && (i & 4)) || b3) { undef(); return; }  // b3: the two-way 16-bit forms (SME2)
        if (!smeCheck(c, pc, true, true)) return;
        const unsigned sz = d64 ? 3 : 2, es = d64 ? 1 : 0, dim = SVL >> sz, t = i & (d64 ? 7 : 3);
        for (unsigned r = 0; r < dim; r++)
            for (unsigned col = 0; col < dim; col++) {
                __int128 sum = 0;
                for (unsigned k = 0; k < 4; k++) {
                    const unsigned er = 4 * r + k, ec = 4 * col + k;
                    if (!act(mn, er, es) || !act(mm, ec, es)) continue;
                    const uint64_t x = sve::get(vn, er, es), y = sve::get(vm, ec, es);
                    const __int128 a = un ? (__int128)x : (__int128)sve::sxt(x, es), b = um ? (__int128)y : (__int128)sve::sxt(y, es);
                    sum += a * b;
                }
                uint8_t* el = tileElem(c, sz, t, r, false, col);
                const uint64_t acc = ld(el, sz);
                st(el, sz, sub ? acc - (uint64_t)sum : acc + (uint64_t)sum);
            }
        return;
    }
    undef();
}

// The SME instructions in the SVE encoding space: RDSVL, ADDSVL, ADDSPL
// (no streaming mode needed), REVD, SCLAMP, UCLAMP, PSEL (streaming only).
// True when i is one of them.
inline bool Machine::smeInSve(Cpu& c, uint32_t i, uint64_t pc) {
    using namespace sve;
    if ((i & 0xfffff800) == 0x04bf5800 || (i & 0xffa0f800) == 0x04205800) {  // RDSVL, ADDSVL, ADDSPL
        if (!smeAllowed(c, pc, false)) return true;
        const int64_t imm = (int64_t)((uint64_t)((i >> 5) & 63) << 58) >> 58;
        const unsigned rd = i & 31;
        if ((i >> 16 & 31) == 31 && (i >> 22 & 1) == 0 && (i >> 23 & 1)) {  // RDSVL
            if (rd != 31) c.x[rd] = (uint64_t)(imm * (int64_t)sme::SVL);
            return true;
        }
        const unsigned rn = (i >> 16) & 31;
        const uint64_t a = rn == 31 ? c.spRef() : c.x[rn];
        const uint64_t r = a + (uint64_t)(imm * (int64_t)(i >> 22 & 1 ? sme::SVL / 8 : sme::SVL));
        if (rd == 31) c.spRef() = r; else c.x[rd] = r;
        return true;
    }
    const bool revd = (i & 0xffffe000) == 0x052e8000, clamp = (i & 0xff20f800) == 0x4400c000,
               psel = (i & 0xff20c210) == 0x25204000;
    if (!revd && !clamp && !psel) return false;
    if (!smeCheck(c, pc, true, false)) return true;
    const unsigned zd = i & 31, zn = (i >> 5) & 31;
    if (revd) {  // reverse the doublewords of each quadword
        if (c.p[(i >> 10) & 7] & 1) {
            const u128 v = c.v[zn];
            c.v[zd] = v >> 64 | v << 64;
        }
        return true;
    }
    if (clamp) {
        const unsigned sz = (i >> 22) & 3, zm = (i >> 16) & 31;
        const bool u = i >> 10 & 1;
        const u128 a = c.v[zd], lo = c.v[zn], hi = c.v[zm];
        u128 r = 0;
        for (unsigned e = 0; e < elems(sz); e++) {
            uint64_t x = get(a, e, sz), l = get(lo, e, sz), h = get(hi, e, sz);
            if (u) { x = x < l ? l : x; x = x > h ? h : x; }
            else {
                int64_t sx = sxt(x, sz);
                const int64_t sl = sxt(l, sz), sh = sxt(h, sz);
                sx = sx < sl ? sl : sx;
                sx = sx > sh ? sh : sx;
                x = (uint64_t)sx;
            }
            put(r, e, sz, x & mask(sz));
        }
        c.v[zd] = r;
        return true;
    }
    // PSEL Pd, Pn, Pm.T[Wv, imm]
    const unsigned tsz = (i >> 22 & 1) << 3 | ((i >> 18) & 7), i1 = i >> 23 & 1;
    if (!tsz) { undefined(c, i, pc); return true; }
    const unsigned sz = (unsigned)__builtin_ctz(tsz), imm = (i1 << (3 - sz)) | (tsz >> (sz + 1));
    const unsigned rv = 12 + ((i >> 16) & 3), pn = (i >> 10) & 15, pm = (i >> 5) & 15;
    const unsigned e = ((uint32_t)c.x[rv] + imm) % elems(sz);
    c.p[i & 15] = act(c.p[pm], e, sz) ? c.p[pn] : 0;
    return true;
}

}  // namespace a64
}  // namespace vp
