// a64pac.hpp - pointer authentication (FEAT_PAuth) for the AArch64
// processors: adding, checking and stripping the code in the top bits of a
// pointer, and the instructions' landing-pad rules of branch target
// identification (FEAT_BTI). The shapes follow the Arm Architecture
// Reference Manual's AddPAC, Auth and Strip; the code itself is the
// IMPLEMENTATION DEFINED algorithm that ID_AA64ISAR1_EL1.API / GPI = 1 says
// is there (not QARMA): a keyed 64-bit mix, the same on every processor of
// the run, so software sees codes that depend on the pointer, the modifier
// and the key, and that a wrong key or modifier fails.
#pragma once

#include <cstdint>

#include "a64.hpp"

namespace vp {
namespace a64 {

namespace pac {

enum Key : unsigned { IA = 0, IB = 1, DA = 2, DB = 3, GA = 4 };

// SCTLR_EL1.EnIA, EnIB, EnDA, EnDB (EL0 and EL1 share the regime).
inline bool enabled(const Cpu& c, unsigned key) {
    static constexpr unsigned bit[4] = {31, 30, 27, 13};
    return c.sctlr >> bit[key] & 1;
}

inline uint64_t mix(uint64_t x) {
    x ^= x >> 31;
    x *= 0x7fb5d329728ea185ull;
    x ^= x >> 27;
    x *= 0x81dadef4bc2dd44dull;
    x ^= x >> 33;
    return x;
}
// The code of pointer p with modifier m under key k (lo, hi).
inline uint64_t compute(uint64_t p, uint64_t m, const uint64_t* k) {
    uint64_t h = mix(p ^ k[0]);
    h = mix(h ^ m ^ (k[1] << 17 | k[1] >> 47));
    return mix(h ^ k[1] ^ (k[0] >> 23));
}

// Where the code goes in p: below `bottom` is address, and the top byte is
// a tag (left alone) when TBI applies (for instruction addresses only
// without TBID).
struct Shape {
    unsigned bottom;
    bool tbi;
    bool upper;
};
inline Shape shape(const Cpu& c, uint64_t p, bool data) {
    const bool upper = p >> 55 & 1;
    unsigned tsz = (unsigned)(upper ? c.tcr >> 16 : c.tcr) & 63;
    if (tsz < 16) tsz = 16;
    if (tsz > 39) tsz = 39;
    const bool tbi = c.tcr >> (upper ? 38 : 37) & 1, tbid = c.tcr >> (upper ? 52 : 51) & 1;
    return {64 - tsz, tbi && (data || !tbid), upper};
}
constexpr uint64_t TOP = 0xff00000000000000ull;
// p with the code bits put back to the extension of bit 55.
inline uint64_t extend(uint64_t p, const Shape& s) {
    const uint64_t low = (1ull << s.bottom) - 1, ext = s.upper ? ~0ull : 0;
    return s.tbi ? (p & TOP) | (ext & ~TOP & ~low) | (p & low) : (ext & ~low) | (p & low);
}

// AddPAC
inline uint64_t add(const Cpu& c, uint64_t p, uint64_t m, unsigned key, bool data) {
    if (key < GA && !enabled(c, key)) return p;
    const Shape s = shape(c, p, data);
    const uint64_t low = (1ull << s.bottom) - 1;
    uint64_t code = compute(extend(p, s), m, c.apKey[key]);
    // a pointer that is not in the address range: the code made wrong
    const unsigned top = s.tbi ? 55 : 63;
    const uint64_t field = (top == 63 ? ~0ull : (1ull << (top + 1)) - 1) & ~low;
    if ((p & field) != 0 && (p & field) != field) code ^= 1ull << (top - 1);
    const uint64_t mid = ((1ull << 55) - 1) & ~low;  // bits 54:bottom
    return (p & low) | (code & mid) | (uint64_t)s.upper << 55 | (s.tbi ? p & TOP : code & TOP);
}
// Auth (FEAT_PAuth, no FPAC): the pointer when its code is right, else the
// pointer with an error code that makes it fault when used.
inline uint64_t auth(const Cpu& c, uint64_t p, uint64_t m, unsigned key, bool data) {
    if (!enabled(c, key)) return p;
    const Shape s = shape(c, p, data);
    const uint64_t orig = extend(p, s), low = (1ull << s.bottom) - 1;
    const uint64_t code = compute(orig, m, c.apKey[key]);
    const uint64_t mid = ((1ull << 55) - 1) & ~low;
    const uint64_t mask = s.tbi ? mid : mid | TOP;
    if (((code ^ p) & mask) == 0) return orig;
    const uint64_t err = (key & 1) ? 2 : 1;  // key_number : NOT(key_number)
    return s.tbi ? (orig & ~(3ull << 53)) | err << 53 : (orig & ~(3ull << 61)) | err << 61;
}
// Strip (XPACI, XPACD, XPACLRI)
inline uint64_t strip(const Cpu& c, uint64_t p, bool data) { return extend(p, shape(c, p, data)); }
// PACGA: the top half of the generic code.
inline uint64_t generic(const Cpu& c, uint64_t p, uint64_t m) {
    return compute(p, m, c.apKey[GA]) & 0xffffffff00000000ull;
}

// The PAC hints (HINT #h): what they do to x17 / x30. False: not one.
inline bool hint(Cpu& c, unsigned h) {
    const uint64_t sp = (c.el && c.spsel) ? c.sp[1] : c.sp[0];
    switch (h) {
        case 7: c.x[30] = strip(c, c.x[30], false); return true;                 // XPACLRI
        case 8: c.x[17] = add(c, c.x[17], c.x[16], IA, false); return true;      // PACIA1716
        case 10: c.x[17] = add(c, c.x[17], c.x[16], IB, false); return true;     // PACIB1716
        case 12: c.x[17] = auth(c, c.x[17], c.x[16], IA, false); return true;    // AUTIA1716
        case 14: c.x[17] = auth(c, c.x[17], c.x[16], IB, false); return true;    // AUTIB1716
        case 24: c.x[30] = add(c, c.x[30], 0, IA, false); return true;           // PACIAZ
        case 25: c.x[30] = add(c, c.x[30], sp, IA, false); return true;          // PACIASP
        case 26: c.x[30] = add(c, c.x[30], 0, IB, false); return true;           // PACIBZ
        case 27: c.x[30] = add(c, c.x[30], sp, IB, false); return true;          // PACIBSP
        case 28: c.x[30] = auth(c, c.x[30], 0, IA, false); return true;          // AUTIAZ
        case 29: c.x[30] = auth(c, c.x[30], sp, IA, false); return true;         // AUTIASP
        case 30: c.x[30] = auth(c, c.x[30], 0, IB, false); return true;          // AUTIBZ
        case 31: c.x[30] = auth(c, c.x[30], sp, IB, false); return true;         // AUTIBSP
        default: return false;
    }
}
inline bool isHint(unsigned h) { return h == 7 || h == 8 || h == 10 || h == 12 || h == 14 || (h >= 24 && h <= 31); }

// Data processing (1 source) with opcode2 1: PACIA .. XPACD. False: an
// unallocated encoding.
inline bool dp1(Cpu& c, uint32_t i, uint64_t& r) {
    const unsigned opc = (i >> 10) & 63, rn = (i >> 5) & 31, rd = i & 31;
    if (opc > 17) return false;
    const uint64_t d = c.x[rd];
    if (opc < 8) {  // with a modifier: Xn or SP
        const uint64_t m = rn == 31 ? ((c.el && c.spsel) ? c.sp[1] : c.sp[0]) : c.x[rn];
        const unsigned key = opc & 3;
        r = opc < 4 ? add(c, d, m, key, key >= DA) : auth(c, d, m, key, key >= DA);
        return true;
    }
    if (rn != 31) return false;
    if (opc >= 16) { r = strip(c, d, opc == 17); return true; }  // XPACI, XPACD
    const unsigned key = opc & 3;                                 // the Z forms: modifier zero
    r = opc < 12 ? add(c, d, 0, key, key >= DA) : auth(c, d, 0, key, key >= DA);
    return true;
}

}  // namespace pac

// FEAT_BTI: may the instruction at the target of an indirect branch run
// with this BTYPE (1, 2 or 3) on a guarded page?
inline bool btiLanding(const Cpu& c, uint32_t insn, unsigned bt) {
    switch (insn) {
        case 0xd503245f: return bt != 3;  // BTI c
        case 0xd503249f: return bt != 2;  // BTI j
        case 0xd50324df: return true;     // BTI jc
        case 0xd503233f: case 0xd503237f:  // PACIASP, PACIBSP: as BTI c with SCTLR_EL1.BTn, else as BTI jc
            return !(c.sctlr >> (c.el ? 36 : 35) & 1) || bt != 3;
        default: break;
    }
    return (insn & 0xffe0001fu) == 0xd4200000u || (insn & 0xffe0001fu) == 0xd4400000u;  // BRK, HLT
}

}  // namespace a64
}  // namespace vp
