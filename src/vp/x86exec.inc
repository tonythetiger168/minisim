// x86exec.inc - the x86 decoder and the integer instructions (SDM vol. 2).
// Part of class x86::Machine (x86machine.hpp).

// ------------------------------------------------------------ decoding
struct Dec {
    uint64_t start = 0, ip = 0;  // the instruction's offset in CS; the next byte's
    unsigned len = 0;
    uint8_t os = 4, as = 8, seg = SEG_NONE, rex = 0, rep = 0;
    bool lock = false, p66 = false, m64 = false, ripSet = false;
    uint8_t mod = 0, reg = 0, rm = 0;
    bool mem = false, ripRel = false;
    uint64_t ea = 0;
    uint8_t eaSeg = DS;
    // VEX
    bool vex = false, vexW = false;
    uint8_t vvvv = 0, vl = 0, pp = 0, map = 1;
    // a VEX form run through the 128-bit code one lane at a time (x86avx.inc):
    // the lane (-1: none), the real destination, whether r/m is a vector
    // register to take the lane of, and whether r/m is a shift count (lane 0
    // for every lane)
    int8_t vlane = -1;
    uint8_t vdst = 0;
    bool vRm = false, vCnt = false;
    // immediate bytes after the ModRM operand not read yet (RIP-relative
    // operands are relative to the end of the instruction)
    uint8_t immLeft = 0;
    // the code page in host memory
    const uint8_t* page = nullptr;
    uint64_t pageLin = ~0ull;
};

static uint64_t msk(unsigned n) { return n >= 8 ? ~0ull : (1ull << (8 * n)) - 1; }
static uint64_t sbit(unsigned n) { return 1ull << (8 * n - 1); }
static int64_t sext(uint64_t v, unsigned n) { return n >= 8 ? (int64_t)v : (int64_t)(v << (64 - 8 * n)) >> (64 - 8 * n); }

inline __attribute__((always_inline)) uint8_t fb(Cpu& c, Dec& d) {
    uint64_t lin = c.sg[CS].base + d.ip;
    if (!d.m64) lin &= 0xffffffff;
    if (__builtin_expect((lin & ~0xfffull) == d.pageLin && d.len < 15, 1)) {
        d.ip++;
        d.len++;
        return d.page[lin & 0xfff];
    }
    return fbSlow(c, d, lin);
}
__attribute__((noinline)) uint8_t fbSlow(Cpu& c, Dec& d, uint64_t lin) {
    if (d.len >= 15) faultE(X_GP, 0);
    uint8_t b;
    const bool user = c.cpl == 3;
    const uint64_t key = (lin >> 12) << 1 | (user ? 1 : 0);
    if (c.codeKey == key) {
        d.page = c.codeHost;
    } else {
        Cpu::Fast& f = c.fastX[(lin >> 12) & (Cpu::FAST_N - 1)];
        if (f.key != key) {
            const uint64_t pa = xlate(c, lin, 2, user);
            fill(c, c.fastX, lin, user, pa, false);
            if (f.key != key) {  // not RAM: one byte at a time from the device
                b = (uint8_t)physRead(c, pa, 1);
                d.ip++;
                d.len++;
                return b;
            }
        }
        d.page = f.host;
        c.codeHost = f.host;
        c.codeKey = key;
    }
    d.pageLin = lin & ~0xfffull;
    b = d.page[lin & 0xfff];
    d.ip++;
    d.len++;
    return b;
}
uint64_t imm(Cpu& c, Dec& d, unsigned n) {
    uint64_t lin = c.sg[CS].base + d.ip;
    if (!d.m64) lin &= 0xffffffff;
    if ((lin & ~0xfffull) == d.pageLin && (lin & 0xfff) + n <= 0x1000 && d.len + n <= 15) {
        uint64_t v = 0;
        memcpy(&v, d.page + (lin & 0xfff), n);
        d.ip += n;
        d.len += n;
        return v;
    }
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++) v |= (uint64_t)fb(c, d) << 8 * i;
    return v;
}
// An immediate of the operand size, at most 4 bytes, sign-extended to 64 bits for 8-byte operands.
uint64_t immZ(Cpu& c, Dec& d) { return d.os == 2 ? imm(c, d, 2) : (uint64_t)(int64_t)(int32_t)imm(c, d, 4); }
uint64_t immB(Cpu& c, Dec& d) { return (uint64_t)(int64_t)(int8_t)fb(c, d); }

inline void modrm(Cpu& c, Dec& d) {
    modrm0(c, d);
    if (__builtin_expect(d.vlane >= 0, 0)) vexLane(c, d);
}
void modrm0(Cpu& c, Dec& d) {
    const uint8_t m = fb(c, d);
    d.mod = m >> 6;
    d.reg = (m >> 3 & 7) | (d.rex & 4 ? 8 : 0);
    const unsigned rm = m & 7;
    if (d.mod == 3) { d.mem = false; d.rm = (uint8_t)(rm | (d.rex & 1 ? 8 : 0)); return; }
    d.mem = true;
    d.eaSeg = DS;
    if (d.as == 2) {
        static const uint8_t b1[8] = {3, 3, 5, 5, 6, 7, 5, 3}, b2[8] = {6, 7, 6, 7, 0xff, 0xff, 0xff, 0xff};
        uint64_t ea = 0;
        if (d.mod == 0 && rm == 6) ea = imm(c, d, 2);
        else {
            ea = c.r[b1[rm]];
            if (b2[rm] != 0xff) ea += c.r[b2[rm]];
            if (rm == 2 || rm == 3 || rm == 6) d.eaSeg = SS;
            if (d.mod == 1) ea += immB(c, d);
            else if (d.mod == 2) ea += imm(c, d, 2);
        }
        d.ea = ea & 0xffff;
        d.ripRel = false;
        return;
    }
    uint64_t ea = 0;
    d.ripRel = false;
    if (rm == 4) {
        const uint8_t sib = fb(c, d);
        const unsigned sc = sib >> 6, idx = (sib >> 3 & 7) | (d.rex & 2 ? 8 : 0), base = (sib & 7) | (d.rex & 1 ? 8 : 0);
        if (idx != 4) ea = c.r[idx] << sc;
        if ((base & 7) == 5 && d.mod == 0) ea += immZ32(c, d);
        else {
            ea += c.r[base];
            if ((base & 7) == 4 || (base & 7) == 5) d.eaSeg = (base == 4 || base == 5) ? SS : DS;
        }
    } else if (rm == 5 && d.mod == 0) {
        ea = immZ32(c, d);
        if (d.m64) d.ripRel = true;
    } else {
        const unsigned b = rm | (d.rex & 1 ? 8 : 0);
        ea = c.r[b];
        if (b == 5 || b == 4) d.eaSeg = SS;
    }
    if (d.mod == 1) ea += immB(c, d);
    else if (d.mod == 2) ea += immZ32(c, d);
    d.ea = ea;
}
uint64_t immZ32(Cpu& c, Dec& d) { return (uint64_t)(int64_t)(int32_t)imm(c, d, 4); }

uint64_t segLin(Cpu& c, unsigned s, uint64_t off, bool m64) {
    if (m64) {
        const uint64_t l = (s == FS || s == GS) ? c.sg[s].base + off : off;
        if ((uint64_t)((int64_t)(l << 16) >> 16) != l) faultE(s == SS ? X_SS : X_GP, 0);
        return l;
    }
    return (uint32_t)(c.sg[s].base + off);
}
uint64_t eaOff(const Dec& d) const {
    uint64_t off = d.ea + (d.ripRel ? d.ip + d.immLeft : 0);
    if (d.as == 4) off = (uint32_t)off;
    else if (d.as == 2) off &= 0xffff;
    return off;
}
uint64_t linEa(Cpu& c, const Dec& d, uint64_t add = 0) {
    uint64_t off = d.ea + (d.ripRel ? d.ip + d.immLeft : 0) + add;
    if (d.as == 4) off = (uint32_t)off;
    else if (d.as == 2) off &= 0xffff;
    return segLin(c, d.seg != SEG_NONE ? d.seg : d.eaSeg, off, d.m64);
}
bool user(const Cpu& c) const { return c.cpl == 3; }
uint64_t rdM(Cpu& c, const Dec& d, unsigned n, uint64_t add = 0) { return rdLin(c, linEa(c, d, add), n, user(c)); }
void wrM(Cpu& c, const Dec& d, unsigned n, uint64_t v, uint64_t add = 0) { wrLin(c, linEa(c, d, add), n, v, user(c)); }

uint64_t greg(const Cpu& c, const Dec& d, unsigned r, unsigned n) const {
    if (n == 1) {
        if (!d.rex && r >= 4 && r < 8) return c.r[r - 4] >> 8 & 0xff;
        return c.r[r] & 0xff;
    }
    return c.r[r] & msk(n);
}
static void sreg(Cpu& c, const Dec& d, unsigned r, unsigned n, uint64_t v) {
    switch (n) {
        case 1:
            if (!d.rex && r >= 4 && r < 8) c.r[r - 4] = (c.r[r - 4] & ~0xff00ull) | (v & 0xff) << 8;
            else c.r[r] = (c.r[r] & ~0xffull) | (v & 0xff);
            break;
        case 2: c.r[r] = (c.r[r] & ~0xffffull) | (v & 0xffff); break;
        case 4: c.r[r] = (uint32_t)v; break;
        default: c.r[r] = v; break;
    }
}
uint64_t rdRM(Cpu& c, const Dec& d, unsigned n) { return d.mem ? rdM(c, d, n) : greg(c, d, d.rm, n); }
void wrRM(Cpu& c, const Dec& d, unsigned n, uint64_t v) {
    if (d.mem) wrM(c, d, n, v);
    else sreg(c, d, d.rm, n, v);
}

// ------------------------------------------------------------- flags
static bool parity(uint64_t v) { return !__builtin_parity((unsigned)(v & 0xff)); }
static void szp(Cpu& c, uint64_t r, unsigned n) {
    r &= msk(n);
    c.fl &= ~(F_SF | F_ZF | F_PF);
    if (!r) c.fl |= F_ZF;
    if (r & sbit(n)) c.fl |= F_SF;
    if (parity(r)) c.fl |= F_PF;
}
// The arithmetic flags, by operand size N (in bytes) known at compile time.
template <unsigned N> static uint64_t fszp(uint64_t r) {
    uint64_t f = 0;
    if (!r) f |= F_ZF;
    if (r >> (8 * N - 1) & 1) f |= F_SF;
    if (!__builtin_parity((unsigned)(r & 0xff))) f |= F_PF;
    return f;
}
template <unsigned N> static inline uint64_t addN(Cpu& c, uint64_t a, uint64_t b, unsigned ci) {
    constexpr uint64_t m = N >= 8 ? ~0ull : (1ull << (8 * N)) - 1;
    a &= m;
    b &= m;
    uint64_t r, cf;
    if constexpr (N == 8) {
        unsigned long long t;
        const bool c1 = __builtin_add_overflow(a, b, &t);
        const bool c2 = __builtin_add_overflow(t, (unsigned long long)ci, &t);
        r = t;
        cf = c1 | c2;
    } else {
        const uint64_t w = a + b + ci;
        r = w & m;
        cf = w >> (8 * N) & 1;
    }
    c.fl = (c.fl & ~F_ARITH) | cf | ((((a ^ r) & (b ^ r)) >> (8 * N - 1) & 1) << 11) | ((a ^ b ^ r) & 0x10) | fszp<N>(r);
    return r;
}
template <unsigned N> static inline uint64_t subN(Cpu& c, uint64_t a, uint64_t b, unsigned ci) {
    constexpr uint64_t m = N >= 8 ? ~0ull : (1ull << (8 * N)) - 1;
    a &= m;
    b &= m;
    const uint64_t r = (a - b - ci) & m;
    const uint64_t cf = N == 8 ? (a < b || (ci && a == b)) : ((a - b - ci) >> (8 * N) & 1);
    c.fl = (c.fl & ~F_ARITH) | cf | ((((a ^ b) & (a ^ r)) >> (8 * N - 1) & 1) << 11) | ((a ^ b ^ r) & 0x10) | fszp<N>(r);
    return r;
}
template <unsigned N> static inline uint64_t logicN(Cpu& c, uint64_t r) {
    constexpr uint64_t m = N >= 8 ? ~0ull : (1ull << (8 * N)) - 1;
    r &= m;
    c.fl = (c.fl & ~F_ARITH) | fszp<N>(r);
    return r;
}
template <unsigned N> static inline uint64_t aluN(Cpu& c, unsigned op, uint64_t a, uint64_t b) {
    switch (op & 7) {
        case 0: return addN<N>(c, a, b, 0);
        case 1: return logicN<N>(c, a | b);
        case 2: return addN<N>(c, a, b, c.fl & F_CF ? 1 : 0);
        case 3: return subN<N>(c, a, b, c.fl & F_CF ? 1 : 0);
        case 4: return logicN<N>(c, a & b);
        case 5: return subN<N>(c, a, b, 0);
        case 6: return logicN<N>(c, a ^ b);
        default: return subN<N>(c, a, b, 0);
    }
}
static uint64_t add(Cpu& c, uint64_t a, uint64_t b, unsigned ci, unsigned n) {
    switch (n) { case 1: return addN<1>(c, a, b, ci); case 2: return addN<2>(c, a, b, ci); case 4: return addN<4>(c, a, b, ci); default: return addN<8>(c, a, b, ci); }
}
static uint64_t sub(Cpu& c, uint64_t a, uint64_t b, unsigned ci, unsigned n) {
    switch (n) { case 1: return subN<1>(c, a, b, ci); case 2: return subN<2>(c, a, b, ci); case 4: return subN<4>(c, a, b, ci); default: return subN<8>(c, a, b, ci); }
}
static uint64_t logic(Cpu& c, uint64_t r, unsigned n) {
    switch (n) { case 1: return logicN<1>(c, r); case 2: return logicN<2>(c, r); case 4: return logicN<4>(c, r); default: return logicN<8>(c, r); }
}
static uint64_t alu(Cpu& c, unsigned op, uint64_t a, uint64_t b, unsigned n) {
    switch (n) { case 1: return aluN<1>(c, op, a, b); case 2: return aluN<2>(c, op, a, b); case 4: return aluN<4>(c, op, a, b); default: return aluN<8>(c, op, a, b); }
}
static bool cond(const Cpu& c, unsigned cc) {
    const uint64_t f = c.fl;
    bool r;
    switch (cc >> 1) {
        case 0: r = f & F_OF; break;
        case 1: r = f & F_CF; break;
        case 2: r = f & F_ZF; break;
        case 3: r = f & (F_CF | F_ZF); break;
        case 4: r = f & F_SF; break;
        case 5: r = f & F_PF; break;
        case 6: r = !(f & F_SF) != !(f & F_OF); break;
        default: r = (f & F_ZF) || (!(f & F_SF) != !(f & F_OF)); break;
    }
    return (cc & 1) ? !r : r;
}

// Shifts and rotates (group 2): op /0 ROL .. /7 SAR, count already masked.
static uint64_t shift(Cpu& c, unsigned op, uint64_t v, unsigned cnt, unsigned n) {
    const unsigned bits = 8 * n;
    const uint64_t m = msk(n);
    v &= m;
    if (!cnt) return v;
    uint64_t r = v;
    switch (op & 7) {
        case 0: {  // ROL
            const unsigned k = cnt % bits;
            r = k ? ((v << k) | (v >> (bits - k))) & m : v;
            c.fl = (c.fl & ~(F_CF | F_OF)) | (r & 1 ? F_CF : 0);
            if (((r >> (bits - 1)) ^ r) & 1) c.fl |= F_OF;
            return r;
        }
        case 1: {  // ROR
            const unsigned k = cnt % bits;
            r = k ? ((v >> k) | (v << (bits - k))) & m : v;
            c.fl = (c.fl & ~(F_CF | F_OF)) | (r >> (bits - 1) & 1 ? F_CF : 0);
            if ((r >> (bits - 1) ^ r >> (bits - 2)) & 1) c.fl |= F_OF;
            return r;
        }
        case 2: {  // RCL
            const unsigned k = cnt % (bits + 1);
            unsigned cf = c.fl & F_CF ? 1 : 0;
            for (unsigned i = 0; i < k; i++) {
                const unsigned out = (unsigned)(r >> (bits - 1) & 1);
                r = ((r << 1) | cf) & m;
                cf = out;
            }
            c.fl = (c.fl & ~(F_CF | F_OF)) | (cf ? F_CF : 0);
            if (((r >> (bits - 1)) & 1) ^ cf) c.fl |= F_OF;
            return r;
        }
        case 3: {  // RCR
            const unsigned k = cnt % (bits + 1);
            unsigned cf = c.fl & F_CF ? 1 : 0;
            const bool of = ((v >> (bits - 1)) & 1) ^ cf;
            for (unsigned i = 0; i < k; i++) {
                const unsigned out = (unsigned)(r & 1);
                r = (r >> 1) | ((uint64_t)cf << (bits - 1));
                cf = out;
            }
            c.fl = (c.fl & ~(F_CF | F_OF)) | (cf ? F_CF : 0) | (of ? F_OF : 0);
            return r;
        }
        case 4: case 6: {  // SHL
            const unsigned cf = cnt <= bits ? (unsigned)(v >> (bits - cnt) & 1) : 0;
            r = cnt >= bits ? 0 : (v << cnt) & m;
            logic(c, r, n);
            if (cf) c.fl |= F_CF;
            if (((r >> (bits - 1)) & 1) ^ cf) c.fl |= F_OF;
            return r;
        }
        case 5: {  // SHR
            const unsigned cf = cnt <= bits ? (unsigned)(v >> (cnt - 1) & 1) : 0;
            r = cnt >= bits ? 0 : v >> cnt;
            logic(c, r, n);
            if (cf) c.fl |= F_CF;
            if (cnt == 1 && (v >> (bits - 1) & 1)) c.fl |= F_OF;
            return r;
        }
        default: {  // SAR
            const int64_t s = sext(v, n);
            const unsigned k = std::min(cnt, bits - 1 + 1);
            const unsigned cf = (unsigned)((k >= 64 ? (s < 0) : (s >> (k - 1))) & 1);
            r = (uint64_t)(k >= 64 ? (s < 0 ? -1 : 0) : (s >> std::min(k, 63u))) & m;
            logic(c, r, n);
            if (cf) c.fl |= F_CF;
            return r;
        }
    }
}

// ------------------------------------------------------------ the stack
unsigned stackMask(const Cpu& c, bool m64) const { return m64 ? 0 : c.sg[SS].D() ? 32 : 16; }
void push(Cpu& c, const Dec& d, uint64_t v, unsigned n) {
    if (d.m64) {
        const uint64_t sp = c.r[4] - n;
        wrLin(c, segLin(c, SS, sp, true), n, v, user(c));
        c.r[4] = sp;
        return;
    }
    const uint64_t mask = c.sg[SS].D() ? 0xffffffffull : 0xffff;
    const uint64_t sp = (c.r[4] - n) & mask;
    wrLin(c, (uint32_t)(c.sg[SS].base + sp), n, v, user(c));
    c.r[4] = (c.r[4] & ~mask) | sp;
}
// Reads the value `off` bytes above the top of the stack.
uint64_t peek(Cpu& c, const Dec& d, unsigned n, uint64_t off = 0) {
    if (d.m64) return rdLin(c, segLin(c, SS, c.r[4] + off, true), n, user(c));
    const uint64_t mask = c.sg[SS].D() ? 0xffffffffull : 0xffff;
    return rdLin(c, (uint32_t)(c.sg[SS].base + ((c.r[4] + off) & mask)), n, user(c));
}
void spAdd(Cpu& c, const Dec& d, uint64_t k) {
    if (d.m64) { c.r[4] += k; return; }
    const uint64_t mask = c.sg[SS].D() ? 0xffffffffull : 0xffff;
    c.r[4] = (c.r[4] & ~mask) | ((c.r[4] + k) & mask);
}
uint64_t pop(Cpu& c, const Dec& d, unsigned n) {
    const uint64_t v = peek(c, d, n);
    spAdd(c, d, n);
    return v;
}
// The operand size of a push or a pop.
static unsigned stackOs(const Dec& d) { return d.m64 ? (d.p66 ? 2 : 8) : d.os; }

void jump(Cpu& c, Dec& d, uint64_t t) {
    if (d.m64) {
        if ((uint64_t)((int64_t)(t << 16) >> 16) != t) faultE(X_GP, 0);
        c.rip = t;
    } else c.rip = d.os == 2 ? (t & 0xffff) : (uint32_t)t;
    d.ripSet = true;
}

// Flags written by POPF / IRET, as the privilege allows.
void writeFlags(Cpu& c, uint64_t v, unsigned n) {
    uint64_t mask = F_ARITH | F_TF | F_DF | F_NT | F_AC | F_ID;
    if (n == 2) mask &= 0xffff;
    const unsigned iopl = (unsigned)(c.fl >> 12 & 3);
    if (c.cpl == 0 || !c.pm()) mask |= F_IOPL;
    if (c.cpl <= iopl || !c.pm()) mask |= F_IF;
    if (n == 2) mask &= 0xffff;
    const bool wasIf = c.fl & F_IF;
    c.fl = (c.fl & ~mask) | (v & mask) | 2;
    if (!wasIf && (c.fl & F_IF)) c.pending = true;
}

// ------------------------------------------------------------ the step
// One instruction: from the decoded-instruction cache when it is there.
inline __attribute__((always_inline)) void step(Cpu& c) {
    int cached = 0;
    if (fastOn && c.long64() && !(c.fl & F_TF)) {
        cached = fastStep(c);
        if (cached > 0) return;
    }
    stepFull(c, cached);
}
// One instruction through the full decoder; `cached` 0: then into the cache.
__attribute__((noinline)) void stepFull(Cpu& c, int cached) {
    Dec d;
    d.start = d.ip = c.rip;
    d.m64 = c.long64();
    const bool big = d.m64 || c.sg[CS].D();
    d.os = big ? 4 : 2;
    d.as = d.m64 ? 8 : big ? 4 : 2;
    if ((c.codeKey & 1) == (c.cpl == 3 ? 1u : 0u)) { d.page = c.codeHost; d.pageLin = c.codeKey >> 1 << 12; }
    c.intShadow = false;
    const uint64_t fl0 = c.fl;  // a fault leaves the flags as they were
    try {
        exec(c, d);
        if (!d.ripSet) c.rip = d.m64 ? d.ip : big ? (uint32_t)d.ip : (d.ip & 0xffff);
        if (cached == 0 && fastOn && d.m64) fastLearn(c, d.start);
    } catch (const Fault& f) {
        c.rip = d.start;
        c.fl = fl0;
        raise(c, f.vec, f.hasErr, f.err, d.start, false);
    }
}

void undefinedOp(Cpu& c, const Dec& d) {
    if (undefReports < 20 && !quiet) {
        undefReports++;
        char b[160];
        snprintf(b, sizeof b, "mvplat: x86 processor %u: undefined instruction at %llx (cpl %u):", c.id,
                 (unsigned long long)(c.sg[CS].base + d.start), c.cpl);
        std::string s = b;
        Dec e;
        e.m64 = d.m64;
        e.ip = d.start;
        for (unsigned i = 0; i < 12; i++) {
            try { snprintf(b, sizeof b, " %02x", fb(c, e)); s += b; } catch (const Fault&) { break; }
        }
        std::cerr << s << "\n";
    }
    fault(X_UD);
}

// ----------------------------------------------------- string instructions
// One iteration's addresses: rSI (with the segment override) and rDI (ES).
uint64_t strSi(Cpu& c, const Dec& d) {
    const uint64_t off = d.as == 8 ? c.r[6] : d.as == 4 ? (uint32_t)c.r[6] : (c.r[6] & 0xffff);
    return segLin(c, d.seg != SEG_NONE ? d.seg : DS, off, d.m64);
}
uint64_t strDi(Cpu& c, const Dec& d) {
    const uint64_t off = d.as == 8 ? c.r[7] : d.as == 4 ? (uint32_t)c.r[7] : (c.r[7] & 0xffff);
    return segLin(c, ES, off, d.m64);
}
static void strAdv(Cpu& c, const Dec& d, unsigned r, int64_t k) {
    if (d.as == 8) c.r[r] += k;
    else if (d.as == 4) c.r[r] = (uint32_t)(c.r[r] + k);
    else c.r[r] = (c.r[r] & ~0xffffull) | ((c.r[r] + k) & 0xffff);
}
uint64_t cnt(const Cpu& c, const Dec& d) const { return d.as == 8 ? c.r[1] : d.as == 4 ? (uint32_t)c.r[1] : (c.r[1] & 0xffff); }
void cntSet(Cpu& c, const Dec& d, uint64_t v) {
    if (d.as == 8) c.r[1] = v;
    else if (d.as == 4) c.r[1] = (uint32_t)v;
    else c.r[1] = (c.r[1] & ~0xffffull) | (v & 0xffff);
}
// A host pointer to [lin, lin+n) for a fast copy, when it is plain RAM in one page.
uint8_t* fastSpan(Cpu& c, uint64_t lin, unsigned n, bool write) {
    if ((lin & 0xfff) + n > 0x1000) return nullptr;
    const bool u = user(c);
    Cpu::Fast* t = write ? c.fastW : c.fastR;
    Cpu::Fast& f = t[(lin >> 12) & (Cpu::FAST_N - 1)];
    const uint64_t key = (lin >> 12) << 1 | (u ? 1 : 0);
    if (f.key != key) {
        const uint64_t pa = xlate(c, lin, write ? 1 : 0, u);
        fill(c, t, lin, u, pa, write);
        if (f.key != key) return nullptr;
    }
    return f.host + (lin & 0xfff);
}

// MOVS, STOS, LODS, CMPS, SCAS, INS, OUTS. op is the opcode.
void stringOp(Cpu& c, Dec& d, uint8_t op) {
    const unsigned n = (op & 1) ? d.os : 1;
    const int64_t step = (c.fl & F_DF) ? -(int64_t)n : (int64_t)n;
    const bool rep = d.rep != 0;
    const bool cmp = op == 0xa6 || op == 0xa7 || op == 0xae || op == 0xaf;
    uint64_t left = rep ? cnt(c, d) : 1;
    if (!left) return;
    unsigned budget = 1 << 16;
    while (left && budget) {
        // bulk: forward MOVS / STOS in RAM, by page
        if (rep && !(c.fl & F_DF) && (op == 0xa4 || op == 0xa5 || op == 0xaa || op == 0xab) && left > 1) {
            const uint64_t di = strDi(c, d);
            uint64_t k = std::min<uint64_t>(left, (0x1000 - (di & 0xfff)) / n);
            uint64_t si = 0;
            if (op <= 0xa5) { si = strSi(c, d); k = std::min<uint64_t>(k, (0x1000 - (si & 0xfff)) / n); }
            if (k >= 2) {
                uint8_t* dp = fastSpan(c, di, (unsigned)(k * n), true);
                const uint8_t* sp = op <= 0xa5 ? fastSpan(c, si, (unsigned)(k * n), false) : nullptr;
                if (dp && (op > 0xa5 || sp)) {
                    if (op <= 0xa5) memmove(dp, sp, k * n);
                    else {
                        const uint64_t v = c.r[0];
                        if (n == 1) memset(dp, (int)(v & 0xff), k);
                        else for (uint64_t i = 0; i < k; i++) memcpy(dp + i * n, &v, n);
                    }
                    if (op <= 0xa5) strAdv(c, d, 6, (int64_t)(k * n));
                    strAdv(c, d, 7, (int64_t)(k * n));
                    left -= k;
                    cntSet(c, d, left);
                    budget = budget > k ? budget - (unsigned)k : 0;
                    continue;
                }
            }
        }
        switch (op) {
            case 0xa4: case 0xa5: { uint64_t v = rdLin(c, strSi(c, d), n, user(c)); wrLin(c, strDi(c, d), n, v, user(c)); strAdv(c, d, 6, step); strAdv(c, d, 7, step); break; }
            case 0xaa: case 0xab: wrLin(c, strDi(c, d), n, c.r[0], user(c)); strAdv(c, d, 7, step); break;
            case 0xac: case 0xad: sreg(c, d, 0, n, rdLin(c, strSi(c, d), n, user(c))); strAdv(c, d, 6, step); break;
            case 0xa6: case 0xa7: { uint64_t a = rdLin(c, strSi(c, d), n, user(c)), b = rdLin(c, strDi(c, d), n, user(c)); sub(c, a, b, 0, n); strAdv(c, d, 6, step); strAdv(c, d, 7, step); break; }
            case 0xae: case 0xaf: { uint64_t b = rdLin(c, strDi(c, d), n, user(c)); sub(c, c.r[0], b, 0, n); strAdv(c, d, 7, step); break; }
            case 0x6c: case 0x6d: { ioCheck(c, (unsigned)(c.r[2] & 0xffff), n); uint64_t v = portIn(c, (unsigned)(c.r[2] & 0xffff), n); wrLin(c, strDi(c, d), n, v, user(c)); strAdv(c, d, 7, step); break; }
            case 0x6e: case 0x6f: { ioCheck(c, (unsigned)(c.r[2] & 0xffff), n); uint64_t v = rdLin(c, strSi(c, d), n, user(c)); portOut(c, (unsigned)(c.r[2] & 0xffff), n, v); strAdv(c, d, 6, step); break; }
        }
        left--;
        budget--;
        if (rep) {
            cntSet(c, d, left);
            if (cmp) {
                const bool zf = c.fl & F_ZF;
                if ((d.rep == 0xf3 && !zf) || (d.rep == 0xf2 && zf)) return;
            }
        }
    }
    if (rep && left) { c.rip = d.start; d.ripSet = true; }  // more to do: the instruction runs again
}

// The I/O permission check (IOPL, then the TSS's bitmap).
void ioCheck(Cpu& c, unsigned port, unsigned n) {
    if (!c.pm() || (c.cpl <= (c.fl >> 12 & 3) && !(c.fl & F_VM))) return;
    if ((c.tr.attr & 0xf) != 0xb && (c.tr.attr & 0xf) != 9) faultE(X_GP, 0);
    if (c.tr.limit < 0x67) faultE(X_GP, 0);
    const uint16_t mapBase = (uint16_t)rdSys(c, c.tr.base + 0x66, 2);
    const uint32_t at = mapBase + port / 8;
    if (at + 1 > c.tr.limit) faultE(X_GP, 0);
    const uint16_t bits = (uint16_t)rdSys(c, c.tr.base + at, 2);
    if ((bits >> (port & 7)) & ((1u << n) - 1)) faultE(X_GP, 0);
}

// ---------------------------------------------------- multiply, divide
void mulOp(Cpu& c, const Dec& d, unsigned op, uint64_t src, unsigned n) {
    const uint64_t m = msk(n);
    if (op == 4) {  // MUL
        const u128 p = (u128)(c.r[0] & m) * (src & m);
        uint64_t lo = (uint64_t)p & m, hi = n == 8 ? (uint64_t)(p >> 64) : (uint64_t)(p >> (8 * n)) & m;
        if (n == 1) sreg(c, d, 0, 2, lo | hi << 8);
        else { sreg(c, d, 0, n, lo); sreg(c, d, 2, n, hi); }
        c.fl &= ~(F_CF | F_OF);
        if (hi) c.fl |= F_CF | F_OF;
        szp(c, lo, n);
        c.fl &= ~F_AF;
        return;
    }
    if (op == 5) {  // IMUL
        const __int128 p = (__int128)sext(c.r[0], n) * sext(src, n);
        const uint64_t lo = (uint64_t)p & m;
        const uint64_t hi = n == 8 ? (uint64_t)(p >> 64) : (uint64_t)(p >> (8 * n)) & m;
        if (n == 1) sreg(c, d, 0, 2, lo | hi << 8);
        else { sreg(c, d, 0, n, lo); sreg(c, d, 2, n, hi); }
        c.fl &= ~(F_CF | F_OF);
        if (p != (__int128)sext(lo, n)) c.fl |= F_CF | F_OF;
        szp(c, lo, n);
        c.fl &= ~F_AF;
        return;
    }
    // DIV / IDIV
    if (!(src & m)) fault(X_DE);
    if (op == 6) {
        u128 num = n == 1 ? (c.r[0] & 0xffff) : ((u128)(c.r[2] & m) << (8 * n)) | (c.r[0] & m);
        const u128 q = num / (src & m), r = num % (src & m);
        if (q > m) fault(X_DE);
        if (n == 1) sreg(c, d, 0, 2, (uint64_t)q | (uint64_t)r << 8);
        else { sreg(c, d, 0, n, (uint64_t)q); sreg(c, d, 2, n, (uint64_t)r); }
    } else {
        __int128 num;
        if (n == 1) num = (int16_t)(c.r[0] & 0xffff);
        else if (n == 8) num = (__int128)(((u128)c.r[2] << 64) | c.r[0]);
        else num = (__int128)sext(((c.r[2] & m) << (8 * n)) | (c.r[0] & m), 2 * n);
        const __int128 dv = sext(src, n);
        if (dv == -1 && n == 8 && num == -((__int128)1 << 127)) fault(X_DE);
        const __int128 q = num / dv, r = num % dv;
        const __int128 lim = (__int128)1 << (8 * n - 1);
        if (q >= lim || q < -lim) fault(X_DE);
        if (n == 1) sreg(c, d, 0, 2, ((uint64_t)q & 0xff) | ((uint64_t)r & 0xff) << 8);
        else { sreg(c, d, 0, n, (uint64_t)q); sreg(c, d, 2, n, (uint64_t)r); }
    }
}
uint64_t imul2(Cpu& c, uint64_t a, uint64_t b, unsigned n) {
    const __int128 p = (__int128)sext(a, n) * sext(b, n);
    const uint64_t r = (uint64_t)p & msk(n);
    c.fl &= ~(F_CF | F_OF);
    if (p != (__int128)sext(r, n)) c.fl |= F_CF | F_OF;
    szp(c, r, n);
    c.fl &= ~F_AF;
    return r;
}

// ------------------------------------------------------------ execute
void exec(Cpu& c, Dec& d) {
    uint8_t b;
    const uint8_t os0 = d.os, as0 = d.as;
    for (;;) {
        b = fb(c, d);
        switch (b) {
            case 0x66: d.p66 = true; d.os = d.m64 ? 2 : (os0 == 4 ? 2 : 4); d.rex = 0; continue;
            case 0x67: d.as = d.m64 ? 4 : (as0 == 4 ? 2 : 4); d.rex = 0; continue;
            case 0x26: d.seg = ES; d.rex = 0; continue;
            case 0x2e: d.seg = d.m64 ? SEG_NONE : CS; d.rex = 0; continue;
            case 0x36: d.seg = d.m64 ? SEG_NONE : SS; d.rex = 0; continue;
            case 0x3e: d.seg = d.m64 ? SEG_NONE : DS; d.rex = 0; continue;
            case 0x64: d.seg = FS; d.rex = 0; continue;
            case 0x65: d.seg = GS; d.rex = 0; continue;
            case 0xf0: d.lock = true; d.rex = 0; continue;
            case 0xf2: case 0xf3: d.rep = b; d.rex = 0; continue;
            default: break;
        }
        if (d.m64 && (b & 0xf0) == 0x40) { d.rex = b; continue; }
        break;
    }
    if (d.m64 && d.seg == ES) d.seg = SEG_NONE;
    if (d.rex & 8) d.os = 8;
    const unsigned os = d.os;
    switch (b) {
        // ALU
        case 0x00: case 0x08: case 0x10: case 0x18: case 0x20: case 0x28: case 0x30: case 0x38:
        case 0x01: case 0x09: case 0x11: case 0x19: case 0x21: case 0x29: case 0x31: case 0x39: {
            const unsigned n = b & 1 ? os : 1, op = b >> 3;
            modrm(c, d);
            if (d.mem && d.lock && op != 7) { lockedAlu(c, d, op, greg(c, d, d.reg, n), n); return; }
            const uint64_t r = alu(c, op, rdRM(c, d, n), greg(c, d, d.reg, n), n);
            if (op != 7) wrRM(c, d, n, r);
            return;
        }
        case 0x02: case 0x0a: case 0x12: case 0x1a: case 0x22: case 0x2a: case 0x32: case 0x3a:
        case 0x03: case 0x0b: case 0x13: case 0x1b: case 0x23: case 0x2b: case 0x33: case 0x3b: {
            const unsigned n = b & 1 ? os : 1, op = b >> 3;
            modrm(c, d);
            const uint64_t r = alu(c, op, greg(c, d, d.reg, n), rdRM(c, d, n), n);
            if (op != 7) sreg(c, d, d.reg, n, r);
            return;
        }
        case 0x04: case 0x0c: case 0x14: case 0x1c: case 0x24: case 0x2c: case 0x34: case 0x3c: {
            const uint64_t r = alu(c, b >> 3, c.r[0], fb(c, d), 1);
            if ((b >> 3) != 7) sreg(c, d, 0, 1, r);
            return;
        }
        case 0x05: case 0x0d: case 0x15: case 0x1d: case 0x25: case 0x2d: case 0x35: case 0x3d: {
            const uint64_t r = alu(c, b >> 3, c.r[0], immZ(c, d), os);
            if ((b >> 3) != 7) sreg(c, d, 0, os, r);
            return;
        }
        case 0x06: case 0x0e: case 0x16: case 0x1e:
            if (d.m64) undefinedOp(c, d);
            push(c, d, c.sg[b >> 3].sel, d.os);
            return;
        case 0x07: case 0x17: case 0x1f: {
            if (d.m64) undefinedOp(c, d);
            const uint16_t v = (uint16_t)peek(c, d, d.os);
            loadSeg(c, b >> 3, v);
            spAdd(c, d, d.os);
            if (b == 0x17) c.intShadow = true;
            return;
        }
        case 0x0f: exec0f(c, d); return;
        case 0x27: case 0x2f: case 0x37: case 0x3f: if (d.m64) undefinedOp(c, d); bcdAdjust(c, d, b); return;
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: {
            const uint64_t cf = c.fl & F_CF;
            sreg(c, d, b & 7, os, add(c, c.r[b & 7], 1, 0, os));
            c.fl = (c.fl & ~F_CF) | cf;
            return;
        }
        case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f: {
            const uint64_t cf = c.fl & F_CF;
            sreg(c, d, b & 7, os, sub(c, c.r[b & 7], 1, 0, os));
            c.fl = (c.fl & ~F_CF) | cf;
            return;
        }
        case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: {
            const unsigned r = (b & 7) | (d.rex & 1 ? 8 : 0), n = stackOs(d);
            push(c, d, c.r[r] & msk(n), n);
            return;
        }
        case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f: {
            const unsigned r = (b & 7) | (d.rex & 1 ? 8 : 0), n = stackOs(d);
            const uint64_t v = pop(c, d, n);
            sreg(c, d, r, n, v);
            return;
        }
        case 0x60: {  // PUSHA
            if (d.m64) undefinedOp(c, d);
            const uint64_t sp = c.r[4];
            for (unsigned r = 0; r < 8; r++) push(c, d, r == 4 ? sp : c.r[r], os);
            return;
        }
        case 0x61: {  // POPA
            if (d.m64) undefinedOp(c, d);
            for (int r = 7; r >= 0; r--) {
                const uint64_t v = pop(c, d, os);
                if (r != 4) sreg(c, d, (unsigned)r, os, v);
            }
            return;
        }
        case 0x63:
            if (d.m64) {  // MOVSXD
                modrm(c, d);
                const uint64_t v = rdRM(c, d, os == 8 ? 4 : os);
                sreg(c, d, d.reg, os, os == 8 ? (uint64_t)(int64_t)(int32_t)v : v);
                return;
            }
            undefinedOp(c, d);
        case 0x68: { const uint64_t v = immZ(c, d); push(c, d, v, stackOs(d)); return; }
        case 0x6a: { const uint64_t v = immB(c, d); push(c, d, v, stackOs(d)); return; }
        case 0x69: case 0x6b: {
            modrm(c, d);
            const uint64_t i = b == 0x69 ? immZ(c, d) : immB(c, d);
            sreg(c, d, d.reg, os, imul2(c, rdRM(c, d, os), i, os));
            return;
        }
        case 0x6c: case 0x6d: case 0x6e: case 0x6f: stringOp(c, d, b); return;
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f: {
            const uint64_t r = immB(c, d);
            if (cond(c, b & 15)) jump(c, d, d.ip + r);
            return;
        }
        case 0x80: case 0x81: case 0x82: case 0x83: {
            if (b == 0x82 && d.m64) undefinedOp(c, d);
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            const uint64_t i = b == 0x81 ? immZ(c, d) : immB(c, d);
            const unsigned op = d.reg & 7;
            if (d.mem && d.lock && op != 7) { lockedAlu(c, d, op, i, n); return; }
            const uint64_t r = alu(c, op, rdRM(c, d, n), i, n);
            if (op != 7) wrRM(c, d, n, r);
            return;
        }
        case 0x84: case 0x85: {
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            logic(c, rdRM(c, d, n) & greg(c, d, d.reg, n), n);
            return;
        }
        case 0x86: case 0x87: {
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            if (d.mem) {
                const uint64_t lin = linEa(c, d);
                const uint64_t old = xchgMem(c, lin, n, greg(c, d, d.reg, n));
                sreg(c, d, d.reg, n, old);
            } else {
                const uint64_t a = greg(c, d, d.reg, n), v = greg(c, d, d.rm, n);
                sreg(c, d, d.rm, n, a);
                sreg(c, d, d.reg, n, v);
            }
            return;
        }
        case 0x88: case 0x89: { const unsigned n = b & 1 ? os : 1; modrm(c, d); wrRM(c, d, n, greg(c, d, d.reg, n)); return; }
        case 0x8a: case 0x8b: { const unsigned n = b & 1 ? os : 1; modrm(c, d); sreg(c, d, d.reg, n, rdRM(c, d, n)); return; }
        case 0x8c: {
            modrm(c, d);
            if ((d.reg & 7) > 5) undefinedOp(c, d);
            const uint16_t v = c.sg[d.reg & 7].sel;
            if (d.mem) wrM(c, d, 2, v);
            else sreg(c, d, d.rm, os == 2 ? 2 : os, v);
            return;
        }
        case 0x8d: {
            modrm(c, d);
            if (!d.mem) undefinedOp(c, d);
            sreg(c, d, d.reg, os, eaOff(d));
            return;
        }
        case 0x8e: {
            modrm(c, d);
            const unsigned s = d.reg & 7;
            if (s == CS || s > 5) undefinedOp(c, d);
            loadSeg(c, s, (uint16_t)rdRM(c, d, 2));
            if (s == SS) c.intShadow = true;
            return;
        }
        case 0x8f: {
            modrm(c, d);
            const unsigned n = stackOs(d);
            const uint64_t v = peek(c, d, n);
            spAdd(c, d, n);
            try { wrRM(c, d, n, v); } catch (...) { spAdd(c, d, (uint64_t)-(int64_t)n); throw; }
            return;
        }
        case 0x90:
            if (d.rex & 1) { const uint64_t a = c.r[0]; sreg(c, d, 0, os, c.r[8]); sreg(c, d, 8, os, a); return; }
            if (d.rep == 0xf3) pause(c);
            return;
        case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
            const unsigned r = (b & 7) | (d.rex & 1 ? 8 : 0);
            const uint64_t a = c.r[0];
            sreg(c, d, 0, os, c.r[r]);
            sreg(c, d, r, os, a);
            return;
        }
        case 0x98:
            if (os == 8) c.r[0] = (uint64_t)(int64_t)(int32_t)c.r[0];
            else if (os == 4) c.r[0] = (uint32_t)(int32_t)(int16_t)c.r[0];
            else sreg(c, d, 0, 2, (uint64_t)(int16_t)(int8_t)c.r[0]);
            return;
        case 0x99: sreg(c, d, 2, os, (c.r[0] & sbit(os)) ? ~0ull : 0); return;
        case 0x9a: {  // CALL far ptr16:16/32
            if (d.m64) undefinedOp(c, d);
            const uint64_t off = imm(c, d, os);
            const uint16_t sel = (uint16_t)imm(c, d, 2);
            farCall(c, d, sel, off);
            return;
        }
        case 0x9b: fwait(c); return;
        case 0x9c: {
            if ((c.fl & F_VM) && (c.fl >> 12 & 3) < 3) faultE(X_GP, 0);
            push(c, d, (c.fl & ~(F_VM | F_RF)) & msk(stackOs(d)), stackOs(d));
            return;
        }
        case 0x9d: {
            if ((c.fl & F_VM) && (c.fl >> 12 & 3) < 3) faultE(X_GP, 0);
            const unsigned n = stackOs(d);
            const uint64_t v = pop(c, d, n);
            writeFlags(c, v, n == 2 ? 2 : 4);
            return;
        }
        case 0x9e: c.fl = (c.fl & ~(uint64_t)(F_SF | F_ZF | F_AF | F_PF | F_CF)) | (c.r[0] >> 8 & (F_SF | F_ZF | F_AF | F_PF | F_CF)); return;
        case 0x9f: c.r[0] = (c.r[0] & ~0xff00ull) | ((c.fl & 0xd5) | 2) << 8; return;
        case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
            const unsigned n = b & 1 ? os : 1;
            const uint64_t off = imm(c, d, d.as);
            const uint64_t lin = segLin(c, d.seg != SEG_NONE ? d.seg : DS, off, d.m64);
            if (b < 0xa2) sreg(c, d, 0, n, rdLin(c, lin, n, user(c)));
            else wrLin(c, lin, n, c.r[0], user(c));
            return;
        }
        case 0xa4: case 0xa5: case 0xa6: case 0xa7: case 0xaa: case 0xab: case 0xac: case 0xad: case 0xae: case 0xaf:
            stringOp(c, d, b);
            return;
        case 0xa8: logic(c, c.r[0] & fb(c, d), 1); return;
        case 0xa9: logic(c, c.r[0] & immZ(c, d), os); return;
        case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7:
            sreg(c, d, (b & 7) | (d.rex & 1 ? 8 : 0), 1, fb(c, d));
            return;
        case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
            sreg(c, d, (b & 7) | (d.rex & 1 ? 8 : 0), os, imm(c, d, os));
            return;
        case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            unsigned k = b <= 0xc1 ? fb(c, d) : b <= 0xd1 ? 1 : (unsigned)(c.r[1] & 0xff);
            k &= n == 8 ? 63 : 31;
            const uint64_t v = rdRM(c, d, n);
            if (!k) { if (!d.mem && n == 4) c.r[d.rm] = (uint32_t)c.r[d.rm]; return; }  // a 32-bit register is written even so
            wrRM(c, d, n, shift(c, d.reg & 7, v, k, n));
            return;
        }
        case 0xc2: case 0xc3: {
            const uint64_t k = b == 0xc2 ? imm(c, d, 2) : 0;
            const unsigned n = d.m64 ? 8 : os;
            const uint64_t t = peek(c, d, n);
            jump(c, d, t);
            spAdd(c, d, n + k);
            return;
        }
        case 0xc4: case 0xc5:
            if (d.m64) { vexPrefix(c, d, b); return; }
            {
                // in 32-bit mode a VEX prefix when the next byte's mod is 3
                Dec e = d;
                const uint8_t nb = fb(c, e);
                if ((nb >> 6) == 3 && c.pm() && !(c.fl & F_VM)) { vexPrefix(c, d, b); return; }
            }
            {
                modrm(c, d);
                if (!d.mem) undefinedOp(c, d);
                const uint64_t off = rdM(c, d, os);
                const uint16_t sel = (uint16_t)rdM(c, d, 2, os);
                loadSeg(c, b == 0xc4 ? ES : DS, sel);
                sreg(c, d, d.reg, os, off);
            }
            return;
        case 0xc6: case 0xc7: {
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            if ((d.reg & 7) != 0) undefinedOp(c, d);
            const uint64_t v = n == 1 ? fb(c, d) : immZ(c, d);
            wrRM(c, d, n, v);
            return;
        }
        case 0xc8: {  // ENTER
            const uint16_t size = (uint16_t)imm(c, d, 2);
            const unsigned level = fb(c, d) & 31;
            const unsigned n = stackOs(d);
            const uint64_t bp0 = c.r[5];
            push(c, d, bp0, n);
            const uint64_t frame = c.r[4];
            for (unsigned i = 1; i < level; i++) {
                const uint64_t off = (bp0 - i * n);
                const uint64_t v = d.m64 ? rdLin(c, segLin(c, SS, off, true), n, user(c))
                                         : rdLin(c, (uint32_t)(c.sg[SS].base + (off & (c.sg[SS].D() ? 0xffffffff : 0xffff))), n, user(c));
                push(c, d, v, n);
            }
            if (level) push(c, d, frame, n);
            sreg(c, d, 5, n == 8 ? 8 : (c.sg[SS].D() || d.m64 ? (n == 2 ? 2 : 4) : 2), frame);
            spAdd(c, d, (uint64_t)-(int64_t)size);
            return;
        }
        case 0xc9: {  // LEAVE
            const unsigned n = stackOs(d);
            const uint64_t mask = d.m64 ? ~0ull : c.sg[SS].D() ? 0xffffffffull : 0xffff;
            const uint64_t sp = c.r[5] & mask;
            const uint64_t v = d.m64 ? rdLin(c, segLin(c, SS, sp, true), n, user(c)) : rdLin(c, (uint32_t)(c.sg[SS].base + sp), n, user(c));
            c.r[4] = (c.r[4] & ~mask) | ((sp + n) & mask);
            sreg(c, d, 5, n, v);
            return;
        }
        case 0xca: case 0xcb: farRet(c, d, b == 0xca ? imm(c, d, 2) : 0); return;
        case 0xcc: softInt(c, d, 3); return;
        case 0xcd: softInt(c, d, fb(c, d)); return;
        case 0xce: if (d.m64) undefinedOp(c, d); if (c.fl & F_OF) softInt(c, d, 4); return;
        case 0xcf: iret(c, d); return;
        case 0xd4: case 0xd5: case 0xd6: if (d.m64) undefinedOp(c, d); bcdAdjust(c, d, b); return;
        case 0xd7: {
            const uint64_t off = (d.as == 8 ? c.r[3] : d.as == 4 ? (uint32_t)c.r[3] : (c.r[3] & 0xffff)) + (c.r[0] & 0xff);
            const uint64_t lin = segLin(c, d.seg != SEG_NONE ? d.seg : DS, d.as == 8 ? off : d.as == 4 ? (uint32_t)off : (off & 0xffff), d.m64);
            sreg(c, d, 0, 1, rdLin(c, lin, 1, user(c)));
            return;
        }
        case 0xd8: case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf:
            x87(c, d, b);
            return;
        case 0xe0: case 0xe1: case 0xe2: case 0xe3: {
            const uint64_t r = immB(c, d);
            bool t;
            if (b == 0xe3) t = cnt(c, d) == 0;
            else {
                const uint64_t k = cnt(c, d) - 1;
                cntSet(c, d, k);
                t = (k & msk(d.as)) != 0;
                if (b == 0xe0) t = t && !(c.fl & F_ZF);
                if (b == 0xe1) t = t && (c.fl & F_ZF);
            }
            if (t) jump(c, d, d.ip + r);
            return;
        }
        case 0xe4: case 0xe5: { const unsigned p = fb(c, d), n = b & 1 ? (os == 2 ? 2 : 4) : 1; ioCheck(c, p, n); sreg(c, d, 0, n, portIn(c, p, n)); return; }
        case 0xe6: case 0xe7: { const unsigned p = fb(c, d), n = b & 1 ? (os == 2 ? 2 : 4) : 1; ioCheck(c, p, n); portOut(c, p, n, c.r[0] & msk(n)); return; }
        case 0xec: case 0xed: { const unsigned p = (unsigned)(c.r[2] & 0xffff), n = b & 1 ? (os == 2 ? 2 : 4) : 1; ioCheck(c, p, n); sreg(c, d, 0, n, portIn(c, p, n)); return; }
        case 0xee: case 0xef: { const unsigned p = (unsigned)(c.r[2] & 0xffff), n = b & 1 ? (os == 2 ? 2 : 4) : 1; ioCheck(c, p, n); portOut(c, p, n, c.r[0] & msk(n)); return; }
        case 0xe8: {
            const uint64_t r = d.m64 || os == 4 ? immZ32(c, d) : imm(c, d, 2);
            const uint64_t t = d.ip + r;
            const unsigned n = d.m64 ? 8 : os;
            push(c, d, d.ip & msk(n), n);
            jump(c, d, t);
            return;
        }
        case 0xe9: { const uint64_t r = d.m64 || os == 4 ? immZ32(c, d) : imm(c, d, 2); jump(c, d, d.ip + r); return; }
        case 0xea: {
            if (d.m64) undefinedOp(c, d);
            const uint64_t off = imm(c, d, os);
            const uint16_t sel = (uint16_t)imm(c, d, 2);
            farJump(c, d, sel, off);
            return;
        }
        case 0xeb: { const uint64_t r = immB(c, d); jump(c, d, d.ip + r); return; }
        case 0xf1: c.rip = d.ip; d.ripSet = true; raise(c, X_DB, false, 0, d.ip, false); return;
        case 0xf4:
            if (c.cpl) faultE(X_GP, 0);
            c.halted = true;
            return;
        case 0xf5: c.fl ^= F_CF; return;
        case 0xf6: case 0xf7: {
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            const unsigned op = d.reg & 7;
            switch (op) {
                case 0: case 1: { const uint64_t i = n == 1 ? fb(c, d) : immZ(c, d); logic(c, rdRM(c, d, n) & i, n); return; }
                case 2: { if (d.mem && d.lock) { lockedUnary(c, d, 2, n); return; } wrRM(c, d, n, ~rdRM(c, d, n)); return; }
                case 3: {
                    if (d.mem && d.lock) { lockedUnary(c, d, 3, n); return; }
                    const uint64_t v = rdRM(c, d, n);
                    const uint64_t r = sub(c, 0, v, 0, n);
                    if (v & msk(n)) c.fl |= F_CF; else c.fl &= ~F_CF;
                    wrRM(c, d, n, r);
                    return;
                }
                default: mulOp(c, d, op, rdRM(c, d, n), n); return;
            }
        }
        case 0xf8: c.fl &= ~F_CF; return;
        case 0xf9: c.fl |= F_CF; return;
        case 0xfa:
            if (c.pm() && c.cpl > (c.fl >> 12 & 3)) faultE(X_GP, 0);
            c.fl &= ~F_IF;
            return;
        case 0xfb:
            if (c.pm() && c.cpl > (c.fl >> 12 & 3)) faultE(X_GP, 0);
            if (!(c.fl & F_IF)) { c.intShadow = true; c.pending = true; }
            c.fl |= F_IF;
            return;
        case 0xfc: c.fl &= ~F_DF; return;
        case 0xfd: c.fl |= F_DF; return;
        case 0xfe: case 0xff: {
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            const unsigned op = d.reg & 7;
            if (b == 0xfe && op > 1) undefinedOp(c, d);
            switch (op) {
                case 0: case 1: {
                    if (d.mem && d.lock) { lockedUnary(c, d, op, n); return; }
                    const uint64_t cf = c.fl & F_CF;
                    const uint64_t v = rdRM(c, d, n);
                    const uint64_t r = op ? sub(c, v, 1, 0, n) : add(c, v, 1, 0, n);
                    c.fl = (c.fl & ~F_CF) | cf;
                    wrRM(c, d, n, r);
                    return;
                }
                case 2: {  // CALL near indirect
                    const unsigned m = d.m64 ? 8 : os;
                    const uint64_t t = rdRM(c, d, m);
                    if (d.m64 && (uint64_t)((int64_t)(t << 16) >> 16) != t) faultE(X_GP, 0);  // before the push
                    push(c, d, d.ip & msk(m), m);
                    jump(c, d, t);
                    return;
                }
                case 3: case 5: {  // CALL / JMP far indirect
                    if (!d.mem) undefinedOp(c, d);
                    const unsigned m = os;
                    const uint64_t off = rdM(c, d, m);
                    const uint16_t sel = (uint16_t)rdM(c, d, 2, m);
                    if (op == 3) farCall(c, d, sel, off);
                    else farJump(c, d, sel, off);
                    return;
                }
                case 4: { const uint64_t t = rdRM(c, d, d.m64 ? 8 : os); jump(c, d, t); return; }
                case 6: { const unsigned m = stackOs(d); const uint64_t v = rdRM(c, d, m); push(c, d, v, m); return; }
                default: undefinedOp(c, d);
            }
        }
        default: undefinedOp(c, d);
    }
}

// DAA, DAS, AAA, AAS, AAM, AAD, SALC.
void bcdAdjust(Cpu& c, Dec& d, uint8_t op) {
    uint8_t al = (uint8_t)c.r[0];
    const bool cf = c.fl & F_CF, af = c.fl & F_AF;
    switch (op) {
        case 0x27: {
            const uint8_t old = al;
            bool ncf = false, naf = false;
            if ((al & 0xf) > 9 || af) { al += 6; naf = true; ncf = cf || old > 0xf9; }
            if (old > 0x99 || cf) { al += 0x60; ncf = true; }
            sreg(c, d, 0, 1, al);
            szp(c, al, 1);
            c.fl = (c.fl & ~(F_CF | F_AF | F_OF)) | (ncf ? F_CF : 0) | (naf ? F_AF : 0);
            return;
        }
        case 0x2f: {
            const uint8_t old = al;
            bool ncf = false, naf = false;
            if ((al & 0xf) > 9 || af) { al -= 6; naf = true; ncf = cf || old < 6; }
            if (old > 0x99 || cf) { al -= 0x60; ncf = true; }
            sreg(c, d, 0, 1, al);
            szp(c, al, 1);
            c.fl = (c.fl & ~(F_CF | F_AF | F_OF)) | (ncf ? F_CF : 0) | (naf ? F_AF : 0);
            return;
        }
        case 0x37: case 0x3f: {
            uint16_t ax = (uint16_t)c.r[0];
            if ((al & 0xf) > 9 || af) {
                ax = op == 0x37 ? (uint16_t)(ax + 0x106) : (uint16_t)(((ax - 6) & 0xff) | ((ax - 0x100) & 0xff00));
                c.fl |= F_AF | F_CF;
            } else c.fl &= ~(F_AF | F_CF);
            ax = (ax & 0xff0f);
            sreg(c, d, 0, 2, ax);
            return;
        }
        case 0xd4: {
            const uint8_t base = fb(c, d);
            if (!base) fault(X_DE);
            const uint8_t ah = al / base, nal = al % base;
            sreg(c, d, 0, 2, (uint16_t)(ah << 8 | nal));
            szp(c, nal, 1);
            return;
        }
        case 0xd5: {
            const uint8_t base = fb(c, d);
            const uint8_t ah = (uint8_t)(c.r[0] >> 8);
            const uint8_t nal = (uint8_t)(al + ah * base);
            sreg(c, d, 0, 2, nal);
            szp(c, nal, 1);
            return;
        }
        case 0xd6: sreg(c, d, 0, 1, cf ? 0xff : 0); return;
    }
}

// ------------------------------------------------------ locked operations
// A read-modify-write of memory that other processors see as one access:
// the host's compare-and-swap when the operand is in RAM within a page.
template <class F>
uint64_t rmwMem(Cpu& c, uint64_t lin, unsigned n, F f) {
    uint8_t* p = (lin & 0xfff) + n <= 0x1000 ? fastSpan(c, lin, n, true) : nullptr;
    if (p && mt && (((uintptr_t)p & (n - 1)) == 0)) {
        for (;;) {
            uint64_t old = ramLoad(p, n);
            const uint64_t nv = f(old);
            bool ok;
            switch (n) {
                case 1: { uint8_t e = (uint8_t)old; ok = __atomic_compare_exchange_n(p, &e, (uint8_t)nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); break; }
                case 2: { uint16_t e = (uint16_t)old; ok = __atomic_compare_exchange_n((uint16_t*)p, &e, (uint16_t)nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); break; }
                case 4: { uint32_t e = (uint32_t)old; ok = __atomic_compare_exchange_n((uint32_t*)p, &e, (uint32_t)nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); break; }
                default: { uint64_t e = old; ok = __atomic_compare_exchange_n((uint64_t*)p, &e, nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); break; }
            }
            if (ok) return old;
        }
    }
    DevLock l(*this);
    const uint64_t old = rdLin(c, lin, n, user(c));
    // the write must be allowed before the value changes (the flags are set by f)
    wrLin(c, lin, n, f(old), user(c));
    return old;
}
void lockedAlu(Cpu& c, Dec& d, unsigned op, uint64_t src, unsigned n) {
    const uint64_t lin = linEa(c, d);
    uint64_t fl = 0;
    rmwMem(c, lin, n, [&](uint64_t old) {
        const uint64_t save = c.fl;
        const uint64_t r = alu(c, op, old, src, n);
        fl = c.fl;
        c.fl = save;
        return r;
    });
    c.fl = fl;
}
void lockedUnary(Cpu& c, Dec& d, unsigned op, unsigned n) {
    // op: 0 INC, 1 DEC, 2 NOT, 3 NEG
    const uint64_t lin = linEa(c, d);
    uint64_t fl = c.fl;
    rmwMem(c, lin, n, [&](uint64_t v) {
        const uint64_t save = c.fl;
        uint64_t r;
        switch (op) {
            case 0: r = add(c, v, 1, 0, n); c.fl = (c.fl & ~F_CF) | (save & F_CF); break;
            case 1: r = sub(c, v, 1, 0, n); c.fl = (c.fl & ~F_CF) | (save & F_CF); break;
            case 2: r = ~v & msk(n); break;
            default: r = sub(c, 0, v, 0, n); if (v & msk(n)) c.fl |= F_CF; else c.fl &= ~F_CF; break;
        }
        fl = c.fl;
        c.fl = save;
        return r;
    });
    c.fl = fl;
}
uint64_t xchgMem(Cpu& c, uint64_t lin, unsigned n, uint64_t v) {
    return rmwMem(c, lin, n, [&](uint64_t) { return v & msk(n); });
}

// ------------------------------------------------------- the 0F map
void exec0f(Cpu& c, Dec& d) {
    const uint8_t b = fb(c, d);
    const unsigned os = d.os;
    switch (b) {
        case 0x0b: case 0xb9: undefinedOp(c, d);
        case 0x0d: case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
            modrm(c, d);  // prefetch, hint NOPs, ENDBR
            return;
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
        case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f: {
            modrm(c, d);
            const uint64_t v = rdRM(c, d, os);
            if (cond(c, b & 15)) sreg(c, d, d.reg, os, v);
            else if (os == 4) c.r[d.reg] = (uint32_t)c.r[d.reg];
            return;
        }
        case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86: case 0x87:
        case 0x88: case 0x89: case 0x8a: case 0x8b: case 0x8c: case 0x8d: case 0x8e: case 0x8f: {
            const uint64_t r = d.m64 || os == 4 ? immZ32(c, d) : imm(c, d, 2);
            if (cond(c, b & 15)) jump(c, d, d.ip + r);
            return;
        }
        case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        case 0x98: case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e: case 0x9f:
            modrm(c, d);
            wrRM(c, d, 1, cond(c, b & 15) ? 1 : 0);
            return;
        case 0xa0: case 0xa8: push(c, d, c.sg[b == 0xa0 ? FS : GS].sel, stackOs(d)); return;
        case 0xa1: case 0xa9: {
            const unsigned n = stackOs(d);
            const uint16_t v = (uint16_t)peek(c, d, n);
            loadSeg(c, b == 0xa1 ? FS : GS, v);
            spAdd(c, d, n);
            return;
        }
        case 0xa3: case 0xab: case 0xb3: case 0xbb: case 0xba: {  // BT BTS BTR BTC
            modrm(c, d);
            unsigned op;
            int64_t bitOff;
            if (b == 0xba) {
                op = d.reg & 7;
                if (op < 4) undefinedOp(c, d);
                op -= 4;
                bitOff = fb(c, d) & (8 * os - 1);
            } else {
                op = b == 0xa3 ? 0 : b == 0xab ? 1 : b == 0xb3 ? 2 : 3;
                bitOff = sext(greg(c, d, d.reg, os), os);
                if (!d.mem) bitOff &= 8 * os - 1;
            }
            uint64_t addOff = 0;
            unsigned bit = (unsigned)bitOff;
            if (d.mem && b != 0xba) {
                const int64_t w = bitOff >> (os == 8 ? 6 : os == 4 ? 5 : 4);
                addOff = (uint64_t)(w * (int64_t)os);
                bit = (unsigned)(bitOff & (8 * os - 1));
            }
            auto f = [&](uint64_t v) {
                const uint64_t m = 1ull << bit;
                c.fl = (c.fl & ~F_CF) | ((v & m) ? F_CF : 0);
                switch (op) { case 1: return v | m; case 2: return v & ~m; case 3: return v ^ m; default: return v; }
            };
            if (d.mem) {
                const uint64_t lin = linEa(c, d, addOff);
                if (op == 0) f(rdLin(c, lin, os, user(c)));
                else if (d.lock) {
                    uint64_t fl = c.fl;
                    rmwMem(c, lin, os, [&](uint64_t v) { const uint64_t s = c.fl; const uint64_t r = f(v); fl = c.fl; c.fl = s; return r; });
                    c.fl = fl;
                } else {
                    const uint64_t r = f(rdLin(c, lin, os, user(c)));
                    wrLin(c, lin, os, r, user(c));
                }
            } else {
                const uint64_t r = f(greg(c, d, d.rm, os));
                if (op) sreg(c, d, d.rm, os, r);
            }
            return;
        }
        case 0xa4: case 0xa5: case 0xac: case 0xad: {  // SHLD SHRD
            modrm(c, d);
            unsigned k = (b & 1) ? (unsigned)(c.r[1] & 0xff) : fb(c, d);
            k &= os == 8 ? 63 : 31;
            const uint64_t dst = rdRM(c, d, os), src = greg(c, d, d.reg, os);
            if (!k) { if (!d.mem && os == 4) c.r[d.rm] = (uint32_t)c.r[d.rm]; return; }
            const unsigned bits = 8 * os;
            uint64_t r;
            unsigned cf;
            if (os == 2 && k > 16) {  // undefined; as a 32-bit shift of src:dst
                const uint64_t v = b <= 0xa5 ? (dst << 16 | src) : (src << 16 | dst);
                r = b <= 0xa5 ? (v << k) >> 16 : v >> k;
                cf = (unsigned)(b <= 0xa5 ? (v >> (32 - k)) & 1 : (v >> (k - 1)) & 1);
            } else if (b <= 0xa5) {
                r = (dst << k | (k ? src >> (bits - k) : 0));
                cf = (unsigned)(dst >> (bits - k) & 1);
            } else {
                r = (dst >> k | src << (bits - k));
                cf = (unsigned)(dst >> (k - 1) & 1);
            }
            r &= msk(os);
            logic(c, r, os);
            if (cf) c.fl |= F_CF;
            if ((r ^ dst) & sbit(os)) c.fl |= F_OF;
            wrRM(c, d, os, r);
            return;
        }
        case 0xaf: modrm(c, d); sreg(c, d, d.reg, os, imul2(c, greg(c, d, d.reg, os), rdRM(c, d, os), os)); return;
        case 0xb0: case 0xb1: {  // CMPXCHG
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            const uint64_t src = greg(c, d, d.reg, n), acc = c.r[0] & msk(n);
            if (d.mem) {
                const uint64_t lin = linEa(c, d);
                const uint64_t old = rmwMem(c, lin, n, [&](uint64_t v) { return (v & msk(n)) == acc ? src : v; });
                sub(c, acc, old, 0, n);
                if (!(c.fl & F_ZF)) sreg(c, d, 0, n, old);
            } else {
                const uint64_t old = greg(c, d, d.rm, n);
                sub(c, acc, old, 0, n);
                if (c.fl & F_ZF) sreg(c, d, d.rm, n, src);
                else sreg(c, d, 0, n, old);
            }
            return;
        }
        case 0xb2: case 0xb4: case 0xb5: {  // LSS LFS LGS
            modrm(c, d);
            if (!d.mem) undefinedOp(c, d);
            const uint64_t off = rdM(c, d, os);
            const uint16_t sel = (uint16_t)rdM(c, d, 2, os);
            loadSeg(c, b == 0xb2 ? SS : b == 0xb4 ? FS : GS, sel);
            sreg(c, d, d.reg, os, off);
            return;
        }
        case 0xb6: case 0xb7: case 0xbe: case 0xbf: {
            modrm(c, d);
            const unsigned n = b & 1 ? 2 : 1;
            const uint64_t v = rdRM(c, d, n);
            sreg(c, d, d.reg, os, b >= 0xbe ? (uint64_t)sext(v, n) : v);
            return;
        }
        case 0xb8: {
            if (d.rep != 0xf3 || !feat.popcnt) undefinedOp(c, d);
            modrm(c, d);
            const uint64_t v = rdRM(c, d, os);
            sreg(c, d, d.reg, os, (uint64_t)__builtin_popcountll(v));
            c.fl &= ~F_ARITH;
            if (!v) c.fl |= F_ZF;
            return;
        }
        case 0xbc: case 0xbd: {
            modrm(c, d);
            const uint64_t v = rdRM(c, d, os);
            const bool tz = b == 0xbc && d.rep == 0xf3 && feat.bmi1, lz = b == 0xbd && d.rep == 0xf3 && feat.lzcnt;
            if (tz || lz) {
                uint64_t r = !v ? 8 * os : tz ? (uint64_t)__builtin_ctzll(v) : (uint64_t)(__builtin_clzll(v) - (64 - 8 * os));
                sreg(c, d, d.reg, os, r);
                c.fl &= ~(F_CF | F_ZF);
                if (!v) c.fl |= F_CF;
                if (!r) c.fl |= F_ZF;
                return;
            }
            c.fl &= ~F_ARITH;
            if (!v) { c.fl |= F_ZF; return; }
            const uint64_t r = b == 0xbc ? (uint64_t)__builtin_ctzll(v) : (uint64_t)(63 - __builtin_clzll(v));
            sreg(c, d, d.reg, os, r);
            if (parity(r)) c.fl |= F_PF;
            return;
        }
        case 0xc0: case 0xc1: {  // XADD
            const unsigned n = b & 1 ? os : 1;
            modrm(c, d);
            const uint64_t src = greg(c, d, d.reg, n);
            if (d.mem) {
                const uint64_t lin = linEa(c, d);
                uint64_t fl = c.fl;
                const uint64_t old = rmwMem(c, lin, n, [&](uint64_t v) { const uint64_t s = c.fl; const uint64_t r = add(c, v, src, 0, n); fl = c.fl; c.fl = s; return r; });
                c.fl = fl;
                sreg(c, d, d.reg, n, old);
            } else {
                const uint64_t dst = greg(c, d, d.rm, n);
                const uint64_t r = add(c, dst, src, 0, n);
                sreg(c, d, d.reg, n, dst);
                sreg(c, d, d.rm, n, r);
            }
            return;
        }
        case 0xc7: grp9(c, d); return;
        case 0xc8: case 0xc9: case 0xca: case 0xcb: case 0xcc: case 0xcd: case 0xce: case 0xcf: {
            const unsigned r = (b & 7) | (d.rex & 1 ? 8 : 0);
            if (os == 8) c.r[r] = __builtin_bswap64(c.r[r]);
            else if (os == 4) c.r[r] = __builtin_bswap32((uint32_t)c.r[r]);
            else sreg(c, d, r, 2, 0);  // undefined: zero, as most processors do
            return;
        }
        case 0x38: exec0f38(c, d); return;
        case 0x3a: exec0f3a(c, d); return;
        default:
            if (sys0f(c, d, b)) return;
            if (sse0f(c, d, b)) return;
            undefinedOp(c, d);
    }
}

// CMPXCHG8B / 16B, RDRAND, RDSEED, RDPID.
void grp9(Cpu& c, Dec& d) {
    modrm(c, d);
    const unsigned op = d.reg & 7;
    if (op == 1 && d.mem) {
        if (d.os == 8) {
            if (!feat.cx16) undefinedOp(c, d);
            const uint64_t lin = linEa(c, d);
            if (lin & 15) faultE(X_GP, 0);
            uint8_t* p = fastSpan(c, lin, 16, true);
            uint64_t lo, hi;
            if (p) {
                u128 expect = ((u128)c.r[2] << 64) | c.r[0], nv = ((u128)c.r[1] << 64) | c.r[3];
                u128 cur;
                if (mt) {
                    DevLock l(*this);
                    memcpy(&cur, p, 16);
                    if (cur == expect) memcpy(p, &nv, 16);
                } else {
                    memcpy(&cur, p, 16);
                    if (cur == expect) memcpy(p, &nv, 16);
                }
                lo = (uint64_t)cur;
                hi = (uint64_t)(cur >> 64);
            } else {
                DevLock l(*this);
                lo = rdLin(c, lin, 8, user(c));
                hi = rdLin(c, lin + 8, 8, user(c));
                if (lo == c.r[0] && hi == c.r[2]) { wrLin(c, lin, 8, c.r[3], user(c)); wrLin(c, lin + 8, 8, c.r[1], user(c)); }
            }
            if (lo == c.r[0] && hi == c.r[2]) c.fl |= F_ZF;
            else { c.fl &= ~F_ZF; c.r[0] = lo; c.r[2] = hi; }
            return;
        }
        const uint64_t lin = linEa(c, d);
        const uint64_t expect = (c.r[2] & 0xffffffff) << 32 | (c.r[0] & 0xffffffff);
        const uint64_t nv = (c.r[1] & 0xffffffff) << 32 | (c.r[3] & 0xffffffff);
        const uint64_t old = rmwMem(c, lin, 8, [&](uint64_t v) { return v == expect ? nv : v; });
        if (old == expect) c.fl |= F_ZF;
        else { c.fl &= ~F_ZF; c.r[0] = (uint32_t)old; c.r[2] = (uint32_t)(old >> 32); }
        return;
    }
    if ((op == 6 || op == 7) && !d.mem && d.rep == 0xf3 && op == 7 && feat.rdtscp) {  // RDPID
        c.r[d.rm] = c.tscAux & 0xffffffff;
        return;
    }
    if ((op == 6 || op == 7) && !d.mem && feat.rdrand && !d.rep) {
        // RDRAND / RDSEED: a fixed sequence, so that runs repeat
        rngState_ = rngState_ * 6364136223846793005ull + 1442695040888963407ull;
        sreg(c, d, d.rm, d.os, rngState_ >> 11);
        c.fl = (c.fl & ~F_ARITH) | F_CF;
        return;
    }
    undefinedOp(c, d);
}
uint64_t rngState_ = 0x853c49e6748fea9bull;

// Far transfers (protected and real mode; no call gates or task switches).
void farJump(Cpu& c, Dec& d, uint16_t sel, uint64_t off) {
    if (!c.pm() || (c.fl & F_VM)) {
        loadRealSeg(c, CS, sel);
        c.rip = off & (d.os == 2 ? 0xffff : 0xffffffff);
        d.ripSet = true;
        return;
    }
    if (!(sel & ~3)) faultE(X_GP, 0);
    const uint64_t dsc = descriptor(c, sel);
    const uint16_t a = attrOf(dsc);
    if (!(a & 0x10) || !(a & 8)) faultE(X_GP, sel & ~3u);  // call gates and TSS: not here
    const unsigned dpl = a >> 5 & 3;
    if ((a & 4) ? dpl > c.cpl : (dpl != c.cpl || (sel & 3) > c.cpl)) faultE(X_GP, sel & ~3u);
    if (!(a & 0x80)) faultE(X_NP, sel & ~3u);
    loadCs(c, sel, dsc, c.cpl);
    c.rip = c.long64() ? off : (d.os == 2 ? off & 0xffff : (uint32_t)off);
    d.ripSet = true;
}
void farCall(Cpu& c, Dec& d, uint16_t sel, uint64_t off) {
    const unsigned n = d.os;
    if (!c.pm() || (c.fl & F_VM)) {
        push(c, d, c.sg[CS].sel, n);
        push(c, d, d.ip, n);
        loadRealSeg(c, CS, sel);
        c.rip = off & (n == 2 ? 0xffff : 0xffffffff);
        d.ripSet = true;
        return;
    }
    if (!(sel & ~3)) faultE(X_GP, 0);
    const uint64_t dsc = descriptor(c, sel);
    const uint16_t a = attrOf(dsc);
    if (!(a & 0x10) || !(a & 8)) faultE(X_GP, sel & ~3u);
    const unsigned dpl = a >> 5 & 3;
    if ((a & 4) ? dpl > c.cpl : (dpl != c.cpl || (sel & 3) > c.cpl)) faultE(X_GP, sel & ~3u);
    if (!(a & 0x80)) faultE(X_NP, sel & ~3u);
    push(c, d, c.sg[CS].sel, n);
    push(c, d, d.ip, n);
    loadCs(c, sel, dsc, c.cpl);
    c.rip = c.long64() ? off : (n == 2 ? off & 0xffff : (uint32_t)off);
    d.ripSet = true;
}
void farRet(Cpu& c, Dec& d, uint64_t k) {
    const unsigned n = d.os;
    const uint64_t off = peek(c, d, n);
    const uint16_t sel = (uint16_t)peek(c, d, n, n);
    if (!c.pm() || (c.fl & F_VM)) {
        spAdd(c, d, 2 * n + k);
        loadRealSeg(c, CS, sel);
        c.rip = off & (n == 2 ? 0xffff : 0xffffffff);
        d.ripSet = true;
        return;
    }
    const unsigned rpl = sel & 3;
    if (rpl < c.cpl || !(sel & ~3)) faultE(X_GP, sel & ~3u);
    const uint64_t dsc = descriptor(c, sel);
    const uint16_t a = attrOf(dsc);
    if (!(a & 0x10) || !(a & 8)) faultE(X_GP, sel & ~3u);
    if (!(a & 0x80)) faultE(X_NP, sel & ~3u);
    if (rpl == c.cpl) {
        spAdd(c, d, 2 * n + k);
        loadCs(c, sel, dsc, rpl);
    } else {
        const uint64_t sp = peek(c, d, n, 2 * n + k);
        const uint16_t ss = (uint16_t)peek(c, d, n, 3 * n + k);
        loadCs(c, sel, dsc, rpl);
        loadSegOrNull(c, SS, ss, n == 8);
        c.r[4] = n == 8 ? sp + k : (c.r[4] & ~msk(n)) | ((sp + k) & msk(n));
        for (unsigned s : {ES, DS, FS, GS}) dropSeg(c, s);
    }
    c.rip = c.long64() ? off : (n == 2 ? off & 0xffff : (uint32_t)off);
    d.ripSet = true;
}
// After a return to an outer ring: data segments the new ring may not use become null.
void dropSeg(Cpu& c, unsigned s) {
    const uint16_t a = c.sg[s].attr;
    if (!(a & 0x80)) return;
    const bool confCode = (a & 0xc) == 0xc;
    if (!confCode && (a >> 5 & 3) < c.cpl) { c.sg[s].sel = 0; c.sg[s].attr = 0; }
}
void loadSegOrNull(Cpu& c, unsigned s, uint16_t sel, bool allowNull) {
    if (!(sel & ~3) && allowNull && c.lma()) {
        c.sg[s].sel = sel;
        c.sg[s].base = 0;
        c.sg[s].attr = (uint16_t)(0x93 | c.cpl << 5);
        return;
    }
    loadSeg(c, s, sel);
}

void softInt(Cpu& c, Dec& d, unsigned vec) {
    if ((c.fl & F_VM) && (c.fl >> 12 & 3) < 3) faultE(X_GP, 0);
    c.rip = d.ip;
    d.ripSet = true;
    raise(c, vec, false, 0, d.ip, false, true);
}

void iret(Cpu& c, Dec& d) {
    const unsigned n = d.os;
    if (!c.pm()) {
        const uint64_t ip = pop(c, d, n), cs = pop(c, d, n), f = pop(c, d, n);
        loadRealSeg(c, CS, (uint16_t)cs);
        c.rip = ip & (n == 2 ? 0xffff : 0xffffffff);
        writeFlags(c, f, n);
        d.ripSet = true;
        c.nmiBlocked = false;
        return;
    }
    if (c.fl & F_VM) {
        if ((c.fl >> 12 & 3) < 3) faultE(X_GP, 0);
        const uint64_t ip = pop(c, d, n), cs = pop(c, d, n), f = pop(c, d, n);
        loadRealSeg(c, CS, (uint16_t)cs);
        c.rip = ip & 0xffff;
        const uint64_t keep = c.fl & (F_IOPL | F_VM);
        c.fl = (c.fl & ~(uint64_t)msk(n)) | (f & msk(n));
        c.fl = (c.fl & ~(F_IOPL | F_VM)) | keep | 2;
        d.ripSet = true;
        return;
    }
    if (c.fl & F_NT) faultE(X_GP, 0);  // task return: no task switches here
    const uint64_t ip = peek(c, d, n), cs = peek(c, d, n, n) & 0xffff, f = peek(c, d, n, 2 * n);
    const uint16_t sel = (uint16_t)cs;
    const unsigned rpl = sel & 3;
    if (!c.lma() && (f & F_VM) && c.cpl == 0) {  // back to virtual-8086 mode
        const uint64_t sp = peek(c, d, 4, 12), ss = peek(c, d, 4, 16), es = peek(c, d, 4, 20), ds = peek(c, d, 4, 24),
                       fs = peek(c, d, 4, 28), gs = peek(c, d, 4, 32);
        c.fl = (f & 0x3f7fd5) | 2;
        setCpl(c, 3);
        loadRealSeg(c, CS, sel);
        c.rip = ip & 0xffff;
        loadRealSeg(c, SS, (uint16_t)ss);
        loadRealSeg(c, ES, (uint16_t)es);
        loadRealSeg(c, DS, (uint16_t)ds);
        loadRealSeg(c, FS, (uint16_t)fs);
        loadRealSeg(c, GS, (uint16_t)gs);
        for (unsigned s = 0; s < 6; s++) { c.sg[s].attr = s == CS ? 0xfb : 0xf3; c.sg[s].limit = 0xffff; }
        c.r[4] = (uint32_t)sp;
        d.ripSet = true;
        c.nmiBlocked = false;
        return;
    }
    if (rpl < c.cpl || !(sel & ~3)) faultE(X_GP, sel & ~3u);
    const uint64_t dsc = descriptor(c, sel);
    const uint16_t a = attrOf(dsc);
    if (!(a & 0x10) || !(a & 8)) faultE(X_GP, sel & ~3u);
    if (!(a & 0x80)) faultE(X_NP, sel & ~3u);
    const bool to64 = c.lma() && (a >> 13 & 1);
    const bool popStack = c.long64() || rpl != c.cpl;
    uint64_t sp = 0;
    uint16_t ss = 0;
    if (popStack) {
        sp = peek(c, d, n, 3 * n);
        ss = (uint16_t)peek(c, d, n, 4 * n);
    }
    const unsigned oldCpl = c.cpl;
    // flags at the old privilege
    const uint64_t saveFl = c.fl;
    writeFlags(c, f, n == 2 ? 2 : 4);
    if (n == 8 || n == 4) { if (oldCpl == 0) c.fl = (c.fl & ~(uint64_t)(F_VIF | F_VIP)) | (f & (F_VIF | F_VIP)); }
    (void)saveFl;
    loadCs(c, sel, dsc, rpl);
    if (popStack) {
        if (!(ss & ~3) && c.lma() && (to64 || true) && rpl < 3) {
            c.sg[SS].sel = ss;
            c.sg[SS].base = 0;
            c.sg[SS].attr = (uint16_t)(0x93 | rpl << 5);
        } else loadSeg(c, SS, ss);
        c.r[4] = n == 8 ? sp : (n == 4 ? (uint32_t)sp : ((c.r[4] & ~0xffffull) | (sp & 0xffff)));
    } else spAdd(c, d, 3 * n);
    if (rpl > oldCpl) for (unsigned s : {ES, DS, FS, GS}) dropSeg(c, s);
    c.rip = to64 ? ip : (n == 2 ? ip & 0xffff : (uint32_t)ip);
    d.ripSet = true;
    c.nmiBlocked = false;
    c.pending = true;
}

void pause(Cpu& c) {
    // a spin-wait: with several processors, let the others run
    if (cpus.size() > 1) c.cycle += 32;
}
