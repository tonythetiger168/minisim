// x86.hpp - an x86-64 processor for mvplat: the architectural state of one
// logical processor and its local APIC. Written from the public architecture
// manuals (the Intel 64 and IA-32 Architectures Software Developer's Manual
// and the AMD64 Architecture Programmer's Manual). No other emulator's code
// is used, and no vendor's processor is claimed: CPUID says "MvplatX86CPU"
// unless the platform file asks for another string.
//
// The machine around it (memory, paging, the decoder and the instructions,
// interrupts, the PC devices) is in x86machine.hpp.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

#include "bus.hpp"
#include "x86jit.hpp"

namespace vp {
namespace x86 {

using u128 = unsigned __int128;

// Exception vectors.
enum : uint8_t {
    X_DE = 0, X_DB = 1, X_NMI = 2, X_BP = 3, X_OF = 4, X_BR = 5, X_UD = 6, X_NM = 7, X_DF = 8,
    X_TS = 10, X_NP = 11, X_SS = 12, X_GP = 13, X_PF = 14, X_MF = 16, X_AC = 17, X_MC = 18, X_XM = 19,
};

// A fault raised in the middle of an instruction: the instruction is undone
// (nothing it did is kept but what x86 keeps, such as a REP's progress) and
// the exception is delivered.
struct Fault {
    uint8_t vec;
    bool hasErr;
    uint32_t err;
};
[[noreturn]] inline void fault(uint8_t vec) { throw Fault{vec, false, 0}; }
[[noreturn]] inline void faultE(uint8_t vec, uint32_t err) { throw Fault{vec, true, err}; }

// RFLAGS bits.
enum : uint64_t {
    F_CF = 1, F_PF = 4, F_AF = 0x10, F_ZF = 0x40, F_SF = 0x80, F_TF = 0x100, F_IF = 0x200, F_DF = 0x400,
    F_OF = 0x800, F_IOPL = 0x3000, F_NT = 0x4000, F_RF = 0x10000, F_VM = 0x20000, F_AC = 0x40000,
    F_VIF = 0x80000, F_VIP = 0x100000, F_ID = 0x200000,
    F_ARITH = F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF,
};

// CR0, CR4 and EFER bits.
enum : uint64_t {
    CR0_PE = 1, CR0_MP = 2, CR0_EM = 4, CR0_TS = 8, CR0_ET = 0x10, CR0_NE = 0x20, CR0_WP = 1u << 16,
    CR0_AM = 1u << 18, CR0_NW = 1u << 29, CR0_CD = 1u << 30, CR0_PG = 1u << 31,
    CR4_VME = 1, CR4_PVI = 2, CR4_TSD = 4, CR4_DE = 8, CR4_PSE = 0x10, CR4_PAE = 0x20, CR4_MCE = 0x40,
    CR4_PGE = 0x80, CR4_PCE = 0x100, CR4_OSFXSR = 0x200, CR4_OSXMMEXCPT = 0x400, CR4_UMIP = 0x800,
    CR4_FSGSBASE = 0x10000, CR4_PCIDE = 0x20000, CR4_OSXSAVE = 0x40000, CR4_SMEP = 0x100000, CR4_SMAP = 0x200000,
    EFER_SCE = 1, EFER_LME = 0x100, EFER_LMA = 0x400, EFER_NXE = 0x800,
};

// Segment registers, in the order of their encoding.
enum : unsigned { ES = 0, CS = 1, SS = 2, DS = 3, FS = 4, GS = 5, SEG_NONE = 7 };

// A segment register with its hidden part. attr is in the layout of the
// descriptor's bits 40..55: type 3:0, S 4, DPL 6:5, P 7, AVL 12, L 13,
// D/B 14, G 15.
struct Seg {
    uint16_t sel = 0;
    uint64_t base = 0;
    uint32_t limit = 0xffff;
    uint16_t attr = 0x93;  // present, read/write data, accessed
    unsigned dpl() const { return attr >> 5 & 3; }
    bool L() const { return attr >> 13 & 1; }
    bool D() const { return attr >> 14 & 1; }
};

// An x87 register: an 80-bit extended real (64-bit significand with its
// explicit integer bit, 15-bit exponent and sign).
// One instruction of the decoded-instruction cache (x86fast.inc).
struct FastIns {
    uint64_t lin = ~0ull;           // its linear address
    uint64_t b0 = 0, b1 = 0, m0 = 0, m1 = 0;  // its bytes, and which of them count
    int64_t imm = 0;
    int32_t disp = 0;
    uint8_t kind = 0, len = 0, n = 0, op = 0, sub = 0, reg = 0, rm = 0, base = 0, index = 0, scale = 0, seg = 0, rex = 0, src = 0;
    bool mem = false;
};

struct F80 {
    uint64_t m = 0;
    uint16_t se = 0;  // sign << 15 | exponent
};

// The local APIC of one processor (xAPIC registers in memory and the x2APIC
// ones as MSRs). Its interrupt request register is written by other
// processors and the I/O APIC: those writes happen under the machine's
// lock and set `pending` for the processor to see.
struct Lapic {
    uint32_t id = 0;
    uint32_t tpr = 0, ldr = 0, dfr = 0xffffffff, svr = 0xff, esr = 0;
    uint32_t icrLo = 0, icrHi = 0;
    uint32_t lvt[7] = {0x10000, 0x10000, 0x10000, 0x10000, 0x10000, 0x10000, 0x10000};  // CMCI timer thermal perf LINT0 LINT1 error
    uint32_t initCount = 0, divide = 0;
    uint64_t timerStart = 0;  // cycle when the count was written
    uint64_t timerFire = UINT64_MAX;  // cycle of the next timer interrupt
    uint64_t tscDeadline = 0;
    uint32_t irr[8] = {}, isr[8] = {}, tmr[8] = {};
    bool x2 = false;
    enum { L_CMCI, L_TIMER, L_THERMAL, L_PERF, L_LINT0, L_LINT1, L_ERROR };
    static int highest(const uint32_t* v) {
        for (int i = 7; i >= 0; i--)
            if (v[i]) return i * 32 + 31 - __builtin_clz(v[i]);
        return -1;
    }
    int ppr() const {
        int i = highest(isr);
        unsigned isrv = i < 0 ? 0 : (unsigned)i;
        return (int)((tpr & 0xf0) >= (isrv & 0xf0) ? tpr & 0xff : isrv & 0xf0);
    }
    // The vector to take, or -1.
    int deliverable() const {
        if (!(svr & 0x100)) return -1;
        int v = highest(irr);
        if (v < 0) return -1;
        return (v & 0xf0) > (ppr() & 0xf0) ? v : -1;
    }
    static void setBit(uint32_t* a, unsigned v) { a[v >> 5] |= 1u << (v & 31); }
    static void clrBit(uint32_t* a, unsigned v) { a[v >> 5] &= ~(1u << (v & 31)); }
    static bool bit(const uint32_t* a, unsigned v) { return a[v >> 5] >> (v & 31) & 1; }
};

struct Cpu {
    unsigned id = 0;
    uint64_t r[16] = {};
    uint64_t rip = 0xfff0;
    uint64_t fl = 2;
    Seg sg[6];
    Seg ldtr, tr;
    uint64_t gdtBase = 0, idtBase = 0;
    uint16_t gdtLim = 0xffff, idtLim = 0x3ff;
    uint64_t cr0 = CR0_ET | CR0_CD | CR0_NW, cr2 = 0, cr3 = 0, cr4 = 0, efer = 0, xcr0 = 1;
    uint64_t dr[8] = {0, 0, 0, 0, 0xffff0ff0, 0x400, 0xffff0ff0, 0x400};
    unsigned cpl = 0;

    // MSRs
    uint64_t star = 0, lstar = 0, cstar = 0, fmask = 0, kgsBase = 0, tscAux = 0;
    uint64_t amdPerf[8] = {};  // AMD legacy PERF_CTL0-3 and PERF_CTR0-3: kept, never counting
    uint64_t pat = 0x0007040600070406ull, apicBase = 0xfee00900;
    uint64_t sysenterCs = 0, sysenterEsp = 0, sysenterEip = 0, miscEnable = 1;
    int64_t tscOffset = 0;
    std::map<uint32_t, uint64_t> msrs;  // the rest: stored, no effect

    // SSE / AVX: 16 registers of 256 bits; x87 / MMX.
    alignas(32) uint8_t xmm[18][32] = {};  // 16, 17: scratch for the VEX forms (x86avx.inc)
    uint32_t mxcsr = 0x1f80;
    F80 st[8];
    uint16_t fcw = 0x37f, fsw = 0, fop = 0;
    uint8_t ftw = 0;  // abridged: 1 = valid
    uint64_t fip = 0, fdp = 0;

    // run state
    bool halted = false;
    bool waitSipi = false;  // after INIT, until a start-up IPI
    bool intShadow = false; // after STI or MOV SS / POP SS
    bool nmiPending = false, nmiBlocked = false, initPending = false;
    int sipiVector = -1;
    std::atomic<bool> pending{false};  // something arrived at the local APIC
    uint64_t cycle = 0, insns = 0;
    Lapic apic;
    unsigned faultDepth = 0;

    // The translation cache: page number of a linear address (with bit 0:
    // user access) to the host page, for RAM only.
    static constexpr unsigned FAST_N = 1024;
    struct Fast {
        uint64_t key = ~0ull;
        uint8_t* host = nullptr;
    };
    Fast fastR[FAST_N], fastW[FAST_N], fastX[FAST_N];
    // The page the last instruction came from (linear page | user bit), kept
    // between instructions; cleared with the translation cache.
    const uint8_t* codeHost = nullptr;
    uint64_t codeKey = ~0ull;
    static constexpr unsigned FASTINS_N = 4096;
    FastIns fastIns[FASTINS_N];
    // The translator (x86jit.inc): its buffer and blocks, and what a block
    // leaves for the run loop: a fault to deliver (at the instruction's
    // address), or a request to stop after the instruction (a store that
    // went the slow way or into the code page). jitFl: the flags of the
    // last ALU instruction, not yet merged into fl.
    std::unique_ptr<XJit> jit;
    uint64_t jitFl = 0, jitFaultLin = 0, jitInsns = 0;
    Fault jitFault{};
    uint8_t jitFaulted = 0, jitStop = 0;
    // Chaining: instructions run by the blocks before this one in one entry,
    // the most there may be, and the exit to link to the next block run
    // (its epoch field; jitLinkTo, jitLinkUser: where it goes, at which
    // privilege). jitEpoch changes with every TLB flush, so links made
    // under another mapping are not taken.
    uint64_t jitDone = 0, jitBudget = 0, jitLinkTo = 0;
    uint8_t* jitLink = nullptr;
    uint32_t jitEpoch = 0;
    uint8_t jitLinkUser = 0;
    void flushTlb() {
        codeKey = ~0ull;
        jitEpoch++;
        for (auto& f : fastR) f.key = ~0ull;
        for (auto& f : fastW) f.key = ~0ull;
        for (auto& f : fastX) f.key = ~0ull;
    }
    void flushPage(uint64_t lin) {
        codeKey = ~0ull;
        jitEpoch++;
        for (unsigned u = 0; u < 2; u++) {
            uint64_t k = (lin >> 12) << 1 | u;
            unsigned i = (unsigned)(lin >> 12) & (FAST_N - 1);
            if (fastR[i].key == k) fastR[i].key = ~0ull;
            if (fastW[i].key == k) fastW[i].key = ~0ull;
            if (fastX[i].key == k) fastX[i].key = ~0ull;
        }
    }

    bool lma() const { return efer & EFER_LMA; }
    bool long64() const { return lma() && sg[CS].L(); }
    bool pm() const { return cr0 & CR0_PE; }
    bool v86() const { return fl & F_VM; }
};

}  // namespace x86
}  // namespace vp
