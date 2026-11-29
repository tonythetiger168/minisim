// a64mte.inc - the Memory Tagging Extension (FEAT_MTE, MTE2, MTE3): a
// 4-bit allocation tag for each 16-byte granule of RAM, the instructions
// that make tagged addresses and read and write the tags (IRG, GMI, ADDG,
// SUBG, SUBP, SUBPS, LDG, STG, STZG, ST2G, STZ2G, STGP, LDGM, STGM, STZGM,
// DC GVA, DC GZVA), and the tag check of loads and stores to Normal Tagged
// memory (MAIR 0xf0): synchronous, asynchronous (TFSR_EL1, TFSRE0_EL1) or
// asymmetric, as SCTLR_EL1.TCF / TCF0 ask. Written from the Armv9.4-A
// pseudocode (the Sail translation, github.com/rems-project/sail-arm).
// Part of a64machine.hpp.
//
// The tags are kept beside each RAM, one byte per granule, in memory the
// host gives on first touch: RAM that is never tagged costs nothing. Pages
// whose accesses are checked never enter the fast tables (fastR, fastW),
// so the check runs on the slow way; other pages, and all of them while no
// tag checking is on, run as before.
#pragma once

#include <mutex>
#include <sys/mman.h>

namespace vp {
namespace a64 {

namespace mte {

constexpr unsigned GRANULE = 16;

inline unsigned tagOf(uint64_t a) { return (unsigned)(a >> 56) & 15; }
inline uint64_t withTag(uint64_t a, unsigned t) { return (a & ~(15ull << 56)) | (uint64_t)(t & 15) << 56; }

// AllocationTagAccessIsEnabled (no EL2, no EL3): SCTLR_EL1.ATA, ATA0
inline bool ata(const Cpu& c, bool el0) { return c.sctlr >> (el0 ? 42 : 43) & 1; }
// EffectiveTCF: SCTLR_EL1.TCF, TCF0
inline unsigned tcf(const Cpu& c, bool el0) { return (unsigned)(c.sctlr >> (el0 ? 38 : 40)) & 3; }

// ChooseNonExcludedTag
inline unsigned chooseNonExcluded(unsigned tag, unsigned offset, uint16_t exclude) {
    if (exclude == 0xffff) return 0;
    tag &= 15;
    if (offset == 0)
        while (exclude >> tag & 1) tag = (tag + 1) & 15;
    while (offset) {
        offset--;
        tag = (tag + 1) & 15;
        while (exclude >> tag & 1) tag = (tag + 1) & 15;
    }
    return tag;
}
// NextRandomTagBit, RandomTag: the LFSR in RGSR_EL1.SEED[15:0]
inline unsigned randomTag(Cpu& c) {
    unsigned tag = 0;
    for (unsigned k = 0; k < 4; k++) {
        const uint64_t lfsr = c.rgsr >> 8 & 0xffff;
        const unsigned top = (unsigned)((lfsr >> 5) ^ (lfsr >> 3) ^ (lfsr >> 2) ^ lfsr) & 1;
        c.rgsr = (c.rgsr & ~(0xffffull << 8)) | ((uint64_t)top << 15 | lfsr >> 1) << 8;
        tag |= top << k;
    }
    return tag;
}
// ChooseRandomNonExcludedTag (GCR_EL1.RRND 1: IMPLEMENTATION DEFINED): a
// pseudo-random choice among the tags allowed, from a generator each
// processor keeps, so that runs repeat
inline unsigned randomNonExcluded(Cpu& c, uint16_t exclude) {
    uint64_t x = c.irgRnd ? c.irgRnd : 0x9e3779b97f4a7c15ull ^ ((uint64_t)c.id + 1) * 0xbf58476d1ce4e5b9ull;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    c.irgRnd = x;
    unsigned allowed = 0;
    for (unsigned t = 0; t < 16; t++) allowed += !(exclude >> t & 1);
    unsigned k = (unsigned)(x >> 32) % allowed;
    for (unsigned t = 0; t < 16; t++)
        if (!(exclude >> t & 1) && k-- == 0) return t;
    return 0;
}

}  // namespace mte

// The tag of the granule at pa (RAM), null elsewhere.
inline uint8_t* Machine::tagAt(uint64_t pa) {
    std::call_once(tagsOnce_, [&] {
        for (auto& d : bus.devices()) {
            if (!d->memory() || !d->writable() || !d->size) continue;
            const size_t n = (size_t)((d->size + 15) / 16);
            void* m = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (m == MAP_FAILED) continue;  // that RAM keeps no tags (reads 0, writes ignored)
            tags_.push_back({d->base, d->size, (uint8_t*)m, n});
        }
    });
    for (auto& r : tags_)
        if (pa - r.base < r.size) return r.tags + ((pa - r.base) >> 4);
    return nullptr;
}

// After a translation of Normal Tagged memory (c.xTagged), for an access of
// n bytes at va (pa): fast is whether the page may go in the fast tables
// (no tag checks could apply to it); then the check (AccessIsTagChecked,
// CheckTag) and on a mismatch the fault (TagCheckFault). False when a
// synchronous tag check fault was taken (or, without raise, would be).
inline bool Machine::mteCheck(Cpu& c, uint64_t va, uint64_t pa, unsigned n, bool write, bool asEl0, bool& fast, bool raise) {
    const bool el0 = c.el == 0 || asEl0, upper = va >> 55 & 1;
    const unsigned tcf = mte::tcf(c, el0);
    fast = !(tcf && mte::ata(c, el0) && (c.tcr >> (upper ? 38 : 37) & 1));  // TCF, ATA, TBI
    if (fast || c.tco || c.tagOff) return true;
    const unsigned top = (unsigned)(va >> 55) & 0x1f;
    if ((c.tcr >> (upper ? 58 : 57) & 1) && (top == 0 || top == 0x1f)) return true;  // TCMA: tags 0 and 0xf unchecked
    const unsigned ptag = mte::tagOf(va);
    const uint64_t room = 4096 - (pa & 0xfff);
    const uint64_t last = pa + (n < room ? n : room) - 1;
    bool ok = true;
    for (uint64_t g = pa & ~15ull; g <= last; g += mte::GRANULE) {
        const uint8_t* t = tagAt(g);
        if (t && *t != ptag) { ok = false; break; }
    }
    if (ok) return true;
    if (tcf == 1 || (tcf == 3 && !write)) {  // synchronous
        if (!raise) return false;
        c.far = va;
        exception(c, c.el == 0 ? EC_DABT_LOW : EC_DABT_CUR, 0x11u | (write ? 1u << 6 : 0), c.curPc);
        return false;
    }
    if (tcf == 2 || tcf == 3) {  // asynchronous: TFSR_EL1 or TFSRE0_EL1, TF0 or TF1 by the half
        if (raise) (el0 ? c.tfsre0 : c.tfsr) |= upper ? 2 : 1;
    }
    return true;
}

// ADDG, SUBG, SUBP, SUBPS, IRG, GMI. False: not one of them.
inline bool Machine::mteDp(Cpu& c, uint32_t i) {
    const unsigned rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31;
    const bool tagAccess = mte::ata(c, c.el == 0);
    if ((i & 0xbfc0c000) == 0x91800000) {  // ADDG, SUBG: uimm6 granules, uimm4 tag offset
        const uint64_t a = XS(c, rn), off = (uint64_t)((i >> 16) & 63) << 4;
        const unsigned rtag = tagAccess ? mte::chooseNonExcluded(mte::tagOf(a), (i >> 10) & 15, (uint16_t)c.gcr) : 0;
        setXS(c, rd, mte::withTag(i >> 30 & 1 ? a - off : a + off, rtag), true);
        return true;
    }
    switch (i & 0xffe0fc00) {
        case 0x9ac00000: case 0xbac00000: {  // SUBP, SUBPS: the 56-bit addresses, sign-extended, subtracted
            const uint64_t a = (uint64_t)((int64_t)(XS(c, rn) << 8) >> 8), b = (uint64_t)((int64_t)(XS(c, rm) << 8) >> 8);
            const uint64_t r = (i >> 29 & 1) ? addc(c, a, ~b, 1, true, true) : a - b;
            setX(c, rd, r, true);
            return true;
        }
        case 0x9ac01000: {  // IRG
            const uint64_t a = XS(c, rn);
            const uint16_t exclude = (uint16_t)(X(c, rm) | c.gcr);
            unsigned rtag = 0;
            if (tagAccess) {
                if (c.gcr >> 16 & 1) rtag = exclude == 0xffff ? 0 : mte::randomNonExcluded(c, exclude);
                else {
                    const unsigned offset = mte::randomTag(c);
                    rtag = mte::chooseNonExcluded((unsigned)c.rgsr & 15, offset, exclude);
                    c.rgsr = (c.rgsr & ~15ull) | rtag;
                }
            }
            setXS(c, rd, mte::withTag(a, rtag), true);
            return true;
        }
        case 0x9ac01400:  // GMI
            setX(c, rd, X(c, rm) | 1ull << mte::tagOf(XS(c, rn)), true);
            return true;
        default: return false;
    }
}

// The tag loads and stores (load/store memory tags, 0xd9 with bit 21) and
// STGP. False: not one of them (unallocated, for the caller to refuse).
inline bool Machine::mteLdSt(Cpu& c, uint32_t i, uint64_t pc) {
    const unsigned rt = i & 31, rn = (i >> 5) & 31;
    const bool el0 = c.el == 0, tagAccess = mte::ata(c, el0);
    auto spCheck = [&](uint64_t base) {
        if (rn == 31 && (base & 15) && (c.sctlr >> (el0 ? 4 : 3) & 1)) {
            exception(c, EC_SP_ALIGN, 0, pc);
            return false;
        }
        return true;
    };
    auto alignFault = [&](uint64_t a, bool write) {
        c.far = a;
        exception(c, el0 ? EC_DABT_LOW : EC_DABT_CUR, F_ALIGN | (write ? 1u << 6 : 0), pc);
    };
    // the granule's tag: read (MemTag_read) or written (MemTag_set); false: a fault was taken
    auto tagRead = [&](uint64_t a, unsigned& tag) {
        uint64_t pa;
        uint8_t* h;
        if (!xlate(c, a, 0, false, pa, h)) return false;
        const uint8_t* t = tagAccess && c.xTagged ? tagAt(pa) : nullptr;
        tag = t ? *t : 0;
        return true;
    };
    auto tagWrite = [&](uint64_t a, unsigned tag) {
        if (a & 15) { alignFault(a, true); return false; }
        uint64_t pa;
        uint8_t* h;
        if (!xlate(c, a, 1, false, pa, h)) return false;
        if (uint8_t* t = tagAccess && c.xTagged && h ? tagAt(pa) : nullptr) *t = (uint8_t)(tag & 15);
        return true;
    };
    // the data of STZG, STGP: not tag checked
    struct Unchecked {
        Cpu& c;
        explicit Unchecked(Cpu& c) : c(c) { c.tagOff++; }
        ~Unchecked() { c.tagOff--; }
    };
    auto zero = [&](uint64_t a, unsigned n) {
        if (a & 15) { alignFault(a, true); return false; }
        Unchecked u(c);
        for (unsigned k = 0; k < n; k += 8) if (!wr(c, a + k, 8, 0)) return false;
        return true;
    };

    if ((i & 0xfe400000) == 0x68000000) {  // STGP (post-index, signed offset, pre-index)
        const unsigned mode = i >> 23 & 3, rt2 = (i >> 10) & 31;
        const uint64_t off = (uint64_t)((int64_t)((uint64_t)((i >> 15) & 0x7f) << 57) >> 53);  // simm7 granules
        uint64_t a = XS(c, rn);
        if (!spCheck(a)) return true;
        if (mode != 1) a += off;
        if (a & 15) { alignFault(a, true); return true; }
        {
            Unchecked u(c);
            if (!wr(c, a, 8, X(c, rt)) || !wr(c, a + 8, 8, X(c, rt2))) return true;
        }
        if (!tagWrite(a, mte::tagOf(a))) return true;
        if (mode != 2) setXS(c, rn, mode == 1 ? a + off : a, true);
        return true;
    }

    const unsigned opc = (i >> 22) & 3, op2 = (i >> 10) & 3;
    const uint64_t imm = (uint64_t)((int64_t)((uint64_t)((i >> 12) & 0x1ff) << 55) >> 51);  // simm9 granules
    uint64_t a = XS(c, rn);
    if (opc == 1 && op2 == 0) {  // LDG
        if (!spCheck(a)) return true;
        unsigned tag;
        if (!tagRead((a + imm) & ~15ull, tag)) return true;
        setX(c, rt, tagAccess ? mte::withTag(X(c, rt), tag) : mte::withTag(X(c, rt), 0), true);
        return true;
    }
    if (op2 == 0) {  // STZGM (opc 0), STGM (2), LDGM (3): EL1 only, no offset
        if ((i >> 12) & 0x1ff) return false;
        if (el0) { undefined(c, i, pc); return true; }
        if (!spCheck(a)) return true;
        a &= ~63ull;  // DCZID_EL0 and GMID_EL1 blocks: 64 bytes
        if (opc == 0) {  // the tag from Xt<3:0>, the data zeroed
            const unsigned tag = (unsigned)X(c, rt) & 15;
            for (unsigned k = 0; k < 64; k += 16)
                if (!tagWrite(a + k, tag) || !zero(a + k, 16)) return true;
            return true;
        }
        // a tag per nibble of Xt, by address<7:4>
        uint64_t data = opc == 2 ? X(c, rt) : 0;
        for (unsigned k = 0; k < 64; k += 16) {
            const unsigned idx = (unsigned)((a + k) >> 4) & 15;
            if (opc == 2) {
                if (!tagWrite(a + k, (unsigned)(data >> (4 * idx)) & 15)) return true;
            } else {
                unsigned tag;
                if (!tagRead(a + k, tag)) return true;
                data |= (uint64_t)tag << (4 * idx);
            }
        }
        if (opc == 3) setX(c, rt, data, true);
        return true;
    }
    // STG (opc 0), STZG (1), ST2G (2), STZ2G (3): op2 1 post-index, 2 signed offset, 3 pre-index
    if (!spCheck(a)) return true;
    const bool post = op2 == 1, wb = op2 != 2;
    if (!post) a += imm;
    const unsigned tag = mte::tagOf(rt == 31 ? XS(c, 31) : X(c, rt));
    switch (opc) {
        case 0:  // STG
            if (!tagWrite(a, tag)) return true;
            break;
        case 1:  // STZG
            if (!zero(a, 16) || !tagWrite(a, tag)) return true;
            break;
        case 2:  // ST2G
            if (!tagWrite(a, tag) || !tagWrite(a + 16, tag)) return true;
            break;
        default:  // STZ2G
            if (!zero(a, 32) || !tagWrite(a, tag) || !tagWrite(a + 16, tag)) return true;
            break;
    }
    if (wb) setXS(c, rn, post ? a + imm : a, true);
    return true;
}

// DC GVA, DC GZVA: the DCZID_EL0 block (64 bytes) at v given the tag of v
// (and zeroed, GZVA); not tag checked.
inline void Machine::mteDc(Cpu& c, uint64_t v, bool zero, uint64_t pc) {
    (void)pc;
    const uint64_t a = v & ~63ull;
    uint64_t pa;
    uint8_t* h;
    if (!xlate(c, a, 1, false, pa, h)) return;
    if (h && c.xTagged && mte::ata(c, c.el == 0))
        if (uint8_t* t = tagAt(pa)) memset(t, (int)mte::tagOf(v), 4);
    if (!zero) return;
    if (monitors_) clearMonitors(c, pa, 64);
    if (h) memset(h + (pa & 0xfff), 0, 64);
    else {
        c.tagOff++;
        for (unsigned k = 0; k < 64; k += 8)
            if (!wr(c, a + k, 8, 0)) break;
        c.tagOff--;
    }
}

}  // namespace a64
}  // namespace vp
