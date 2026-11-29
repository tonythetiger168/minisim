// a64sme2.inc - FEAT_SME2 for the AArch64 processors, with a streaming
// vector length of 128 bits: ZT0 (LDR, STR, ZERO, MOVT, LUTI2, LUTI4,
// SMCR_EL1.EZT0), the multi-vector moves to and from tiles and the ZA array,
// predicate-as-counter registers (PTRUE, WHILE, PEXT, CNTP) and the
// multi-vector loads and stores, the ZA array operations on groups of two
// or four vectors (dot products, multiply-add long, FMLA, ADD), the
// multi-vector SVE-like operations, BMOPA and the two-way outer products.
// Written from the Armv9.4-A specification as published by Arm in ASL and
// translated to Sail (github.com/rems-project/sail-arm, BSD 3-Clause Clear):
// each instruction follows its decode and execute pseudocode there. Part of
// a64machine.hpp, after a64sme.inc.
#pragma once

namespace vp {
namespace a64 {

namespace sme {
// the first ZA array vector of a group of nreg vectors: (Wv + offset) MOD
// (SVL / nreg); vector r of the group is that plus r * SVL / nreg
inline unsigned zaVec(const Cpu& c, unsigned v, unsigned off, unsigned nreg) {
    return ((uint32_t)c.x[v] + off) % (SVL / nreg);
}
// CounterToPredicate: the predicate of a predicate-as-counter register,
// for nreg vectors (4 * 16 bits at most)
inline uint64_t counterPred(uint16_t pn, unsigned nreg) {
    if (!(pn & 15)) return 0;
    const unsigned sz = (unsigned)__builtin_ctz(pn & 15);  // 0 .. 3: esize 8 << sz
    const unsigned count = (pn & 0x7f) >> (sz + 1);        // pred<maxbit:sz+1>, maxbit 6
    const bool inv = pn >> 15 & 1;
    const unsigned elements = (SVL * 4) >> sz;
    uint64_t r = 0;
    for (unsigned e = 0; e < elements; e++)
        if ((e < count) != inv) r |= 1ull << (e << sz);
    return nreg == 4 ? r : r & ((1ull << (16 * nreg)) - 1);
}
// EncodePredCount
inline uint16_t encodeCount(unsigned sz, unsigned elements, unsigned count, bool inv) {
    if (!count) return 0;
    if (inv) count = elements - count;
    else if (count == elements) { count = 0; inv = true; }
    return (uint16_t)((inv ? 0x8000u : 0) | (count << (sz + 1) & 0x7fff) | 1u << sz);
}
}  // namespace sme

// a half-precision input widened exactly to single precision, flushed by FPCR.FZ16
inline uint64_t halfIn(FpCore& fp, uint32_t h) {
    if (fp.fz16() && !(h & 0x7c00) && (h & 0x3ff)) h &= 0x8000;
    return fp.convert(h, 3, 0);
}

// CheckSMEZT0Enabled after the SME / streaming checks
inline bool Machine::zt0Check(Cpu& c, uint64_t pc, bool needSm) {
    if (!smeCheck(c, pc, needSm, false)) return false;
    if (!(c.svcr & 2)) { exception(c, EC_SME, 3, pc); return false; }
    if (c.el <= 1 && !(c.smcr >> 30 & 1)) { exception(c, EC_SME, 4, pc); return false; }
    return true;
}

// the specification's decode of an SME2 instruction, with a small cache
template <size_t N, class T>
inline S2 s2find(const T (&tab)[N], uint32_t i) {
    struct Entry { uint32_t i; S2 op; };
    static thread_local Entry cache[256];
    Entry& e = cache[(i ^ i >> 8 ^ i >> 16) & 255];
    if (e.i == i) return e.op;  // entry 0 starts as {0, NONE}: right for 0 as well
    S2 op = S2::NONE;
    for (const auto& p : tab)
        if ((i & p.mask) == p.val) { op = p.op; break; }
    e = {i, op};
    return op;
}

// The SME2 instructions of the SME encoding space; true when i is one.
inline bool Machine::sme2(Cpu& c, uint32_t i, uint64_t pc) {
    using namespace sme;
    using sve::get;
    using sve::put;
    S2 op = i == 0xc0480001 ? S2::UNDEF : s2find(s2sme, i);
    if (op == S2::NONE && (i >> 24) == 0xa0) op = s2find(s2sve, i);
    if (i == 0xc0480001) {  // ZERO { ZT0 }
        if (zt0Check(c, pc, false)) memset(c.zt0, 0, 64);
        return true;
    }
    if (op == S2::NONE) return false;
    if (op == S2::UNDEF) { undefined(c, i, pc); return true; }
    auto F = [i](unsigned lo, unsigned n) { return (i >> lo) & ((1u << n) - 1); };
    auto undef = [&] { undefined(c, i, pc); return true; };
    auto xsp = [&](unsigned r) -> uint64_t { return r == 31 ? c.spRef() : c.x[r]; };
    const unsigned v = 8 + F(13, 2);  // Wv of the ZA array forms
    switch (op) {
    case S2::LDR_ZT_BR__:
    case S2::STR_ZT_BR__: {
        if (!zt0Check(c, pc, false)) return true;
        const uint64_t a = xsp(F(5, 5));
        if (op == S2::STR_ZT_BR__) {
            for (unsigned k = 0; k < 64; k += 8) {
                uint64_t x;
                memcpy(&x, c.zt0 + k, 8);
                if (!wr(c, a + k, 8, x)) return true;
            }
        } else {
            uint8_t buf[64];
            for (unsigned k = 0; k < 64; k += 8) {
                uint64_t x;
                if (!rd(c, a + k, 8, x)) return true;
                memcpy(buf + k, &x, 8);
            }
            memcpy(c.zt0, buf, 64);
        }
        return true;
    }
    case S2::MOVT_R_ZT__:
    case S2::MOVT_ZT_R__: {
        if (!zt0Check(c, pc, false)) return true;
        const unsigned off = F(12, 3), rt = F(0, 5);
        if (op == S2::MOVT_ZT_R__) {
            const uint64_t x = rt == 31 ? 0 : c.x[rt];
            memcpy(c.zt0 + off * 8, &x, 8);
        } else if (rt != 31) memcpy(&c.x[rt], c.zt0 + off * 8, 8);
        return true;
    }
    case S2::LUTI2_Z_ZTZ__: case S2::LUTI4_Z_ZTZ__: case S2::LUTI2_MZ2_ZTZ_1: case S2::LUTI4_MZ2_ZTZ_1:
    case S2::LUTI2_MZ4_ZTZ_1: case S2::LUTI4_MZ4_ZTZ_1: {
        const bool l4 = op == S2::LUTI4_Z_ZTZ__ || op == S2::LUTI4_MZ2_ZTZ_1 || op == S2::LUTI4_MZ4_ZTZ_1;
        const unsigned size = F(12, 2);
        unsigned nreg, imm, d;
        if (op == S2::LUTI2_Z_ZTZ__ || op == S2::LUTI4_Z_ZTZ__) { nreg = 1; imm = F(14, l4 ? 3 : 4); d = F(0, 5); }
        else if (op == S2::LUTI2_MZ2_ZTZ_1 || op == S2::LUTI4_MZ2_ZTZ_1) { nreg = 2; imm = F(15, l4 ? 2 : 3); d = F(1, 4) << 1; }
        else { nreg = 4; imm = F(16, l4 ? 1 : 2); d = F(2, 3) << 2; }
        if (size == 3 || (l4 && nreg == 4 && size == 0)) return undef();
        if (!zt0Check(c, pc, true)) return true;
        const unsigned esize = 8u << size, isize = l4 ? 4 : 2, elements = 128 / esize;
        const unsigned segment = imm % (esize / (isize * nreg));
        const u128 idx = c.v[F(5, 5)];
        for (unsigned r = 0; r < nreg; r++) {
            const unsigned base = (segment * nreg + r) * elements;
            u128 res = 0;
            for (unsigned e = 0; e < elements; e++) {
                const unsigned ix = (unsigned)(idx >> ((base + e) * isize)) & ((1u << isize) - 1);
                uint32_t t;
                memcpy(&t, c.zt0 + 4 * ix, 4);
                put(res, e, size, t & sve::mask(size));
            }
            c.v[d + r] = res;
        }
        return true;
    }
    // MOVA, two or four tile slices <-> vectors
    case S2::MOVA_ZA2_Z_B1: case S2::MOVA_ZA2_Z_H1: case S2::MOVA_ZA2_Z_W1: case S2::MOVA_ZA2_Z_D1:
    case S2::MOVA_ZA4_Z_B1: case S2::MOVA_ZA4_Z_H1: case S2::MOVA_ZA4_Z_W1: case S2::MOVA_ZA4_Z_D1:
    case S2::MOVA_MZ2_ZA_B1: case S2::MOVA_MZ2_ZA_H1: case S2::MOVA_MZ2_ZA_W1: case S2::MOVA_MZ2_ZA_D1:
    case S2::MOVA_MZ4_ZA_B1: case S2::MOVA_MZ4_ZA_H1: case S2::MOVA_MZ4_ZA_W1: case S2::MOVA_MZ4_ZA_D1: {
        const bool toVec = i >> 17 & 1, four = i >> 10 & 1;
        const unsigned size = F(22, 2), nreg = four ? 4 : 2, s = 12 + F(13, 2);
        const unsigned f = toVec ? F(5, 3) : F(0, 3);  // tile and offset
        // tile bits: size (two vectors) or size - 1 .. (four); the rest is the offset / nreg
        const unsigned tbits = four ? (size == 0 ? 0 : size == 1 ? 1 : size == 2 ? 2 : 3) : size;
        const unsigned obits = 3 - tbits - (four ? 1 : 0) > 3 ? 0 : 3 - tbits - (four ? 1 : 0);
        const unsigned tile = (f >> obits) & ((1u << tbits) - 1), offset = (f & ((1u << obits) - 1)) * nreg;
        const unsigned z = toVec ? (four ? F(2, 3) << 2 : F(1, 4) << 1) : (four ? F(7, 3) << 2 : F(6, 4) << 1);
        if (!smeCheck(c, pc, true, true)) return true;
        if (four && size == 3) return undef();  // four 64-bit slices: 128-bit SVL has two
        const unsigned slices = SVL >> size, eb = 1u << size;
        const uint32_t ix = (uint32_t)c.x[s];
        const unsigned sl = (ix - ix % nreg + offset) % slices;
        const bool vert = i >> 15 & 1;
        for (unsigned r = 0; r < nreg; r++)
            for (unsigned e = 0; e < slices; e++) {
                uint8_t* el = tileElem(c, size, tile, sl + r, vert, e);
                if (toVec) memcpy((uint8_t*)&c.v[z + r] + e * eb, el, eb);
                else memcpy(el, (const uint8_t*)&c.v[z + r] + e * eb, eb);
            }
        return true;
    }
    // MOVA, two or four ZA array vectors <-> vectors
    case S2::MOVA_ZA_MZ2_1: case S2::MOVA_ZA_MZ4_1: case S2::MOVA_MZ_ZA2_1: case S2::MOVA_MZ_ZA4_1: {
        const bool toVec = op == S2::MOVA_MZ_ZA2_1 || op == S2::MOVA_MZ_ZA4_1;
        const bool four = op == S2::MOVA_ZA_MZ4_1 || op == S2::MOVA_MZ_ZA4_1;
        const unsigned nreg = four ? 4 : 2, off = toVec ? F(5, 3) : F(0, 3);
        const unsigned z = toVec ? (four ? F(2, 3) << 2 : F(1, 4) << 1) : (four ? F(7, 3) << 2 : F(6, 4) << 1);
        if (!smeCheck(c, pc, true, true)) return true;
        const unsigned vec = zaVec(c, v, off, nreg), vs = SVL / nreg;
        for (unsigned r = 0; r < nreg; r++) {
            if (toVec) c.v[z + r] = c.za[vec + r * vs];
            else c.za[vec + r * vs] = c.v[z + r];
        }
        return true;
    }
    default: break;
    }
    return zaArray(c, i, pc, op);
}

// The ZA array operations on single vectors or groups of two or four
// (vgx2, vgx4): accumulate, dot products, multiply-add long.
inline bool Machine::zaArray(Cpu& c, uint32_t i, uint64_t pc, S2 op) {
    using namespace sme;
    using sve::get;
    using sve::put;
    S2P p;
    switch (op) {
    S2_ZA_FADDW S2_ZA_ADDW S2_ZA_ADDZZ S2_ZA_FMLA S2_ZA_DOT4 S2_ZA_DOT2 S2_ZA_FDOT S2_ZA_VDOT4 S2_ZA_VDOT2
    S2_ZA_FVDOT S2_ZA_MLAL S2_ZA_MLALL S2_ZA_FMLAL break;
    default: return arith2(c, i, pc, op);
    }
    if (!s2params(op, i, p)) { undefined(c, i, pc); return true; }
    if (!smeCheck(c, pc, true, true)) return true;
    const uint8_t fl = s2flags[(unsigned)op];
    const bool sgnN = fl & 1, sgnM = fl & 2, sub = fl & 4, bf = fl & 8, formV = fl & 32, formI = fl & 64;
    unsigned nreg = p.nreg ? (unsigned)p.nreg : 1;
    switch (op) { S2_ZA_VDOT4 nreg = 4; break; S2_ZA_VDOT2 S2_ZA_FVDOT nreg = 2; break; default: break; }
    const unsigned vs = SVL / nreg;
    const unsigned sz = p.esize == 64 ? 3 : p.esize == 16 ? 1 : 2;  // the accumulator elements
    unsigned vec = zaVec(c, (unsigned)p.v, (unsigned)p.offset, nreg);
    auto zn = [&](unsigned r) -> const u128& { return c.v[formV ? ((unsigned)p.n + r) % 32 : (unsigned)p.n + r]; };
    auto zm = [&](unsigned r) -> const u128& { return c.v[(formV || formI) ? (unsigned)p.m : (unsigned)p.m + r]; };
    uint32_t junk = 0;
    FpCore fp(c.fpcr | 1u << 25, junk);  // the _ZA functions: default NaN, no flags
    const unsigned ft = sz == 3 ? 1 : sz == 2 ? 0 : 3;
    auto ext = [](uint64_t x, unsigned s, bool sg) -> int64_t { return sg ? sve::sxt(x, s) : (int64_t)x; };
    switch (op) {
    S2_ZA_FADDW S2_ZA_ADDW {
        const bool fpo = op == S2::FADD_ZA_ZW_2x2 || op == S2::FADD_ZA_ZW_4x4 || op == S2::FSUB_ZA_ZW_2x2 || op == S2::FSUB_ZA_ZW_4x4;
        for (unsigned r = 0; r < nreg; r++, vec += vs) {
            u128& za = c.za[vec];
            const u128 b = c.v[(unsigned)p.m + r];
            for (unsigned e = 0; e < (SVL >> sz); e++) {
                const uint64_t x = get(za, e, sz), y = get(b, e, sz);
                put(za, e, sz, fpo ? (sub ? fp.sub(x, y, ft) : fp.add(x, y, ft)) : (sub ? x - y : x + y) & sve::mask(sz));
            }
        }
        return true;
    }
    S2_ZA_ADDZZ
        for (unsigned r = 0; r < nreg; r++, vec += vs) {
            const u128 a = zn(r), b = zm(r);
            u128 res = 0;
            for (unsigned e = 0; e < (SVL >> sz); e++) {
                const uint64_t x = get(a, e, sz), y = get(b, e, sz);
                put(res, e, sz, (sub ? x - y : x + y) & sve::mask(sz));
            }
            c.za[vec] = res;
        }
        return true;
    S2_ZA_FMLA
        for (unsigned r = 0; r < nreg; r++, vec += vs) {
            const u128 a = zn(r), b = zm(r);
            u128& za = c.za[vec];
            for (unsigned e = 0; e < (SVL >> sz); e++) {
                uint64_t x = get(a, e, sz);
                if (p.sub_op) x = fp.neg(x, ft);
                const uint64_t y = get(b, formI ? (unsigned)p.index : e, sz);
                put(za, e, sz, fp.fma(get(za, e, sz), x, y, ft));
            }
        }
        return true;
    S2_ZA_DOT4 S2_ZA_DOT2 S2_ZA_VDOT4 S2_ZA_VDOT2 {
        const bool four = op != S2::SDOT_ZA32_ZZW_2x2 && !(fl & 0) && (p.esize == 64 || true);
        (void)four;
        // ways: 4 (bytes into words, halfwords into doublewords) or 2 (halfwords into words)
        bool two = false;
        switch (op) { S2_ZA_DOT2 S2_ZA_VDOT2 two = true; break; default: break; }
        const bool vert = [&] { switch (op) { S2_ZA_VDOT4 S2_ZA_VDOT2 return true; default: return false; } }();
        const unsigned k = two ? 2 : 4, ssz = sz - (two ? 1 : 2);
        for (unsigned r = 0; r < nreg; r++, vec += vs) {
            u128& za = c.za[vec];
            u128 res = za;
            for (unsigned e = 0; e < (SVL >> sz); e++) {
                uint64_t sum = get(res, e, sz);
                for (unsigned j = 0; j < k; j++) {
                    const int64_t x = vert ? ext(get(c.v[(unsigned)p.n + j], k * e + r, ssz), ssz, sgnN)
                                           : ext(get(zn(r), k * e + j, ssz), ssz, sgnN);
                    const int64_t y = ext(get(zm(r), formI ? k * (unsigned)p.index + j : k * e + j, ssz), ssz, sgnM);
                    sum += (uint64_t)(x * y);
                }
                put(res, e, sz, sum & sve::mask(sz));
            }
            za = res;
        }
        return true;
    }
    S2_ZA_FDOT S2_ZA_FVDOT {
        const bool vert = op == S2::FVDOT_ZA_ZZi_2xi || op == S2::BFVDOT_ZA_ZZi_2xi;
        FpCore fh(c.fpcr | 1u << 25, junk);
        for (unsigned r = 0; r < nreg; r++, vec += vs) {
            u128& za = c.za[vec];
            for (unsigned e = 0; e < 4; e++) {
                uint32_t a0, a1;
                if (vert) { a0 = (uint32_t)get(c.v[(unsigned)p.n], 2 * e + r, 1); a1 = (uint32_t)get(c.v[(unsigned)p.n + 1], 2 * e + r, 1); }
                else { a0 = (uint32_t)get(zn(r), 2 * e, 1); a1 = (uint32_t)get(zn(r), 2 * e + 1, 1); }
                const unsigned s = formI ? (unsigned)p.index : e;
                const uint32_t b0 = (uint32_t)get(zm(r), 2 * s, 1), b1 = (uint32_t)get(zm(r), 2 * s + 1, 1);
                const uint32_t acc = (uint32_t)get(za, e, 2);
                put(za, e, 2, bf ? bfDotAdd(acc, a0, a1, b0, b1) : (uint32_t)fh.add(acc, fpDotH(fh, a0, a1, b0, b1), 0));
            }
        }
        return true;
    }
    S2_ZA_MLAL S2_ZA_MLALL S2_ZA_FMLAL {
        bool four = false, fpo = false;
        switch (op) { S2_ZA_MLALL four = true; break; S2_ZA_FMLAL fpo = true; break; default: break; }
        const unsigned k = four ? 4 : 2, ssz = sz - (four ? 2 : 1);
        vec -= vec % k;
        for (unsigned r = 0; r < nreg; r++, vec += vs) {
            const u128 a = zn(r), b = zm(r);
            for (unsigned j = 0; j < k; j++) {
                u128& za = c.za[vec + j];
                for (unsigned e = 0; e < (SVL >> sz); e++) {
                    const uint64_t xa = get(a, k * e + j, ssz);
                    const uint64_t yb = get(b, formI ? (unsigned)p.index : k * e + j, ssz);
                    const uint64_t acc = get(za, e, sz);
                    uint64_t res;
                    if (fpo) {
                        // FPMulAddH_ZA / BFMulAddH_ZA: the halves widened, one fused multiply-add
                        uint32_t x = (uint32_t)xa;
                        if (sub) x ^= 0x8000;
                        if (bf) res = fp.fma(acc, (uint64_t)x << 16, yb << 16, 0);
                        else res = fp.fma(acc, halfIn(fp, x), halfIn(fp, (uint32_t)yb), 0);
                    } else {
                        const uint64_t prod = (uint64_t)(ext(xa, ssz, sgnN) * ext(yb, ssz, sgnM));
                        res = sub ? acc - prod : acc + prod;
                    }
                    put(za, e, sz, res & sve::mask(sz));
                }
            }
        }
        return true;
    }
    default: break;
    }
    return false;
}

namespace sme {
// FPConvertBF: single precision to BFloat16, rounded by rmode (FpCore numbering)
inline uint32_t toBf16(FpCore& fp, uint32_t a, uint32_t& fpsr) {
    const bool sign = a >> 31;
    if (fp.fz() && !(a & 0x7f800000u) && (a & 0x7fffff)) { fpsr |= FpCore::IDC; a &= 0x80000000u; }
    if ((a & 0x7f800000u) == 0x7f800000u && (a & 0x7fffff)) {  // NaN
        if (!(a & 0x400000)) fpsr |= FpCore::IOC;
        return fp.dn() ? 0x7fc0u : (a | 0x400000) >> 16;
    }
    if ((a & 0x7fffffffu) == 0x7f800000u || !(a & 0x7fffffffu)) return a >> 16;
    const uint32_t low = a & 0xffff;
    uint32_t r = a >> 16;
    if (low) {
        fpsr |= FpCore::IXC;
        bool up;
        switch (fp.rmode()) {
        case 0: up = low > 0x8000 || (low == 0x8000 && (r & 1)); break;
        case 1: up = !sign; break;
        case 2: up = sign; break;
        default: up = false; break;
        }
        r += up;
    }
    if ((r & 0x7f80) == 0x7f80) {  // overflow
        fpsr |= FpCore::OFC | FpCore::IXC;
        const unsigned rm = fp.rmode();
        const bool toInf = rm == 0 || (rm == 1 && !sign) || (rm == 2 && sign);
        r = (sign ? 0x8000u : 0) | (toInf ? 0x7f80u : 0x7f7fu);
    }
    return r;
}
inline __int128 sat(__int128 v, unsigned bits, bool sgn) {
    const __int128 hi = sgn ? ((__int128)1 << (bits - 1)) - 1 : ((__int128)1 << bits) - 1, lo = sgn ? -hi - 1 : 0;
    return v > hi ? hi : v < lo ? lo : v;
}
}  // namespace sme

// The multi-vector operations on Z registers (no ZA), BMOPA and the
// two-way outer products, the multi-vector loads and stores.
inline bool Machine::arith2(Cpu& c, uint32_t i, uint64_t pc, S2 op) {
    using namespace sme;
    using sve::get;
    using sve::put;
    using sve::sxt;
    S2P p;
    if (!s2params(op, i, p)) { undefined(c, i, pc); return true; }
    const uint8_t fl = s2flags[(unsigned)op];
    const unsigned nreg = p.nreg ? (unsigned)p.nreg : 1;
    const unsigned sz = p.esize == 64 ? 3 : p.esize == 32 ? 2 : p.esize == 16 ? 1 : 0;
    const unsigned els = SVL >> sz;
    const unsigned ft = sz == 3 ? 1 : sz == 2 ? 0 : 3;
    auto is = [op](std::initializer_list<S2> l) { for (S2 x : l) if (x == op) return true; return false; };
    switch (op) {
    S2_MZ_MINMAX S2_MZ_RSHL S2_MZ_SQDMULH S2_MZ_ADD {
        if (!smeCheck(c, pc, true, false)) return true;
        const bool fpo = is({S2::FMAX_MZ_ZZW_2x2, S2::FMAX_MZ_ZZV_2x1, S2::FMAX_MZ_ZZW_4x4, S2::FMAX_MZ_ZZV_4x1,
                             S2::FMIN_MZ_ZZW_2x2, S2::FMIN_MZ_ZZV_2x1, S2::FMIN_MZ_ZZW_4x4, S2::FMIN_MZ_ZZV_4x1,
                             S2::FMAXNM_MZ_ZZW_2x2, S2::FMAXNM_MZ_ZZV_2x1, S2::FMAXNM_MZ_ZZW_4x4, S2::FMAXNM_MZ_ZZV_4x1,
                             S2::FMINNM_MZ_ZZW_2x2, S2::FMINNM_MZ_ZZV_2x1, S2::FMINNM_MZ_ZZW_4x4, S2::FMINNM_MZ_ZZV_4x1});
        const bool nm = is({S2::FMAXNM_MZ_ZZW_2x2, S2::FMAXNM_MZ_ZZV_2x1, S2::FMAXNM_MZ_ZZW_4x4, S2::FMAXNM_MZ_ZZV_4x1,
                            S2::FMINNM_MZ_ZZW_2x2, S2::FMINNM_MZ_ZZV_2x1, S2::FMINNM_MZ_ZZW_4x4, S2::FMINNM_MZ_ZZV_4x1});
        const bool isMax = is({S2::FMAX_MZ_ZZW_2x2, S2::FMAX_MZ_ZZV_2x1, S2::FMAX_MZ_ZZW_4x4, S2::FMAX_MZ_ZZV_4x1,
                               S2::FMAXNM_MZ_ZZW_2x2, S2::FMAXNM_MZ_ZZV_2x1, S2::FMAXNM_MZ_ZZW_4x4, S2::FMAXNM_MZ_ZZV_4x1,
                               S2::SMAX_MZ_ZZW_2x2, S2::SMAX_MZ_ZZV_2x1, S2::SMAX_MZ_ZZW_4x4, S2::SMAX_MZ_ZZV_4x1,
                               S2::UMAX_MZ_ZZW_2x2, S2::UMAX_MZ_ZZV_2x1, S2::UMAX_MZ_ZZW_4x4, S2::UMAX_MZ_ZZV_4x1});
        const bool rshl = is({S2::SRSHL_MZ_ZZW_2x2, S2::SRSHL_MZ_ZZV_2x1, S2::SRSHL_MZ_ZZW_4x4, S2::SRSHL_MZ_ZZV_4x1,
                              S2::URSHL_MZ_ZZW_2x2, S2::URSHL_MZ_ZZV_2x1, S2::URSHL_MZ_ZZW_4x4, S2::URSHL_MZ_ZZV_4x1});
        const bool qd = is({S2::SQDMULH_MZ_ZZW_2x2, S2::SQDMULH_MZ_ZZV_2x1, S2::SQDMULH_MZ_ZZW_4x4, S2::SQDMULH_MZ_ZZV_4x1});
        const bool add = is({S2::ADD_MZ_ZZV_2x1, S2::ADD_MZ_ZZV_4x1});
        const bool sg = fl & 1, multi = fl & 16;
        const unsigned w = 8u << sz;
        FpCore fp(c.fpcr, c.fpsr);
        for (unsigned r = 0; r < nreg; r++) {
            u128& d = c.v[(unsigned)p.dn + r];
            const u128 a = d, b = c.v[multi ? (unsigned)p.m + r : (unsigned)p.m];
            u128 res = 0;
            for (unsigned e = 0; e < els; e++) {
                const uint64_t x = get(a, e, sz), y = get(b, e, sz);
                uint64_t v;
                if (fpo) v = isMax ? fp.max(x, y, ft, nm) : fp.min(x, y, ft, nm);
                else if (add) v = x + y;
                else if (qd) v = (uint64_t)sat(((__int128)2 * sxt(x, sz) * sxt(y, sz)) >> w, w, true);
                else if (rshl) {
                    const __int128 xv = sg ? (__int128)sxt(x, sz) : (__int128)x;
                    const int64_t s0 = sxt(y, sz);
                    const int sh = s0 > (int64_t)w + 1 ? (int)w + 1 : s0 < -(int64_t)w - 1 ? -(int)w - 1 : (int)s0;
                    v = sh >= 0 ? (uint64_t)(xv << sh) : (uint64_t)((xv + ((__int128)1 << (-sh - 1))) >> -sh);
                } else {
                    const bool gt = sg ? sxt(x, sz) > sxt(y, sz) : x > y;
                    v = (gt == isMax) ? x : y;
                }
                put(res, e, sz, v & sve::mask(sz));
            }
            d = res;
        }
        return true;
    }
    S2_MZ_CLAMP {
        if (!smeCheck(c, pc, true, false)) return true;
        const bool fpo = is({S2::FCLAMP_MZ_ZZ_2, S2::FCLAMP_MZ_ZZ_4}), sg = is({S2::SCLAMP_MZ_ZZ_2, S2::SCLAMP_MZ_ZZ_4});
        FpCore fp(c.fpcr, c.fpsr);
        const u128 lo = c.v[(unsigned)p.n], hi = c.v[(unsigned)p.m];
        for (unsigned r = 0; r < nreg; r++) {
            u128& d = c.v[(unsigned)p.d + r];
            u128 res = 0;
            for (unsigned e = 0; e < els; e++) {
                const uint64_t a = get(lo, e, sz), b = get(hi, e, sz), x = get(d, e, sz);
                uint64_t v;
                if (fpo) v = fp.min(fp.max(a, x, ft, true), b, ft, true);
                else if (sg) { int64_t t = sxt(x, sz) < sxt(a, sz) ? sxt(a, sz) : sxt(x, sz); v = (uint64_t)(t > sxt(b, sz) ? sxt(b, sz) : t); }
                else { uint64_t t = x < a ? a : x; v = t > b ? b : t; }
                put(res, e, sz, v & sve::mask(sz));
            }
            d = res;
        }
        return true;
    }
    S2_MZ_CVTH {  // two single-precision vectors to one half / BFloat16 vector
        if (!smeCheck(c, pc, true, false)) return true;
        const bool bfo = is({S2::BFCVT_Z_MZ2__, S2::BFCVTN_Z_MZ2__}), inter = is({S2::BFCVTN_Z_MZ2__, S2::FCVTN_Z_MZ2__});
        FpCore fp(c.fpcr & ~(1u << 26), c.fpsr);  // FPConvertSVE: no alternative half precision
        u128 res = 0;
        for (unsigned k = 0; k < 2; k++)
            for (unsigned e = 0; e < 4; e++) {
                const uint32_t x = (uint32_t)get(c.v[(unsigned)p.n + k], e, 2);
                const uint64_t h = bfo ? toBf16(fp, x, c.fpsr) : fp.convert(x, 0, 3);
                put(res, inter ? 2 * e + k : 4 * k + e, 1, h & 0xffff);
            }
        c.v[(unsigned)p.d] = res;
        return true;
    }
    S2_MZ_FCVTI S2_MZ_FRINT {
        if (!smeCheck(c, pc, true, false)) return true;
        const bool toInt = is({S2::FCVTZS_MZ_Z_2, S2::FCVTZS_MZ_Z_4, S2::FCVTZU_MZ_Z_2, S2::FCVTZU_MZ_Z_4});
        const bool frint = is({S2::FRINTA_MZ_Z_2, S2::FRINTA_MZ_Z_4, S2::FRINTM_MZ_Z_2, S2::FRINTM_MZ_Z_4,
                               S2::FRINTN_MZ_Z_2, S2::FRINTN_MZ_Z_4, S2::FRINTP_MZ_Z_2, S2::FRINTP_MZ_Z_4});
        FpCore fp(c.fpcr, c.fpsr);
        const unsigned rm = p.rounding < 0 ? fp.rmode() : (unsigned)p.rounding;
        u128 out[4];
        for (unsigned r = 0; r < nreg; r++)
            for (unsigned e = 0; e < 4; e++) {
                const uint32_t x = (uint32_t)get(c.v[(unsigned)p.n + r], e, 2);
                uint64_t v;
                if (frint) v = fp.roundInt(x, 0, rm, p.exact);
                else if (toInt) v = fp.toInt(x, 0, 32, !p.is_unsigned, rm);
                else v = fp.fromInt(x, 32, !p.is_unsigned, 0);
                put(out[r], e, 2, v & 0xffffffffu);
            }
        for (unsigned r = 0; r < nreg; r++) c.v[(unsigned)p.d + r] = out[r];
        return true;
    }
    S2_MZ_UNPK {
        if (!smeCheck(c, pc, true, false)) return true;
        const unsigned hs = sz - 1;
        u128 out[4];
        for (unsigned r = 0; r < nreg / 2; r++) {
            const u128 a = c.v[(unsigned)p.n + r];
            for (unsigned k = 0; k < 2; k++)
                for (unsigned e = 0; e < els; e++) {
                    const uint64_t x = get(a, k * els + e, hs);
                    put(out[2 * r + k], e, sz, (p.is_unsigned ? x : (uint64_t)sxt(x, hs)) & sve::mask(sz));
                }
        }
        for (unsigned r = 0; r < nreg; r++) c.v[(unsigned)p.d + r] = out[r];
        return true;
    }
    S2_MZ_QRSHR S2_MZ_QCVT {
        // narrowing: two or four vectors of 2x / 4x wide elements to one vector
        const bool sveSpace = is({S2::SQRSHRN_Z_MZ2__, S2::SQRSHRUN_Z_MZ2__, S2::UQRSHRN_Z_MZ2__,
                                  S2::SQCVTN_Z_MZ2__, S2::SQCVTUN_Z_MZ2__, S2::UQCVTN_Z_MZ2__});
        if (!smeCheck(c, pc, true, false)) return true;
        const bool four = is({S2::SQRSHRN_Z_MZ4__, S2::UQRSHRN_Z_MZ4__, S2::SQRSHRUN_Z_MZ4__, S2::SQRSHR_Z_MZ4__,
                              S2::UQRSHR_Z_MZ4__, S2::SQRSHRU_Z_MZ4__, S2::SQCVTN_Z_MZ4__, S2::UQCVTN_Z_MZ4__,
                              S2::SQCVTUN_Z_MZ4__, S2::SQCVT_Z_MZ4__, S2::UQCVT_Z_MZ4__, S2::SQCVTU_Z_MZ4__});
        const bool inter = sveSpace || is({S2::SQRSHRN_Z_MZ4__, S2::UQRSHRN_Z_MZ4__, S2::SQRSHRUN_Z_MZ4__,
                                           S2::SQCVTN_Z_MZ4__, S2::UQCVTN_Z_MZ4__, S2::SQCVTUN_Z_MZ4__});
        const bool inS = !is({S2::UQRSHR_Z_MZ2__, S2::UQRSHRN_Z_MZ4__, S2::UQRSHR_Z_MZ4__, S2::UQRSHRN_Z_MZ2__,
                              S2::UQCVT_Z_MZ2__, S2::UQCVTN_Z_MZ4__, S2::UQCVT_Z_MZ4__, S2::UQCVTN_Z_MZ2__});
        const bool outS = inS && !is({S2::SQRSHRU_Z_MZ2__, S2::SQRSHRUN_Z_MZ4__, S2::SQRSHRU_Z_MZ4__, S2::SQRSHRUN_Z_MZ2__,
                                      S2::SQCVTU_Z_MZ2__, S2::SQCVTUN_Z_MZ4__, S2::SQCVTU_Z_MZ4__, S2::SQCVTUN_Z_MZ2__});
        const unsigned k = four ? 4 : 2, wsz = sz + (four ? 2 : 1), w = 8u << sz, sels = SVL >> wsz;
        const int sh = p.shift;
        u128 res = 0;
        for (unsigned r = 0; r < k; r++) {
            const u128 a = c.v[(unsigned)p.n + r];
            for (unsigned e = 0; e < sels; e++) {
                const uint64_t x = get(a, e, wsz);
                __int128 v = inS ? (__int128)sxt(x, wsz) : (__int128)x;
                if (sh > 0) v = (v + ((__int128)1 << (sh - 1))) >> sh;
                put(res, inter ? k * e + r : r * sels + e, sz, (uint64_t)sat(v, w, outS) & sve::mask(sz));
            }
        }
        c.v[(unsigned)p.d] = res;
        return true;
    }
    S2_MZ_ZIP {
        if (!smeCheck(c, pc, true, false)) return true;
        const bool zip = is({S2::ZIP_MZ_ZZ_2, S2::ZIP_MZ_ZZ_2Q, S2::ZIP_MZ_Z_4, S2::ZIP_MZ_Z_4Q});
        const bool four = is({S2::ZIP_MZ_Z_4, S2::ZIP_MZ_Z_4Q, S2::UZP_MZ_Z_4, S2::UZP_MZ_Z_4Q});
        const unsigned k = four ? 4 : 2;
        if (p.esize == 128 || SVL * 8 < (unsigned)p.esize * k) { undefined(c, i, pc); return true; }
        const unsigned grp = els / k;  // pairs or quads
        u128 src[4], out[4] = {0, 0, 0, 0};
        for (unsigned r = 0; r < k; r++) src[r] = c.v[four ? (unsigned)p.n + r : (r ? (unsigned)p.m : (unsigned)p.n)];
        for (unsigned r = 0; r < k; r++)
            for (unsigned q = 0; q < grp; q++)
                for (unsigned j = 0; j < k; j++) {
                    if (zip) put(out[r], k * q + j, sz, get(src[j], r * grp + q, sz));
                    else put(out[j], r * grp + q, sz, get(src[r], k * q + j, sz));
                }
        for (unsigned r = 0; r < k; r++) c.v[(unsigned)p.d + r] = out[r];
        return true;
    }
    S2_MZ_SEL {
        if (!smeCheck(c, pc, true, false)) return true;
        const uint64_t mask = counterPred(c.p[p.g], nreg);
        u128 out[4];
        for (unsigned r = 0; r < nreg; r++)
            for (unsigned e = 0; e < els; e++) {
                const bool on = mask >> (((r * els + e) << sz)) & 1;
                put(out[r], e, sz, get(c.v[(on ? (unsigned)p.n : (unsigned)p.m) + r], e, sz));
            }
        for (unsigned r = 0; r < nreg; r++) c.v[(unsigned)p.d + r] = out[r];
        return true;
    }
    S2_MOPA2 {
        if (!smeCheck(c, pc, true, true)) return true;
        const bool bm = is({S2::BMOPA_ZA_PP_ZZ_32, S2::BMOPS_ZA_PP_ZZ_32});
        const uint16_t m1 = c.p[p.a], m2 = c.p[p.b];
        const u128 a = c.v[(unsigned)p.n], b = c.v[(unsigned)p.m];
        for (unsigned row = 0; row < 4; row++)
            for (unsigned col = 0; col < 4; col++) {
                uint8_t* el = tileElem(c, 2, (unsigned)p.da, row, false, col);
                uint32_t acc = (uint32_t)sme::ld(el, 2);
                if (bm) {
                    if (!(sve::act(m1, row, 2) && sve::act(m2, col, 2))) continue;
                    const uint32_t v = (uint32_t)__builtin_popcount(~(uint32_t)(get(a, row, 2) ^ get(b, col, 2)));
                    acc = p.sub_op ? acc - v : acc + v;
                } else {
                    int64_t sum = 0;
                    for (unsigned k = 0; k < 2; k++) {
                        if (!(sve::act(m1, 2 * row + k, 1) && sve::act(m2, 2 * col + k, 1))) continue;
                        const uint64_t x = get(a, 2 * row + k, 1), y = get(b, 2 * col + k, 1);
                        sum += p.is_unsigned ? (int64_t)(x * y) : sxt(x, 1) * sxt(y, 1);
                    }
                    acc = p.sub_op ? acc - (uint32_t)sum : acc + (uint32_t)sum;
                }
                sme::st(el, 2, acc);
            }
        return true;
    }
    S2_MZ_LD S2_MZ_ST {
        if (!smeCheck(c, pc, true, false)) return true;
        const bool st = [&] { switch (op) { S2_MZ_ST return true; default: return false; } }();
        const bool imm = i >> 22 & 1;  // [Xn, #imm, MUL VL]
        const unsigned eb = (unsigned)p.esize / 8, ne = SVL / eb;
        const unsigned t0 = (unsigned)p.t, ts = p.tstride ? (unsigned)p.tstride : 1;
        const uint64_t mask = counterPred(c.p[p.g], nreg);
        const uint64_t base = p.n == 31 ? c.spRef() : c.x[p.n];
        const uint64_t off = imm ? (uint64_t)((int64_t)p.offset * nreg * ne) : (p.m == 31 ? 0 : c.x[p.m]);
        u128 vals[4] = {0, 0, 0, 0};
        for (unsigned r = 0; r < nreg; r++) {
            const unsigned t = (t0 + r * ts) & 31;
            for (unsigned e = 0; e < ne; e++) {
                if (!(mask >> ((r * ne + e) * eb) & 1)) continue;
                const uint64_t a = base + (off + r * ne + e) * eb;
                uint64_t v;
                if (st) {
                    v = get(c.v[t], e, sz);
                    if (!wr(c, a, eb, v)) return true;
                } else {
                    if (!rd(c, a, eb, v)) return true;
                    put(vals[r], e, sz, v);
                }
            }
        }
        if (!st)
            for (unsigned r = 0; r < nreg; r++) c.v[(t0 + r * ts) & 31] = vals[r];
        return true;
    }
    default: break;
    }
    return false;
}

// The SME2 instructions in the SVE encoding space; true when i is one.
inline bool Machine::sme2InSve(Cpu& c, uint32_t i, uint64_t pc) {
    using namespace sme;
    using sve::get;
    using sve::put;
    const S2 op = s2find(s2sve, i);
    if (op == S2::NONE) return false;
    if (op == S2::UNDEF) { undefined(c, i, pc); return true; }
    S2P p;
    if (!s2params(op, i, p)) { undefined(c, i, pc); return true; }
    if (!smeCheck(c, pc, true, false)) return true;  // no FEAT_SVE2p1: streaming mode only
    const unsigned sz = p.esize == 64 ? 3 : p.esize == 32 ? 2 : p.esize == 16 ? 1 : 0;
    switch (op) {
    S2_SV_WHILEP S2_SV_WHILEN {
        const bool pair = [&] { switch (op) { S2_SV_WHILEP return true; default: return false; } }();
        const bool dec = p.op == S2C_GT || p.op == S2C_GE;
        const unsigned els = (pair ? 2 : (unsigned)p.width) * (SVL >> sz);
        uint64_t a = c.x[p.n], b = p.m == 31 ? 0 : c.x[p.m];
        if (p.n == 31) a = 0;
        auto cond = [&](uint64_t x) {
            const bool u = p.is_unsigned;
            switch (p.op) {
            case S2C_LT: return u ? x < b : (int64_t)x < (int64_t)b;
            case S2C_LE: return u ? x <= b : (int64_t)x <= (int64_t)b;
            case S2C_GT: return u ? x > b : (int64_t)x > (int64_t)b;
            default: return u ? x >= b : (int64_t)x >= (int64_t)b;
            }
        };
        unsigned count = 0;
        for (uint64_t x = a; count < els && cond(x); x = dec ? x - 1 : x + 1) count++;
        if (pair) {  // the predicate pair: elements from the low end, or from the high end when decrementing
            uint32_t r = 0;
            for (unsigned e = 0; e < els; e++) {
                const bool on = dec ? e >= els - count : e < count;
                if (on) r |= 1u << (e << sz);
            }
            c.p[p.d0] = (uint16_t)r;
            c.p[p.d1] = (uint16_t)(r >> 16);
            // PredTest over both
            const uint32_t m = (uint32_t)sve::pmask(sz) | (uint32_t)sve::pmask(sz) << 16;
            const bool nf = r & 1, zf = !(r & m), cf = !(r >> (((els - 1) << sz)) & 1);
            c.nzcv = (uint32_t)nf << 31 | (uint32_t)zf << 30 | (uint32_t)cf << 29;
        } else {
            c.p[p.d] = encodeCount(sz, els, count, p.invert);
            const bool inv = p.invert;
            const bool nf = inv ? count == els : count != 0, zf = count == 0, cf = inv ? count == 0 : count != els;
            c.nzcv = (uint32_t)nf << 31 | (uint32_t)zf << 30 | (uint32_t)cf << 29;
        }
        return true;
    }
    S2_SV_PEXT {
        const uint64_t mask = counterPred(c.p[p.n], 4);
        const unsigned els = SVL >> sz;
        const bool pair = op == S2::PEXT_PP_RR__;
        for (unsigned k = 0; k < (pair ? 2u : 1u); k++) {
            const unsigned first = (pair ? (unsigned)p.part * 2 * els + k * els : (unsigned)p.part * els);
            uint16_t r = 0;
            for (unsigned e = 0; e < els; e++)
                if (mask >> ((first + e) << sz) & 1) r |= (uint16_t)(1u << (e << sz));
            c.p[pair ? (k ? p.d1 : p.d0) : p.d] = r;
        }
        return true;
    }
    case S2::PTRUE_PN_I__:
        c.p[p.d] = encodeCount(sz, SVL >> sz, SVL >> sz, false);
        return true;
    case S2::CNTP_R_PN__: {
        const uint64_t mask = counterPred(c.p[p.n], 4);
        const unsigned limit = (SVL >> sz) * (unsigned)p.width;
        uint64_t n = 0;
        for (unsigned e = 0; e < limit; e++) n += mask >> (e << sz) & 1;
        if (p.d != 31) c.x[p.d] = n;
        return true;
    }
    default: break;
    }
    return arith2(c, i, pc, op) || sveExtra2(c, i, pc, op);
}

// FCLAMP, BFMLSLB / BFMLSLT, the two-way FDOT, SDOT, UDOT (SVE encodings)
inline bool Machine::sveExtra2(Cpu& c, uint32_t i, uint64_t pc, S2 op) {
    using namespace sme;
    using sve::get;
    using sve::put;
    S2P p;
    s2params(op, i, p);
    FpCore fp(c.fpcr, c.fpsr);
    switch (op) {
    case S2::FCLAMP_Z_ZZ__: {
        const unsigned sz = p.esize == 64 ? 3 : p.esize == 32 ? 2 : 1, ft = sz == 3 ? 1 : sz == 2 ? 0 : 3;
        const u128 lo = c.v[p.n], hi = c.v[p.m], x = c.v[p.d];
        u128 r = 0;
        for (unsigned e = 0; e < (SVL >> sz); e++)
            put(r, e, sz, fp.min(fp.max(get(lo, e, sz), get(x, e, sz), ft, true), get(hi, e, sz), ft, true));
        c.v[p.d] = r;
        return true;
    }
    case S2::BFMLSLB_Z_ZZZ__: case S2::BFMLSLT_Z_ZZZ__: case S2::BFMLSLB_Z_ZZZi__: case S2::BFMLSLT_Z_ZZZi__: {
        const unsigned top = op == S2::BFMLSLT_Z_ZZZ__ || op == S2::BFMLSLT_Z_ZZZi__;
        const bool idx = op == S2::BFMLSLB_Z_ZZZi__ || op == S2::BFMLSLT_Z_ZZZi__;
        const u128 a = c.v[p.n], b = c.v[p.m];
        u128 r = c.v[p.da];
        for (unsigned e = 0; e < 4; e++) {
            const uint64_t x = (get(a, 2 * e + top, 1) ^ 0x8000) << 16, y = get(b, idx ? (unsigned)p.index : 2 * e + top, 1) << 16;
            put(r, e, 2, fp.fma(get(r, e, 2), x, y, 0));
        }
        c.v[p.da] = r;
        return true;
    }
    case S2::FDOT_Z_ZZZ__: case S2::FDOT_Z_ZZZi__: {
        const bool idx = op == S2::FDOT_Z_ZZZi__;
        const u128 a = c.v[p.n], b = c.v[p.m];
        u128 r = c.v[p.da];
        for (unsigned e = 0; e < 4; e++) {
            const unsigned s = idx ? (unsigned)p.index : e;
            const uint32_t d = fpDotH(fp, (uint32_t)get(a, 2 * e, 1), (uint32_t)get(a, 2 * e + 1, 1), (uint32_t)get(b, 2 * s, 1),
                                      (uint32_t)get(b, 2 * s + 1, 1));
            put(r, e, 2, fp.add(get(r, e, 2), d, 0));
        }
        c.v[p.da] = r;
        return true;
    }
    case S2::SDOT_Z32_ZZZ__: case S2::SDOT_Z32_ZZZi__: case S2::UDOT_Z32_ZZZ__: case S2::UDOT_Z32_ZZZi__: {
        const bool sg = op == S2::SDOT_Z32_ZZZ__ || op == S2::SDOT_Z32_ZZZi__, idx = op == S2::SDOT_Z32_ZZZi__ || op == S2::UDOT_Z32_ZZZi__;
        const u128 a = c.v[p.n], b = c.v[p.m];
        u128 r = c.v[p.da];
        for (unsigned e = 0; e < 4; e++) {
            uint32_t s = (uint32_t)get(r, e, 2);
            for (unsigned k = 0; k < 2; k++) {
                const uint64_t x = get(a, 2 * e + k, 1), y = get(b, idx ? 2 * (unsigned)p.index + k : 2 * e + k, 1);
                s += sg ? (uint32_t)(sve::sxt(x, 1) * sve::sxt(y, 1)) : (uint32_t)(x * y);
            }
            put(r, e, 2, s);
        }
        c.v[p.da] = r;
        return true;
    }
    default: break;
    }
    (void)pc;
    return false;
}

}  // namespace a64
}  // namespace vp
