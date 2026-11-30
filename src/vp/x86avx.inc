// x86avx.inc - the VEX-encoded instructions (SDM vol. 2, 2.3 and the
// instruction pages): AVX and AVX2 on 128- and 256-bit registers, FMA,
// F16C, BMI1 and BMI2.
//
// Most VEX forms are the SSE instruction with a separate first source
// (VEX.vvvv) and, at 256 bits, the same operation on each 128-bit half.
// Those run through the SSE code (x86sse.inc) once per half: ModRM decoding
// (vexLane) points the destination at a scratch register (16) holding that
// half of the first source, and a register second source at a scratch
// register (17) holding its half; a memory one moves 16 bytes along. The
// halves are written to the destination at the end (so a fault leaves it as
// it was) and a 128-bit form clears bits 255:128. Instructions that cross
// the halves, change the element width, or are new with AVX are below.
// Part of class x86::Machine.

struct Y {
    V l[2];
};
Y yr(const Cpu& c, unsigned i) const { Y y; memcpy(&y, c.xmm[i], 32); return y; }
static void yw(Cpu& c, unsigned i, const Y& y, bool L) {
    memcpy(c.xmm[i], &y, L ? 32 : 16);
    if (!L) memset(c.xmm[i] + 16, 0, 16);
}
// The r/m operand: a register (all of it), or n bytes of memory (the rest zero).
Y ysrc(Cpu& c, const Dec& d, unsigned n, bool aligned = false) {
    Y y{};
    if (!d.mem) return yr(c, d.rm);
    const uint64_t lin = linEa(c, d);
    if (aligned && (lin & (n - 1))) faultE(X_GP, 0);
    rdBytes(c, lin, &y, n, user(c));
    return y;
}
template <class T> static T yget(const Y& y, unsigned i) { T v; memcpy(&v, (const uint8_t*)&y + i * sizeof(T), sizeof(T)); return v; }
template <class T> static void yset(Y& y, unsigned i, T v) { memcpy((uint8_t*)&y + i * sizeof(T), &v, sizeof(T)); }

// ModRM decoding of one half run through the SSE code (d.vlane >= 0).
void vexLane(Cpu& c, Dec& d) {
    d.vdst = d.reg;
    d.reg = 16;
    if (d.mem) {
        if (d.vlane && !d.vCnt) d.ea += 16;
    } else if (d.vRm) {
        memcpy(c.xmm[17], c.xmm[d.rm] + (d.vCnt ? 0 : 16 * d.vlane), 16);
        d.rm = 17;
    }
}
void vexLegacy(Cpu& c, Dec& d, uint8_t b) {
    if (d.map == 1) { if (!sse0f(c, d, b)) undefinedOp(c, d); }
    else if (d.map == 2) sse0f38(c, d, b);
    else sse0f3a(c, d, b);
}
// dst = op(vvvv, r/m) on `lanes` halves (1: the 128-bit form). rmX: r/m is
// a vector register (not a general one); cnt: r/m is a shift count.
void vexLanes(Cpu& c, Dec& d, uint8_t b, unsigned lanes, bool rmX = true, bool cnt = false) {
    const Dec s0 = d;
    uint8_t res[2][16];
    for (unsigned k = 0; k < lanes; k++) {
        d = s0;
        d.vlane = (int8_t)k;
        d.vRm = rmX;
        d.vCnt = cnt;
        memcpy(c.xmm[16], c.xmm[s0.vvvv] + 16 * k, 16);
        vexLegacy(c, d, b);
        memcpy(res[k], c.xmm[16], 16);
    }
    d.vlane = -1;
    memcpy(c.xmm[d.vdst], res[0], 16);
    if (lanes == 2) memcpy(c.xmm[d.vdst] + 16, res[1], 16);
    else memset(c.xmm[d.vdst] + 16, 0, 16);
}
// The SSE instruction as it is (operands in reg and r/m); zero: then clear
// bits 255:128 of the vector register in reg.
void vexDirect(Cpu& c, Dec& d, uint8_t b, bool zero) {
    vexLegacy(c, d, b);
    if (zero) memset(c.xmm[d.reg] + 16, 0, 16);
}
void vexL0(Cpu& c, const Dec& d) { if (d.vl) undefinedOp(c, d); }
void vexInt256(Cpu& c, const Dec& d) { if (d.vl && !feat.avx2) undefinedOp(c, d); }

// ----------------------------------------------------------- the prefix
void vexPrefix(Cpu& c, Dec& d, uint8_t b0) {
    if (d.rex || d.p66 || d.rep || d.lock) undefinedOp(c, d);
    const uint8_t b1 = fb(c, d);
    unsigned R, X = 0, B = 0, W = 0, map = 1, v, L, pp;
    if (b0 == 0xc5) {
        R = !(b1 >> 7);
        v = (~b1 >> 3) & 15;
        L = b1 >> 2 & 1;
        pp = b1 & 3;
    } else {
        R = !(b1 >> 7);
        X = !(b1 >> 6 & 1);
        B = !(b1 >> 5 & 1);
        map = b1 & 31;
        const uint8_t b2 = fb(c, d);
        W = b2 >> 7;
        v = (~b2 >> 3) & 15;
        L = b2 >> 2 & 1;
        pp = b2 & 3;
    }
    if (!d.m64) { R = X = B = 0; v &= 7; }
    d.vex = true;
    d.vexW = W;
    d.vvvv = (uint8_t)v;
    d.vl = (uint8_t)L;
    d.pp = (uint8_t)pp;
    d.map = (uint8_t)map;
    d.rex = (uint8_t)((d.m64 ? 0x40 : 0) | R << 2 | X << 1 | B | (d.m64 && W ? 8 : 0));
    d.p66 = pp == 1;
    d.rep = pp == 2 ? 0xf3 : pp == 3 ? 0xf2 : 0;
    d.os = d.m64 && W ? 8 : 4;
    if (map < 1 || map > 3) undefinedOp(c, d);
    const uint8_t op = fb(c, d);
    if ((map == 2 && op >= 0xf0) || (map == 3 && op == 0xf0)) { vexBmi(c, d, op); return; }
    if (!feat.avx || !(c.cr4 & CR4_OSXSAVE) || (c.xcr0 & 6) != 6) undefinedOp(c, d);
    if (c.cr0 & CR0_TS) fault(X_NM);
    if (map == 1) vex0f(c, d, op);
    else if (map == 2) vex0f38(c, d, op);
    else vex0f3a(c, d, op);
}

// ------------------------------------------------------------ the 0F map
void vex0f(Cpu& c, Dec& d, uint8_t b) {
    const unsigned pf = ssePfx(d), L = d.vl, lanes = L ? 2 : 1;
    switch (b) {
        case 0x10: case 0x11:
            if (pf >= 2) { vexMovScalar(c, d, b == 0x10, pf == 2 ? 8 : 4); return; }
            vexMov(c, d, b == 0x10, false);
            return;
        case 0x28: case 0x29: if (pf > 1) undefinedOp(c, d); vexMov(c, d, b == 0x28, true); return;
        case 0x2b: case 0xe7:
            if (b == 0x2b ? pf > 1 : pf != 1) undefinedOp(c, d);
            modrm(c, d);
            if (!d.mem) undefinedOp(c, d);
            vexStore(c, d, yr(c, d.reg), true);
            return;
        case 0x6f: case 0x7f:
            if (pf != 1 && pf != 3) undefinedOp(c, d);
            vexMov(c, d, b == 0x6f, pf == 1);
            return;
        case 0xf0:
            if (pf != 2) undefinedOp(c, d);
            modrm(c, d);
            if (!d.mem) undefinedOp(c, d);
            yw(c, d.reg, ysrc(c, d, L ? 32 : 16), L);
            return;
        case 0x12: case 0x16:
            if (pf == 3 || (pf == 2 && b == 0x12)) { vexLanes(c, d, b, lanes); return; }  // MOVSLDUP MOVSHDUP MOVDDUP
            vexL0(c, d);
            vexLanes(c, d, b, 1);  // MOVLPS/PD MOVHPS/PD MOVHLPS MOVLHPS
            return;
        case 0x13: case 0x17: vexL0(c, d); vexDirect(c, d, b, false); return;
        case 0x14: case 0x15: case 0x54: case 0x55: case 0x56: case 0x57: case 0x7c: case 0x7d: case 0xd0: case 0x5b:
            vexLanes(c, d, b, lanes);
            return;
        case 0x2a: vexLanes(c, d, b, 1, false); return;
        case 0x2c: case 0x2d: case 0x2e: case 0x2f: vexDirect(c, d, b, false); return;
        case 0x50: case 0xd7: {  // MOVMSKPS/PD, PMOVMSKB
            if (b == 0x50 ? pf > 1 : pf != 1) undefinedOp(c, d);
            if (b == 0xd7) vexInt256(c, d);
            modrm(c, d);
            if (d.mem) undefinedOp(c, d);
            const Y s = yr(c, d.rm);
            const unsigned esz = b == 0xd7 ? 1 : pf ? 8 : 4, n = (L ? 32 : 16) / esz;
            uint32_t m = 0;
            for (unsigned i = 0; i < n; i++) m |= (uint32_t)(((const uint8_t*)&s)[i * esz + esz - 1] >> 7) << i;
            c.r[d.reg] = m;
            return;
        }
        case 0x51: case 0x52: case 0x53: case 0x58: case 0x59: case 0x5c: case 0x5d: case 0x5e: case 0x5f: case 0xc2:
            vexLanes(c, d, b, pf < 2 ? lanes : 1);
            return;
        case 0x5a:
            if (pf >= 2) { vexLanes(c, d, b, 1); return; }
            vexCvt(c, d, pf == 0 ? 0 : 1);
            return;
        case 0xe6:
            if (pf == 0) undefinedOp(c, d);
            vexCvt(c, d, pf == 3 ? 2 : pf == 1 ? 3 : 4);
            return;
        case 0x6e: vexL0(c, d); vexDirect(c, d, b, true); return;
        case 0x7e: vexL0(c, d); vexDirect(c, d, b, pf == 3); return;
        case 0x70: vexInt256(c, d); vexLanes(c, d, b, lanes); return;
        case 0x71: case 0x72: case 0x73: {  // shifts by an immediate: vvvv = r/m shifted
            if (pf != 1) undefinedOp(c, d);
            vexInt256(c, d);
            modrm(c, d);
            if (d.mem) undefinedOp(c, d);
            const unsigned im = imm8(c, d), op = d.reg & 7;
            const Y a = yr(c, d.rm);
            Y r{};
            for (unsigned k = 0; k < lanes; k++) {
                if (b == 0x73 && (op == 3 || op == 7)) {
                    const unsigned n = std::min(im, 16u);
                    if (op == 3) memcpy(r.l[k].b, a.l[k].b + n, 16 - n);
                    else memcpy(r.l[k].b + n, a.l[k].b, 16 - n);
                    continue;
                }
                const unsigned esz = b == 0x71 ? 2 : b == 0x72 ? 4 : 8;
                unsigned kind;
                if (op == 2) kind = 1;
                else if (op == 4 && b != 0x73) kind = 2;
                else if (op == 6) kind = 0;
                else undefinedOp(c, d);
                r.l[k] = pshift(a.l[k], esz, kind, im);
            }
            yw(c, d.vvvv, r, L);
            return;
        }
        case 0x77:  // VZEROUPPER, VZEROALL
            if (pf) undefinedOp(c, d);
            for (unsigned i = 0; i < (d.m64 ? 16u : 8u); i++) memset(c.xmm[i] + (L ? 0 : 16), 0, L ? 32 : 16);
            return;
        case 0xc4: vexL0(c, d); vexLanes(c, d, b, 1, false); return;
        case 0xc5: case 0xf7: vexL0(c, d); vexDirect(c, d, b, false); return;
        case 0xc6:
            if (pf > 1) undefinedOp(c, d);
            if (L && pf == 1) {  // VSHUFPD ymm: each half has its own two bits
                d.immLeft = 1;
                modrm(c, d);
                const Y a = yr(c, d.vvvv), s = ysrc(c, d, 32);
                const unsigned im = imm8(c, d);
                Y r;
                for (unsigned k = 0; k < 2; k++) {
                    r.l[k].q[0] = a.l[k].q[im >> (2 * k) & 1];
                    r.l[k].q[1] = s.l[k].q[im >> (2 * k + 1) & 1];
                }
                yw(c, d.reg, r, true);
                return;
            }
            vexLanes(c, d, b, lanes);
            return;
        case 0xd6: {  // VMOVQ xmm/m64, xmm
            if (pf != 1) undefinedOp(c, d);
            vexL0(c, d);
            modrm(c, d);
            if (d.mem) { wrM(c, d, 8, xr(c, d.reg).q[0]); return; }
            Y r{};
            r.l[0].q[0] = xr(c, d.reg).q[0];
            yw(c, d.rm, r, false);
            return;
        }
        case 0xd1: case 0xd2: case 0xd3: case 0xe1: case 0xe2: case 0xf1: case 0xf2: case 0xf3:
            if (pf != 1) undefinedOp(c, d);
            vexInt256(c, d);
            vexLanes(c, d, b, lanes, true, true);
            return;
        default:
            if (((b >= 0x60 && b <= 0x6d) || (b >= 0x74 && b <= 0x76) || b >= 0xd4) && pf == 1) {
                vexInt256(c, d);
                vexLanes(c, d, b, lanes);
                return;
            }
            undefinedOp(c, d);
    }
}

void vexMov(Cpu& c, Dec& d, bool load, bool aligned) {
    const unsigned n = d.vl ? 32 : 16;
    modrm(c, d);
    if (load) { yw(c, d.reg, ysrc(c, d, n, aligned), d.vl); return; }
    const Y v = yr(c, d.reg);
    if (d.mem) vexStore(c, d, v, aligned);
    else yw(c, d.rm, v, d.vl);
}
void vexStore(Cpu& c, const Dec& d, const Y& v, bool aligned) {
    const unsigned n = d.vl ? 32 : 16;
    const uint64_t lin = linEa(c, d);
    if (aligned && (lin & (n - 1))) faultE(X_GP, 0);
    wrBytes(c, lin, &v, n, user(c));
}
// VMOVSS / VMOVSD (n bytes): a load clears the rest; between registers the
// rest comes from vvvv.
void vexMovScalar(Cpu& c, Dec& d, bool load, unsigned n) {
    modrm(c, d);
    if (d.mem) {
        if (load) {
            Y r{};
            rdBytes(c, linEa(c, d), &r, n, user(c));
            yw(c, d.reg, r, false);
        } else wrBytes(c, linEa(c, d), c.xmm[d.reg], n, user(c));
        return;
    }
    Y r{};
    memcpy(&r, c.xmm[d.vvvv], 16);
    memcpy(&r, c.xmm[load ? d.rm : d.reg], n);
    yw(c, load ? d.reg : d.rm, r, false);
}
// Conversions that change the width: 0 VCVTPS2PD, 1 VCVTPD2PS, 2 VCVTDQ2PD,
// 3 VCVTTPD2DQ, 4 VCVTPD2DQ.
void vexCvt(Cpu& c, Dec& d, unsigned k) {
    const bool L = d.vl;
    modrm(c, d);
    Y r{};
    if (k == 0 || k == 2) {  // 2 or 4 narrow elements to doubles
        const Y s = ysrc(c, d, L ? 16 : 8);
        for (unsigned i = 0; i < (L ? 4u : 2u); i++)
            yset<double>(r, i, k == 0 ? toDouble(c, yget<float>(s, i)) : (double)yget<int32_t>(s, i));
        yw(c, d.reg, r, L);
    } else {  // 2 or 4 doubles to the low half
        const Y s = ysrc(c, d, L ? 32 : 16);
        for (unsigned i = 0; i < (L ? 4u : 2u); i++) {
            const double x = yget<double>(s, i);
            if (k == 1) yset<float>(r, i, toSingle(c, x));
            else yset<int32_t>(r, i, (int32_t)fpToInt(c, daz(c, x), 32, k == 3));
        }
        yw(c, d.reg, r, false);
    }
}

// ---------------------------------------------------------- the 0F 38 map
void vex0f38(Cpu& c, Dec& d, uint8_t b) {
    const unsigned pf = ssePfx(d), L = d.vl, lanes = L ? 2 : 1;
    if (pf != 1) undefinedOp(c, d);
    if ((b >= 0x96 && b <= 0x9f) || (b >= 0xa6 && b <= 0xaf) || (b >= 0xb6 && b <= 0xbf)) { vexFma(c, d, b); return; }
    switch (b) {
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09:
        case 0x0a: case 0x0b: case 0x1c: case 0x1d: case 0x1e: case 0x28: case 0x29: case 0x2b:
        case 0x37: case 0x38: case 0x39: case 0x3a: case 0x3b: case 0x3c: case 0x3d: case 0x3e: case 0x3f: case 0x40:
            vexInt256(c, d);
            vexLanes(c, d, b, lanes);
            return;
        case 0x41: vexL0(c, d); vexLanes(c, d, b, 1); return;
        case 0x0c: case 0x0d: {  // VPERMILPS / PD by a vector
            if (d.vexW) undefinedOp(c, d);
            modrm(c, d);
            const Y a = yr(c, d.vvvv), s = ysrc(c, d, L ? 32 : 16);
            Y r;
            for (unsigned k = 0; k < lanes; k++) {
                if (b == 0x0c) for (unsigned i = 0; i < 4; i++) r.l[k].d[i] = a.l[k].d[s.l[k].d[i] & 3];
                else for (unsigned i = 0; i < 2; i++) r.l[k].q[i] = a.l[k].q[s.l[k].q[i] >> 1 & 1];
            }
            yw(c, d.reg, r, L);
            return;
        }
        case 0x0e: case 0x0f: case 0x17: {  // VTESTPS VTESTPD VPTEST
            if (b != 0x17 && d.vexW) undefinedOp(c, d);
            modrm(c, d);
            const Y a = yr(c, d.reg), s = ysrc(c, d, L ? 32 : 16);
            uint64_t m = b == 0x17 ? ~0ull : b == 0x0e ? 0x8000000080000000ull : 0x8000000000000000ull, z = 0, cf = 0;
            for (unsigned i = 0; i < (L ? 4u : 2u); i++) {
                const uint64_t x = yget<uint64_t>(a, i), y = yget<uint64_t>(s, i);
                z |= x & y & m;
                cf |= ~x & y & m;
            }
            c.fl &= ~F_ARITH;
            if (!z) c.fl |= F_ZF;
            if (!cf) c.fl |= F_CF;
            return;
        }
        case 0x13: {  // VCVTPH2PS
            if (!feat.f16c || d.vexW) undefinedOp(c, d);
            modrm(c, d);
            const Y s = ysrc(c, d, L ? 16 : 8);
            Y r{};
            for (unsigned i = 0; i < (L ? 8u : 4u); i++) yset<float>(r, i, halfToFloat(c, yget<uint16_t>(s, i)));
            yw(c, d.reg, r, L);
            return;
        }
        case 0x16: case 0x36: {  // VPERMPS VPERMD
            if (!L || d.vexW || !feat.avx2) undefinedOp(c, d);
            modrm(c, d);
            const Y a = yr(c, d.vvvv), s = ysrc(c, d, 32);
            Y r;
            for (unsigned i = 0; i < 8; i++) yset<uint32_t>(r, i, yget<uint32_t>(s, yget<uint32_t>(a, i) & 7));
            yw(c, d.reg, r, true);
            return;
        }
        case 0x18: case 0x19: case 0x1a: case 0x58: case 0x59: case 0x5a: case 0x78: case 0x79: {  // broadcasts
            if (d.vexW) undefinedOp(c, d);
            const unsigned esz = b == 0x78 ? 1 : b == 0x79 ? 2 : (b == 0x18 || b == 0x58) ? 4 : (b == 0x19 || b == 0x59) ? 8 : 16;
            if ((esz == 16 || b == 0x19) && !L) undefinedOp(c, d);
            modrm(c, d);
            if (b >= 0x58 || !d.mem) { if (!feat.avx2) undefinedOp(c, d); }
            if (esz == 16 && !d.mem) undefinedOp(c, d);
            const Y s = ysrc(c, d, esz);
            Y r;
            for (unsigned i = 0; i < 32 / esz; i++) memcpy((uint8_t*)&r + i * esz, &s, esz);
            yw(c, d.reg, r, L);
            return;
        }
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25:
        case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: {  // VPMOVSX / VPMOVZX
            vexInt256(c, d);
            static const uint8_t from[6] = {1, 1, 1, 2, 2, 4}, to[6] = {2, 4, 8, 4, 8, 8};
            const unsigned f = from[b & 7], t = to[b & 7], n = (L ? 32 : 16) / t;
            modrm(c, d);
            const Y s = ysrc(c, d, n * f);
            Y r;
            for (unsigned i = 0; i < n; i++) {
                uint64_t v = 0;
                memcpy(&v, (const uint8_t*)&s + i * f, f);
                if (b < 0x30) v = (uint64_t)sext(v, f);
                memcpy((uint8_t*)&r + i * t, &v, t);
            }
            yw(c, d.reg, r, L);
            return;
        }
        case 0x2a: {  // VMOVNTDQA
            vexInt256(c, d);
            modrm(c, d);
            if (!d.mem) undefinedOp(c, d);
            yw(c, d.reg, ysrc(c, d, L ? 32 : 16, true), L);
            return;
        }
        case 0x2c: case 0x2d: case 0x2e: case 0x2f: case 0x8c: case 0x8e: {  // VMASKMOVPS/PD, VPMASKMOVD/Q
            if (b < 0x30 ? d.vexW : !feat.avx2) undefinedOp(c, d);
            modrm(c, d);
            if (!d.mem) undefinedOp(c, d);
            const unsigned esz = b < 0x30 ? ((b & 1) ? 8 : 4) : (d.vexW ? 8 : 4), n = (L ? 32 : 16) / esz;
            const bool load = b == 0x2c || b == 0x2d || b == 0x8c;
            const Y m = yr(c, d.vvvv);
            const uint64_t lin = linEa(c, d);
            if (load) {
                Y r{};
                for (unsigned i = 0; i < n; i++)
                    if (((const uint8_t*)&m)[i * esz + esz - 1] & 0x80) rdBytes(c, lin + i * esz, (uint8_t*)&r + i * esz, esz, user(c));
                yw(c, d.reg, r, L);
            } else {
                const Y v = yr(c, d.reg);
                for (unsigned i = 0; i < n; i++)
                    if (((const uint8_t*)&m)[i * esz + esz - 1] & 0x80) wrBytes(c, lin + i * esz, (const uint8_t*)&v + i * esz, esz, user(c));
            }
            return;
        }
        case 0x45: case 0x46: case 0x47: {  // VPSRLVD/Q VPSRAVD VPSLLVD/Q
            if (!feat.avx2 || (b == 0x46 && d.vexW)) undefinedOp(c, d);
            modrm(c, d);
            const unsigned esz = d.vexW ? 8 : 4, n = (L ? 32 : 16) / esz, bits = 8 * esz;
            const Y a = yr(c, d.vvvv), s = ysrc(c, d, L ? 32 : 16);
            Y r;
            for (unsigned i = 0; i < n; i++) {
                uint64_t x = 0, k = 0;
                memcpy(&x, (const uint8_t*)&a + i * esz, esz);
                memcpy(&k, (const uint8_t*)&s + i * esz, esz);
                uint64_t o;
                if (b == 0x46) { const int64_t sx = sext(x, esz); o = (uint64_t)(k >= bits ? (sx < 0 ? -1 : 0) : sx >> k); }
                else if (k >= bits) o = 0;
                else o = b == 0x45 ? x >> k : x << k;
                memcpy((uint8_t*)&r + i * esz, &o, esz);
            }
            yw(c, d.reg, r, L);
            return;
        }
        case 0x90: case 0x91: case 0x92: case 0x93: vexGather(c, d, b); return;
        default: undefinedOp(c, d);
    }
}

// VPGATHERDD/DQ/QD/QQ, VGATHERDPS/DPD/QPS/QPD: VSIB addressing (the index
// is a vector register), the mask in vvvv; each element whose mask bit is
// set is loaded and its mask cleared, in order, so a fault can restart.
void vexGather(Cpu& c, Dec& d, uint8_t b) {
    if (!feat.avx2 || d.as == 2) undefinedOp(c, d);
    const uint8_t m = fb(c, d);
    d.mod = m >> 6;
    d.reg = (uint8_t)((m >> 3 & 7) | (d.rex & 4 ? 8 : 0));
    if ((m & 7) != 4 || d.mod == 3) undefinedOp(c, d);
    const uint8_t sib = fb(c, d);
    const unsigned sc = sib >> 6, idx = (sib >> 3 & 7) | (d.rex & 2 ? 8 : 0), base = (sib & 7) | (d.rex & 1 ? 8 : 0);
    uint64_t ea = 0;
    d.eaSeg = DS;
    if ((base & 7) == 5 && d.mod == 0) ea = immZ32(c, d);
    else {
        ea = c.r[base];
        if ((base & 7) == 4 || (base & 7) == 5) d.eaSeg = SS;
    }
    if (d.mod == 1) ea += immB(c, d);
    else if (d.mod == 2) ea += immZ32(c, d);
    d.mem = true;
    d.ripRel = false;
    d.ea = ea;
    const unsigned dst = d.reg, mk = d.vvvv;
    if (dst == mk || dst == idx || mk == idx) undefinedOp(c, d);
    const bool qIdx = b & 1, L = d.vl;
    const unsigned esz = d.vexW ? 8 : 4;
    const unsigned n = qIdx || esz == 8 ? (L ? 4 : 2) : (L ? 8 : 4);
    const bool narrow = qIdx && esz == 4;  // the destination and mask are 128 bits
    for (unsigned i = 0; i < n; i++) {
        uint8_t* me = c.xmm[mk] + i * esz;
        if (!(me[esz - 1] & 0x80)) continue;
        const int64_t ix = qIdx ? (int64_t)yget<uint64_t>(yr(c, idx), i) : (int64_t)yget<int32_t>(yr(c, idx), i);
        uint64_t v = 0;
        rdBytes(c, linEa(c, d, (uint64_t)(ix << sc)), &v, esz, user(c));
        memcpy(c.xmm[dst] + i * esz, &v, esz);
        memset(me, 0, esz);
    }
    const unsigned keep = narrow ? 16 : L ? 32 : 16;
    memset(c.xmm[mk], 0, 32);
    if (keep < 32) memset(c.xmm[dst] + keep, 0, 32 - keep);
    if (narrow && !L) memset(c.xmm[dst] + 8, 0, 8);
}

// FMA: VFMADD / VFMSUB / VFNMADD / VFNMSUB / VFMADDSUB / VFMSUBADD in the
// 132, 213 and 231 orders, packed and scalar; one rounding.
template <class T> T fmaOne(Cpu& c, T a, T b, T z, bool negMul, bool negAdd) {
    bool den = false;
    a = daz(c, a, den);
    b = daz(c, b, den);
    z = daz(c, z, den);
    if (std::isnan(a) || std::isnan(b) || std::isnan(z)) {
        if (isSnan(a) || isSnan(b) || isSnan(z)) c.mxcsr |= 1;  // not for 0 * inf + a quiet NaN
        return fquiet(std::isnan(a) ? a : std::isnan(b) ? b : z);  // the first NaN of a * b + z
    }
    if (negMul) a = -a;
    if (negAdd) z = -z;
    T r;
    {
        FpScope s(c);
        volatile T x = a, y = b, w = z;
        r = std::fma((T)x, (T)y, (T)w);
        asm volatile("" : : "m"(r));
        if (den && !std::fetestexcept(FE_INVALID)) c.mxcsr |= 2;
    }
    if (std::isnan(r)) r = indef(a);
    return ftz(c, r);
}
void vexFma(Cpu& c, Dec& d, uint8_t b) {
    if (!feat.fma) undefinedOp(c, d);
    const unsigned form = b >> 4, k = b & 15;
    if (k < 6) undefinedOp(c, d);
    const bool scalar = k >= 8 && (k & 1), dbl = d.vexW, L = d.vl && !scalar;
    const unsigned esz = dbl ? 8 : 4, n = scalar ? 1 : (L ? 32 : 16) / esz;
    modrm(c, d);
    const Y A = yr(c, d.reg), B = yr(c, d.vvvv), C = ysrc(c, d, scalar ? esz : L ? 32 : 16);
    // the product's factors and the addend: 132 A*C+B, 213 B*A+C, 231 B*C+A
    const Y& f1 = form == 9 ? A : B;
    const Y& f2 = form == 0xa ? A : C;
    const Y& ad = form == 9 ? B : form == 0xa ? C : A;
    Y r = A;
    if (!scalar) r = Y{};
    else memset(&r.l[1], 0, 16);
    for (unsigned i = 0; i < n; i++) {
        bool sub;
        if (k == 6) sub = !(i & 1);
        else if (k == 7) sub = i & 1;
        else sub = k == 0xa || k == 0xb || k == 0xe || k == 0xf;
        const bool neg = k >= 0xc;
        if (dbl) yset<double>(r, i, fmaOne(c, yget<double>(f1, i), yget<double>(f2, i), yget<double>(ad, i), neg, sub));
        else yset<float>(r, i, fmaOne(c, yget<float>(f1, i), yget<float>(f2, i), yget<float>(ad, i), neg, sub));
    }
    yw(c, d.reg, r, L);
}

// ---------------------------------------------------------- the 0F 3A map
void vex0f3a(Cpu& c, Dec& d, uint8_t b) {
    const unsigned pf = ssePfx(d), L = d.vl, lanes = L ? 2 : 1;
    if (pf != 1) undefinedOp(c, d);
    switch (b) {
        case 0x08: case 0x09: case 0x40: vexLanes(c, d, b, lanes); return;
        case 0x0a: case 0x0b: vexLanes(c, d, b, 1); return;
        case 0x0e: case 0x0f: vexInt256(c, d); vexLanes(c, d, b, lanes); return;
        case 0x0c: case 0x0d: case 0x42:
            if (b == 0x42) vexInt256(c, d);
            if (!L) { vexLanes(c, d, b, 1); return; }
            {  // VBLENDPS / VBLENDPD / VMPSADBW ymm: the upper half has its own immediate bits
                d.immLeft = 1;
                modrm(c, d);
                const Y a = yr(c, d.vvvv), s = ysrc(c, d, 32);
                const unsigned im = imm8(c, d);
                Y r = a;
                if (b == 0x0c) { for (unsigned i = 0; i < 8; i++) if (im >> i & 1) yset<uint32_t>(r, i, yget<uint32_t>(s, i)); }
                else if (b == 0x0d) { for (unsigned i = 0; i < 4; i++) if (im >> i & 1) yset<uint64_t>(r, i, yget<uint64_t>(s, i)); }
                else for (unsigned k = 0; k < 2; k++) {
                    const unsigned m3 = k ? im >> 3 : im, ao = (m3 >> 2 & 1) * 4, so = (m3 & 3) * 4;
                    for (unsigned i = 0; i < 8; i++) {
                        unsigned t = 0;
                        for (unsigned j = 0; j < 4; j++) t += (unsigned)std::abs(a.l[k].b[ao + i + j] - s.l[k].b[so + j]);
                        r.l[k].w[i] = (uint16_t)t;
                    }
                }
                yw(c, d.reg, r, true);
                return;
            }
        case 0x14: case 0x15: case 0x16: case 0x17: vexL0(c, d); vexDirect(c, d, b, false); return;
        case 0x20: case 0x22: vexL0(c, d); vexLanes(c, d, b, 1, false); return;
        case 0x21: case 0x41: vexL0(c, d); vexLanes(c, d, b, 1); return;
        case 0x60: case 0x61: case 0x62: case 0x63:
            vexL0(c, d);
            vexDirect(c, d, b, false);
            if (!(b & 1)) memset(c.xmm[0] + 16, 0, 16);  // the mask forms write xmm0
            return;
        default: break;
    }
    d.immLeft = 1;
    switch (b) {
        case 0x00: case 0x01: {  // VPERMQ VPERMPD
            if (!L || !d.vexW || !feat.avx2) undefinedOp(c, d);
            modrm(c, d);
            const Y s = ysrc(c, d, 32);
            const unsigned im = imm8(c, d);
            Y r;
            for (unsigned i = 0; i < 4; i++) yset<uint64_t>(r, i, yget<uint64_t>(s, im >> (2 * i) & 3));
            yw(c, d.reg, r, true);
            return;
        }
        case 0x02: {  // VPBLENDD
            if (d.vexW || !feat.avx2) undefinedOp(c, d);
            modrm(c, d);
            const Y a = yr(c, d.vvvv), s = ysrc(c, d, L ? 32 : 16);
            const unsigned im = imm8(c, d);
            Y r = a;
            for (unsigned i = 0; i < (L ? 8u : 4u); i++) if (im >> i & 1) yset<uint32_t>(r, i, yget<uint32_t>(s, i));
            yw(c, d.reg, r, L);
            return;
        }
        case 0x04: case 0x05: {  // VPERMILPS / PD by an immediate
            if (d.vexW) undefinedOp(c, d);
            modrm(c, d);
            const Y s = ysrc(c, d, L ? 32 : 16);
            const unsigned im = imm8(c, d);
            Y r;
            for (unsigned k = 0; k < lanes; k++) {
                if (b == 0x04) for (unsigned i = 0; i < 4; i++) r.l[k].d[i] = s.l[k].d[im >> (2 * i) & 3];
                else for (unsigned i = 0; i < 2; i++) r.l[k].q[i] = s.l[k].q[im >> (2 * k + i) & 1];
            }
            yw(c, d.reg, r, L);
            return;
        }
        case 0x06: case 0x46: {  // VPERM2F128 VPERM2I128
            if (!L || d.vexW || (b == 0x46 && !feat.avx2)) undefinedOp(c, d);
            modrm(c, d);
            const Y a = yr(c, d.vvvv), s = ysrc(c, d, 32);
            const unsigned im = imm8(c, d);
            Y r;
            for (unsigned k = 0; k < 2; k++) {
                const unsigned sel = im >> (4 * k);
                if (sel & 8) r.l[k] = V{};
                else r.l[k] = (sel & 2 ? s : a).l[sel & 1];
            }
            yw(c, d.reg, r, true);
            return;
        }
        case 0x18: case 0x38: {  // VINSERTF128 VINSERTI128
            if (!L || d.vexW || (b == 0x38 && !feat.avx2)) undefinedOp(c, d);
            modrm(c, d);
            const Y s = ysrc(c, d, 16);
            const unsigned im = imm8(c, d);
            Y r = yr(c, d.vvvv);
            r.l[im & 1] = s.l[0];
            yw(c, d.reg, r, true);
            return;
        }
        case 0x19: case 0x39: {  // VEXTRACTF128 VEXTRACTI128
            if (!L || d.vexW || (b == 0x39 && !feat.avx2)) undefinedOp(c, d);
            modrm(c, d);
            const unsigned im = imm8(c, d);
            const V v = yr(c, d.reg).l[im & 1];
            if (d.mem) wrBytes(c, linEa(c, d), &v, 16, user(c));
            else { Y r{}; r.l[0] = v; yw(c, d.rm, r, false); }
            return;
        }
        case 0x1d: {  // VCVTPS2PH
            if (!feat.f16c || d.vexW) undefinedOp(c, d);
            modrm(c, d);
            const unsigned im = imm8(c, d), n = L ? 8 : 4;
            const unsigned rc = (im & 4) ? (c.mxcsr >> 13 & 3) : (im & 3);
            const Y s = yr(c, d.reg);
            Y r{};
            for (unsigned i = 0; i < n; i++) yset<uint16_t>(r, i, floatToHalf(c, yget<float>(s, i), rc));
            if (d.mem) wrBytes(c, linEa(c, d), &r, 2 * n, user(c));
            else yw(c, d.rm, r, false);
            return;
        }
        case 0x4a: case 0x4b: case 0x4c: {  // VBLENDVPS VBLENDVPD VPBLENDVB: the mask register in imm8[7:4]
            if (d.vexW || (b == 0x4c && L && !feat.avx2)) undefinedOp(c, d);
            modrm(c, d);
            const Y a = yr(c, d.vvvv), s = ysrc(c, d, L ? 32 : 16);
            const unsigned im = imm8(c, d);
            const Y m = yr(c, (im >> 4) & (d.m64 ? 15 : 7));
            const unsigned esz = b == 0x4a ? 4 : b == 0x4b ? 8 : 1;
            Y r = a;
            for (unsigned i = 0; i < (L ? 32 : 16) / esz; i++)
                if (((const uint8_t*)&m)[i * esz + esz - 1] & 0x80) memcpy((uint8_t*)&r + i * esz, (const uint8_t*)&s + i * esz, esz);
            yw(c, d.reg, r, L);
            return;
        }
        default: undefinedOp(c, d);
    }
}

// ---------------------------------------------------------------- F16C
float halfToFloat(Cpu& c, uint16_t h) {
    const uint32_t s = (uint32_t)(h >> 15) << 31, e = h >> 10 & 31, m = h & 0x3ff;
    if (e == 31) {
        if (!m) return bitsf(s | 0x7f800000u);
        if (!(m & 0x200)) c.mxcsr |= 1;
        return bitsf(s | 0x7fc00000u | m << 13);
    }
    if (e == 0) {
        const float v = std::ldexp((float)m, -24);
        return s ? -v : v;
    }
    return bitsf(s | (e + 112) << 23 | m << 13);
}
// rc: 0 nearest (even), 1 down, 2 up, 3 toward zero.
uint16_t floatToHalf(Cpu& c, float f, unsigned rc) {
    const uint32_t u = fbits(f);
    const uint16_t sign = (uint16_t)(u >> 31 << 15);
    const bool neg = u >> 31;
    if (std::isnan(f)) {
        if (isSnan(f)) c.mxcsr |= 1;
        return (uint16_t)(sign | 0x7e00 | (u >> 13 & 0x1ff));
    }
    if (std::isinf(f)) return (uint16_t)(sign | 0x7c00);
    if (denormal(f)) {
        if (c.mxcsr & 0x40) return sign;
        c.mxcsr |= 2;
    }
    const double v = std::fabs((double)f);
    if (v == 0) return sign;
    int e2;
    std::frexp(v, &e2);
    const int E = e2 - 1;  // v in [2^E, 2^(E+1))
    auto rnd = [&](double x) {  // to an integer, magnitude x, the sign of f
        const double fl = std::floor(x);
        if (fl == x) return x;
        switch (rc) {
            case 0: { const double diff = x - fl; return diff > 0.5 || (diff == 0.5 && std::fmod(fl, 2) != 0) ? fl + 1 : fl; }
            case 1: return neg ? fl + 1 : fl;
            case 2: return neg ? fl : fl + 1;
            default: return fl;
        }
    };
    const int qe = std::max(E, -14) - 10;
    const double x = std::ldexp(v, -qe), N = rnd(x);
    const bool inexact = N != x;
    if (inexact) c.mxcsr |= 0x20;
    // tiny after rounding (to 11 bits, the exponent unbounded)
    if (inexact && std::ldexp(rnd(std::ldexp(v, -(E - 10))), E - 10) < std::ldexp(1.0, -14)) c.mxcsr |= 0x10;
    uint32_t bits;
    if (E < -14) bits = (uint32_t)N;
    else bits = (uint32_t)((E + 15) << 10) + (uint32_t)N - 1024;
    if (bits >= 0x7c00) {  // overflow
        c.mxcsr |= 0x28;
        const bool toInf = rc == 0 || (rc == 1 && neg) || (rc == 2 && !neg);
        return (uint16_t)(sign | (toInf ? 0x7c00 : 0x7bff));
    }
    return (uint16_t)(sign | bits);
}

// ------------------------------------------- BMI1 / BMI2 (general registers)
void vexBmi(Cpu& c, Dec& d, uint8_t b) {
    const unsigned pf = ssePfx(d), n = d.os, bits = 8 * n;
    if (d.vl) undefinedOp(c, d);
    const uint64_t mk = msk(n);
    auto flagsOut = [&](uint64_t r, bool cf) {
        c.fl &= ~F_ARITH;
        szp(c, r, n);
        c.fl &= ~F_PF;
        if (cf) c.fl |= F_CF;
    };
    if (d.map == 3) {  // RORX
        if (pf != 2 || !feat.bmi2) undefinedOp(c, d);
        d.immLeft = 1;
        modrm(c, d);
        const uint64_t v = rdRM(c, d, n);
        const unsigned k = imm8(c, d) & (bits - 1);
        sreg(c, d, d.reg, n, k ? ((v >> k) | (v << (bits - k))) & mk : v);
        return;
    }
    modrm(c, d);
    const uint64_t vv = c.r[d.vvvv] & mk;
    switch (b) {
        case 0xf2: {  // ANDN
            if (pf || !feat.bmi1) break;
            const uint64_t r = ~vv & rdRM(c, d, n) & mk;
            sreg(c, d, d.reg, n, r);
            flagsOut(r, false);
            return;
        }
        case 0xf3: {  // BLSR BLSMSK BLSI
            if (pf || !feat.bmi1) break;
            const unsigned op = d.reg & 7;
            if (op < 1 || op > 3) break;
            const uint64_t s = rdRM(c, d, n);
            const uint64_t r = (op == 1 ? s & (s - 1) : op == 2 ? s ^ (s - 1) : s & (0 - s)) & mk;
            sreg(c, d, d.vvvv, n, r);
            flagsOut(r, op == 3 ? s != 0 : s == 0);
            return;
        }
        case 0xf5: {
            if (!feat.bmi2) break;
            const uint64_t s = rdRM(c, d, n);
            if (pf == 0) {  // BZHI
                const unsigned k = (unsigned)(vv & 0xff);
                const uint64_t r = k < bits ? s & ((1ull << k) - 1) : s;
                sreg(c, d, d.reg, n, r);
                flagsOut(r, k > bits - 1);
                return;
            }
            uint64_t r = 0;
            if (pf == 3) {  // PEXT: vvvv's bits where r/m has ones, packed low
                unsigned k = 0;
                for (unsigned i = 0; i < bits; i++) if (s >> i & 1) r |= (vv >> i & 1) << k++;
            } else if (pf == 2) {  // PDEP: vvvv's low bits spread to where r/m has ones
                unsigned k = 0;
                for (unsigned i = 0; i < bits; i++) if (s >> i & 1) r |= (vv >> k++ & 1) << i;
            } else break;
            sreg(c, d, d.reg, n, r);
            return;
        }
        case 0xf6: {  // MULX: reg:vvvv = rdx * r/m, no flags
            if (pf != 2 || !feat.bmi2) break;
            const uint64_t s = rdRM(c, d, n);
            uint64_t lo, hi;
            if (n == 8) { const unsigned __int128 p = (unsigned __int128)c.r[2] * s; lo = (uint64_t)p; hi = (uint64_t)(p >> 64); }
            else { const uint64_t p = (uint64_t)(uint32_t)c.r[2] * (uint32_t)s; lo = (uint32_t)p; hi = p >> 32; }
            sreg(c, d, d.vvvv, n, lo);
            sreg(c, d, d.reg, n, hi);
            return;
        }
        case 0xf7: {
            const uint64_t s = rdRM(c, d, n);
            if (pf == 0) {  // BEXTR
                if (!feat.bmi1) break;
                const unsigned st = (unsigned)(vv & 0xff), len = (unsigned)(vv >> 8 & 0xff);
                uint64_t r = st < bits ? s >> st : 0;
                if (len < 64) r &= (1ull << len) - 1;
                r &= mk;
                sreg(c, d, d.reg, n, r);
                c.fl &= ~F_ARITH;
                if (!r) c.fl |= F_ZF;
                return;
            }
            if (!feat.bmi2) break;
            const unsigned k = (unsigned)(vv & (bits - 1));
            uint64_t r;
            if (pf == 1) r = s << k;  // SHLX
            else if (pf == 3) r = (uint64_t)(sext(s, n) >> k);  // SARX
            else r = s >> k;  // SHRX
            sreg(c, d, d.reg, n, r & mk);
            return;
        }
        default: break;
    }
    undefinedOp(c, d);
}
