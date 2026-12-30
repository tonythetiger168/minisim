// a64timing.hpp - the A64 front end of mvplat's cycle model (-cpumodel a53,
// -cpumodel a35): what each AArch64 instruction is to the in-order timing
// engine of xj_e2.hpp (its kind, the registers it reads and writes, its
// latency, the address it touches), and the settings of the a53 and a35
// cores.
//
// The engine is shared with the Xianji-E2 model: the same caches, L2,
// branch predictors, TLBs and issue rules; this file only classifies A64
// instructions and chooses the numbers.
//
// Where the numbers come from (public material only; no Arm code, no core
// RTL, nothing under NDA):
//  - cache, TLB and predictor sizes and the pipeline shape: the Cortex-A53
//    and Cortex-A35 Technical Reference Manuals (Arm DDI 0500, DDI 0515);
//  - instruction latencies, issue width and the mispredict penalty: LLVM's
//    scheduling model AArch64SchedA53.td (Apache-2.0 WITH LLVM-exception),
//    which LLVM also uses for the Cortex-A35;
//  - the L2 and memory latencies: defaults typical of the published
//    measurements of A53 boards; every number is a setting
//    (-cpumodel a53,l2lat=15,memlat=180) so a user calibrates against their
//    own silicon.
// These are models of cores of that class, written from public data; they
// are not Arm's, not endorsed by Arm, and not cycle-exact against any
// particular silicon. "Cortex" is a trademark of Arm Limited.
#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>

#include "xj_e2.hpp"

namespace vp {

// The settings of a model by its name (a53, a35); false: not an Arm model.
inline bool armCoreConfig(const std::string& name, XjE2Config& c) {
    if (name == "a53") {
        // TRM: L1 I 8-64 KiB 2-way, L1 D 8-64 KiB 4-way (32 KiB each is the
        // usual build), 64-byte lines; L2 128 KiB-2 MiB 16-way, shared by
        // up to 4 cores; 10-entry micro TLBs and a 512-entry 4-way main TLB;
        // 8-entry return stack, 256-entry indirect predictor.
        c.l1KiB = 32; c.l1Ways = 4; c.l1iKiB = 32; c.l1iWays = 2;
        c.l2KiB = 512; c.l2Ways = 16; c.l2Banks = 1; c.l2Lat = 13; c.l2Busy = 2;
        c.memLat = 150; c.memBusy = 8; c.snoopLat = 6; c.dirtyLat = 10; c.mmioLat = 30;
        c.itlb = 10; c.dtlb = 10; c.stlb = 512; c.stlbWays = 4; c.stlbLat = 2;
        // LLVM: MispredictPenalty 9 (the Software Optimization spreadsheet),
        // IssueWidth 2, one load/store pipe, load-to-use 3.
        c.mispredict = 9; c.issue = 2; c.memPorts = 1; c.loadUse = 3; c.pairTaken = 1;
        c.bp = 1; c.bht = 4096; c.btb = 256; c.ras = 8; c.itc = 256;
        // integer MAC 3 to a dependent ALU (4 less the ALU's read advance of 1);
        // SDIV/UDIV: LLVM's 4 is its minimum; 12 (X) and 8 (W) are typical of
        // the data-dependent iterative divider
        c.mulLat = 3; c.divLat = 12; c.divwLat = 8;
        // FP/ASIMD: arithmetic 4, multiply-accumulate 8 (4 between dependent
        // accumulates), moves and simple ops 2, divide/sqrt not pipelined
        c.fpLat = 4; c.fmaLat = 8; c.fmiscLat = 2; c.fdivS = 13; c.fdivD = 22; c.fsqrtS = 12; c.fsqrtD = 22;
        c.prefetch = 1; c.pfDegree = 2; c.pfQueue = 4;
        return true;
    }
    if (name == "a35") {
        // TRM: the same 8-stage in-order dual-issue shape at a lower power
        // point: L1 I and D 8-64 KiB (32 KiB usual; I 2-way, D 4-way), L2
        // 128 KiB-1 MiB 8-way, 10-entry micro TLBs, a 512-entry 2-way main
        // TLB, a smaller conditional predictor and no indirect predictor
        // beyond the BTAC; integer divide and the NEON/FP unit narrower
        // (64-bit datapath: Q-form operations take two passes).
        c.l1KiB = 32; c.l1Ways = 4; c.l1iKiB = 32; c.l1iWays = 2;
        c.l2KiB = 256; c.l2Ways = 8; c.l2Banks = 1; c.l2Lat = 12; c.l2Busy = 2;
        c.memLat = 150; c.memBusy = 8; c.snoopLat = 6; c.dirtyLat = 10; c.mmioLat = 30;
        c.itlb = 10; c.dtlb = 10; c.stlb = 512; c.stlbWays = 2; c.stlbLat = 2;
        c.mispredict = 8; c.issue = 2; c.memPorts = 1; c.loadUse = 3; c.pairTaken = 0;
        c.bp = 1; c.bht = 1024; c.btb = 128; c.ras = 8; c.itc = 0;
        c.mulLat = 3; c.divLat = 12; c.divwLat = 8;
        c.fpLat = 4; c.fmaLat = 8; c.fmiscLat = 2; c.fdivS = 14; c.fdivD = 29; c.fsqrtS = 14; c.fsqrtD = 29;
        c.qTwice = 1;
        c.prefetch = 1; c.pfDegree = 1; c.pfQueue = 2;
        return true;
    }
    if (name == "a7") {
        // TRM: an 8-stage in-order pipeline with partial dual issue; L1 I
        // 8-64 KiB 2-way, L1 D 8-64 KiB 4-way (32 KiB each the usual
        // build); L2 128 KiB-1 MiB 8-way, shared; 10-entry micro TLBs and a
        // 256-entry 2-way main TLB; 8-entry return stack. The NEON/VFPv4
        // unit has a 64-bit datapath (Q-form operations take two passes).
        // The TRM gives no instruction timings: the latencies below are
        // estimates of the same class as the a35's, checked against
        // published measurements of boards of this class.
        c.l1KiB = 32; c.l1Ways = 4; c.l1iKiB = 32; c.l1iWays = 2;
        c.l2KiB = 512; c.l2Ways = 8; c.l2Banks = 1; c.l2Lat = 15; c.l2Busy = 2;
        c.memLat = 150; c.memBusy = 8; c.snoopLat = 6; c.dirtyLat = 10; c.mmioLat = 30;
        c.itlb = 10; c.dtlb = 10; c.stlb = 256; c.stlbWays = 2; c.stlbLat = 2;
        c.mispredict = 8; c.issue = 2; c.memPorts = 1; c.loadUse = 3; c.pairTaken = 0;
        c.bp = 1; c.bht = 512; c.btb = 64; c.ras = 8; c.itc = 0;
        c.mulLat = 3; c.divLat = 12; c.divwLat = 12;
        c.fpLat = 4; c.fmaLat = 8; c.fmiscLat = 2; c.fdivS = 18; c.fdivD = 32; c.fsqrtS = 17; c.fsqrtD = 32;
        c.qTwice = 1;
        c.prefetch = 1; c.pfDegree = 1; c.pfQueue = 2;
        return true;
    }
    return false;
}

namespace a64t {

using Dec = XjE2::Dec;
constexpr int SP = 64, NZCV = 65;

// An integer register as a source or destination: x0..x30 are 1..31; 31 is
// SP where the encoding says so (sp), else XZR (none).
inline int8_t X(unsigned r, bool sp = false) { return (int8_t)(r < 31 ? (int)r + 1 : sp ? SP : -1); }
inline int8_t V(unsigned r) { return (int8_t)(32 + (r & 31)); }

// What the instruction at pc is. x: the integer registers before it runs
// (x[0..30]), sp: the stack pointer in use; va / vaSet: the data address of
// a load or store.
inline Dec classify(uint32_t i, uint64_t pc, const uint64_t* x, uint64_t sp, const XjE2Config& cf, uint64_t& va, bool& vaSet) {
    Dec d;
    d.own = true;
    vaSet = false;
    const unsigned rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31, ra = (i >> 10) & 31;
    auto reg = [&](unsigned r, bool spOk) -> uint64_t { return r < 31 ? x[r] : spOk ? sp : 0; };
    auto setVa = [&](uint64_t a) { va = a; vaSet = true; };
    const unsigned op0 = (i >> 25) & 0xf;
    switch (op0) {
        case 0x8: case 0x9: {  // data processing, immediate
            const unsigned k = (i >> 23) & 7;
            if (k <= 1) { d.rd = X(rd); break; }                             // ADR, ADRP
            if (k == 2) {                                                     // ADD/SUB immediate
                const bool s = i >> 29 & 1;
                d.rs[0] = X(rn, true); d.rd = X(rd, !s);
                if (s) d.rdx[0] = NZCV;
                break;
            }
            if (k == 4) {                                                     // logical immediate
                const bool s = ((i >> 29) & 3) == 3;
                d.rs[0] = X(rn); d.rd = X(rd, !s);
                if (s) d.rdx[0] = NZCV;
                break;
            }
            if (k == 5) { d.rd = X(rd); if (((i >> 29) & 3) == 3) d.rs[0] = X(rd); break; }  // MOVN/MOVZ/MOVK
            if (k == 6) { d.rs[0] = X(rn); d.rd = X(rd); if (((i >> 29) & 3) == 1) d.rs[1] = X(rd); break; }  // bitfield (BFM reads rd)
            if (k == 7) { d.rs[0] = X(rn); d.rs[1] = X(rm); d.rd = X(rd); break; }  // EXTR
            d.rs[0] = X(rn, true); d.rd = X(rd, true);                        // ADDG/SUBG
            break;
        }
        case 0xa: case 0xb: {  // branches, exception generation, system
            if ((i & 0x7c000000) == 0x14000000) {                              // B, BL
                d.k = XjE2::K_JAL;
                if (i >> 31) { d.rd = X(30); d.call = true; }
                break;
            }
            if ((i & 0xff000010) == 0x54000000) { d.k = XjE2::K_BR; d.rs[0] = NZCV; break; }  // B.cond
            if ((i & 0x7e000000) == 0x34000000 || (i & 0x7e000000) == 0x36000000) {         // CBZ/CBNZ, TBZ/TBNZ
                d.k = XjE2::K_BR; d.rs[0] = X(rd);
                break;
            }
            if ((i & 0xfe000000) == 0xd6000000) {                              // branch to register
                const unsigned opc = (i >> 21) & 15;
                if (opc == 4) { d.k = XjE2::K_XRET; d.refetch = true; break; }  // ERET (and ERETAA/AB)
                d.k = XjE2::K_JALR;
                d.rs[0] = X(rn);
                if ((i >> 11 & 1) && (opc == 8 || opc == 9)) d.rs[1] = X(rd, true);  // BRAA/BLRAA: the modifier
                if (opc == 1 || opc == 9) { d.rd = X(30); d.call = true; }      // BLR, BLRA*
                if (opc == 2) { d.ret = true; if (rn == 31 || (i >> 11 & 1)) d.rs[0] = X(30); }  // RET, RETAA/AB
                break;
            }
            if ((i & 0xff000000) == 0xd4000000) { d.k = XjE2::K_SYS; d.refetch = true; break; }  // SVC, HVC, SMC, BRK
            if ((i & 0xffc00000) == 0xd5000000) {                              // system
                const bool l = i >> 21 & 1;
                const unsigned op0s = (i >> 19) & 3, crn = (i >> 12) & 15;
                if (op0s == 0 && crn == 2) break;                              // hints: one cycle
                if (op0s == 0 && crn == 3) {                                   // barriers
                    const unsigned op2 = (i >> 5) & 7;
                    d.k = XjE2::K_FENCE;
                    if (op2 == 6) { d.k = XjE2::K_SYS; d.refetch = true; }      // ISB
                    break;
                }
                if (op0s == 0) { d.k = XjE2::K_SYS; d.refetch = true; break; }  // MSR (immediate): PSTATE
                if (op0s == 1) {                                               // SYS: TLBI, IC, DC, AT
                    d.k = XjE2::K_SYS;
                    d.rs[0] = X(rd);
                    if (crn == 8) { d.tlbFlush = true; d.refetch = false; }   // TLBI (a DSB, ISB follow)
                    else if (crn == 7) {
                        const unsigned crm = (i >> 8) & 15;
                        if (crm == 5 || crm == 1) d.icFlush = true;           // IC
                        else if (crm == 4 && ((i >> 5) & 7) == 1) {           // DC ZVA: a store of a line
                            d.k = XjE2::K_STORE; d.st = true; setVa(reg(rd, false) & ~63ull);
                        }
                    }
                    break;
                }
                d.k = XjE2::K_CSR;                                             // MRS, MSR (register)
                if (l) d.rd = X(rd);
                else {
                    d.rs[0] = X(rd);
                    const uint32_t sr = (i >> 5) & 0xffff;
                    // the translation regime: TTBR0/1, TCR, SCTLR, CONTEXTIDR
                    const bool xl = sr == 0xc100 || sr == 0xc101 || sr == 0xc102 || sr == 0xc080 || sr == 0xc681;
                    const bool quiet = sr == 0xda10 || sr == 0xda20 || sr == 0xda21 || sr == 0xde82 || sr == 0xde83 ||
                                       sr == 0xc684 || sr == 0xde90 || sr == 0xc208 || sr == 0xc200;  // NZCV, FPCR, FPSR, TPIDR*, SP_EL0, ELR
                    if (xl) d.tlbFlush = true;
                    d.refetch = !quiet;
                    if (sr == 0xda10) d.rdx[0] = NZCV;
                }
                break;
            }
            break;
        }
        case 0x4: case 0x6: case 0xc: case 0xe: {  // loads and stores
            const bool vreg = i >> 26 & 1;
            auto T = [&](unsigned r) { return vreg ? V(r) : X(r); };
            if ((i & 0x3f000000) == 0x08000000) {                              // exclusive, acquire/release
                const bool l = i >> 22 & 1, pair = i >> 21 & 1, o0 = i >> 23 & 1;
                setVa(reg(rn, true));
                d.rs[0] = X(rn, true);
                if (!o0 && pair && !(i >> 31)) {                               // CASP (FEAT_LSE)
                    d.k = XjE2::K_AMO; d.st = true; d.rd = X(rm); d.rs[1] = X(rd); d.rs[2] = X(rd + 1);
                    break;
                }
                if (o0 && pair) { d.k = XjE2::K_AMO; d.st = true; d.rd = X(rm); d.rs[1] = X(rd); break; }  // CAS
                if (l) {
                    d.k = XjE2::K_LOAD; d.rd = X(rd);
                    if (pair) { d.rdx[0] = X(ra); d.rdxSame[0] = true; }
                } else {
                    d.k = XjE2::K_STORE; d.st = true; d.rs[1] = X(rd);
                    if (pair) d.rs[2] = X(ra);
                    if (!(i >> 23 & 1)) d.rdx[0] = X(rm);                     // STXR, STLXR: the status
                }
                break;
            }
            if ((i & 0x3b000000) == 0x18000000) {                              // load literal
                int64_t imm = (int64_t)((uint64_t)((i >> 5) & 0x7ffff) << 45) >> 43;
                if (!vreg && ((i >> 30) & 3) == 3) break;                      // PRFM literal
                d.k = XjE2::K_LOAD; d.rd = T(rd);
                setVa(pc + (uint64_t)imm);
                break;
            }
            if ((i & 0x38000000) == 0x28000000) {                              // pairs
                const unsigned opc = (i >> 30) & 3, idx = (i >> 23) & 3;
                const bool l = i >> 22 & 1;
                const unsigned scale = vreg ? 2 + opc : 2 + (opc >> 1);
                const int64_t imm = (int64_t)((uint64_t)((i >> 15) & 0x7f) << 57) >> 57 << scale;
                const uint64_t b = reg(rn, true);
                setVa(idx == 1 ? b : b + (uint64_t)imm);
                d.rs[0] = X(rn, true);
                if (l) { d.k = XjE2::K_LOAD; d.rd = T(rd); d.rdx[0] = T(ra); d.rdxSame[0] = true; }
                else { d.k = XjE2::K_STORE; d.st = true; d.rs[1] = T(rd); d.rs[2] = T(ra); }
                if (idx == 1 || idx == 3) d.rdx[1] = X(rn, true);              // write-back
                if (vreg && opc == 2) d.lat = 2;                               // Q pair: two beats
                break;
            }
            if ((i & 0x38000000) == 0x38000000) {                              // single register
                const unsigned size = (i >> 30) & 3, opc = (i >> 22) & 3;
                const uint64_t b = reg(rn, true);
                d.rs[0] = X(rn, true);
                bool load = opc != 0, wb = false;
                if (!vreg && size == 3 && opc == 2) load = false;              // PRFM: no data
                if (vreg) load = opc & 1;
                const unsigned scale = vreg ? ((opc & 2) ? 4 : size) : size;
                if ((i >> 24) & 1) setVa(b + ((uint64_t)((i >> 10) & 0xfff) << scale));  // unsigned offset
                else if (i >> 21 & 1) {
                    const unsigned o = (i >> 10) & 3;
                    if (o == 2) {                                              // register offset
                        uint64_t m = reg(rm, false);
                        const unsigned opt = (i >> 13) & 7;
                        if (opt == 2) m = (uint32_t)m;
                        else if (opt == 6) m = (uint64_t)(int64_t)(int32_t)m;
                        if (i >> 12 & 1) m <<= scale;
                        setVa(b + m);
                        d.rs[1] = X(rm);
                    } else if (o == 0) {                                       // atomic memory operations (FEAT_LSE)
                        setVa(b);
                        d.k = XjE2::K_AMO; d.st = true; d.rs[1] = X(rm); d.rd = X(rd);
                        break;
                    } else {                                                   // LDRAA/LDRAB
                        setVa(b);
                        load = true;
                        wb = o == 3;
                    }
                } else {
                    const int64_t imm9 = (int64_t)((uint64_t)((i >> 12) & 0x1ff) << 55) >> 55;
                    const unsigned o = (i >> 10) & 3;
                    setVa(o == 1 ? b : b + (uint64_t)imm9);
                    wb = o == 1 || o == 3;
                }
                if (!vreg && size == 3 && opc == 2) { if (wb) d.rd = X(rn, true); break; }  // PRFM
                if (load) { d.k = XjE2::K_LOAD; d.rd = T(rd); }
                else { d.k = XjE2::K_STORE; d.st = true; d.rs[2] = T(rd); }
                if (wb) d.rdx[1] = X(rn, true);
                break;
            }
            if ((i & 0xbf800000) == 0x0c000000 || (i & 0xbf800000) == 0x0c800000 ||
                (i & 0xbf800000) == 0x0d000000 || (i & 0xbf800000) == 0x0d800000) {  // AdvSIMD structures
                const bool l = i >> 22 & 1, post = i >> 23 & 1;
                setVa(reg(rn, true));
                d.rs[0] = X(rn, true);
                if (l) { d.k = XjE2::K_LOAD; d.rd = V(rd); } else { d.k = XjE2::K_STORE; d.st = true; d.rs[1] = V(rd); }
                if (post) { d.rdx[1] = X(rn, true); if (rm != 31) d.rs[2] = X(rm); }
                const unsigned n = (i >> 24 & 1) ? 1 : ((i >> 12) & 15) == 0 || ((i >> 12) & 15) == 2 ? 4
                                 : ((i >> 12) & 15) == 4 || ((i >> 12) & 15) == 6 ? 3
                                 : ((i >> 12) & 15) == 8 || ((i >> 12) & 15) == 10 ? 2 : 1;
                d.lat = (uint8_t)n;  // beats
                break;
            }
            // other (SVE, MTE tag stores, LDAPR...): a load or store at Xn
            setVa(reg(rn, true));
            d.rs[0] = X(rn, true);
            if (i >> 22 & 1) { d.k = XjE2::K_LOAD; d.rd = T(rd); } else { d.k = XjE2::K_STORE; d.st = true; d.rs[1] = T(rd); }
            break;
        }
        case 0x5: case 0xd: {  // data processing, register
            if (!(i >> 28 & 1)) {                                              // logical / add-sub (shifted, extended)
                const bool addsub = i >> 24 & 1, s = addsub ? (i >> 29 & 1) : (((i >> 29) & 3) == 3);
                const bool ext = addsub && (i >> 21 & 1);
                d.rs[0] = X(rn, ext); d.rs[1] = X(rm); d.rd = X(rd, ext && !s);
                if (s) d.rdx[0] = NZCV;
                if (((i >> 10) & 0x3f) || ext) d.lat = 2;                      // a shifted or extended operand: a cycle more
                break;
            }
            const unsigned k = (i >> 21) & 15;
            if (k == 0) {                                                      // ADC/SBC
                d.rs[0] = X(rn); d.rs[1] = X(rm); d.rs[2] = NZCV; d.rd = X(rd);
                if (i >> 29 & 1) d.rdx[0] = NZCV;
                break;
            }
            if (k == 2) {                                                      // CCMP/CCMN
                d.rs[0] = X(rn); if (!(i >> 11 & 1)) d.rs[1] = X(rm); d.rs[2] = NZCV; d.rd = NZCV;
                break;
            }
            if (k == 4) { d.rs[0] = X(rn); d.rs[1] = X(rm); d.rs[2] = NZCV; d.rd = X(rd); break; }  // CSEL family
            if (k == 6) {
                d.rs[0] = X(rn); d.rd = X(rd);
                if (!(i >> 30 & 1)) {                                          // two sources
                    d.rs[1] = X(rm);
                    const unsigned o = (i >> 10) & 0x3f;
                    if (o == 2 || o == 3) { d.k = XjE2::K_DIV; d.lat = (uint8_t)(i >> 31 ? cf.divLat : cf.divwLat); }
                    else if (o >= 16 && o < 24) { d.lat = 2; }                 // CRC32
                }
                break;
            }
            if (k >= 8) {                                                      // three sources: MADD, MSUB, SMULL, UMULH...
                d.k = XjE2::K_MUL; d.lat = (uint8_t)(cf.mulLat + ((i >> 21 & 2) ? 1 : 0));
                d.rs[0] = X(rn); d.rs[1] = X(rm); if (ra != 31) d.rs[2] = X(ra); d.rd = X(rd);
                break;
            }
            d.rs[0] = X(rn); d.rd = X(rd);
            break;
        }
        case 0x7: case 0xf: {  // SIMD and floating point
            d.k = XjE2::K_FPU;
            d.lat = (uint8_t)cf.fpLat;
            d.rd = V(rd); d.rs[0] = V(rn); d.rs[1] = V(rm);
            const bool q = i >> 30 & 1;
            if ((i & 0x5f000000) == 0x1e000000 && (i >> 21 & 1)) {            // scalar FP data processing / conversion
                const unsigned type = (i >> 22) & 3;
                const unsigned b1510 = (i >> 10) & 63;
                if (b1510 == 0) {                                              // FP <-> integer
                    const unsigned rmode = (i >> 19) & 3, opc = (i >> 16) & 7;
                    d.rs[1] = -1;
                    if (opc == 6 || (opc < 2 && rmode != 0) || (rmode == 0 && opc <= 1) || opc == 4 || opc == 5) {
                        if (opc == 2 || opc == 3 || opc == 7) { d.rs[0] = X(rn); d.rd = V(rd); }  // SCVTF/UCVTF, FMOV to FP
                        else { d.rs[0] = V(rn); d.rd = X(rd); }               // FCVT*, FMOV to general
                    } else { d.rs[0] = X(rn); d.rd = V(rd); }
                    if (opc == 6 || opc == 7) d.lat = (uint8_t)cf.fmiscLat;
                } else if ((b1510 & 0x1f) == 0x10) {                           // one source: FMOV, FABS, FNEG, FSQRT, FCVT, FRINT
                    d.rs[1] = -1;
                    const unsigned opc = (i >> 15) & 63;
                    if (opc == 3) { d.k = XjE2::K_FDIV; d.lat = (uint8_t)(type == 1 ? cf.fsqrtD : cf.fsqrtS); }
                    else if (opc <= 2) d.lat = (uint8_t)cf.fmiscLat;
                } else if ((b1510 & 0xf) == 0x8) {                             // FCMP, FCMPE
                    d.rd = NZCV; if (i & 8) d.rs[1] = -1;
                    d.lat = 1;
                } else if ((b1510 & 7) == 4) { d.rs[0] = d.rs[1] = -1; d.lat = (uint8_t)cf.fmiscLat; }  // FMOV immediate
                else if ((b1510 & 3) == 1) { d.rs[2] = NZCV; d.rd = NZCV; d.lat = 1; }  // FCCMP
                else if ((b1510 & 3) == 3) { d.rs[2] = NZCV; d.lat = (uint8_t)cf.fmiscLat; }  // FCSEL
                else {                                                         // two sources
                    const unsigned opc = (i >> 12) & 15;
                    if (opc == 1) { d.k = XjE2::K_FDIV; d.lat = (uint8_t)(type == 1 ? cf.fdivD : cf.fdivS); }
                    else if (opc >= 4 && opc <= 7) d.lat = (uint8_t)cf.fmiscLat;  // FMAX/FMIN
                }
                break;
            }
            if ((i & 0x5f000000) == 0x1f000000) {                              // FMADD, FMSUB, FNMADD, FNMSUB
                d.rs[2] = V(ra);
                d.lat = (uint8_t)(cf.fmaLat ? cf.fmaLat : cf.fpLat);
                break;
            }
            if ((i & 0x9fe08400) == 0x0e000400) {                              // DUP, INS, UMOV, SMOV
                const unsigned imm4 = (i >> 11) & 15;
                d.rs[1] = -1;
                if (!(i >> 29 & 1) && imm4 == 1) { d.rs[0] = X(rn); }          // DUP (general)
                else if (!(i >> 29 & 1) && imm4 == 3) { d.rs[0] = X(rn); d.rs[1] = V(rd); }  // INS (general)
                else if (!(i >> 29 & 1) && (imm4 == 5 || imm4 == 7)) { d.rd = X(rd); }  // SMOV, UMOV
                else if (i >> 29 & 1) d.rs[1] = V(rd);                         // INS (element)
                d.lat = (uint8_t)cf.fmiscLat;
                break;
            }
            // other AdvSIMD (and SVE / SME): vector arithmetic at the FP
            // latency; a Q-form takes two passes on a 64-bit datapath
            if (cf.qTwice && q && !(i >> 31)) d.lat = (uint8_t)(d.lat + 1);
            // multiply-accumulate and "long" forms read the destination
            if ((i & 0x9f200400) == 0x0e200400) {
                const unsigned opc = (i >> 11) & 31;
                if (opc == 0x19 || opc == 0x12) d.rs[2] = V(rd);               // FMLA/FMLS, MLA/MLS
            }
            break;
        }
        case 0x2: d.k = XjE2::K_FPU; d.lat = (uint8_t)cf.fpLat; d.rd = V(rd); d.rs[0] = V(rn); break;  // SVE
        default: break;
    }
    return d;
}

}  // namespace a64t
}  // namespace vp
