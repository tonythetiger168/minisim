// a64sve.inc - the Scalable Vector Extension (SVE and SVE2) for the
// AArch64 processors, with a fixed vector length of 128 bits: Z0-Z31 are
// the V registers, P0-P15 and FFR have 16 bits. Written from the Arm
// Architecture Reference Manual's descriptions and pseudocode (DDI 0487,
// the SVE chapters); the encodings were checked against an assembler.
// Part of a64machine.hpp.
#pragma once

namespace vp {
namespace a64 {

namespace sve {

constexpr unsigned VL = 16;  // bytes
inline uint64_t mask(unsigned sz) { return sz == 3 ? ~0ull : (1ull << (8u << sz)) - 1; }
inline int64_t sxt(uint64_t v, unsigned sz) {
    const unsigned s = 64 - (8u << sz);
    return (int64_t)(v << s) >> s;
}
inline uint64_t get(const u128& v, unsigned i, unsigned sz) {
    uint64_t r = 0;
    memcpy(&r, (const uint8_t*)&v + (i << sz), 1u << sz);
    return r;
}
inline void put(u128& v, unsigned i, unsigned sz, uint64_t x) { memcpy((uint8_t*)&v + (i << sz), &x, 1u << sz); }
inline unsigned elems(unsigned sz) { return VL >> sz; }
inline bool act(uint16_t p, unsigned i, unsigned sz) { return p >> (i << sz) & 1; }
// the bits of a predicate that stand for elements of size sz
inline uint16_t pmask(unsigned sz) { static constexpr uint16_t m[4] = {0xffff, 0x5555, 0x1111, 0x0101}; return m[sz]; }
// DecodePredCount
inline unsigned predCount(unsigned pat, unsigned sz) {
    const unsigned n = elems(sz);
    switch (pat) {
        case 0: { unsigned k = 1; while (k * 2 <= n) k *= 2; return k; }
        case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: return pat <= n ? pat : 0;
        case 9: case 10: case 11: case 12: case 13: { const unsigned k = 16u << (pat - 9); return k <= n ? k : 0; }
        case 29: return n - n % 4;
        case 30: return n - n % 3;
        case 31: return n;
        default: return 0;
    }
}
// PredTest: NZCV for result r under mask m (elements of size sz)
inline uint32_t predTest(uint16_t m, uint16_t r, unsigned sz) {
    m &= pmask(sz);
    r &= m;
    if (!m) return 0x6u << 28;  // Z, C
    const unsigned first = (unsigned)__builtin_ctz(m), last = 15 - (unsigned)__builtin_clz((uint32_t)m << 16);
    const bool n = r >> first & 1, z = r == 0, cy = !(r >> last & 1);
    return (uint32_t)n << 31 | (uint32_t)z << 30 | (uint32_t)cy << 29;
}
inline uint64_t ssat(__int128 v, unsigned sz, bool& sat) {
    const __int128 hi = (__int128)(mask(sz) >> 1), lo = -hi - 1;
    if (v > hi) { sat = true; return (uint64_t)hi & mask(sz); }
    if (v < lo) { sat = true; return (uint64_t)lo & mask(sz); }
    return (uint64_t)v & mask(sz);
}
inline uint64_t usat(__int128 v, unsigned sz, bool& sat) {
    if (v < 0) { sat = true; return 0; }
    if (v > (__int128)mask(sz)) { sat = true; return mask(sz); }
    return (uint64_t)v;
}
inline uint64_t lsl(uint64_t a, uint64_t sh, unsigned sz) { return sh >= (8u << sz) ? 0 : (a << sh) & mask(sz); }
inline uint64_t lsr(uint64_t a, uint64_t sh, unsigned sz) { return sh >= (8u << sz) ? 0 : (a & mask(sz)) >> sh; }
inline uint64_t asr(uint64_t a, uint64_t sh, unsigned sz) {
    const unsigned w = 8u << sz;
    return (uint64_t)(sxt(a, sz) >> (sh >= w ? w - 1 : sh)) & mask(sz);
}
inline unsigned popc(uint64_t v) { return (unsigned)__builtin_popcountll(v); }

}  // namespace sve

// SVE instructions trap by CPACR_EL1.ZEN (in streaming mode SMEN), then
// FPEN. False: trapped.
inline bool Machine::sveAllowed(Cpu& c, uint64_t pc) {
    if (c.svcr & 1) return smeAllowed(c, pc, true);  // streaming mode: SMEN instead
    const unsigned zen = (unsigned)(c.cpacr >> 16) & 3;
    if (!(zen == 3 || (zen == 1 && c.el == 1))) {
        exception(c, EC_SVE, 0, pc);
        return false;
    }
    return fpAllowed(c, pc);
}

// The SVE encoding space (bits 28:25 = 0010).
inline void Machine::sve(Cpu& c, uint32_t i, uint64_t pc) {
    using namespace sve;
    if (smeInSve(c, i, pc) || sme2InSve(c, i, pc)) return;
    if (!sveAllowed(c, pc)) return;
    const unsigned sz = (i >> 22) & 3, zd = i & 31, zn = (i >> 5) & 31, zm = (i >> 16) & 31, pg = (i >> 10) & 7;
    u128* z = c.v;
    uint16_t* p = c.p;
    const unsigned top = i >> 24;
    auto undef = [&] { undefined(c, i, pc); };
    auto xr = [&](unsigned r) { return r == 31 ? 0 : c.x[r]; };
    auto rdsp = [&](unsigned r) -> uint64_t { return r == 31 ? c.spRef() : c.x[r]; };
    auto wrx = [&](unsigned r, uint64_t v) { if (r != 31) c.x[r] = v; };
    auto wrsp = [&](unsigned r, uint64_t v) { if (r == 31) c.spRef() = v; else c.x[r] = v; };
    auto setPred = [&](unsigned d, uint16_t v, bool flags, uint16_t m, unsigned s) {
        p[d] = v;
        if (flags) c.nzcv = predTest(m, v, s);
    };
    if (sveFp(c, i, pc) || sve2Int(c, i, pc)) return;
    // the vector register as it is written: V registers are Z registers
    auto vscalar = [&](unsigned d, uint64_t v, unsigned s) { u128 r = 0; put(r, 0, s, v); z[d] = r; };

    if (top == 0x04) {
        const bool b21 = i >> 21 & 1;
        const unsigned g = (i >> 13) & 7;
        if (!b21) {
            const unsigned opc = (i >> 16) & 31;
            if (g == 0) {  // binary, predicated (destructive)
                const u128 a = z[zd], b = z[zn];
                u128 r = a;
                const unsigned n = elems(sz);
                if ((opc >= 0x14 && opc <= 0x17) && sz < 2) { undef(); return; }
                for (unsigned e = 0; e < n; e++) {
                    if (!act(p[pg], e, sz)) continue;
                    const uint64_t x = get(a, e, sz), y = get(b, e, sz);
                    const int64_t sx_ = sxt(x, sz), sy = sxt(y, sz);
                    uint64_t v;
                    switch (opc) {
                        case 0x00: v = x + y; break;
                        case 0x01: v = x - y; break;
                        case 0x03: v = y - x; break;
                        case 0x08: v = sx_ > sy ? x : y; break;
                        case 0x09: v = x > y ? x : y; break;
                        case 0x0a: v = sx_ < sy ? x : y; break;
                        case 0x0b: v = x < y ? x : y; break;
                        case 0x0c: v = (uint64_t)(sx_ > sy ? sx_ - sy : sy - sx_); break;
                        case 0x0d: v = x > y ? x - y : y - x; break;
                        case 0x10: v = x * y; break;
                        case 0x12: v = (uint64_t)(((__int128)sx_ * sy) >> (8u << sz)); break;
                        case 0x13: v = (uint64_t)(((unsigned __int128)x * y) >> (8u << sz)); break;
                        case 0x14: case 0x16: {  // SDIV, SDIVR
                            const int64_t num = opc == 0x14 ? sx_ : sy, den = opc == 0x14 ? sy : sx_;
                            v = !den ? 0 : (den == -1 ? (uint64_t)(0 - (uint64_t)num) : (uint64_t)(num / den));
                            break;
                        }
                        case 0x15: case 0x17: {  // UDIV, UDIVR
                            const uint64_t num = opc == 0x15 ? x : y, den = opc == 0x15 ? y : x;
                            v = den ? num / den : 0;
                            break;
                        }
                        case 0x18: v = x | y; break;
                        case 0x19: v = x ^ y; break;
                        case 0x1a: v = x & y; break;
                        case 0x1b: v = x & ~y; break;
                        default: undef(); return;
                    }
                    put(r, e, sz, v & mask(sz));
                }
                z[zd] = r;
                return;
            }
            if (g == 1) {  // reductions, MOVPRFX (predicated)
                const unsigned n = elems(sz);
                if (opc == 0x10 || opc == 0x11) {  // MOVPRFX zeroing / merging
                    u128 r = opc == 0x11 ? z[zd] : 0;
                    for (unsigned e = 0; e < n; e++)
                        if (act(p[pg], e, sz)) put(r, e, sz, get(z[zn], e, sz));
                    z[zd] = r;
                    return;
                }
                uint64_t acc;
                switch (opc) {
                    case 0x00: case 0x01: acc = 0; break;
                    case 0x08: acc = mask(sz) >> 1 ^ mask(sz); break;   // the smallest signed
                    case 0x09: case 0x18: case 0x19: acc = 0; break;
                    case 0x0a: acc = mask(sz) >> 1; break;
                    case 0x0b: case 0x1a: acc = mask(sz); break;
                    default: undef(); return;
                }
                if (opc == 0x00 && sz == 3) { undef(); return; }
                for (unsigned e = 0; e < n; e++) {
                    if (!act(p[pg], e, sz)) continue;
                    const uint64_t x = get(z[zn], e, sz);
                    switch (opc) {
                        case 0x00: acc += (uint64_t)sxt(x, sz); break;
                        case 0x01: acc += x; break;
                        case 0x08: if (sxt(x, sz) > sxt(acc, sz)) acc = x; break;
                        case 0x09: if (x > acc) acc = x; break;
                        case 0x0a: if (sxt(x, sz) < sxt(acc, sz)) acc = x; break;
                        case 0x0b: if (x < acc) acc = x; break;
                        case 0x18: acc |= x; break;
                        case 0x19: acc ^= x; break;
                        case 0x1a: acc &= x; break;
                    }
                }
                vscalar(zd, opc <= 1 ? acc : acc & mask(sz), opc <= 1 ? 3 : sz);
                return;
            }
            if (g == 2 || g == 3 || g == 6 || g == 7) {  // MLA, MLS; MAD, MSB
                const bool sub = g & 1, mad = g >= 6;
                u128 r = z[zd];
                for (unsigned e = 0; e < elems(sz); e++) {
                    if (!act(p[pg], e, sz)) continue;
                    // MLA Zda += Zn * Zm; MAD Zdn = Za(Zn field... ) : Zdn = Zdn * Zm + Za
                    const uint64_t a = mad ? get(z[zn], e, sz) : get(z[zd], e, sz);
                    const uint64_t prod = mad ? get(z[zd], e, sz) * get(z[zm], e, sz) : get(z[zn], e, sz) * get(z[zm], e, sz);
                    put(r, e, sz, (sub ? a - prod : a + prod) & mask(sz));
                }
                z[zd] = r;
                return;
            }
            if (g == 4) {  // shifts, predicated
                // bit 20 clear: by immediate; set: by vector (bit 19 clear) or by wide elements
                const unsigned hi2 = (i >> 20 & 1) ? 2 | ((i >> 19) & 1) : 0;
                u128 r = z[zd];
                if (hi2 == 0) {  // by immediate
                    const unsigned tsz = sz << 2 | ((i >> 8) & 3), imm3 = (i >> 5) & 7;
                    if (!tsz) { undef(); return; }
                    const unsigned s = 31 - (unsigned)__builtin_clz(tsz);
                    const unsigned w = 8u << s, v7 = (tsz << 3 | imm3);
                    const unsigned shr = 2 * w - v7, shl = v7 - w;
                    const unsigned op = (i >> 16) & 15;
                    for (unsigned e = 0; e < elems(s); e++) {
                        if (!act(p[pg], e, s)) continue;
                        const uint64_t x = get(z[zd], e, s);
                        uint64_t v;
                        bool sat = false;
                        switch (op) {
                            case 0: v = asr(x, shr, s); break;
                            case 1: v = lsr(x, shr, s); break;
                            case 3: v = lsl(x, shl, s); break;
                            case 4: {  // ASRD: rounds toward zero
                                int64_t t = sxt(x, s);
                                if (t < 0) t += (int64_t)((1ull << shr) - 1);
                                v = (uint64_t)(t >> shr) & mask(s);
                                break;
                            }
                            case 6: v = ssat((__int128)sxt(x, s) << shl, s, sat); break;           // SQSHL
                            case 7: v = usat((__int128)x << shl, s, sat); break;                    // UQSHL
                            case 12: v = (uint64_t)(((__int128)sxt(x, s) + ((__int128)1 << (shr - 1))) >> shr) & mask(s); break;  // SRSHR
                            case 13: v = (uint64_t)(((unsigned __int128)x + ((unsigned __int128)1 << (shr - 1))) >> shr) & mask(s); break;  // URSHR
                            case 15: v = usat((__int128)sxt(x, s) << shl, s, sat); break;           // SQSHLU
                            default: undef(); return;
                        }
                        put(r, e, s, v);
                    }
                    z[zd] = r;
                    return;
                }
                const bool wide = hi2 == 3;
                const unsigned op = (i >> 16) & 7;
                if (wide && sz == 3) { undef(); return; }
                for (unsigned e = 0; e < elems(sz); e++) {
                    if (!act(p[pg], e, sz)) continue;
                    uint64_t x = get(z[zd], e, sz), y;
                    if (wide) y = get(z[zn], (e << sz) >> 3, 3);
                    else y = get(z[zn], e, sz);
                    unsigned o = op;
                    if (!wide && (op & 4)) { std::swap(x, y); o &= 3; }  // the reversed forms
                    else if (wide && (op & 4)) { undef(); return; }
                    uint64_t v;
                    switch (o) {
                        case 0: v = asr(x, y, sz); break;
                        case 1: v = lsr(x, y, sz); break;
                        case 3: v = lsl(x, y, sz); break;
                        default: undef(); return;
                    }
                    put(r, e, sz, v);
                }
                z[zd] = r;
                return;
            }
            if (g == 5) {  // unary, predicated
                if ((opc >> 3) != 2 && (opc >> 3) != 3) { undef(); return; }
                const unsigned op = opc & 15;  // within 0x10 .. 0x1f
                u128 r = z[zd];
                for (unsigned e = 0; e < elems(sz); e++) {
                    if (!act(p[pg], e, sz)) continue;
                    const uint64_t x = get(z[zn], e, sz);
                    uint64_t v;
                    const unsigned w = 8u << sz;
                    switch (op) {
                        case 0x0: if (sz < 1) { undef(); return; } v = (uint64_t)sxt(x, 0); break;  // SXTB
                        case 0x1: if (sz < 1) { undef(); return; } v = x & 0xff; break;
                        case 0x2: if (sz < 2) { undef(); return; } v = (uint64_t)sxt(x, 1); break;  // SXTH
                        case 0x3: if (sz < 2) { undef(); return; } v = x & 0xffff; break;
                        case 0x4: if (sz < 3) { undef(); return; } v = (uint64_t)sxt(x, 2); break;  // SXTW
                        case 0x5: if (sz < 3) { undef(); return; } v = x & 0xffffffff; break;
                        case 0x6: v = sxt(x, sz) < 0 ? 0 - x : x; break;                           // ABS
                        case 0x7: v = 0 - x; break;                                                 // NEG
                        case 0x8: {  // CLS
                            const uint64_t t = (uint64_t)sxt(x, sz);
                            const uint64_t y = (t ^ (t << 1)) & mask(sz);
                            v = y ? (unsigned)__builtin_clzll(y) - (64 - w) : w - 1;
                            break;
                        }
                        case 0x9: v = x ? (unsigned)__builtin_clzll(x) - (64 - w) : w; break;       // CLZ
                        case 0xa: v = popc(x); break;                                               // CNT
                        case 0xb: v = x == 0; break;                                                // CNOT
                        case 0xc: if (!sz) { undef(); return; } v = x & ~(1ull << (w - 1)); break;   // FABS
                        case 0xd: if (!sz) { undef(); return; } v = x ^ (1ull << (w - 1)); break;  // FNEG
                        case 0xe: v = ~x; break;                                                    // NOT
                        default: undef(); return;
                    }
                    put(r, e, sz, v & mask(sz));
                }
                z[zd] = r;
                return;
            }
            undef();
            return;
        }
        // bit 21 set
        switch (g) {
            case 0: {  // add/sub/saturating, unpredicated
                const unsigned op = (i >> 10) & 7;
                if (op == 2 || op == 3) { undef(); return; }
                u128 r = 0;
                for (unsigned e = 0; e < elems(sz); e++) {
                    const uint64_t x = get(z[zn], e, sz), y = get(z[zm], e, sz);
                    bool sat = false;
                    uint64_t v;
                    switch (op) {
                        case 0: v = x + y; break;
                        case 1: v = x - y; break;
                        case 4: v = ssat((__int128)sxt(x, sz) + sxt(y, sz), sz, sat); break;
                        case 5: v = usat((__int128)x + y, sz, sat); break;
                        case 6: v = ssat((__int128)sxt(x, sz) - sxt(y, sz), sz, sat); break;
                        default: v = usat((__int128)x - (__int128)y, sz, sat); break;
                    }
                    put(r, e, sz, v & mask(sz));
                }
                z[zd] = r;
                return;
            }
            case 1: {
                if (((i >> 10) & 7) == 4) {  // AND, ORR, EOR, BIC (unpredicated)
                    const u128 a = z[zn], b = z[zm];
                    switch (sz) {
                        case 0: z[zd] = a & b; break;
                        case 1: z[zd] = a | b; break;
                        case 2: z[zd] = a ^ b; break;
                        default: z[zd] = a & ~b; break;
                    }
                    return;
                }
                undef();
                return;
            }
            case 2: {
                if (((i >> 12) & 1) == 0) {  // INDEX
                    const unsigned mode = (i >> 10) & 3;
                    const uint64_t base = mode & 1 ? xr(zn) : (uint64_t)(int64_t)((int32_t)(zn << 27) >> 27);
                    const uint64_t step = mode & 2 ? xr(zm) : (uint64_t)(int64_t)((int32_t)(zm << 27) >> 27);
                    u128 r = 0;
                    for (unsigned e = 0; e < elems(sz); e++) put(r, e, sz, (base + e * step) & mask(sz));
                    z[zd] = r;
                    return;
                }
                const int64_t imm = (int64_t)((uint64_t)((i >> 5) & 63) << 58) >> 58;
                if ((i & 0xfffff800) == 0x04bf5000) { wrx(zd, (uint64_t)(imm * (int64_t)VL)); return; }  // RDVL
                if ((i & 0xffa0f800) == 0x04205000) {  // ADDVL, ADDPL
                    wrsp(zd, rdsp(zm) + (uint64_t)(imm * (int64_t)((i >> 22 & 1) ? VL / 8 : VL)));
                    return;
                }
                undef();
                return;
            }
            case 3: {  // MUL, SMULH, UMULH, PMUL (unpredicated, SVE2)
                const unsigned op = (i >> 10) & 7;
                u128 r = 0;
                if (op > 3 || (op == 1 && sz)) { undef(); return; }
                for (unsigned e = 0; e < elems(sz); e++) {
                    const uint64_t x = get(z[zn], e, sz), y = get(z[zm], e, sz);
                    uint64_t v;
                    switch (op) {
                        case 0: v = x * y; break;
                        case 1: { v = 0; for (int b = 0; b < 8; b++) if (y >> b & 1) v ^= x << b; break; }
                        case 2: v = (uint64_t)(((__int128)sxt(x, sz) * sxt(y, sz)) >> (8u << sz)); break;
                        default: v = (uint64_t)(((unsigned __int128)x * y) >> (8u << sz)); break;
                    }
                    put(r, e, sz, v & mask(sz));
                }
                z[zd] = r;
                return;
            }
            case 4: {  // shifts, unpredicated: wide (bit 12 0) or by immediate
                const unsigned op = (i >> 10) & 3;
                if (op == 2) { undef(); return; }
                u128 r = 0;
                if (!(i >> 12 & 1)) {
                    if (sz == 3) { undef(); return; }
                    for (unsigned e = 0; e < elems(sz); e++) {
                        const uint64_t x = get(z[zn], e, sz), y = get(z[zm], (e << sz) >> 3, 3);
                        put(r, e, sz, op == 0 ? asr(x, y, sz) : op == 1 ? lsr(x, y, sz) : lsl(x, y, sz));
                    }
                    z[zd] = r;
                    return;
                }
                const unsigned tsz = sz << 2 | ((i >> 19) & 3), imm3 = (i >> 16) & 7;
                if (!tsz) { undef(); return; }
                const unsigned s = 31 - (unsigned)__builtin_clz(tsz), w = 8u << s, v7 = tsz << 3 | imm3;
                for (unsigned e = 0; e < elems(s); e++) {
                    const uint64_t x = get(z[zn], e, s);
                    put(r, e, s, op == 0 ? asr(x, 2 * w - v7, s) : op == 1 ? lsr(x, 2 * w - v7, s) : lsl(x, v7 - w, s));
                }
                z[zd] = r;
                return;
            }
            case 5: {
                if (((i >> 12) & 1) == 0) {  // ADR
                    const unsigned msz = (i >> 10) & 3;
                    u128 r = 0;
                    if (sz >= 2) {
                        const unsigned s = sz == 2 ? 2 : 3;
                        for (unsigned e = 0; e < elems(s); e++)
                            put(r, e, s, (get(z[zn], e, s) + (get(z[zm], e, s) << msz)) & mask(s));
                    } else {  // 64-bit elements, the offsets sign- or zero-extended from 32 bits
                        for (unsigned e = 0; e < 2; e++) {
                            const uint64_t o = get(z[zm], e, 3);
                            const uint64_t off = sz == 0 ? (uint64_t)(int64_t)(int32_t)o : (uint32_t)o;
                            put(r, e, 3, get(z[zn], e, 3) + (off << msz));
                        }
                    }
                    z[zd] = r;
                    return;
                }
                if ((i & 0xfffffc00) == 0x0420bc00) { z[zd] = z[zn]; return; }  // MOVPRFX (unpredicated)
                undef();
                return;
            }
            case 6: case 7: {  // element counts
                const unsigned pat = (i >> 5) & 31, imm = ((i >> 16) & 15) + 1;
                const uint64_t cnt = (uint64_t)predCount(pat, sz) * imm;
                const bool b20 = i >> 20 & 1;
                const unsigned sub = (i >> 10) & 3;
                if (g == 7 && !(i >> 12 & 1) && !b20) {  // CNTB .. CNTD
                    if (((i >> 10) & 3) != 0 || (i >> 11 & 1)) { undef(); return; }
                    wrx(zd, cnt);
                    return;
                }
                if (g == 7 && !(i >> 12 & 1) && b20) {  // INCB .. DECD (scalar)
                    if (i >> 11 & 1) { undef(); return; }
                    wrx(zd, (i >> 10 & 1) ? xr(zd) - cnt : xr(zd) + cnt);
                    return;
                }
                if (g == 7) {  // SQINCB .. UQDECD (scalar): bit 20 64-bit, 11 decrement, 10 unsigned
                    const bool dec = i >> 11 & 1, uns = i >> 10 & 1;
                    bool sat = false;
                    uint64_t r;
                    if (b20) {
                        const uint64_t a = xr(zd);
                        if (uns) r = usat(dec ? (__int128)a - cnt : (__int128)a + cnt, 3, sat);
                        else r = ssat(dec ? (__int128)(int64_t)a - cnt : (__int128)(int64_t)a + cnt, 3, sat);
                    } else {
                        const uint64_t a = xr(zd) & 0xffffffff;
                        if (uns) r = usat(dec ? (__int128)a - cnt : (__int128)a + cnt, 2, sat);
                        else r = (uint64_t)(int64_t)(int32_t)ssat(dec ? (__int128)(int32_t)a - cnt : (__int128)(int32_t)a + cnt, 2, sat);
                    }
                    wrx(zd, r);
                    return;
                }
                // vectors
                if (!sz) { undef(); return; }
                u128 r = z[zd];
                if (b20) {  // INCH .. DECD (vector)
                    if (i >> 11 & 1) { undef(); return; }
                    for (unsigned e = 0; e < elems(sz); e++) put(r, e, sz, ((sub & 1) ? get(r, e, sz) - cnt : get(r, e, sz) + cnt) & mask(sz));
                } else {
                    if (i >> 12 & 1) { undef(); return; }
                    const bool dec = i >> 11 & 1, uns = i >> 10 & 1;
                    for (unsigned e = 0; e < elems(sz); e++) {
                        bool sat = false;
                        const uint64_t a = get(r, e, sz);
                        const __int128 x = uns ? (__int128)a : (__int128)sxt(a, sz);
                        const __int128 y = dec ? x - (__int128)cnt : x + (__int128)cnt;
                        put(r, e, sz, uns ? usat(y, sz, sat) : ssat(y, sz, sat));
                    }
                }
                z[zd] = r;
                return;
            }
        }
        undef();
        return;
    }

    if (top == 0x05) {
        const bool b21 = i >> 21 & 1;
        const unsigned g = (i >> 13) & 7;
        if (!b21) {
            if (!(i >> 20 & 1) && ((i >> 18) & 3) == 0) {  // ORR, EOR, AND (immediate), DUPM
                uint64_t wm, tm;
                const unsigned imm13 = (i >> 5) & 0x1fff;
                if (!bitMasks(imm13 >> 12, imm13 & 63, (imm13 >> 6) & 63, true, 64, wm, tm)) { undef(); return; }
                u128 r = 0;
                for (unsigned e = 0; e < 2; e++) {
                    const uint64_t x = get(z[zd], e, 3);
                    const uint64_t v = sz == 0 ? x | wm : sz == 1 ? x ^ wm : sz == 2 ? x & wm : wm;
                    put(r, e, 3, v);
                }
                z[zd] = r;
                return;
            }
            if (((i >> 20) & 3) == 1 && !(i >> 15 & 1)) {  // CPY (immediate), MOV (immediate, predicated)
                const unsigned pgf = (i >> 16) & 15;
                const bool merge = i >> 14 & 1, sh = i >> 13 & 1;
                if (sh && !sz) { undef(); return; }
                const uint64_t imm = (uint64_t)((int64_t)(int8_t)((i >> 5) & 0xff) << (sh ? 8 : 0));
                u128 r = merge ? z[zd] : 0;
                for (unsigned e = 0; e < elems(sz); e++)
                    if (act(p[pgf], e, sz)) put(r, e, sz, imm & mask(sz));
                z[zd] = r;
                return;
            }
            undef();
            return;
        }
        // bit 21 set
        if (g == 0) {  // EXT
            const unsigned pos = ((i >> 16) & 31) << 3 | ((i >> 10) & 7);
            if (i >> 22 & 1) { undef(); return; }  // the constructive form (SVE2): below
            uint8_t b[32];
            memcpy(b, &z[zd], 16);
            memcpy(b + 16, &z[zn], 16);
            u128 r = 0;
            if (pos < 16) memcpy(&r, b + pos, 16);
            else r = z[zd];
            z[zd] = r;
            return;
        }
        if (g == 1) {
            const unsigned op = (i >> 10) & 7;
            if (op == 0) {  // DUP (indexed): imm2:tsz in bits 23:22, 20:16
                const unsigned imm7 = sz << 5 | zm, t = imm7 & 31;
                if (!t) { undef(); return; }
                const unsigned s = (unsigned)__builtin_ctz(t), idx = imm7 >> (s + 1);
                u128 r = 0;
                if (s == 4) {  // a quadword: the whole register (index 0) or zero
                    z[zd] = idx == 0 ? z[zn] : 0;
                    return;
                }
                const uint64_t v = idx < elems(s) ? get(z[zn], idx, s) : 0;
                for (unsigned e = 0; e < elems(s); e++) put(r, e, s, v);
                z[zd] = r;
                return;
            }
            if (op == 4) {  // TBL
                u128 r = 0;
                for (unsigned e = 0; e < elems(sz); e++) {
                    const uint64_t k = get(z[zm], e, sz);
                    put(r, e, sz, k < elems(sz) ? get(z[zn], (unsigned)k, sz) : 0);
                }
                z[zd] = r;
                return;
            }
            if (op == 6) {
                const unsigned o = (i >> 16) & 31;
                if (o == 0) {  // DUP (scalar)
                    const uint64_t v = rdsp(zn) & mask(sz);
                    u128 r = 0;
                    for (unsigned e = 0; e < elems(sz); e++) put(r, e, sz, v);
                    z[zd] = r;
                    return;
                }
                if (o == 4 || o == 20) {  // INSR (scalar), INSR (SIMD&FP scalar)
                    const uint64_t v = (o == 4 ? xr(zn) : get(z[zn], 0, sz)) & mask(sz);
                    u128 r = z[zd] << (8u << sz);
                    put(r, 0, sz, v);
                    z[zd] = r;
                    return;
                }
                if (o == 24) {  // REV (vector)
                    u128 r = 0;
                    const unsigned n = elems(sz);
                    for (unsigned e = 0; e < n; e++) put(r, e, sz, get(z[zn], n - 1 - e, sz));
                    z[zd] = r;
                    return;
                }
                if ((o >> 2) == 4) {  // SUNPKLO .. UUNPKHI
                    if (!sz) { undef(); return; }
                    const bool uns = o >> 1 & 1, hi = o & 1;
                    const unsigned s = sz - 1, n = elems(sz);
                    u128 r = 0;
                    for (unsigned e = 0; e < n; e++) {
                        const uint64_t x = get(z[zn], e + (hi ? n : 0), s);
                        put(r, e, sz, (uns ? x : (uint64_t)sxt(x, s)) & mask(sz));
                    }
                    z[zd] = r;
                    return;
                }
                undef();
                return;
            }
            undef();
            return;
        }
        if (g == 2) {  // predicate permutes
            const unsigned pd = i & 15, pn = (i >> 5) & 15, pm = (i >> 16) & 15;
            // the elements of a predicate are groups of 1, 2, 4 or 8 bits, moved whole
            const unsigned gb = 1u << sz;
            const uint16_t gm = (uint16_t)((1u << gb) - 1);
            auto grp = [&](uint16_t v, unsigned e) { return (uint16_t)(v >> (e * gb) & gm); };
            if (((i >> 16) & 31) == 0x14 && ((i >> 10) & 7) == 0) {  // REV (predicate)
                const unsigned n = elems(sz);
                uint16_t r = 0;
                for (unsigned e = 0; e < n; e++) r |= (uint16_t)(grp(p[pn], n - 1 - e) << (e * gb));
                p[pd] = r;
                return;
            }
            if (((i >> 17) & 15) == 8 && ((i >> 10) & 7) == 0) {  // PUNPKLO, PUNPKHI
                const bool hi = i >> 16 & 1;
                uint16_t r = 0;
                for (unsigned e = 0; e < 8; e++) if (p[pn] >> (e + (hi ? 8 : 0)) & 1) r |= 1u << (2 * e);
                p[pd] = r;
                return;
            }
            if (!(i >> 20 & 1)) {  // ZIP1 .. TRN2 (predicates)
                const unsigned op = (i >> 10) & 7;
                const unsigned n = elems(sz);
                auto bit = [&](uint16_t v, unsigned e) { return (unsigned)grp(v, e); };
                uint16_t r = 0;
                for (unsigned e = 0; e < n; e++) {
                    unsigned b;
                    switch (op) {
                        case 0: b = (e & 1) ? bit(p[pm], e / 2) : bit(p[pn], e / 2); break;
                        case 1: b = (e & 1) ? bit(p[pm], n / 2 + e / 2) : bit(p[pn], n / 2 + e / 2); break;
                        case 2: b = e < n / 2 ? bit(p[pn], 2 * e) : bit(p[pm], 2 * e - n); break;
                        case 3: b = e < n / 2 ? bit(p[pn], 2 * e + 1) : bit(p[pm], 2 * e + 1 - n); break;
                        case 4: b = (e & 1) ? bit(p[pm], e - 1) : bit(p[pn], e); break;
                        case 5: b = (e & 1) ? bit(p[pm], e) : bit(p[pn], e + 1); break;
                        default: undef(); return;
                    }
                    r |= (uint16_t)(b << (e * gb));
                }
                p[pd] = r;
                return;
            }
            undef();
            return;
        }
        if (g == 3) {  // ZIP1 .. TRN2 (vectors)
            const unsigned op = (i >> 10) & 7, n = elems(sz);
            u128 r = 0;
            for (unsigned e = 0; e < n; e++) {
                uint64_t v;
                switch (op) {
                    case 0: v = get((e & 1) ? z[zm] : z[zn], e / 2, sz); break;
                    case 1: v = get((e & 1) ? z[zm] : z[zn], n / 2 + e / 2, sz); break;
                    case 2: v = e < n / 2 ? get(z[zn], 2 * e, sz) : get(z[zm], 2 * e - n, sz); break;
                    case 3: v = e < n / 2 ? get(z[zn], 2 * e + 1, sz) : get(z[zm], 2 * e + 1 - n, sz); break;
                    case 4: v = (e & 1) ? get(z[zm], e - 1, sz) : get(z[zn], e, sz); break;
                    case 5: v = (e & 1) ? get(z[zm], e, sz) : get(z[zn], e + 1, sz); break;
                    default: undef(); return;
                }
                put(r, e, sz, v);
            }
            z[zd] = r;
            return;
        }
        if (g == 4 || g == 5) {
            const unsigned o = (i >> 16) & 31, n = elems(sz);
            const uint16_t m = p[pg];
            // the last active element, or -1
            int last = -1;
            for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) last = (int)e;
            if (g == 4 && o == 0) {  // CPY (SIMD&FP scalar), predicated
                u128 r = z[zd];
                const uint64_t v = get(z[zn], 0, sz);
                for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) put(r, e, sz, v);
                z[zd] = r;
                return;
            }
            if (g == 5 && o == 8) {  // CPY (scalar), predicated
                u128 r = z[zd];
                const uint64_t v = rdsp(zn) & mask(sz);
                for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) put(r, e, sz, v);
                z[zd] = r;
                return;
            }
            if (g == 4 && o == 1 && sz >= 2) {  // COMPACT
                u128 r = 0;
                unsigned k = 0;
                for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) put(r, k++, sz, get(z[zn], e, sz));
                z[zd] = r;
                return;
            }
            if ((g == 5 && o < 2) || (g == 4 && (o == 2 || o == 3))) {  // LASTA, LASTB: to a general register (g 5), a SIMD&FP one (g 4)
                const bool b = o & 1;
                unsigned idx;
                if (b) idx = last < 0 ? n - 1 : (unsigned)last;
                else idx = last < 0 ? 0 : ((unsigned)last + 1) % n;
                const uint64_t v = get(z[zn], idx, sz);
                if (g == 5) wrx(zd, v);
                else vscalar(zd, v, sz);
                return;
            }
            if (g == 5 && (o == 16 || o == 17)) {  // CLASTA, CLASTB (general register)
                if (last < 0) { wrx(zd, xr(zd) & mask(sz)); return; }
                const unsigned idx = (o & 1) ? (unsigned)last : ((unsigned)last + 1) % n;
                wrx(zd, get(z[zn], idx, sz));
                return;
            }
            if (g == 4 && (o == 8 || o == 9 || o == 10 || o == 11)) {  // CLASTA, CLASTB (vector, SIMD&FP scalar)
                if (last < 0) {
                    if (o >= 10) vscalar(zd, get(z[zd], 0, sz), sz);
                    return;
                }
                const unsigned idx = (o & 1) ? (unsigned)last : ((unsigned)last + 1) % n;
                const uint64_t v = get(z[zn], idx, sz);
                if (o >= 10) { vscalar(zd, v, sz); return; }
                u128 r = 0;
                for (unsigned e = 0; e < n; e++) put(r, e, sz, v);
                z[zd] = r;
                return;
            }
            if (g == 4 && o == 12) {  // SPLICE (destructive)
                u128 r = 0;
                unsigned k = 0;
                int first = -1;
                for (unsigned e = 0; e < n; e++) if (act(m, e, sz)) { if (first < 0) first = (int)e; }
                if (last >= 0)
                    for (int e = first; e <= last; e++) put(r, k++, sz, get(z[zd], (unsigned)e, sz));
                for (unsigned e = 0; k < n; e++) put(r, k++, sz, get(z[zn], e, sz));
                z[zd] = r;
                return;
            }
            if (g == 4 && (o >> 2) == 1) {  // REVB, REVH, REVW, RBIT
                const unsigned op = o & 3;
                if ((op == 0 && !sz) || (op == 1 && sz < 2) || (op == 2 && sz < 3)) { undef(); return; }
                u128 r = z[zd];
                for (unsigned e = 0; e < n; e++) {
                    if (!act(m, e, sz)) continue;
                    const uint64_t x = get(z[zn], e, sz);
                    uint64_t v = 0;
                    if (op == 3) { for (unsigned b = 0; b < (8u << sz); b++) if (x >> b & 1) v |= 1ull << ((8u << sz) - 1 - b); }
                    else {
                        // the order of the units of 1, 2 or 4 bytes inside the element reversed
                        const unsigned c_ = 1u << op, w = 1u << sz;
                        uint8_t in[8], out[8] = {};
                        memcpy(in, &x, 8);
                        const unsigned units = w / c_;
                        for (unsigned u = 0; u < units; u++) memcpy(out + u * c_, in + (units - 1 - u) * c_, c_);
                        memcpy(&v, out, 8);
                        v &= mask(sz);
                    }
                    put(r, e, sz, v);
                }
                z[zd] = r;
                return;
            }
            undef();
            return;
        }
        if (g >= 6) {  // SEL (vectors)
            const unsigned pgs = (i >> 10) & 15;
            u128 r = 0;
            for (unsigned e = 0; e < elems(sz); e++) put(r, e, sz, get(act(p[pgs], e, sz) ? z[zn] : z[zm], e, sz));
            z[zd] = r;
            return;
        }
        undef();
        return;
    }

    if (top == 0x24 || top == 0x25) {
        const unsigned pd = i & 15;
        // ccode: 0 ge/hs, 1 gt/hi, 2 eq, 3 ne, 4 lt/lo, 5 le/ls; getB: the second operand, extended
        auto compare = [&](auto getB, unsigned ccode, bool uns) {
            uint16_t r = 0;
            const uint16_t m = p[pg];
            for (unsigned e = 0; e < elems(sz); e++) {
                if (!act(m, e, sz)) continue;
                const uint64_t a = get(z[zn], e, sz);
                const __int128 x = uns ? (__int128)a : (__int128)sxt(a, sz), y = getB(e);
                bool t;
                switch (ccode) {
                    case 0: t = x >= y; break;
                    case 1: t = x > y; break;
                    case 2: t = x == y; break;
                    case 3: t = x != y; break;
                    case 4: t = x < y; break;
                    default: t = x <= y; break;
                }
                if (t) r |= 1u << (e << sz);
            }
            setPred(pd, r, true, m, sz);
        };
        auto vecU = [&](unsigned e) { return (__int128)get(z[zm], e, sz); };
        auto vecS = [&](unsigned e) { return (__int128)sxt(get(z[zm], e, sz), sz); };
        auto wideU = [&](unsigned e) { return (__int128)get(z[zm], (e << sz) >> 3, 3); };
        auto wideS = [&](unsigned e) { return (__int128)(int64_t)get(z[zm], (e << sz) >> 3, 3); };
        if (top == 0x24 && !(i >> 21 & 1)) {  // CMP<cc> (vectors and wide)
            const unsigned op = i >> 15 & 1, o2 = i >> 14 & 1, o3 = i >> 13 & 1, ne = i >> 4 & 1;
            if (op == 0 && o2 == 0 && o3 == 0) { compare(vecU, ne ? 1 : 0, true); return; }  // CMPHS, CMPHI
            if (op == 1 && o2 == 0) {
                if (!o3) compare(vecS, ne ? 1 : 0, false);                                    // CMPGE, CMPGT
                else compare(vecU, ne ? 3 : 2, true);                                         // CMPEQ, CMPNE
                return;
            }
            if (sz == 3) { undef(); return; }
            if (op == 0 && o2 == 0 && o3 == 1) { compare(wideS, ne ? 3 : 2, false); return; }  // CMPEQ, CMPNE (wide)
            if (op == 0 && o2 == 1) { compare(wideS, o3 ? (ne ? 5 : 4) : (ne ? 1 : 0), false); return; }  // GE GT LT LE (wide)
            compare(wideU, o3 ? (ne ? 5 : 4) : (ne ? 1 : 0), true);                            // HS HI LO LS (wide)
            return;
        }
        if (top == 0x24) {  // CMPHS, CMPHI, CMPLO, CMPLS (unsigned immediate)
            const __int128 imm = (i >> 14) & 127;
            const unsigned lt = i >> 13 & 1, ne = i >> 4 & 1;
            compare([&](unsigned) { return imm; }, lt ? (ne ? 5 : 4) : (ne ? 1 : 0), true);
            return;
        }
        // 0x25
        if ((i & 0xff3efc10) == 0x2518e000) {  // PTRUE, PTRUES
            const unsigned n = predCount((i >> 5) & 31, sz);
            uint16_t r = 0;
            for (unsigned e = 0; e < n; e++) r |= 1u << (e << sz);
            setPred(pd, r, i >> 16 & 1, r, sz);  // PTRUES: PredTest(result, result)
            return;
        }
        if ((i & 0xfffffff0) == 0x2518e400) { p[pd] = 0; return; }   // PFALSE
        if ((i & 0xfffffe1f) == 0x25289000) { c.ffr = p[(i >> 5) & 15]; return; }  // WRFFR
        if (i == 0x252c9000) { c.ffr = 0xffff; return; }               // SETFFR
        if ((i & 0xff20e000) == 0x25200000) {  // WHILE<cc>: bit 12 64-bit, 11 unsigned, 10 lt/le (with 4), SVE2 bit 11:10 = 10 HS/HI .. GE/GT
            const bool sf = i >> 12 & 1, u = i >> 11 & 1, lt = i >> 10 & 1, eq = i >> 4 & 1;
            const uint64_t a = xr(zn), b = xr(zm);
            // the counter wraps in 32 or 64 bits; once a comparison fails the rest are false
            const uint64_t wm = sf ? ~0ull : 0xffffffffull;
            auto val = [&](uint64_t v) -> __int128 {
                v &= wm;
                if (u) return (__int128)v;
                return sf ? (__int128)(int64_t)v : (__int128)(int32_t)(uint32_t)v;
            };
            const __int128 y = val(b);
            const unsigned n = elems(sz);
            uint16_t r = 0;
            bool on = true;
            if (lt) {  // WHILELT/LE (signed), WHILELO/LS (unsigned): counting up from element 0
                uint64_t cnt = a;
                for (unsigned e = 0; e < n; e++, cnt++) {
                    const __int128 v = val(cnt);
                    if (on && !(eq ? v <= y : v < y)) on = false;
                    if (on) r |= 1u << (e << sz);
                }
            } else {  // WHILEGE/GT (signed), WHILEHS/HI (unsigned): counting down from the last element
                uint64_t cnt = a;
                for (int e = (int)n - 1; e >= 0; e--, cnt--) {
                    const __int128 v = val(cnt);
                    if (on && !(eq ? v > y : v >= y)) on = false;
                    if (on) r |= 1u << ((unsigned)e << sz);
                }
            }
            setPred(pd, r, true, 0xffff, sz);
            return;
        }
        if ((i & 0xff20fc00) == 0x25203000) {  // WHILEWR, WHILERW
            const bool rw = i >> 4 & 1;
            const uint64_t a = xr(zn), b = xr(zm);
            // the pseudocode's unbounded integers (UInt of Xn, Xm): RW Abs(op2 - op1) DIV esize, WR (op2 - op1)
            // DIV esize rounding down; a difference below one element gives 0, all true (QEMU 8.2 gives none)
            const __int128 d = (__int128)b - (__int128)a;
            const __int128 diff = rw ? (d < 0 ? -d : d) >> sz : d >> sz;
            const unsigned n = elems(sz);
            uint16_t r = 0;
            for (unsigned e = 0; e < n; e++) {
                const bool on = rw ? (diff == 0 || diff > e) : (diff <= 0 || diff > e);
                if (on) r |= 1u << (e << sz);
            }
            setPred(pd, r, true, 0xffff, sz);
            return;
        }
        if ((i & 0xffa0fc0f) == 0x25a02000) {  // CTERMEQ, CTERMNE
            const bool sf = i >> 22 & 1, ne = i >> 4 & 1;
            uint64_t a = xr(zn), b = xr(zm);
            if (!sf) { a = (uint32_t)a; b = (uint32_t)b; }
            const bool term = ne ? a != b : a == b;
            // N: terminated; V: not terminated and C clear; Z and C kept
            const bool cy = c.nzcv >> 29 & 1;
            c.nzcv = (c.nzcv & 0x60000000u) | (uint32_t)term << 31 | (uint32_t)(!term && !cy) << 28;
            return;
        }
        if ((i & 0xff3fc200) == 0x25208000) {  // CNTP
            const unsigned pgf = (i >> 10) & 15, pn = (i >> 5) & 15;
            wrx(zd, popc(p[pgf] & p[pn] & pmask(sz)));
            return;
        }
        if ((i & 0xff38f000) == 0x25288000) {  // INCP, DECP, SQINCP .. (bit 19 1 for INC/DEC; 18 dec?)
            const unsigned pm = (i >> 5) & 15;
            const uint64_t cnt = popc(p[pm] & pmask(sz));
            // bit 18: INCP / DECP (bit 16 decrement); else saturating (bit 17 decrement, 16 unsigned)
            const unsigned op = (i >> 16) & 7, mode = (i >> 10) & 3;
            const bool plain = op >> 2 & 1;
            const bool dec = plain ? (op & 1) : (op >> 1 & 1);
            if (i >> 11 & 1) {  // scalar
                if (plain) {
                    if (mode != 2 || (op & 2)) { undef(); return; }
                    wrx(zd, dec ? xr(zd) - cnt : xr(zd) + cnt);
                    return;
                }
                const bool uns = op & 1, sf = mode & 1;
                bool sat = false;
                uint64_t r;
                if (sf) {
                    const uint64_t a = xr(zd);
                    r = uns ? usat(dec ? (__int128)a - cnt : (__int128)a + cnt, 3, sat) : ssat(dec ? (__int128)(int64_t)a - cnt : (__int128)(int64_t)a + cnt, 3, sat);
                } else {
                    const uint64_t a = xr(zd) & 0xffffffff;
                    if (uns) r = usat(dec ? (__int128)a - cnt : (__int128)a + cnt, 2, sat);
                    else r = (uint64_t)(int64_t)(int32_t)ssat(dec ? (__int128)(int32_t)a - cnt : (__int128)(int32_t)a + cnt, 2, sat);
                }
                wrx(zd, r);
                return;
            }
            if (!sz || mode) { undef(); return; }
            u128 r = z[zd];
            for (unsigned e = 0; e < elems(sz); e++) {
                const uint64_t a = get(r, e, sz);
                if (plain) { put(r, e, sz, (dec ? a - cnt : a + cnt) & mask(sz)); continue; }
                const bool uns = op & 1;
                bool sat = false;
                const __int128 x = uns ? (__int128)a : (__int128)sxt(a, sz);
                const __int128 y = dec ? x - (__int128)cnt : x + (__int128)cnt;
                put(r, e, sz, uns ? usat(y, sz, sat) : ssat(y, sz, sat));
            }
            z[zd] = r;
            return;
        }
        if ((i & 0xff38c000) == 0x2520c000 || (i & 0xff3ce000) == 0x2528c000 || (i & 0xff3fe000) == 0x2530c000 ||
            (i & 0xff3fc000) == 0x2538c000) {  // add/sub/sat (immediate), max/min (immediate), MUL (immediate), DUP (immediate)
            const unsigned grp = (i >> 19) & 3, op = (i >> 16) & 7;
            const unsigned sh = i >> 13 & 1;
            const uint64_t imm8 = (i >> 5) & 0xff;
            u128 r = 0;
            if (grp == 3) {  // DUP (immediate)
                if (sh && !sz) { undef(); return; }
                const uint64_t v = (uint64_t)((int64_t)(int8_t)imm8 << (sh ? 8 : 0)) & mask(sz);
                for (unsigned e = 0; e < elems(sz); e++) put(r, e, sz, v);
                z[zd] = r;
                return;
            }
            for (unsigned e = 0; e < elems(sz); e++) {
                const uint64_t x = get(z[zd], e, sz);
                bool sat = false;
                uint64_t v;
                if (grp == 0) {
                    if (sh && !sz) { undef(); return; }
                    const uint64_t im = imm8 << (sh ? 8 : 0);
                    switch (op) {
                        case 0: v = x + im; break;
                        case 1: v = x - im; break;
                        case 3: v = im - x; break;
                        case 4: v = ssat((__int128)sxt(x, sz) + (__int128)im, sz, sat); break;
                        case 5: v = usat((__int128)x + im, sz, sat); break;
                        case 6: v = ssat((__int128)sxt(x, sz) - (__int128)im, sz, sat); break;
                        case 7: v = usat((__int128)x - (__int128)im, sz, sat); break;
                        default: undef(); return;
                    }
                } else if (grp == 1) {
                    if (sh) { undef(); return; }
                    const int64_t si = (int8_t)imm8;
                    switch (op) {
                        case 0: v = sxt(x, sz) > si ? x : (uint64_t)si; break;
                        case 1: v = x > imm8 ? x : imm8; break;
                        case 2: v = sxt(x, sz) < si ? x : (uint64_t)si; break;
                        case 3: v = x < imm8 ? x : imm8; break;
                        default: undef(); return;
                    }
                } else {
                    if (op || sh) { undef(); return; }
                    v = x * (uint64_t)(int64_t)(int8_t)imm8;
                }
                put(r, e, sz, v & mask(sz));
            }
            z[zd] = r;
            return;
        }
        if (!(i >> 21 & 1) && !(i >> 14 & 1)) {  // CMP<cc> (signed immediate)
            const __int128 imm = (int32_t)(((i >> 16) & 31) << 27) >> 27;
            const unsigned op = i >> 15 & 1, o2 = i >> 13 & 1, ne = i >> 4 & 1;
            unsigned cc;
            if (op == 0) cc = o2 ? (ne ? 5 : 4) : (ne ? 1 : 0);
            else { if (o2) { undef(); return; } cc = ne ? 3 : 2; }
            compare([&](unsigned) { return imm; }, cc, false);
            return;
        }
        if (!(i >> 21 & 1) && ((i >> 14) & 3) == 1) {  // predicate logical, BRKA/B, BRKN
            const unsigned pgl = (i >> 10) & 15, pn = (i >> 5) & 15, pm = (i >> 16) & 15;
            const bool s = i >> 22 & 1;
            if ((i >> 20 & 1) == 0) {  // AND .. NAND, SEL
                const unsigned op = i >> 23 & 1, o2 = i >> 9 & 1, o3 = i >> 4 & 1;
                const uint16_t g_ = p[pgl], a = p[pn], b = p[pm];
                uint16_t r;
                switch (op << 2 | o2 << 1 | o3) {
                    case 0: r = a & b & g_; break;
                    case 1: r = a & ~b & g_; break;
                    case 2: r = (a ^ b) & g_; break;
                    case 3: if (s) { undef(); return; } r = (a & g_) | (b & ~g_); break;
                    case 4: r = (a | b) & g_; break;
                    case 5: r = (a | ~b) & g_; break;
                    case 6: r = ~(a | b) & g_; break;
                    default: r = ~(a & b) & g_; break;
                }
                setPred(pd, r, s, g_, 0);
                return;
            }
            if (((i >> 16) & 15) == 0) {  // BRKA, BRKB (bit 23), merging (bit 4), flags (bit 22)
                const bool b = i >> 23 & 1, merge = i >> 4 & 1;
                if (merge && s) { undef(); return; }
                const uint16_t g_ = p[pgl], a = p[pn];
                uint16_t r = 0;
                bool brk = false;
                for (unsigned e = 0; e < 16; e++) {
                    const bool on = g_ >> e & 1;
                    if (on) {
                        const bool el = a >> e & 1;
                        if (b) { if (el) brk = true; if (!brk) r |= 1u << e; }
                        else { if (!brk) r |= 1u << e; if (el) brk = true; }
                    } else if (merge) r |= p[pd] & (1u << e);
                }
                setPred(pd, r, s, g_, 0);
                return;
            }
            if (((i >> 16) & 15) == 8 && !(i >> 23 & 1) && !(i >> 4 & 1) && !(i >> 9 & 1)) {  // BRKN
                const uint16_t g_ = p[pgl];
                // the last active element of Pn: true keeps Pdm, else all false
                int last = -1;
                for (unsigned e = 0; e < 16; e++) if (g_ >> e & 1) last = (int)e;
                const bool t = last >= 0 && (p[pn] >> last & 1);
                const uint16_t r = t ? p[pd] : 0;
                setPred(pd, r, s, 0xffff, 0);
                return;
            }
            undef();
            return;
        }
        if (!(i >> 21 & 1) && ((i >> 14) & 3) == 3) {  // BRKPA, BRKPB, PFIRST, PNEXT, PTEST, RDFFR(S)
            const unsigned pgl = (i >> 10) & 15, pn = (i >> 5) & 15, pm = (i >> 16) & 15;
            if (!(i >> 20 & 1) && !(i >> 9 & 1)) {  // BRKPA, BRKPB
                const bool s = i >> 22 & 1, b = i >> 4 & 1;
                if (i >> 23 & 1) { undef(); return; }
                const uint16_t g_ = p[pgl];
                int last = -1;
                for (unsigned e = 0; e < 16; e++) if (g_ >> e & 1) last = (int)e;
                bool brk = !(last >= 0 && (p[pn] >> last & 1));
                uint16_t r = 0;
                for (unsigned e = 0; e < 16; e++) {
                    if (!(g_ >> e & 1)) continue;
                    const bool el = p[pm] >> e & 1;
                    if (b) { if (el) brk = true; if (!brk) r |= 1u << e; }
                    else { if (!brk) r |= 1u << e; if (el) brk = true; }
                }
                setPred(pd, r, s, g_, 0);
                return;
            }
            if ((i & 0xffffc21f) == 0x2550c000) {  // PTEST
                c.nzcv = predTest(p[pgl], p[pn], 0);
                return;
            }
            if ((i & 0xfffffe10) == 0x2558c000) {  // PFIRST
                const uint16_t g_ = p[pn];
                uint16_t r = p[pd];
                if (g_) r |= 1u << __builtin_ctz(g_);
                setPred(pd, r, true, g_, 0);
                return;
            }
            if ((i & 0xff3ffe10) == 0x2519c400) {  // PNEXT
                const uint16_t g_ = p[pn] & pmask(sz);
                int prev = -1;
                for (int e = 15; e >= 0; e--) if (p[pd] >> e & 1 && (pmask(sz) >> e & 1)) { prev = e; break; }
                uint16_t r = 0;
                for (int e = prev + 1; e < 16; e++) if (g_ >> e & 1) { r = (uint16_t)(1u << e); break; }
                setPred(pd, r, true, g_, sz);
                return;
            }
            if ((i & 0xffbffe10) == 0x2518f000) {  // RDFFR(S), predicated
                const uint16_t g_ = p[pn];
                setPred(pd, c.ffr & g_, i >> 22 & 1, g_, 0);
                return;
            }
            if ((i & 0xfffffff0) == 0x2519f000) { p[pd] = c.ffr; return; }  // RDFFR
            undef();
            return;
        }
        undef();
        return;
    }

    if (top == 0x85 || top == 0xe5) {
        // LDR, STR (vector, predicate)
        if ((i & 0xffc0e000) == 0x85804000 || (i & 0xffc0e010) == 0x85800000 || (i & 0xffc0e000) == 0xe5804000 ||
            (i & 0xffc0e010) == 0xe5800000) {
            const bool st = top == 0xe5, vec = i >> 14 & 1;
            const int64_t imm9 = (int64_t)((uint64_t)(((i >> 16) & 63) << 3 | ((i >> 10) & 7)) << 55) >> 55;
            const unsigned nb = vec ? VL : VL / 8;
            const uint64_t base = rdsp(zn);
            const uint64_t a = base + (uint64_t)(imm9 * (int64_t)nb);
            uint8_t buf[VL];
            if (st) {
                if (vec) memcpy(buf, &z[zd], VL);
                else memcpy(buf, &p[zd & 15], 2);
                for (unsigned k = 0; k < nb;) {
                    const unsigned n = nb - k >= 8 && !((a + k) & 7) ? 8 : 1;
                    uint64_t v = 0;
                    memcpy(&v, buf + k, n);
                    if (!wr(c, a + k, n, v)) return;
                    k += n;
                }
            } else {
                for (unsigned k = 0; k < nb;) {
                    const unsigned n = nb - k >= 8 && !((a + k) & 7) ? 8 : 1;
                    uint64_t v;
                    if (!rd(c, a + k, n, v)) return;
                    memcpy(buf + k, &v, n);
                    k += n;
                }
                if (vec) memcpy(&z[zd], buf, VL);
                else memcpy(&p[zd & 15], buf, 2);
            }
            return;
        }
    }
    sveMem(c, i, pc);
}

// SVE loads and stores other than LDR / STR (vector, predicate).
inline void Machine::sveMem(Cpu& c, uint32_t i, uint64_t pc) {
    using namespace sve;
    const unsigned zt = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31, pg = (i >> 10) & 7, top = i >> 25;
    const unsigned g = (i >> 13) & 7;
    auto undef = [&] { undefined(c, i, pc); };
    const uint64_t base = rn == 31 ? c.spRef() : c.x[rn];
    if (rn == 31 && (base & 15) && (c.sctlr >> (c.el ? 3 : 4) & 1)) { exception(c, EC_SP_ALIGN, 0, pc); return; }
    const uint64_t xm = rm == 31 ? 0 : c.x[rm];
    const uint16_t m = c.p[pg];
    // dtype (LD1*): memory size, element size, signed
    static constexpr uint8_t dMsz[16] = {0, 0, 0, 0, 2, 1, 1, 1, 1, 1, 2, 2, 0, 0, 0, 3};
    static constexpr uint8_t dEsz[16] = {0, 1, 2, 3, 3, 1, 2, 3, 3, 2, 2, 3, 3, 2, 1, 3};
    static constexpr bool dSgn[16] = {0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 1, 0};
    // one element: false when it faulted (ff: 0 raise, 1 quietly, for LDFF1 after the first and LDNF1)
    auto load = [&](uint64_t a, unsigned msz, bool sgn, uint64_t& v, bool quiet) {
        if (quiet) {
            uint64_t pa;
            uint8_t* h;
            uint32_t f;
            bool fast;
            if (!xlate(c, a, 0, false, pa, h, false, &f) || !h) return false;
            if (c.xTagged && !mteCheck(c, a, pa, 1u << msz, false, false, fast, false)) return false;  // a tag check fault
            if (((a & 0xfff) + (1u << msz)) > 4096 && (!xlate(c, a + (1u << msz) - 1, 0, false, pa, h, false, &f) || !h)) return false;
        }
        if (!rd(c, a, 1u << msz, v)) return false;
        if (sgn) v = (uint64_t)sxt(v, msz);
        return true;
    };
    if (top == 0x52) {  // 0xa4, 0xa5: contiguous loads
        const unsigned dtype = (i >> 21) & 15;
        if (g == 2 || g == 3 || g == 5) {  // LD1 (scalar+scalar), LDFF1 (scalar+scalar), LD1 / LDNF1 (scalar+imm)
            const unsigned msz = dMsz[dtype], es = dEsz[dtype];
            const bool sgn = dSgn[dtype];
            const unsigned n = elems(es);
            const bool nf = g == 5 && (i >> 20 & 1), ff = g == 3;
            if (g == 2 && rm == 31) { undef(); return; }
            uint64_t a0;
            if (g == 5) a0 = base + (uint64_t)((int64_t)((uint64_t)((i >> 16) & 15) << 60) >> 60) * (n << msz);
            else a0 = base + (xm << msz);
            u128 r = 0;
            bool first = true;
            for (unsigned e = 0; e < n; e++) {
                if (!act(m, e, es)) continue;
                uint64_t v;
                const bool quiet = nf || (ff && !first);
                if (!load(a0 + ((uint64_t)e << msz), msz, sgn, v, quiet)) {
                    if (!quiet) return;
                    // the first-fault register: false from this element on
                    c.ffr &= (uint16_t)((1u << (e << es)) - 1);
                    break;
                }
                first = false;
                put(r, e, es, v & mask(es));
            }
            c.v[zt] = r;
            return;
        }
        if (g == 6 || g == 7) {  // LDNT1, LD2, LD3, LD4: scalar+scalar (6), scalar+imm (7, bit 20 clear)
            if (g == 7 && (i >> 20 & 1)) { undef(); return; }
            const unsigned msz = (i >> 23) & 3, nreg = ((i >> 21) & 3) + 1;
            if (g == 6 && rm == 31) { undef(); return; }
            const unsigned n = elems(msz);
            uint64_t a0;
            if (g == 7) a0 = base + (uint64_t)((int64_t)((uint64_t)((i >> 16) & 15) << 60) >> 60) * (nreg * VL);
            else a0 = base + (xm << msz);
            u128 r[4] = {};
            for (unsigned e = 0; e < n; e++) {
                if (!act(m, e, msz)) continue;
                for (unsigned k = 0; k < nreg; k++) {
                    uint64_t v;
                    if (!load(a0 + ((uint64_t)(e * nreg + k) << msz), msz, false, v, false)) return;
                    put(r[k], e, msz, v);
                }
            }
            for (unsigned k = 0; k < nreg; k++) c.v[(zt + k) & 31] = r[k];
            return;
        }
        if (g == 0 || g == 1) {  // LD1RQ (scalar+scalar, scalar+imm)
            if ((i >> 21) & 3) { undef(); return; }  // LD1RO (256 bits): not with 128-bit vectors
            const unsigned msz = (i >> 23) & 3;
            if (g == 0 && rm == 31) { undef(); return; }
            const uint64_t a0 = g == 1 ? base + (uint64_t)((int64_t)((uint64_t)((i >> 16) & 15) << 60) >> 60) * 16 : base + (xm << msz);
            u128 r = 0;
            for (unsigned e = 0; e < elems(msz); e++) {
                if (!act(m, e, msz)) continue;
                uint64_t v;
                if (!load(a0 + ((uint64_t)e << msz), msz, false, v, false)) return;
                put(r, e, msz, v);
            }
            c.v[zt] = r;
            return;
        }
        undef();
        return;
    }
    if (top == 0x42 && (i >> 22 & 1) && (i >> 15 & 1)) {  // 0x84, 0x85: LD1R (broadcast)
        const unsigned dtype = ((i >> 23) & 3) << 2 | ((i >> 13) & 3);
        const unsigned msz = dMsz[dtype], es = dEsz[dtype];
        const uint64_t a = base + (((i >> 16) & 63) << msz);
        u128 r = 0;
        if (m & pmask(es)) {
            uint64_t v;
            if (!load(a, msz, dSgn[dtype], v, false)) return;
            for (unsigned e = 0; e < elems(es); e++) if (act(m, e, es)) put(r, e, es, v & mask(es));
        }
        c.v[zt] = r;
        return;
    }
    if ((i & 0xffc0e010) == 0x85c00000 || (i & 0xfe60e010) == 0x8400c000) return;  // PRF* (contiguous): no effect
    // gathers: 0x84/0x85 32-bit elements, 0xc4/0xc5 64-bit
    if (top == 0x42 || top == 0x62) {
        const bool d64 = top == 0x62;
        const unsigned msz = (i >> 23) & 3, x21 = (i >> 21) & 3, es = d64 ? 3 : 2, n = elems(es);
        const bool b15 = i >> 15 & 1;
        // prefetches (no effect)
        if (msz == 0 && (x21 & 1) && (!b15 || (d64 && x21 == 3))) return;  // scalar plus vector
        if (b15 && x21 == 0 && ((i >> 13) & 3) == 3) return;        // vector plus immediate
        bool uns, ff;
        int kind;  // 0 vector+imm, 1 scalar + 32-bit offsets, 2 scalar + 64-bit offsets, 3 vector + scalar (LDNT1)
        bool scaled = false, sx = false;
        if (b15 && x21 == 1) { kind = 0; uns = i >> 14 & 1; ff = i >> 13 & 1; }
        else if (b15 && x21 == 0) {  // LDNT1 (vector plus scalar), SVE2: 15:13 = 10U (.s), 1U0 (.d)
            if (d64 ? (i >> 13 & 1) : (i >> 14 & 1)) { undef(); return; }
            kind = 3; uns = d64 ? (i >> 14 & 1) : (i >> 13 & 1); ff = false;
        } else if (b15 && d64) { kind = 2; scaled = x21 & 1; uns = i >> 14 & 1; ff = i >> 13 & 1; }
        else if (!b15) { kind = 1; sx = i >> 22 & 1; scaled = i >> 21 & 1; uns = i >> 14 & 1; ff = i >> 13 & 1; }
        else { undef(); return; }
        if (msz > es || (msz == es && !uns)) { undef(); return; }
        const u128 zv = c.v[rn], zo = c.v[rm];
        u128 r = 0;
        bool first = true;
        for (unsigned e = 0; e < n; e++) {
            if (!act(m, e, es)) continue;
            uint64_t a;
            switch (kind) {
                case 0: a = get(zv, e, es) + (((i >> 16) & 31) << msz); break;
                case 1: {
                    const uint64_t o = get(zo, e, es);
                    const uint64_t off = sx ? (uint64_t)(int64_t)(int32_t)o : (uint32_t)o;
                    a = base + (off << (scaled ? msz : 0));
                    break;
                }
                case 2: a = base + (get(zo, e, 3) << (scaled ? msz : 0)); break;
                default: a = get(zv, e, es) + xm; break;
            }
            uint64_t v;
            const bool quiet = ff && !first;
            if (!load(a, msz, !uns, v, quiet)) {
                if (!quiet) return;
                c.ffr &= (uint16_t)((1u << (e << es)) - 1);
                break;
            }
            first = false;
            put(r, e, es, v & mask(es));
        }
        c.v[zt] = r;
        return;
    }
    if (top == 0x72) {  // 0xe4, 0xe5: stores
        if (g == 2 || (g == 7 && !(i >> 20 & 1))) {  // ST1 (scalar+scalar, scalar+imm)
            const unsigned msz = (i >> 23) & 3, es = (i >> 21) & 3;
            if (es < msz) { undef(); return; }
            if (g == 2 && rm == 31) { undef(); return; }
            const unsigned n = elems(es);
            const uint64_t a0 = g == 7 ? base + (uint64_t)((int64_t)((uint64_t)((i >> 16) & 15) << 60) >> 60) * (n << msz) : base + (xm << msz);
            const u128 src = c.v[zt];
            for (unsigned e = 0; e < n; e++)
                if (act(m, e, es) && !wr(c, a0 + ((uint64_t)e << msz), 1u << msz, get(src, e, es))) return;
            return;
        }
        if (g == 4 || g == 5 || g == 6 || g == 1) {  // scatters; STNT1 (vector plus scalar)
            const unsigned msz = (i >> 23) & 3, x = (i >> 21) & 3;
            int kind;  // 0 vector+imm, 1 scalar + 32-bit offsets, 2 scalar + 64-bit offsets, 3 vector + scalar
            unsigned es;
            bool scaled = false, sx = false;
            if (g == 1) { if (x & 1) { undef(); return; } kind = 3; es = x ? 2 : 3; }
            else if (g == 5 && x >= 2) { kind = 0; es = x == 3 ? 2 : 3; }
            else if (g == 5) { kind = 2; es = 3; scaled = x & 1; }
            else { kind = 1; sx = g == 6; scaled = x & 1; es = x >= 2 ? 2 : 3; }
            if (msz > es || (scaled && msz == 0)) { undef(); return; }
            const u128 zv = c.v[rn], zo = c.v[rm], src = c.v[zt];
            for (unsigned e = 0; e < elems(es); e++) {
                if (!act(m, e, es)) continue;
                uint64_t a;
                switch (kind) {
                    case 0: a = get(zv, e, es) + (((i >> 16) & 31) << msz); break;
                    case 1: {
                        const uint64_t o = get(zo, e, es);
                        a = base + ((sx ? (uint64_t)(int64_t)(int32_t)o : (uint32_t)o) << (scaled ? msz : 0));
                        break;
                    }
                    case 2: a = base + (get(zo, e, 3) << (scaled ? msz : 0)); break;
                    default: a = get(zv, e, es) + xm; break;
                }
                if (!wr(c, a, 1u << msz, get(src, e, es))) return;
            }
            return;
        }
        if (g == 3 || (g == 7 && (i >> 20 & 1))) {  // STNT1, ST2, ST3, ST4
            const unsigned msz = (i >> 23) & 3, nreg = ((i >> 21) & 3) + 1;
            if (g == 3 && rm == 31) { undef(); return; }
            const unsigned n = elems(msz);
            const uint64_t a0 = g == 7 ? base + (uint64_t)((int64_t)((uint64_t)((i >> 16) & 15) << 60) >> 60) * (nreg * VL) : base + (xm << msz);
            u128 src[4];
            for (unsigned k = 0; k < nreg; k++) src[k] = c.v[(zt + k) & 31];
            for (unsigned e = 0; e < n; e++) {
                if (!act(m, e, msz)) continue;
                for (unsigned k = 0; k < nreg; k++)
                    if (!wr(c, a0 + ((uint64_t)(e * nreg + k) << msz), 1u << msz, get(src[k], e, msz))) return;
            }
            return;
        }
        undef();
        return;
    }
    undef();
}

}  // namespace a64
}  // namespace vp
