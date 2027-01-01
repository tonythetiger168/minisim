// a32.inc - the AArch32 execution state for mvplat's Arm processors: the
// A32 and T32 instruction sets (Armv8-A AArch32 at EL0, as the a53 and a35
// have it), written from the Arm Architecture Reference Manual for A-profile
// (DDI 0487, part F: the T32 and A32 encoding indexes of F3 and F4 and the
// instruction descriptions of F5). Part of a64machine.hpp.
//
// The AArch32 registers live in the AArch64 ones, as the architecture maps
// them for an exception taken to an AArch64 EL1 (D1.20.1): R0..R14 are
// X0..X14 (zero-extended), the PC is the PC, D<2n> and D<2n+1> are the two
// halves of V<n>, FPSCR is FPSR and FPCR together. An exception from AArch32
// (SVC, an undefined instruction, an abort, an interrupt) goes to EL1 at
// VBAR_EL1 + 0x600 with SPSR_EL1 in the AArch32 format (M = 0x10, T, IT,
// GE, Q, NZCV), and ERET to an SPSR with M[4] set comes back.
//
// What is there: all of the A32 and T32 base instruction sets that run at
// EL0 (data processing, the shifts, multiply and divide, the saturating,
// packing and parallel instructions, loads and stores of every form,
// exclusives, LDM / STM / PUSH / POP, branches with interworking, IT blocks,
// TBB / TBH, CBZ), MRS / MSR of the APSR, the barriers and hints, the EL0
// CP15 registers (TPIDRURO, TPIDRURW, CNTFRQ, CNTVCT, CNTPCT, the CP15
// barriers when SCTLR_EL1.CP15BEN allows them), and VFP and Advanced SIMD
// in a32simd.inc. Not there: big-endian data (SETEND is UNDEFINED, as
// SCTLR_EL1.SED makes it), AArch32 EL1 (the a7 work), Jazelle.

#pragma once

namespace vp {
namespace a64 {

// The AArch32 processor modes (CPSR.M) and their register banks (a32sys.inc)
namespace a32m {
enum : uint8_t { USR = 0x10, FIQ = 0x11, IRQ = 0x12, SVC = 0x13, ABT = 0x17, UND = 0x1b, SYS = 0x1f };
inline int bank(unsigned m) {
    switch (m) {
        case USR: case SYS: return 0;
        case FIQ: return 1;
        case IRQ: return 2;
        case SVC: return 3;
        case ABT: return 4;
        case UND: return 5;
        default: return -1;
    }
}
}  // namespace a32m

// ------------------------------------------------------------------ state
inline uint32_t Machine::cpsr32(const Cpu& c) {
    return (c.nzcv & 0xf0000000u) | (c.qflag ? 1u << 27 : 0) | (uint32_t)(c.itState & 3) << 25 | (uint32_t)c.ge << 16 |
           (uint32_t)(c.itState >> 2) << 10 | (c.daif & 0x1c0) | (c.thumb ? 1u << 5 : 0) | c.mode32;
}
inline uint32_t Machine::r32(const Cpu& c, unsigned n) {
    return n == 15 ? (uint32_t)c.curPc + (c.thumb ? 4 : 8) : (uint32_t)c.x[n];
}

namespace a32 {
inline uint32_t ror(uint32_t v, unsigned n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }
// Shift_C: type 0 LSL, 1 LSR, 2 ASR, 3 ROR (amount 0 with type 3: RRX)
inline uint32_t shiftC(uint32_t v, unsigned type, unsigned n, bool cin, bool& cout) {
    cout = cin;
    if (type == 3 && n == 0) { cout = v & 1; return (v >> 1) | (cin ? 0x80000000u : 0); }  // RRX
    if (n == 0) return v;
    switch (type) {
        case 0:
            if (n > 32) { cout = false; return 0; }
            cout = n == 32 ? (v & 1) : (v >> (32 - n)) & 1;
            return n == 32 ? 0 : v << n;
        case 1:
            if (n > 32) { cout = false; return 0; }
            cout = (v >> (n - 1)) & 1;
            return n == 32 ? 0 : v >> n;
        case 2:
            if (n >= 32) { cout = v >> 31; return (uint32_t)((int32_t)v >> 31); }
            cout = (v >> (n - 1)) & 1;
            return (uint32_t)((int32_t)v >> n);
        default: {
            const uint32_t r = ror(v, n);
            cout = r >> 31;
            return r;
        }
    }
}
// a shift by a register's bottom byte: 0 leaves the value and the carry as they are
inline uint32_t shiftRegC(uint32_t v, unsigned type, unsigned n, bool cin, bool& cout) {
    if (n == 0) { cout = cin; return v; }
    return shiftC(v, type, n, cin, cout);
}
// DecodeImmShift: imm5 0 means 32 for LSR and ASR, RRX for ROR
inline unsigned immShift(unsigned type, unsigned imm5) { return (type == 1 || type == 2) && imm5 == 0 ? 32 : imm5; }
inline uint32_t armExpandImm(uint32_t imm12, bool cin, bool& cout) {
    const unsigned rot = 2 * (imm12 >> 8);
    const uint32_t v = ror(imm12 & 0xff, rot);
    cout = rot ? v >> 31 : cin;
    return v;
}
inline uint32_t thumbExpandImm(uint32_t imm12, bool cin, bool& cout) {
    cout = cin;
    if ((imm12 >> 10) == 0) {
        const uint32_t b = imm12 & 0xff;
        switch ((imm12 >> 8) & 3) {
            case 0: return b;
            case 1: return b << 16 | b;
            case 2: return b << 24 | b << 8;
            default: return b * 0x01010101u;
        }
    }
    const uint32_t v = ror(0x80 | (imm12 & 0x7f), imm12 >> 7);
    cout = v >> 31;
    return v;
}
inline int32_t sat(int64_t v, unsigned n, bool& q) {  // SignedSatQ to n bits
    const int64_t hi = (1ll << (n - 1)) - 1, lo = -(1ll << (n - 1));
    if (v > hi) { q = true; return (int32_t)hi; }
    if (v < lo) { q = true; return (int32_t)lo; }
    return (int32_t)v;
}
inline uint32_t usat(int64_t v, unsigned n, bool& q) {  // UnsignedSatQ to n bits
    const int64_t hi = n >= 32 ? 0xffffffffll : (1ll << n) - 1;
    if (v > hi) { q = true; return (uint32_t)hi; }
    if (v < 0) { q = true; return 0; }
    return (uint32_t)v;
}
}  // namespace a32

// The condition (F2.3); 14 and 15 always pass.
inline bool Machine::cond32(const Cpu& c, unsigned cd) { return cd >= 14 || cond(c, cd); }

// Writes to the PC: BranchWritePC (the instruction set stays), BXWritePC
// (bit 0 chooses it), ALUWritePC / LoadWritePC (BX in A32 state).
inline void Machine::branchTo(Cpu& c, uint32_t a) { c.pc = c.thumb ? (a & ~1u) : (a & ~3u); }
inline void Machine::bxTo(Cpu& c, uint32_t a) {
    if (a & 1) { c.thumb = true; c.pc = a & ~1u; }
    else { c.thumb = false; c.pc = a & ~3u; }  // (a & 2 is UNPREDICTABLE; the PC is aligned)
}
inline void Machine::setR(Cpu& c, unsigned n, uint32_t v) {
    if (n == 15) { if (c.thumb) branchTo(c, v); else bxTo(c, v); }
    else c.x[n] = v;
}
inline void Machine::nz32(Cpu& c, uint32_t r) {
    c.nzcv = (c.nzcv & 0x30000000u) | (r & 0x80000000u) | (r == 0 ? 0x40000000u : 0);
}
inline uint32_t Machine::add32(Cpu& c, uint32_t a, uint32_t b, unsigned cin, bool s) {
    const uint64_t u = (uint64_t)a + b + cin;
    const int64_t si = (int64_t)(int32_t)a + (int32_t)b + cin;
    const uint32_t r = (uint32_t)u;
    if (s) c.nzcv = (r & 0x80000000u) | (r == 0 ? 0x40000000u : 0) | ((u >> 32) ? 0x20000000u : 0) |
                    (si != (int64_t)(int32_t)r ? 0x10000000u : 0);
    return r;
}

// ------------------------------------------------------------- memory
inline bool Machine::ld32(Cpu& c, uint32_t va, unsigned n, uint32_t& v) {
    uint64_t t;
    if (!rd(c, va, n, t)) return false;
    v = (uint32_t)t;
    return true;
}
inline bool Machine::st32(Cpu& c, uint32_t va, unsigned n, uint32_t v) { return wr(c, va, n, v); }
// An instruction fetch of n bytes (2 or 4) at va.
inline bool Machine::fetch32(Cpu& c, uint32_t va, unsigned n, uint32_t& v) {
    uint64_t pa;
    uint8_t* h;
    if ((va & 0xfff) + n > 4096) {  // a T32 instruction across pages: two halves
        uint32_t lo, hi;
        if (!fetch32(c, va, 2, lo) || !fetch32(c, va + 2, 2, hi)) return false;
        v = lo | hi << 16;
        return true;
    }
    const uint64_t key = ((uint64_t)va >> 12) << 1 | (c.el == 0);
    Cpu::Fast& f = c.fastX[(va >> 12) & (Cpu::FAST_N - 1)];
    if (f.key == key) { v = (uint32_t)ramLoad(f.host + (va & 0xfff), n); return true; }
    if (!xlate(c, va, 2, false, pa, h)) return false;
    if (h) { v = (uint32_t)ramLoad(h + (pa & 0xfff), n); return true; }
    uint64_t t = 0;
    Device* d = bus.find(pa);
    DevLock l(*this);
    if (!d || d->read(pa - d->base, n, t, Who{c.id, c.cycle, true}) != Acc::Ok) {
        c.far = va;
        exception(c, EC_IABT_LOW, F_EXT, va);
        return false;
    }
    v = (uint32_t)t;
    return true;
}

// ---------------------------------------------------------- exceptions
// An exception from AArch32 EL0 with the syndrome's IL bit for a 16-bit
// T32 instruction cleared.
inline void Machine::undef32(Cpu& c, uint32_t pc) {
    c.esrIl16 = c.thumb && c.insnLen == 2;
    exception(c, EC_UNKNOWN, 0, pc);
}

// ------------------------------------------------------------------ run
// One AArch32 instruction.
inline void Machine::step32(Cpu& c) {
    const uint32_t pc = (uint32_t)c.pc;
    c.curPc = pc;
    if (!c.thumb) {
        if (pc & 3) { c.far = pc; exception(c, EC_PC_ALIGN, 0, pc); return; }
        uint32_t i;
        if (!fetch32(c, pc, 4, i)) return;
        c.insnLen = 4;
        c.pc = pc + 4;
        if (profile) profCount(c, i, pc);
        execA32(c, i, pc);
        return;
    }
    uint32_t h;
    if (!fetch32(c, pc, 2, h)) return;
    uint32_t i = h;
    if ((h >> 11) >= 0x1d) {  // a 32-bit T32 instruction
        uint32_t lo;
        if (!fetch32(c, pc + 2, 2, lo)) return;
        i = h << 16 | lo;
        c.insnLen = 4;
    } else c.insnLen = 2;
    c.pc = pc + c.insnLen;
    if (profile) profCount(c, i, pc);
    // IT: the condition of this instruction, then the state moves on
    const uint8_t it = c.itState;
    const bool inIt = (it & 0xf) != 0;
    if (inIt) {
        c.itState = (it & 7) == 0 ? 0 : (uint8_t)((it & 0xe0) | ((it << 1) & 0x1f));
        if (!cond32(c, it >> 4)) return;
    }
    if (c.insnLen == 2) execT16(c, i, pc, inIt);
    else execT32(c, i, pc, inIt);
}

// ============================================================ A32 (F4)
inline void Machine::execA32(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned cd = i >> 28;
    if (cd == 15) { a32Uncond(c, i, pc); return; }
    if (!cond32(c, cd)) return;
    const unsigned op1 = (i >> 25) & 7;
    const unsigned rn = (i >> 16) & 15, rd = (i >> 12) & 15, rs = (i >> 8) & 15, rm = i & 15;
    switch (op1) {
        case 0: case 1: {
            const bool imm = op1 == 1;
            const unsigned op = (i >> 20) & 31;
            if (!imm && (i & 0x90) == 0x90) {  // multiplies, extra loads and stores, synchronisation
                if ((i & 0x60) == 0) {
                    if ((i >> 24) & 1) {                                          // SWP (not in Armv8), exclusives
                        if (((i >> 23) & 3) == 3 || ((i >> 23) & 3) == 1) { a32Exclusive(c, i, pc); return; }
                        undef32(c, pc);
                        return;
                    }
                    a32Multiply(c, i, pc);
                    return;
                }
                a32ExtraLdSt(c, i, pc);
                return;
            }
            if (!imm && (op & 0x19) == 0x10) {  // miscellaneous (op 10xx0) and halfword multiplies
                if ((i & 0x90) == 0x80) { a32HalfMul(c, i, pc); return; }
                a32Misc(c, i, pc);
                return;
            }
            if (imm && (op & 0x19) == 0x10) {  // MOVW, MOVT; MSR (immediate), hints
                if (op == 0x10) { if (rd == 15) { undef32(c, pc); return; } c.x[rd] = (i >> 4 & 0xf000) | (i & 0xfff); return; }
                if (op == 0x14) { if (rd == 15) { undef32(c, pc); return; } c.x[rd] = (uint32_t)(c.x[rd] & 0xffff) | ((i >> 4 & 0xf000) | (i & 0xfff)) << 16; return; }
                if ((op & 0x1b) == 0x12) {
                    if (((i >> 16) & 15) == 0 && !(op & 4)) { a32Hint(c, i & 0xff, pc); return; }
                    if (c.aa32el1) { bool co2; msr32(c, op & 4, (i >> 16) & 15, a32::armExpandImm(i & 0xfff, false, co2), pc); return; }
                    if (op & 4) { undef32(c, pc); return; }  // MSR SPSR: EL1
                    bool co;
                    a32MsrApsr(c, (i >> 18) & 3, a32::armExpandImm(i & 0xfff, false, co));
                    return;
                }
                undef32(c, pc);
                return;
            }
            // data processing
            bool carry = c.nzcv >> 29 & 1, co = carry;
            uint32_t b;
            if (imm) b = a32::armExpandImm(i & 0xfff, carry, co);
            else if ((i >> 4) & 1) {  // register-shifted register
                if (rd == 15 || rn == 15 || rm == 15 || rs == 15) { undef32(c, pc); return; }
                b = a32::shiftRegC((uint32_t)c.x[rm], (i >> 5) & 3, (uint32_t)c.x[rs] & 0xff, carry, co);
            } else {
                const unsigned t = (i >> 5) & 3;
                b = a32::shiftC(r32(c, rm), t, a32::immShift(t, (i >> 7) & 31), carry, co);
            }
            dataProc32(c, (i >> 21) & 15, i >> 20 & 1, rd, r32(c, rn), b, co, pc);
            return;
        }
        case 2: case 3: {
            if (op1 == 3 && (i & 0x10)) { a32Media(c, i, pc); return; }
            const bool p = i >> 24 & 1, u = i >> 23 & 1, b = i >> 22 & 1, w = i >> 21 & 1, l = i >> 20 & 1;
            uint32_t off;
            if (op1 == 2) off = i & 0xfff;
            else {
                bool co;
                const unsigned t = (i >> 5) & 3;
                off = a32::shiftC(r32(c, rm), t, a32::immShift(t, (i >> 7) & 31), c.nzcv >> 29 & 1, co);
            }
            ldst32(c, l, b ? 1 : 4, false, rn, rd, off, p, u, w || !p, pc);
            return;
        }
        case 4: a32Ldm(c, i, pc); return;
        case 5: {  // B, BL
            const uint32_t t = pc + 8 + (uint32_t)((int32_t)(i << 8) >> 6);
            if (i >> 24 & 1) c.x[14] = pc + 4;
            c.pc = t;
            return;
        }
        case 6: case 7:
            if (op1 == 7 && (i >> 24 & 1)) {  // SVC
                c.esrIl16 = false;
                exception(c, EC_SVC32, i & 0xffff, pc + 4);
                return;
            }
            a32Coproc(c, i, pc, false);
            return;
    }
}

// The data-processing operations (opcode as A32 bits 24:21).
inline void Machine::dataProc32(Cpu& c, unsigned op, bool s, unsigned rd, uint32_t a, uint32_t b, bool co, uint32_t pc) {
    const unsigned cin = c.nzcv >> 29 & 1;
    uint32_t r = 0;
    bool logical = false, write = true;
    switch (op) {
        case 0: r = a & b; logical = true; break;           // AND
        case 1: r = a ^ b; logical = true; break;           // EOR
        case 2: r = add32(c, a, ~b, 1, s && rd != 15); break;  // SUB
        case 3: r = add32(c, b, ~a, 1, s && rd != 15); break;  // RSB
        case 4: r = add32(c, a, b, 0, s && rd != 15); break;   // ADD
        case 5: r = add32(c, a, b, cin, s && rd != 15); break;  // ADC
        case 6: r = add32(c, a, ~b, cin, s && rd != 15); break;  // SBC
        case 7: r = add32(c, b, ~a, cin, s && rd != 15); break;  // RSC
        case 8: r = a & b; logical = true; write = false; break;  // TST
        case 9: r = a ^ b; logical = true; write = false; break;  // TEQ
        case 10: add32(c, a, ~b, 1, true); write = false; break;  // CMP
        case 11: add32(c, a, b, 0, true); write = false; break;   // CMN
        case 12: r = a | b; logical = true; break;          // ORR
        case 13: r = b; logical = true; break;              // MOV
        case 14: r = a & ~b; logical = true; break;         // BIC
        default: r = ~b; logical = true; break;             // MVN
    }
    if (s && logical && (write ? rd != 15 : true)) {
        nz32(c, r);
        c.nzcv = (c.nzcv & ~0x20000000u) | (co ? 0x20000000u : 0);
    }
    if (!write) return;
    if (rd == 15 && s) {  // SUBS PC, LR and the like: an exception return (PL1)
        if (c.aa32el1 && c.el == 1 && a32m::bank(c.mode32) > 0) { excReturn32(c, r); return; }
        undef32(c, pc);
        return;
    }
    setR(c, rd, r);
}

// LDR / STR of n bytes (signed: sign-extended), with rn as base.
inline void Machine::ldst32(Cpu& c, bool load, unsigned n, bool sgn, unsigned rn, unsigned rt, uint32_t off, bool p, bool u,
                            bool wb, uint32_t pc) {
    uint32_t base = rn == 15 ? (r32(c, 15) & ~3u) : (uint32_t)c.x[rn];
    const uint32_t off2 = u ? base + off : base - off;
    const uint32_t a = p ? off2 : base;
    if (load) {
        uint32_t v;
        if (!ld32(c, a, n, v)) return;
        if (sgn) v = n == 1 ? (uint32_t)(int32_t)(int8_t)v : n == 2 ? (uint32_t)(int32_t)(int16_t)v : v;
        if (wb && rn != 15) c.x[rn] = off2;
        if (rt == 15) bxTo(c, v);
        else c.x[rt] = v;
    } else {
        if (!st32(c, a, n, r32(c, rt))) return;
        if (wb && rn != 15) c.x[rn] = off2;
    }
    (void)pc;
}

// LDM / STM (A32 encoding)
inline void Machine::a32Ldm(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned rn = (i >> 16) & 15;
    if ((i >> 22) & 1) {  // the user-registers and exception-return forms: EL1 only
        if (c.aa32el1) { ldmUser32(c, i >> 20 & 1, rn, i & 0xffff, i >> 24 & 1, i >> 23 & 1, i >> 21 & 1, pc); return; }
        undef32(c, pc);
        return;
    }
    ldm32(c, i >> 20 & 1, rn, i & 0xffff, i >> 24 & 1, i >> 23 & 1, i >> 21 & 1, pc);
}
inline void Machine::ldm32(Cpu& c, bool load, unsigned rn, uint32_t list, bool before, bool up, bool wb, uint32_t pc) {
    const unsigned n = (unsigned)__builtin_popcount(list);
    const uint32_t base = (uint32_t)c.x[rn];
    uint32_t a = up ? base : base - 4 * n;
    if (up == before) a += 4;  // IB, DA
    const uint32_t nb = up ? base + 4 * n : base - 4 * n;
    if (load) {
        uint32_t v[16];
        uint32_t aa = a;
        for (unsigned r = 0; r < 16; r++)
            if (list >> r & 1) { if (!ld32(c, aa, 4, v[r])) return; aa += 4; }
        if (wb && !(list >> rn & 1)) c.x[rn] = nb;
        for (unsigned r = 0; r < 15; r++) if (list >> r & 1) c.x[r] = v[r];
        if (list >> 15 & 1) bxTo(c, v[15]);
    } else {
        uint32_t aa = a;
        // all the stores' pages first: a fault part-way through leaves memory as it was
        uint64_t pa;
        uint8_t* h;
        if (n && (!xlate(c, a, 1, false, pa, h) || !xlate(c, a + 4 * n - 4, 1, false, pa, h))) return;
        for (unsigned r = 0; r < 16; r++)
            if (list >> r & 1) { if (!st32(c, aa, 4, r32(c, r))) return; aa += 4; }
        if (wb) c.x[rn] = nb;
    }
    (void)pc;
}

// LDRH, STRH, LDRSB, LDRSH, LDRD, STRD (A32 extra loads and stores)
inline void Machine::a32ExtraLdSt(Cpu& c, uint32_t i, uint32_t pc) {
    const bool p = i >> 24 & 1, u = i >> 23 & 1, imm = i >> 22 & 1, w = i >> 21 & 1, l = i >> 20 & 1;
    const unsigned rn = (i >> 16) & 15, rt = (i >> 12) & 15, op2 = (i >> 5) & 3;
    const uint32_t off = imm ? ((i >> 4) & 0xf0) | (i & 15) : r32(c, i & 15);
    const bool wb = w || !p;
    if (op2 == 1) { ldst32(c, l, 2, false, rn, rt, off, p, u, wb, pc); return; }      // LDRH, STRH
    if (l) { ldst32(c, true, op2 == 2 ? 1 : 2, true, rn, rt, off, p, u, wb, pc); return; }  // LDRSB, LDRSH
    // LDRD (op2 2), STRD (op2 3)
    if (rt & 1) { undef32(c, pc); return; }
    const uint32_t base = rn == 15 ? (r32(c, 15) & ~3u) : (uint32_t)c.x[rn];
    const uint32_t o = u ? base + off : base - off, a = p ? o : base;
    const uint64_t e0 = c.excs;
    ldrd32(c, op2 == 2, a, rt, rt + 1, pc);
    if (c.excs == e0 && wb && rn != 15) c.x[rn] = o;
}
inline void Machine::ldrd32(Cpu& c, bool load, uint32_t a, unsigned rt, unsigned rt2, uint32_t pc) {
    if (load) {
        uint32_t lo, hi;
        if (!ld32(c, a, 4, lo) || !ld32(c, a + 4, 4, hi)) return;
        c.x[rt] = lo;
        if (rt2 == 15) bxTo(c, hi); else c.x[rt2] = hi;
    } else {
        const uint64_t v = (uint64_t)r32(c, rt2) << 32 | r32(c, rt);
        if ((a & 7) == 0) { wr(c, a, 8, v); return; }
        uint64_t pa;
        uint8_t* h;
        if (!xlate(c, a, 1, false, pa, h) || !xlate(c, a + 7, 1, false, pa, h)) return;
        if (!st32(c, a, 4, (uint32_t)v)) return;
        st32(c, a + 4, 4, (uint32_t)(v >> 32));
    }
    (void)pc;
}

// LDREX / STREX of every size, LDA / STL and their exclusive forms (A32)
inline void Machine::a32Exclusive(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned rn = (i >> 16) & 15, rd = (i >> 12) & 15, rt = i & 15;
    const unsigned sz = (i >> 21) & 3;  // 0 word, 1 doubleword, 2 byte, 3 halfword
    const bool l = i >> 20 & 1;
    const unsigned n = sz == 0 ? 4 : sz == 1 ? 8 : sz == 2 ? 1 : 2;
    const bool excl = (i >> 9) & 1;     // bit 9: exclusive; bit 8 clear: acquire / release (LDA, STL, LDAEX ...)
    if (((i >> 10) & 3) != 3 || (!excl && n == 8) || (v7only() && ((i >> 8) & 3) != 3)) { undef32(c, pc); return; }
    if (l) excl32Load(c, (uint32_t)c.x[rn], n, l ? rd : rt, rd + 1, excl, pc);
    else excl32Store(c, (uint32_t)c.x[rn], n, rd, rt, rt + 1, excl, pc);
}
inline void Machine::excl32Load(Cpu& c, uint32_t a, unsigned n, unsigned rt, unsigned rt2, bool excl, uint32_t pc) {
    if (a & (n - 1)) { c.far = a; exception(c, EC_DABT_LOW, F_ALIGN, pc); return; }
    uint64_t pa;
    uint8_t* h;
    if (!xlate(c, a, 0, false, pa, h)) return;
    uint64_t v;
    if (!rd(c, a, n, v)) return;
    if (excl) {
        setMonitor(c, pa, n);
        c.exVal[0] = v;
    }
    if (n == 8) { c.x[rt] = (uint32_t)v; c.x[rt2] = (uint32_t)(v >> 32); }
    else c.x[rt] = (uint32_t)v;
}
inline void Machine::excl32Store(Cpu& c, uint32_t a, unsigned n, unsigned rd, unsigned rt, unsigned rt2, bool excl, uint32_t pc) {
    if (a & (n - 1)) { c.far = a; exception(c, EC_DABT_LOW, F_ALIGN | 1u << 6, pc); return; }
    const uint64_t v = n == 8 ? (uint64_t)(uint32_t)c.x[rt2] << 32 | (uint32_t)c.x[rt] : (uint32_t)c.x[rt];
    if (!excl) { wr(c, a, n, v); return; }
    uint64_t pa;
    uint8_t* h;
    if (!xlate(c, a, 1, false, pa, h)) return;
    bool ok = c.exAddr != ~0ull && (c.exAddr & ~63ull) == (pa & ~63ull);
    if (ok && mt && h) {  // -mt: a host compare-and-swap against what the exclusive load read
        uint64_t expect = c.exVal[0];
        ok = hostCas(h + (pa & 0xfff), n, expect, v);
    } else if (ok && !wr(c, a, n, v)) return;
    clearMonitor(c);
    c.x[rd] = ok ? 0 : 1;
}

// MUL, MLA, MLS, UMULL, UMLAL, SMULL, SMLAL, UMAAL (A32)
inline void Machine::a32Multiply(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op = (i >> 20) & 15;  // bits 23:20
    const unsigned rd = (i >> 16) & 15, ra = (i >> 12) & 15, rm = (i >> 8) & 15, rn = i & 15;
    const bool s = op & 1;
    const uint32_t a = (uint32_t)c.x[rn], b = (uint32_t)c.x[rm];
    switch (op >> 1) {
        case 0: { const uint32_t r = a * b; c.x[rd] = r; if (s) nz32(c, r); return; }                          // MUL
        case 1: { const uint32_t r = a * b + (uint32_t)c.x[ra]; c.x[rd] = r; if (s) nz32(c, r); return; }     // MLA
        case 2: if (s) break; { uint64_t r = (uint64_t)a * b + (uint32_t)c.x[ra] + (uint32_t)c.x[rd]; c.x[ra] = (uint32_t)r; c.x[rd] = (uint32_t)(r >> 32); return; }  // UMAAL
        case 3: if (s) break; c.x[rd] = (uint32_t)c.x[ra] - a * b; return;                                    // MLS
        case 4: case 5: case 6: case 7: {
            const bool sg = op & 4, acc = op & 2;
            uint64_t r = sg ? (uint64_t)((int64_t)(int32_t)a * (int32_t)b) : (uint64_t)a * b;
            if (acc) r += (uint64_t)(uint32_t)c.x[rd] << 32 | (uint32_t)c.x[ra];
            c.x[ra] = (uint32_t)r;
            c.x[rd] = (uint32_t)(r >> 32);
            if (s) c.nzcv = (c.nzcv & 0x30000000u) | ((r >> 63) ? 0x80000000u : 0) | (r == 0 ? 0x40000000u : 0);
            return;
        }
    }
    undef32(c, pc);
}

// SMLA<x><y>, SMLAW<y>, SMULW<y>, SMLAL<x><y>, SMUL<x><y> (A32)
inline void Machine::a32HalfMul(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op = (i >> 21) & 3, rd = (i >> 16) & 15, ra = (i >> 12) & 15, rm = (i >> 8) & 15, rn = i & 15;
    halfMul32(c, op, (i >> 5) & 1, (i >> 6) & 1, rd, rn, rm, ra, pc);
}
// op: 0 SMLAxy, 1 SMLAWy / SMULWy (nh: SMULW), 2 SMLALxy, 3 SMULxy
inline void Machine::halfMul32(Cpu& c, unsigned op, bool nh, bool mh, unsigned rd, unsigned rn, unsigned rm, unsigned ra, uint32_t pc) {
    const uint32_t a = (uint32_t)c.x[rn], b = (uint32_t)c.x[rm];
    const int32_t hn = (int16_t)(nh ? a >> 16 : a), hm = (int16_t)(mh ? b >> 16 : b);
    switch (op) {
        case 0: {
            const int64_t r = (int64_t)hn * hm + (int32_t)c.x[ra];
            if (r != (int32_t)r) c.qflag = true;
            c.x[rd] = (uint32_t)r;
            return;
        }
        case 1: {
            const int64_t p = ((int64_t)(int32_t)a * hm) >> 16;
            if (nh) { c.x[rd] = (uint32_t)p; return; }  // SMULWy
            const int64_t r = p + (int32_t)c.x[ra];
            if (r != (int32_t)r) c.qflag = true;
            c.x[rd] = (uint32_t)r;
            return;
        }
        case 2: {
            const int64_t r = (int64_t)((uint64_t)(uint32_t)c.x[rd] << 32 | (uint32_t)c.x[ra]) + (int64_t)hn * hm;
            c.x[ra] = (uint32_t)r;
            c.x[rd] = (uint32_t)((uint64_t)r >> 32);
            return;
        }
        default: c.x[rd] = (uint32_t)(hn * hm); return;
    }
    (void)pc;
}

// The A32 miscellaneous instructions: MRS, MSR (register), BX, BXJ, BLX
// (register), CLZ, the saturating add/sub, BKPT, HVC/SMC (UNDEFINED at EL0)
inline void Machine::a32Misc(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op2 = (i >> 4) & 7, op = (i >> 21) & 3;
    const unsigned rn = (i >> 16) & 15, rd = (i >> 12) & 15, rm = i & 15;
    switch (op2) {
        case 0:
            if (i >> 9 & 1) { undef32(c, pc); return; }                    // banked-register forms
            if (c.aa32el1 && c.el == 1) {                                   // MRS, MSR at PL1
                if (op == 0 || op == 2) { c.x[rd] = mrs32(c, op == 2); return; }
                msr32(c, op == 3, rn, (uint32_t)c.x[rm], pc);
                return;
            }
            if (op == 0 || op == 2) {                                       // MRS
                if (op == 2) { undef32(c, pc); return; }                    // SPSR: EL1
                c.x[rd] = cpsr32(c) & 0xf80f0000u;
                return;
            }
            if (op == 1) { a32MsrApsr(c, (i >> 18) & 3, (uint32_t)c.x[rm]); return; }
            undef32(c, pc);
            return;
        case 1:
            if (op == 1) { bxTo(c, (uint32_t)c.x[rm]); return; }           // BX
            if (op == 3) {                                                  // CLZ
                const uint32_t v = (uint32_t)c.x[rm];
                c.x[rd] = v ? (uint32_t)__builtin_clz(v) : 32;
                return;
            }
            break;
        case 2: if (op == 1) { bxTo(c, (uint32_t)c.x[rm]); return; } break;  // BXJ: as BX (no Jazelle)
        case 3: if (op == 1) { const uint32_t t = (uint32_t)c.x[rm]; c.x[14] = pc + 4; bxTo(c, t); return; } break;  // BLX
        case 4: {                                                           // CRC32, CRC32C
            if (v7only()) break;
            const unsigned sz = op;
            const bool cc = i >> 9 & 1;
            c.x[rd] = crc32Step((uint32_t)c.x[rn], (uint32_t)c.x[rm], 1u << sz, cc);
            return;
        }
        case 5: {                                                           // QADD, QSUB, QDADD, QDSUB
            bool q = false;
            const int32_t a = (int32_t)c.x[rm];
            int32_t b = (int32_t)c.x[rn];
            if (op & 2) b = a32::sat(2ll * b, 32, q);
            const int32_t r = a32::sat(op & 1 ? (int64_t)a - b : (int64_t)a + b, 32, q);
            c.x[rd] = (uint32_t)r;
            if (q) c.qflag = true;
            return;
        }
        case 7:
            if ((op == 2 || op == 3) && c.aa32el1 && c.el == 1) { fwCall32(c); return; }  // HVC, SMC: the firmware
            if (op == 1) {                                                  // BKPT
                c.esrIl16 = false;
                exception(c, EC_BKPT32, (i >> 4 & 0xfff0) | (i & 15), pc);
                return;
            }
            break;
    }
    undef32(c, pc);
}

inline void Machine::a32MsrApsr(Cpu& c, unsigned mask, uint32_t v) {
    if (mask & 2) c.nzcv = v & 0xf0000000u, c.qflag = v >> 27 & 1;  // NZCVQ
    if (mask & 1) c.ge = (uint8_t)(v >> 16 & 15);                     // GE
}

inline void Machine::a32Hint(Cpu& c, unsigned h, uint32_t pc) {
    switch (h) {
        case 2: break;                                                      // WFE
        case 3: c.wfi = true; break;                                        // WFI
        default: break;                                                     // NOP, YIELD, SEV, SEVL, CSDB, ESB ...
    }
    (void)pc;
}

// The unconditional A32 instructions: barriers, CLREX, PLD, BLX (immediate),
// SETEND (UNDEFINED), the Advanced SIMD data processing and loads / stores.
inline void Machine::a32Uncond(Cpu& c, uint32_t i, uint32_t pc) {
    if ((i & 0xfe000000) == 0xf2000000) { advSimd32(c, i, pc, false); return; }  // Advanced SIMD data processing
    if ((i & 0xff100000) == 0xf4000000) { advSimdLdSt32(c, i, pc); return; }      // Advanced SIMD element / structure
    if ((i & 0xfffffff0) == 0xf57ff010 || (i & 0xfffffff0) == 0xf57ff040 || (i & 0xfffffff0) == 0xf57ff050 ||
        (i & 0xfffffff0) == 0xf57ff060) {                                     // CLREX, DSB, DMB, ISB
        if ((i & 0xf0) == 0x10) clearMonitor(c);
        return;
    }
    if ((i & 0xfd700000) == 0xf5500000 || (i & 0xfd700000) == 0xf5100000 || (i & 0xff700000) == 0xf4500000 ||
        (i & 0xfd700010) == 0xf7500000 || (i & 0xfd700010) == 0xf7100000 || (i & 0xff700010) == 0xf6500000)
        return;                                                                // PLD, PLDW, PLI
    if ((i & 0xfe000000) == 0xfa000000) {                                      // BLX (immediate)
        const uint32_t t = pc + 8 + (uint32_t)((int32_t)(i << 8) >> 6) + ((i >> 23) & 2);
        c.x[14] = pc + 4;
        c.thumb = true;
        c.pc = t;
        return;
    }
    if ((i & 0xff000e10) == 0xfe000a00 && !v7only()) { vfp32(c, i, pc); return; }  // VSEL, VMAXNM, VRINT{A,N,P,M}, VCVT{A,N,P,M}
    if (c.aa32el1) {
        if ((i & 0xfff1fe20) == 0xf1000000) {                                 // CPS
            cps32(c, (i >> 18) & 3, i >> 17 & 1, (i >> 6) & 7, i & 31);
            return;
        }
        if ((i & 0xfe5fffe0) == 0xf84d0500) {                                 // SRS
            srs32(c, i & 31, i >> 24 & 1, i >> 23 & 1, i >> 21 & 1, pc);
            return;
        }
        if ((i & 0xfe50ffff) == 0xf8100a00) {                                 // RFE
            rfe32(c, (i >> 16) & 15, i >> 24 & 1, i >> 23 & 1, i >> 21 & 1, pc);
            return;
        }
    }
    if ((i & 0xfe000000) == 0xfc000000 || (i & 0xff000000) == 0xfe000000) { a32Coproc(c, i, pc, true); return; }  // MCR2 ...
    undef32(c, pc);
}

// The A32 media instructions (op1 011, bit 4 set)
inline void Machine::a32Media(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op1 = (i >> 20) & 31, op2 = (i >> 5) & 7;
    const unsigned rn = (i >> 16) & 15, rd = (i >> 12) & 15, rs = (i >> 8) & 15, rm = i & 15;
    if ((op1 & 0x1c) == 0x00) { parallel32(c, op1 & 3, op2, rd, rn, rm, pc, false); return; }   // signed
    if ((op1 & 0x1c) == 0x04) { parallel32(c, op1 & 3, op2, rd, rn, rm, pc, true); return; }    // unsigned
    if ((op1 & 0x18) == 0x08) {  // packing, unpacking, saturation, reversal
        if (op1 == 0x08 && (op2 & 1) == 0) {                                  // PKHBT, PKHTB
            const bool tb = op2 & 2;
            const unsigned sh = (i >> 7) & 31;
            pkh32(c, tb, rd, rn, rm, sh);
            return;
        }
        if ((op1 & 0x1a) == 0x0a && (op2 & 1) == 0) {                         // SSAT, USAT
            const unsigned t = (op2 >> 1) & 1;
            sat32(c, (op1 >> 2) & 1, rd, (i >> 16) & 31, rm, t ? 2 : 0, (i >> 7) & 31);
            return;
        }
        if (op2 == 3) {                                                       // extends (with an add when rn != 15)
            extend32(c, op1 & 7, rd, rn, rm, ((i >> 10) & 3) * 8);
            return;
        }
        if (op2 == 1) {
            if (op1 == 0x0a) { sat16(c, false, rd, rn & 15, rm); return; }    // SSAT16
            if (op1 == 0x0e) { sat16(c, true, rd, rn & 15, rm); return; }     // USAT16
            if (op1 == 0x0b) { c.x[rd] = __builtin_bswap32((uint32_t)c.x[rm]); return; }  // REV
            if (op1 == 0x0f) {                                                // RBIT
                uint32_t v = (uint32_t)c.x[rm], r = 0;
                for (int k = 0; k < 32; k++) r |= ((v >> k) & 1) << (31 - k);
                c.x[rd] = r;
                return;
            }
        }
        if (op2 == 5) {
            if (op1 == 0x0b) { const uint32_t v = (uint32_t)c.x[rm]; c.x[rd] = (v & 0xff00ff00u) >> 8 | (v & 0x00ff00ffu) << 8; return; }  // REV16
            if (op1 == 0x0f) { const uint32_t v = (uint32_t)c.x[rm]; c.x[rd] = (uint32_t)(int32_t)(int16_t)((v & 0xff) << 8 | (v >> 8 & 0xff)); return; }  // REVSH
            if (op1 == 0x08) { sel32(c, rd, rn, rm); return; }                // SEL
        }
        undef32(c, pc);
        return;
    }
    if ((op1 & 0x18) == 0x10) {  // signed multiplies (SMLAD .. SMMLS), SDIV, UDIV
        mulMedia32(c, op1 & 7, op2, rn, rd, rs, rm, pc);  // destination bits 19:16, accumulator bits 15:12
        return;
    }
    if (op1 == 0x18 && op2 == 0) {                                            // USAD8, USADA8
        usad32(c, rn, rm, rs, rd);
        return;
    }
    if ((op1 & 0x1e) == 0x1a && (op2 & 3) == 2) {                             // SBFX
        bfx32(c, true, rd, rm, (i >> 7) & 31, (i >> 16) & 31);
        return;
    }
    if ((op1 & 0x1e) == 0x1e && (op2 & 3) == 2) {                             // UBFX
        bfx32(c, false, rd, rm, (i >> 7) & 31, (i >> 16) & 31);
        return;
    }
    if ((op1 & 0x1e) == 0x1c && (op2 & 3) == 0) {                             // BFC, BFI
        bfi32(c, rd, rm == 15 ? -1 : (int)rm, (i >> 7) & 31, (i >> 16) & 31);
        return;
    }
    if (op1 == 0x1f && op2 == 7) {                                            // UDF
        undef32(c, pc);
        return;
    }
    undef32(c, pc);
}

// The parallel add/subtract instructions. op1: 1 S/U, 2 Q/UQ, 3 SH/UH;
// op2: 0 ADD16, 1 ASX, 2 SAX, 3 SUB16, 4 ADD8, 7 SUB8.
inline void Machine::parallel32(Cpu& c, unsigned op1, unsigned op2, unsigned rd, unsigned rn, unsigned rm, uint32_t pc, bool uns) {
    if (op1 == 0 || op2 == 5 || op2 == 6) { undef32(c, pc); return; }
    const uint32_t a = (uint32_t)c.x[rn], b = (uint32_t)c.x[rm];
    uint32_t r = 0;
    unsigned ge = 0;
    auto h = [&](uint32_t v, unsigned k) -> int64_t { return uns ? (int64_t)(uint16_t)(v >> (16 * k)) : (int64_t)(int16_t)(v >> (16 * k)); };
    auto by = [&](uint32_t v, unsigned k) -> int64_t { return uns ? (int64_t)(uint8_t)(v >> (8 * k)) : (int64_t)(int8_t)(v >> (8 * k)); };
    auto put = [&](int64_t x, unsigned bits, unsigned k, bool add) {
        int64_t v = x;
        bool q;
        if (op1 == 2) v = uns ? (int64_t)a32::usat(x, bits, q) : (int64_t)a32::sat(x, bits, q);
        else if (op1 == 3) v = x >> 1;
        r |= ((uint32_t)v & ((1u << bits) - 1)) << (bits * k);
        if (op1 == 1) {
            const bool g = uns ? (add ? x >= (1ll << bits) : x >= 0) : x >= 0;
            if (g) ge |= (bits == 16 ? 3u : 1u) << (bits == 16 ? 2 * k : k);
        }
    };
    switch (op2) {
        case 0: put(h(a, 0) + h(b, 0), 16, 0, true); put(h(a, 1) + h(b, 1), 16, 1, true); break;   // ADD16
        case 1: put(h(a, 0) - h(b, 1), 16, 0, false); put(h(a, 1) + h(b, 0), 16, 1, true); break;  // ASX
        case 2: put(h(a, 0) + h(b, 1), 16, 0, true); put(h(a, 1) - h(b, 0), 16, 1, false); break;  // SAX
        case 3: put(h(a, 0) - h(b, 0), 16, 0, false); put(h(a, 1) - h(b, 1), 16, 1, false); break;  // SUB16
        case 4: for (unsigned k = 0; k < 4; k++) put(by(a, k) + by(b, k), 8, k, true); break;      // ADD8
        case 7: for (unsigned k = 0; k < 4; k++) put(by(a, k) - by(b, k), 8, k, false); break;     // SUB8
    }
    c.x[rd] = r;
    if (op1 == 1) c.ge = (uint8_t)ge;
}
inline void Machine::pkh32(Cpu& c, bool tb, unsigned rd, unsigned rn, unsigned rm, unsigned sh) {
    const uint32_t a = (uint32_t)c.x[rn];
    bool co;
    if (tb) {
        const uint32_t b = a32::shiftC((uint32_t)c.x[rm], 2, sh ? sh : 32, false, co);
        c.x[rd] = (a & 0xffff0000u) | (b & 0xffff);
    } else {
        const uint32_t b = (uint32_t)c.x[rm] << sh;
        c.x[rd] = (b & 0xffff0000u) | (a & 0xffff);
    }
}
// SSAT / USAT (uns) to sat_imm (+1 for SSAT) bits of rm shifted (type 0 LSL, 2 ASR)
inline void Machine::sat32(Cpu& c, bool uns, unsigned rd, unsigned satImm, unsigned rm, unsigned type, unsigned imm5) {
    bool co, q = false;
    const int32_t v = (int32_t)a32::shiftC((uint32_t)c.x[rm], type, a32::immShift(type, imm5), false, co);
    c.x[rd] = uns ? a32::usat(v, satImm, q) : (uint32_t)a32::sat(v, satImm + 1, q);
    if (q) c.qflag = true;
}
inline void Machine::sat16(Cpu& c, bool uns, unsigned rd, unsigned satImm, unsigned rm) {
    bool q = false;
    const uint32_t v = (uint32_t)c.x[rm];
    uint32_t r = 0;
    for (unsigned k = 0; k < 2; k++) {
        const int32_t h = (int16_t)(v >> (16 * k));
        const uint32_t s = uns ? a32::usat(h, satImm, q) : (uint32_t)a32::sat(h, satImm + 1, q);
        r |= (s & 0xffff) << (16 * k);
    }
    c.x[rd] = r;
    if (q) c.qflag = true;
}
// SXTAB16 .. UXTH (op: bits 22:20 of the A32 encoding; rn 15: no add)
inline void Machine::extend32(Cpu& c, unsigned op, unsigned rd, unsigned rn, unsigned rm, unsigned rot) {
    const uint32_t v = a32::ror((uint32_t)c.x[rm], rot);
    const uint32_t a = rn == 15 ? 0 : (uint32_t)c.x[rn];
    uint32_t r;
    switch (op) {
        case 0: r = ((a & 0xffff) + (uint32_t)(int32_t)(int8_t)v) & 0xffff;                               // SXTB16
                r |= ((a >> 16) + (uint32_t)(int32_t)(int8_t)(v >> 16)) << 16; break;
        case 2: r = a + (uint32_t)(int32_t)(int8_t)v; break;                                              // SXTB
        case 3: r = a + (uint32_t)(int32_t)(int16_t)v; break;                                             // SXTH
        case 4: r = ((a & 0xffff) + (v & 0xff)) & 0xffff; r |= ((a >> 16) + ((v >> 16) & 0xff)) << 16; break;  // UXTB16
        case 6: r = a + (v & 0xff); break;                                                                // UXTB
        case 7: r = a + (v & 0xffff); break;                                                              // UXTH
        default: r = 0; break;
    }
    c.x[rd] = r;
}
inline void Machine::sel32(Cpu& c, unsigned rd, unsigned rn, unsigned rm) {
    const uint32_t a = (uint32_t)c.x[rn], b = (uint32_t)c.x[rm];
    uint32_t r = 0;
    for (unsigned k = 0; k < 4; k++) r |= ((c.ge >> k & 1) ? a : b) & (0xffu << (8 * k));
    c.x[rd] = r;
}
inline void Machine::usad32(Cpu& c, unsigned rd, unsigned rm, unsigned rn, unsigned ra) {
    const uint32_t a = (uint32_t)c.x[rn], b = (uint32_t)c.x[rm];
    uint32_t s = 0;
    for (unsigned k = 0; k < 4; k++) {
        const int d = (int)((a >> (8 * k)) & 0xff) - (int)((b >> (8 * k)) & 0xff);
        s += (uint32_t)(d < 0 ? -d : d);
    }
    c.x[rd] = s + (ra == 15 ? 0 : (uint32_t)c.x[ra]);
}
inline void Machine::bfx32(Cpu& c, bool sg, unsigned rd, unsigned rn, unsigned lsb, unsigned widthm1) {
    const uint32_t v = (uint32_t)c.x[rn];
    const unsigned w = widthm1 + 1;
    if (lsb + w > 32) return;  // UNPREDICTABLE
    uint32_t r = (v >> lsb) & (w == 32 ? ~0u : ((1u << w) - 1));
    if (sg && w < 32 && (r >> (w - 1) & 1)) r |= ~0u << w;
    c.x[rd] = r;
}
inline void Machine::bfi32(Cpu& c, unsigned rd, int rn, unsigned lsb, unsigned msb) {
    if (msb < lsb) return;  // UNPREDICTABLE
    const unsigned w = msb - lsb + 1;
    const uint32_t mask = (w == 32 ? ~0u : ((1u << w) - 1)) << lsb;
    const uint32_t src = rn < 0 ? 0 : (uint32_t)c.x[rn] << lsb;
    c.x[rd] = ((uint32_t)c.x[rd] & ~mask) | (src & mask);
}
// SMLAD, SMLSD, SMUAD, SMUSD, SMLALD, SMLSLD, SMMLA, SMMLS, SMMUL, SDIV, UDIV
// (op1: bits 22:20 of A32; op2: bits 7:5; rd: the destination (A32 bits
// 19:16), ra: the accumulator (bits 15:12; 15 none for the non-L forms))
inline void Machine::mulMedia32(Cpu& c, unsigned op1, unsigned op2, unsigned rd, unsigned ra, unsigned rm, unsigned rn, uint32_t pc) {
    const uint32_t a = (uint32_t)c.x[rn], b0 = (uint32_t)c.x[rm];
    if (op1 == 1 || op1 == 3) {  // SDIV, UDIV (op2 0)
        if (op2 != 0) { undef32(c, pc); return; }
        if (b0 == 0) { c.x[rd] = 0; return; }
        if (op1 == 1) c.x[rd] = (a == 0x80000000u && b0 == 0xffffffffu) ? a : (uint32_t)((int32_t)a / (int32_t)b0);
        else c.x[rd] = a / b0;
        return;
    }
    const bool x = op2 & 1;
    const uint32_t b = x ? a32::ror(b0, 16) : b0;
    const int64_t p1 = (int64_t)(int16_t)a * (int16_t)b, p2 = (int64_t)(int16_t)(a >> 16) * (int16_t)(b >> 16);
    if (op1 == 0) {  // SMLAD/SMUAD (op2 0x), SMLSD/SMUSD (op2 01x)
        const int64_t s = (op2 >> 1) & 1 ? p1 - p2 : p1 + p2;
        const int64_t r = s + (ra == 15 ? 0 : (int32_t)c.x[ra]);
        if (op2 >= 4) { undef32(c, pc); return; }
        if (r != (int32_t)r) c.qflag = true;
        c.x[rd] = (uint32_t)r;
        return;
    }
    if (op1 == 4) {  // SMLALD, SMLSLD: rd = high, ra = low
        const int64_t s = (op2 >> 1) & 1 ? p1 - p2 : p1 + p2;
        const int64_t acc = (int64_t)((uint64_t)(uint32_t)c.x[rd] << 32 | (uint32_t)c.x[ra]);
        const uint64_t r = (uint64_t)(acc + s);
        c.x[ra] = (uint32_t)r;
        c.x[rd] = (uint32_t)(r >> 32);
        return;
    }
    if (op1 == 5) {  // SMMLA/SMMUL (op2 00x), SMMLS (op2 11x); R: round
        const bool round = op2 & 1;
        int64_t p = (int64_t)(int32_t)a * (int32_t)b0;
        int64_t acc = ra == 15 ? 0 : (int64_t)((uint64_t)(uint32_t)c.x[ra] << 32);
        int64_t r = (op2 >> 1) == 3 ? acc - p : acc + p;
        if (round) r += 0x80000000ll;
        c.x[rd] = (uint32_t)((uint64_t)r >> 32);
        return;
    }
    undef32(c, pc);
}

// CP15 / CP14 / CP10-11 accesses (MCR, MRC, MCRR, MRRC, LDC, STC, CDP) and
// the VFP instructions in the coprocessor space. uncond: the A32 cond 1111
// forms (MCR2 ...).
inline void Machine::a32Coproc(Cpu& c, uint32_t i, uint32_t pc, bool uncond) {
    const unsigned cp = (i >> 8) & 15;
    if (!uncond && (cp == 10 || cp == 11)) { vfp32(c, i, pc); return; }
    if (!uncond && cp == 14 && c.aa32el1 && c.el == 1 && (i & 0x0f000010) == 0x0e000010 && ((i >> 21) & 7) == 0) {
        // CP14 debug registers at PL1: none implemented (DBGDIDR 0: no debug
        // architecture), read as zero, writes ignored
        const unsigned rt = (i >> 12) & 15;
        if (i >> 20 & 1) { if (rt == 15) c.nzcv = 0; else c.x[rt] = 0; }
        return;
    }
    if (uncond || cp != 15) { undef32(c, pc); return; }
    if ((i & 0x0f000010) == 0x0e000010) {  // MCR / MRC
        const bool l = i >> 20 & 1;
        const unsigned opc1 = (i >> 21) & 7, crn = (i >> 16) & 15, rt = (i >> 12) & 15, crm = i & 15, opc2 = (i >> 5) & 7;
        if (c.aa32el1 && c.el == 1) {
            uint32_t v = rt == 15 ? 0 : (uint32_t)c.x[rt];
            if (!cp15pl1(c, l, opc1, crn, crm, opc2, v)) { undef32(c, pc); return; }
            if (l) { if (rt == 15) c.nzcv = v & 0xf0000000u; else c.x[rt] = v; }
            return;
        }
        cp15(c, l, opc1, crn, crm, opc2, rt, pc);
        return;
    }
    if ((i & 0x0fe00000) == 0x0c400000) {  // MCRR / MRRC
        const bool l = i >> 20 & 1;
        const unsigned rt2 = (i >> 16) & 15, rt = (i >> 12) & 15, opc1 = (i >> 4) & 15, crm = i & 15;
        if (c.aa32el1 && c.el == 1) {
            uint64_t v = (uint32_t)c.x[rt] | (uint64_t)(uint32_t)c.x[rt2] << 32;
            if (!cp15dpl1(c, l, opc1, crm, v)) { undef32(c, pc); return; }
            if (l) { c.x[rt] = (uint32_t)v; c.x[rt2] = (uint32_t)(v >> 32); }
            return;
        }
        cp15d(c, l, opc1, crm, rt, rt2, pc);
        return;
    }
    undef32(c, pc);
}
// The CP15 registers EL0 reaches: the thread ID registers, the generic
// timer's frequency and counters, the CP15 barriers (SCTLR_EL1.CP15BEN).
inline void Machine::cp15(Cpu& c, bool l, unsigned opc1, unsigned crn, unsigned crm, unsigned opc2, unsigned rt, uint32_t pc) {
    auto rdv = [&](uint64_t v) { if (!l) return false; if (rt == 15) c.nzcv = (uint32_t)v & 0xf0000000u; else c.x[rt] = (uint32_t)v; return true; };
    bool ok = false;
    if (opc1 == 0 && crn == 13 && crm == 0 && opc2 == 3) ok = rdv(c.tpidrro0);                  // TPIDRURO
    else if (opc1 == 0 && crn == 13 && crm == 0 && opc2 == 2) {                                 // TPIDRURW
        if (l) ok = rdv(c.tpidr0); else { c.tpidr0 = (c.tpidr0 & ~0xffffffffull) | (uint32_t)c.x[rt]; ok = true; }
    } else if (opc1 == 0 && crn == 14 && crm == 0 && opc2 == 0) ok = (c.cntkctl & 3) && rdv(timerHz);  // CNTFRQ
    else if (opc1 == 0 && crn == 7 && ((crm == 10 && (opc2 == 4 || opc2 == 5)) || (crm == 5 && opc2 == 4))) {  // CP15DSB, CP15DMB, CP15ISB
        ok = !l && (c.sctlr >> 5 & 1);  // SCTLR_EL1.CP15BEN; else UNDEFINED (the kernel may emulate them)
    }
    if (!ok && !(opc1 == 0 && crn == 14 && crm == 0 && opc2 == 0 && l)) { undef32(c, pc); return; }
    if (!ok) {
        // CNTFRQ with CNTKCTL_EL1 denying it: trapped to EL1 (EC 0x03), the kernel may emulate it
        c.esrIl16 = c.thumb && c.insnLen == 2;
        const uint32_t iss = 0xeu << 20 /* CV 1, COND 0b1110 */ | opc2 << 17 | opc1 << 14 | crn << 10 | rt << 5 | crm << 1 | (l ? 1 : 0);
        exception(c, EC_CP15RT, iss | 1u << 24, pc);
    }
}
inline void Machine::cp15d(Cpu& c, bool l, unsigned opc1, unsigned crm, unsigned rt, unsigned rt2, uint32_t pc) {
    if (!l || crm != 14 || opc1 > 1) { undef32(c, pc); return; }
    if (c.cntkctl & (opc1 == 1 ? 2 : 1)) {  // CNTVCT, CNTPCT
        const uint64_t v = opc1 == 1 ? counterRead(c) - c.cntvoff : counterRead(c);
        c.x[rt] = (uint32_t)v;
        c.x[rt2] = (uint32_t)(v >> 32);
        return;
    }
    c.esrIl16 = c.thumb && c.insnLen == 2;
    exception(c, EC_CP15RRT, 1u << 24 | 0xeu << 20 | opc1 << 16 | rt2 << 10 | rt << 5 | crm << 1 | (l ? 1 : 0), pc);
}

// ============================================================ T32 (F3)
// A 16-bit T32 instruction.
inline void Machine::execT16(Cpu& c, uint32_t i, uint32_t pc, bool inIt) {
    const bool setf = !inIt;  // outside an IT block, the 16-bit data-processing forms set the flags
    const unsigned rd = i & 7, rn = (i >> 3) & 7;
    switch (i >> 10) {
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: {  // shift (immediate)
            const unsigned t = (i >> 11) & 3, imm5 = (i >> 6) & 31;
            if (t == 0 && imm5 == 0) {                                        // MOVS (register)
                const uint32_t v = (uint32_t)c.x[rn];
                c.x[rd] = v;
                if (setf) nz32(c, v);
                return;
            }
            bool co;
            const uint32_t r = a32::shiftC((uint32_t)c.x[rn], t, a32::immShift(t, imm5), c.nzcv >> 29 & 1, co);
            c.x[rd] = r;
            if (setf) { nz32(c, r); c.nzcv = (c.nzcv & ~0x20000000u) | (co ? 0x20000000u : 0); }
            return;
        }
        case 0x06: case 0x07: {                                               // ADD, SUB (register, 3-bit immediate)
            const bool sub = i >> 9 & 1, imm = i >> 10 & 1;
            const uint32_t b = imm ? (i >> 6) & 7 : (uint32_t)c.x[(i >> 6) & 7];
            c.x[rd] = sub ? add32(c, (uint32_t)c.x[rn], ~b, 1, setf) : add32(c, (uint32_t)c.x[rn], b, 0, setf);
            return;
        }
        case 0x08: case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f: {  // MOV, CMP, ADD, SUB (8-bit imm)
            const unsigned r = (i >> 8) & 7, op = (i >> 11) & 3;
            const uint32_t imm = i & 0xff, a = (uint32_t)c.x[r];
            switch (op) {
                case 0: c.x[r] = imm; if (setf) nz32(c, imm); break;
                case 1: add32(c, a, ~imm, 1, true); break;
                case 2: c.x[r] = add32(c, a, imm, 0, setf); break;
                default: c.x[r] = add32(c, a, ~imm, 1, setf); break;
            }
            return;
        }
        case 0x10: {                                                          // data processing (register)
            const unsigned op = (i >> 6) & 15;
            const uint32_t a = (uint32_t)c.x[rd], b = (uint32_t)c.x[rn];
            const unsigned cin = c.nzcv >> 29 & 1;
            bool co = cin;
            uint32_t r = 0;
            bool logical = true, write = true;
            switch (op) {
                case 0: r = a & b; break;                                                     // AND
                case 1: r = a ^ b; break;                                                     // EOR
                case 2: r = a32::shiftRegC(a, 0, b & 0xff, cin, co); break;                      // LSL
                case 3: r = a32::shiftRegC(a, 1, b & 0xff, cin, co); break;                      // LSR
                case 4: r = a32::shiftRegC(a, 2, b & 0xff, cin, co); break;                      // ASR
                case 5: r = add32(c, a, b, cin, setf); logical = false; break;                // ADC
                case 6: r = add32(c, a, ~b, cin, setf); logical = false; break;               // SBC
                case 7: r = a32::shiftRegC(a, 3, b & 0xff, cin, co); break;  // ROR
                case 8: r = a & b; write = false; break;                                      // TST
                case 9: r = add32(c, 0, ~b, 1, setf); logical = false; break;                 // RSB #0
                case 10: add32(c, a, ~b, 1, true); logical = false; write = false; break;     // CMP
                case 11: add32(c, a, b, 0, true); logical = false; write = false; break;      // CMN
                case 12: r = a | b; break;                                                    // ORR
                case 13: r = a * b; if (setf) nz32(c, r); logical = false; break;             // MUL
                case 14: r = a & ~b; break;                                                   // BIC
                default: r = ~b; break;                                                       // MVN
            }
            if (logical && (setf || !write)) { nz32(c, r); c.nzcv = (c.nzcv & ~0x20000000u) | (co ? 0x20000000u : 0); }
            if (write) c.x[rd] = r;
            return;
        }
        case 0x11: {                                                          // special data processing, BX, BLX
            const unsigned op = (i >> 8) & 3, rdn = (i & 7) | ((i >> 4) & 8), rm = (i >> 3) & 15;
            switch (op) {
                case 0: setR(c, rdn, r32(c, rdn) + r32(c, rm)); return;                       // ADD (high registers)
                case 1: add32(c, r32(c, rdn), ~r32(c, rm), 1, true); return;                  // CMP (high registers)
                case 2: setR(c, rdn, r32(c, rm)); return;                                     // MOV (high registers)
                default:
                    if (i >> 7 & 1) { const uint32_t t = r32(c, rm); c.x[14] = (pc + 2) | 1; bxTo(c, t); return; }  // BLX
                    bxTo(c, r32(c, rm));                                                      // BX
                    return;
            }
        }
        case 0x12: case 0x13: {                                               // LDR (literal)
            const uint32_t a = ((pc + 4) & ~3u) + ((i & 0xff) << 2);
            uint32_t v;
            if (ld32(c, a, 4, v)) c.x[(i >> 8) & 7] = v;
            return;
        }
        default: break;
    }
    const unsigned op4 = i >> 12;
    if (op4 == 5) {                                                           // load / store (register offset)
        const unsigned opb = (i >> 9) & 7, rm = (i >> 6) & 7;
        const uint32_t a = (uint32_t)c.x[rn] + (uint32_t)c.x[rm];
        static const uint8_t sz[8] = {4, 2, 1, 1, 4, 2, 1, 2};
        uint32_t v;
        switch (opb) {
            case 0: case 1: case 2: st32(c, a, sz[opb], (uint32_t)c.x[rd]); return;  // STR, STRH, STRB
            case 3: if (ld32(c, a, 1, v)) c.x[rd] = (uint32_t)(int32_t)(int8_t)v; return;  // LDRSB
            case 7: if (ld32(c, a, 2, v)) c.x[rd] = (uint32_t)(int32_t)(int16_t)v; return;  // LDRSH
            default: if (ld32(c, a, sz[opb], v)) c.x[rd] = v; return;                // LDR, LDRH, LDRB
        }
    }
    if (op4 == 6 || op4 == 7 || op4 == 8) {                                   // load / store (immediate)
        const bool l = i >> 11 & 1;
        const unsigned n = op4 == 6 ? 4 : op4 == 7 ? 1 : 2;
        const uint32_t a = (uint32_t)c.x[rn] + ((i >> 6) & 31) * n;
        uint32_t v;
        if (l) { if (ld32(c, a, n, v)) c.x[rd] = v; }
        else st32(c, a, n, (uint32_t)c.x[rd]);
        return;
    }
    if (op4 == 9) {                                                           // LDR / STR (SP-relative)
        const unsigned r = (i >> 8) & 7;
        const uint32_t a = (uint32_t)c.x[13] + ((i & 0xff) << 2);
        uint32_t v;
        if (i >> 11 & 1) { if (ld32(c, a, 4, v)) c.x[r] = v; }
        else st32(c, a, 4, (uint32_t)c.x[r]);
        return;
    }
    if (op4 == 10) {                                                          // ADR, ADD (SP plus immediate)
        const unsigned r = (i >> 8) & 7;
        c.x[r] = (i >> 11 & 1) ? (uint32_t)c.x[13] + ((i & 0xff) << 2) : ((pc + 4) & ~3u) + ((i & 0xff) << 2);
        return;
    }
    if (op4 == 11) {                                                          // miscellaneous
        if ((i & 0xff00) == 0xb000) {                                         // ADD / SUB SP, SP, #imm
            const uint32_t imm = (i & 0x7f) << 2;
            c.x[13] = (i >> 7 & 1) ? (uint32_t)c.x[13] - imm : (uint32_t)c.x[13] + imm;
            return;
        }
        if ((i & 0xf500) == 0xb100) {                                         // CBZ, CBNZ
            const bool nz = i >> 11 & 1;
            const uint32_t imm = ((i >> 3) & 0x40) | ((i >> 2) & 0x3e);
            if (((uint32_t)c.x[rd] == 0) != nz) c.pc = pc + 4 + imm;
            return;
        }
        if ((i & 0xff00) == 0xb200) {                                         // SXTH, SXTB, UXTH, UXTB
            const uint32_t v = (uint32_t)c.x[rn];
            switch ((i >> 6) & 3) {
                case 0: c.x[rd] = (uint32_t)(int32_t)(int16_t)v; break;
                case 1: c.x[rd] = (uint32_t)(int32_t)(int8_t)v; break;
                case 2: c.x[rd] = v & 0xffff; break;
                default: c.x[rd] = v & 0xff; break;
            }
            return;
        }
        if ((i & 0xfe00) == 0xb400) {                                         // PUSH
            const uint32_t list = (i & 0xff) | ((i >> 8) & 1) << 14;
            ldm32(c, false, 13, list, true, false, true, pc);
            return;
        }
        if ((i & 0xfe00) == 0xbc00) {                                         // POP
            const uint32_t list = (i & 0xff) | ((i >> 8) & 1) << 15;
            ldm32(c, true, 13, list, false, true, true, pc);
            return;
        }
        if ((i & 0xffe8) == 0xb660) {                                         // CPS
            if (c.aa32el1) { cps32(c, i >> 4 & 1 ? 3 : 2, false, i & 7, 0); return; }
            undef32(c, pc);
            return;
        }
        if ((i & 0xfff7) == 0xb650) { undef32(c, pc); return; }               // SETEND
        if ((i & 0xff00) == 0xba00) {                                         // REV, REV16, REVSH (HLT is 0xba80)
            const uint32_t v = (uint32_t)c.x[rn];
            switch ((i >> 6) & 3) {
                case 0: c.x[rd] = __builtin_bswap32(v); return;
                case 1: c.x[rd] = (v & 0xff00ff00u) >> 8 | (v & 0x00ff00ffu) << 8; return;
                case 3: c.x[rd] = (uint32_t)(int32_t)(int16_t)((v & 0xff) << 8 | (v >> 8 & 0xff)); return;
                default: undef32(c, pc); return;
            }
        }
        if ((i & 0xff00) == 0xbe00) { c.esrIl16 = true; exception(c, EC_BKPT32, i & 0xff, pc); return; }  // BKPT
        if ((i & 0xff00) == 0xbf00) {                                         // IT, hints
            if (i & 0xf) {
                if (inIt) { undef32(c, pc); return; }
                c.itState = (uint8_t)(i & 0xff);
                return;
            }
            a32Hint(c, (i >> 4) & 15, pc);
            return;
        }
        undef32(c, pc);
        return;
    }
    if (op4 == 12) {                                                          // STM, LDM
        const unsigned r = (i >> 8) & 7;
        const uint32_t list = i & 0xff;
        const bool l = i >> 11 & 1;
        ldm32(c, l, r, list, false, true, !(l && (list >> r & 1)), pc);
        return;
    }
    if (op4 == 13) {                                                          // B<c>, UDF, SVC
        const unsigned cd = (i >> 8) & 15;
        if (cd == 15) { c.esrIl16 = true; exception(c, EC_SVC32, i & 0xff, pc + 2); return; }
        if (cd == 14) { undef32(c, pc); return; }
        if (cond32(c, cd)) c.pc = pc + 4 + (uint32_t)((int32_t)(int8_t)(i & 0xff) << 1);
        return;
    }
    if (op4 == 14) {                                                          // B
        c.pc = pc + 4 + (uint32_t)((int32_t)(i << 21) >> 20);
        return;
    }
    undef32(c, pc);
}

// A 32-bit T32 instruction (hw1 in bits 31:16).
inline void Machine::execT32(Cpu& c, uint32_t i, uint32_t pc, bool inIt) {
    (void)inIt;
    const unsigned op1 = (i >> 27) & 3, op2 = (i >> 20) & 0x7f;
    const unsigned rn = (i >> 16) & 15, rd = (i >> 8) & 15, rt = (i >> 12) & 15, rm = i & 15;
    if (op1 == 1) {
        if ((op2 & 0x64) == 0x00) {  // load / store multiple
            const unsigned op = (op2 >> 3) & 3;
            const bool l = op2 & 1, w = op2 >> 1 & 1;
            if (op == 1 || op == 2) { ldm32(c, l, rn, i & 0xffff, op == 2, op == 1, w, pc); return; }  // IA, DB
            if (c.aa32el1 && (op == 0 || op == 3)) {                        // SRS, RFE (DB, IA)
                if (l) rfe32(c, rn, op == 0, op == 3, w, pc);
                else srs32(c, i & 31, op == 0, op == 3, w, pc);
                return;
            }
            undef32(c, pc);
            return;
        }
        if ((op2 & 0x64) == 0x04) { t32DualExcl(c, i, pc); return; }       // load/store dual, exclusive, TBB/TBH
        if ((op2 & 0x60) == 0x20) {                                         // data processing (shifted register)
            const unsigned type = (i >> 4) & 3, imm5 = ((i >> 10) & 0x1c) | ((i >> 6) & 3);
            bool carry = c.nzcv >> 29 & 1, co;
            const uint32_t b = a32::shiftC((uint32_t)c.x[rm], type, a32::immShift(type, imm5), carry, co);
            t32DataProc(c, (op2 >> 1) & 15, op2 & 1, rd, rn, b, co, pc, false, i);
            return;
        }
        if (op2 & 0x40) { t32Coproc(c, i, pc); return; }                    // coprocessor, Advanced SIMD, VFP
    } else if (op1 == 2) {
        if (!(i & 0x8000)) {
            if (!(op2 & 0x20)) {                                            // data processing (modified immediate)
                const uint32_t imm12 = ((i >> 15) & 0x800) | ((i >> 4) & 0x700) | (i & 0xff);
                bool carry = c.nzcv >> 29 & 1, co;
                const uint32_t b = a32::thumbExpandImm(imm12, carry, co);
                t32DataProc(c, (op2 >> 1) & 15, op2 & 1, rd, rn, b, co, pc, true, i);
                return;
            }
            t32PlainImm(c, i, pc);                                          // data processing (plain binary immediate)
            return;
        }
        t32BranchMisc(c, i, pc);
        return;
    } else if (op1 == 3) {
        if ((op2 & 0x71) == 0x00) { t32Store(c, i, pc); return; }           // store single
        if ((op2 & 0x67) == 0x01) { t32Load(c, i, pc, 1); return; }         // load byte, hints
        if ((op2 & 0x67) == 0x03) { t32Load(c, i, pc, 2); return; }         // load halfword
        if ((op2 & 0x67) == 0x05) { t32Load(c, i, pc, 4); return; }         // load word
        if ((op2 & 0x71) == 0x10) { advSimdLdSt32(c, (i & 0x00ffffff) | 0xf4000000u | ((i >> 20) & 1) << 20, pc); return; }  // Advanced SIMD loads/stores
        if ((op2 & 0x70) == 0x20) { t32DataReg(c, i, pc); return; }         // data processing (register)
        if ((op2 & 0x78) == 0x30) { t32Mul(c, i, pc); return; }             // multiply, multiply accumulate, absolute difference
        if ((op2 & 0x78) == 0x38) { t32LongMul(c, i, pc); return; }         // long multiply, divide
        if (op2 & 0x40) { t32Coproc(c, i, pc); return; }                    // coprocessor, Advanced SIMD, VFP
    }
    undef32(c, pc);
}

// T32 data processing with a shifted-register or modified-immediate operand.
inline void Machine::t32DataProc(Cpu& c, unsigned op, bool s, unsigned rd, unsigned rn, uint32_t b, bool co, uint32_t pc, bool imm, uint32_t i) {
    const uint32_t a = (uint32_t)c.x[rn];
    const unsigned cin = c.nzcv >> 29 & 1;
    uint32_t r;
    auto logic = [&](uint32_t v, bool write) {
        if (s) { nz32(c, v); c.nzcv = (c.nzcv & ~0x20000000u) | (co ? 0x20000000u : 0); }
        if (write) c.x[rd] = v;
    };
    switch (op) {
        case 0: if (rd == 15) { logic(a & b, false); return; } logic(a & b, true); return;   // AND, TST
        case 1: logic(a & ~b, true); return;                                                  // BIC
        case 2: logic(rn == 15 ? b : a | b, true); return;                                    // ORR, MOV
        case 3: logic(rn == 15 ? ~b : a | ~b, true); return;                                  // ORN, MVN
        case 4: if (rd == 15) { logic(a ^ b, false); return; } logic(a ^ b, true); return;   // EOR, TEQ
        case 6:                                                                               // PKHBT, PKHTB
            if (imm) break;
            {
                const unsigned type = (i >> 4) & 3, imm5 = ((i >> 10) & 0x1c) | ((i >> 6) & 3);
                pkh32(c, type == 2, rd, rn, i & 15, imm5);
            }
            return;
        case 8:                                                                               // ADD, CMN
            if (rd == 15) { add32(c, rn == 13 ? (uint32_t)c.x[13] : a, b, 0, true); return; }
            c.x[rd] = add32(c, a, b, 0, s);
            return;
        case 10: r = add32(c, a, b, cin, s); c.x[rd] = r; return;                             // ADC
        case 11: r = add32(c, a, ~b, cin, s); c.x[rd] = r; return;                            // SBC
        case 13:                                                                              // SUB, CMP
            if (rd == 15) { add32(c, a, ~b, 1, true); return; }
            c.x[rd] = add32(c, a, ~b, 1, s);
            return;
        case 14: c.x[rd] = add32(c, b, ~a, 1, s); return;                                     // RSB
        default: break;
    }
    undef32(c, pc);
}

// ADDW, SUBW, ADR, MOVW, MOVT, SSAT, USAT, SBFX, UBFX, BFI, BFC
inline void Machine::t32PlainImm(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op = (i >> 20) & 31, rn = (i >> 16) & 15, rd = (i >> 8) & 15;
    const uint32_t imm12 = ((i >> 15) & 0x800) | ((i >> 4) & 0x700) | (i & 0xff);
    const unsigned imm3_2 = ((i >> 10) & 0x1c) | ((i >> 6) & 3);
    switch (op) {
        case 0x00: c.x[rd] = (rn == 15 ? ((pc + 4) & ~3u) : (uint32_t)c.x[rn]) + imm12; return;        // ADDW, ADR
        case 0x0a: c.x[rd] = (rn == 15 ? ((pc + 4) & ~3u) : (uint32_t)c.x[rn]) - imm12; return;        // SUBW, ADR
        case 0x04: c.x[rd] = (rn << 12) | imm12; return;                                                // MOVW
        case 0x0c: c.x[rd] = (uint32_t)(c.x[rd] & 0xffff) | ((rn << 12) | imm12) << 16; return;        // MOVT
        case 0x10: case 0x12:                                                                           // SSAT, SSAT16
            if (op == 0x12 && imm3_2 == 0) { sat16(c, false, rd, i & 31, rn); return; }
            sat32(c, false, rd, i & 31, rn, (op >> 1 & 1) ? 2 : 0, imm3_2);
            return;
        case 0x18: case 0x1a:                                                                           // USAT, USAT16
            if (op == 0x1a && imm3_2 == 0) { usat16t(c, rd, i & 31, rn); return; }
            sat32(c, true, rd, i & 31, rn, (op >> 1 & 1) ? 2 : 0, imm3_2);
            return;
        case 0x14: bfx32(c, true, rd, rn, imm3_2, i & 31); return;                                      // SBFX
        case 0x1c: bfx32(c, false, rd, rn, imm3_2, i & 31); return;                                     // UBFX
        case 0x16: bfi32(c, rd, rn == 15 ? -1 : (int)rn, imm3_2, i & 31); return;                       // BFI, BFC
        default: break;
    }
    undef32(c, pc);
}
inline void Machine::usat16t(Cpu& c, unsigned rd, unsigned satImm, unsigned rn) { sat16(c, true, rd, satImm, rn); }

// T32 branches and miscellaneous control
inline void Machine::t32BranchMisc(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op1 = (i >> 12) & 7, op = (i >> 20) & 0x7f;
    const uint32_t s = i >> 26 & 1, j1 = i >> 13 & 1, j2 = i >> 11 & 1;
    if ((op1 & 5) == 0) {
        if ((op & 0x38) != 0x38) {                                          // B<c> (T3)
            const uint32_t imm = (uint32_t)((int32_t)((s << 20 | j2 << 19 | j1 << 18 | ((i >> 16) & 0x3f) << 12 | (i & 0x7ff) << 1) << 11) >> 11);
            if (cond32(c, (i >> 22) & 15)) c.pc = pc + 4 + imm;
            return;
        }
        if ((op & 0x7e) == 0x38) {                                          // MSR (register)
            if (i >> 5 & 1) { undef32(c, pc); return; }
            if (c.aa32el1) { msr32(c, op & 1, (i >> 8) & 15, (uint32_t)c.x[(i >> 16) & 15], pc); return; }
            if (op & 1) { undef32(c, pc); return; }                         // SPSR
            a32MsrApsr(c, (i >> 10) & 3, (uint32_t)c.x[(i >> 16) & 15]);
            return;
        }
        if (op == 0x3a) {                                                   // hints, CPS
            if ((i & 0x700) == 0) { a32Hint(c, i & 0xff, pc); return; }
            if (c.aa32el1) { cps32(c, (i >> 9) & 3, i >> 8 & 1, (i >> 5) & 7, i & 31); return; }  // CPS
            undef32(c, pc);
            return;
        }
        if (op == 0x3d && c.aa32el1 && c.el == 1 && a32m::bank(c.mode32) > 0) {  // SUBS PC, LR, #imm8 (ERET)
            excReturn32(c, (uint32_t)c.x[14] - (i & 0xff));
            return;
        }
        if (op == 0x3b) {                                                   // CLREX, DSB, DMB, ISB, SB
            if (((i >> 4) & 15) == 2) clearMonitor(c);
            return;
        }
        if ((op & 0x7e) == 0x3e) {                                          // MRS
            if (i >> 5 & 1) { undef32(c, pc); return; }
            if (c.aa32el1 && c.el == 1) { c.x[(i >> 8) & 15] = mrs32(c, op & 1); return; }
            if (op & 1) { undef32(c, pc); return; }
            c.x[(i >> 8) & 15] = cpsr32(c) & 0xf80f0000u;
            return;
        }
        if (op == 0x7f && (i & 0x2000) == 0x2000) { undef32(c, pc); return; }  // UDF (T2)
        undef32(c, pc);
        return;
    }
    // B (T4), BL, BLX (immediate)
    const uint32_t i1 = !(j1 ^ s), i2 = !(j2 ^ s);
    const uint32_t imm = (uint32_t)((int32_t)((s << 24 | i1 << 23 | i2 << 22 | ((i >> 16) & 0x3ff) << 12 | (i & 0x7ff) << 1) << 7) >> 7);
    if ((op1 & 5) == 1) { c.pc = pc + 4 + imm; return; }                    // B
    c.x[14] = (pc + 4) | 1;
    if (op1 & 1) { c.pc = pc + 4 + imm; return; }                           // BL
    if (i & 1) { undef32(c, pc); return; }
    c.thumb = false;                                                        // BLX (immediate)
    c.pc = ((pc + 4) & ~3u) + imm;
}

// LDREX, STREX (all sizes), LDA / STL forms, LDRD, STRD, TBB, TBH
inline void Machine::t32DualExcl(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op1 = (i >> 23) & 3, op2 = (i >> 20) & 3, op3 = (i >> 4) & 15;
    const unsigned rn = (i >> 16) & 15, rt = (i >> 12) & 15, rt2 = (i >> 8) & 15;
    if (op1 == 0 && op2 == 0) { excl32Store(c, (uint32_t)c.x[rn] + ((i & 0xff) << 2), 4, (i >> 8) & 15, rt, 0, true, pc); return; }  // STREX
    if (op1 == 0 && op2 == 1) {                                             // LDREX
        excl32Load(c, (uint32_t)c.x[rn] + ((i & 0xff) << 2), 4, rt, 0, true, pc);
        return;
    }
    if (op1 == 1 && (op2 == 0 || op2 == 1)) {
        const bool l = op2 & 1;
        if (l && (op3 == 0 || op3 == 1)) {                                  // TBB, TBH
            const uint32_t base = rn == 15 ? pc + 4 : (uint32_t)c.x[rn];
            uint32_t v;
            if (op3 == 0) { if (!ld32(c, base + (uint32_t)c.x[i & 15], 1, v)) return; }
            else if (!ld32(c, base + ((uint32_t)c.x[i & 15] << 1), 2, v)) return;
            c.pc = pc + 4 + 2 * v;
            return;
        }
        const unsigned rd = i & 15;
        const bool excl = (op3 & 4) != 0;  // 0100.. exclusive; 1000.. acquire/release; 1100.. both
        const unsigned szc = op3 & 3;      // 0 byte, 1 halfword, 2 word, 3 doubleword
        const unsigned n = szc == 0 ? 1 : szc == 1 ? 2 : szc == 2 ? 4 : 8;
        if (!(op3 & 0xc) || (v7only() && (op3 & 0xc) != 4)) { undef32(c, pc); return; }
        if (l) excl32Load(c, (uint32_t)c.x[rn], n, rt, rt2, excl, pc);
        else excl32Store(c, (uint32_t)c.x[rn], n, rd, rt, rt2, excl, pc);
        return;
    }
    // LDRD, STRD (immediate; P U W from bits 24, 23, 21)
    const bool p = i >> 24 & 1, u = i >> 23 & 1, w = i >> 21 & 1, l = i >> 20 & 1;
    if (!p && !w) { undef32(c, pc); return; }
    const uint32_t off = (i & 0xff) << 2;
    const uint32_t base = rn == 15 ? ((pc + 4) & ~3u) : (uint32_t)c.x[rn];
    const uint32_t o = u ? base + off : base - off, a = p ? o : base;
    const uint64_t e0 = c.excs;
    ldrd32(c, l, a, rt, rt2, pc);
    if (c.excs == e0 && w) c.x[rn] = o;
}

// T32 single stores: STRB, STRH, STR (immediate and register forms)
inline void Machine::t32Store(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned sz = (i >> 21) & 3, rn = (i >> 16) & 15, rt = (i >> 12) & 15;
    const unsigned n = sz == 0 ? 1 : sz == 1 ? 2 : 4;
    if (sz == 3 || rn == 15) { undef32(c, pc); return; }
    if (i >> 23 & 1) { ldst32(c, false, n, false, rn, rt, i & 0xfff, true, true, false, pc); return; }  // imm12
    if (i & 0x800) {                                                        // imm8 with P U W
        const bool p = i >> 10 & 1, u = i >> 9 & 1, w = i >> 8 & 1;
        ldst32(c, false, n, false, rn, rt, i & 0xff, p, u, w, pc);
        return;
    }
    const uint32_t off = (uint32_t)c.x[i & 15] << ((i >> 4) & 3);           // register
    ldst32(c, false, n, false, rn, rt, off, true, true, false, pc);
}
// T32 single loads of n bytes (LDRB/LDRSB, LDRH/LDRSH, LDR), and PLD / PLI
inline void Machine::t32Load(Cpu& c, uint32_t i, uint32_t pc, unsigned n) {
    const unsigned rn = (i >> 16) & 15, rt = (i >> 12) & 15;
    const bool sg = i >> 24 & 1, u23 = i >> 23 & 1;
    if (rt == 15 && n < 4) return;  // PLD, PLI, (unallocated memory hints)
    if (rn == 15) {                                                         // literal
        const uint32_t a = ((pc + 4) & ~3u);
        ldst32(c, true, n, sg, 15, rt, i & 0xfff, true, u23, false, pc);
        (void)a;
        return;
    }
    if (u23) { ldst32(c, true, n, sg, rn, rt, i & 0xfff, true, true, false, pc); return; }
    if (i & 0x800) {
        const bool p = i >> 10 & 1, u = i >> 9 & 1, w = i >> 8 & 1;
        if (p && u && !w) { ldst32(c, true, n, sg, rn, rt, i & 0xff, true, true, false, pc); return; }  // LDRT: as LDR at EL0
        ldst32(c, true, n, sg, rn, rt, i & 0xff, p, u, w, pc);
        return;
    }
    if (((i >> 6) & 63) != 0) { undef32(c, pc); return; }
    ldst32(c, true, n, sg, rn, rt, (uint32_t)c.x[i & 15] << ((i >> 4) & 3), true, true, false, pc);
}

// T32 data processing (register): the shifts by register, extends,
// parallel add/sub, saturating, REV, CLZ, SEL, RBIT, CRC32
inline void Machine::t32DataReg(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op1 = (i >> 20) & 15, op2 = (i >> 4) & 15;
    const unsigned rn = (i >> 16) & 15, rd = (i >> 8) & 15, rm = i & 15;
    if ((op1 & 8) == 0 && op2 == 0) {                                       // LSL, LSR, ASR, ROR (register)
        bool carry = c.nzcv >> 29 & 1, co;
        const unsigned t = (op1 >> 1) & 3, amt = (uint32_t)c.x[rm] & 0xff;
        const uint32_t r = a32::shiftRegC((uint32_t)c.x[rn], t, amt, carry, co);
        c.x[rd] = r;
        if (op1 & 1) { nz32(c, r); c.nzcv = (c.nzcv & ~0x20000000u) | (co ? 0x20000000u : 0); }
        return;
    }
    if ((op1 & 8) == 0 && (op2 & 8)) {                                      // extends
        static const uint8_t map[8] = {3, 7, 0, 4, 2, 6, 255, 255};       // SXTAH UXTAH SXTAB16 UXTAB16 SXTAB UXTAB
        const unsigned m = map[op1 & 7];
        if (m == 255) { undef32(c, pc); return; }
        extend32(c, m, rd, rn, rm, ((i >> 4) & 3) * 8);
        return;
    }
    if ((op1 & 8) && (op2 & 8) == 0) {                                      // parallel add/sub
        static const uint8_t opmap[8] = {4, 0, 1, 255, 7, 3, 2, 255};     // op1[2:0] -> A32 op2: ADD8 ADD16 ASX . SUB8 SUB16 SAX
        const unsigned o2 = opmap[op1 & 7];
        if (o2 == 255) { undef32(c, pc); return; }
        const unsigned kind = op2 & 3;                                      // 0 S/U, 1 Q/UQ, 2 SH/UH
        parallel32(c, kind + 1, o2, rd, rn, rm, pc, op2 >> 2 & 1);
        return;
    }
    if ((op1 & 0xc) == 8 && (op2 & 0xc) == 8) {                             // miscellaneous
        const unsigned o = ((op1 & 3) << 2) | (op2 & 3);
        const uint32_t v = (uint32_t)c.x[rm];
        bool q = false;
        switch (o) {
            case 0: c.x[rd] = (uint32_t)a32::sat((int64_t)(int32_t)v + (int32_t)c.x[rn], 32, q); break;  // QADD
            case 1: c.x[rd] = (uint32_t)a32::sat((int64_t)(int32_t)v + a32::sat(2ll * (int32_t)c.x[rn], 32, q), 32, q); break;  // QDADD
            case 2: c.x[rd] = (uint32_t)a32::sat((int64_t)(int32_t)v - (int32_t)c.x[rn], 32, q); break;  // QSUB
            case 3: c.x[rd] = (uint32_t)a32::sat((int64_t)(int32_t)v - a32::sat(2ll * (int32_t)c.x[rn], 32, q), 32, q); break;  // QDSUB
            case 4: c.x[rd] = __builtin_bswap32(v); break;                                              // REV
            case 5: c.x[rd] = (v & 0xff00ff00u) >> 8 | (v & 0x00ff00ffu) << 8; break;                   // REV16
            case 6: { uint32_t r = 0; for (int k = 0; k < 32; k++) r |= ((v >> k) & 1) << (31 - k); c.x[rd] = r; break; }  // RBIT
            case 7: c.x[rd] = (uint32_t)(int32_t)(int16_t)((v & 0xff) << 8 | (v >> 8 & 0xff)); break;   // REVSH
            case 8: sel32(c, rd, rn, rm); break;                                                        // SEL
            case 12: c.x[rd] = v ? (uint32_t)__builtin_clz(v) : 32; break;                              // CLZ
            default: undef32(c, pc); return;
        }
        if (q) c.qflag = true;
        return;
    }
    if ((op1 & 0xc) == 0xc && (op2 & 0xc) == 8 && !v7only()) {             // CRC32, CRC32C
        c.x[rd] = crc32Step((uint32_t)c.x[rn], (uint32_t)c.x[rm], 1u << (op2 & 3), op1 & 1);
        return;
    }
    undef32(c, pc);
}

// T32 multiply and multiply-accumulate (32-bit result), USAD8
inline void Machine::t32Mul(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op1 = (i >> 20) & 7, op2 = (i >> 4) & 3;
    const unsigned rn = (i >> 16) & 15, ra = (i >> 12) & 15, rd = (i >> 8) & 15, rm = i & 15;
    if (op1 == 0) {
        if (op2 == 0) { c.x[rd] = (uint32_t)c.x[rn] * (uint32_t)c.x[rm] + (ra == 15 ? 0 : (uint32_t)c.x[ra]); return; }  // MLA, MUL
        if (op2 == 1) { c.x[rd] = (uint32_t)c.x[ra] - (uint32_t)c.x[rn] * (uint32_t)c.x[rm]; return; }                    // MLS
        undef32(c, pc);
        return;
    }
    if (op1 == 1) {                                                         // SMLAxy, SMULxy
        if (ra == 15) halfMul32(c, 3, op2 >> 1 & 1, op2 & 1, rd, rn, rm, 0, pc);
        else halfMul32(c, 0, op2 >> 1 & 1, op2 & 1, rd, rn, rm, ra, pc);
        return;
    }
    if (op1 == 3) {                                                         // SMLAWy, SMULWy
        if (op2 >> 1) { undef32(c, pc); return; }
        if (ra == 15) halfMul32(c, 1, true, op2 & 1, rd, rn, rm, 0, pc);
        else halfMul32(c, 1, false, op2 & 1, rd, rn, rm, ra, pc);
        return;
    }
    if (op1 == 7) { if (op2 == 0) { usad32(c, rd, rm, rn, ra); return; } undef32(c, pc); return; }  // USAD8, USADA8
    // SMLAD/SMUAD (2), SMLSD/SMUSD (4), SMMLA/SMMUL (5), SMMLS (6)
    static const uint8_t m1[8] = {0, 0, 0, 255, 0, 5, 5, 255};
    static const uint8_t m2[8] = {0, 0, 0, 0, 2, 0, 6, 0};
    if (m1[op1] == 255 || op2 > 1) { undef32(c, pc); return; }
    mulMedia32(c, m1[op1], (m2[op1] | (op2 & 1)), rd, ra, rm, rn, pc);
}
// T32 long multiply, long multiply accumulate, divide
inline void Machine::t32LongMul(Cpu& c, uint32_t i, uint32_t pc) {
    const unsigned op1 = (i >> 20) & 7, op2 = (i >> 4) & 15;
    const unsigned rn = (i >> 16) & 15, rlo = (i >> 12) & 15, rhi = (i >> 8) & 15, rm = i & 15;
    const uint32_t a = (uint32_t)c.x[rn], b = (uint32_t)c.x[rm];
    switch (op1) {
        case 0: if (op2) break; { const uint64_t r = (uint64_t)((int64_t)(int32_t)a * (int32_t)b); c.x[rlo] = (uint32_t)r; c.x[rhi] = (uint32_t)(r >> 32); return; }  // SMULL
        case 1: if (op2 != 15) break; c.x[rhi] = b == 0 ? 0 : (a == 0x80000000u && b == ~0u) ? a : (uint32_t)((int32_t)a / (int32_t)b); return;  // SDIV
        case 2: if (op2) break; { const uint64_t r = (uint64_t)a * b; c.x[rlo] = (uint32_t)r; c.x[rhi] = (uint32_t)(r >> 32); return; }  // UMULL
        case 3: if (op2 != 15) break; c.x[rhi] = b == 0 ? 0 : a / b; return;                                 // UDIV
        case 4:
            if (op2 == 0) { uint64_t r = (uint64_t)((int64_t)(int32_t)a * (int32_t)b) + ((uint64_t)(uint32_t)c.x[rhi] << 32 | (uint32_t)c.x[rlo]); c.x[rlo] = (uint32_t)r; c.x[rhi] = (uint32_t)(r >> 32); return; }  // SMLAL
            if ((op2 & 0xc) == 8) {                                         // SMLALxy
                const int64_t p = (int64_t)(int16_t)(op2 >> 1 & 1 ? a >> 16 : a) * (int16_t)(op2 & 1 ? b >> 16 : b);
                const uint64_t r = ((uint64_t)(uint32_t)c.x[rhi] << 32 | (uint32_t)c.x[rlo]) + (uint64_t)p;
                c.x[rlo] = (uint32_t)r; c.x[rhi] = (uint32_t)(r >> 32);
                return;
            }
            if ((op2 & 0xe) == 0xc) { mulMedia32(c, 4, op2 & 1, rhi, rlo, rm, rn, pc); return; }  // SMLALD
            break;
        case 5: if ((op2 & 0xe) == 0xc) { mulMedia32(c, 4, 2 | (op2 & 1), rhi, rlo, rm, rn, pc); return; } break;  // SMLSLD
        case 6:
            if (op2 == 0) { uint64_t r = (uint64_t)a * b + ((uint64_t)(uint32_t)c.x[rhi] << 32 | (uint32_t)c.x[rlo]); c.x[rlo] = (uint32_t)r; c.x[rhi] = (uint32_t)(r >> 32); return; }  // UMLAL
            if (op2 == 6) { uint64_t r = (uint64_t)a * b + (uint32_t)c.x[rhi] + (uint32_t)c.x[rlo]; c.x[rlo] = (uint32_t)r; c.x[rhi] = (uint32_t)(r >> 32); return; }  // UMAAL
            break;
    }
    undef32(c, pc);
}

// CRC32 (polynomial 0x04C11DB7) and CRC32C (0x1EDC6F41), reflected, n bytes
inline uint32_t Machine::crc32Step(uint32_t acc, uint32_t v, unsigned n, bool castagnoli) {
    const uint32_t poly = castagnoli ? 0x82f63b78u : 0xedb88320u;
    for (unsigned k = 0; k < n; k++) {
        acc ^= (v >> (8 * k)) & 0xff;
        for (int b = 0; b < 8; b++) acc = (acc >> 1) ^ ((acc & 1) ? poly : 0);
    }
    return acc;
}

// T32 coprocessor space: VFP, Advanced SIMD, MCR / MRC to CP15
inline void Machine::t32Coproc(Cpu& c, uint32_t i, uint32_t pc) {
    if ((i & 0xef000000) == 0xef000000) {  // Advanced SIMD data processing: T32 111U 1111 -> A32 1111 001U
        const uint32_t a = (i & 0x00ffffff) | 0xf2000000u | ((i >> 28) & 1) << 24;
        advSimd32(c, a, pc, true);
        return;
    }
    // the rest have the A32 layout with cond 1110 (or 1111 for the "2" forms)
    const uint32_t a = (i & 0x0fffffff) | ((i >> 28) & 1 ? 0xf0000000u : 0xe0000000u);
    if ((a >> 28) == 0xf) {
        if ((a & 0xff000e10) == 0xfe000a00 && !v7only()) { vfp32(c, a, pc); return; }  // VSEL, VMAXNM, VRINT{A,N,P,M}, VCVT{A,N,P,M}
        undef32(c, pc);
        return;
    }
    a32Coproc(c, a, pc, false);
}

}  // namespace a64
}  // namespace vp
