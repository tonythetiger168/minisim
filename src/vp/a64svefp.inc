// a64svefp.inc - the SVE and SVE2 floating-point instructions (Arm ARM
// C4.1.4x "SVE Floating Point" groups) at a vector length of 128 bits:
// predicated and unpredicated arithmetic, the immediate forms, multiply-add
// (also indexed and complex), reductions (FADDV as the architecture's
// pairwise tree, FADDA in order), compares into predicates, rounding,
// conversions between the formats and to and from integers, the estimates,
// the trigonometric helpers (FTMAD, FTSSEL, FTSMUL) and FEXPA, and SVE2's
// pairwise, top/bottom conversions, FLOGB and the widening FMLAL / FMLSL.
// The arithmetic is FpCore's (a64fp.hpp), half precision included.
// Part of a64machine.hpp.
#pragma once

namespace vp {
namespace a64 {

namespace sve {
inline unsigned ftOf(unsigned sz) { return sz == 1 ? 3 : sz == 2 ? 0 : 1; }
// VFPExpandImm for elements of 1 << sz bytes
inline uint64_t fimm(unsigned imm8, unsigned sz) {
    const unsigned E = sz == 1 ? 5 : sz == 2 ? 8 : 11, F = sz == 1 ? 10 : sz == 2 ? 23 : 52;
    const uint64_t b6 = imm8 >> 6 & 1;
    const uint64_t ex = (b6 ^ 1) << (E - 1) | (b6 ? ((1ull << (E - 3)) - 1) << 2 : 0) | ((imm8 >> 4) & 3);
    return (uint64_t)(imm8 >> 7) << (E + F) | ex << F | (uint64_t)(imm8 & 15) << (F - 4);
}
// FEXPA: the fractions of 2^(i/32) (half) and 2^(i/64), rounded to nearest
static constexpr uint16_t kExpH[32] = {
    0x000, 0x016, 0x02d, 0x045, 0x05d, 0x075, 0x08e, 0x0a8, 0x0c2, 0x0dc, 0x0f8, 0x114, 0x130, 0x14d, 0x16b, 0x189,
    0x1a8, 0x1c8, 0x1e8, 0x209, 0x22b, 0x24e, 0x271, 0x295, 0x2ba, 0x2e0, 0x306, 0x32e, 0x356, 0x37f, 0x3a9, 0x3d4};
static constexpr uint32_t kExpS[64] = {
    0x000000, 0x0164d2, 0x02cd87, 0x043a29, 0x05aac3, 0x071f62, 0x08980f, 0x0a14d5, 0x0b95c2, 0x0d1adf, 0x0ea43a,
    0x1031dc, 0x11c3d3, 0x135a2b, 0x14f4f0, 0x16942d, 0x1837f0, 0x19e046, 0x1b8d3a, 0x1d3eda, 0x1ef532, 0x20b051,
    0x227043, 0x243516, 0x25fed7, 0x27cd94, 0x29a15b, 0x2b7a3a, 0x2d583f, 0x2f3b79, 0x3123f6, 0x3311c4, 0x3504f3,
    0x36fd92, 0x38fbaf, 0x3aff5b, 0x3d08a4, 0x3f179a, 0x412c4d, 0x4346cd, 0x45672a, 0x478d75, 0x49b9be, 0x4bec15,
    0x4e248c, 0x506334, 0x52a81e, 0x54f35b, 0x5744fd, 0x599d16, 0x5bfbb8, 0x5e60f5, 0x60ccdf, 0x633f89, 0x65b907,
    0x68396a, 0x6ac0c7, 0x6d4f30, 0x6fe4ba, 0x728177, 0x75257d, 0x77d0df, 0x7a83b3, 0x7d3e0c};
static constexpr uint64_t kExpD[64] = {
    0x0000000000000, 0x02c9a3e778061, 0x059b0d3158574, 0x0874518759bc8, 0x0b5586cf9890f, 0x0e3ec32d3d1a2,
    0x11301d0125b51, 0x1429aaea92de0, 0x172b83c7d517b, 0x1a35beb6fcb75, 0x1d4873168b9aa, 0x2063b88628cd6,
    0x2387a6e756238, 0x26b4565e27cdd, 0x29e9df51fdee1, 0x2d285a6e4030b, 0x306fe0a31b715, 0x33c08b26416ff,
    0x371a7373aa9cb, 0x3a7db34e59ff7, 0x3dea64c123422, 0x4160a21f72e2a, 0x44e086061892d, 0x486a2b5c13cd0,
    0x4bfdad5362a27, 0x4f9b2769d2ca7, 0x5342b569d4f82, 0x56f4736b527da, 0x5ab07dd485429, 0x5e76f15ad2148,
    0x6247eb03a5585, 0x6623882552225, 0x6a09e667f3bcd, 0x6dfb23c651a2f, 0x71f75e8ec5f74, 0x75feb564267c9,
    0x7a11473eb0187, 0x7e2f336cf4e62, 0x82589994cce13, 0x868d99b4492ed, 0x8ace5422aa0db, 0x8f1ae99157736,
    0x93737b0cdc5e5, 0x97d829fde4e50, 0x9c49182a3f090, 0xa0c667b5de565, 0xa5503b23e255d, 0xa9e6b5579fdbf,
    0xae89f995ad3ad, 0xb33a2b84f15fb, 0xb7f76f2fb5e47, 0xbcc1e904bc1d2, 0xc199bdd85529c, 0xc67f12e57d14b,
    0xcb720dcef9069, 0xd072d4a07897c, 0xd5818dcfba487, 0xda9e603db3285, 0xdfc97337b9b5f, 0xe502ee78b3ff6,
    0xea4afa2a490da, 0xefa1bee615a27, 0xf50765b6e4540, 0xfa7c1819e90d8};
// FTMAD's coefficients: sin then cos, by format
static constexpr uint16_t kTrigH[16] = {0x3c00, 0xb155, 0x2030, 0, 0, 0, 0, 0, 0x3c00, 0xb800, 0x293a, 0, 0, 0, 0, 0};
static constexpr uint32_t kTrigS[16] = {0x3f800000, 0xbe2aaaab, 0x3c088886, 0xb95008b9, 0x36369d6d, 0, 0, 0,
                                        0x3f800000, 0xbf000000, 0x3d2aaaa6, 0xbab60705, 0x37cd37cc, 0, 0, 0};
static constexpr uint64_t kTrigD[16] = {
    0x3ff0000000000000, 0xbfc5555555555543, 0x3f8111111110f30c, 0xbf2a01a019b92fc6,
    0x3ec71de351f3d22b, 0xbe5ae5e2b60f7b91, 0x3de5d8408868552f, 0x0000000000000000,
    0x3ff0000000000000, 0xbfe0000000000000, 0x3fa5555555555536, 0xbf56c16c16c13a0b,
    0x3efa01a019b1e8d8, 0xbe927e4f7282f468, 0x3e21ee96d2641b13, 0xbda8f76380fbb401};
// a half-precision value as single precision, exactly (NaNs keep their kind
// and payload; FZ16 flushes denormals): the operands of FMLAL / FMLSL
inline uint64_t widenH(FpCore& fp, uint64_t h) {
    h = fp.flushIn(h & 0xffff, 3);
    const uint64_t s = (h >> 15) << 31;
    const unsigned e = (h >> 10) & 31, f = h & 1023;
    if (e == 31) return s | 0x7f800000 | (uint64_t)f << 13;
    if (e) return s | (uint64_t)(e + 112) << 23 | (uint64_t)f << 13;
    if (!f) return s;
    int k = 0;
    unsigned m = f;
    while (!(m & 0x400)) { m <<= 1; k++; }
    return s | (uint64_t)(113 - k) << 23 | (uint64_t)(m & 0x3ff) << 13;
}
}  // namespace sve

// True when i is one of the floating-point encodings (done, or undefined).
inline bool Machine::sveFp(Cpu& c, uint32_t i, uint64_t pc) {
    using namespace sve;
    const unsigned top = i >> 24, sz = (i >> 22) & 3, zd = i & 31, zn = (i >> 5) & 31, zm = (i >> 16) & 31, pg = (i >> 10) & 7;
    u128* z = c.v;
    const uint16_t m = c.p[pg];
    const unsigned ft = ftOf(sz), n = elems(sz), w = 8u << sz;
    const uint64_t sbit = 1ull << (w - 1);
    FpCore fp(c.fpcr, c.fpsr);
    auto undef = [&] { undefined(c, i, pc); return true; };
    // element e of a register
    auto E = [&](unsigned r, unsigned e) { return get(z[r], e, sz); };

    // ---------------------------------------------------------------- outside 0x64 / 0x65
    if ((i & 0xff3ffc00) == 0x0420b800) {  // FEXPA
        if (!sz) return undef();
        u128 r = 0;
        for (unsigned e = 0; e < n; e++) {
            const uint64_t x = E(zn, e);
            uint64_t v;
            if (sz == 1) v = ((x >> 5) & 31) << 10 | kExpH[x & 31];
            else if (sz == 2) v = ((x >> 6) & 0xff) << 23 | kExpS[x & 63];
            else v = ((x >> 6) & 0x7ff) << 52 | kExpD[x & 63];
            put(r, e, sz, v);
        }
        z[zd] = r;
        return true;
    }
    if ((i & 0xff20fc00) == 0x0420b000) {  // FTSSEL
        if (!sz) return undef();
        u128 r = 0;
        for (unsigned e = 0; e < n; e++) {
            const uint64_t a = E(zn, e), b = E(zm, e);
            uint64_t v = (b & 1) ? FpCore::one(ft) : a;
            if (b & 2) v ^= sbit;
            put(r, e, sz, v);
        }
        z[zd] = r;
        return true;
    }
    if ((i & 0xff3fe000) == 0x2539c000) {  // FDUP
        if (!sz) return undef();
        u128 r = 0;
        const uint64_t v = fimm((i >> 5) & 0xff, sz);
        for (unsigned e = 0; e < n; e++) put(r, e, sz, v);
        z[zd] = r;
        return true;
    }
    if ((i & 0xff30e000) == 0x0510c000) {  // FCPY
        if (!sz) return undef();
        const uint16_t mp = c.p[(i >> 16) & 15];
        u128 r = z[zd];
        const uint64_t v = fimm((i >> 5) & 0xff, sz);
        for (unsigned e = 0; e < n; e++) if (act(mp, e, sz)) put(r, e, sz, v);
        z[zd] = r;
        return true;
    }
    if (top != 0x64 && top != 0x65) return false;

    // binary operations by number (the predicated opc order)
    auto bin = [&](unsigned op, uint64_t a, uint64_t b) -> uint64_t {
        switch (op) {
            case 0: return fp.add(a, b, ft);
            case 1: return fp.sub(a, b, ft);
            case 2: return fp.mul(a, b, ft);
            case 3: return fp.sub(b, a, ft);
            case 4: return fp.max(a, b, ft, true);
            case 5: return fp.min(a, b, ft, true);
            case 6: return fp.max(a, b, ft, false);
            case 7: return fp.min(a, b, ft, false);
            case 8: return fp.abd(a, b, ft);
            case 9: return fp.scale(a, sxt(b, sz), ft);
            case 10: return fp.mulx(a, b, ft);
            case 12: return fp.div(b, a, ft);
            default: return fp.div(a, b, ft);
        }
    };
    auto pairOp = [&](unsigned op, uint64_t a, uint64_t b) -> uint64_t {  // FADDP .. FMINP: opc 0, 4 .. 7
        return op == 0 ? fp.add(a, b, ft) : bin(op, a, b);
    };

    if (top == 0x65) {
        if (!sz && !((i & 0xffffe000) == 0x650aa000 || (i & 0xfff9e000) == 0x6518a000)) return undef();
        if ((i & 0xff30e000) == 0x65008000) {  // FADD .. FDIV (predicated)
            const unsigned op = (i >> 16) & 15;
            if (op == 11 || op > 13) return undef();
            u128 r = z[zd];
            for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) put(r, e, sz, bin(op, E(zd, e), E(zn, e)));
            z[zd] = r;
            return true;
        }
        if ((i & 0xff38e3c0) == 0x65188000) {  // with an immediate
            const unsigned op = (i >> 16) & 7, i1 = i >> 5 & 1;
            const uint64_t half = FpCore::one(ft) - (1ull << FpCore::fbits(ft)), one = FpCore::one(ft);
            const uint64_t imm = op == 2 ? (i1 ? one + (1ull << FpCore::fbits(ft)) : half) : op >= 4 ? (i1 ? one : 0) : (i1 ? one : half);
            u128 r = z[zd];
            for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) put(r, e, sz, bin(op, E(zd, e), imm));
            z[zd] = r;
            return true;
        }
        if ((i & 0xff38fc00) == 0x65108000) {  // FTMAD
            const unsigned imm = (i >> 16) & 7;
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                uint64_t b = get(z[zn], e, sz);
                const unsigned k = imm + ((b & sbit) ? 8 : 0);
                b &= ~sbit;
                const uint64_t co = sz == 1 ? kTrigH[k] : sz == 2 ? kTrigS[k] : kTrigD[k];
                put(r, e, sz, fp.fma(co, E(zd, e), b, ft));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20e000) == 0x65000000) {  // unpredicated
            const unsigned op = (i >> 10) & 7;
            if (op == 4 || op == 5) return undef();
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                const uint64_t a = E(zn, e), b = E(zm, e);
                uint64_t v;
                switch (op) {
                    case 0: v = fp.add(a, b, ft); break;
                    case 1: v = fp.sub(a, b, ft); break;
                    case 2: v = fp.mul(a, b, ft); break;
                    case 3:  // FTSMUL
                        v = fp.mul(a, a, ft);
                        if (!FpCore::isNaN(v, ft)) v = (v & ~sbit) | ((b & 1) ? sbit : 0);
                        break;
                    case 6: v = fp.recps(a, b, ft); break;
                    default: v = fp.rsqrts(a, b, ft); break;
                }
                put(r, e, sz, v);
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff38e000) == 0x65002000) {  // FADDV, FMAXNMV, FMINNMV, FMAXV, FMINV
            const unsigned op = (i >> 16) & 7;
            if (op >= 1 && op <= 3) return undef();
            const uint64_t id = op == 0 ? 0 : op <= 5 ? FpCore::defNaN(ft) : FpCore::inf(ft, op == 6);
            uint64_t v[16];
            for (unsigned e = 0; e < n; e++) v[e] = act(m, e, sz) ? E(zn, e) : id;
            // FPReduce: op(Reduce(lower half), Reduce(upper half)), which at every level pairs neighbours
            for (unsigned k = n; k > 1; k /= 2)
                for (unsigned e = 0; e < k / 2; e++) v[e] = pairOp(op, v[2 * e], v[2 * e + 1]);
            u128 r = 0;
            put(r, 0, sz, v[0]);
            z[zd] = r;
            return true;
        }
        if ((i & 0xff3fe000) == 0x65182000) {  // FADDA
            uint64_t acc = E(zd, 0);
            for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) acc = fp.add(acc, E(zn, e), ft);
            u128 r = 0;
            put(r, 0, sz, acc);
            z[zd] = r;
            return true;
        }
        if ((i & 0xff3efc00) == 0x650e3000) {  // FRECPE, FRSQRTE
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) put(r, e, sz, (i >> 16 & 1) ? fp.rsqrtEstimate(E(zn, e), ft) : fp.recipEstimate(E(zn, e), ft));
            z[zd] = r;
            return true;
        }
        // compares: kind 0 GE, 1 GT, 2 EQ, 3 NE, 4 UO, 5 ACGE, 6 ACGT, 7 LT, 8 LE
        auto cmp = [&](unsigned kind, uint64_t a, uint64_t b) -> bool {
            switch (kind) {
                case 0: return fp.cmp(a, b, ft, 1);
                case 1: return fp.cmp(a, b, ft, 2);
                case 2: return fp.cmp(a, b, ft, 0);
                case 3: return !fp.cmp(a, b, ft, 0);
                case 4: {
                    a = fp.flushIn(a, ft), b = fp.flushIn(b, ft);
                    if (FpCore::isSNaN(a, ft) || FpCore::isSNaN(b, ft)) c.fpsr |= FpCore::IOC;
                    return FpCore::isNaN(a, ft) || FpCore::isNaN(b, ft);
                }
                case 5: return fp.cmp(fp.abs(a, ft), fp.abs(b, ft), ft, 1);
                case 6: return fp.cmp(fp.abs(a, ft), fp.abs(b, ft), ft, 2);
                case 7: return fp.cmp(b, a, ft, 2);
                default: return fp.cmp(b, a, ft, 1);
            }
        };
        auto cmpOut = [&](unsigned kind, bool withZero) {
            uint16_t r = 0;
            for (unsigned e = 0; e < n; e++)
                if (act(m, e, sz) && cmp(kind, E(zn, e), withZero ? 0 : E(zm, e))) r |= 1u << (e << sz);
            c.p[i & 15] = r;
            return true;
        };
        if ((i & 0xff3ce000) == 0x65102000) {  // FCM<cc> (zero)
            static constexpr int8_t k[8] = {0, 1, 7, 8, 2, -1, 3, -1};  // bits 17, 16, 4 (NE is 17:16 = 11)
            const int kind = k[((i >> 17) & 1) << 2 | ((i >> 16) & 1) << 1 | (i >> 4 & 1)];
            if (kind < 0) return undef();
            return cmpOut((unsigned)kind, true);
        }
        if ((i & 0xff204000) == 0x65004000) {  // FCM<cc>, FAC<cc> (vectors)
            static constexpr int8_t k[8] = {0, 1, 2, 3, 4, 5, -1, 6};  // op o2 o3
            const int kind = k[(i >> 15 & 1) << 2 | (i >> 13 & 1) << 1 | (i >> 4 & 1)];
            if (kind < 0) return undef();
            return cmpOut((unsigned)kind, false);
        }
        if ((i & 0xff208000) == 0x65200000 || (i & 0xff208000) == 0x65208000) {  // FMLA .. FNMLS, FMAD .. FNMSB
            const unsigned op = (i >> 13) & 3;
            const bool mad = i >> 15 & 1;
            u128 r = z[zd];
            for (unsigned e = 0; e < n; e++) {
                if (!act(m, e, sz)) continue;
                uint64_t acc, a, b;
                if (mad) acc = E(zm, e), a = E(zd, e), b = E(zn, e);
                else acc = E(zd, e), a = E(zn, e), b = E(zm, e);
                if (op == 1 || op == 2) a ^= sbit;
                if (op >= 2) acc ^= sbit;
                put(r, e, sz, fp.fma(acc, a, b, ft));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20e000) == 0x6500a000) {  // unary, predicated
            const unsigned op = (i >> 16) & 31;
            u128 r = z[zd];
            if (!sz) {
                if (op == 10) {  // FCVTX
                    for (unsigned e = 0; e < 2; e++) if (act(m, e, 3)) put(r, e, 3, fp.convert(get(z[zn], e, 3), 1, 0, 5));
                } else {  // FLOGB
                    const unsigned s = (op >> 1) & 3;
                    if (!s) return undef();
                    const unsigned f2 = ftOf(s), w2 = 8u << s;
                    for (unsigned e = 0; e < elems(s); e++) {
                        if (!act(m, e, s)) continue;
                        const uint64_t a = fp.flushIn(get(z[zn], e, s), f2);
                        uint64_t v;
                        if (FpCore::isNaN(a, f2) || FpCore::isZero(a, f2)) { c.fpsr |= FpCore::IOC; v = 1ull << (w2 - 1); }
                        else if (FpCore::isInf(a, f2)) v = (1ull << (w2 - 1)) - 1;
                        else {
                            int ex;
                            const uint64_t mm = FpCore::mantissa(a, f2, ex);
                            v = (uint64_t)(int64_t)(ex + 63 - __builtin_clzll(mm));
                        }
                        put(r, e, s, v & mask(s));
                    }
                }
                z[zd] = r;
                return true;
            }
            if (op < 8) {  // FRINT<r>
                static constexpr int8_t rm[8] = {0, 1, 2, 3, 4, -1, -2, -3};
                if (op == 5) return undef();
                for (unsigned e = 0; e < n; e++) {
                    if (!act(m, e, sz)) continue;
                    const int k = rm[op];
                    const uint64_t a = E(zn, e);
                    put(r, e, sz, k >= 0 ? fp.roundInt(a, ft, (unsigned)k, false) : fp.roundInt(a, ft, fp.rmode(), k == -2));
                }
                z[zd] = r;
                return true;
            }
            if (op == 12 || op == 13) {  // FRECPX, FSQRT
                for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) put(r, e, sz, op == 12 ? fp.recpX(E(zn, e), ft) : fp.sqrt(E(zn, e), ft));
                z[zd] = r;
                return true;
            }
            // (destination format, source format, container size) by opc and opc2
            auto run = [&](unsigned cs, auto f) {
                for (unsigned e = 0; e < elems(cs); e++) if (act(m, e, cs)) put(r, e, cs, f(get(z[zn], e, cs)) & mask(cs));
                z[zd] = r;
                return true;
            };
            FpCore cv(c.fpcr & ~(1u << 26), c.fpsr);  // FPConvertSVE: AHP off
            if (op >= 8 && op <= 11) {  // FCVT
                const unsigned o2 = op & 3;
                if (sz == 2 && o2 == 0) return run(2, [&](uint64_t a) { return cv.convert(a & 0xffffffff, 0, 3); });
                if (sz == 2 && o2 == 1) return run(2, [&](uint64_t a) { return cv.convert(a & 0xffff, 3, 0); });
                if (sz == 3 && o2 == 0) return run(3, [&](uint64_t a) { return cv.convert(a, 1, 3); });
                if (sz == 3 && o2 == 1) return run(3, [&](uint64_t a) { return cv.convert(a & 0xffff, 3, 1); });
                if (sz == 3 && o2 == 2) return run(3, [&](uint64_t a) { return cv.convert(a, 1, 0); });
                if (sz == 3 && o2 == 3) return run(3, [&](uint64_t a) { return cv.convert(a & 0xffffffff, 0, 1); });
                return undef();
            }
            const unsigned o2 = (op >> 1) & 3;
            const bool u = op & 1;
            // (integer bits, float format, container) of the forms
            unsigned ib, ff, cs;
            const unsigned key = sz << 2 | o2;
            switch (key) {
                case 1 << 2 | 1: ib = 16, ff = 3, cs = 1; break;
                case 1 << 2 | 2: ib = 32, ff = 3, cs = 2; break;
                case 1 << 2 | 3: ib = 64, ff = 3, cs = 3; break;
                case 2 << 2 | 2: ib = 32, ff = 0, cs = 2; break;
                case 3 << 2 | 0: ib = 32, ff = 1, cs = 3; break;  // FCVTZ*: from double; *CVTF: to double
                case 3 << 2 | 2: ib = 64, ff = 0, cs = 3; break;
                case 3 << 2 | 3: ib = 64, ff = 1, cs = 3; break;
                default: return undef();
            }
            const uint64_t fm = ff == 3 ? 0xffff : ff == 0 ? 0xffffffff : ~0ull;
            if ((op >> 3) == 3) {  // FCVTZS, FCVTZU
                return run(cs, [&](uint64_t a) {
                    const uint64_t v = fp.toInt(a & fm, ff, ib, !u, 3);
                    return (!u && ib < 64) ? (uint64_t)sxt(v, ib == 16 ? 1 : 2) : v;
                });
            }
            if ((op >> 3) == 2) {  // SCVTF, UCVTF
                return run(cs, [&](uint64_t a) { return fp.fromInt(a, ib, !u, ff); });
            }
            return undef();
        }
        return undef();
    }

    // ---------------------------------------------------------------- 0x64
    if ((i & 0xffa0f800) == 0x64200000 || (i & 0xffe0f800) == 0x64a00000 || (i & 0xffe0f800) == 0x64e00000 ||
        (i & 0xffa0fc00) == 0x64202000 || (i & 0xffe0fc00) == 0x64a02000 || (i & 0xffe0fc00) == 0x64e02000) {
        // FMLA, FMLS, FMUL (indexed)
        unsigned s, idx, rm;
        if (!(i >> 23 & 1)) s = 1, idx = (i >> 22 & 1) << 2 | ((i >> 19) & 3), rm = (i >> 16) & 7;
        else if (!(i >> 22 & 1)) s = 2, idx = (i >> 19) & 3, rm = (i >> 16) & 7;
        else s = 3, idx = (i >> 20) & 1, rm = (i >> 16) & 15;
        const unsigned f2 = ftOf(s), seg = 16u >> s;
        const bool mul = i >> 13 & 1, sub = i >> 10 & 1;
        u128 r = 0;
        for (unsigned e = 0; e < elems(s); e++) {
            const uint64_t b = get(z[rm], (e / seg) * seg + idx, s);
            uint64_t a = get(z[zn], e, s);
            if (mul) put(r, e, s, fp.mul(a, b, f2));
            else {
                if (sub) a ^= 1ull << ((8u << s) - 1);
                put(r, e, s, fp.fma(get(z[zd], e, s), a, b, f2));
            }
        }
        z[zd] = r;
        return true;
    }
    if ((i & 0xffe0d800) == 0x64a08000 || (i & 0xffe0d000) == 0x64a04000) {  // FMLALB, FMLALT, FMLSLB, FMLSLT
        const bool idxd = !(i >> 15 & 1), neg = i >> 13 & 1, t = i >> 10 & 1;
        const unsigned idx = ((i >> 19) & 3) << 1 | (i >> 11 & 1), rm = idxd ? (i >> 16) & 7 : zm;
        u128 r = 0;
        for (unsigned e = 0; e < 4; e++) {
            uint64_t a = widenH(fp, get(z[zn], 2 * e + t, 1));
            const uint64_t b = widenH(fp, get(z[rm], idxd ? (e / 4) * 8 + idx : 2 * e + t, 1));
            if (neg) a ^= 0x80000000;
            put(r, e, 2, fp.fma(get(z[zd], e, 2), a, b, 0));
        }
        z[zd] = r;
        return true;
    }
    if (!sz && (i & 0xffffe000) == 0x640aa000) {  // FCVTXNT
        u128 r = z[zd];
        for (unsigned e = 0; e < 2; e++) if (act(m, e, 3)) put(r, 2 * e + 1, 2, fp.convert(get(z[zn], e, 3), 1, 0, 5));
        z[zd] = r;
        return true;
    }
    if (!sz) return undef();
    if ((i & 0xff3ee000) == 0x64008000) {  // FCADD
        const bool r270 = i >> 16 & 1;
        u128 r = z[zd];
        for (unsigned e = 0; e < n; e += 2) {
            const uint64_t ar = E(zd, e), ai = E(zd, e + 1), br = E(zn, e), bi = E(zn, e + 1);
            if (act(m, e, sz)) put(r, e, sz, fp.add(ar, r270 ? bi : bi ^ sbit, ft));
            if (act(m, e + 1, sz)) put(r, e + 1, sz, fp.add(ai, r270 ? br ^ sbit : br, ft));
        }
        z[zd] = r;
        return true;
    }
    // FCMLA: rotation rot of the pair (re, im) of n and m into the accumulator
    auto cmla = [&](u128& r, unsigned es, unsigned e, unsigned rot, uint64_t nr, uint64_t ni, uint64_t mr, uint64_t mi,
                    bool a0, bool a1) {
        const bool im = rot & 1, negR = rot == 1 || rot == 2, negI = rot >= 2;
        const unsigned f2 = ftOf(es);
        const uint64_t sb = 1ull << ((8u << es) - 1), e1 = im ? ni : nr;
        uint64_t e2a = im ? mi : mr, e2b = im ? mr : mi;
        if (negR) e2a ^= sb;
        if (negI) e2b ^= sb;
        if (a0) put(r, e, es, fp.fma(get(z[zd], e, es), e1, e2a, f2));
        if (a1) put(r, e + 1, es, fp.fma(get(z[zd], e + 1, es), e1, e2b, f2));
    };
    if ((i & 0xff208000) == 0x64000000) {  // FCMLA (vectors)
        const unsigned rot = (i >> 13) & 3;
        u128 r = z[zd];
        for (unsigned e = 0; e < n; e += 2)
            cmla(r, sz, e, rot, E(zn, e), E(zn, e + 1), E(zm, e), E(zm, e + 1), act(m, e, sz), act(m, e + 1, sz));
        z[zd] = r;
        return true;
    }
    if ((i & 0xffe0f000) == 0x64a01000 || (i & 0xffe0f000) == 0x64e01000) {  // FCMLA (indexed)
        const bool h = !(i >> 22 & 1);
        const unsigned s = h ? 1 : 2, idx = h ? (i >> 19) & 3 : (i >> 20) & 1, rm = h ? (i >> 16) & 7 : (i >> 16) & 15;
        const unsigned rot = (i >> 10) & 3, ne = elems(s), seg = 16u >> s;
        u128 r = 0;
        for (unsigned e = 0; e < ne; e += 2) {
            const unsigned b = (e / seg) * seg + 2 * idx;
            cmla(r, s, e, rot, get(z[zn], e, s), get(z[zn], e + 1, s), get(z[rm], b, s), get(z[rm], b + 1, s), true, true);
        }
        z[zd] = r;
        return true;
    }
    if ((i & 0xff38e000) == 0x64108000) {  // FADDP, FMAXNMP, FMINNMP, FMAXP, FMINP
        const unsigned op = (i >> 16) & 7;
        if (op >= 1 && op <= 3) return undef();
        // even elements: a pair of Zdn; odd elements: the same pair of Zm
        u128 r = z[zd];
        for (unsigned e = 0; e < n; e++) {
            if (!act(m, e, sz)) continue;
            const unsigned src = e & 1 ? zn : zd, k = e & ~1u;
            put(r, e, sz, pairOp(op, get(z[src], k, sz), get(z[src], k + 1, sz)));
        }
        z[zd] = r;
        return true;
    }
    if ((i & 0xffffe000) == 0x6489a000 || (i & 0xffffe000) == 0x6488a000 || (i & 0xffffe000) == 0x64cba000 ||
        (i & 0xffffe000) == 0x64caa000) {  // FCVTLT, FCVTNT
        const bool d = sz == 3, lt = i >> 16 & 1;
        const unsigned cs = d ? 3 : 2, hs = cs - 1;
        FpCore cv(c.fpcr & ~(1u << 26), c.fpsr);
        u128 r = z[zd];
        const u128 src = z[zn];
        for (unsigned e = 0; e < elems(cs); e++) {
            if (!act(m, e, cs)) continue;
            if (lt) put(r, e, cs, d ? cv.convert(get(src, 2 * e + 1, hs), 0, 1) : cv.convert(get(src, 2 * e + 1, hs), 3, 0));
            else put(r, 2 * e + 1, hs, d ? cv.convert(get(src, e, cs), 1, 0) : cv.convert(get(src, e, cs) & 0xffffffff, 0, 3));
        }
        z[zd] = r;
        return true;
    }
    return undef();
}

}  // namespace a64
}  // namespace vp
