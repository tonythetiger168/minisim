// a32timing.hpp - the AArch32 front end of the cycle model (-cpumodel a7,
// and 32-bit code on a53 / a35): what an A32 or T32 instruction is to the
// in-order engine of xj_e2.hpp - its kind, the registers it reads and
// writes, its result latency, its data address, what its control transfer
// is. Written from the encodings of DDI 0487 part F (the AArch32 instruction
// sets); the latencies come from the model's settings (a64timing.hpp).
#pragma once

#include <cstdint>

#include "xj_e2.hpp"

namespace vp {
namespace a32t {

using Dec = XjE2::Dec;
constexpr int NZCV = 65;

// r0..r14 are 1..15; the PC is no register here
inline int8_t R(unsigned r) { return (int8_t)(r < 15 ? (int)r + 1 : -1); }
// the VFP / Advanced SIMD registers by D register (an S register is in D n/2)
inline int8_t D(unsigned d) { return (int8_t)(32 + (d & 31)); }

inline bool cond(unsigned cc, uint32_t nzcv) {
    const bool n = nzcv >> 31 & 1, z = nzcv >> 30 & 1, c = nzcv >> 29 & 1, v = nzcv >> 28 & 1;
    bool r;
    switch (cc >> 1) {
        case 0: r = z; break;
        case 1: r = c; break;
        case 2: r = n; break;
        case 3: r = v; break;
        case 4: r = c && !z; break;
        case 5: r = n == v; break;
        case 6: r = n == v && !z; break;
        default: return true;
    }
    return (cc & 1) ? !r : r;
}

struct State {
    const uint64_t* x;   // r0..r14
    uint32_t pc, nzcv;
    uint8_t itState;     // ITSTATE (firstcond:mask) for T32
};

// The data processing of A32 and T32 (rd written unless a compare; flags
// written when s): one ALU operation, or a control transfer when it writes
// the PC.
inline void alu(Dec& d, int rd, int rn, int rm, int rs, bool s, bool compare) {
    d.k = XjE2::K_ALU;
    d.rs[0] = (int8_t)(rn >= 0 ? R(rn) : -1);
    d.rs[1] = (int8_t)(rm >= 0 ? R(rm) : -1);
    d.rs[2] = (int8_t)(rs >= 0 ? R(rs) : -1);
    if (!compare) d.rd = rd >= 0 ? R(rd) : -1;
    if (s || compare) { if (compare) d.rd = NZCV; else d.rdx[0] = NZCV; }
}
// a load (or store) of registers; the first register as rd, the last too
inline void mem(Dec& d, bool load, int base, int rt, int rt2, uint64_t va, uint64_t& out, bool& vaSet) {
    d.k = load ? XjE2::K_LOAD : XjE2::K_STORE;
    d.st = !load;
    d.rs[0] = base >= 0 ? R(base) : -1;
    if (load) {
        d.rd = rt >= 0 ? R(rt) : -1;
        if (rt2 >= 0 && rt2 != rt) { d.rdx[0] = R(rt2); d.rdxSame[0] = true; }
    } else {
        d.rs[1] = rt >= 0 ? R(rt) : -1;
        d.rs[2] = rt2 >= 0 ? R(rt2) : -1;
    }
    out = va;
    vaSet = true;
}
inline void jump(Dec& d, int rn, bool call, bool ret) {
    d.k = XjE2::K_JALR;
    d.rs[0] = rn >= 0 ? R(rn) : -1;
    if (call) { d.rd = R(14); d.call = true; }
    d.ret = ret;
}
// a coprocessor or system register move, a barrier, an exception
inline void sys(Dec& d, XjE2::Kind k, bool refetch = false) { d.k = k; d.refetch = refetch; }

// VFP / Advanced SIMD data processing
inline void fp(Dec& d, const XjE2Config& cf, unsigned lat, int rd, int rn, int rm, int ra = -1) {
    d.k = XjE2::K_FPU;
    d.lat = (uint8_t)lat;
    d.rd = rd >= 0 ? D(rd) : -1;
    d.rs[0] = rn >= 0 ? D(rn) : -1;
    d.rs[1] = rm >= 0 ? D(rm) : -1;
    d.rs[2] = ra >= 0 ? D(ra) : -1;
    (void)cf;
}

// VFP (cp10 / cp11, A32 cond field or T32 0xEE.. / 0xEC..): the layout of
// both from bit 27 down (T32 as A32 with cond 1110)
inline void vfp(Dec& d, uint32_t i, const State& s, const XjE2Config& cf, uint64_t& va, bool& vaSet) {
    const bool dbl = i >> 8 & 1;
    const unsigned D_ = (i >> 22) & 1, N = (i >> 7) & 1, M = (i >> 5) & 1;
    const unsigned vd = (i >> 12) & 15, vn = (i >> 16) & 15, vm = i & 15;
    const unsigned dd = dbl ? (D_ << 4 | vd) : (vd << 1 | D_) >> 1, dn = dbl ? (N << 4 | vn) : (vn << 1 | N) >> 1,
                   dm = dbl ? (M << 4 | vm) : (vm << 1 | M) >> 1;
    if ((i & 0x0e000000) == 0x0c000000) {  // VLDR, VSTR, VLDM, VSTM, VPUSH, VPOP, VMOV 2 core
        const unsigned rn = (i >> 16) & 15;
        if ((i & 0x0fe00000) == 0x0c400000) {  // VMOV between two core registers and D / two S
            const bool l = i >> 20 & 1;
            d.k = XjE2::K_FPU; d.lat = (uint8_t)cf.fmiscLat;
            if (l) { d.rd = R((i >> 12) & 15); d.rdx[0] = R(rn); d.rdxSame[0] = true; d.rs[0] = D(dm); }
            else { d.rd = D(dm); d.rs[0] = R((i >> 12) & 15); d.rs[1] = R(rn); }
            return;
        }
        const bool l = i >> 20 & 1, u = i >> 23 & 1, p = i >> 24 & 1;
        const uint32_t base = rn == 15 ? (s.pc + 8) & ~3u : (uint32_t)s.x[rn];
        const uint32_t off = (i & 0xff) * 4;
        const uint32_t a = (p && !(i >> 21 & 1)) ? (u ? base + off : base - off) : (u ? base : base - off);
        d.k = l ? XjE2::K_LOAD : XjE2::K_STORE;
        d.st = !l;
        d.rs[0] = R(rn);
        if (l) d.rd = D(dd); else d.rs[1] = D(dd);
        if (i >> 21 & 1) d.rdx[1] = R(rn);  // write-back
        va = a;
        vaSet = true;
        return;
    }
    if (i & 0x10) {  // VMOV core <-> S / scalar, VMRS, VMSR, VDUP
        const bool l = i >> 20 & 1;
        const unsigned rt = (i >> 12) & 15;
        d.k = XjE2::K_FPU; d.lat = (uint8_t)cf.fmiscLat;
        if ((i & 0x0fe00f10) == 0x0ee00a10 || (i & 0x0fe00f10) == 0x0ef00a10) {  // VMSR, VMRS
            if (l) { if (rt == 15) d.rd = NZCV; else d.rd = R(rt); } else d.rs[0] = R(rt);
            return;
        }
        if (l) { d.rd = R(rt); d.rs[0] = D(dn); } else { d.rd = D(dn); d.rs[0] = R(rt); d.rs[1] = D(dn); }
        return;
    }
    const unsigned opc1 = ((i >> 20) & 0xb), opc2 = (i >> 16) & 15, op = (i >> 6) & 1;
    if (opc1 == 0xb) {  // the "other" data processing: VMOV imm/reg, VABS, VNEG, VSQRT, VCVT, VCMP
        if (opc2 == 1 && (i >> 7 & 1)) { d.k = XjE2::K_FDIV; d.lat = (uint8_t)(dbl ? cf.fsqrtD : cf.fsqrtS); d.rd = D(dd); d.rs[0] = D(dm); return; }
        if (opc2 == 4 || opc2 == 5) { fp(d, cf, 1, -1, dd, opc2 == 4 ? (int)dm : -1); d.rd = NZCV; d.k = XjE2::K_FPU; return; }  // VCMP: FPSCR flags
        if (opc2 <= 1 || !(i >> 6 & 1)) { fp(d, cf, cf.fmiscLat, (int)dd, -1, (int)dm); return; }
        fp(d, cf, cf.fpLat, (int)dd, -1, (int)dm);  // the conversions
        return;
    }
    if (opc1 == 0x8) {  // VDIV
        d.k = XjE2::K_FDIV; d.lat = (uint8_t)(dbl ? cf.fdivD : cf.fdivS);
        d.rd = D(dd); d.rs[0] = D(dn); d.rs[1] = D(dm);
        return;
    }
    (void)op;
    if (opc1 == 0x0 || opc1 == 0x1 || opc1 == 0xa) {  // VMLA, VMLS, VNMLA..., VFMA, VFMS, VFNMA, VFNMS: read Dd
        fp(d, cf, cf.fmaLat ? cf.fmaLat : cf.fpLat, (int)dd, (int)dn, (int)dm, (int)dd);
        return;
    }
    fp(d, cf, cf.fpLat, (int)dd, (int)dn, (int)dm);  // VMUL, VNMUL, VADD, VSUB
}

// Advanced SIMD data processing (A32 1111 001U ...): vector arithmetic at
// the FP latency, multiplies and accumulates at the multiply-accumulate one;
// a Q-form takes two passes on a 64-bit datapath
inline void neon(Dec& d, uint32_t i, const XjE2Config& cf) {
    const unsigned D_ = (i >> 22) & 1, N = (i >> 7) & 1, M = (i >> 5) & 1;
    const unsigned dd = D_ << 4 | ((i >> 12) & 15), dn = N << 4 | ((i >> 16) & 15), dm = M << 4 | (i & 15);
    const bool q = i >> 6 & 1;
    unsigned lat = cf.fpLat;
    int ra = -1;
    if (!(i >> 23 & 1)) {  // three registers of the same length
        const unsigned a = (i >> 8) & 15;
        const bool b4 = i >> 4 & 1, u = i >> 24 & 1;
        const unsigned mac = cf.fmaLat ? cf.fmaLat : cf.fpLat;
        if (a == 9) { lat = mac; if (!b4) ra = (int)dd; }               // VMLA, VMLS, VMUL (integer)
        else if (a == 12 && b4 && !u) { lat = mac; ra = (int)dd; }      // VFMA, VFMS
        else if (a == 13 && b4) { lat = mac; if (!u) ra = (int)dd; }    // VMLA, VMLS, VMUL (float)
        else if (a == 1 && b4) lat = cf.fmiscLat;                       // VAND, VBIC, VORR, VORN, VEOR, VBSL ...
    }
    if (cf.qTwice && q) lat++;
    fp(d, cf, lat, (int)dd, (int)dn, (int)dm, ra);
}

// What the A32 instruction i at s.pc is.
inline Dec classifyA32(uint32_t i, const State& s, const XjE2Config& cf, uint64_t& va, bool& vaSet) {
    Dec d;
    d.own = true;
    vaSet = false;
    const unsigned cc = i >> 28;
    const unsigned rn = (i >> 16) & 15, rd = (i >> 12) & 15, rs = (i >> 8) & 15, rm = i & 15;
    if (cc == 15) {  // the unconditional space
        if ((i & 0xfe000000) == 0xf2000000) { neon(d, i, cf); return d; }
        if ((i & 0xff100000) == 0xf4000000) {  // Advanced SIMD element / structure loads and stores
            const bool l = i >> 21 & 1;
            const unsigned dd = ((i >> 22) & 1) << 4 | rd;
            d.k = l ? XjE2::K_LOAD : XjE2::K_STORE; d.st = !l;
            d.rs[0] = R(rn);
            if (l) d.rd = D(dd); else d.rs[1] = D(dd);
            if (rm != 15) d.rdx[1] = R(rn);
            va = (uint32_t)s.x[rn]; vaSet = true;
            return d;
        }
        if ((i & 0xffffff00) == 0xf57ff000) { sys(d, (i & 0xf0) == 0x60 ? XjE2::K_SYS : XjE2::K_FENCE, (i & 0xf0) == 0x60); return d; }  // barriers
        if ((i & 0xfe000000) == 0xfa000000) { d.k = XjE2::K_JAL; d.rd = R(14); d.call = true; return d; }  // BLX (immediate)
        if ((i & 0xfe500000) == 0xf8100000) { sys(d, XjE2::K_XRET, true); return d; }   // RFE
        if ((i & 0xfff10020) == 0xf1000000 || (i & 0xfe500000) == 0xf8400000) { sys(d, XjE2::K_SYS, true); return d; }  // CPS, SRS
        if ((i & 0xff000e10) == 0xfe000a00) { vfp(d, i, s, cf, va, vaSet); return d; }  // VSEL, VMAXNM, VRINT{A,N,P,M}, VCVT{A,N,P,M}
        return d;  // PLD, PLI: one cycle
    }
    if (!cond(cc, s.nzcv)) {  // fails its condition: an ALU slot that reads the flags
        d.rs[0] = NZCV;
        if ((i & 0x0e000000) == 0x0a000000) { d.k = XjE2::K_BR; }  // a conditional branch not taken
        return d;
    }
    const unsigned op = (i >> 25) & 7;
    const bool cnd = cc != 14;
    auto addNz = [&](Dec& x) { if (cnd) { for (auto& r : x.rs) if (r < 0) { r = NZCV; break; } } };
    switch (op) {
        case 0: case 1: {
            if (op == 0 && (i & 0x90) == 0x90 && (i & 0x60) == 0) {  // multiplies, SWP, exclusives
                if ((i & 0x0f000000) == 0x01000000) {  // LDREX, STREX, LDA, STL ...
                    const bool l = i >> 20 & 1;
                    mem(d, l, (int)rn, l ? (int)rd : (int)rm, -1, (uint32_t)s.x[rn], va, vaSet);
                    if (!l) d.rdx[0] = R(rd);  // the status
                    break;
                }
                d.k = XjE2::K_MUL;
                const bool lng = i >> 23 & 1, acc = i >> 21 & 1;
                d.lat = (uint8_t)(cf.mulLat + (lng ? 1 : 0));
                d.rs[0] = R(rm); d.rs[1] = R(rs);
                if (lng) { d.rd = R(rd); d.rdx[0] = R(rn); d.rdxSame[0] = true; if (acc) { d.rs[2] = R(rd); d.rs[3] = R(rn); } }
                else { d.rd = R(rn); if (acc || (i >> 22 & 1)) d.rs[2] = R(rd); }
                if (i >> 20 & 1) d.rdx[1] = NZCV;
                break;
            }
            if (op == 0 && (i & 0x90) == 0x90) {  // extra loads and stores: LDRH, STRH, LDRSB, LDRSH, LDRD, STRD
                const bool p = i >> 24 & 1, u = i >> 23 & 1, imm = i >> 22 & 1, w = i >> 21 & 1;
                bool l = i >> 20 & 1;
                const unsigned op2 = (i >> 5) & 3;
                const uint32_t off = imm ? ((i >> 4) & 0xf0) | (i & 15) : (uint32_t)s.x[rm];
                const uint32_t base = rn == 15 ? s.pc + 8 : (uint32_t)s.x[rn];
                const uint32_t a = p ? (u ? base + off : base - off) : base;
                const bool dual = !l && op2 >= 2;
                if (dual) l = op2 == 2;  // LDRD (op2 2), STRD (3)
                mem(d, l, (int)rn, (int)rd, dual ? (int)rd + 1 : -1, a, va, vaSet);
                if (!imm && !l) d.rs[3] = R(rm);
                if (!p || w) d.rdx[1] = R(rn);
                break;
            }
            if (op == 0 && (i & 0x01900000) == 0x01000000) {  // miscellaneous (op 10xx0)
                const unsigned op2 = (i >> 4) & 7;
                if (op2 == 1 && ((i >> 21) & 3) == 1) { jump(d, (int)rm, false, rm == 14); addNz(d); break; }  // BX
                if (op2 == 3 && ((i >> 21) & 3) == 1) { jump(d, (int)rm, true, false); addNz(d); break; }      // BLX (register)
                if (op2 == 1 && ((i >> 21) & 3) == 3) { alu(d, (int)rd, -1, (int)rm, -1, false, false); break; }  // CLZ
                if (op2 == 0) {  // MRS, MSR
                    if (i >> 21 & 1) { sys(d, XjE2::K_SYS, (i >> 16 & 3) != 0 || (i >> 22 & 1)); d.rs[0] = R(rm); if ((i >> 19) & 1) d.rd = NZCV; }
                    else { d.k = XjE2::K_CSR; d.rd = R(rd); d.rs[0] = NZCV; }
                    break;
                }
                if (op2 == 7) { sys(d, XjE2::K_SYS, true); break; }  // BKPT, HVC, SMC
                if ((i & 0x90) == 0x80) { d.k = XjE2::K_MUL; d.lat = (uint8_t)cf.mulLat; d.rd = R(rn); d.rs[0] = R(rm); d.rs[1] = R(rs); d.rs[2] = R(rd); break; }  // halfword multiplies
                alu(d, (int)rd, (int)rn, (int)rm, -1, false, false);  // CRC32, QADD ...
                break;
            }
            if (op == 1 && (i & 0x01b00000) == 0x01200000) { sys(d, XjE2::K_SYS, (i >> 16 & 15) != 0); break; }  // MSR (immediate), hints
            if (op == 1 && (i & 0x01b00000) == 0x01000000) { alu(d, (int)rd, (i >> 22 & 1) ? (int)rd : -1, -1, -1, false, false); break; }  // MOVW, MOVT
            // data processing
            const unsigned opc = (i >> 21) & 15;
            const bool s_ = i >> 20 & 1, compare = opc >= 8 && opc <= 11;
            const bool regShift = op == 0 && (i >> 4 & 1);
            const int src2 = op == 0 ? (int)rm : -1;
            alu(d, (int)rd, (opc == 13 || opc == 15) ? -1 : (int)rn, src2, regShift ? (int)rs : -1, s_, compare);
            if (opc == 5 || opc == 6 || opc == 7 || (op == 0 && !regShift && ((i >> 5) & 3) == 3 && ((i >> 7) & 31) == 0)) {  // ADC, SBC, RSC, RRX read C
                for (auto& r : d.rs) if (r < 0) { r = NZCV; break; }
            }
            if (rd == 15 && !compare) {  // a write to the PC
                if (s_) { sys(d, XjE2::K_XRET, true); break; }  // SUBS PC, LR: an exception return
                jump(d, (opc == 13 && src2 >= 0) ? src2 : (int)rn, false, opc == 13 && rm == 14);
            }
            break;
        }
        case 2: case 3: {
            if (op == 3 && (i & 0x10)) {  // media
                if ((i & 0x0ff000f0) == 0x07100010 || (i & 0x0ff000f0) == 0x07300010) {  // SDIV, UDIV
                    d.k = XjE2::K_DIV; d.lat = (uint8_t)cf.divwLat; d.rd = R(rn); d.rs[0] = R(rm); d.rs[1] = R(rs);
                    break;
                }
                if ((i & 0x0f800010) == 0x07000010) {  // signed multiplies (SMUAD, SMLAD, SMMUL ...)
                    d.k = XjE2::K_MUL; d.lat = (uint8_t)cf.mulLat; d.rd = R(rn); d.rs[0] = R(rm); d.rs[1] = R(rs); if (rd != 15) d.rs[2] = R(rd);
                    break;
                }
                alu(d, (int)rd, (int)rn, (int)rm, -1, false, false);
                if ((i & 0x0fe00070) == 0x07c00010) d.rs[1] = R(rd);  // BFI reads rd
                break;
            }
            // LDR, STR, LDRB, STRB
            const bool p = i >> 24 & 1, u = i >> 23 & 1, w = i >> 21 & 1, l = i >> 20 & 1;
            uint32_t off;
            if (op == 2) off = i & 0xfff;
            else {
                const unsigned sh = (i >> 7) & 31, t = (i >> 5) & 3;
                const uint32_t v = (uint32_t)s.x[rm];
                off = t == 0 ? v << sh : t == 1 ? (sh ? v >> sh : 0) : t == 2 ? (uint32_t)((int32_t)v >> (sh ? sh : 31)) : (sh ? (v >> sh | v << (32 - sh)) : v >> 1);
            }
            const uint32_t base = rn == 15 ? s.pc + 8 : (uint32_t)s.x[rn];
            const uint32_t a = p ? (u ? base + off : base - off) : base;
            mem(d, l, (int)rn, (int)rd, -1, a, va, vaSet);
            if (op == 3) d.rs[l ? 1 : 2] = R(rm);
            if (!p || w) d.rdx[1] = R(rn);
            if (l && rd == 15) { const uint64_t v0 = va; jump(d, (int)rn, false, rn == 13); va = v0; vaSet = true; }  // LDR PC: a return when from the stack
            break;
        }
        case 4: {  // LDM, STM (and the forms with ^)
            const bool p = i >> 24 & 1, u = i >> 23 & 1, l = i >> 20 & 1;
            const uint32_t list = i & 0xffff;
            const unsigned n = (unsigned)__builtin_popcount(list);
            const uint32_t base = (uint32_t)s.x[rn];
            uint32_t a = u ? base : base - 4 * n;
            if (u == p) a += 4;
            int lo = -1, hi = -1;
            for (int r = 0; r < 15; r++) if (list >> r & 1) { if (lo < 0) lo = r; hi = r; }
            if (l && (list >> 15 & 1)) {  // loads the PC
                if (i >> 22 & 1) { sys(d, XjE2::K_XRET, true); break; }  // an exception return
                jump(d, (int)rn, false, rn == 13);
                if (lo >= 0) { d.rdx[0] = R(lo); d.rdxSame[0] = true; }
                va = a; vaSet = true;
                break;
            }
            mem(d, l, (int)rn, lo, hi, a, va, vaSet);
            if (i >> 21 & 1) d.rdx[1] = R(rn);
            break;
        }
        case 5:  // B, BL
            d.k = cnd ? XjE2::K_BR : XjE2::K_JAL;
            if (cnd) d.rs[0] = NZCV;
            if (i >> 24 & 1) { d.rd = R(14); d.call = true; if (cnd) d.k = XjE2::K_JAL; }
            break;
        case 6: case 7: {
            if ((i & 0x0f000000) == 0x0f000000) { sys(d, XjE2::K_SYS, true); break; }  // SVC
            const unsigned cp = (i >> 8) & 15;
            if (cp == 10 || cp == 11) { vfp(d, i, s, cf, va, vaSet); break; }
            if ((i & 0x0f000010) == 0x0e000010) {  // MRC, MCR
                const bool l = i >> 20 & 1;
                d.k = XjE2::K_CSR;
                if (l) d.rd = rd == 15 ? NZCV : R(rd); else d.rs[0] = R(rd);
                if (cp == 15 && !l) {
                    const unsigned crn = rn, crm = rm, opc2 = (i >> 5) & 7;
                    if (crn == 8) { d.k = XjE2::K_SYS; d.tlbFlush = true; d.refetch = true; }                 // TLB maintenance
                    else if (crn == 7 && crm == 5 && opc2 == 4) { d.k = XjE2::K_SYS; d.refetch = true; }     // CP15ISB
                    else if (crn == 7 && crm == 5) { d.k = XjE2::K_SYS; d.icFlush = true; d.refetch = true; } // ICIALLU, BPIALL ...
                    else if (crn == 7 && crm == 10 && (opc2 == 4 || opc2 == 5)) d.k = XjE2::K_FENCE;          // CP15DSB, CP15DMB
                    else if (crn == 1 || crn == 2 || crn == 3 || crn == 13) { d.k = XjE2::K_SYS; d.refetch = true; }  // the translation regime
                }
                break;
            }
            if ((i & 0x0fe00000) == 0x0c400000) {  // MCRR, MRRC
                const bool l = i >> 20 & 1;
                d.k = XjE2::K_CSR;
                if (l) { d.rd = R(rd); d.rdx[0] = R(rn); d.rdxSame[0] = true; } else { d.rs[0] = R(rd); d.rs[1] = R(rn); }
                if (!l && rm == 2) { d.k = XjE2::K_SYS; d.refetch = true; }  // TTBR0 / TTBR1
                break;
            }
            break;
        }
    }
    if (cnd && d.k != XjE2::K_BR) addNz(d);
    return d;
}

// What the T32 instruction i (16-bit: the halfword; 32-bit: hw1 << 16 | hw2)
// at s.pc is.
inline Dec classifyT32(uint32_t i, bool wide, const State& s, const XjE2Config& cf, uint64_t& va, bool& vaSet) {
    Dec d;
    d.own = true;
    vaSet = false;
    const bool inIt = (s.itState & 15) != 0;
    if (inIt && !cond(s.itState >> 4, s.nzcv)) { d.rs[0] = NZCV; return d; }  // fails its IT condition
    const bool flags = !inIt;  // the 16-bit data processing sets the flags outside an IT block
    if (!wide) {
        const unsigned h = i;
        const unsigned lo3 = h & 7, mid3 = (h >> 3) & 7;
        if (h < 0x1800) { alu(d, (int)lo3, -1, (int)mid3, -1, flags, false); if (((h >> 11) & 3) != 0 || ((h >> 6) & 31)) {} return d; }  // shifts (immediate), MOVS
        if (h < 0x2000) { alu(d, (int)lo3, (int)mid3, (h >> 10 & 1) ? -1 : (int)((h >> 6) & 7), -1, flags, false); return d; }  // ADD, SUB (3 registers / imm3)
        if (h < 0x4000) {  // MOV, CMP, ADD, SUB (imm8)
            const unsigned opc = (h >> 11) & 3, rdn = (h >> 8) & 7;
            alu(d, (int)rdn, opc == 0 ? -1 : (int)rdn, -1, -1, flags, opc == 1);
            return d;
        }
        if (h < 0x4400) {  // data processing (register)
            const unsigned opc = (h >> 6) & 15;
            if (opc == 13) { d.k = XjE2::K_MUL; d.lat = (uint8_t)cf.mulLat; d.rd = R(lo3); d.rs[0] = R(lo3); d.rs[1] = R(mid3); if (flags) d.rdx[0] = NZCV; return d; }  // MULS
            const bool cmp = opc == 8 || opc == 10 || opc == 11;
            alu(d, (int)lo3, opc == 9 ? -1 : (int)lo3, (int)mid3, -1, flags, cmp);
            if (opc == 5 || opc == 6) for (auto& r : d.rs) if (r < 0) { r = NZCV; break; }  // ADC, SBC
            return d;
        }
        if (h < 0x4800) {  // special data processing, BX, BLX
            const unsigned rdn = (h & 7) | ((h >> 4) & 8), rm = (h >> 3) & 15, opc = (h >> 8) & 3;
            if (opc == 3) { jump(d, (int)rm, h >> 7 & 1, rm == 14 && !(h >> 7 & 1)); return d; }  // BX, BLX
            if (rdn == 15 && opc != 1) { jump(d, (int)rm, false, opc == 2 && rm == 14); return d; }  // MOV PC / ADD PC
            alu(d, (int)rdn, opc == 0 ? (int)rdn : opc == 1 ? (int)rdn : -1, (int)rm, -1, false, opc == 1);
            return d;
        }
        if (h < 0x5000) { mem(d, true, -1, (int)((h >> 8) & 7), -1, ((s.pc + 4) & ~3u) + (h & 0xff) * 4, va, vaSet); return d; }  // LDR (literal)
        if (h < 0x6000) {  // loads and stores (register offset)
            const unsigned opb = (h >> 9) & 7, rm = (h >> 6) & 7;
            const bool l = opb >= 3;
            mem(d, l, (int)mid3, (int)lo3, -1, (uint32_t)s.x[mid3] + (uint32_t)s.x[rm], va, vaSet);
            d.rs[l ? 1 : 2] = R(rm);
            return d;
        }
        if (h < 0x9000) {  // loads and stores (immediate): word, byte, halfword
            const unsigned sc = h < 0x7000 ? 4 : h < 0x8000 ? 1 : 2;
            mem(d, h >> 11 & 1, (int)mid3, (int)lo3, -1, (uint32_t)s.x[mid3] + ((h >> 6) & 31) * sc, va, vaSet);
            return d;
        }
        if (h < 0xa000) { mem(d, h >> 11 & 1, 13, (int)((h >> 8) & 7), -1, (uint32_t)s.x[13] + (h & 0xff) * 4, va, vaSet); return d; }  // SP-relative
        if (h < 0xb000) { alu(d, (int)((h >> 8) & 7), (h >> 11 & 1) ? 13 : -1, -1, -1, false, false); return d; }  // ADR, ADD (SP plus immediate)
        if (h < 0xc000) {  // miscellaneous
            if ((h & 0xff00) == 0xb000) { alu(d, 13, 13, -1, -1, false, false); return d; }                 // ADD, SUB SP
            if ((h & 0xf500) == 0xb100) { d.k = XjE2::K_BR; d.rs[0] = R(lo3); return d; }                   // CBZ, CBNZ
            if ((h & 0xfe00) == 0xb400 || (h & 0xfe00) == 0xbc00) {                                       // PUSH, POP
                const bool l = h >> 11 & 1;
                const uint32_t list = (h & 0xff) | ((h >> 8) & 1) << (l ? 15 : 14);
                const unsigned n = (unsigned)__builtin_popcount(list);
                int lo = -1, hi = -1;
                for (int r = 0; r < 15; r++) if (list >> r & 1) { if (lo < 0) lo = r; hi = r; }
                const uint32_t a = l ? (uint32_t)s.x[13] : (uint32_t)s.x[13] - 4 * n;
                if (l && (list >> 15 & 1)) {  // POP {..., PC}: a return
                    jump(d, 13, false, true);
                    if (lo >= 0) { d.rdx[0] = R(lo); d.rdxSame[0] = true; }
                    d.rdx[1] = R(13);
                    va = a; vaSet = true;
                    return d;
                }
                mem(d, l, 13, lo, hi, a, va, vaSet);
                d.rdx[1] = R(13);
                return d;
            }
            if ((h & 0xffe8) == 0xb660) { sys(d, XjE2::K_SYS, true); return d; }                            // CPS
            if ((h & 0xff00) == 0xbe00) { sys(d, XjE2::K_SYS, true); return d; }                            // BKPT
            if ((h & 0xff00) == 0xbf00) return d;                                                           // IT, hints
            alu(d, (int)lo3, -1, (int)mid3, -1, false, false);                                              // extends, REV
            return d;
        }
        if (h < 0xd000) {  // LDM, STM
            const bool l = h >> 11 & 1;
            const unsigned rn = (h >> 8) & 7;
            int lo = -1, hi = -1;
            for (int r = 0; r < 8; r++) if (h >> r & 1) { if (lo < 0) lo = r; hi = r; }
            mem(d, l, (int)rn, lo, hi, (uint32_t)s.x[rn], va, vaSet);
            d.rdx[1] = R(rn);
            return d;
        }
        if (h < 0xe000) {
            if ((h & 0xff00) == 0xdf00 || (h & 0xff00) == 0xde00) { sys(d, XjE2::K_SYS, true); return d; }  // SVC, UDF
            d.k = XjE2::K_BR; d.rs[0] = NZCV;                                                               // B<c>
            return d;
        }
        d.k = XjE2::K_JAL;                                                                                  // B
        return d;
    }
    const unsigned h1 = i >> 16, h2 = i & 0xffff;
    const unsigned rn = h1 & 15, rd = (h2 >> 8) & 15, rt = (h2 >> 12) & 15, rm = h2 & 15;
    const unsigned op1 = (h1 >> 11) & 3, op2 = (h1 >> 4) & 0x7f;
    if (op1 == 2 && (h2 & 0x8000)) {  // branches and miscellaneous control
        const unsigned c1 = (h2 >> 12) & 5;
        if (c1 == 5 || c1 == 4) { d.k = XjE2::K_JAL; d.rd = R(14); d.call = true; return d; }  // BL, BLX
        if (c1 == 1) { d.k = XjE2::K_JAL; return d; }                                          // B (T4)
        if ((op2 & 0x38) != 0x38) { d.k = XjE2::K_BR; d.rs[0] = NZCV; return d; }               // B<c> (T3)
        if (op2 == 0x3b) { sys(d, ((h2 >> 4) & 15) == 6 ? XjE2::K_SYS : XjE2::K_FENCE, ((h2 >> 4) & 15) == 6); return d; }  // barriers
        if (op2 == 0x3a && (h2 & 0x700) == 0) return d;                                        // hints
        if (op2 == 0x3d) { sys(d, XjE2::K_XRET, true); return d; }                             // SUBS PC, LR
        if ((op2 & 0x7e) == 0x3e) { d.k = XjE2::K_CSR; d.rd = R(rd); d.rs[0] = NZCV; return d; }  // MRS
        sys(d, XjE2::K_SYS, true);                                                             // MSR, CPS, SMC, UDF
        if ((op2 & 0x7e) == 0x38) d.rs[0] = R(rn);
        return d;
    }
    if (op1 == 1 && (op2 & 0x64) == 0x00) {  // LDM, STM, SRS, RFE
        const bool l = h1 >> 4 & 1, w = h1 >> 5 & 1;
        const unsigned opm = (h1 >> 7) & 3;
        if (opm == 0 || opm == 3) { sys(d, l ? XjE2::K_XRET : XjE2::K_SYS, true); return d; }
        const uint32_t list = h2;
        const unsigned n = (unsigned)__builtin_popcount(list);
        int lo = -1, hi = -1;
        for (int r = 0; r < 15; r++) if (list >> r & 1) { if (lo < 0) lo = r; hi = r; }
        const uint32_t a = opm == 1 ? (uint32_t)s.x[rn] : (uint32_t)s.x[rn] - 4 * n;
        if (l && (list >> 15 & 1)) {
            jump(d, (int)rn, false, rn == 13);
            if (lo >= 0) { d.rdx[0] = R(lo); d.rdxSame[0] = true; }
            if (w) d.rdx[1] = R(rn);
            va = a; vaSet = true;
            return d;
        }
        mem(d, l, (int)rn, lo, hi, a, va, vaSet);
        if (w) d.rdx[1] = R(rn);
        return d;
    }
    if (op1 == 1 && (op2 & 0x64) == 0x04) {  // load/store dual, exclusive, table branch
        const bool l = h1 >> 4 & 1;
        if ((h1 & 0xfff0) == 0xe8d0 && ((h2 >> 4) & 15) <= 1) { jump(d, (int)rn, false, false); d.rs[1] = R(rm); return d; }  // TBB, TBH
        const bool dual = (h1 >> 8 & 1) || (h1 >> 5 & 1);  // LDRD/STRD (P or W set)
        if (dual) {
            const bool p = h1 >> 8 & 1, u = h1 >> 7 & 1, w = h1 >> 5 & 1;
            const uint32_t base = rn == 15 ? (s.pc + 4) & ~3u : (uint32_t)s.x[rn];
            const uint32_t off = (h2 & 0xff) * 4, a = p ? (u ? base + off : base - off) : base;
            mem(d, l, (int)rn, (int)rt, (int)rd, a, va, vaSet);
            if (w) d.rdx[1] = R(rn);
            return d;
        }
        mem(d, l, (int)rn, (int)rt, -1, (uint32_t)s.x[rn] + ((h1 & 0xfff0) == 0xe840 || (h1 & 0xfff0) == 0xe850 ? (h2 & 0xff) * 4 : 0), va, vaSet);
        if (!l) d.rdx[0] = R((h1 & 0xfff0) == 0xe840 ? rd : rm);  // the status
        return d;
    }
    if (op1 == 1 && (op2 & 0x60) == 0x20) {  // data processing (shifted register)
        const unsigned opc = (h1 >> 5) & 15;
        const bool s_ = h1 >> 4 & 1, compare = rd == 15 && s_ && (opc == 0 || opc == 4 || opc == 8 || opc == 13);
        alu(d, (int)rd, rn == 15 ? -1 : (int)rn, (int)rm, -1, s_, compare);
        if (opc == 10 || opc == 11) for (auto& r : d.rs) if (r < 0) { r = NZCV; break; }  // ADC, SBC
        return d;
    }
    if (op1 == 1 || op1 == 3) {
        if ((h1 & 0xec00) == 0xec00 && ((h1 & 0xef00) == 0xef00)) {  // Advanced SIMD data processing: as A32 1111 001U
            neon(d, (i & 0x00ffffff) | 0xf2000000u | ((h1 >> 12) & 1) << 24, cf);
            return d;
        }
        if ((h1 & 0xff10) == 0xf900) {  // Advanced SIMD element / structure loads and stores
            const bool l = h1 >> 5 & 1;
            const unsigned dd = ((h1 >> 6) & 1) << 4 | rt;
            d.k = l ? XjE2::K_LOAD : XjE2::K_STORE; d.st = !l;
            d.rs[0] = R(rn);
            if (l) d.rd = D(dd); else d.rs[1] = D(dd);
            if (rm != 15) d.rdx[1] = R(rn);
            va = (uint32_t)s.x[rn]; vaSet = true;
            return d;
        }
        if ((h1 & 0xec00) == 0xec00) {  // coprocessor: VFP, CP15 - the A32 layout with cond 1110
            const uint32_t a = (i & 0x0fffffff) | ((h1 >> 12) & 1 ? 0xf0000000u : 0xe0000000u);
            State s2 = s;
            s2.pc = s.pc - 4;  // (A32's PC reads as +8, T32's as +4)
            return classifyA32(a, s2, cf, va, vaSet);
        }
        if ((h1 & 0xfe00) == 0xf800) {  // loads and stores of one register
            const bool l = h1 >> 4 & 1;
            const unsigned sz = (h1 >> 5) & 3;
            (void)sz;
            uint32_t a;
            if (rn == 15) a = ((s.pc + 4) & ~3u) + ((h1 >> 7 & 1) ? (h2 & 0xfff) : -(h2 & 0xfff));  // literal
            else if (h1 >> 7 & 1) a = (uint32_t)s.x[rn] + (h2 & 0xfff);                                 // imm12
            else if ((h2 & 0x800) == 0) a = (uint32_t)s.x[rn] + ((uint32_t)s.x[rm] << ((h2 >> 4) & 3));  // register
            else {                                                                                       // imm8, pre/post/unprivileged
                const bool p = h2 >> 10 & 1, u = h2 >> 9 & 1;
                const uint32_t b = (uint32_t)s.x[rn], o = h2 & 0xff;
                a = p ? (u ? b + o : b - o) : b;
            }
            if (l && rt == 15) { jump(d, (int)rn, false, rn == 13); va = a; vaSet = true; return d; }  // LDR PC
            mem(d, l, rn == 15 ? -1 : (int)rn, (int)rt, -1, a, va, vaSet);
            if (!(h1 >> 7 & 1) && (h2 & 0x800) == 0 && rn != 15) d.rs[l ? 1 : 2] = R(rm);
            if (!(h1 >> 7 & 1) && (h2 & 0x900) == 0x900) d.rdx[1] = R(rn);  // write-back
            return d;
        }
        if ((h1 & 0xff80) == 0xfb00) {  // multiply, multiply-accumulate
            d.k = XjE2::K_MUL; d.lat = (uint8_t)cf.mulLat; d.rd = R(rd); d.rs[0] = R(rn); d.rs[1] = R(rm);
            if (rt != 15) d.rs[2] = R(rt);
            return d;
        }
        if ((h1 & 0xff80) == 0xfb80) {  // long multiply, divide
            if ((h1 & 0xffd0) == 0xfb90 && ((h2 >> 4) & 15) == 15) { d.k = XjE2::K_DIV; d.lat = (uint8_t)cf.divwLat; d.rd = R(rd); d.rs[0] = R(rn); d.rs[1] = R(rm); return d; }  // SDIV, UDIV
            d.k = XjE2::K_MUL; d.lat = (uint8_t)(cf.mulLat + 1);
            d.rd = R(rt); d.rdx[0] = R(rd); d.rdxSame[0] = true; d.rs[0] = R(rn); d.rs[1] = R(rm);
            if ((h1 & 0xfff0) != 0xfb80 && (h1 & 0xfff0) != 0xfba0) { d.rs[2] = R(rt); d.rs[3] = R(rd); }  // the accumulating forms
            return d;
        }
        if ((h1 & 0xff00) == 0xfa00) { alu(d, (int)rd, rn == 15 ? -1 : (int)rn, (int)rm, -1, (h1 >> 4 & 1) && (h1 & 0xff80) == 0xfa00, false); return d; }  // data processing (register)
        return d;
    }
    // op1 2 with h2 bit 15 clear: data processing (modified immediate, plain immediate)
    if (h1 & 0x200) {  // plain binary immediate: ADDW, SUBW, MOVW, MOVT, BFI, SSAT ...
        const unsigned opc = (h1 >> 4) & 31;
        const bool movw = opc == 4, movt = opc == 12;
        alu(d, (int)rd, movw ? -1 : movt ? (int)rd : (rn == 15 ? -1 : (int)rn), -1, -1, false, false);
        if (opc == 0x16 && rn != 15) d.rs[1] = R(rd);  // BFI reads rd
        return d;
    }
    const unsigned opc = (h1 >> 5) & 15;
    const bool s_ = h1 >> 4 & 1, compare = rd == 15 && s_ && (opc == 0 || opc == 4 || opc == 8 || opc == 13);
    alu(d, (int)rd, rn == 15 ? -1 : (int)rn, -1, -1, s_, compare);
    if (opc == 10 || opc == 11) for (auto& r : d.rs) if (r < 0) { r = NZCV; break; }
    return d;
}

}  // namespace a32t
}  // namespace vp
