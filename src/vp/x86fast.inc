// x86fast.inc - the decoded-instruction cache of the x86-64 interpreter.
// The common 64-bit-mode forms (MOV, the ALU group, TEST, INC / DEC, NOT /
// NEG, IMUL, LEA, MOVZX / MOVSX / MOVSXD, shifts by a constant or CL, PUSH /
// POP, CALL, RET, JMP (and both through a register or memory), Jcc, CMOVcc,
// SETcc, NOP, PAUSE; 16-bit operands for most) are decoded once, the first time they run, into a
// FastIns, kept in a table indexed by the instruction's linear address. The
// entry keeps the instruction's bytes; a later run checks them against the
// code page first, so rewritten code (and any change of the mapping, which
// clears the code page) falls back to the full decoder. Every other
// instruction, prefix (but REX, 66, FS, GS and the null segments) or mode goes
// the usual way.
// Part of class x86::Machine.

enum : uint8_t {
    FK_NONE = 0,  // looked at and not one of these: the full decoder
    FK_ALU_RM_R,  // rm = rm op reg (op 0-7 the ALU group, 8 MOV, 9 TEST)
    FK_ALU_R_RM,  // reg = reg op rm
    FK_ALU_RM_I,  // rm = rm op imm
    FK_MOV_R_I,   // reg = imm
    FK_LEA,
    FK_MOVZX,     // reg = zero-extended rm of size `src`
    FK_MOVSX,     // reg = sign-extended rm of size `src`
    FK_SHIFT,     // rm = rm shift imm (op: /0-/7), `src` 1: by CL
    FK_PUSH, FK_POP, FK_CALL, FK_RET, FK_JMP, FK_JCC, FK_CMOV, FK_NOP,
    FK_INCDEC,    // op 0 INC, 1 DEC
    FK_NOTNEG,    // op 2 NOT, 3 NEG
    FK_SETCC,     // op: the condition
    FK_IMUL,      // reg = reg * rm, or (src 1) rm * imm
    FK_CALLI, FK_JMPI,  // through a register or memory
};

// A ModRM operand: a register, or base + index << scale + disp (+ the next
// instruction's address when base is FR_RIP), with FS or GS's base.
static constexpr uint8_t FR_NONE = 16, FR_RIP = 17;

static uint64_t fRd(const Cpu& c, const FastIns& e, unsigned r, unsigned n) {
    if (n == 1) {
        if (!e.rex && r >= 4 && r < 8) return c.r[r - 4] >> 8 & 0xff;
        return c.r[r] & 0xff;
    }
    return c.r[r] & msk(n);
}
static void fWr(Cpu& c, const FastIns& e, unsigned r, unsigned n, uint64_t v) {
    switch (n) {
        case 1:
            if (!e.rex && r >= 4 && r < 8) c.r[r - 4] = (c.r[r - 4] & ~0xff00ull) | (v & 0xff) << 8;
            else c.r[r] = (c.r[r] & ~0xffull) | (v & 0xff);
            break;
        case 2: c.r[r] = (c.r[r] & ~0xffffull) | (v & 0xffff); break;
        case 4: c.r[r] = (uint32_t)v; break;
        default: c.r[r] = v; break;
    }
}
uint64_t fEaOff(const Cpu& c, const FastIns& e, uint64_t next) const {
    uint64_t a = (uint64_t)(int64_t)e.disp;
    if (e.base == FR_RIP) a += next;
    else if (e.base != FR_NONE) a += c.r[e.base];
    if (e.index != FR_NONE) a += c.r[e.index] << e.scale;
    return a;
}
uint64_t fLin(Cpu& c, const FastIns& e, uint64_t next) {
    const unsigned s = e.seg != SEG_NONE ? e.seg : (e.base == 4 || e.base == 5) ? SS : DS;
    return segLin(c, s, fEaOff(c, e, next), true);
}
uint64_t fRdRM(Cpu& c, const FastIns& e, unsigned n, uint64_t next) {
    return e.mem ? rdLin(c, fLin(c, e, next), n, c.cpl == 3) : fRd(c, e, e.rm, n);
}
void fWrRM(Cpu& c, const FastIns& e, unsigned n, uint64_t v, uint64_t next) {
    if (e.mem) wrLin(c, fLin(c, e, next), n, v, c.cpl == 3);
    else fWr(c, e, e.rm, n, v);
}

// Decodes the instruction at host bytes p (at most `room` of them in the
// page) into e; false when it is not one of the cached forms.
static bool fDecode(const uint8_t* p, unsigned room, FastIns& e) {
    unsigned k = 0;
    e.seg = SEG_NONE;
    e.rex = 0;
    bool o16 = false, nullSeg = false;
    for (;;) {
        if (k >= room || k >= 15) return false;
        const uint8_t b = p[k];
        if (b == 0x64) { e.seg = FS; k++; continue; }
        if (b == 0x65) { e.seg = GS; k++; continue; }
        if (b == 0x66) { o16 = true; k++; continue; }
        if (b == 0x2e || b == 0x3e || b == 0x26 || b == 0x36) { nullSeg = true; k++; continue; }  // no effect in 64-bit mode
        if (b == 0xf3 && k + 1 < room && p[k + 1] == 0x90) {  // PAUSE
            e.kind = FK_NOP;
            e.len = (uint8_t)(k + 2);
            return !o16 && !nullSeg && e.seg == SEG_NONE;
        }
        break;
    }
    if (nullSeg && e.seg != SEG_NONE) return false;  // which one is last: the full decoder
    if (k < room && (p[k] & 0xf0) == 0x40) e.rex = p[k++];
    if (k >= room) return false;
    const unsigned w = e.rex & 8 ? 8 : o16 ? 2 : 4;
    const unsigned iw = w == 2 ? 2 : 4;  // the size of a full immediate
    uint8_t op = p[k++];
    bool two = false;
    if (op == 0x0f) { if (k >= room) return false; op = p[k++]; two = true; }
    auto need = [&](unsigned n) { return k + n <= room && k + n <= 15; };
    auto modrm = [&]() -> bool {
        if (!need(1)) return false;
        const uint8_t m = p[k++];
        const unsigned mod = m >> 6;
        e.reg = (uint8_t)((m >> 3 & 7) | (e.rex & 4 ? 8 : 0));
        e.sub = (uint8_t)(m >> 3 & 7);
        unsigned rm = m & 7;
        if (mod == 3) { e.mem = false; e.rm = (uint8_t)(rm | (e.rex & 1 ? 8 : 0)); return true; }
        e.mem = true;
        e.index = FR_NONE;
        e.scale = 0;
        int32_t disp = 0;
        if (rm == 4) {
            if (!need(1)) return false;
            const uint8_t s = p[k++];
            e.scale = s >> 6;
            const unsigned idx = (s >> 3 & 7) | (e.rex & 2 ? 8 : 0);
            if (idx != 4) e.index = (uint8_t)idx;
            const unsigned base = s & 7;
            if (base == 5 && mod == 0) {
                e.base = FR_NONE;
                if (!need(4)) return false;
                memcpy(&disp, p + k, 4); k += 4;
            } else e.base = (uint8_t)(base | (e.rex & 1 ? 8 : 0));
        } else if (rm == 5 && mod == 0) {
            e.base = FR_RIP;
            if (!need(4)) return false;
            memcpy(&disp, p + k, 4); k += 4;
        } else e.base = (uint8_t)(rm | (e.rex & 1 ? 8 : 0));
        if (mod == 1) { if (!need(1)) return false; disp = (int8_t)p[k++]; }
        else if (mod == 2) { if (!need(4)) return false; memcpy(&disp, p + k, 4); k += 4; }
        e.disp = disp;
        return true;
    };
    auto imm = [&](unsigned n) -> bool {
        if (!need(n)) return false;
        int64_t v = 0;
        if (n == 1) v = (int8_t)p[k];
        else if (n == 2) { int16_t x; memcpy(&x, p + k, 2); v = x; }
        else if (n == 4) { int32_t x; memcpy(&x, p + k, 4); v = x; }
        else memcpy(&v, p + k, 8);
        e.imm = v;
        k += n;
        return true;
    };
    bool ok = false;
    if (!two) {
        if (op < 0x40 && (op & 7) <= 3) {
            // 00-3b: the ALU group, r/m forms
            e.op = op >> 3;
            e.n = op & 1 ? (uint8_t)w : 1;
            e.kind = (op & 2) ? FK_ALU_R_RM : FK_ALU_RM_R;
            ok = modrm();
        } else if (op < 0x40 && (op & 7) >= 4 && (op & 7) <= 5) {
            // 04-3d: the ALU group on AL / eAX and an immediate
            e.kind = FK_ALU_RM_I; e.op = op >> 3; e.mem = false; e.rm = 0;
            e.n = op & 1 ? (uint8_t)w : 1;
            ok = imm(e.n == 1 ? 1 : iw);
        } else if (op >= 0x50 && op <= 0x5f && !o16) {
            e.kind = op < 0x58 ? FK_PUSH : FK_POP;
            e.reg = (uint8_t)((op & 7) | (e.rex & 1 ? 8 : 0));
            ok = true;
        } else if (op == 0x63 && w == 8 && !o16) {
            e.kind = FK_MOVSX; e.src = 4; e.n = 8; ok = modrm();
        } else if (op == 0x69 || op == 0x6b) {
            e.kind = FK_IMUL; e.n = (uint8_t)w; e.src = 1;
            ok = modrm() && imm(op == 0x6b ? 1 : iw);
        } else if (op >= 0x70 && op <= 0x7f && !o16) {
            e.kind = FK_JCC; e.op = op & 15; ok = imm(1);
        } else if (op == 0x81 || op == 0x83) {
            e.kind = FK_ALU_RM_I; e.n = (uint8_t)w;
            ok = modrm() && imm(op == 0x81 ? iw : 1);
            e.op = e.sub;
        } else if (op == 0x80) {
            e.kind = FK_ALU_RM_I; e.n = 1;
            ok = modrm() && imm(1);
            e.op = e.sub;
        } else if (op == 0x84 || op == 0x85) {
            e.kind = FK_ALU_RM_R; e.op = 9; e.n = op & 1 ? (uint8_t)w : 1; ok = modrm();
        } else if (op >= 0x88 && op <= 0x8b) {
            e.kind = op & 2 ? FK_ALU_R_RM : FK_ALU_RM_R; e.op = 8; e.n = op & 1 ? (uint8_t)w : 1; ok = modrm();
        } else if (op == 0x8d && !o16) {
            e.kind = FK_LEA; e.n = (uint8_t)w; ok = modrm() && e.mem;
        } else if (op == 0x90 && !(e.rex & 1)) {
            e.kind = FK_NOP; ok = true;
        } else if (op == 0xa8 || op == 0xa9) {
            e.kind = FK_ALU_RM_I; e.op = 9; e.mem = false; e.rm = 0;
            e.n = op & 1 ? (uint8_t)w : 1;
            ok = imm(e.n == 1 ? 1 : iw);
        } else if (op >= 0xb8 && op <= 0xbf) {
            e.kind = FK_MOV_R_I; e.n = (uint8_t)w;
            e.reg = (uint8_t)((op & 7) | (e.rex & 1 ? 8 : 0));
            ok = imm(w);
            if (ok && w == 2) e.imm = (int64_t)(uint16_t)e.imm;
            if (ok && w == 4) e.imm = (int64_t)(uint32_t)e.imm;
        } else if (op == 0xc1 || op == 0xd1 || op == 0xd3) {
            e.kind = FK_SHIFT; e.n = (uint8_t)w;
            ok = modrm();
            e.op = e.sub;
            e.src = op == 0xd3;
            if (ok) { if (op == 0xc1) ok = imm(1); else e.imm = 1; }
        } else if (op == 0xc3 && !o16) {
            e.kind = FK_RET; ok = true;
        } else if (op == 0xc7) {
            e.kind = FK_ALU_RM_I; e.op = 8; e.n = (uint8_t)w;
            ok = modrm() && e.sub == 0 && imm(iw);
        } else if (op == 0xc6) {
            e.kind = FK_ALU_RM_I; e.op = 8; e.n = 1;
            ok = modrm() && e.sub == 0 && imm(1);
        } else if (op == 0xf6 || op == 0xf7) {
            e.n = op & 1 ? (uint8_t)w : 1;
            ok = modrm();
            if (ok && e.sub <= 1) { e.kind = FK_ALU_RM_I; e.op = 9; ok = imm(e.n == 1 ? 1 : iw); }
            else if (ok && (e.sub == 2 || e.sub == 3)) { e.kind = FK_NOTNEG; e.op = e.sub; }
            else ok = false;
        } else if (op == 0xfe || op == 0xff) {
            e.n = op & 1 ? (uint8_t)w : 1;
            ok = modrm();
            if (ok && e.sub <= 1) { e.kind = FK_INCDEC; e.op = e.sub; }
            else if (ok && op == 0xff && !o16 && (e.sub == 2 || e.sub == 4)) { e.kind = e.sub == 2 ? FK_CALLI : FK_JMPI; e.n = 8; }
            else ok = false;
        } else if ((op == 0xe8 || op == 0xe9) && !o16) {
            e.kind = op == 0xe8 ? FK_CALL : FK_JMP; ok = imm(4);
        } else if (op == 0xeb && !o16) {
            e.kind = FK_JMP; ok = imm(1);
        }
    } else {
        if (op >= 0x80 && op <= 0x8f && !o16) {
            e.kind = FK_JCC; e.op = op & 15; ok = imm(4);
        } else if (op >= 0x90 && op <= 0x9f) {
            e.kind = FK_SETCC; e.op = op & 15; e.n = 1; ok = modrm();
        } else if (op == 0xaf) {
            e.kind = FK_IMUL; e.n = (uint8_t)w; e.src = 0; ok = modrm();
        } else if (op >= 0x40 && op <= 0x4f && !o16) {
            e.kind = FK_CMOV; e.op = op & 15; e.n = (uint8_t)w; ok = modrm();
        } else if (op == 0xb6 || op == 0xb7 || op == 0xbe || op == 0xbf) {
            e.kind = op < 0xb8 ? FK_MOVZX : FK_MOVSX; e.n = (uint8_t)w; e.src = op & 1 ? 2 : 1; ok = modrm();
        } else if (op == 0x1f) {
            e.kind = FK_NOP; ok = modrm();
        }
    }
    if (!ok) return false;
    e.len = (uint8_t)k;
    return true;
}

static uint64_t fBytesMask(unsigned len) { return len >= 8 ? ~0ull : (1ull << (8 * len)) - 1; }

// Runs the cached instruction at rip if there is one: 1. 0: not in the
// cache (the full decoder runs it, then fastLearn); -1: a form the cache
// does not run (the full decoder, nothing to learn).
inline __attribute__((always_inline)) int fastStep(Cpu& c) {
    const uint64_t lin = c.rip;
    const uint64_t key = (lin >> 12) << 1 | (c.cpl == 3 ? 1 : 0);
    if (c.codeKey != key) {  // another code page: from the translation cache when it is there
        const Cpu::Fast& f = c.fastX[(lin >> 12) & (Cpu::FAST_N - 1)];
        if (f.key != key) return 0;
        c.codeHost = f.host;
        c.codeKey = key;
    }
    const unsigned off = (unsigned)(lin & 0xfff);
    if (off > 0x1000 - 16) return -1;
    FastIns& e = c.fastIns[(lin ^ (lin >> 11)) & (Cpu::FASTINS_N - 1)];
    if (e.lin != lin) return 0;
    const uint8_t* p = c.codeHost + off;
    uint64_t b0, b1;
    memcpy(&b0, p, 8);
    memcpy(&b1, p + 8, 8);
    if ((b0 & e.m0) != e.b0 || (b1 & e.m1) != e.b1) return 0;
    if (e.kind == FK_NONE) return -1;
    const uint64_t next = lin + e.len;
    c.intShadow = false;
    const uint64_t fl0 = c.fl;
    try {
        switch (e.kind) {
            case FK_ALU_RM_R: {
                const unsigned n = e.n;
                const uint64_t r = fRd(c, e, e.reg, n);
                if (e.op == 8) { fWrRM(c, e, n, r, next); break; }
                const uint64_t a = fRdRM(c, e, n, next);
                if (e.op == 9) { logic(c, a & r, n); break; }
                const uint64_t v = alu(c, e.op, a, r, n);
                if (e.op != 7) fWrRM(c, e, n, v, next);
                break;
            }
            case FK_ALU_R_RM: {
                const unsigned n = e.n;
                const uint64_t a = fRdRM(c, e, n, next);
                if (e.op == 8) { fWr(c, e, e.reg, n, a); break; }
                const uint64_t v = alu(c, e.op, fRd(c, e, e.reg, n), a, n);
                if (e.op != 7) fWr(c, e, e.reg, n, v);
                break;
            }
            case FK_ALU_RM_I: {
                const unsigned n = e.n;
                if (e.op == 9) { logic(c, fRdRM(c, e, n, next) & (uint64_t)e.imm, n); break; }
                if (e.op == 8) { fWrRM(c, e, n, (uint64_t)e.imm, next); break; }
                const uint64_t v = alu(c, e.op, fRdRM(c, e, n, next), (uint64_t)e.imm, n);
                if (e.op != 7) fWrRM(c, e, n, v, next);
                break;
            }
            case FK_MOV_R_I: fWr(c, e, e.reg, e.n, (uint64_t)e.imm); break;
            case FK_LEA: fWr(c, e, e.reg, e.n, fEaOff(c, e, next)); break;
            case FK_MOVZX: fWr(c, e, e.reg, e.n, fRdRM(c, e, e.src, next)); break;
            case FK_MOVSX: fWr(c, e, e.reg, e.n, (uint64_t)sext(fRdRM(c, e, e.src, next), e.src)); break;
            case FK_SHIFT: {
                const unsigned n = e.n;
                unsigned k = e.src ? (unsigned)(c.r[1] & 0xff) : (unsigned)(e.imm & 0xff);
                k &= n == 8 ? 63 : 31;
                const uint64_t v = fRdRM(c, e, n, next);
                if (!k) { if (!e.mem && n == 4) c.r[e.rm] = (uint32_t)c.r[e.rm]; break; }
                fWrRM(c, e, n, shift(c, e.op, v, k, n), next);
                break;
            }
            case FK_PUSH: {
                const uint64_t sp = c.r[4] - 8;
                wrLin(c, segLin(c, SS, sp, true), 8, c.r[e.reg], c.cpl == 3);
                c.r[4] = sp;
                break;
            }
            case FK_POP: {
                const uint64_t v = rdLin(c, segLin(c, SS, c.r[4], true), 8, c.cpl == 3);
                c.r[4] += 8;
                c.r[e.reg] = v;
                break;
            }
            case FK_CALL: {
                const uint64_t t = next + (uint64_t)e.imm;
                if ((uint64_t)((int64_t)(t << 16) >> 16) != t) faultE(X_GP, 0);
                const uint64_t sp = c.r[4] - 8;
                wrLin(c, segLin(c, SS, sp, true), 8, next, c.cpl == 3);
                c.r[4] = sp;
                c.rip = t;
                return 1;
            }
            case FK_RET: {
                const uint64_t t = rdLin(c, segLin(c, SS, c.r[4], true), 8, c.cpl == 3);
                if ((uint64_t)((int64_t)(t << 16) >> 16) != t) faultE(X_GP, 0);
                c.r[4] += 8;
                c.rip = t;
                return 1;
            }
            case FK_JMP: case FK_JCC: {
                if (e.kind == FK_JCC && !cond(c, e.op)) break;
                const uint64_t t = next + (uint64_t)e.imm;
                if ((uint64_t)((int64_t)(t << 16) >> 16) != t) faultE(X_GP, 0);
                c.rip = t;
                return 1;
            }
            case FK_CMOV: {
                const uint64_t v = fRdRM(c, e, e.n, next);
                if (cond(c, e.op)) fWr(c, e, e.reg, e.n, v);
                else if (e.n == 4) c.r[e.reg] = (uint32_t)c.r[e.reg];
                break;
            }
            case FK_INCDEC: {
                const uint64_t cf = c.fl & F_CF;
                const uint64_t v = fRdRM(c, e, e.n, next);
                const uint64_t r = e.op ? sub(c, v, 1, 0, e.n) : add(c, v, 1, 0, e.n);
                c.fl = (c.fl & ~F_CF) | cf;
                fWrRM(c, e, e.n, r, next);
                break;
            }
            case FK_NOTNEG: {
                const uint64_t v = fRdRM(c, e, e.n, next);
                if (e.op == 2) { fWrRM(c, e, e.n, ~v, next); break; }
                const uint64_t r = sub(c, 0, v, 0, e.n);
                if (v & msk(e.n)) c.fl |= F_CF; else c.fl &= ~F_CF;
                fWrRM(c, e, e.n, r, next);
                break;
            }
            case FK_SETCC: fWrRM(c, e, 1, cond(c, e.op) ? 1 : 0, next); break;
            case FK_IMUL: {
                const uint64_t v = fRdRM(c, e, e.n, next);
                fWr(c, e, e.reg, e.n, e.src ? imul2(c, v, (uint64_t)e.imm, e.n) : imul2(c, fRd(c, e, e.reg, e.n), v, e.n));
                break;
            }
            case FK_CALLI: case FK_JMPI: {
                const uint64_t t = fRdRM(c, e, 8, next);
                if ((uint64_t)((int64_t)(t << 16) >> 16) != t) faultE(X_GP, 0);
                if (e.kind == FK_CALLI) {
                    const uint64_t sp = c.r[4] - 8;
                    wrLin(c, segLin(c, SS, sp, true), 8, next, c.cpl == 3);
                    c.r[4] = sp;
                }
                c.rip = t;
                return 1;
            }
            default: break;  // FK_NOP
        }
    } catch (const Fault& f) {
        c.rip = lin;
        c.fl = fl0;
        raise(c, f.vec, f.hasErr, f.err, lin, false);
        return 1;
    }
    c.rip = next;
    return 1;
}

// After the full decoder ran the instruction at `lin` (64-bit mode): keep
// it in the cache, as a cached form or as FK_NONE.
void fastLearn(Cpu& c, uint64_t lin) {
    const uint64_t key = (lin >> 12) << 1 | (c.cpl == 3 ? 1 : 0);
    // the code page is the one the instruction came from, unless it ran a
    // jump to another page: then the next run learns it
    if (c.codeKey != key) return;
    const unsigned off = (unsigned)(lin & 0xfff);
    if (off > 0x1000 - 16) return;
    FastIns& e = c.fastIns[(lin ^ (lin >> 11)) & (Cpu::FASTINS_N - 1)];
    const uint8_t* p = c.codeHost + off;
    if (!fDecode(p, 0x1000 - off, e)) { e.kind = FK_NONE; e.len = 1; }
    memcpy(&e.b0, p, 8);
    memcpy(&e.b1, p + 8, 8);
    e.m0 = fBytesMask(e.len);
    e.m1 = e.len > 8 ? fBytesMask(e.len - 8) : 0;
    e.b0 &= e.m0;
    e.b1 &= e.m1;
    e.lin = lin;
}
