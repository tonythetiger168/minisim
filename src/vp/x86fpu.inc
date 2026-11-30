// x86fpu.inc - the x87 floating-point unit (SDM vol. 1 chapter 8, vol. 2).
// On an x86-64 host the arithmetic is the host's own 80-bit unit, with the
// guest's precision and rounding control loaded around each operation, so
// results are bit-exact. On other hosts the 80-bit values are converted to
// double (results are then only as precise as double).
// Part of class x86::Machine.

#if defined(__x86_64__) || defined(__i386__)
#define MVPLAT_X87_NATIVE 1
using fp80 = long double;
static fp80 toLd(const F80& f) { fp80 v = 0; memcpy(&v, &f.m, 8); memcpy((char*)&v + 8, &f.se, 2); return v; }
static F80 fromLd(fp80 v) { F80 f; memcpy(&f.m, &v, 8); memcpy(&f.se, (char*)&v + 8, 2); return f; }
#else
#define MVPLAT_X87_NATIVE 0
using fp80 = double;
static fp80 toLd(const F80& f) {
    const unsigned e = f.se & 0x7fff;
    const bool s = f.se >> 15;
    if (!e && !f.m) return s ? -0.0 : 0.0;
    if (e == 0x7fff) return (f.m << 1) ? std::nan("") : (s ? -INFINITY : INFINITY);
    const double v = std::ldexp((double)f.m, (int)e - 16383 - 63);
    return s ? -v : v;
}
static F80 fromLd(fp80 v) {
    F80 f;
    const bool s = std::signbit(v);
    if (v == 0) { f.se = s ? 0x8000 : 0; f.m = 0; return f; }
    if (std::isinf(v)) { f.se = (uint16_t)((s ? 0x8000 : 0) | 0x7fff); f.m = 1ull << 63; return f; }
    if (std::isnan(v)) { f.se = 0xffff; f.m = 0xc000000000000000ull; return f; }
    int e;
    const double m = std::frexp(std::fabs(v), &e);
    f.m = (uint64_t)std::ldexp(m, 64);
    f.se = (uint16_t)((s ? 0x8000 : 0) | (e - 1 + 16383));
    return f;
}
#endif

unsigned ftop(const Cpu& c) const { return c.fsw >> 11 & 7; }
void setTop(Cpu& c, unsigned t) { c.fsw = (uint16_t)((c.fsw & ~0x3800) | (t & 7) << 11); }
F80& st(Cpu& c, unsigned i) { return c.st[(ftop(c) + i) & 7]; }
bool tagValid(const Cpu& c, unsigned i) const { return c.ftw >> ((ftop(c) + i) & 7) & 1; }
void fpush(Cpu& c, const F80& v) {
    const unsigned t = (ftop(c) - 1) & 7;
    if (c.ftw >> t & 1) c.fsw |= 0x241;  // stack overflow: IE SF C1
    setTop(c, t);
    c.st[t] = v;
    c.ftw |= 1u << t;
}
void fpop(Cpu& c) {
    const unsigned t = ftop(c);
    c.ftw &= ~(1u << t);
    setTop(c, t + 1);
}
void fpuInit(Cpu& c) {
    c.fcw = 0x37f;
    c.fsw = 0;
    c.ftw = 0;
    c.fop = 0;
    c.fip = c.fdp = 0;
}

// The guest's control word on the host unit around an operation, and the
// exception flags it raised into the guest's status word.
struct X87Scope {
    Cpu& c;
#if MVPLAT_X87_NATIVE
    uint16_t hostCw;
#endif
    explicit X87Scope(Cpu& cpu) : c(cpu) {
#if MVPLAT_X87_NATIVE
        asm volatile("fnstcw %0" : "=m"(hostCw));
        const uint16_t cw = (uint16_t)(c.fcw | 0x3f);  // all exceptions masked on the host
        asm volatile("fnclex; fldcw %0" : : "m"(cw));
#endif
    }
    ~X87Scope() {
#if MVPLAT_X87_NATIVE
        uint16_t sw;
        asm volatile("fnstsw %0" : "=m"(sw));
        c.fsw |= sw & 0x3f;
        if (c.fsw & ~c.fcw & 0x3f) c.fsw |= 0x8080;  // ES, B
        asm volatile("fnclex; fldcw %0" : : "m"(hostCw));
#endif
    }
};

void fwait(Cpu& c) {
    if ((c.cr0 & (CR0_MP | CR0_TS)) == (CR0_MP | CR0_TS)) fault(X_NM);
    if (c.fsw & 0x80) fault(X_MF);
}

F80 constant(unsigned k) {
    static const uint64_t m[7] = {0x8000000000000000ull, 0xd49a784bcd1b8afeull, 0xb8aa3b295c17f0bcull, 0xc90fdaa22168c235ull,
                                  0x9a209a84fbcff799ull, 0xb17217f7d1cf79acull, 0};
    static const uint16_t e[7] = {0x3fff, 0x4000, 0x3fff, 0x4000, 0x3ffd, 0x3ffe, 0};
    F80 f;
    f.m = m[k];
    f.se = e[k];
    return f;
}

// Reads a memory operand as an 80-bit value: kind 0 m32fp, 1 m32int, 2 m64fp, 3 m16int, 4 m80fp, 5 m64int.
F80 fmem(Cpu& c, Dec& d, unsigned kind) {
    switch (kind) {
        case 0: { const float f = bitsf((uint32_t)rdM(c, d, 4)); X87Scope s(c); return fromLd((fp80)f); }
        case 1: return fromLd((fp80)(int32_t)rdM(c, d, 4));
        case 2: { const double f = bitsg(rdM(c, d, 8)); X87Scope s(c); return fromLd((fp80)f); }
        case 3: return fromLd((fp80)(int16_t)rdM(c, d, 2));
        case 4: { F80 f; f.m = rdM(c, d, 8); f.se = (uint16_t)rdM(c, d, 2, 8); return f; }
        default: return fromLd((fp80)(int64_t)rdM(c, d, 8));
    }
}
// Stores to memory as an integer, rounding by the control word; out of range: the integer indefinite.
void fistore(Cpu& c, Dec& d, const F80& v, unsigned n, bool trunc) {
    const fp80 x = toLd(v);
    fp80 r;
    if (trunc) r = std::trunc(x);
    else switch (c.fcw >> 10 & 3) {
        case 0: r = std::nearbyint(x); break;
        case 1: r = std::floor(x); break;
        case 2: r = std::ceil(x); break;
        default: r = std::trunc(x); break;
    }
    const fp80 lim = std::ldexp((fp80)1, (int)(8 * n - 1));
    uint64_t out;
    if (std::isnan(x) || r >= lim || r < -lim) { c.fsw |= 1; out = 1ull << (8 * n - 1); }
    else { if (r != x) c.fsw |= 0x20; out = (uint64_t)(int64_t)r; }
    wrM(c, d, n, out & msk(n));
}
void fcompare(Cpu& c, fp80 a, fp80 b, bool eflags, bool unordered) {
    const bool un = std::isnan(a) || std::isnan(b);
    if (un && (!unordered || true)) {
        // QNaN operands raise invalid only for the ordered comparisons
        if (!unordered) c.fsw |= 1;
    }
    if (eflags) {
        c.fl &= ~F_ARITH;
        if (un) c.fl |= F_ZF | F_PF | F_CF;
        else if (a < b) c.fl |= F_CF;
        else if (a == b) c.fl |= F_ZF;
        return;
    }
    c.fsw &= ~0x4500;  // C0 C2 C3
    if (un) c.fsw |= 0x4500;
    else if (a < b) c.fsw |= 0x100;
    else if (a == b) c.fsw |= 0x4000;
}
// FADD .. FDIVR: op 0 add, 1 mul, 4 sub, 5 subr, 6 div, 7 divr.
fp80 farith(Cpu& c, unsigned op, fp80 a, fp80 b) {
    X87Scope s(c);
    volatile fp80 r;
    switch (op & 7) {
        case 0: r = a + b; break;
        case 1: r = a * b; break;
        case 4: r = a - b; break;
        case 5: r = b - a; break;
        case 6: r = a / b; break;
        case 7: r = b / a; break;
        default: r = a; break;
    }
    return r;
}

void x87(Cpu& c, Dec& d, uint8_t b) {
    fpuAvail(c, d);
    modrm(c, d);
    const unsigned op = d.reg & 7, i = d.rm & 7;
    if (b != 0xd9 || op > 3 || !d.mem) {
        // the last instruction for FSTENV (not kept for control instructions)
        c.fop = (uint16_t)((b & 7) << 8 | (d.mod << 6) | (op << 3) | (d.rm & 7));
        c.fip = d.start;
    }
#if MVPLAT_X87_NATIVE
    if (d.mem ? x87HostMem(c, d, b, op) : x87HostReg(c, b, 0xc0 | op << 3 | i)) {
        if (d.mem) c.fdp = eaOff(d);
        return;
    }
#endif
    if (d.mem) {
        c.fdp = eaOff(d);
        switch (b) {
            case 0xd8: case 0xda: case 0xdc: case 0xde: {  // arithmetic with memory
                const unsigned kind = b == 0xd8 ? 0 : b == 0xda ? 1 : b == 0xdc ? 2 : 3;
                const F80 m = fmem(c, d, kind);
                if (op == 2 || op == 3) { fcompare(c, toLd(st(c, 0)), toLd(m), false, false); if (op == 3) fpop(c); return; }
                st(c, 0) = fromLd(farith(c, op, toLd(st(c, 0)), toLd(m)));
                return;
            }
            case 0xd9:
                switch (op) {
                    case 0: fpush(c, fmem(c, d, 0)); return;
                    case 2: case 3: {
                        float f;
                        { X87Scope s(c); volatile float x = (float)toLd(st(c, 0)); f = x; }
                        wrM(c, d, 4, fbits(f));
                        if (op == 3) fpop(c);
                        return;
                    }
                    case 4: fldenv(c, d); return;
                    case 5: c.fcw = (uint16_t)(rdM(c, d, 2) | 0x40); if (c.fsw & ~c.fcw & 0x3f) c.fsw |= 0x8080; else c.fsw &= 0x7f7f; return;
                    case 6: fstenv(c, d); return;
                    case 7: wrM(c, d, 2, c.fcw); return;
                    default: undefinedOp(c, d);
                }
            case 0xdb:
                switch (op) {
                    case 0: fpush(c, fmem(c, d, 1)); return;
                    case 1: fistore(c, d, st(c, 0), 4, true); fpop(c); return;
                    case 2: case 3: fistore(c, d, st(c, 0), 4, false); if (op == 3) fpop(c); return;
                    case 5: fpush(c, fmem(c, d, 4)); return;
                    case 7: { const F80 v = st(c, 0); wrM(c, d, 8, v.m); wrM(c, d, 2, v.se, 8); fpop(c); return; }
                    default: undefinedOp(c, d);
                }
            case 0xdd:
                switch (op) {
                    case 0: fpush(c, fmem(c, d, 2)); return;
                    case 1: fistore(c, d, st(c, 0), 8, true); fpop(c); return;
                    case 2: case 3: {
                        double f;
                        { X87Scope s(c); volatile double x = (double)toLd(st(c, 0)); f = x; }
                        wrM(c, d, 8, gbits(f));
                        if (op == 3) fpop(c);
                        return;
                    }
                    case 4: frstor(c, d); return;
                    case 6: fsave(c, d); return;
                    case 7: wrM(c, d, 2, c.fsw); return;
                    default: undefinedOp(c, d);
                }
            case 0xdf:
                switch (op) {
                    case 0: fpush(c, fmem(c, d, 3)); return;
                    case 1: fistore(c, d, st(c, 0), 2, true); fpop(c); return;
                    case 2: case 3: fistore(c, d, st(c, 0), 2, false); if (op == 3) fpop(c); return;
                    case 5: fpush(c, fmem(c, d, 5)); return;
                    case 7: fistore(c, d, st(c, 0), 8, false); fpop(c); return;
                    case 4: case 6: undefinedOp(c, d);  // FBLD / FBSTP: not there
                    default: undefinedOp(c, d);
                }
        }
        undefinedOp(c, d);
    }
    // register forms
    switch (b) {
        case 0xd8:
            if (op == 2 || op == 3) { fcompare(c, toLd(st(c, 0)), toLd(st(c, i)), false, false); if (op == 3) fpop(c); return; }
            st(c, 0) = fromLd(farith(c, op, toLd(st(c, 0)), toLd(st(c, i))));
            return;
        case 0xdc:
            if (op == 2 || op == 3) { fcompare(c, toLd(st(c, 0)), toLd(st(c, i)), false, false); if (op == 3) fpop(c); return; }
            // st(i) = st(i) op st(0), with SUB/SUBR and DIV/DIVR swapped
            st(c, i) = fromLd(farith(c, op >= 4 ? op ^ 1 : op, toLd(st(c, i)), toLd(st(c, 0))));
            return;
        case 0xde:
            if (op == 3 && i == 1) { fcompare(c, toLd(st(c, 0)), toLd(st(c, 1)), false, false); fpop(c); fpop(c); return; }
            if (op == 2 || op == 3) undefinedOp(c, d);
            st(c, i) = fromLd(farith(c, op >= 4 ? op ^ 1 : op, toLd(st(c, i)), toLd(st(c, 0))));
            fpop(c);
            return;
        case 0xd9:
            switch (op) {
                case 0: { const F80 v = st(c, i); fpush(c, v); return; }
                case 1: std::swap(st(c, 0), st(c, i)); return;
                case 2: if (i == 0) return; undefinedOp(c, d);  // FNOP
                case 4:
                    switch (i) {
                        case 0: st(c, 0).se ^= 0x8000; return;  // FCHS
                        case 1: st(c, 0).se &= 0x7fff; return;  // FABS
                        case 4: fcompare(c, toLd(st(c, 0)), 0, false, false); return;  // FTST
                        case 5: fxam(c); return;
                        default: undefinedOp(c, d);
                    }
                case 5:
                    if (i == 7) undefinedOp(c, d);
                    fpush(c, constant(i == 0 ? 0 : i == 6 ? 6 : i == 1 ? 1 : i == 2 ? 2 : i == 3 ? 3 : i == 4 ? 4 : 5));
                    return;
                case 6: case 7: ftrans(c, d, op == 6 ? i : 8 + i); return;
                default: undefinedOp(c, d);
            }
        case 0xda:
            if (op == 5 && i == 1) { fcompare(c, toLd(st(c, 0)), toLd(st(c, 1)), false, true); fpop(c); fpop(c); return; }  // FUCOMPP
            if (op < 4) {  // FCMOVB FCMOVE FCMOVBE FCMOVU
                static const unsigned cc[4] = {2, 4, 6, 10};
                if (cond(c, cc[op])) st(c, 0) = st(c, i);
                return;
            }
            undefinedOp(c, d);
        case 0xdb:
            if (op < 4) {  // FCMOVNB ...
                static const unsigned cc[4] = {3, 5, 7, 11};
                if (cond(c, cc[op])) st(c, 0) = st(c, i);
                return;
            }
            if (op == 4) {
                if (i == 2) { c.fsw &= 0x7f00; return; }  // FNCLEX
                if (i == 3) { fpuInit(c); return; }       // FNINIT
                if (i == 0 || i == 1 || i == 4) return;    // FENI FDISI FSETPM
                undefinedOp(c, d);
            }
            if (op == 5 || op == 6) { fcompare(c, toLd(st(c, 0)), toLd(st(c, i)), true, op == 5); return; }  // FUCOMI FCOMI
            undefinedOp(c, d);
        case 0xdd:
            switch (op) {
                case 0: c.ftw &= ~(1u << ((ftop(c) + i) & 7)); return;  // FFREE
                case 2: st(c, i) = st(c, 0); return;
                case 3: st(c, i) = st(c, 0); fpop(c); return;
                case 4: fcompare(c, toLd(st(c, 0)), toLd(st(c, i)), false, true); return;
                case 5: fcompare(c, toLd(st(c, 0)), toLd(st(c, i)), false, true); fpop(c); return;
                default: undefinedOp(c, d);
            }
        case 0xdf:
            if (op == 4 && i == 0) { sreg(c, d, 0, 2, c.fsw); return; }  // FNSTSW AX
            if (op == 5 || op == 6) { fcompare(c, toLd(st(c, 0)), toLd(st(c, i)), true, op == 5); fpop(c); return; }
            if (op == 0) { c.ftw &= ~(1u << ((ftop(c) + i) & 7)); fpop(c); return; }  // FFREEP
            undefinedOp(c, d);
    }
    undefinedOp(c, d);
}

void fxam(Cpu& c) {
    const F80 v = st(c, 0);
    const unsigned e = v.se & 0x7fff;
    unsigned cls;  // C3 C2 C0
    if (!tagValid(c, 0)) cls = 0x4100;            // empty
    else if (!e && !v.m) cls = 0x4000;            // zero
    else if (e == 0x7fff) cls = (v.m << 1) ? 0x0100 : 0x0500;  // NaN, infinity
    else if (!e) cls = 0x4400;                    // denormal
    else if (!(v.m >> 63)) cls = 0;               // unsupported
    else cls = 0x0400;                            // normal
    c.fsw = (uint16_t)((c.fsw & ~0x4700) | cls | ((v.se >> 15) ? 0x200 : 0));
}

// D9 F0..FF: k 0 F2XM1, 1 FYL2X, 2 FPTAN, 3 FPATAN, 4 FXTRACT, 5 FPREM1, 6 FDECSTP, 7 FINCSTP,
// 8 FPREM, 9 FYL2XP1, 10 FSQRT, 11 FSINCOS, 12 FRNDINT, 13 FSCALE, 14 FSIN, 15 FCOS.
void ftrans(Cpu& c, Dec& d, unsigned k) {
    (void)d;
    if (k == 6) { setTop(c, ftop(c) - 1); return; }
    if (k == 7) { setTop(c, ftop(c) + 1); return; }
    const fp80 a = toLd(st(c, 0));
    X87Scope s(c);
    switch (k) {
        case 0: st(c, 0) = fromLd(std::exp2(a) - 1); return;
        case 1: { const fp80 b = toLd(st(c, 1)); fpop(c); st(c, 0) = fromLd(b * std::log2(a)); return; }
        case 2: st(c, 0) = fromLd(std::tan(a)); fpush(c, constant(0)); c.fsw &= ~0x400; return;
        case 3: { const fp80 b = toLd(st(c, 1)); fpop(c); st(c, 0) = fromLd(std::atan2(b, a)); return; }
        case 4: {
            if (a == 0) { st(c, 0) = fromLd(-INFINITY); fpush(c, fromLd(a)); c.fsw |= 4; return; }
            int e;
            const fp80 m = std::frexp(a, &e);
            st(c, 0) = fromLd((fp80)(e - 1));
            fpush(c, fromLd(m * 2));
            return;
        }
        case 5: case 8: {
            const fp80 b = toLd(st(c, 1));
            fp80 q;
            fp80 r;
            if (k == 5) { r = std::remainder(a, b); q = std::nearbyint((a - r) / b); }
            else { r = std::fmod(a, b); q = std::trunc(a / b); }
            st(c, 0) = fromLd(r);
            const uint64_t qi = (uint64_t)std::fabs(q);
            c.fsw = (uint16_t)((c.fsw & ~0x4700) | ((qi & 1) ? 0x200 : 0) | ((qi & 2) ? 0x4000 : 0) | ((qi & 4) ? 0x100 : 0));
            return;
        }
        case 9: { const fp80 b = toLd(st(c, 1)); fpop(c); st(c, 0) = fromLd(b * std::log2(1 + a)); return; }
        case 10: st(c, 0) = fromLd(std::sqrt(a)); return;
        case 11: st(c, 0) = fromLd(std::sin(a)); fpush(c, fromLd(std::cos(a))); c.fsw &= ~0x400; return;
        case 12: {
            fp80 r;
            switch (c.fcw >> 10 & 3) {
                case 0: r = std::nearbyint(a); break;
                case 1: r = std::floor(a); break;
                case 2: r = std::ceil(a); break;
                default: r = std::trunc(a); break;
            }
            st(c, 0) = fromLd(r);
            return;
        }
        case 13: st(c, 0) = fromLd(std::ldexp(a, (int)std::trunc(toLd(st(c, 1))))); return;
        case 14: st(c, 0) = fromLd(std::sin(a)); c.fsw &= ~0x400; return;
        default: st(c, 0) = fromLd(std::cos(a)); c.fsw &= ~0x400; return;
    }
}

// FSTENV / FLDENV (the 28-byte protected-mode layout, 14 bytes with a 16-bit operand).
void fstenv(Cpu& c, Dec& d) {
    const unsigned w = d.os == 2 ? 2 : 4;
    uint16_t tag = 0;
    for (unsigned r = 0; r < 8; r++) {
        unsigned t = 3;
        if (c.ftw >> r & 1) {
            const F80& v = c.st[r];
            const unsigned e = v.se & 0x7fff;
            t = (!e && !v.m) ? 1 : (e == 0x7fff || !e || !(v.m >> 63)) ? 2 : 0;
        }
        tag |= (uint16_t)(t << (2 * r));
    }
    const uint64_t hi = w == 4 ? 0xffff0000u : 0;  // the reserved halves read as ones, as on hardware
    wrM(c, d, w, c.fcw | hi);
    wrM(c, d, w, c.fsw | hi, w);
    wrM(c, d, w, tag | hi, 2 * w);
    wrM(c, d, w, c.fip & msk(w), 3 * w);
    wrM(c, d, w, (uint64_t)c.fop << 16 & (w == 4 ? 0x07ff0000 : 0), 4 * w);
    wrM(c, d, w, c.fdp & msk(w), 5 * w);
    wrM(c, d, w, 0, 6 * w);
    c.fcw |= 0x3f;
}
void fldenv(Cpu& c, Dec& d) {
    const unsigned w = d.os == 2 ? 2 : 4;
    c.fcw = (uint16_t)rdM(c, d, 2);
    c.fsw = (uint16_t)rdM(c, d, 2, w);
    const uint16_t tag = (uint16_t)rdM(c, d, 2, 2 * w);
    c.ftw = 0;
    for (unsigned r = 0; r < 8; r++) if ((tag >> (2 * r) & 3) != 3) c.ftw |= 1u << r;
    c.fip = rdM(c, d, w, 3 * w);
    c.fdp = rdM(c, d, w, 5 * w);
    if (c.fsw & ~c.fcw & 0x3f) c.fsw |= 0x8080; else c.fsw &= 0x7f7f;
}
void fsave(Cpu& c, Dec& d) {
    const unsigned w = d.os == 2 ? 2 : 4;
    fstenv(c, d);
    for (unsigned i = 0; i < 8; i++) {
        const F80 v = st(c, i);
        wrM(c, d, 8, v.m, 7 * w + 10 * i);
        wrM(c, d, 2, v.se, 7 * w + 10 * i + 8);
    }
    fpuInit(c);
}
void frstor(Cpu& c, Dec& d) {
    const unsigned w = d.os == 2 ? 2 : 4;
    F80 regs[8];
    for (unsigned i = 0; i < 8; i++) {
        regs[i].m = rdM(c, d, 8, 7 * w + 10 * i);
        regs[i].se = (uint16_t)rdM(c, d, 2, 7 * w + 10 * i + 8);
    }
    fldenv(c, d);
    for (unsigned i = 0; i < 8; i++) st(c, i) = regs[i];
}
