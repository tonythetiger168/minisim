// a32sys.inc - AArch32 at EL1 (PL1), for the a7 (an Armv7-A processor,
// AArch32 only): the processor modes and their banked registers, exception
// entry and return, the privileged instructions (CPS, MRS / MSR of CPSR and
// SPSR, SRS, RFE, LDM / STM of the User registers, SUBS PC, LR), the CP15
// system registers and operations of PL1, and the VMSAv7 translation
// regimes: the short-descriptor format (sections, supersections, large and
// small pages, domains) and the long-descriptor format (LPAE). Written from
// DDI 0487 part G (AArch32 system level: G1 to G8). Part of a64machine.hpp.
//
// Without EL2 and EL3: there are no Hyp or Monitor modes, and HVC / SMC
// from PL1 go to the built-in firmware (PSCI), as on the AArch64 board.
#pragma once

namespace vp {
namespace a64 {


// ------------------------------------------------------------- modes
inline void Machine::setMode32(Cpu& c, unsigned m) {
    const int ob = a32m::bank(c.mode32), nb = a32m::bank(m);
    if (nb < 0) return;
    if (ob != nb) {
        c.r13b[ob] = (uint32_t)c.x[13];
        c.r14b[ob] = (uint32_t)c.x[14];
        if (ob == 1) for (unsigned k = 0; k < 5; k++) { c.rfiq[k] = (uint32_t)c.x[8 + k]; c.x[8 + k] = c.rusr[k]; }
        if (nb == 1) for (unsigned k = 0; k < 5; k++) { c.rusr[k] = (uint32_t)c.x[8 + k]; c.x[8 + k] = c.rfiq[k]; }
        c.x[13] = c.r13b[nb];
        c.x[14] = c.r14b[nb];
    }
    c.mode32 = (uint8_t)m;
    c.el = m == a32m::USR ? 0 : 1;
}
// The User mode's R8-R14 from any mode (LDM / STM with ^)
inline uint32_t Machine::userReg32(const Cpu& c, unsigned r) {
    const int b = a32m::bank(c.mode32);
    if (r >= 8 && r <= 12) return b == 1 ? c.rusr[r - 8] : (uint32_t)c.x[r];
    if (r == 13) return b == 0 ? (uint32_t)c.x[13] : c.r13b[0];
    if (r == 14) return b == 0 ? (uint32_t)c.x[14] : c.r14b[0];
    return (uint32_t)c.x[r];
}
inline void Machine::setUserReg32(Cpu& c, unsigned r, uint32_t v) {
    const int b = a32m::bank(c.mode32);
    if (r >= 8 && r <= 12) { if (b == 1) c.rusr[r - 8] = v; else c.x[r] = v; return; }
    if (r == 13) { if (b == 0) c.x[13] = v; else c.r13b[0] = v; return; }
    if (r == 14) { if (b == 0) c.x[14] = v; else c.r14b[0] = v; return; }
    c.x[r] = v;
}
inline uint32_t& Machine::spsr32(Cpu& c) { return c.spsrb[a32m::bank(c.mode32) > 0 ? a32m::bank(c.mode32) : 0]; }

// A write of CPSR fields (mask: bit 3 f, 2 s, 1 x, 0 c, as MSR's), by MSR
// (ret false: the execution state bits stay) or by an exception return.
inline void Machine::writeCpsr32(Cpu& c, uint32_t v, unsigned mask, bool ret) {
    const bool priv = c.el == 1;
    if (mask & 8) {
        c.nzcv = v & 0xf0000000u;
        c.qflag = v >> 27 & 1;
        if (ret) c.itState = (uint8_t)((c.itState & 0xfc) | ((v >> 25) & 3));
    }
    if (mask & 4) c.ge = (uint8_t)(v >> 16 & 15);
    if ((mask & 2) && priv) {
        c.daif = (c.daif & ~0x100u) | (v & 0x100);
        if (ret) c.itState = (uint8_t)((c.itState & 3) | ((v >> 10) & 0x3f) << 2);
    }
    if ((mask & 1) && priv) {
        c.daif = (c.daif & ~0xc0u) | (v & 0xc0);
        if (ret) c.thumb = v >> 5 & 1;
        const unsigned m = v & 0x1f;
        if (a32m::bank(m) >= 0) setMode32(c, m);
    }
}
// An exception return: CPSR from SPSR, then the PC.
inline void Machine::excReturn32(Cpu& c, uint32_t pc) {
    const uint32_t s = spsr32(c);
    writeCpsr32(c, s, 15, true);
    c.pc = pc & (c.thumb ? ~1u : ~3u);
    clearMonitor(c);
}

// --------------------------------------------------------- exceptions
// Entry to an exception mode: SPSR, LR, the masks, the vector.
inline void Machine::enter32(Cpu& c, unsigned mode, unsigned off, uint32_t lr, bool maskF, bool maskA) {
    const uint32_t s = cpsr32(c);
    setMode32(c, mode);
    spsr32(c) = s;
    c.x[14] = lr;
    c.daif |= 0x80 | (maskA ? 0x100 : 0) | (maskF ? 0x40 : 0);
    c.thumb = c.sctlr >> 30 & 1;  // SCTLR.TE
    c.itState = 0;
    c.a32 = true;
    c.btype = 0;
    const uint32_t base = (c.sctlr >> 13 & 1) ? 0xffff0000u : (uint32_t)c.vbar & ~31u;  // SCTLR.V
    c.pc = base + off;
    c.wfi = false;
}
// A fault status in the format of TTBCR.EAE: from an AArch64-style fault
// code (or a short-descriptor one the walker made: bit 12 set, the domain
// in 11:8, FS in 4:0) and the write bit (6).
inline uint32_t Machine::fsr32(const Cpu& c, uint32_t iss) {
    const bool wnr = iss >> 6 & 1;
    uint32_t r;
    if (c.ttbcr >> 31) {  // long-descriptor: the AArch64 codes, LPAE bit 9
        r = 1u << 9 | (iss & 0x3f);
    } else {
        unsigned fs, dom = 0;
        if (iss & 0x1000) { fs = iss & 0x1f; dom = (iss >> 8) & 15; }
        else {
            const unsigned f = iss & 0x3f;
            if (f == F_ALIGN) fs = 0x01;
            else if (f == F_EXT) fs = 0x08;
            else if ((f & 0x3c) == F_PERM) fs = (f & 3) == 1 ? 0x0d : 0x0f;
            else if ((f & 0x3c) == F_TRANS) fs = (f & 3) == 1 ? 0x05 : 0x07;
            else if ((f & 0x3c) == F_ACCESS) fs = (f & 3) == 1 ? 0x03 : 0x06;
            else if ((f & 0x3c) == F_EXTWALK) fs = (f & 3) == 1 ? 0x0c : 0x0e;
            else fs = 0x02;  // a debug event (BKPT)
        }
        r = (fs & 15) | (fs >> 4) << 10 | dom << 4;
    }
    return r | (wnr ? 1u << 11 : 0);
}
// exception() on a processor whose EL1 is AArch32: the AArch64 exception
// classes to AArch32 exceptions. ret: the preferred return address (the
// instruction, or the next one for SVC and interrupts).
inline void Machine::exception32(Cpu& c, uint32_t ec, uint32_t iss, uint64_t ret, int kind) {
    const uint32_t r = (uint32_t)ret;
    c.esrIl16 = false;
    if (kind == 1) { enter32(c, a32m::IRQ, 0x18, r + 4, false, true); return; }
    if (kind == 2) { enter32(c, a32m::FIQ, 0x1c, r + 4, true, true); return; }
    if (kind == 3) { c.dfsr = 0x16; enter32(c, a32m::ABT, 0x10, r + 8, false, true); return; }  // SError: an asynchronous external abort
    switch (ec) {
        case EC_SVC32: case EC_SVC: enter32(c, a32m::SVC, 0x08, r, false, false); return;
        case EC_BKPT32: case EC_BRK:
            c.ifsr = c.ttbcr >> 31 ? (1u << 9 | 0x22) : 0x02;
            c.ifar = r;
            enter32(c, a32m::ABT, 0x0c, r + 4, false, true);
            return;
        case EC_IABT_LOW: case EC_IABT_CUR: case EC_PC_ALIGN:
            c.ifsr = fsr32(c, iss & ~(1u << 6));
            c.ifar = (uint32_t)c.far;
            enter32(c, a32m::ABT, 0x0c, r + 4, false, true);
            return;
        case EC_DABT_LOW: case EC_DABT_CUR:
            c.dfsr = fsr32(c, iss);
            c.dfar = (uint32_t)c.far;
            enter32(c, a32m::ABT, 0x10, r + 8, false, true);
            return;
        default:  // UNDEFINED, and every trap (no EL2 to take them)
            enter32(c, a32m::UND, 0x04, r + (c.thumb ? 2 : 4), false, false);
            return;
    }
}

// The a7's reset state, and PSCI CPU_ON's: Supervisor mode, A32 (T32 when
// bit 0 of the entry is set), the MMU off, interrupts masked.
inline void Machine::reset32(Cpu& c, uint32_t entry) {
    c.aa32el1 = true;
    c.a32 = true;
    if (c.mode32 == 0) c.mode32 = a32m::USR;
    setMode32(c, a32m::SVC);
    c.thumb = entry & 1;
    c.pc = entry & ~1u;
    c.itState = 0;
    c.daif = 0x1c0;
    c.sctlr = 0x00c50078;
    c.ttbcr = 0;
    c.cpacr = 0;
    c.fpexc = 0;
    c.vbar = 0;
    c.flushTlb();
}

// ------------------------------------------------------- privileged
// CPS (imod 2: clear AIF, 3: set; m: change mode)
inline void Machine::cps32(Cpu& c, unsigned imod, bool m, unsigned aif, unsigned mode) {
    if (c.el == 0) return;  // a NOP in User mode
    const uint32_t bits = (aif & 4 ? 0x100u : 0) | (aif & 2 ? 0x80u : 0) | (aif & 1 ? 0x40u : 0);
    if (imod == 2) c.daif &= ~bits;
    else if (imod == 3) c.daif |= bits;
    if (m && a32m::bank(mode) >= 0) setMode32(c, mode);
}
// SRS: R14 and SPSR of the current mode to the stack of another mode
inline void Machine::srs32(Cpu& c, unsigned mode, bool before, bool up, bool wb, uint32_t pc) {
    if (c.el == 0 || a32m::bank(mode) < 0 || mode == a32m::USR || mode == a32m::SYS) { undef32(c, pc); return; }
    const uint32_t lr = (uint32_t)c.x[14], sp = spsr32(c);
    const int nb = a32m::bank(mode);
    const uint32_t base = nb == a32m::bank(c.mode32) ? (uint32_t)c.x[13] : c.r13b[nb];
    uint32_t a = up ? base : base - 8;
    if (up == before) a += 4;
    if (!st32(c, a, 4, lr) || !st32(c, a + 4, 4, sp)) return;
    if (wb) {
        const uint32_t nv = up ? base + 8 : base - 8;
        if (nb == a32m::bank(c.mode32)) c.x[13] = nv; else c.r13b[nb] = nv;
    }
}
// RFE: PC and CPSR from memory
inline void Machine::rfe32(Cpu& c, unsigned rn, bool before, bool up, bool wb, uint32_t pc) {
    if (c.el == 0) { undef32(c, pc); return; }
    const uint32_t base = (uint32_t)c.x[rn];
    uint32_t a = up ? base : base - 8;
    if (up == before) a += 4;
    uint32_t npc, s;
    if (!ld32(c, a, 4, npc) || !ld32(c, a + 4, 4, s)) return;
    if (wb) c.x[rn] = up ? base + 8 : base - 8;
    writeCpsr32(c, s, 15, true);
    c.pc = npc & (c.thumb ? ~1u : ~3u);
    clearMonitor(c);
}
// LDM / STM with ^ (A32): with the PC loaded, an exception return; otherwise
// the User mode's registers
inline void Machine::ldmUser32(Cpu& c, bool load, unsigned rn, uint32_t list, bool before, bool up, bool wb, uint32_t pc) {
    if (c.el == 0) { undef32(c, pc); return; }
    const unsigned n = (unsigned)__builtin_popcount(list);
    const uint32_t base = (uint32_t)c.x[rn];
    uint32_t a = up ? base : base - 4 * n;
    if (up == before) a += 4;
    const uint32_t nb = up ? base + 4 * n : base - 4 * n;
    if (load && (list >> 15 & 1)) {  // exception return
        uint32_t v[16];
        uint32_t aa = a;
        for (unsigned r = 0; r < 16; r++) if (list >> r & 1) { if (!ld32(c, aa, 4, v[r])) return; aa += 4; }
        if (wb && !(list >> rn & 1)) c.x[rn] = nb;
        for (unsigned r = 0; r < 15; r++) if (list >> r & 1) c.x[r] = v[r];
        excReturn32(c, v[15]);
        return;
    }
    uint32_t aa = a;
    for (unsigned r = 0; r < 16; r++) {
        if (!(list >> r & 1)) continue;
        if (load) {
            uint32_t v;
            if (!ld32(c, aa, 4, v)) return;
            setUserReg32(c, r, v);
        } else if (!st32(c, aa, 4, r == 15 ? (uint32_t)c.curPc + 8 : userReg32(c, r))) return;
        aa += 4;
    }
    if (wb && !load) c.x[rn] = nb;  // (write-back with ^ and no PC is UNPREDICTABLE for LDM)
}

// MRS of CPSR (spsr false) or SPSR at PL1
inline uint32_t Machine::mrs32(Cpu& c, bool spsr) {
    if (spsr) return spsr32(c);
    return cpsr32(c) & 0xf8ff03dfu;  // (the execution state bits read as zero)
}
inline void Machine::msr32(Cpu& c, bool spsr, unsigned mask, uint32_t v, uint32_t pc) {
    if (!spsr) {
        if (c.el == 0) { a32MsrApsr(c, mask >> 2, v); return; }
        writeCpsr32(c, v, mask, false);
        return;
    }
    if (c.el == 0 || a32m::bank(c.mode32) <= 0) { undef32(c, pc); return; }
    uint32_t& s = spsr32(c);
    uint32_t m = 0;
    if (mask & 8) m |= 0xff000000u;
    if (mask & 4) m |= 0x00ff0000u;
    if (mask & 2) m |= 0x0000ff00u;
    if (mask & 1) m |= 0x000000ffu;
    s = (s & ~m) | (v & m);
}

// ------------------------------------------------------------ CP15
// TLB maintenance (kind 0 all, 1 by MVA and ASID, 2 by ASID, 3 by MVA, all
// ASIDs; is: on every processor)
inline void Machine::tlbi32(Cpu& c, unsigned kind, uint32_t v, bool is) {
    for (auto& o : cpus) {
        if (!(is || o.get() == &c)) continue;
        if (mt && o.get() != &c) {
            o->flushReq.store(1, std::memory_order_seq_cst);
            c.tlbiPending = true;
            continue;
        }
        o->flushFast();
        if (kind == 1 || kind == 3) {
            const uint64_t page = v >> 12;
            for (auto& e : o->tlb) if (e.tag != ~0ull && e.tag == page) e.tag = ~0ull;
        } else if (kind == 2) {
            for (auto& e : o->tlb) if (!e.global && e.asid == (v & 0xff)) e.tag = ~0ull;
        } else o->flushTlb();
    }
}
// ATS1C{PR,PW,UR,UW}: a stage 1 translation, the result in PAR
inline void Machine::ats32(Cpu& c, uint32_t va, bool write, bool user) {
    uint64_t pa;
    uint8_t* h;
    uint32_t fsc = 0;
    const bool ok = xlate(c, va, write ? 1 : 0, user, pa, h, false, &fsc);
    if (c.ttbcr >> 31) c.par = ok ? ((pa & 0xfffffff000ull) | 1u << 11) : (1u << 11 | (fsr32(c, fsc) & 0x3f) << 1 | 1);
    else c.par = ok ? (pa & 0xfffff000u) : (((fsr32(c, fsc) & 15) | ((fsr32(c, fsc) >> 10 & 1) << 4)) << 1 | 1);
}
// MRC / MCR of a CP15 register at PL1 (a7). False: UNDEFINED.
inline bool Machine::cp15pl1(Cpu& c, bool l, unsigned opc1, unsigned crn, unsigned crm, unsigned opc2, uint32_t& v) {
    auto ro = [&](uint64_t x) { if (!l) return false; v = (uint32_t)x; return true; };
    auto sys = [&](uint32_t reg) {  // the AArch64 register of the same function (generic timer, GIC CPU interface)
        uint64_t x = v;
        if (!sysReg(c, reg, !l, x, 0, c.curPc)) return false;
        if (l) v = (uint32_t)x;
        return true;
    };
    switch (crn) {
        case 0:
            if (opc1 == 0 && crm == 0) {
                switch (opc2) {
                    case 0: case 4: case 7: return ro(midr_);                 // MIDR (and its aliases)
                    case 1: return ro(0x84448004);                           // CTR: VIPT L1 I, 64-byte lines
                    case 2: case 3: case 6: return ro(0);                    // TCMTR, TLBTR, REVIDR
                    case 5: return ro(c.mpidr | 0x80000000u);               // MPIDR (multiprocessing extensions)
                }
            }
            if (opc1 == 0 && crm >= 1 && crm <= 3) {                         // the identification registers
                static const uint32_t id[3][8] = {
                    {0x00000131, 0x00010001, 0, 0, 0x10101105, 0x40000000, 0x01240000, 0x02102211},  // PFR0 PFR1 DFR0 AFR0 MMFR0-3
                    {0x02101110, 0x13112111, 0x21232041, 0x11112131, 0x10011142, 0, 0, 0},          // ISAR0-5, MMFR4
                    {0, 0, 0, 0, 0, 0, 0, 0},
                };
                return ro(id[crm - 1][opc2]);
            }
            if (opc1 == 1 && crm == 0 && opc2 == 0) return ro(c.csselr < 6 ? (c.csselr == 0 ? ccsidr_[0] : c.csselr == 1 ? ccsidr_[1] : c.csselr == 2 ? ccsidr_[2] : 0) : 0);  // CCSIDR
            if (opc1 == 1 && crm == 0 && opc2 == 1) return ro(0x0a200023);   // CLIDR: L1 I+D, L2
            if (opc1 == 1 && crm == 0 && opc2 == 7) return ro(0);            // AIDR
            if (opc1 == 2 && crm == 0 && opc2 == 0) { if (l) v = (uint32_t)c.csselr; else c.csselr = v & 15; return true; }  // CSSELR
            return false;
        case 1:
            if (opc1 == 0 && crm == 0 && opc2 == 0) {                        // SCTLR
                if (l) { v = (uint32_t)c.sctlr; return true; }
                const uint64_t old = c.sctlr;
                c.sctlr = (v & 0x7a2b787fu) | 0x00c50000u;  // (RES1 23, 22, 18, 16)
                if ((old ^ c.sctlr) & 1) c.flushTlb();
                return true;
            }
            if (opc1 == 0 && crm == 0 && opc2 == 1) { if (l) v = (uint32_t)c.actlr; else c.actlr = v; return true; }      // ACTLR
            if (opc1 == 0 && crm == 0 && opc2 == 2) { if (l) v = (uint32_t)c.cpacr; else c.cpacr = v & 0x00f00000u; return true; }  // CPACR (cp10, cp11)
            return false;
        case 2:
            if (opc1 != 0 || crm != 0) return false;
            if (opc2 == 0) { if (l) v = (uint32_t)c.ttbr0; else { c.ttbr0 = v; c.flushFast(); } return true; }   // TTBR0 (32-bit)
            if (opc2 == 1) { if (l) v = (uint32_t)c.ttbr1; else { c.ttbr1 = v; c.flushFast(); } return true; }   // TTBR1
            if (opc2 == 2) {                                                                  // TTBCR
                if (l) { v = c.ttbcr; return true; }
                c.ttbcr = v & ((v >> 31) ? 0xb7f7bfffu : 0x37u);
                c.flushTlb();
                return true;
            }
            return false;
        case 3:
            if (opc1 == 0 && crm == 0 && opc2 == 0) { if (l) v = c.dacr; else { c.dacr = v; c.flushTlb(); } return true; }  // DACR
            return false;
        case 4:
            if (opc1 == 0 && crm == 6 && opc2 == 0) return sys(SR(3, 0, 4, 6, 0));          // ICC_PMR
            return false;
        case 5:
            if (opc1 != 0) return false;
            if (crm == 0 && opc2 == 0) { if (l) v = c.dfsr; else c.dfsr = v; return true; } // DFSR
            if (crm == 0 && opc2 == 1) { if (l) v = c.ifsr; else c.ifsr = v; return true; } // IFSR
            if (crm == 1 && opc2 <= 1) { if (l) v = 0; return true; }                       // ADFSR, AIFSR
            return false;
        case 6:
            if (opc1 != 0 || crm != 0) return false;
            if (opc2 == 0) { if (l) v = c.dfar; else c.dfar = v; return true; }              // DFAR
            if (opc2 == 2) { if (l) v = c.ifar; else c.ifar = v; return true; }              // IFAR
            return false;
        case 7:
            if (opc1 != 0) return false;
            if (crm == 4 && opc2 == 0) { if (l) v = (uint32_t)c.par; else c.par = v; return true; }  // PAR (32-bit)
            if (crm == 8 && opc2 < 4) { if (l) return false; ats32(c, v, opc2 & 1, opc2 & 2); return true; }  // ATS1C**
            if (l) return false;
            if (crm == 10 && opc2 == 4) { if (c.tlbiPending) waitFlushes(c); return true; }  // CP15DSB
            // cache and branch predictor maintenance, CP15ISB, CP15DMB: nothing to keep coherent
            return crm == 1 || crm == 5 || crm == 6 || crm == 10 || crm == 11 || crm == 14;
        case 8: {                                                                             // TLB maintenance
            if (opc1 != 0 || l) return false;
            const bool is = crm == 3;
            if (crm != 3 && crm != 5 && crm != 6 && crm != 7) return false;
            static const uint8_t kinds[8] = {0, 1, 2, 3, 0, 1, 0, 3};
            tlbi32(c, kinds[opc2], v, is);
            return true;
        }
        case 9:                                                                               // the performance monitors: none (PMCR.N 0)
            if (crm >= 12) { if (l) v = 0; return true; }
            return false;
        case 10:
            if (opc1 == 0 && crm == 2 && opc2 == 0) { if (l) v = c.prrr; else c.prrr = v; return true; }  // PRRR / MAIR0
            if (opc1 == 0 && crm == 2 && opc2 == 1) { if (l) v = c.nmrr; else c.nmrr = v; return true; }  // NMRR / MAIR1
            if (opc1 == 0 && crm == 3 && opc2 <= 1) { if (l) v = 0; return true; }                         // AMAIR0, AMAIR1
            if (crm <= 1) { if (l) v = 0; return true; }                                                    // TLB lockdown
            return false;
        case 12:
            if (opc1 == 0 && crm == 0 && opc2 == 0) { if (l) v = (uint32_t)c.vbar; else c.vbar = v & ~31u; return true; }  // VBAR
            if (opc1 == 0 && crm == 1 && opc2 == 0) return ro((c.irqLine ? 0x80 : 0));                      // ISR
            if (opc1 == 0 && (crm == 8 || crm == 9 || crm == 11 || crm == 12)) return sys(SR(3, 0, 12, crm, opc2));  // ICC_*
            return false;
        case 13:
            if (opc1 != 0 || crm != 0) return false;
            switch (opc2) {
                case 0: if (l) v = 0; return true;                                            // FCSEIDR
                case 1: if (l) v = (uint32_t)c.contextidr; else { c.contextidr = v; c.flushFast(); } return true;  // CONTEXTIDR
                case 2: if (l) v = (uint32_t)c.tpidr0; else c.tpidr0 = v; return true;        // TPIDRURW
                case 3: if (l) v = (uint32_t)c.tpidrro0; else c.tpidrro0 = v; return true;    // TPIDRURO
                case 4: if (l) v = (uint32_t)c.tpidr1; else c.tpidr1 = v; return true;        // TPIDRPRW
            }
            return false;
        case 14:                                                                              // the generic timer
            if (opc1 != 0) return false;
            if (crm == 0 && opc2 == 0) { if (l) v = (uint32_t)timerHz; return true; }        // CNTFRQ (writes ignored)
            if (crm == 1 && opc2 == 0) return sys(SR(3, 0, 14, 1, 0));                       // CNTKCTL
            if ((crm == 2 || crm == 3) && opc2 <= 1) return sys(SR(3, 3, 14, crm, opc2));    // CNTP/CNTV _TVAL, _CTL
            return false;
        case 15:
            if (crm <= 1 || opc1 == 4) { if (l) v = 0; return true; }                        // IMPLEMENTATION DEFINED: read as zero
            return false;
    }
    return false;
}
// MRRC / MCRR at PL1 (a7). False: UNDEFINED.
inline bool Machine::cp15dpl1(Cpu& c, bool l, unsigned opc1, unsigned crm, uint64_t& v) {
    auto sys = [&](uint32_t reg) {
        if (!sysReg(c, reg, !l, v, 0, c.curPc)) return false;
        return true;
    };
    if (crm == 2 && opc1 == 0) { if (l) v = c.ttbr0; else { c.ttbr0 = v; c.flushFast(); } return true; }  // TTBR0 (64-bit, LPAE)
    if (crm == 2 && opc1 == 1) { if (l) v = c.ttbr1; else { c.ttbr1 = v; c.flushFast(); } return true; }  // TTBR1
    if (crm == 7 && opc1 == 0) { if (l) v = c.par; else c.par = v; return true; }          // PAR (64-bit)
    if (crm == 14) {
        switch (opc1) {
            case 0: if (!l) return false; v = counterRead(c); return true;                  // CNTPCT
            case 1: if (!l) return false; v = counterRead(c) - c.cntvoff; return true;      // CNTVCT
            case 2: return sys(SR(3, 3, 14, 2, 2));                                         // CNTP_CVAL
            case 3: return sys(SR(3, 3, 14, 3, 2));                                         // CNTV_CVAL
        }
        return false;
    }
    if (crm == 12 && !l && opc1 <= 2) return sys(opc1 == 0 ? SR(3, 0, 12, 11, 5) : opc1 == 1 ? SR(3, 0, 12, 11, 6) : SR(3, 0, 12, 11, 7));  // ICC_SGI1R, ASGI1R, SGI0R
    return false;
}

// ------------------------------------------------------- translation
// The VMSAv7 short-descriptor walk (TTBCR.EAE 0). The result as walk()'s;
// a fault as a short-descriptor code (bit 12, the domain in 11:8, FS).
inline uint32_t Machine::walkShort(Cpu& c, uint32_t va, uint64_t& pa, uint8_t& perm, bool& global, unsigned& level) {
    const unsigned n = c.ttbcr & 7;
    uint64_t table;
    bool upper = n && (va >> (32 - n));
    level = 1;
    if (upper) { if (c.ttbcr >> 5 & 1) return 0x1005; table = (uint32_t)c.ttbr1 & 0xffffc000u; }
    else { if (c.ttbcr >> 4 & 1) return 0x1005; table = (uint32_t)c.ttbr0 & ~((1u << (14 - n)) - 1); }
    const uint32_t idx = upper ? (va >> 20) : (va >> 20) & ((1u << (12 - n)) - 1);
    uint64_t d1;
    if (!phys(table + idx * 4, 4, d1)) return 0x100c;
    const unsigned t1 = d1 & 3;
    if (t1 == 0 || t1 == 3) return 0x1005;
    unsigned dom, ap, xn, pxn;
    bool ng;
    uint64_t base;
    if (t1 == 1) {  // a page table
        dom = (d1 >> 5) & 15;
        pxn = (d1 >> 2) & 1;
        uint64_t d2;
        level = 2;
        if (!phys((d1 & 0xfffffc00u) + ((va >> 12) & 0xff) * 4, 4, d2)) return 0x100e | dom << 8;
        if ((d2 & 3) == 0) return 0x1007 | dom << 8;
        if ((d2 & 3) == 1) { base = (d2 & 0xffff0000u) | (va & 0xf000); xn = (d2 >> 15) & 1; }  // large page
        else { base = d2 & 0xfffff000u; xn = d2 & 1; }                                         // small page
        ap = ((d2 >> 4) & 3) | ((d2 >> 9) & 1) << 2;
        ng = (d2 >> 11) & 1;
    } else if (!(d1 >> 18 & 1)) {  // a section
        dom = (d1 >> 5) & 15;
        base = (d1 & 0xfff00000u) | (va & 0x000ff000u);
        xn = (d1 >> 4) & 1;
        pxn = d1 & 1;
        ap = ((d1 >> 10) & 3) | ((d1 >> 15) & 1) << 2;
        ng = (d1 >> 17) & 1;
    } else {  // a supersection (domain 0)
        dom = 0;
        base = (d1 & 0xff000000u) | (uint64_t)((d1 >> 20) & 15) << 32 | (uint64_t)((d1 >> 5) & 15) << 36 | (va & 0x00fff000u);
        xn = (d1 >> 4) & 1;
        pxn = d1 & 1;
        ap = ((d1 >> 10) & 3) | ((d1 >> 15) & 1) << 2;
        ng = (d1 >> 17) & 1;
    }
    const unsigned dacr = (c.dacr >> (2 * dom)) & 3;
    if (dacr == 0 || dacr == 2) return (level == 1 ? 0x1009 : 0x100b) | dom << 8;  // domain fault
    const bool afe = c.sctlr >> 29 & 1;
    if (afe && !(ap & 1)) return (level == 1 ? 0x1003 : 0x1006) | dom << 8;      // access flag fault
    bool r1, w1, r0, w0;
    if (dacr == 3) { r1 = w1 = r0 = w0 = true; xn = 0; pxn = 0; }               // manager: no permission checks
    else if (afe) {  // AP[2:1]
        const unsigned a = ap >> 1;
        r1 = true; w1 = !(a & 2); r0 = a & 1; w0 = a == 1;
    } else {
        switch (ap) {
            case 1: r1 = w1 = true; r0 = w0 = false; break;
            case 2: r1 = w1 = r0 = true; w0 = false; break;
            case 3: r1 = w1 = r0 = w0 = true; break;
            case 5: r1 = true; w1 = r0 = w0 = false; break;
            case 6: case 7: r1 = r0 = true; w1 = w0 = false; break;
            default: r1 = w1 = r0 = w0 = false; break;
        }
    }
    perm = (r1 ? 1 : 0) | (w1 ? 2 : 0) | (r0 ? 8 : 0) | (w0 ? 16 : 0);
    const bool wxn = c.sctlr >> 19 & 1, uwxn = c.sctlr >> 20 & 1;
    if (r1 && !xn && !pxn && !(wxn && w1) && !(uwxn && w0)) perm |= 4;
    if (r0 && !xn && !(wxn && w0)) perm |= 32;
    pa = base & ~0xfffull;
    global = !ng;
    c.walkDom = (uint8_t)dom;
    return 0;
}
// The long-descriptor walk (TTBCR.EAE 1, LPAE): 4 KiB granule tables of
// VMSAv8-64's format for a 32-bit input address.
inline uint32_t Machine::walkLong(Cpu& c, uint32_t va, uint64_t& pa, uint8_t& perm, bool& global, unsigned& level) {
    const unsigned t0 = c.ttbcr & 7, t1 = (c.ttbcr >> 16) & 7;
    const uint64_t v = va;
    bool upper;
    level = 1;
    if (t0 == 0 && t1 == 0) upper = false;
    else if (t1 == 0) upper = v >= (1ull << (32 - t0));
    else if (t0 == 0) upper = v >= (1ull << 32) - (1ull << (32 - t1));
    else {
        if (v < (1ull << (32 - t0))) upper = false;
        else if (v >= (1ull << 32) - (1ull << (32 - t1))) upper = true;
        else return F_TRANS + 1;
    }
    const unsigned tsz = upper ? t1 : t0;
    if (c.ttbcr >> (upper ? 23 : 7) & 1) return F_TRANS + 1;  // EPD
    const unsigned in = 32 - tsz;
    unsigned lv = tsz <= 1 ? 1 : 2;
    const unsigned x = lv == 1 ? 5 - tsz : 14 - tsz;  // the table's alignment
    uint64_t table = (upper ? c.ttbr1 : c.ttbr0) & 0xffffffffffull & ~((1ull << x) - 1);
    bool apNoEl0 = false, apRo = false, pxnT = false, xnT = false;
    for (;; lv++) {
        level = lv;
        const unsigned shift = 39 - 9 * lv;
        const uint64_t idx = (v >> shift) & (shift + 9 <= in ? 0x1ff : ((1ull << (in - shift)) - 1));
        uint64_t d = 0;
        if (!phys(table + idx * 8, 8, d)) return F_EXTWALK + lv;
        if (!(d & 1)) return F_TRANS + lv;
        if (lv < 3 && (d & 2)) {
            pxnT |= d >> 59 & 1;
            xnT |= d >> 60 & 1;
            apNoEl0 |= d >> 61 & 1;
            apRo |= d >> 62 & 1;
            table = d & 0xfffffff000ull;
            continue;
        }
        if (lv == 3 && !(d & 2)) return F_TRANS + lv;
        if (!(d >> 10 & 1)) return F_ACCESS + lv;
        const uint64_t bs = 1ull << shift;
        pa = ((d & 0xfffffff000ull & ~(bs - 1)) | (v & (bs - 1))) & ~0xfffull;
        const unsigned ap = (unsigned)(d >> 6) & 3;
        const bool el0 = (ap & 1) && !apNoEl0, ro = (ap & 2) || apRo;
        perm = 1;
        if (!ro) perm |= 2;
        if (el0) perm |= 8 | (ro ? 0 : 16);
        const bool pxn = (d >> 53 & 1) || pxnT, xn = (d >> 54 & 1) || xnT;
        const bool wxn = c.sctlr >> 19 & 1, uwxn = c.sctlr >> 20 & 1;
        if (!pxn && !xn && !(wxn && !ro) && !(uwxn && el0 && !ro)) perm |= 4;
        if (!xn && !(wxn && el0 && !ro)) perm |= 32;
        global = !(d >> 11 & 1);
        c.walkAttr = (uint8_t)(d >> 2 & 7);
        return 0;
    }
}

inline uint32_t Machine::walk32(Cpu& c, uint32_t va, uint64_t& pa, uint8_t& perm, bool& global, unsigned& level) {
    return c.ttbcr >> 31 ? walkLong(c, va, pa, perm, global, level) : walkShort(c, va, pa, perm, global, level);
}

}  // namespace a64
}  // namespace vp
