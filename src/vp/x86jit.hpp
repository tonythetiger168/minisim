// x86jit.hpp - the code buffer, the block table and the instruction emitter
// of the x86-64 model's translator (the translation itself is x86jit.inc).
// One per processor, so processors on their own threads (-mt) share
// nothing here.
//
// Translated code runs with rbp pointing to the processor (Cpu) and r12 to
// the machine; r13 and r14 hold a memory operand's linear address and the
// value to store across a call into the machine. A block returns, in eax,
// how many instructions it ran.
#pragma once

#include <cstdint>
#include <cstring>
#include <atomic>
#include <initializer_list>

#if defined(__x86_64__) && (defined(__linux__) || defined(__APPLE__))
#include <sys/mman.h>
#define MVPLAT_X86_JIT 1
#else
#define MVPLAT_X86_JIT 0
#endif

namespace vp {
namespace x86 {

struct XJit {
    static constexpr size_t BUF = 16u << 20;
    static constexpr size_t ROOM = 64u << 10;  // the most one block can take
    static constexpr unsigned NB = 1u << 16;   // block table entries
    // A block: the linear address it starts at, at which privilege, the
    // guest bytes it was translated from (kept in the buffer before the
    // code; checked against the code page at every entry), its code.
    struct Blk {
        uint64_t lin = ~0ull;
        uint8_t* code = nullptr;
        const uint8_t* bytes = nullptr;
        uint16_t len = 0;   // guest bytes
        uint8_t n = 0;      // instructions, at most
        uint8_t user = 0;
        uint8_t hot = 0;    // runs seen before it is translated; 255: not translatable
        // With the code page watched (wtrack.hpp): its write count, the
        // count when the block was last found unchanged (in the buffer, read
        // by blocks that jump here), the page, the entry for those jumps.
        const std::atomic<uint32_t>* gen = nullptr;
        uint32_t* seen = nullptr;
        const uint8_t* host = nullptr;
        uint8_t* chain = nullptr;
        int16_t wid = -1;
        uint8_t rewatch = 0;
        bool watched = false;  // the page is watched: unchanged while its count is *seen
        uint32_t wpg = 0;
    };
    uint8_t* buf = nullptr;
    size_t used = 0, codeStart = 0;
    uint8_t* epi = nullptr;
    unsigned (*enter)(void* cpu, uint8_t* code, void* machine) = nullptr;
    Blk* tab = nullptr;
    // Where an indirect jump (RET, JMP / CALL through a register or memory)
    // goes on without the run loop: by target, the epoch and privilege it
    // was entered under (epoch | user << 32), the block's chain entry.
    struct Jt { uint64_t lin, tag; uint8_t* code; };
    static constexpr unsigned NJ = 4096;
    Jt* jt = nullptr;
    static unsigned jslot(uint64_t lin) { return (unsigned)((lin ^ (lin >> 12)) & (NJ - 1)); }
    bool failed = false;
    uint64_t compiled = 0, flushes = 0;

    XJit() {
#if MVPLAT_X86_JIT
        void* m = mmap(nullptr, BUF, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) { failed = true; return; }
        buf = (uint8_t*)m;
        tab = new Blk[NB];
        jt = new Jt[NJ];
        for (unsigned i = 0; i < NJ; i++) jt[i] = Jt{~0ull, 0, nullptr};
        prologue();
#else
        failed = true;
#endif
    }
    ~XJit() {
#if MVPLAT_X86_JIT
        if (buf) munmap(buf, BUF);
        delete[] tab;
        delete[] jt;
#endif
    }
    XJit(const XJit&) = delete;
    XJit& operator=(const XJit&) = delete;

    static unsigned slot(uint64_t lin) { return (unsigned)((lin ^ (lin >> 14)) & (NB - 1)); }
    void flush() {
        used = codeStart;
        for (unsigned i = 0; i < NB; i++) tab[i] = Blk{};
        for (unsigned i = 0; i < NJ; i++) jt[i] = Jt{~0ull, 0, nullptr};
        flushes++;
    }

    // ---------------------------------------------------------------- emitter
    enum Reg { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
    uint8_t* p = nullptr;
    void b(uint8_t v) { *p++ = v; }
    void d32(uint32_t v) { memcpy(p, &v, 4); p += 4; }
    void q64(uint64_t v) { memcpy(p, &v, 8); p += 8; }
    // An operand: a register, [base + disp] or [base + index << scale + disp].
    struct Op { int kind, base, index, scale; int32_t disp; };
    static Op R(int r) { return {0, r, 0, 0, 0}; }
    static Op M(int base, int32_t disp) { return {1, base, 0, 0, disp}; }
    static Op MX(int base, int index, int scale, int32_t disp) { return {2, base, index, scale, disp}; }
    // [66] [REX] opcode, ModRM (SIB, displacement) for `reg` and operand o.
    // byteRegs: the operands are byte registers (REX for spl..dil).
    void enc(unsigned n, bool w, std::initializer_list<uint8_t> opc, int reg, const Op& o, bool byteRegs = false) {
        if (n == 2) b(0x66);
        const uint8_t rx = (uint8_t)(0x40 | (w ? 8 : 0) | ((reg >> 3 & 1) << 2) | (o.kind == 2 ? (o.index >> 3 & 1) << 1 : 0) | (o.base >> 3 & 1));
        const bool force = byteRegs && ((reg >= 4 && reg < 8) || (o.kind == 0 && o.base >= 4 && o.base < 8));
        if (rx != 0x40 || force) b(rx);
        for (uint8_t c : opc) b(c);
        const int bb = o.base & 7;
        if (o.kind == 0) { b((uint8_t)(0xc0 | (reg & 7) << 3 | bb)); return; }
        if (o.kind == 2) {
            b((uint8_t)(0x84 | (reg & 7) << 3));
            b((uint8_t)(o.scale << 6 | (o.index & 7) << 3 | bb));
            d32((uint32_t)o.disp);
            return;
        }
        if (o.disp == 0 && bb != 5) {
            b((uint8_t)((reg & 7) << 3 | bb));
            if (bb == 4) b(0x24);
        } else if (o.disp >= -128 && o.disp <= 127) {
            b((uint8_t)(0x40 | (reg & 7) << 3 | bb));
            if (bb == 4) b(0x24);
            b((uint8_t)o.disp);
        } else {
            b((uint8_t)(0x80 | (reg & 7) << 3 | bb));
            if (bb == 4) b(0x24);
            d32((uint32_t)o.disp);
        }
    }
    // dst = n bytes at o, zero-extended
    void ld(int dst, const Op& o, unsigned n) {
        if (n == 8) enc(0, true, {0x8b}, dst, o);
        else if (n == 4) enc(0, false, {0x8b}, dst, o);
        else if (n == 2) enc(0, false, {0x0f, 0xb7}, dst, o);
        else enc(0, false, {0x0f, 0xb6}, dst, o, true);
    }
    // n bytes of src to o
    void st(const Op& o, int src, unsigned n) {
        if (n == 8) enc(0, true, {0x89}, src, o);
        else if (n == 4) enc(0, false, {0x89}, src, o);
        else if (n == 2) enc(2, false, {0x89}, src, o);
        else enc(0, false, {0x88}, src, o, true);
    }
    // dst = sign-extended low n bytes of src, 64 bits
    void sx(int dst, int src, unsigned n) {
        if (n == 1) enc(0, true, {0x0f, 0xbe}, dst, R(src));
        else if (n == 2) enc(0, true, {0x0f, 0xbf}, dst, R(src));
        else enc(0, true, {0x63}, dst, R(src));
    }
    // dst op= src at size n: op 0-7 the ALU group, 9 TEST
    void alu(unsigned op, int dst, int src, unsigned n) {
        const uint8_t o = op == 9 ? (n == 1 ? 0x84 : 0x85) : (uint8_t)(op * 8 + (n == 1 ? 0 : 1));
        enc(n, n == 8, {o}, src, R(dst), n == 1);
    }
    void movRR(int dst, int src, bool w = true) { enc(0, w, {0x89}, src, R(dst)); }
    void movI(int r, uint64_t v) {
        if ((int64_t)v == (int32_t)v) { enc(0, true, {0xc7}, 0, R(r)); d32((uint32_t)v); }
        else if (v <= 0xffffffffu) { if (r >= 8) b(0x41); b((uint8_t)(0xb8 + (r & 7))); d32((uint32_t)v); }
        else { b((uint8_t)(0x48 | (r >> 3))); b((uint8_t)(0xb8 + (r & 7))); q64(v); }
    }
    void lea(int dst, const Op& o) { enc(0, true, {0x8d}, dst, o); }
    void aluI(unsigned ext, const Op& o, int32_t imm, bool w) { enc(0, w, {0x81}, (int)ext, o); d32((uint32_t)imm); }
    void shI(unsigned ext, int r, unsigned k, bool w = true) { enc(0, w, {0xc1}, (int)ext, R(r)); b((uint8_t)k); }
    void cmpRM(int r, const Op& o) { enc(0, true, {0x3b}, r, o); }
    void testMI(const Op& o, uint32_t imm) { enc(0, false, {0xf7}, 0, o); d32(imm); }
    void btM0(const Op& o) { enc(0, true, {0x0f, 0xba}, 4, o); b(0); }
    void cmpB0(const Op& o) { enc(0, false, {0x80}, 7, o); b(0); }
    void movB(const Op& o, uint8_t v) { enc(0, false, {0xc6}, 0, o); b(v); }
    void cmov(unsigned cc, int dst, int src, bool w) { enc(0, w, {0x0f, (uint8_t)(0x40 + cc)}, dst, R(src)); }
    void pushfq() { b(0x9c); }
    void popM(const Op& o) { enc(0, false, {0x8f}, 0, o); }
    void callAbs(const void* f) { movI(RAX, (uint64_t)f); b(0xff); b(0xd0); }
    uint8_t* jcc(unsigned cc) { b(0x0f); b((uint8_t)(0x80 + cc)); d32(0); return p - 4; }
    uint8_t* jmp() { b(0xe9); d32(0); return p - 4; }
    static void fix(uint8_t* rel, const uint8_t* to) {
        const int32_t v = (int32_t)(to - (rel + 4));
        memcpy(rel, &v, 4);
    }

private:
    // enter(cpu = rdi, code = rsi, machine = rdx): save the callee-saved
    // registers, align the stack for calls, jump to the block. The epilogue
    // (count in eax) returns from enter.
    void prologue() {
        p = buf;
        enter = (unsigned (*)(void*, uint8_t*, void*))p;
        for (int r : {RBX, RBP, R12, R13, R14, R15}) { if (r >= 8) b(0x41); b((uint8_t)(0x50 + (r & 7))); }
        b(0x48); b(0x83); b(0xec); b(8);  // sub rsp, 8
        movRR(RBP, RDI);
        movRR(R12, RDX);
        b(0xff); b(0xe6);  // jmp rsi
        epi = p;
        b(0x48); b(0x83); b(0xc4); b(8);  // add rsp, 8
        for (int r : {R15, R14, R13, R12, RBP, RBX}) { if (r >= 8) b(0x41); b((uint8_t)(0x58 + (r & 7))); }
        b(0xc3);
        codeStart = (size_t)(p - buf + 63) & ~(size_t)63;
        used = codeStart;
    }
};

}  // namespace x86
}  // namespace vp
