// x86jit.inc - blocks of x86-64 instructions translated to host code.
// Part of class x86::Machine.
//
// A block starts at an address the run loop has come to often (JIT_HOT
// times) in 64-bit mode, and runs over the forms the decoded-instruction
// cache knows (x86fast.inc: MOV, the ALU group, TEST, INC / DEC, NOT / NEG,
// IMUL, LEA, MOVZX / MOVSX, shifts by a constant, PUSH / POP, CALL, RET,
// JMP, both through a register or memory, Jcc, CMOVcc, SETcc, NOP) to
// the first other instruction, an unconditional jump, or the page's end, at
// most JIT_MAX of them. A taken Jcc leaves the block there.
//
// The guest is x86-64 too, so most instructions become the same instruction
// on the host, on the registers in Cpu::r: the flags they set are the
// guest's (the logic group's AF, undefined, is cleared as the interpreter
// does). They are kept as the host left them (pushfq into Cpu::jitFl) and
// merged into Cpu::fl only when something needs fl: a block exit, a call
// into the machine, a Jcc or CMOVcc that the host's own flags no longer
// serve.
//
// Memory goes through the same translation cache as the interpreter
// (Cpu::fastR / fastW), inline; a miss calls rdLin / wrLin, and a fault
// there is left in Cpu::jitFault for the run loop to deliver once the block
// returned (no exception crosses translated code). A store that went the
// slow way (a device, a new page) or into the page the block came from ends
// the block after its instruction.
//
// A block keeps the bytes it was made from and is used only while the code
// page still holds them (checked at every entry), so rewritten code and a
// changed mapping fall back to the interpreter, which learns the new code.
//
// Blocks go straight on to the next one without the run loop: an exit to a
// known address is linked to the block there the first time the run loop
// finds that block after it (valid under the TLB epoch it was made in), and
// an indirect jump (RET, JMP / CALL through a register or memory) looks its
// target up in a small table. A block reached that way checks that the
// instructions still fit the run's budget, that no interrupt is waiting and
// that its code page was not written since it was last found unchanged:
// code pages are watched (wtrack.hpp: read-only on the host, the first
// store counts a write), so the check is one compare instead of the bytes.
// MVPLAT_X86_NOJIT=1 turns translation off.

#if MVPLAT_X86_JIT
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
static constexpr unsigned JIT_HOT = 8, JIT_MAX = 64;
static constexpr uint32_t JIT_NOSEEN = 0xffffffffu;  // a write count no page reaches: no jumps in
static constexpr uint32_t JF_ALL = 0x8d5, JF_LOGIC = 0x8c5;  // CF PF AF ZF SF OF; without AF
#define XO(f) ((int32_t)offsetof(Cpu, f))
static_assert(sizeof(Cpu::Fast) == 16 && offsetof(Cpu::Fast, host) == 8, "the translation cache layout translated code reads");

// Calls from translated code. A fault is kept for the run loop.
static uint64_t jitLd(Machine* m, Cpu* c, uint64_t lin, uint64_t meta, uint64_t ins) {
    try {
        if ((uint64_t)((int64_t)(lin << 16) >> 16) != lin) faultE(meta & 0x100 ? X_SS : X_GP, 0);
        return m->rdLin(*c, lin, (unsigned)(meta & 15), c->cpl == 3);
    } catch (const Fault& f) {
        c->jitFault = f; c->jitFaultLin = ins; c->jitFaulted = 1;
        return 0;
    }
}
static void jitSt(Machine* m, Cpu* c, uint64_t lin, uint64_t v, uint64_t meta, uint64_t ins) {
    c->jitStop = 1;
    try {
        if ((uint64_t)((int64_t)(lin << 16) >> 16) != lin) faultE(meta & 0x100 ? X_SS : X_GP, 0);
        m->wrLin(*c, lin, (unsigned)(meta & 15), v, c->cpl == 3);
    } catch (const Fault& f) {
        c->jitFault = f; c->jitFaultLin = ins; c->jitFaulted = 1;
    }
}
static uint64_t jitShift(Cpu* c, uint64_t v, uint64_t meta) {
    return shift(*c, (unsigned)(meta & 7), v, (unsigned)(meta >> 8 & 0xff), (unsigned)(meta >> 4 & 15));
}
static void jitGp(Cpu* c, uint64_t ins) {
    c->jitFault = Fault{X_GP, true, 0}; c->jitFaultLin = ins; c->jitFaulted = 1;
}

// Where guest register r is, as an operand of n bytes (AH..BH without REX).
static XJit::Op jG(unsigned r, unsigned n, uint8_t rex) {
    if (n == 1 && !rex && r >= 4 && r < 8) return XJit::M(XJit::RBP, XO(r) + 8 * (int32_t)(r - 4) + 1);
    return XJit::M(XJit::RBP, XO(r) + 8 * (int32_t)r);
}

// The translation of one block.
struct JitBuild {
    using J = XJit;
    J& j;
    bool user;
    // the flags: in the host's flags still (host), and in jitFl, not yet
    // merged into fl (pend: which bits)
    bool host = false;
    uint32_t pend = 0;
    std::vector<std::function<void()>> stubs;  // out-of-line code, after the block
    explicit JitBuild(J& jj, bool u) : j(jj), user(u) {}

    void capture(uint32_t m) { j.pushfq(); j.popM(J::M(J::RBP, XO(jitFl))); host = true; pend = m; }
    static void mergeCode(J& j, uint32_t m) {
        if (!m) return;
        j.ld(J::RAX, J::M(J::RBP, XO(jitFl)), 4);
        j.aluI(4, J::R(J::RAX), (int32_t)m, false);
        j.ld(J::RCX, J::M(J::RBP, XO(fl)), 8);
        j.aluI(4, J::R(J::RCX), (int32_t)~JF_ALL, true);
        j.alu(1, J::RAX, J::RCX, 8);
        j.st(J::M(J::RBP, XO(fl)), J::RAX, 8);
    }
    void merge() { mergeCode(j, pend); pend = 0; host = false; }
    // Leaves to rip `to` after `count` instructions, from a stub.
    void exitStub(uint8_t* site, uint64_t to, unsigned count, bool link = true) {
        const uint32_t m = pend;
        const bool u = user;
        stubs.push_back([this, site, to, count, m, link, u] {
            J::fix(site, j.p);
            mergeCode(j, m);
            if (link) { linkExit(j, to, count, u); return; }
            j.movI(J::RAX, to);
            j.st(J::M(J::RBP, XO(rip)), J::RAX, 8);
            j.movI(J::RAX, count);
            J::fix(j.jmp(), j.epi);
        });
    }
    // Leaves here.
    void exitNow(uint64_t to, unsigned count) {
        merge();
        linkExit(j, to, count, user);
    }
    // An exit to a known address that the run loop may link straight to
    // the block there: adds its count to jitDone, then jumps to that block's
    // chain entry if the link was made under this mapping (epoch).
    static void linkExit(J& j, uint64_t to, unsigned count, bool user) {
        j.enc(0, true, {0x81}, 0, J::M(J::RBP, XO(jitDone)));
        j.d32(count);
        j.enc(0, false, {0x81}, 7, J::M(J::RBP, XO(jitEpoch)));
        j.d32(0xffffffffu);
        uint8_t* ep = j.p - 4;
        uint8_t* a = j.jcc(5);
        uint8_t* b = j.jmp();  // ep + 11: patched to the next block
        J::fix(a, j.p);
        J::fix(b, j.p);
        j.movI(J::RAX, to);
        j.st(J::M(J::RBP, XO(rip)), J::RAX, 8);
        j.st(J::M(J::RBP, XO(jitLinkTo)), J::RAX, 8);
        j.movI(J::RAX, (uint64_t)ep);
        j.st(J::M(J::RBP, XO(jitLink)), J::RAX, 8);
        j.movB(J::M(J::RBP, XO(jitLinkUser)), user ? 1 : 0);
        j.movI(J::RAX, 0);
        J::fix(j.jmp(), j.epi);
    }
    // A fault in the instruction: rip is the run loop's (jitFaultLin).
    void faultStub(uint8_t* site, unsigned count, uint32_t m) {
        stubs.push_back([this, site, count, m] {
            J::fix(site, j.p);
            mergeCode(j, m);
            j.movI(J::RAX, count);
            J::fix(j.jmp(), j.epi);
        });
    }

    // r13 = the operand's offset (+ FS / GS base when seg): flags untouched
    void ea(const FastIns& e, uint64_t next, bool seg) {
        if (e.base == FR_RIP) j.movI(J::R13, next + (uint64_t)(int64_t)e.disp);
        else if (e.base == FR_NONE) j.movI(J::R13, (uint64_t)(int64_t)e.disp);
        else j.ld(J::R13, jG(e.base, 8, 1), 8);
        if (e.index != FR_NONE) {
            j.ld(J::RAX, jG(e.index, 8, 1), 8);
            j.lea(J::R13, J::MX(J::R13, J::RAX, e.scale, e.base < 16 ? e.disp : 0));
        } else if (e.base < 16 && e.disp) j.lea(J::R13, J::M(J::R13, e.disp));
        if (seg && e.seg != SEG_NONE) {
            j.ld(J::RAX, J::M(J::RBP, XO(sg) + (int32_t)(e.seg * sizeof(Seg) + offsetof(Seg, base))), 8);
            j.lea(J::R13, J::MX(J::R13, J::RAX, 0, 0));
        }
    }
    static bool stackSeg(const FastIns& e) { return e.seg == SEG_NONE && (e.base == 4 || e.base == 5); }
    // The translation cache lookup for r13: rcx = the entry's offset in Cpu,
    // eax = the page offset; jumps to `miss` (returned) when it is not there.
    void tlb(int32_t table, unsigned n, std::vector<uint8_t*>& miss) {
        j.movRR(J::RAX, J::R13);
        j.shI(5, J::RAX, 12);
        j.movRR(J::RCX, J::RAX, false);
        j.aluI(4, J::R(J::RCX), (int32_t)(Cpu::FAST_N - 1), false);
        j.shI(4, J::RCX, 4, false);
        j.lea(J::RAX, J::MX(J::RAX, J::RAX, 0, user ? 1 : 0));
        j.cmpRM(J::RAX, J::MX(J::RBP, J::RCX, 0, table));
        miss.push_back(j.jcc(5));
        j.movRR(J::RAX, J::R13, false);
        j.aluI(4, J::R(J::RAX), 0xfff, false);
        j.aluI(7, J::R(J::RAX), (int32_t)(0x1000 - n), false);
        miss.push_back(j.jcc(7));
        j.ld(J::RCX, J::MX(J::RBP, J::RCX, 0, table + 8), 8);
    }
    // rax = n bytes at r13 (zero-extended)
    void load(unsigned n, bool ss, uint64_t ins, unsigned count) {
        host = false;
        std::vector<uint8_t*> miss;
        tlb(XO(fastR), n, miss);
        j.ld(J::RAX, J::MX(J::RCX, J::RAX, 0, 0), n);
        uint8_t* done = j.p;
        const uint32_t m = pend;
        stubs.push_back([this, miss, done, n, ss, ins, count, m] {
            for (uint8_t* s : miss) J::fix(s, j.p);
            j.movRR(J::RDI, J::R12);
            j.movRR(J::RSI, J::RBP);
            j.movRR(J::RDX, J::R13);
            j.movI(J::RCX, n | (ss ? 0x100 : 0));
            j.movI(J::R8, ins);
            j.callAbs((const void*)&jitLd);
            j.movRR(J::RDX, J::RAX);
            j.cmpB0(J::M(J::RBP, XO(jitFaulted)));
            faultStub(j.jcc(5), count, m);
            j.movRR(J::RAX, J::RDX);
            J::fix(j.jmp(), done);
        });
    }
    // n bytes of r14 to r13; a slow store, or one into the code page, sets
    // jitStop. fm: the flags to merge if it faults (those from before the
    // instruction).
    void store(unsigned n, bool ss, uint64_t ins, unsigned count, uint32_t fm) {
        host = false;
        std::vector<uint8_t*> miss;
        tlb(XO(fastW), n, miss);
        j.st(J::MX(J::RCX, J::RAX, 0, 0), J::R14, n);
        j.cmpRM(J::RCX, J::M(J::RBP, XO(codeHost)));
        uint8_t* other = j.jcc(5);
        j.movB(J::M(J::RBP, XO(jitStop)), 1);
        J::fix(other, j.p);
        uint8_t* done = j.p;
        const uint32_t m = fm;
        stubs.push_back([this, miss, done, n, ss, ins, count, m] {
            for (uint8_t* s : miss) J::fix(s, j.p);
            j.movRR(J::RDI, J::R12);
            j.movRR(J::RSI, J::RBP);
            j.movRR(J::RDX, J::R13);
            j.movRR(J::RCX, J::R14);
            j.movI(J::R8, n | (ss ? 0x100 : 0));
            j.movI(J::R9, ins);
            j.callAbs((const void*)&jitSt);
            j.cmpB0(J::M(J::RBP, XO(jitFaulted)));
            faultStub(j.jcc(5), count, m);
            J::fix(j.jmp(), done);
        });
    }
    // After an instruction that stored: leave if a store asked to.
    void stopCheck(uint64_t next, unsigned count) {
        host = false;
        j.cmpB0(J::M(J::RBP, XO(jitStop)));
        exitStub(j.jcc(5), next, count, false);
    }
    // The host condition code that is true when guest condition cc is, after
    // whatever this emits.
    unsigned cond(unsigned cc) {
        if (host) return cc;
        const int32_t src = pend ? XO(jitFl) : XO(fl);
        static const uint32_t bit[6] = {0x800, 1, 0x40, 0x41, 0x80, 4};
        const unsigned k = cc >> 1;
        if (k < 6) j.testMI(J::M(J::RBP, src), bit[k]);
        else {
            j.ld(J::RAX, J::M(J::RBP, src), 4);
            j.movRR(J::RCX, J::RAX, false);
            j.shI(5, J::RCX, 4, false);
            j.alu(6, J::RCX, J::RAX, 4);  // bit 7: SF ^ OF
            j.aluI(4, J::R(J::RCX), 0x80, false);
            if (k == 7) { j.aluI(4, J::R(J::RAX), 0x40, false); j.alu(1, J::RAX, J::RCX, 4); }
            else j.movRR(J::RAX, J::RCX, false);
            j.alu(9, J::RAX, J::RAX, 4);
        }
        host = false;
        return (cc & 1) ? 4 : 5;  // E: the condition is false, NE: true
    }
    void carryIn() {
        if (host) return;
        j.btM0(J::M(J::RBP, pend ? XO(jitFl) : XO(fl)));
    }
    // #GP at instruction `ins` unless rax is canonical
    void canonRax(uint64_t ins, unsigned count) {
        host = false;
        j.movRR(J::RCX, J::RAX);
        j.shI(4, J::RCX, 16);
        j.shI(7, J::RCX, 16);
        j.cmpRM(J::RCX, J::R(J::RAX));
        uint8_t* bad = j.jcc(5);
        const uint32_t m = pend;
        J& jj = j;
        stubs.push_back([&jj, bad, ins, count, m] {
            J::fix(bad, jj.p);
            jj.movRR(J::RDI, J::RBP);
            jj.movI(J::RSI, ins);
            jj.callAbs((const void*)&jitGp);
            mergeCode(jj, m);
            jj.movI(J::RAX, count);
            J::fix(jj.jmp(), jj.epi);
        });
    }
    // Leaves to the rip in r15.
    void exitR15(unsigned count) {
        merge();
        j.enc(0, true, {0x81}, 0, J::M(J::RBP, XO(jitDone)));
        j.d32(count);
        // the block there, from the indirect-jump table
        j.movRR(J::RCX, J::R15);
        j.shI(5, J::RCX, 12);
        j.alu(6, J::RCX, J::R15, 8);
        j.aluI(4, J::R(J::RCX), (int32_t)(XJit::NJ - 1), false);
        j.lea(J::RCX, J::MX(J::RCX, J::RCX, 1, 0));
        j.shI(4, J::RCX, 3, false);
        j.movI(J::RAX, (uint64_t)j.jt);
        j.alu(0, J::RCX, J::RAX, 8);
        j.cmpRM(J::R15, J::M(J::RCX, 0));
        uint8_t* m1 = j.jcc(5);
        j.ld(J::RAX, J::M(J::RBP, XO(jitEpoch)), 4);
        if (user) { j.movI(J::RDX, 1ull << 32); j.alu(1, J::RAX, J::RDX, 8); }
        j.cmpRM(J::RAX, J::M(J::RCX, 8));
        uint8_t* m2 = j.jcc(5);
        j.enc(0, false, {0xff}, 4, J::M(J::RCX, 16));  // jmp [rcx + 16]
        J::fix(m1, j.p);
        J::fix(m2, j.p);
        j.st(J::M(J::RBP, XO(rip)), J::R15, 8);
        j.movI(J::RAX, 0);
        J::fix(j.jmp(), j.epi);
    }
    // rm (a register, or the memory operand) into rax, n bytes
    void rdRm(const FastIns& e, unsigned n, uint64_t next, uint64_t ins, unsigned count) {
        if (e.mem) { ea(e, next, true); load(n, stackSeg(e), ins, count); }
        else j.ld(J::RAX, jG(e.rm, n, e.rex), n);
    }
    // reg <- rax at size n (4: all 64 bits, the upper half zero)
    void wrReg(unsigned r, unsigned n, uint8_t rex, int src = J::RAX) { j.st(jG(r, n, rex), src, n == 4 ? 8 : n); }
};

static bool canon(uint64_t a) { return (uint64_t)((int64_t)(a << 16) >> 16) == a; }

// The watched region of guest RAM that host page h is in, and its page.
std::mutex jitWMu_;
std::vector<std::pair<const uint8_t*, std::pair<size_t, int>>> jitW_;
int jitRegion(const uint8_t* h, size_t& pg) {
    std::lock_guard<std::mutex> l(jitWMu_);
    for (auto& r : jitW_)
        if (h >= r.first && h < r.first + r.second.first) { pg = (size_t)(h - r.first) >> 12; return r.second.second; }
    for (auto& d : bus.devices()) {
        uint8_t* m = d->memory();
        if (!m || h < m || h >= m + d->size) continue;
        const int id = (d->size & 4095) ? -1 : WriteWatch::add(m, d->size);
        jitW_.push_back({m, {d->size, id}});
        pg = (size_t)(h - m) >> 12;
        return id;
    }
    return -1;
}

// Translates the block at c.rip (code page at c.codeHost) into b. False when
// its first instruction is not one it can take.
bool jitCompile(Cpu& c, XJit::Blk& b) {
    XJit& j = *c.jit;
    if (j.used + XJit::ROOM > XJit::BUF) {
        const XJit::Blk keep = b;
        j.flush();
        b = keep;
        c.jitLink = nullptr;
    }
    using J = XJit;
    const uint64_t lin0 = c.rip;
    const unsigned off0 = (unsigned)(lin0 & 0xfff);
    const uint8_t* page = c.codeHost;
    // the instructions first
    FastIns ins[JIT_MAX];
    unsigned n = 0, off = off0;
    bool ended = false;
    while (n < JIT_MAX && off < 0x1000) {
        FastIns& e = ins[n];
        if (!fDecode(page + off, 0x1000 - off, e)) break;
        if (e.kind == FK_NONE) break;
        const uint64_t next = lin0 + (off - off0) + e.len;
        if (e.kind == FK_SHIFT && (e.src || (e.imm & (e.n == 8 ? 63 : 31)) == 0)) break;  // by CL: the interpreter
        if ((e.kind == FK_JMP || e.kind == FK_CALL || e.kind == FK_JCC) && !canon(next + (uint64_t)e.imm)) break;
        off += e.len;
        n++;
        if (e.kind == FK_JMP || e.kind == FK_CALL || e.kind == FK_RET || e.kind == FK_JMPI || e.kind == FK_CALLI) { ended = true; break; }
    }
    if (!n) return false;
    const unsigned len = off - off0;
    // the bytes, the write count last seen, the chain entry, then the code
    uint8_t* bytes = j.buf + j.used;
    memcpy(bytes, page + off0, len);
    uint32_t* seen = (uint32_t*)(((uintptr_t)(bytes + len) + 7) & ~(uintptr_t)7);
    j.p = (uint8_t*)(((uintptr_t)(seen + 2) + 15) & ~(uintptr_t)15);
    b.gen = nullptr;
    b.seen = nullptr;
    b.chain = nullptr;
    b.watched = false;
    b.host = page;
    size_t wpg = 0;
    const int wid = jitRegion(page, wpg);
    if (wid >= 0 && WriteWatch::watch(wid, wpg)) {
        b.gen = WriteWatch::genPtr(wid, wpg);
        b.wid = (int16_t)wid;
        b.wpg = (uint32_t)wpg;
        b.seen = seen;
        b.watched = true;
        b.rewatch = 0;
        *seen = b.gen->load(std::memory_order_acquire);
        // a jump from another block: back to the run loop at this block if
        // the budget does not hold it, an interrupt is waiting, or the
        // code page was written since it was last found unchanged
        uint8_t* back = j.p;
        j.movI(J::RAX, lin0);
        j.st(J::M(J::RBP, XO(rip)), J::RAX, 8);
        j.movI(J::RAX, 0);
        j.st(J::M(J::RBP, XO(jitLink)), J::RAX, 8);
        J::fix(j.jmp(), j.epi);
        b.chain = j.p;
        j.ld(J::RAX, J::M(J::RBP, XO(jitDone)), 8);
        j.lea(J::RAX, J::M(J::RAX, (int32_t)n));
        j.cmpRM(J::RAX, J::M(J::RBP, XO(jitBudget)));
        J::fix(j.jcc(7), back);
        j.cmpB0(J::M(J::RBP, XO(pending)));
        J::fix(j.jcc(5), back);
        j.cmpB0(J::M(J::RBP, XO(nmiPending)));
        J::fix(j.jcc(5), back);
        j.movI(J::RAX, (uint64_t)b.gen);
        j.ld(J::RAX, J::M(J::RAX, 0), 4);
        j.movI(J::RCX, (uint64_t)seen);
        j.enc(0, false, {0x3b}, J::RAX, J::M(J::RCX, 0));
        J::fix(j.jcc(5), back);
    }
    uint8_t* code = j.p;
    JitBuild g(j, c.cpl == 3);
    uint64_t lin = lin0;
    for (unsigned i = 0; i < n; i++) {
        const FastIns& e = ins[i];
        const uint64_t next = lin + e.len;
        const unsigned cnt = i + 1;
        const unsigned w = e.n;
        bool stored = false;
        switch (e.kind) {
            case FK_ALU_RM_R: case FK_ALU_R_RM: case FK_ALU_RM_I: {
                const bool toRm = e.kind != FK_ALU_R_RM;
                const unsigned op = e.op;
                if (op == 8) {  // MOV
                    if (e.kind == FK_ALU_R_RM) {
                        if (e.mem) { g.ea(e, next, true); g.load(w, JitBuild::stackSeg(e), lin, cnt); }
                        else j.ld(J::RAX, jG(e.rm, w, e.rex), w);
                        g.wrReg(e.reg, w, e.rex);
                    } else {
                        const bool imm = e.kind == FK_ALU_RM_I;
                        const uint64_t iv = w == 4 ? (uint32_t)e.imm : (uint64_t)e.imm;
                        if (e.mem) {
                            g.ea(e, next, true);
                            if (imm) j.movI(J::R14, iv); else j.ld(J::R14, jG(e.reg, w, e.rex), w);
                            g.store(w, JitBuild::stackSeg(e), lin, cnt, g.pend);
                            stored = true;
                        } else {
                            if (imm) j.movI(J::RAX, iv); else j.ld(J::RAX, jG(e.reg, w, e.rex), w);
                            g.wrReg(e.rm, w, e.rex);
                        }
                    }
                    break;
                }
                // the ALU group and TEST: rax op= rdx
                const bool rmw = toRm && e.mem && op != 7 && op != 9;
                if (rmw) g.merge();  // a fault in the store leaves the flags as they were
                const uint32_t pre = g.pend;
                if (e.mem) {
                    g.ea(e, next, true);
                    g.load(w, JitBuild::stackSeg(e), lin, cnt);
                }
                if (toRm) {
                    if (!e.mem) j.ld(J::RAX, jG(e.rm, w, e.rex), w);
                    if (e.kind == FK_ALU_RM_I) j.movI(J::RDX, (uint64_t)e.imm);
                    else j.ld(J::RDX, jG(e.reg, w, e.rex), w);
                } else {
                    if (e.mem) j.movRR(J::RDX, J::RAX);
                    else j.ld(J::RDX, jG(e.rm, w, e.rex), w);
                    j.ld(J::RAX, jG(e.reg, w, e.rex), w);
                }
                if (op == 2 || op == 3) g.carryIn();
                j.alu(op, J::RAX, J::RDX, w);
                g.capture(op == 1 || op == 4 || op == 6 || op == 9 ? JF_LOGIC : JF_ALL);
                if (op == 7 || op == 9) break;
                if (rmw) {
                    j.movRR(J::R14, J::RAX);
                    g.store(w, JitBuild::stackSeg(e), lin, cnt, pre);
                    stored = true;
                } else g.wrReg(toRm ? e.rm : e.reg, w, e.rex);
                break;
            }
            case FK_MOV_R_I: j.movI(J::RAX, (uint64_t)e.imm); g.wrReg(e.reg, w, e.rex); break;
            case FK_LEA:
                g.ea(e, next, false);
                if (w == 4) j.movRR(J::R13, J::R13, false);
                g.wrReg(e.reg, 8, e.rex, J::R13);
                break;
            case FK_MOVZX: case FK_MOVSX:
                if (e.mem) { g.ea(e, next, true); g.load(e.src, JitBuild::stackSeg(e), lin, cnt); }
                else j.ld(J::RAX, jG(e.rm, e.src, e.rex), e.src);
                if (e.kind == FK_MOVSX) {
                    j.sx(J::RAX, J::RAX, e.src);
                    if (w == 4) j.movRR(J::RAX, J::RAX, false);
                }
                g.wrReg(e.reg, w, e.rex);
                break;
            case FK_SHIFT: {
                const unsigned k = (unsigned)(e.imm & (w == 8 ? 63 : 31));
                if (e.op >= 4 && k < 8 * w) {
                    // SHL, SHR, SAR by less than the width: the host's, with
                    // AF clear and OF as the interpreter has it past a count
                    // of 1 (SHL: the top bit xor CF; SHR, SAR: clear)
                    if (e.mem) g.merge();
                    const uint32_t pre = g.pend;
                    g.rdRm(e, w, next, lin, cnt);
                    j.enc(w, w == 8, {(uint8_t)(w == 1 ? 0xc0 : 0xc1)}, e.op, J::R(J::RAX), w == 1);
                    j.b((uint8_t)k);
                    g.capture(k == 1 ? JF_LOGIC : (JF_LOGIC & ~0x800u));
                    if (k > 1 && (e.op == 4 || e.op == 6)) {
                        j.movRR(J::RCX, J::RAX);
                        j.shI(5, J::RCX, 8 * w - 1);
                        j.enc(0, true, {0x33}, J::RCX, J::M(J::RBP, XO(jitFl)));
                        j.aluI(4, J::R(J::RCX), 1, false);
                        j.shI(4, J::RCX, 11, false);
                        j.ld(J::RDX, J::M(J::RBP, XO(jitFl)), 8);
                        j.aluI(4, J::R(J::RDX), (int32_t)~0x800, true);
                        j.alu(1, J::RDX, J::RCX, 8);
                        j.st(J::M(J::RBP, XO(jitFl)), J::RDX, 8);
                        g.host = false;
                        g.pend = JF_LOGIC;
                    }
                    if (e.mem) {
                        j.movRR(J::R14, J::RAX);
                        g.store(w, JitBuild::stackSeg(e), lin, cnt, pre);
                        stored = true;
                    } else g.wrReg(e.rm, w, e.rex);
                    break;
                }
                g.merge();
                if (e.mem) { g.ea(e, next, true); g.load(w, JitBuild::stackSeg(e), lin, cnt); }
                else j.ld(J::RAX, jG(e.rm, w, e.rex), w);
                j.movRR(J::RDI, J::RBP);
                j.movRR(J::RSI, J::RAX);
                j.movI(J::RDX, e.op | w << 4 | k << 8);
                j.callAbs((const void*)&jitShift);
                if (e.mem) {
                    j.movRR(J::R14, J::RAX);
                    g.store(w, JitBuild::stackSeg(e), lin, cnt, g.pend);
                    stored = true;
                } else g.wrReg(e.rm, w, e.rex);
                break;
            }
            case FK_PUSH:
                j.ld(J::R14, jG(e.reg, 8, 1), 8);
                j.ld(J::R13, jG(4, 8, 1), 8);
                j.lea(J::R13, J::M(J::R13, -8));
                g.store(8, true, lin, cnt, g.pend);
                j.st(jG(4, 8, 1), J::R13, 8);
                stored = true;
                break;
            case FK_POP:
                j.ld(J::R13, jG(4, 8, 1), 8);
                g.load(8, true, lin, cnt);
                j.lea(J::R13, J::M(J::R13, 8));
                j.st(jG(4, 8, 1), J::R13, 8);
                j.st(jG(e.reg, 8, 1), J::RAX, 8);
                break;
            case FK_CALL:
                j.ld(J::R13, jG(4, 8, 1), 8);
                j.lea(J::R13, J::M(J::R13, -8));
                j.movI(J::R14, next);
                g.store(8, true, lin, cnt, g.pend);
                j.st(jG(4, 8, 1), J::R13, 8);
                g.exitNow(next + (uint64_t)e.imm, cnt);
                break;
            case FK_CALLI: case FK_JMPI:
                g.rdRm(e, 8, next, lin, cnt);
                g.canonRax(lin, cnt);
                j.movRR(J::R15, J::RAX);
                if (e.kind == FK_CALLI) {
                    j.ld(J::R13, jG(4, 8, 1), 8);
                    j.lea(J::R13, J::M(J::R13, -8));
                    j.movI(J::R14, next);
                    g.store(8, true, lin, cnt, g.pend);
                    j.st(jG(4, 8, 1), J::R13, 8);
                }
                g.exitR15(cnt);
                break;
            case FK_INCDEC: case FK_NOTNEG: {
                const bool flags = e.kind == FK_INCDEC || e.op == 3;
                if (e.mem && flags) g.merge();
                const uint32_t pre = g.pend;
                g.rdRm(e, w, next, lin, cnt);
                if (e.kind == FK_INCDEC) g.carryIn();
                j.enc(w, w == 8, {(uint8_t)(e.kind == FK_INCDEC ? (w == 1 ? 0xfe : 0xff) : (w == 1 ? 0xf6 : 0xf7))}, e.op, J::R(J::RAX), w == 1);
                if (flags) g.capture(JF_ALL);
                if (e.mem) {
                    j.movRR(J::R14, J::RAX);
                    g.store(w, JitBuild::stackSeg(e), lin, cnt, pre);
                    stored = true;
                } else g.wrReg(e.rm, w, e.rex);
                break;
            }
            case FK_SETCC: {
                if (e.mem) g.ea(e, next, true);
                const unsigned hc = g.cond(e.op);
                j.enc(0, false, {0x0f, (uint8_t)(0x90 + hc)}, 0, J::R(J::R14), true);
                if (e.mem) {
                    g.store(1, JitBuild::stackSeg(e), lin, cnt, g.pend);
                    stored = true;
                } else g.wrReg(e.rm, 1, e.rex, J::R14);
                break;
            }
            case FK_IMUL: {
                g.rdRm(e, w, next, lin, cnt);
                j.movRR(J::RDX, J::RAX);
                if (e.src) {
                    j.enc(w, w == 8, {0x69}, J::RAX, J::R(J::RDX));
                    if (w == 2) { j.b((uint8_t)e.imm); j.b((uint8_t)(e.imm >> 8)); }
                    else j.d32((uint32_t)e.imm);
                } else {
                    j.ld(J::RAX, jG(e.reg, w, e.rex), w);
                    j.enc(w, w == 8, {0x0f, 0xaf}, J::RAX, J::R(J::RDX));
                }
                // CF and OF from the host; SF, ZF and PF of the result, AF clear, as the interpreter
                j.pushfq();
                j.popM(J::M(J::RBP, XO(jitFl)));
                j.alu(9, J::RAX, J::RAX, w);
                j.pushfq();
                j.b(0x59);  // pop rcx
                j.aluI(4, J::R(J::RCX), 0xc4, false);
                j.ld(J::RDX, J::M(J::RBP, XO(jitFl)), 4);
                j.aluI(4, J::R(J::RDX), 0x801, false);
                j.alu(1, J::RDX, J::RCX, 4);
                j.st(J::M(J::RBP, XO(jitFl)), J::RDX, 8);
                g.host = false;
                g.pend = JF_ALL;
                g.wrReg(e.reg, w, e.rex);
                break;
            }
            case FK_RET: {
                j.ld(J::R13, jG(4, 8, 1), 8);
                g.load(8, true, lin, cnt);
                g.canonRax(lin, cnt);
                j.lea(J::R13, J::M(J::R13, 8));
                j.st(jG(4, 8, 1), J::R13, 8);
                j.movRR(J::R15, J::RAX);
                g.exitR15(cnt);
                break;
            }
            case FK_JMP: g.exitNow(next + (uint64_t)e.imm, cnt); break;
            case FK_JCC: {
                const unsigned hc = g.cond(e.op);
                g.exitStub(j.jcc(hc), next + (uint64_t)e.imm, cnt);
                break;
            }
            case FK_CMOV:
                if (e.mem) { g.ea(e, next, true); g.load(w, JitBuild::stackSeg(e), lin, cnt); j.movRR(J::RDX, J::RAX); }
                else j.ld(J::RDX, jG(e.rm, w, e.rex), w);
                j.ld(J::R14, jG(e.reg, w, e.rex), w);
                j.cmov(g.cond(e.op), J::R14, J::RDX, w == 8);
                g.wrReg(e.reg, w, e.rex, J::R14);
                break;
            default: break;  // FK_NOP
        }
        if (stored && e.kind != FK_CALL && e.kind != FK_CALLI) g.stopCheck(next, cnt);
        lin = next;
    }
    if (!ended) g.exitNow(lin, n);
    for (size_t k = 0; k < g.stubs.size(); k++) {  // a stub may add stubs
        auto f = std::move(g.stubs[k]);
        f();
    }
    j.used = (size_t)(j.p - j.buf);
    b.code = code;
    b.bytes = bytes;
    b.len = (uint16_t)len;
    b.n = (uint8_t)n;
    j.compiled++;
    return true;
}

// Runs the translated block at rip, translating it when it has come up
// often enough: how many instructions ran (0: none, the interpreter goes on).
unsigned jitRun(Cpu& c, uint64_t budget) {
    if (!c.jit) {
        c.jit = std::make_unique<XJit>();
        if (c.jit->failed) jitOn = false;
    }
    XJit& j = *c.jit;
    if (j.failed) return 0;
    const uint64_t lin = c.rip;
    const uint8_t user = c.cpl == 3;
    const uint64_t key = (lin >> 12) << 1 | user;
    if (c.codeKey != key) {
        const Cpu::Fast& f = c.fastX[(lin >> 12) & (Cpu::FAST_N - 1)];
        if (f.key != key) return 0;
        c.codeHost = f.host;
        c.codeKey = key;
    }
    XJit::Blk& b = j.tab[XJit::slot(lin)];
    if (b.lin != lin || b.user != user) {
        b = XJit::Blk{};
        b.lin = lin;
        b.user = user;
        b.hot = 1;
        return 0;
    }
    if (!b.code) {
        if (b.hot == 255 || ++b.hot < JIT_HOT) return 0;
        if (!jitCompile(c, b)) { b.hot = 255; return 0; }
    } else if (!(b.watched && b.host == c.codeHost && b.gen->load(std::memory_order_acquire) == *b.seen)) {
        // the page was written (or another one is mapped here): compare
        if (memcmp(c.codeHost + (lin & 0xfff), b.bytes, b.len)) {
            if (b.seen) *b.seen = JIT_NOSEEN;  // no jumps into it
            b.code = nullptr;
            b.hot = 1;
            return 0;  // the code changed: learn it again
        }
        if (b.watched && b.host == c.codeHost) {
            // unchanged: watch the page again, unless it keeps being written
            if (b.rewatch < 16 && WriteWatch::watch(b.wid, b.wpg)) {
                b.rewatch++;
                *b.seen = b.gen->load(std::memory_order_acquire);
            } else {
                *b.seen = JIT_NOSEEN;
                b.watched = false;
            }
        }
    }
    if (b.n > budget) return 0;
    if (c.jitLink && b.chain && b.watched && *b.seen == b.gen->load(std::memory_order_relaxed) && c.jitLinkTo == lin && c.jitLinkUser == user) {
        // the block that ran last left for this one: jump straight here
        uint8_t* rel = c.jitLink + 11;
        const int32_t v = (int32_t)(b.chain - (rel + 4));
        memcpy(rel, &v, 4);
        memcpy(c.jitLink, &c.jitEpoch, 4);
    }
    c.jitLink = nullptr;
    if (b.chain && b.watched) j.jt[XJit::jslot(lin)] = XJit::Jt{lin, c.jitEpoch | (uint64_t)user << 32, b.chain};
    c.intShadow = false;
    c.jitStop = 0;
    c.jitDone = 0;
    c.jitBudget = budget;
    const unsigned k = j.enter(&c, b.code, this) + (unsigned)c.jitDone;
    if (c.jitFaulted) {
        c.jitFaulted = 0;
        c.rip = c.jitFaultLin;
        raise(c, c.jitFault.vec, c.jitFault.hasErr, c.jitFault.err, c.jitFaultLin, false);
    }
    return k;
}
#undef XO
#pragma GCC diagnostic pop
#else
unsigned jitRun(Cpu&, uint64_t) { return 0; }
#endif
