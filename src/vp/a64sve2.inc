// a64sve2.inc - the SVE2 integer instructions, and the SVE dot products, at
// a vector length of 128 bits: multiplies (also high half, saturating
// doubling, polynomial, indexed), the widening "bottom / top" forms (long
// add, subtract, absolute difference, multiply and multiply-add, wide add
// and subtract, shift left long), the narrowing ones (add / subtract high
// half, shift right narrow, saturating extract), halving, saturating and
// rounding shifts (predicated), pairwise operations, shift-and-accumulate and
// insert, add / subtract with carry long, the three-way bitwise operations,
// XAR, interleaving EOR, complex add, multiply-add and dot product, SDOT /
// UDOT, MATCH, HISTCNT, HISTSEG, and the two-register TBL, TBX, SPLICE and
// EXT. SVE2 saturation does not set FPSR.QC.
// Part of a64machine.hpp.
#pragma once

namespace vp {
namespace a64 {

namespace sve {
// polynomial (carry-less) product of two values of w bits
inline uint64_t pmul(uint64_t a, uint64_t b, unsigned w) {
    uint64_t r = 0;
    for (unsigned k = 0; k < w; k++) if (b >> k & 1) r ^= a << k;
    return r;
}
// a rounding / saturating shift of an element by a signed amount (SRSHL ..
// UQRSHL): the result before saturation, in 128 bits
inline __int128 shiftBy(__int128 a, int sh, bool round) {
    if (sh >= 0) return sh >= 64 ? (a ? (a < 0 ? -((__int128)1 << 100) : ((__int128)1 << 100)) : 0) : a << sh;
    const int s = -sh > 100 ? 100 : -sh;
    return round ? (a + ((__int128)1 << (s - 1))) >> s : a >> s;
}
}  // namespace sve

// True when i is one of these encodings (done, or undefined).
inline bool Machine::sve2Int(Cpu& c, uint32_t i, uint64_t pc) {
    using namespace sve;
    const unsigned top = i >> 24, sz = (i >> 22) & 3, zd = i & 31, zn = (i >> 5) & 31, zm = (i >> 16) & 31;
    u128* z = c.v;
    auto undef = [&] { undefined(c, i, pc); return true; };
    auto E = [&](unsigned r, unsigned e, unsigned s) { return get(z[r], e, s); };
    auto S = [&](unsigned r, unsigned e, unsigned s) -> __int128 { return sxt(get(z[r], e, s), s); };
    auto X = [&](unsigned r, unsigned e, unsigned s, bool sgn) -> __int128 {
        return sgn ? (__int128)sxt(get(z[r], e, s), s) : (__int128)get(z[r], e, s);
    };
    bool q = false;
    auto sat = [&](__int128 v, unsigned s, bool sgn) { return sgn ? ssat(v, s, q) : usat(v, s, q); };
    const unsigned n = elems(sz), w = 8u << sz;
    const uint16_t pm = c.p[(i >> 10) & 7];

    if (top == 0x04) {
        if ((i & 0xff20e000) == 0x04206000) {  // MUL, PMUL, SMULH, UMULH, SQDMULH, SQRDMULH (vectors)
            const unsigned op = (i >> 10) & 7;
            if (op > 5 || (op == 1 && sz)) return undef();
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                const __int128 a = S(zn, e, sz), b = S(zm, e, sz);
                uint64_t v;
                switch (op) {
                    case 0: v = (uint64_t)(a * b); break;
                    case 1: v = pmul(E(zn, e, 0), E(zm, e, 0), 8); break;
                    case 2: v = (uint64_t)((a * b) >> w); break;
                    case 3: v = (uint64_t)(((unsigned __int128)E(zn, e, sz) * E(zm, e, sz)) >> w); break;
                    case 4: v = ssat((a * b) >> (w - 1), sz, q); break;
                    default: v = ssat((a * b + ((__int128)1 << (w - 2))) >> (w - 1), sz, q); break;
                }
                put(r, e, sz, v & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20f800) == 0x04203800) {  // EOR3, BCAX, BSL, BSL1N, BSL2N, NBSL
            const unsigned op = sz | (i >> 10 & 1) << 2;
            const u128 dn = z[zd], mm = z[zm], k = z[zn];
            u128 r;
            switch (op) {
                case 0: r = dn ^ mm ^ k; break;              // EOR3
                case 1: r = dn ^ (mm & ~k); break;           // BCAX
                case 4: r = (dn & k) | (mm & ~k); break;     // BSL
                case 5: r = (~dn & k) | (mm & ~k); break;    // BSL1N
                case 6: r = (dn & k) | (~mm & ~k); break;    // BSL2N
                case 7: r = ~((dn & k) | (mm & ~k)); break;  // NBSL
                default: return undef();
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20fc00) == 0x04203400) {  // XAR
            const unsigned tsz = sz << 2 | ((i >> 19) & 3);
            if (!tsz) return undef();
            const unsigned s = 31 - __builtin_clz(tsz), ew = 8u << s, sh = 2 * ew - (tsz << 3 | ((i >> 16) & 7));
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                const uint64_t x = (E(zd, e, s) ^ E(zn, e, s)) & mask(s);
                put(r, e, s, (sh % ew ? (x >> sh | x << (ew - sh)) : x) & mask(s));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff30e000) == 0x04008000) {  // SQSHL, UQSHL, SQSHLU, SRSHR, URSHR (immediate, predicated)
            const unsigned op = (i >> 16) & 15;
            if (op != 6 && op != 7 && op != 12 && op != 13 && op != 15) return false;
            const unsigned tsz = sz << 2 | ((i >> 8) & 3);
            if (!tsz) return undef();
            const unsigned s = 31 - __builtin_clz(tsz), ew = 8u << s, val = tsz << 3 | ((i >> 5) & 7);
            u128 r = z[zd];
            for (unsigned e = 0; e < elems(s); e++) {
                if (!act(pm, e, s)) continue;
                uint64_t v;
                if (op >= 12 && op <= 13) {  // rounding shift right
                    const unsigned sh = 2 * ew - val;
                    v = (uint64_t)shiftBy(X(zd, e, s, op == 12), -(int)sh, true);
                } else {
                    const unsigned sh = val - ew;
                    const bool sgnIn = op != 7, sgnOut = op == 6;
                    v = sat(X(zd, e, s, sgnIn) << sh, s, sgnOut);
                }
                put(r, e, s, v & mask(s));
            }
            z[zd] = r;
            return true;
        }
        return false;
    }

    if (top == 0x05) {
        if ((i & 0xff20fc00) == 0x05202800 || (i & 0xff20fc00) == 0x05202c00) {  // TBL (two registers), TBX
            const bool tbx = i >> 10 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                const uint64_t k = E(zm, e, sz);
                uint64_t v;
                if (!tbx) v = k < n ? E(zn, (unsigned)k, sz) : k < 2 * n ? E((zn + 1) & 31, (unsigned)(k - n), sz) : 0;
                else v = k < n ? E(zn, (unsigned)k, sz) : E(zd, e, sz);
                put(r, e, sz, v);
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff3fe000) == 0x052d8000) {  // SPLICE (constructive)
            u128 r = 0;
            unsigned k = 0;
            int first = -1, last = -1;
            for (unsigned e = 0; e < n; e++) if (act(pm, e, sz)) { if (first < 0) first = (int)e; last = (int)e; }
            if (last >= 0)
                for (int e = first; e <= last; e++) put(r, k++, sz, E(zn, (unsigned)e, sz));
            for (unsigned e = 0; k < n; e++) put(r, k++, sz, E((zn + 1) & 31, e, sz));
            z[zd] = r;
            return true;
        }
        if ((i & 0xffe0e000) == 0x05600000) {  // EXT (constructive)
            const unsigned pos = ((i >> 16) & 31) << 3 | ((i >> 10) & 7);
            uint8_t b[32];
            memcpy(b, &z[zn], 16);
            memcpy(b + 16, &z[(zn + 1) & 31], 16);
            u128 r = 0;
            memcpy(&r, b + (pos < 16 ? pos : 0), 16);
            z[zd] = r;
            return true;
        }
        return false;
    }

    if (top == 0x44) {
        if ((i & 0xff20e000) == 0x44008000) {  // shifts, halving, saturating add / subtract (predicated)
            const unsigned op = (i >> 16) & 31;
            u128 r = z[zd];
            if (op < 2 || op == 4 || op == 5) return undef();
            for (unsigned e = 0; e < n; e++) {
                if (!act(pm, e, sz)) continue;
                const bool u = op & 1;
                __int128 a = X(zd, e, sz, !u), b = X(zn, e, sz, !u);
                uint64_t v;
                if (op < 16) {  // shifts by a signed amount: 2 SRSHL .. 15 UQRSHLR
                    const bool rev = (op & 4) && op != 8 && op != 9 && op != 10 && op != 11;
                    const bool round = op == 2 || op == 3 || op == 6 || op == 7 || op == 10 || op == 11 || op == 14 || op == 15;
                    const bool satd = op >= 8;
                    const unsigned dn = rev ? zn : zd, mr = rev ? zd : zn;
                    const __int128 x = X(dn, e, sz, !u);
                    // ShiftSat(SInt(element2), esize): the whole element, limited to +-(esize + 1)
                    const int64_t s0 = sxt(E(mr, e, sz), sz);
                    const int sh = s0 > (int64_t)w + 1 ? (int)w + 1 : s0 < -(int64_t)w - 1 ? -(int)w - 1 : (int)s0;
                    const __int128 res = shiftBy(x, sh, round && sh < 0);
                    v = satd ? sat(res, sz, !u) : (uint64_t)res;
                } else if (op < 24) {  // SHADD .. UHSUBR
                    const unsigned k = (op >> 1) & 3;
                    if (k == 0) v = (uint64_t)((a + b) >> 1);
                    else if (k == 1) v = (uint64_t)((a - b) >> 1);
                    else if (k == 2) v = (uint64_t)((a + b + 1) >> 1);
                    else v = (uint64_t)((b - a) >> 1);
                } else {
                    switch (op) {
                        case 24: case 25: v = sat(a + b, sz, !u); break;
                        case 26: case 27: v = sat(a - b, sz, !u); break;
                        case 28: v = ssat(S(zd, e, sz) + (__int128)E(zn, e, sz), sz, q); break;  // SUQADD
                        case 29: v = usat((__int128)E(zd, e, sz) + S(zn, e, sz), sz, q); break;  // USQADD
                        default: v = sat(b - a, sz, !u); break;                                   // SQSUBR, UQSUBR
                    }
                }
                put(r, e, sz, v & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20e000) == 0x4400a000) {  // pairwise, SADALP / UADALP, SQABS, SQNEG, URECPE, URSQRTE
            const unsigned op = (i >> 16) & 31;
            u128 r = z[zd];
            if (op == 4 || op == 5) {  // SADALP, UADALP
                if (!sz) return undef();
                for (unsigned e = 0; e < n; e++)
                    if (act(pm, e, sz))
                        put(r, e, sz, (uint64_t)(X(zd, e, sz, false) + X(zn, 2 * e, sz - 1, op == 4) + X(zn, 2 * e + 1, sz - 1, op == 4)) & mask(sz));
            } else if (op == 8 || op == 9) {  // SQABS, SQNEG
                for (unsigned e = 0; e < n; e++)
                    if (act(pm, e, sz)) { const __int128 a = S(zn, e, sz); put(r, e, sz, ssat(op == 8 ? (a < 0 ? -a : a) : -a, sz, q)); }
            } else if (op == 0 || op == 1) {  // URECPE, URSQRTE
                if (sz != 2) return undef();
                for (unsigned e = 0; e < 4; e++)
                    if (act(pm, e, 2)) put(r, e, 2, op ? FpCore::ursqrte((uint32_t)E(zn, e, 2)) : FpCore::urecpe((uint32_t)E(zn, e, 2)));
            } else if (op == 17 || (op >= 20 && op <= 23)) {  // ADDP, SMAXP, UMAXP, SMINP, UMINP
                for (unsigned e = 0; e < n; e++) {
                    if (!act(pm, e, sz)) continue;
                    const unsigned src = e & 1 ? zn : zd, k = e & ~1u;
                    const bool sg = !(op & 1);
                    const __int128 a = X(src, k, sz, sg), b = X(src, k + 1, sz, sg);
                    const __int128 v = op == 17 ? a + b : op <= 21 ? (a > b ? a : b) : (a < b ? a : b);
                    put(r, e, sz, (uint64_t)v & mask(sz));
                }
            } else return undef();
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20f800) == 0x44007000) {  // SQRDMLAH, SQRDMLSH (vectors)
            const bool sub = i >> 10 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                const __int128 p = S(zn, e, sz) * S(zm, e, sz);
                put(r, e, sz, ssat(S(zd, e, sz) + (((sub ? -p : p) + ((__int128)1 << (w - 2))) >> (w - 1)), sz, q));
            }
            z[zd] = r;
            return true;
        }
        // indexed forms: element size, index, Zm
        auto idx3 = [&](unsigned& s, unsigned& idx, unsigned& rm) {  // .h / .s / .d by bits 23:22
            if (!(i >> 23 & 1)) s = 1, idx = (i >> 22 & 1) << 2 | ((i >> 19) & 3), rm = (i >> 16) & 7;
            else if (!(i >> 22 & 1)) s = 2, idx = (i >> 19) & 3, rm = (i >> 16) & 7;
            else s = 3, idx = (i >> 20) & 1, rm = (i >> 16) & 15;
        };
        if ((i & 0xff20f000) == 0x44200000 || (i & 0xff20f000) == 0x4420f000 || (i & 0xff20f000) == 0x44201000) {
            // MLA, MLS, SQRDMLAH, SQRDMLSH, MUL, SQDMULH, SQRDMULH (indexed)
            unsigned s, idx, rm;
            idx3(s, idx, rm);
            const unsigned op = (i >> 10) & 63, ew = 8u << s, seg = 16u >> s;
            if (op < 2) goto notMul;  // SDOT, UDOT (indexed): below
            if (op != 2 && op != 3 && op != 4 && op != 5 && op != 60 && op != 61 && op != 62) return undef();
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                const __int128 a = S(zn, e, s), b = S(rm, (e / seg) * seg + idx, s), acc = S(zd, e, s), p = a * b;
                uint64_t v;
                switch (op) {
                    case 2: v = (uint64_t)(acc + p); break;
                    case 3: v = (uint64_t)(acc - p); break;
                    case 4: v = ssat(acc + ((p + ((__int128)1 << (ew - 2))) >> (ew - 1)), s, q); break;
                    case 5: v = ssat(acc + ((-p + ((__int128)1 << (ew - 2))) >> (ew - 1)), s, q); break;
                    case 60: v = ssat(p >> (ew - 1), s, q); break;
                    case 61: v = ssat((p + ((__int128)1 << (ew - 2))) >> (ew - 1), s, q); break;
                    default: v = (uint64_t)p; break;
                }
                put(r, e, s, v & mask(s));
            }
            z[zd] = r;
            return true;
        }
    notMul:
        if ((i & 0xff20e000) == 0x44004000 || (i & 0xff20f000) == 0x44006000 || (i & 0xff20f800) == 0x44000800) {
            // SMLALB .. UMLSLT, SQDMLALB .. SQDMLSLT, SQDMLALBT, SQDMLSLBT (vectors)
            if (!sz) return undef();
            const unsigned h = sz - 1, g = (i >> 13) & 7;
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                const __int128 acc = S(zd, e, sz);
                uint64_t v;
                if (g == 2) {
                    const unsigned k = (i >> 10) & 7;
                    const bool t = k & 1, u = k >> 1 & 1, sub = k >> 2 & 1;
                    const __int128 p = X(zn, 2 * e + t, h, !u) * X(zm, 2 * e + t, h, !u);
                    v = (uint64_t)(sub ? acc - p : acc + p);
                } else {
                    bool ta, tb, sub;
                    if (g == 3) { const unsigned k = (i >> 10) & 3; ta = tb = k & 1; sub = k >> 1; }
                    else { ta = false; tb = true; sub = i >> 10 & 1; }
                    const __int128 p = ssat(2 * S(zn, 2 * e + ta, h) * S(zm, 2 * e + tb, h), sz, q);
                    const __int128 ps = sxt((uint64_t)p, sz);
                    v = ssat(sub ? acc - ps : acc + ps, sz, q);
                }
                put(r, e, sz, v & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xffa0f000) == 0x44a08000 || (i & 0xffa0f000) == 0x44a09000 || (i & 0xffa0e000) == 0x44a0a000 ||
            (i & 0xffa0e000) == 0x44a0c000 || (i & 0xffa0f000) == 0x44a0e000 || (i & 0xffa0e000) == 0x44a02000) {
            // the long multiplies and multiply-adds (indexed): .s from .h, .d from .s
            const bool d = i >> 22 & 1;
            const unsigned s = d ? 3 : 2, h = s - 1, ew = 8u << s;
            const unsigned idx = d ? ((i >> 20) & 1) << 1 | (i >> 11 & 1) : ((i >> 19) & 3) << 1 | (i >> 11 & 1);
            const unsigned rm = d ? (i >> 16) & 15 : (i >> 16) & 7, seg = 16u >> h;
            const unsigned g = (i >> 12) & 15;
            const bool t = i >> 10 & 1;
            (void)ew;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                const unsigned mi = ((2 * e) / seg) * seg + idx;
                const __int128 acc = S(zd, e, s);
                uint64_t v;
                if (g >= 8 && g <= 13) {  // SMLAL, UMLAL, SMLSL, UMLSL, SMULL, UMULL
                    const bool u = g & 1, sub = g == 10 || g == 11, mul = g >= 12;
                    const __int128 p = X(zn, 2 * e + t, h, !u) * X(rm, mi, h, !u);
                    v = (uint64_t)(mul ? p : sub ? acc - p : acc + p);
                } else if (g == 14) {  // SQDMULL
                    v = ssat(2 * S(zn, 2 * e + t, h) * S(rm, mi, h), s, q);
                } else if (g == 2 || g == 3) {  // SQDMLAL, SQDMLSL
                    const __int128 p = sxt(ssat(2 * S(zn, 2 * e + t, h) * S(rm, mi, h), s, q), s);
                    v = ssat(g == 3 ? acc - p : acc + p, s, q);
                } else return undef();
                put(r, e, s, v & mask(s));
            }
            z[zd] = r;
            return true;
        }
        // complex: (re, im) pairs
        auto cmlaOne = [&](u128& r, unsigned s, unsigned e, unsigned rot, __int128 nr, __int128 ni, __int128 mr, __int128 mi, bool sq) {
            const bool im = rot & 1, negR = rot == 1 || rot == 2, negI = rot >= 2;
            const unsigned ew = 8u << s;
            const __int128 e1 = im ? ni : nr;
            __int128 a = im ? mi : mr, b = im ? mr : mi;
            if (negR) a = -a;
            if (negI) b = -b;
            const __int128 r0 = S(zd, e, s), r1 = S(zd, e + 1, s);
            if (!sq) {
                put(r, e, s, (uint64_t)(r0 + e1 * a) & mask(s));
                put(r, e + 1, s, (uint64_t)(r1 + e1 * b) & mask(s));
            } else {
                const __int128 rnd = (__int128)1 << (ew - 2);
                put(r, e, s, ssat(r0 + ((e1 * a + rnd) >> (ew - 1)), s, q));
                put(r, e + 1, s, ssat(r1 + ((e1 * b + rnd) >> (ew - 1)), s, q));
            }
        };
        if ((i & 0xff20e000) == 0x44002000) {  // CMLA, SQRDCMLAH (vectors)
            const unsigned rot = (i >> 10) & 3;
            const bool sq = i >> 12 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < n; e += 2) cmlaOne(r, sz, e, rot, S(zn, e, sz), S(zn, e + 1, sz), S(zm, e, sz), S(zm, e + 1, sz), sq);
            z[zd] = r;
            return true;
        }
        if ((i & 0xffa0e000) == 0x44a06000) {  // CMLA, SQRDCMLAH (indexed)
            const bool s32 = i >> 22 & 1;
            const unsigned s = s32 ? 2 : 1, idx = s32 ? (i >> 20) & 1 : (i >> 19) & 3, rm = s32 ? (i >> 16) & 15 : (i >> 16) & 7;
            const unsigned rot = (i >> 10) & 3, seg = 16u >> s;
            const bool sq = i >> 12 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e += 2) {
                const unsigned b = (e / seg) * seg + 2 * idx;
                cmlaOne(r, s, e, rot, S(zn, e, s), S(zn, e + 1, s), S(rm, b, s), S(rm, b + 1, s), sq);
            }
            z[zd] = r;
            return true;
        }
        // CDOT: rot by element pairs of a quarter-size group
        auto cdot = [&](unsigned s, unsigned rot, unsigned rm, int grp) {
            const unsigned qs = s - 2;
            // 0: nr*mr - ni*mi, 90: nr*mi + ni*mr, 180: nr*mr + ni*mi, 270: nr*mi - ni*mr
        const bool selA = rot & 1, negR = false, negI = rot == 0 || rot == 3;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                __int128 res = S(zd, e, s);
                const unsigned g2 = grp < 0 ? 4 * e : ((4 * e) / (16u >> qs)) * (16u >> qs) + 4 * (unsigned)grp;
                for (unsigned k = 0; k < 2; k++) {
                    const __int128 n_r = S(zn, 4 * e + 2 * k, qs), n_i = S(zn, 4 * e + 2 * k + 1, qs);
                    const __int128 m_a = S(rm, g2 + 2 * k + selA, qs), m_b = S(rm, g2 + 2 * k + !selA, qs);
                    res = negR ? res - n_r * m_a : res + n_r * m_a;
                    res = negI ? res - n_i * m_b : res + n_i * m_b;
                }
                put(r, e, s, (uint64_t)res & mask(s));
            }
            z[zd] = r;
            return true;
        };
        if ((i & 0xffa0f000) == 0x44801000) return cdot(sz, (i >> 10) & 3, zm, -1);  // CDOT (vectors)
        if ((i & 0xffa0f000) == 0x44a04000) {  // CDOT (indexed)
            const bool d = i >> 22 & 1;
            return cdot(d ? 3 : 2, (i >> 10) & 3, d ? (i >> 16) & 15 : (i >> 16) & 7, d ? (i >> 20) & 1 : (i >> 19) & 3);
        }
        // SDOT, UDOT: four products into each element
        auto dot = [&](unsigned s, bool u, unsigned rm, int grp) {
            const unsigned qs = s - 2;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                __int128 res = X(zd, e, s, false);
                const unsigned g2 = grp < 0 ? 4 * e : ((4 * e) / (16u >> qs)) * (16u >> qs) + 4 * (unsigned)grp;
                for (unsigned k = 0; k < 4; k++) res += X(zn, 4 * e + k, qs, !u) * X(rm, g2 + k, qs, !u);
                put(r, e, s, (uint64_t)res & mask(s));
            }
            z[zd] = r;
            return true;
        };
        if ((i & 0xffa0f800) == 0x44800000) return dot(sz, i >> 10 & 1, zm, -1);  // SDOT, UDOT (vectors)
        if ((i & 0xffa0f800) == 0x44a00000) {                                     // SDOT, UDOT (indexed)
            const bool d = i >> 22 & 1;
            return dot(d ? 3 : 2, i >> 10 & 1, d ? (i >> 16) & 15 : (i >> 16) & 7, d ? (i >> 20) & 1 : (i >> 19) & 3);
        }
        return false;
    }

    if (top == 0x45) {
        if ((i & 0xff20c000) == 0x45000000 || (i & 0xff20e000) == 0x45004000 || (i & 0xff20e000) == 0x45006000) {
            // long add / subtract / absolute difference, wide add / subtract, long multiplies (vectors)
            const unsigned g = (i >> 13) & 3, k = (i >> 10) & 7;
            if (!sz) return undef();
            const unsigned h = sz - 1;
            const bool t = k & 1, u = k >> 1 & 1, sub = k >> 2 & 1;
            if (g == 1 && !sub) return undef();
            if (g == 3 && (k == 2 || k == 3) && sz != 1 && sz != 3) return undef();  // PMULL: .h, .d (.q needs SVE2-AES)
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                uint64_t v;
                if (g == 0) {
                    const __int128 a = X(zn, 2 * e + t, h, !u), b = X(zm, 2 * e + t, h, !u);
                    v = (uint64_t)(sub ? a - b : a + b);
                } else if (g == 1) {
                    const __int128 a = X(zn, 2 * e + t, h, !u), b = X(zm, 2 * e + t, h, !u);
                    v = (uint64_t)(a > b ? a - b : b - a);
                } else if (g == 2) {
                    const __int128 a = X(zn, e, sz, false), b = X(zm, 2 * e + t, h, !u);
                    v = (uint64_t)(sub ? a - b : a + b);
                } else {
                    const unsigned op = k >> 1;  // 0 SQDMULL, 1 PMULL, 2 SMULL, 3 UMULL
                    if (op == 0) v = ssat(2 * S(zn, 2 * e + t, h) * S(zm, 2 * e + t, h), sz, q);
                    else if (op == 1) v = pmul(E(zn, 2 * e + t, h) & mask(h), E(zm, 2 * e + t, h) & mask(h), 8u << h);
                    else v = (uint64_t)(X(zn, 2 * e + t, h, op == 2) * X(zm, 2 * e + t, h, op == 2));
                }
                put(r, e, sz, v & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20e000) == 0x45008000) {  // SADDLBT, SSUBLBT, SSUBLTB, EORBT, EORTB
            const unsigned k = (i >> 10) & 7;
            if (k == 4 || k == 5) {
                u128 r = z[zd];
                for (unsigned e = 0; e < n; e += 2) {
                    if (k == 4) put(r, e, sz, E(zn, e, sz) ^ E(zm, e + 1, sz));
                    else put(r, e + 1, sz, E(zn, e + 1, sz) ^ E(zm, e, sz));
                }
                z[zd] = r;
                return true;
            }
            if (!sz || (k != 0 && k != 2 && k != 3)) return undef();
            const unsigned h = sz - 1;
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                __int128 v;
                if (k == 0) v = S(zn, 2 * e, h) + S(zm, 2 * e + 1, h);
                else if (k == 2) v = S(zn, 2 * e, h) - S(zm, 2 * e + 1, h);
                else v = S(zn, 2 * e + 1, h) - S(zm, 2 * e, h);
                put(r, e, sz, (uint64_t)v & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xffa0f000) == 0x4500a000) {  // SSHLLB, SSHLLT, USHLLB, USHLLT
            const unsigned tsz = (i >> 22 & 1) << 2 | ((i >> 19) & 3);
            if (!tsz) return undef();
            const unsigned h = 31 - __builtin_clz(tsz), s = h + 1, sh = (tsz << 3 | ((i >> 16) & 7)) - (8u << h);
            const bool u = i >> 11 & 1, t = i >> 10 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) put(r, e, s, (uint64_t)(X(zn, 2 * e + t, h, !u) << sh) & mask(s));
            z[zd] = r;
            return true;
        }
        if ((i & 0xffe0fc00) == 0x4520a000) {  // HISTSEG
            u128 r = 0;
            for (unsigned e = 0; e < 16; e++) {
                unsigned cnt = 0;
                for (unsigned j = 0; j < 16; j++) cnt += E(zn, e, 0) == E(zm, j, 0);
                put(r, e, 0, cnt);
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20f800) == 0x4500d000) {  // ADCLB, ADCLT, SBCLB, SBCLT
            const unsigned s = i >> 22 & 1 ? 3 : 2;
            const bool sbc = i >> 23 & 1, t = i >> 10 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e += 2) {
                const uint64_t acc = E(zd, e, s), op = (sbc ? ~E(zn, e + t, s) : E(zn, e + t, s)) & mask(s), cy = E(zm, e + 1, s) & 1;
                const unsigned __int128 sum = (unsigned __int128)acc + op + cy;
                put(r, e, s, (uint64_t)sum & mask(s));
                put(r, e + 1, s, (uint64_t)(sum >> (8u << s)) & 1);
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff3ef800) == 0x4500d800) {  // CADD, SQCADD
            const bool sq = i >> 16 & 1, r270 = i >> 10 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < n; e += 2) {
                const __int128 ar = S(zd, e, sz), ai = S(zd, e + 1, sz), br = S(zn, e, sz), bi = S(zn, e + 1, sz);
                const __int128 re = r270 ? ar + bi : ar - bi, im = r270 ? ai - br : ai + br;
                put(r, e, sz, sq ? ssat(re, sz, q) : (uint64_t)re & mask(sz));
                put(r, e + 1, sz, sq ? ssat(im, sz, q) : (uint64_t)im & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20f000) == 0x4500c000) {  // SABALB, SABALT, UABALB, UABALT
            if (!sz) return undef();
            const unsigned h = sz - 1;
            const bool u = i >> 11 & 1, t = i >> 10 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                const __int128 a = X(zn, 2 * e + t, h, !u), b = X(zm, 2 * e + t, h, !u);
                put(r, e, sz, (E(zd, e, sz) + (uint64_t)(a > b ? a - b : b - a)) & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20f800) == 0x4500f800) {  // SABA, UABA
            const bool u = i >> 10 & 1;
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                const __int128 a = X(zn, e, sz, !u), b = X(zm, e, sz, !u);
                put(r, e, sz, (E(zd, e, sz) + (uint64_t)(a > b ? a - b : b - a)) & mask(sz));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20f000) == 0x4500e000 || (i & 0xff20f800) == 0x4500f000) {  // SSRA, USRA, SRSRA, URSRA; SRI, SLI
            const unsigned tsz = sz << 2 | ((i >> 19) & 3);
            if (!tsz) return undef();
            const unsigned s = 31 - __builtin_clz(tsz), ew = 8u << s, val = tsz << 3 | ((i >> 16) & 7), k = (i >> 10) & 3;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                const uint64_t d = E(zd, e, s);
                uint64_t v;
                if (((i >> 12) & 3) == 2) {  // SSRA, USRA, SRSRA, URSRA
                    const unsigned sh = 2 * ew - val;
                    v = d + (uint64_t)shiftBy(X(zn, e, s, !(k & 1)), -(int)sh, k & 2);
                } else if (!(k & 1)) {  // SRI
                    const unsigned sh = 2 * ew - val;
                    const uint64_t keep = sh >= ew ? mask(s) : ~(mask(s) >> sh);
                    v = (d & keep) | (sh >= ew ? 0 : (E(zn, e, s) & mask(s)) >> sh);
                } else {  // SLI
                    const unsigned sh = val - ew;
                    v = (d & ~(mask(s) << sh)) | (E(zn, e, s) << sh);
                }
                put(r, e, s, v & mask(s));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xffa0c000) == 0x45200000) {  // SHRNB .. UQRSHRNT
            const unsigned tsz = (i >> 22 & 1) << 2 | ((i >> 19) & 3);
            if (!tsz) return undef();
            const unsigned h = 31 - __builtin_clz(tsz), s = h + 1, sh = 2 * (8u << h) - (tsz << 3 | ((i >> 16) & 7));
            const unsigned k = (i >> 10) & 15;
            const bool t = k & 1, round = k >> 1 & 1;
            u128 r = t ? z[zd] : 0;
            for (unsigned e = 0; e < elems(s); e++) {
                uint64_t v;
                if (k < 4) v = usat(shiftBy(S(zn, e, s), -(int)sh, round), h, q);                 // SQSHRUN, SQRSHRUN
                else if (k < 8) v = (uint64_t)shiftBy(X(zn, e, s, false), -(int)sh, round);       // SHRN, RSHRN
                else if (k < 12) v = ssat(shiftBy(S(zn, e, s), -(int)sh, round), h, q);           // SQSHRN, SQRSHRN
                else v = usat(shiftBy(X(zn, e, s, false), -(int)sh, round), h, q);                // UQSHRN, UQRSHRN
                put(r, 2 * e + t, h, v & mask(h));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xffa7e000) == 0x45204000) {  // SQXTNB .. SQXTUNT
            const unsigned tsz = (i >> 22 & 1) << 2 | ((i >> 19) & 3);
            if (tsz != 1 && tsz != 2 && tsz != 4) return undef();
            const unsigned h = 31 - __builtin_clz(tsz), s = h + 1, k = (i >> 10) & 7;
            if (k > 5) return undef();
            const bool t = k & 1;
            u128 r = t ? z[zd] : 0;
            for (unsigned e = 0; e < elems(s); e++) {
                const unsigned op = k >> 1;  // 0 SQXTN, 1 UQXTN, 2 SQXTUN
                const uint64_t v = op == 0 ? ssat(S(zn, e, s), h, q) : op == 1 ? usat(X(zn, e, s, false), h, q) : usat(S(zn, e, s), h, q);
                put(r, 2 * e + t, h, v & mask(h));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xff20e000) == 0x45206000) {  // ADDHNB .. RSUBHNT
            if (!sz) return undef();
            const unsigned h = sz - 1, k = (i >> 10) & 7, hw = 8u << h;
            const bool t = k & 1, round = k >> 1 & 1, sub = k >> 2 & 1;
            u128 r = t ? z[zd] : 0;
            for (unsigned e = 0; e < n; e++) {
                const unsigned __int128 a = E(zn, e, sz), b = E(zm, e, sz);
                unsigned __int128 v = sub ? a - b : a + b;
                if (round) v += (unsigned __int128)1 << (hw - 1);
                put(r, 2 * e + t, h, (uint64_t)(v >> hw) & mask(h));
            }
            z[zd] = r;
            return true;
        }
        if ((i & 0xffa0e000) == 0x45208000) {  // MATCH, NMATCH
            const unsigned s = i >> 22 & 1;
            const bool neg = i >> 4 & 1;
            uint16_t res = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                if (!act(pm, e, s)) continue;
                bool f = false;
                for (unsigned j = 0; j < elems(s); j++) f |= E(zn, e, s) == E(zm, j, s);
                if (f != neg) res |= 1u << (e << s);
            }
            c.p[i & 15] = res;
            c.nzcv = predTest(pm, res, s);
            return true;
        }
        if ((i & 0xffa0e000) == 0x45a0c000) {  // HISTCNT
            const unsigned s = i >> 22 & 1 ? 3 : 2;
            u128 r = 0;
            for (unsigned e = 0; e < elems(s); e++) {
                if (!act(pm, e, s)) continue;
                unsigned cnt = 0;
                for (unsigned j = 0; j <= e; j++) cnt += act(pm, j, s) && E(zn, e, s) == E(zm, j, s);
                put(r, e, s, cnt);
            }
            z[zd] = r;
            return true;
        }
        return false;
    }
    return false;
}

}  // namespace a64
}  // namespace vp
