// a32simd.inc - floating point (VFPv4, D32) and Advanced SIMD for the
// AArch32 execution state, from DDI 0487 part F (F5 instruction
// descriptions; F6.1 floating-point and F6.2 Advanced SIMD pseudocode).
// Part of a64machine.hpp.
//
// The registers are the AArch64 ones: Q<n> is V<n>, D<2n> and D<2n+1> are
// its low and high halves, S<2n> and S<2n+1> the halves of D<n>; FPSCR is
// FPSR (NZCV in 31:28, QC, the cumulative flags) with FPCR (AHP, DN, FZ,
// RMode). The arithmetic is FpCore's, so it rounds and signals as the
// AArch64 instructions do. Advanced SIMD floating point uses the standard
// FPSCR value (default NaN, flush to zero, round to nearest), as F6.1.10
// says. Not there: the cryptographic extension (the a53 and a35 here are
// without it, ID_ISAR5 says so), short vectors (FPSCR.Len), half precision
// arithmetic (Armv8.2).

#pragma once

#include "a64fp.hpp"

namespace vp {
namespace a64 {

// ------------------------------------------------------------ registers
namespace a32 {
inline uint64_t getD(const Cpu& c, unsigned k) { return (uint64_t)(c.v[k >> 1] >> (64 * (k & 1))); }
inline void setD(Cpu& c, unsigned k, uint64_t v) {
    const unsigned sh = 64 * (k & 1);
    c.v[k >> 1] = (c.v[k >> 1] & ~((u128)~0ull << sh)) | (u128)v << sh;
}
inline uint32_t getS(const Cpu& c, unsigned n) { return (uint32_t)(c.v[n >> 2] >> (32 * (n & 3))); }
inline void setS(Cpu& c, unsigned n, uint32_t v) {
    const unsigned sh = 32 * (n & 3);
    c.v[n >> 2] = (c.v[n >> 2] & ~((u128)0xffffffffu << sh)) | (u128)v << sh;
}
// A D (q false) or Q register by its D number, as a 128-bit value (a D
// register in the low half).
inline u128 rdV(const Cpu& c, unsigned d, bool q) { return q ? c.v[d >> 1] : (u128)getD(c, d); }
inline void wrV(Cpu& c, unsigned d, bool q, u128 v) {
    if (q) c.v[d >> 1] = v;
    else setD(c, d, (uint64_t)v);
}
inline uint64_t mask(unsigned es) { return es >= 64 ? ~0ull : (1ull << es) - 1; }
inline uint64_t el(u128 v, unsigned e, unsigned es) { return (uint64_t)(v >> (e * es)) & mask(es); }
inline int64_t sel(u128 v, unsigned e, unsigned es) {
    const uint64_t x = el(v, e, es);
    return es >= 64 ? (int64_t)x : (int64_t)(x << (64 - es)) >> (64 - es);
}
inline void put(u128& v, unsigned e, unsigned es, uint64_t x) {
    const unsigned sh = e * es;
    v = (v & ~((u128)mask(es) << sh)) | (u128)(x & mask(es)) << sh;
}
// Saturation of a wide value to es bits, signed or not; q: saturated
inline uint64_t satS(__int128 x, unsigned es, bool& q) {
    const __int128 hi = ((__int128)1 << (es - 1)) - 1, lo = -((__int128)1 << (es - 1));
    if (x > hi) { q = true; return (uint64_t)hi; }
    if (x < lo) { q = true; return (uint64_t)lo; }
    return (uint64_t)x;
}
inline uint64_t satU(__int128 x, unsigned es, bool& q) {
    const __int128 hi = ((__int128)1 << es) - 1;
    if (x > hi) { q = true; return (uint64_t)hi; }
    if (x < 0) { q = true; return 0; }
    return (uint64_t)x;
}
// VFPExpandImm
inline uint64_t vfpImm(uint32_t imm8, unsigned ft) {
    const unsigned e = ft == 1 ? 11 : 8, f = ft == 1 ? 52 : 23;
    const uint64_t sign = imm8 >> 7, b6 = imm8 >> 6 & 1;
    uint64_t exp = (b6 ^ 1) << (e - 1) | (b6 ? ((1ull << (e - 3)) - 1) << 2 : 0) | ((imm8 >> 4) & 3);
    return sign << (e + f) | exp << f | (uint64_t)(imm8 & 15) << (f - 4);
}
// AdvSIMDExpandImm; false: UNDEFINED
inline bool simdImm(unsigned op, unsigned cmode, uint32_t imm8, uint64_t& r) {
    const uint64_t b = imm8;
    switch (cmode >> 1) {
        case 0: r = b * 0x0000000100000001ull; return true;
        case 1: r = (b << 8) * 0x0000000100000001ull; return true;
        case 2: r = (b << 16) * 0x0000000100000001ull; return true;
        case 3: r = (b << 24) * 0x0000000100000001ull; return true;
        case 4: r = b * 0x0001000100010001ull; return true;
        case 5: r = (b << 8) * 0x0001000100010001ull; return true;
        case 6: r = (cmode & 1 ? (b << 16 | 0xffff) : (b << 8 | 0xff)) * 0x0000000100000001ull; return true;
        default:
            if (!(cmode & 1) && !op) { r = b * 0x0101010101010101ull; return true; }
            if (!(cmode & 1) && op) {
                r = 0;
                for (int k = 0; k < 8; k++) if (b >> k & 1) r |= 0xffull << (8 * k);
                return true;
            }
            if (!op) {
                const uint64_t f = (b >> 7) << 31 | ((b >> 6 & 1) ^ 1) << 30 | ((b >> 6 & 1) ? 0x1full << 25 : 0) | (b & 0x3f) << 19;
                r = f * 0x0000000100000001ull;
                return true;
            }
            return false;
    }
}
inline uint64_t polyMul(uint64_t a, uint64_t b, unsigned es) {  // carry-less, result 2*es bits
    uint64_t r = 0;
    for (unsigned k = 0; k < es; k++) if (b >> k & 1) r ^= a << k;
    return r;
}
}  // namespace a32

inline uint32_t Machine::fpscr(const Cpu& c) { return (c.fpsr & 0xf800009fu) | (c.fpcr & 0x07f79f00u); }
inline void Machine::setFpscr(Cpu& c, uint32_t v) {
    c.fpsr = v & 0xf800009fu;
    c.fpcr = v & 0x07c00000u;  // AHP, DN, FZ, RMode (no short vectors, no trapping)
}
// FP and Advanced SIMD at EL0 (CPACR_EL1.FPEN); an exception otherwise.
inline bool Machine::fp32Allowed(Cpu& c, uint32_t pc) {
    if (c.aa32el1) {  // CPACR.cp10 (cp11 the same), FPEXC.EN; UNDEFINED otherwise (lazy switching)
        const unsigned cp10 = (unsigned)(c.cpacr >> 20) & 3;
        if ((c.el == 0 ? cp10 == 3 : (cp10 & 1)) && (c.fpexc >> 30 & 1)) return true;
        undef32(c, pc);
        return false;
    }
    const unsigned fpen = (unsigned)(c.cpacr >> 20) & 3;
    if (fpen == 3) return true;
    c.esrIl16 = c.thumb && c.insnLen == 2;
    exception(c, EC_FP, 0x1e00000, pc);
    return false;
}

// ============================================== VFP (cp10, cp11; F5)
inline void Machine::vfp32(Cpu& c, uint32_t i, uint32_t pc) {
    if (c.aa32el1 && (i & 0x0fe00fff) == 0x0ee00a10 && ((i >> 16) & 15) != 1) {  // VMRS, VMSR of FPSID, MVFR0/1, FPEXC (PL1)
        const unsigned reg = (i >> 16) & 15, rt = (i >> 12) & 15, cp10 = (unsigned)(c.cpacr >> 20) & 3;
        const bool l = i >> 20 & 1;
        if (c.el == 0 || !(cp10 & 1) || rt == 15) { undef32(c, pc); return; }
        if (l) {
            switch (reg) {
                case 0: c.x[rt] = 0x00030a70u; return;   // FPSID: VFPv3+ common subarchitecture v2 (our implementer 0)
                case 6: c.x[rt] = 0x11111111u; return;   // MVFR1
                case 7: c.x[rt] = 0x10110222u; return;   // MVFR0
                case 8: c.x[rt] = c.fpexc; return;       // FPEXC
            }
        } else {
            if (reg == 8) { c.fpexc = (uint32_t)c.x[rt] & 0x40000000u; return; }
            if (reg == 0) return;                        // FPSID: writes ignored
        }
        undef32(c, pc);
        return;
    }
    if (!fp32Allowed(c, pc)) return;
    const bool dbl = (i >> 8) & 1;
    const unsigned D = (i >> 22) & 1, N = (i >> 7) & 1, M = (i >> 5) & 1;
    const unsigned vd = (i >> 12) & 15, vn = (i >> 16) & 15, vm = i & 15;
    const unsigned rt = (i >> 12) & 15;
    const unsigned ft = dbl ? 1 : 0;
    // register numbers of the operands at precision ft
    const unsigned d = dbl ? (D << 4 | vd) : (vd << 1 | D), n = dbl ? (N << 4 | vn) : (vn << 1 | N),
                   m = dbl ? (M << 4 | vm) : (vm << 1 | M);
    auto rdF = [&](unsigned r, unsigned t) -> uint64_t { return t == 1 ? a32::getD(c, r) : a32::getS(c, r); };
    auto wrF = [&](unsigned r, unsigned t, uint64_t v) { if (t == 1) a32::setD(c, r, v); else a32::setS(c, r, (uint32_t)v); };

    if ((i >> 28) == 15) {  // the unconditional ones
        FpCore fp(c.fpcr, c.fpsr);
        if ((i & 0x0f800e50) == 0x0e000a00) {                                    // VSEL
            const unsigned cc = (i >> 20) & 3;
            static const uint8_t conds[4] = {0, 6, 10, 12};  // EQ VS GE GT
            wrF(d, ft, cond(c, conds[cc]) ? rdF(n, ft) : rdF(m, ft));
            return;
        }
        if ((i & 0x0fb00e10) == 0x0e800a00) {                                    // VMAXNM, VMINNM
            wrF(d, ft, (i >> 6 & 1) ? fp.min(rdF(n, ft), rdF(m, ft), ft, true) : fp.max(rdF(n, ft), rdF(m, ft), ft, true));
            return;
        }
        if ((i & 0x0fbc0e50) == 0x0eb80a40) {                                    // VRINTA, VRINTN, VRINTP, VRINTM
            static const uint8_t rm[4] = {4, 0, 1, 2};
            wrF(d, ft, fp.roundInt(rdF(m, ft), ft, rm[(i >> 16) & 3], false));
            return;
        }
        if ((i & 0x0fbc0e50) == 0x0ebc0a40) {                                    // VCVTA, VCVTN, VCVTP, VCVTM
            static const uint8_t rm[4] = {4, 0, 1, 2};
            const unsigned sd = vd << 1 | D;
            a32::setS(c, sd, (uint32_t)fp.toInt(rdF(m, ft), ft, 32, i >> 7 & 1, rm[(i >> 16) & 3]));
            return;
        }
        undef32(c, pc);
        return;
    }

    // extension register loads and stores (bits 27:25 110)
    if ((i & 0x0e000e00) == 0x0c000a00) {
        const unsigned opc = (i >> 20) & 31;  // P U D W L
        const unsigned rn = (i >> 16) & 15;
        if ((opc & 0x1e) == 0x04) {                                              // VMOV two core registers <-> two S / one D
            const bool l = i >> 20 & 1;
            const unsigned rt2 = (i >> 16) & 15;
            if ((i & 0xd0) != 0x10) { undef32(c, pc); return; }
            if (dbl) {
                const unsigned dm = M << 4 | vm;
                if (l) { const uint64_t v = a32::getD(c, dm); c.x[rt] = (uint32_t)v; c.x[rt2] = (uint32_t)(v >> 32); }
                else a32::setD(c, dm, (uint64_t)(uint32_t)c.x[rt2] << 32 | (uint32_t)c.x[rt]);
            } else {
                const unsigned sm = vm << 1 | M;
                if (sm == 31) { undef32(c, pc); return; }
                if (l) { c.x[rt] = a32::getS(c, sm); c.x[rt2] = a32::getS(c, sm + 1); }
                else { a32::setS(c, sm, (uint32_t)c.x[rt]); a32::setS(c, sm + 1, (uint32_t)c.x[rt2]); }
            }
            return;
        }
        const bool p = opc >> 4 & 1, u = opc >> 3 & 1, w = opc >> 1 & 1, l = opc & 1;
        const uint32_t imm8 = i & 0xff;
        const uint32_t base = rn == 15 ? (r32(c, 15) & ~3u) : (uint32_t)c.x[rn];
        if (p && !w) {                                                           // VLDR, VSTR
            const uint32_t a = u ? base + imm8 * 4 : base - imm8 * 4;
            if (dbl) {
                if (l) {
                    uint32_t lo, hi;
                    if (!ld32(c, a, 4, lo) || !ld32(c, a + 4, 4, hi)) return;
                    a32::setD(c, d, (uint64_t)hi << 32 | lo);
                } else {
                    const uint64_t v = a32::getD(c, d);
                    if ((a & 7) == 0) { wr(c, a, 8, v); return; }
                    uint64_t pa; uint8_t* h;
                    if (!xlate(c, a, 1, false, pa, h) || !xlate(c, a + 7, 1, false, pa, h)) return;
                    if (st32(c, a, 4, (uint32_t)v)) st32(c, a + 4, 4, (uint32_t)(v >> 32));
                }
            } else {
                uint32_t v;
                if (l) { if (ld32(c, a, 4, v)) a32::setS(c, d, v); }
                else st32(c, a, 4, a32::getS(c, d));
            }
            return;
        }
        if (p == u) { undef32(c, pc); return; }                                  // (P = U with W: UNDEFINED)
        // VLDM, VSTM (IA, DB), VPUSH, VPOP
        const unsigned regs = dbl ? imm8 / 2 : imm8;
        if (regs == 0 || (dbl && (regs > 16 || d + regs > 32)) || (!dbl && d + regs > 32)) { undef32(c, pc); return; }
        uint32_t a = u ? base : base - imm8 * 4;
        const uint32_t nb = u ? base + imm8 * 4 : base - imm8 * 4;
        if (!l) {  // all the stores' pages first
            uint64_t pa; uint8_t* h;
            if (!xlate(c, a, 1, false, pa, h) || !xlate(c, a + imm8 * 4 - 1, 1, false, pa, h)) return;
        }
        for (unsigned k = 0; k < regs; k++) {
            if (dbl) {
                if (l) {
                    uint32_t lo, hi;
                    if (!ld32(c, a, 4, lo) || !ld32(c, a + 4, 4, hi)) return;
                    a32::setD(c, d + k, (uint64_t)hi << 32 | lo);
                } else {
                    const uint64_t v = a32::getD(c, d + k);
                    if (!st32(c, a, 4, (uint32_t)v) || !st32(c, a + 4, 4, (uint32_t)(v >> 32))) return;
                }
                a += 8;
            } else {
                uint32_t v;
                if (l) { if (!ld32(c, a, 4, v)) return; a32::setS(c, d + k, v); }
                else if (!st32(c, a, 4, a32::getS(c, d + k))) return;
                a += 4;
            }
        }
        if (w) c.x[rn] = nb;
        return;
    }

    // transfers between core and extension registers (bit 4 set)
    if ((i & 0x0f000f10) == 0x0e000a10) {
        const unsigned opa = (i >> 21) & 7;
        const bool l = i >> 20 & 1;
        if (opa == 0) {                                                          // VMOV core <-> S
            const unsigned sn = vn << 1 | N;
            if (l) c.x[rt] = a32::getS(c, sn);
            else a32::setS(c, sn, (uint32_t)c.x[rt]);
            return;
        }
        if (opa == 7) {                                                          // VMRS, VMSR
            const unsigned reg = (i >> 16) & 15;
            if (reg != 1) { undef32(c, pc); return; }                            // FPSID, MVFRx, FPEXC: EL1
            if (l) {
                if (rt == 15) c.nzcv = c.fpsr & 0xf0000000u;
                else c.x[rt] = fpscr(c);
            } else setFpscr(c, (uint32_t)c.x[rt]);
            return;
        }
        undef32(c, pc);
        return;
    }
    if ((i & 0x0f000f10) == 0x0e000b10) {                                       // VMOV core <-> scalar, VDUP (core)
        const bool l = i >> 20 & 1;
        const unsigned dn = N << 4 | vn;  // (Vn:N as the D register: bit 7 is its top bit)
        if (!l && (i >> 23 & 1)) {                                               // VDUP
            const bool q = i >> 21 & 1;
            const unsigned be = (i >> 22 & 1) << 1 | (i >> 5 & 1);
            const unsigned es = be == 0 ? 32 : be == 1 ? 16 : be == 2 ? 8 : 0;
            if (!es || (q && (dn & 1))) { undef32(c, pc); return; }
            u128 v = 0;
            for (unsigned e = 0; e < (q ? 128u : 64u) / es; e++) a32::put(v, e, es, (uint32_t)c.x[rt]);
            a32::wrV(c, dn, q, v);
            return;
        }
        const unsigned opc1 = (i >> 21) & 3, opc2 = (i >> 5) & 3;
        unsigned es, idx;
        if (opc1 & 2) { es = 8; idx = (opc1 & 1) << 2 | opc2; }
        else if (opc2 & 1) { es = 16; idx = (opc1 & 1) << 1 | opc2 >> 1; }
        else if (!(opc2 & 2)) { es = 32; idx = opc1 & 1; }
        else { undef32(c, pc); return; }
        u128 v = a32::getD(c, dn);
        if (l) {
            const bool u = i >> 23 & 1;
            if (es == 32 && u) { undef32(c, pc); return; }
            c.x[rt] = (uint32_t)(u ? a32::el(v, idx, es) : (uint64_t)a32::sel(v, idx, es));
        } else {
            if (i >> 23 & 1) { undef32(c, pc); return; }
            a32::put(v, idx, es, (uint32_t)c.x[rt]);
            a32::setD(c, dn, (uint64_t)v);
        }
        return;
    }

    // data processing (bit 4 clear, bits 27:24 1110)
    if ((i & 0x0f000e10) != 0x0e000a00) { undef32(c, pc); return; }
    if (((i >> 8) & 3) == 1) { undef32(c, pc); return; }  // half precision (Armv8.2)
    FpCore fp(c.fpcr, c.fpsr);
    const unsigned o0 = (i >> 23) & 1, o1 = (i >> 20) & 3, o2 = (i >> 6) & 1;
    const uint64_t a = rdF(n, ft), b = rdF(m, ft);
    if (!(o0 && o1 == 3)) {
        uint64_t r;
        switch (o0 << 2 | o1) {
            case 0: { const uint64_t p = fp.mul(a, b, ft); r = fp.add(rdF(d, ft), o2 ? fp.neg(p, ft) : p, ft); break; }  // VMLA, VMLS
            case 1: { const uint64_t p = fp.mul(a, b, ft); r = fp.add(fp.neg(rdF(d, ft), ft), o2 ? fp.neg(p, ft) : p, ft); break; }  // VNMLS, VNMLA
            case 2: r = fp.mul(a, b, ft); if (o2) r = fp.neg(r, ft); break;                    // VMUL, VNMUL
            case 3: r = o2 ? fp.sub(a, b, ft) : fp.add(a, b, ft); break;                       // VADD, VSUB
            case 4: if (o2) { undef32(c, pc); return; } r = fp.div(a, b, ft); break;           // VDIV
            case 5: r = fp.fma(fp.neg(rdF(d, ft), ft), o2 ? fp.neg(a, ft) : a, b, ft); break; // VFNMS, VFNMA
            case 6: r = fp.fma(rdF(d, ft), o2 ? fp.neg(a, ft) : a, b, ft); break;              // VFMA, VFMS
            default: undef32(c, pc); return;
        }
        wrF(d, ft, r);
        return;
    }
    if (!o2) { wrF(d, ft, a32::vfpImm((i >> 12 & 0xf0) | (i & 15), ft)); return; }  // VMOV (immediate) ... (imm4H in 19:16)
    const unsigned opc2 = (i >> 16) & 15, op = (i >> 7) & 1;
    if (v7only() && (((opc2 == 2 || opc2 == 3) && dbl) || opc2 == 6 || (opc2 == 7 && !op))) { undef32(c, pc); return; }  // Armv8: f16 <-> f64, VRINT{R,Z,X}
    switch (opc2) {
        case 0: wrF(d, ft, op ? fp.abs(b, ft) : b); return;                                    // VMOV (register), VABS
        case 1: wrF(d, ft, op ? fp.sqrt(b, ft) : fp.neg(b, ft)); return;                       // VNEG, VSQRT
        case 2: case 3: {                                                                       // VCVTB, VCVTT
            const unsigned sm = vm << 1 | M, sd = vd << 1 | D;
            if (opc2 == 2) {  // half to single / double
                const uint64_t h = (a32::getS(c, sm) >> (op ? 16 : 0)) & 0xffff;
                wrF(d, ft, fp.convert(h, 3, ft));
            } else {          // to half, into the bottom or top of Sd
                const uint64_t h = fp.convert(b, ft, 3) & 0xffff;
                const uint32_t old = a32::getS(c, sd);
                a32::setS(c, sd, op ? (old & 0xffff) | (uint32_t)h << 16 : (old & 0xffff0000u) | (uint32_t)h);
            }
            return;
        }
        case 4: case 5: {                                                                       // VCMP, VCMPE
            const uint32_t f = fp.compare(rdF(d, ft), opc2 == 5 ? 0 : b, ft, op);  // with Dm, or with +0
            c.fpsr = (c.fpsr & 0x0fffffffu) | f;
            return;
        }
        case 6: wrF(d, ft, fp.roundInt(b, ft, op ? 3 : fp.rmode(), false)); return;            // VRINTR, VRINTZ
        case 7:
            if (!op) { wrF(d, ft, fp.roundInt(b, ft, fp.rmode(), true)); return; }              // VRINTX
            {                                                                                   // VCVT between double and single
                const unsigned dd = dbl ? (vd << 1 | D) : (D << 4 | vd);
                wrF(dd, dbl ? 0 : 1, fp.convert(b, ft, dbl ? 0 : 1));
            }
            return;
        case 8: {                                                                               // VCVT integer to floating point
            const unsigned sm = vm << 1 | M;
            wrF(d, ft, fp.fromInt(a32::getS(c, sm), 32, op, ft));
            return;
        }
        case 10: case 11: case 14: case 15: {                                                   // VCVT between floating point and fixed point
            const bool toFixed = opc2 & 4, uns = opc2 & 1, sx = op;
            const unsigned size = sx ? 32 : 16;
            const unsigned imm = ((i & 15) << 1) | (i >> 5 & 1);
            if (size < imm) return;  // UNPREDICTABLE
            const unsigned frac = size - imm;
            const uint64_t v = rdF(d, ft);
            if (toFixed) {  // towards zero; the result sign- or zero-extended to the register
                uint64_t r = fp.toInt(v, ft, size, !uns, 3, frac);
                if (size == 16) r = uns ? (r & 0xffff) : (uint64_t)(int64_t)(int16_t)r;
                else r = uns ? (r & 0xffffffffu) : (uint64_t)(int64_t)(int32_t)r;
                wrF(d, ft, ft == 1 ? r : (uint32_t)r);
            } else {        // to nearest, whatever FPSCR.RMode says
                const uint64_t x = size == 16 ? (uns ? (v & 0xffff) : (uint64_t)(int64_t)(int16_t)v) : (uns ? (v & 0xffffffffu) : (uint64_t)(int64_t)(int32_t)v);
                FpCore fn(c.fpcr & ~(3u << 22), c.fpsr);
                wrF(d, ft, fn.fromInt(x, 64, !uns, ft, frac));
            }
            return;
        }
        case 12: case 13: {                                                                     // VCVT, VCVTR floating point to integer
            const unsigned sd = vd << 1 | D;
            a32::setS(c, sd, (uint32_t)fp.toInt(b, ft, 32, opc2 & 1, op ? 3 : fp.rmode()));
            return;
        }
        default: break;
    }
    undef32(c, pc);
}

// VRECPS, VRSQRTS: in AArch32 not fused (FPRecipStep, FPRSqrtStep): the
// product rounded, then 2 - p, or (3 - p) / 2 with one rounding
inline uint64_t Machine::recpStep32(FpCore& fp, uint64_t a, uint64_t b, bool sqrtStep) {
    a = fp.flushIn(a, 0), b = fp.flushIn(b, 0);
    uint64_t r;
    if (fp.nans2(a, b, 0, r)) return r;
    const uint64_t two = 0x40000000u, three = 0x40400000u, onePointFive = 0x3fc00000u;
    if ((FpCore::isInf(a, 0) && FpCore::isZero(b, 0)) || (FpCore::isZero(a, 0) && FpCore::isInf(b, 0))) return sqrtStep ? onePointFive : two;
    const uint64_t p = fp.mul(a, b, 0);
    if (!sqrtStep) return fp.sub(two, p, 0);
    (void)three;
    return fp.fma(onePointFive, fp.neg(p, 0), 0x3f000000u, 0);  // 1.5 - p / 2, exactly (3 - p) / 2 before its one rounding
}

// ===================================== Advanced SIMD data processing
// i in the A32 layout (1111 001U ...); t32: from a T32 encoding.
inline void Machine::advSimd32(Cpu& c, uint32_t i, uint32_t pc, bool t32) {
    (void)t32;
    if (!fp32Allowed(c, pc)) return;
    const unsigned U = (i >> 24) & 1, A = (i >> 19) & 31, B = (i >> 8) & 15, C = (i >> 4) & 15;
    const unsigned d = ((i >> 22) & 1) << 4 | ((i >> 12) & 15), n = ((i >> 7) & 1) << 4 | ((i >> 16) & 15),
                   m = ((i >> 5) & 1) << 4 | (i & 15);
    const bool q = (i >> 6) & 1;
    if (!(A & 0x10)) { simd3same(c, i, pc, U, d, n, m, q); return; }
    if (C & 1) {                                                                 // bit 4 set
        if ((A & 7) == 0 && !(C & 8)) { simdImm32(c, i, pc, d, q); return; }
        simdShift(c, i, pc, U, d, m, q);
        return;
    }
    if ((A & 0x16) != 0x16) {                                                    // size != 11
        if (!(C & 4)) simd3diff(c, i, pc, U, d, n, m);
        else simdScalar(c, i, pc, U, d, n, m);
        return;
    }
    if (!U) {                                                                    // VEXT
        const unsigned imm4 = (i >> 8) & 15;
        if ((q && ((d | n | m) & 1)) || (!q && imm4 > 7)) { undef32(c, pc); return; }
        const u128 lo = a32::rdV(c, n, q), hi = a32::rdV(c, m, q);
        u128 r;
        if (q) r = imm4 ? (lo >> (8 * imm4)) | (hi << (128 - 8 * imm4)) : lo;
        else r = (u128)((uint64_t)((imm4 ? ((uint64_t)lo >> (8 * imm4)) | ((uint64_t)hi << (64 - 8 * imm4)) : (uint64_t)lo)));
        a32::wrV(c, d, q, r);
        return;
    }
    if (!(B & 8)) { simd2misc(c, i, pc, d, m, q); return; }
    if ((B & 12) == 8) {                                                         // VTBL, VTBX
        const unsigned len = (i >> 8) & 3;
        const bool tbx = i >> 6 & 1;
        if (n + len + 1 > 32) { undef32(c, pc); return; }
        uint8_t tab[32];
        for (unsigned k = 0; k <= len; k++) { const uint64_t v = a32::getD(c, n + k); memcpy(tab + 8 * k, &v, 8); }
        const uint64_t idx = a32::getD(c, m), old = a32::getD(c, d);
        uint64_t r = 0;
        for (unsigned e = 0; e < 8; e++) {
            const unsigned x = (idx >> (8 * e)) & 0xff;
            const uint64_t byte = x < 8 * (len + 1) ? tab[x] : tbx ? (old >> (8 * e)) & 0xff : 0;
            r |= byte << (8 * e);
        }
        a32::setD(c, d, r);
        return;
    }
    if (B == 12 && !(C & 8)) {                                                   // VDUP (scalar)
        const unsigned imm4 = (i >> 16) & 15;
        unsigned es, idx;
        if (imm4 & 1) { es = 8; idx = imm4 >> 1; }
        else if (imm4 & 2) { es = 16; idx = imm4 >> 2; }
        else if (imm4 & 4) { es = 32; idx = imm4 >> 3; }
        else { undef32(c, pc); return; }
        if (q && (d & 1)) { undef32(c, pc); return; }
        const uint64_t x = a32::el(a32::getD(c, m), idx, es);
        u128 r = 0;
        for (unsigned e = 0; e < (q ? 128u : 64u) / es; e++) a32::put(r, e, es, x);
        a32::wrV(c, d, q, r);
        return;
    }
    undef32(c, pc);
}

// Shift of an element by a signed amount (VSHL, VRSHL, VQSHL, VQRSHL by register)
namespace a32 {
inline uint64_t shiftEl(uint64_t x, int64_t sh, unsigned es, bool uns, bool round, bool sat, bool& q) {
    __int128 v = uns ? (__int128)(x & mask(es)) : (__int128)((int64_t)(x << (64 - es)) >> (64 - es));
    __int128 r;
    if (sh >= 0) {
        if (sh >= (int64_t)es) r = v == 0 ? 0 : (v > 0 ? ((__int128)1 << 100) : -((__int128)1 << 100));
        else r = v * ((__int128)1 << sh);
    } else {
        const int64_t s = -sh;
        if (s > 64 + 2) r = round ? 0 : (v < 0 ? -1 : 0);
        else {
            if (round) v += (__int128)1 << (s - 1);
            r = v >> s;
        }
    }
    if (sat) return uns ? satU(r, es, q) : satS(r, es, q);
    return (uint64_t)r & mask(es);
}
}  // namespace a32

// Advanced SIMD three registers of the same length
inline void Machine::simd3same(Cpu& c, uint32_t i, uint32_t pc, unsigned U, unsigned d, unsigned n, unsigned m, bool q) {
    const unsigned A = (i >> 8) & 15, Bb = (i >> 4) & 1, size = (i >> 20) & 3;
    if (q && ((d | n | m) & 1)) { undef32(c, pc); return; }
    const u128 a = a32::rdV(c, n, q), b = a32::rdV(c, m, q), old = a32::rdV(c, d, q);
    const unsigned es = 8u << size, ne = (q ? 128u : 64u) / es;
    u128 r = 0;
    bool sat = false;
    if (A == 1 && Bb) {                                                          // logical
        switch (U << 2 | size) {
            case 0: r = a & b; break;             // VAND
            case 1: r = a & ~b; break;            // VBIC
            case 2: r = a | b; break;             // VORR
            case 3: r = a | ~b; break;            // VORN
            case 4: r = a ^ b; break;             // VEOR
            case 5: r = (a & old) | (b & ~old); break;  // VBSL
            case 6: r = (old & ~b) | (a & b); break;    // VBIT
            default: r = (old & b) | (a & ~b); break;   // VBIF
        }
        if (!q) r &= ~0ull;
        a32::wrV(c, d, q, r);
        return;
    }
    if (A >= 13 || (A == 12 && Bb)) {                                            // floating point (F32)
        if (A == 12 && !Bb) { undef32(c, pc); return; }                          // SHA (no crypto)
        if (size & 1) { undef32(c, pc); return; }                                // F16
        FpCore fp((c.fpcr & (1u << 26)) | 3u << 24, c.fpsr);                     // standard FPSCR value
        const bool op = size >> 1;
        auto f = [&](unsigned e) { return a32::el(a, e, 32); };
        auto g = [&](unsigned e) { return a32::el(b, e, 32); };
        const unsigned nf = q ? 4 : 2;
        if ((A == 13 && U && !Bb && !op) || (A == 15 && U && !Bb)) {             // VPADD, VPMAX, VPMIN (D only)
            if (q) { undef32(c, pc); return; }
            for (unsigned e = 0; e < 2; e++) {
                const uint64_t x = a32::el(e ? b : a, 0, 32), y = a32::el(e ? b : a, 1, 32);
                uint64_t v;
                if (A == 13) v = fp.add(x, y, 0);
                else v = op ? fp.min(x, y, 0, false) : fp.max(x, y, 0, false);
                a32::put(r, e, 32, v);
            }
            a32::wrV(c, d, q, r);
            return;
        }
        for (unsigned e = 0; e < nf; e++) {
            const uint64_t x = f(e), y = g(e), z = a32::el(old, e, 32);
            uint64_t v = 0;
            switch (A << 2 | Bb << 1 | U) {
                case 12 << 2 | 2: v = fp.fma(z, op ? fp.neg(x, 0) : x, y, 0); break;                    // VFMA, VFMS
                case 13 << 2 | 0: v = op ? fp.sub(x, y, 0) : fp.add(x, y, 0); break;                     // VADD, VSUB
                case 13 << 2 | 1: if (!op) { undef32(c, pc); return; } v = fp.abd(x, y, 0); break;       // VABD
                case 13 << 2 | 2: { const uint64_t p = fp.mul(x, y, 0); v = fp.add(z, op ? fp.neg(p, 0) : p, 0); break; }  // VMLA, VMLS
                case 13 << 2 | 3: if (op) { undef32(c, pc); return; } v = fp.mul(x, y, 0); break;       // VMUL
                case 14 << 2 | 0: if (op) { undef32(c, pc); return; } v = fp.cmp(x, y, 0, 0) ? 0xffffffffu : 0; break;  // VCEQ
                case 14 << 2 | 1: v = fp.cmp(x, y, 0, op ? 2 : 1) ? 0xffffffffu : 0; break;             // VCGE, VCGT
                case 14 << 2 | 3: v = fp.cmp(fp.abs(x, 0), fp.abs(y, 0), 0, op ? 2 : 1) ? 0xffffffffu : 0; break;  // VACGE, VACGT
                case 15 << 2 | 0: v = op ? fp.min(x, y, 0, false) : fp.max(x, y, 0, false); break;       // VMAX, VMIN
                case 15 << 2 | 2: v = recpStep32(fp, x, y, op); break;                                 // VRECPS, VRSQRTS
                case 15 << 2 | 3: if (v7only()) { undef32(c, pc); return; } v = op ? fp.min(x, y, 0, true) : fp.max(x, y, 0, true); break;         // VMAXNM, VMINNM
                default: undef32(c, pc); return;
            }
            a32::put(r, e, 32, v);
        }
        a32::wrV(c, d, q, r);
        return;
    }
    const bool uns = U;
    if (A == 10 || (A == 11 && Bb)) {                                            // VPMAX, VPMIN, VPADD (integer, D only)
        if (q || size == 3 || (A == 11 && U)) { undef32(c, pc); return; }
        for (unsigned e = 0; e < ne; e++) {
            const u128 src = e < ne / 2 ? a : b;
            const unsigned k = (e % (ne / 2)) * 2;
            uint64_t v;
            if (A == 11) v = a32::el(src, k, es) + a32::el(src, k + 1, es);
            else if (uns) { const uint64_t x = a32::el(src, k, es), y = a32::el(src, k + 1, es); v = Bb ? std::min(x, y) : std::max(x, y); }
            else { const int64_t x = a32::sel(src, k, es), y = a32::sel(src, k + 1, es); v = (uint64_t)(Bb ? std::min(x, y) : std::max(x, y)); }
            a32::put(r, e, es, v);
        }
        a32::wrV(c, d, q, r);
        return;
    }
    for (unsigned e = 0; e < ne; e++) {
        const __int128 x = uns ? (__int128)a32::el(a, e, es) : (__int128)a32::sel(a, e, es);
        const __int128 y = uns ? (__int128)a32::el(b, e, es) : (__int128)a32::sel(b, e, es);
        const uint64_t ux = a32::el(a, e, es), uy = a32::el(b, e, es), uz = a32::el(old, e, es);
        uint64_t v = 0;
        switch (A << 1 | Bb) {
            case 0: v = (uint64_t)((x + y) >> 1); break;                                                   // VHADD
            case 1: v = uns ? a32::satU(x + y, es, sat) : a32::satS(x + y, es, sat); break;                // VQADD
            case 2: v = (uint64_t)((x + y + 1) >> 1); break;                                               // VRHADD
            case 4: v = (uint64_t)((x - y) >> 1); break;                                                   // VHSUB
            case 5: v = uns ? a32::satU(x - y, es, sat) : a32::satS(x - y, es, sat); break;                // VQSUB
            case 6: v = x > y ? ~0ull : 0; break;                                                          // VCGT
            case 7: v = x >= y ? ~0ull : 0; break;                                                         // VCGE
            case 8: case 9: case 10: case 11: {                                                            // VSHL, VQSHL, VRSHL, VQRSHL
                const int64_t sh = (int8_t)(ux & 0xff);   // the amount from Dn, the value from Dm
                v = a32::shiftEl(uy, sh, es, uns, A == 5, Bb, sat);
                break;
            }
            case 12: v = (uint64_t)(x > y ? x : y); break;                                                 // VMAX
            case 13: v = (uint64_t)(x < y ? x : y); break;                                                 // VMIN
            case 14: v = (uint64_t)(x > y ? x - y : y - x); break;                                         // VABD
            case 15: v = uz + (uint64_t)(x > y ? x - y : y - x); break;                                    // VABA
            case 16: v = uns ? ux - uy : ux + uy; break;                                                   // VADD, VSUB
            case 17: v = uns ? (ux == uy ? ~0ull : 0) : ((ux & uy) ? ~0ull : 0); break;                    // VCEQ, VTST
            case 18: if (size == 3) { undef32(c, pc); return; } v = uns ? uz - ux * uy : uz + ux * uy; break;  // VMLA, VMLS
            case 19:                                                                                       // VMUL (integer, polynomial)
                if (size == 3 || (uns && size)) { undef32(c, pc); return; }
                v = uns ? a32::polyMul(ux, uy, 8) : ux * uy;
                break;
            case 22: {                                                                                     // VQDMULH, VQRDMULH
                if (size == 0 || size == 3) { undef32(c, pc); return; }
                const __int128 xs = a32::sel(a, e, es), ys = a32::sel(b, e, es);
                __int128 p = 2 * xs * ys;
                if (U) p += (__int128)1 << (es - 1);
                v = a32::satS(p >> es, es, sat);
                break;
            }
            default: undef32(c, pc); return;
        }
        a32::put(r, e, es, v);
    }
    if (sat) c.fpsr |= 1u << 27;
    a32::wrV(c, d, q, r);
}

// Advanced SIMD three registers of different lengths
inline void Machine::simd3diff(Cpu& c, uint32_t i, uint32_t pc, unsigned U, unsigned d, unsigned n, unsigned m) {
    const unsigned A = (i >> 8) & 15, size = (i >> 20) & 3;
    const unsigned es = 8u << size, ne = 64 / es;
    const bool uns = U;
    bool sat = false;
    const bool wideA = A == 1 || A == 3;                 // VADDW, VSUBW: n is a Q register
    const bool narrow = A == 4 || A == 6;                // VADDHN, VSUBHN: d is a D register
    if (((!narrow) && (d & 1)) || ((wideA || narrow) && (n & 1)) || (narrow && (m & 1))) { undef32(c, pc); return; }
    const u128 a = (wideA || narrow) ? c.v[n >> 1] : (u128)a32::getD(c, n);
    const u128 b = narrow ? c.v[m >> 1] : (u128)a32::getD(c, m);
    const u128 old = narrow ? 0 : c.v[d >> 1];
    if (narrow) {
        uint64_t r = 0;
        for (unsigned e = 0; e < ne; e++) {
            const uint64_t x = a32::el(a, e, 2 * es), y = a32::el(b, e, 2 * es);
            uint64_t s = A == 4 ? x + y : x - y;
            if (U) s += 1ull << (es - 1);
            r |= ((s >> es) & a32::mask(es)) << (e * es);
        }
        a32::setD(c, d, r);
        return;
    }
    u128 r = 0;
    for (unsigned e = 0; e < ne; e++) {
        const __int128 x = wideA ? (uns ? (__int128)a32::el(a, e, 2 * es) : (__int128)a32::sel(a, e, 2 * es))
                                 : (uns ? (__int128)a32::el(a, e, es) : (__int128)a32::sel(a, e, es));
        const __int128 y = uns ? (__int128)a32::el(b, e, es) : (__int128)a32::sel(b, e, es);
        const __int128 z = (__int128)a32::sel(old, e, 2 * es);
        const uint64_t uz = a32::el(old, e, 2 * es);
        uint64_t v;
        switch (A) {
            case 0: case 1: v = (uint64_t)(x + y); break;                                         // VADDL, VADDW
            case 2: case 3: v = (uint64_t)(x - y); break;                                         // VSUBL, VSUBW
            case 5: v = uz + (uint64_t)(x > y ? x - y : y - x); break;                            // VABAL
            case 7: v = (uint64_t)(x > y ? x - y : y - x); break;                                 // VABDL
            case 8: v = uz + (uint64_t)(x * y); break;                                            // VMLAL
            case 10: v = uz - (uint64_t)(x * y); break;                                           // VMLSL
            case 12: v = (uint64_t)(x * y); break;                                                // VMULL
            case 9: case 11: case 13: {                                                           // VQDMLAL, VQDMLSL, VQDMULL
                if (U || size == 0 || size == 3) { undef32(c, pc); return; }
                const uint64_t p = a32::satS(2 * x * y, 2 * es, sat);
                const __int128 ps = (__int128)(int64_t)(es == 32 ? p : (uint64_t)((int64_t)(p << (64 - 2 * es)) >> (64 - 2 * es)));
                if (A == 13) v = p;
                else v = a32::satS(A == 9 ? z + ps : z - ps, 2 * es, sat);
                break;
            }
            case 14:                                                                              // VMULL (polynomial)
                if (U || size != 0) { undef32(c, pc); return; }
                v = a32::polyMul(a32::el(a, e, 8), a32::el(b, e, 8), 8);
                break;
            default: undef32(c, pc); return;
        }
        a32::put(r, e, 2 * es, v);
    }
    if (sat) c.fpsr |= 1u << 27;
    c.v[d >> 1] = r;
}

// Advanced SIMD two registers and a scalar
inline void Machine::simdScalar(Cpu& c, uint32_t i, uint32_t pc, unsigned U, unsigned d, unsigned n, unsigned m) {
    const unsigned A = (i >> 8) & 15, size = (i >> 20) & 3;
    const bool F = (A & 1) && A < 10 && !(A & 2);        // 0001, 0101, 1001: the floating-point forms
    const bool lng = A == 2 || A == 3 || A == 6 || A == 7 || A == 10 || A == 11;
    const bool q = !lng && U;                            // bit 24 is Q in the non-long forms
    if (size == 0 || size == 3 || A >= 14) { undef32(c, pc); return; }
    const unsigned es = 8u << size;
    unsigned vm, idx;
    if (size == 1) { vm = m & 7; idx = ((m >> 4) & 1) << 1 | ((m >> 3) & 1); }
    else { vm = m & 15; idx = (m >> 4) & 1; }
    const uint64_t sx = a32::el(a32::getD(c, vm), idx, es);
    bool sat = false;
    if (F) {
        if (size != 2) { undef32(c, pc); return; }
        if (q && ((d | n) & 1)) { undef32(c, pc); return; }
        FpCore fp((c.fpcr & (1u << 26)) | 3u << 24, c.fpsr);
        const u128 a = a32::rdV(c, n, q), old = a32::rdV(c, d, q);
        u128 r = 0;
        for (unsigned e = 0; e < (q ? 4u : 2u); e++) {
            const uint64_t p = fp.mul(a32::el(a, e, 32), sx, 0);
            uint64_t v;
            if (A == 9) v = p;                                               // VMUL
            else v = fp.add(a32::el(old, e, 32), A == 5 ? fp.neg(p, 0) : p, 0);  // VMLA, VMLS
            a32::put(r, e, 32, v);
        }
        a32::wrV(c, d, q, r);
        return;
    }
    if (lng) {
        if (d & 1) { undef32(c, pc); return; }
        const bool uns = U;
        const u128 a = a32::getD(c, n), old = c.v[d >> 1];
        if ((A == 3 || A == 7 || A == 11) && U) { undef32(c, pc); return; }
        const __int128 y = uns ? (__int128)sx : (__int128)(int64_t)((int64_t)(sx << (64 - es)) >> (64 - es));
        u128 r = 0;
        for (unsigned e = 0; e < 64 / es; e++) {
            const __int128 x = uns ? (__int128)a32::el(a, e, es) : (__int128)a32::sel(a, e, es);
            const uint64_t uz = a32::el(old, e, 2 * es);
            const __int128 z = a32::sel(old, e, 2 * es);
            uint64_t v;
            switch (A) {
                case 2: v = uz + (uint64_t)(x * y); break;                   // VMLAL
                case 6: v = uz - (uint64_t)(x * y); break;                   // VMLSL
                case 10: v = (uint64_t)(x * y); break;                       // VMULL
                default: {                                                   // VQDMLAL, VQDMLSL, VQDMULL
                    const uint64_t p = a32::satS(2 * x * y, 2 * es, sat);
                    const __int128 ps = (__int128)(int64_t)(es == 32 ? p : (uint64_t)((int64_t)(p << (64 - 2 * es)) >> (64 - 2 * es)));
                    v = A == 11 ? p : a32::satS(A == 3 ? z + ps : z - ps, 2 * es, sat);
                }
            }
            a32::put(r, e, 2 * es, v);
        }
        if (sat) c.fpsr |= 1u << 27;
        c.v[d >> 1] = r;
        return;
    }
    if (q && ((d | n) & 1)) { undef32(c, pc); return; }
    const u128 a = a32::rdV(c, n, q), old = a32::rdV(c, d, q);
    u128 r = 0;
    for (unsigned e = 0; e < (q ? 128u : 64u) / es; e++) {
        const uint64_t x = a32::el(a, e, es), z = a32::el(old, e, es);
        uint64_t v;
        switch (A) {
            case 0: v = z + x * sx; break;                                   // VMLA
            case 4: v = z - x * sx; break;                                   // VMLS
            case 8: v = x * sx; break;                                       // VMUL
            default: {                                                       // VQDMULH, VQRDMULH
                const __int128 xs = a32::sel(a, e, es), ys = (__int128)(int64_t)((int64_t)(sx << (64 - es)) >> (64 - es));
                __int128 p = 2 * xs * ys;
                if (A == 13) p += (__int128)1 << (es - 1);
                v = a32::satS(p >> es, es, sat);
            }
        }
        a32::put(r, e, es, v);
    }
    if (sat) c.fpsr |= 1u << 27;
    a32::wrV(c, d, q, r);
}

// Advanced SIMD one register and a modified immediate
inline void Machine::simdImm32(Cpu& c, uint32_t i, uint32_t pc, unsigned d, bool q) {
    const unsigned cmode = (i >> 8) & 15, op = (i >> 5) & 1;
    const uint32_t imm8 = ((i >> 24) & 1) << 7 | ((i >> 16) & 7) << 4 | (i & 15);
    if (q && (d & 1)) { undef32(c, pc); return; }
    uint64_t imm;
    if (!a32::simdImm(op, cmode, imm8, imm)) { undef32(c, pc); return; }
    const u128 v = q ? ((u128)imm << 64 | imm) : (u128)imm;
    const bool orr = (cmode & 1) && cmode < 12;  // VORR, VBIC
    u128 r;
    if (orr) {
        const u128 old = a32::rdV(c, d, q);
        r = op ? old & ~v : old | v;
    } else r = (op && cmode != 14) ? ~v : v;   // VMVN; VMOV (cmode 1110 op 1: I64)
    if (!q) r &= ~0ull;
    a32::wrV(c, d, q, r);
}

// Advanced SIMD two registers and a shift amount
inline void Machine::simdShift(Cpu& c, uint32_t i, uint32_t pc, unsigned U, unsigned d, unsigned m, bool q) {
    const unsigned A = (i >> 8) & 15, imm6 = (i >> 16) & 63, L = (i >> 7) & 1;
    unsigned es;
    if (L) es = 64;
    else if (imm6 & 32) es = 32;
    else if (imm6 & 16) es = 16;
    else es = 8;
    const unsigned rsh = (L ? 64 : 2 * es) - imm6, lsh = imm6 - (L ? 0 : es);
    bool sat = false;
    const bool uns = U;
    if (A >= 8 && A <= 10) {                                                     // narrowing, lengthening
        if (L) { undef32(c, pc); return; }
        if (A == 10) {                                                           // VSHLL, VMOVL
            if (d & 1) { undef32(c, pc); return; }
            const u128 a = a32::getD(c, m);
            u128 r = 0;
            for (unsigned e = 0; e < 64 / es; e++) {
                const uint64_t x = uns ? a32::el(a, e, es) : (uint64_t)a32::sel(a, e, es);
                a32::put(r, e, 2 * es, x << lsh);
            }
            c.v[d >> 1] = r;
            return;
        }
        if (m & 1) { undef32(c, pc); return; }
        const u128 a = c.v[m >> 1];
        const bool round = (i >> 6) & 1;
        uint64_t r = 0;
        for (unsigned e = 0; e < 64 / es; e++) {
            const unsigned w = 2 * es;
            __int128 x;
            const bool srcSigned = !(A == 9 && U);                               // VQSHRN.U: unsigned source
            x = (A == 8 && !U) ? (__int128)a32::el(a, e, w) : srcSigned ? (__int128)a32::sel(a, e, w) : (__int128)a32::el(a, e, w);
            if (round) x += (__int128)1 << (rsh - 1);
            x >>= rsh;
            uint64_t v;
            if (A == 8 && !U) v = (uint64_t)x;                                   // VSHRN, VRSHRN
            else if (A == 8) v = a32::satU(x, es, sat);                          // VQSHRUN, VQRSHRUN (signed in, unsigned out)
            else v = U ? a32::satU(x, es, sat) : a32::satS(x, es, sat);          // VQSHRN, VQRSHRN
            r |= (v & a32::mask(es)) << (e * es);
        }
        if (sat) c.fpsr |= 1u << 27;
        a32::setD(c, d, r);
        return;
    }
    if (q && ((d | m) & 1)) { undef32(c, pc); return; }
    const u128 a = a32::rdV(c, m, q), old = a32::rdV(c, d, q);
    if (A >= 14) {                                                               // VCVT between floating point and fixed point
        if (!(imm6 & 32)) { undef32(c, pc); return; }
        FpCore fp((c.fpcr & (1u << 26)) | 3u << 24, c.fpsr);
        const unsigned frac = 64 - imm6;
        const bool toFixed = A & 1;
        u128 r = 0;
        for (unsigned e = 0; e < (q ? 4u : 2u); e++) {
            const uint64_t x = a32::el(a, e, 32);
            uint64_t v;
            if (toFixed) v = fp.toInt(x, 0, 32, !uns, 3, frac);
            else v = fp.fromInt(uns ? x : (uint64_t)(int64_t)(int32_t)x, 64, !uns, 0, frac);
            a32::put(r, e, 32, v);
        }
        a32::wrV(c, d, q, r);
        return;
    }
    u128 r = 0;
    const unsigned ne = (q ? 128u : 64u) / es;
    for (unsigned e = 0; e < ne; e++) {
        const uint64_t ux = a32::el(a, e, es), uz = a32::el(old, e, es);
        const __int128 x = uns ? (__int128)ux : (__int128)a32::sel(a, e, es);
        uint64_t v;
        switch (A) {
            case 0: case 1: case 2: case 3: {                                    // VSHR, VSRA, VRSHR, VRSRA
                __int128 t = x;
                if (A & 2) t += (__int128)1 << (rsh - 1);
                t >>= rsh;
                v = (uint64_t)t;
                if (A & 1) v += uz;
                break;
            }
            case 4:                                                              // VSRI
                if (!U) { undef32(c, pc); return; }
                {
                    const uint64_t keep = rsh >= es ? a32::mask(es) : ~(a32::mask(es) >> rsh);
                    v = (uz & keep) | (rsh >= es ? 0 : (ux >> rsh));
                }
                break;
            case 5:                                                              // VSHL, VSLI
                if (!U) v = ux << lsh;
                else v = (uz & ((1ull << lsh) - 1)) | (ux << lsh);
                break;
            case 6: case 7: {                                                    // VQSHLU, VQSHL (immediate)
                const bool srcU = U && (A & 1), dstU = U;
                const __int128 xs = srcU ? (__int128)ux : (__int128)a32::sel(a, e, es);
                const __int128 t = xs * ((__int128)1 << lsh);
                v = dstU ? a32::satU(t, es, sat) : a32::satS(t, es, sat);
                break;
            }
            default: undef32(c, pc); return;
        }
        a32::put(r, e, es, v);
    }
    if (sat) c.fpsr |= 1u << 27;
    a32::wrV(c, d, q, r);
}

// Advanced SIMD two registers, miscellaneous
inline void Machine::simd2misc(Cpu& c, uint32_t i, uint32_t pc, unsigned d, unsigned m, bool q) {
    const unsigned size = (i >> 18) & 3, A = (i >> 16) & 3, B = (i >> 6) & 31;
    const unsigned es = 8u << size;
    bool sat = false;
    const bool narrowOp = A == 2 && (B >> 1) >= 4 && (B >> 1) <= 6;              // VMOVN, VQMOVUN, VQMOVN, VSHLL
    if (!narrowOp && q && ((d | m) & 1)) { undef32(c, pc); return; }
    const u128 a = a32::rdV(c, m, q), old = a32::rdV(c, d, q);
    const unsigned ne = (q ? 128u : 64u) / es;
    u128 r = 0;
    FpCore fp((c.fpcr & (1u << 26)) | 3u << 24, c.fpsr);
    auto done = [&] { if (sat) c.fpsr |= 1u << 27; a32::wrV(c, d, q, r); };
    if (A == 0) {
        const unsigned op = B >> 1;
        switch (op) {
            case 0: case 1: case 2: {                                            // VREV64, VREV32, VREV16
                const unsigned grp = 64u >> op;
                if (es >= grp) { undef32(c, pc); return; }
                const unsigned per = grp / es;
                for (unsigned e = 0; e < ne; e++) a32::put(r, e, es, a32::el(a, (e / per) * per + (per - 1 - e % per), es));
                done();
                return;
            }
            case 4: case 5: case 12: case 13: {                                  // VPADDL, VPADAL
                if (size == 3) { undef32(c, pc); return; }
                const bool uns = op & 1, acc = op >= 12;  // bit 7: unsigned
                for (unsigned e = 0; e < ne / 2; e++) {
                    const int64_t s = uns ? (int64_t)(a32::el(a, 2 * e, es) + a32::el(a, 2 * e + 1, es))
                                          : a32::sel(a, 2 * e, es) + a32::sel(a, 2 * e + 1, es);
                    a32::put(r, e, 2 * es, (uint64_t)s + (acc ? a32::el(old, e, 2 * es) : 0));
                }
                done();
                return;
            }
            case 8: case 9: case 10: case 11: {                                  // VCLS, VCLZ, VCNT, VMVN
                if (size == 3 || (op == 10 && size) || (op == 11 && size)) { undef32(c, pc); return; }
                if (op == 11) { r = ~a; if (!q) r &= ~0ull; done(); return; }
                for (unsigned e = 0; e < ne; e++) {
                    const uint64_t x = a32::el(a, e, es);
                    uint64_t v;
                    if (op == 10) v = (uint64_t)__builtin_popcountll(x);
                    else {
                        const uint64_t y = op == 8 ? (x ^ (x >> 1)) & (a32::mask(es) >> 1) : x;
                        unsigned cnt = 0;
                        for (int b = (int)es - (op == 8 ? 2 : 1); b >= 0 && !(y >> b & 1); b--) cnt++;
                        v = cnt;
                    }
                    a32::put(r, e, es, v);
                }
                done();
                return;
            }
            case 14: case 15: {                                                  // VQABS, VQNEG
                if (size == 3) { undef32(c, pc); return; }
                for (unsigned e = 0; e < ne; e++) {
                    const __int128 x = a32::sel(a, e, es);
                    a32::put(r, e, es, a32::satS(op == 14 ? (x < 0 ? -x : x) : -x, es, sat));
                }
                done();
                return;
            }
            default: undef32(c, pc); return;                                     // AES (no crypto)
        }
    }
    if (A == 1) {
        const bool F = (B >> 4) & 1;
        const unsigned op = (B >> 1) & 7;
        if (size == 3 || (F && size != 2) || op == 5) { undef32(c, pc); return; }
        for (unsigned e = 0; e < ne; e++) {
            const uint64_t ux = a32::el(a, e, es);
            const int64_t x = a32::sel(a, e, es);
            bool t = false;
            uint64_t v;
            if (op <= 4) {
                if (F) {
                    switch (op) {
                        case 0: t = fp.cmp(ux, 0, 0, 2); break;                  // VCGT #0
                        case 1: t = fp.cmp(ux, 0, 0, 1); break;                  // VCGE #0
                        case 2: t = fp.cmp(ux, 0, 0, 0); break;                  // VCEQ #0
                        case 3: t = fp.cmp(0, ux, 0, 1); break;                  // VCLE #0
                        default: t = fp.cmp(0, ux, 0, 2); break;                 // VCLT #0
                    }
                } else {
                    switch (op) {
                        case 0: t = x > 0; break;
                        case 1: t = x >= 0; break;
                        case 2: t = x == 0; break;
                        case 3: t = x <= 0; break;
                        default: t = x < 0; break;
                    }
                }
                v = t ? ~0ull : 0;
            } else if (op == 6) v = F ? fp.abs(ux, 0) : (uint64_t)(x < 0 ? -x : x);   // VABS
            else v = F ? fp.neg(ux, 0) : (uint64_t)-x;                                // VNEG
            a32::put(r, e, es, v);
        }
        done();
        return;
    }
    if (A == 2) {
        const unsigned op = B >> 1;
        if (op <= 3) {                                                           // VSWP, VTRN, VUZP, VZIP
            if (op == 0) {
                if (size) { undef32(c, pc); return; }
                a32::wrV(c, m, q, old);
                a32::wrV(c, d, q, a);
                return;
            }
            if (size == 3 || (!q && op != 1 && size == 2)) { undef32(c, pc); return; }
            u128 rd = 0, rm = 0;
            if (op == 1) {                                                       // VTRN
                for (unsigned e = 0; e < ne; e += 2) {
                    a32::put(rd, e, es, a32::el(old, e, es));
                    a32::put(rd, e + 1, es, a32::el(a, e, es));
                    a32::put(rm, e, es, a32::el(old, e + 1, es));
                    a32::put(rm, e + 1, es, a32::el(a, e + 1, es));
                }
            } else {
                // concatenation d:m as 2*ne elements, d first
                auto cat = [&](unsigned k) { return k < ne ? a32::el(old, k, es) : a32::el(a, k - ne, es); };
                for (unsigned k = 0; k < 2 * ne; k++) {
                    uint64_t v;
                    unsigned dst;
                    if (op == 2) { v = cat(k); dst = (k & 1) ? ne + k / 2 : k / 2; }                 // VUZP: evens then odds
                    else { v = cat(k); dst = k < ne ? 2 * k : 2 * (k - ne) + 1; }                    // VZIP: interleave
                    if (dst < ne) a32::put(rd, dst, es, v);
                    else a32::put(rm, dst - ne, es, v);
                }
            }
            a32::wrV(c, d, q, rd);
            a32::wrV(c, m, q, rm);
            return;
        }
        if (op == 4 || op == 5) {                                                // VMOVN, VQMOVUN, VQMOVN
            if (size == 3 || (m & 1)) { undef32(c, pc); return; }
            const u128 w = c.v[m >> 1];
            const unsigned kind = B & 3;  // (op 4) 0 VMOVN, 1 VQMOVUN; (op 5) 2 VQMOVN signed, 3 VQMOVN unsigned
            const unsigned k2 = (op == 4 ? 0 : 2) | (B & 1);
            uint64_t res = 0;
            for (unsigned e = 0; e < 64 / es; e++) {
                const uint64_t ux = a32::el(w, e, 2 * es);
                const __int128 x = a32::sel(w, e, 2 * es);
                uint64_t v;
                switch (k2) {
                    case 0: v = ux; break;
                    case 1: v = a32::satU(x, es, sat); break;
                    case 2: v = a32::satS(x, es, sat); break;
                    default: v = a32::satU((__int128)ux, es, sat); break;
                }
                res |= (v & a32::mask(es)) << (e * es);
            }
            (void)kind;
            if (sat) c.fpsr |= 1u << 27;
            a32::setD(c, d, res);
            return;
        }
        if (op == 6 && !(B & 1)) {                                               // VSHLL (maximum shift)
            if (size == 3 || (d & 1)) { undef32(c, pc); return; }
            const u128 s = a32::getD(c, m);
            u128 res = 0;
            for (unsigned e = 0; e < 64 / es; e++) a32::put(res, e, 2 * es, a32::el(s, e, es) << es);
            c.v[d >> 1] = res;
            return;
        }
        if (op == 12 || op == 14) {                                              // VCVT f32 -> f16 (op 12), f16 -> f32 (op 14)
            if (size != 1 || (B & 1)) { undef32(c, pc); return; }
            if (op == 12) {
                if (m & 1) { undef32(c, pc); return; }
                const u128 s = c.v[m >> 1];
                uint64_t res = 0;
                for (unsigned e = 0; e < 4; e++) res |= (fp.convert(a32::el(s, e, 32), 0, 3) & 0xffff) << (16 * e);
                a32::setD(c, d, res);
            } else {
                if (d & 1) { undef32(c, pc); return; }
                const uint64_t s = a32::getD(c, m);
                u128 res = 0;
                for (unsigned e = 0; e < 4; e++) a32::put(res, e, 32, fp.convert((s >> (16 * e)) & 0xffff, 3, 0));
                c.v[d >> 1] = res;
            }
            return;
        }
        if (op >= 8) {                                                           // VRINT{N,X,A,Z,M,P}
            if (size != 2 || v7only()) { undef32(c, pc); return; }
            int rm = -1;
            bool exact = false;
            switch (op) {
                case 8: rm = 0; break;                                           // N
                case 9: rm = 0; exact = true; break;                             // X
                case 10: rm = 4; break;                                          // A
                case 11: rm = 3; break;                                          // Z
                case 13: rm = 2; break;                                          // M
                case 15: rm = 1; break;                                          // P
                default: undef32(c, pc); return;
            }
            for (unsigned e = 0; e < ne; e++) a32::put(r, e, 32, fp.roundInt(a32::el(a, e, 32), 0, (unsigned)rm, exact));
            done();
            return;
        }
        undef32(c, pc);
        return;
    }
    // A == 3
    if (size != 2) { undef32(c, pc); return; }
    if (!(B & 16) && v7only()) { undef32(c, pc); return; }
    if (!(B & 16)) {                                                             // VCVTA, VCVTN, VCVTP, VCVTM (to integer)
        static const uint8_t rmv[4] = {4, 0, 1, 2};
        const bool uns = (B >> 1) & 1;  // bit 7 (op): 1 unsigned
        for (unsigned e = 0; e < ne; e++) a32::put(r, e, 32, fp.toInt(a32::el(a, e, 32), 0, 32, !uns, rmv[(B >> 2) & 3]));
        done();
        return;
    }
    if ((B & 0x18) == 0x10) {                                                    // VRECPE, VRSQRTE
        // bits 10:8 10F, bit 7 op (0 VRECPE, 1 VRSQRTE)
        const bool f8 = (i >> 8) & 1, op7 = (i >> 7) & 1;
        for (unsigned e = 0; e < ne; e++) {
            const uint64_t x = a32::el(a, e, 32);
            uint64_t v;
            if (f8) v = op7 ? fp.rsqrtEstimate(x, 0) : fp.recipEstimate(x, 0);
            else v = op7 ? FpCore::ursqrte((uint32_t)x) : FpCore::urecpe((uint32_t)x);
            a32::put(r, e, 32, v);
        }
        done();
        return;
    }
    if ((B & 0x18) == 0x18) {                                                    // VCVT between floating point and integer
        const unsigned o = (i >> 7) & 3;  // 00 s32->f32, 01 u32->f32, 10 f32->s32, 11 f32->u32
        for (unsigned e = 0; e < ne; e++) {
            const uint64_t x = a32::el(a, e, 32);
            uint64_t v;
            if (o < 2) v = fp.fromInt(o ? x : (uint64_t)(int64_t)(int32_t)x, 64, !o, 0);
            else v = fp.toInt(x, 0, 32, o == 2, 3);
            a32::put(r, e, 32, v);
        }
        done();
        return;
    }
    undef32(c, pc);
}

// ================================ Advanced SIMD element and structure loads and stores
inline void Machine::advSimdLdSt32(Cpu& c, uint32_t i, uint32_t pc) {
    if (!fp32Allowed(c, pc)) return;
    const bool A = (i >> 23) & 1, L = (i >> 21) & 1;
    const unsigned rn = (i >> 16) & 15, rm = i & 15, Bt = (i >> 8) & 15;
    const unsigned d = ((i >> 22) & 1) << 4 | ((i >> 12) & 15);
    const uint32_t base = (uint32_t)c.x[rn];
    uint32_t bytes = 0;
    auto loadEl = [&](uint32_t a, unsigned es, uint64_t& v) -> bool {
        uint32_t lo, hi;
        if (es <= 32) { if (!ld32(c, a, es / 8, lo)) return false; v = lo; return true; }
        if (!ld32(c, a, 4, lo) || !ld32(c, a + 4, 4, hi)) return false;
        v = (uint64_t)hi << 32 | lo;
        return true;
    };
    auto storeEl = [&](uint32_t a, unsigned es, uint64_t v) -> bool {
        if (es <= 32) return st32(c, a, es / 8, (uint32_t)v);
        return st32(c, a, 4, (uint32_t)v) && st32(c, a + 4, 4, (uint32_t)(v >> 32));
    };
    if (!A) {                                                                    // multiple structures
        unsigned regs, nst, inc;
        switch (Bt) {
            case 7: regs = 1; nst = 1; inc = 1; break;
            case 10: regs = 2; nst = 1; inc = 1; break;
            case 6: regs = 3; nst = 1; inc = 1; break;
            case 2: regs = 4; nst = 1; inc = 1; break;
            case 8: regs = 1; nst = 2; inc = 1; break;
            case 9: regs = 1; nst = 2; inc = 2; break;
            case 3: regs = 2; nst = 2; inc = 2; break;
            case 4: regs = 1; nst = 3; inc = 1; break;
            case 5: regs = 1; nst = 3; inc = 2; break;
            case 0: regs = 1; nst = 4; inc = 1; break;
            case 1: regs = 1; nst = 4; inc = 2; break;
            default: undef32(c, pc); return;
        }
        const unsigned size = (i >> 6) & 3, es = 8u << size, ne = 64 / es;
        if ((nst > 1 && size == 3)) { undef32(c, pc); return; }
        // the D registers in transfer order: for VLD2 with two pairs (Bt 3): d, d+2 then d+1, d+3
        unsigned total = regs * nst;
        if (d + (nst == 1 ? regs - 1 : (nst - 1) * inc + (Bt == 3 ? 1 : 0)) > 31) { undef32(c, pc); return; }
        uint32_t a = base;
        if (!L) {  // all the stores' pages first
            uint64_t pa; uint8_t* h;
            if (!xlate(c, a, 1, false, pa, h) || !xlate(c, a + 8 * total - 1, 1, false, pa, h)) return;
        }
        uint64_t vals[4];
        for (unsigned r = 0; r < regs; r++) {
            if (nst == 1) {
                const unsigned dr = d + r;
                if (L) {
                    uint64_t v = 0;
                    for (unsigned e = 0; e < ne; e++) {
                        uint64_t x;
                        if (!loadEl(a, es, x)) return;
                        v |= (x & a32::mask(es)) << (e * es);
                        a += es / 8;
                    }
                    a32::setD(c, dr, v);
                } else {
                    const uint64_t v = a32::getD(c, dr);
                    for (unsigned e = 0; e < ne; e++) { if (!storeEl(a, es, (v >> (e * es)) & a32::mask(es))) return; a += es / 8; }
                }
                continue;
            }
            // interleaved: registers d + r + k*inc (r: the pair for Bt 3)
            unsigned dr[4];
            for (unsigned k = 0; k < nst; k++) dr[k] = d + (Bt == 3 ? r : 0) + k * (Bt == 3 ? 2 : inc);
            for (unsigned k = 0; k < nst; k++) vals[k] = L ? 0 : a32::getD(c, dr[k]);
            for (unsigned e = 0; e < ne; e++)
                for (unsigned k = 0; k < nst; k++) {
                    if (L) {
                        uint64_t x;
                        if (!loadEl(a, es, x)) return;
                        vals[k] |= (x & a32::mask(es)) << (e * es);
                    } else if (!storeEl(a, es, (vals[k] >> (e * es)) & a32::mask(es))) return;
                    a += es / 8;
                }
            if (L) for (unsigned k = 0; k < nst; k++) a32::setD(c, dr[k], vals[k]);
        }
        bytes = 8 * total;
    } else if (((i >> 10) & 3) == 3) {                                           // single element to all lanes
        if (!L) { undef32(c, pc); return; }
        const unsigned nst = ((i >> 8) & 3) + 1, size = (i >> 6) & 3, T = (i >> 5) & 1;
        if (size == 3 && nst != 4) { undef32(c, pc); return; }
        const unsigned es = size == 3 ? 32 : 8u << size;
        const unsigned per = nst == 1 ? (T ? 2 : 1) : 1, inc = nst == 1 ? 1 : (T ? 2 : 1);
        uint32_t a = base;
        for (unsigned k = 0; k < nst; k++) {
            uint64_t x;
            if (!loadEl(a, es, x)) return;
            a += es / 8;
            uint64_t v = 0;
            for (unsigned e = 0; e < 64 / es; e++) v |= (x & a32::mask(es)) << (e * es);
            if (nst == 1) { for (unsigned p = 0; p < per; p++) a32::setD(c, (d + p) & 31, v); }
            else a32::setD(c, (d + k * inc) & 31, v);
        }
        bytes = nst * es / 8;
    } else {                                                                     // single element to one lane
        const unsigned size = (i >> 10) & 3, nst = ((i >> 8) & 3) + 1, ia = (i >> 4) & 15;
        const unsigned es = 8u << size;
        unsigned idx, inc = 1;
        if (size == 0) idx = ia >> 1;
        else if (size == 1) { idx = ia >> 2; inc = (ia >> 1 & 1) ? 2 : 1; }
        else { idx = ia >> 3; inc = (ia >> 2 & 1) ? 2 : 1; }
        uint32_t a = base;
        if (!L) {
            uint64_t pa; uint8_t* h;
            if (!xlate(c, a, 1, false, pa, h) || !xlate(c, a + nst * es / 8 - 1, 1, false, pa, h)) return;
        }
        for (unsigned k = 0; k < nst; k++) {
            const unsigned dr = d + k * inc;
            if (dr > 31) { undef32(c, pc); return; }
            u128 v = a32::getD(c, dr);
            if (L) {
                uint64_t x;
                if (!loadEl(a, es, x)) return;
                a32::put(v, idx, es, x);
                a32::setD(c, dr, (uint64_t)v);
            } else if (!storeEl(a, es, a32::el(v, idx, es))) return;
            a += es / 8;
        }
        bytes = nst * es / 8;
    }
    if (rm != 15) c.x[rn] = base + (rm == 13 ? bytes : (uint32_t)c.x[rm]);
}

}  // namespace a64
}  // namespace vp
