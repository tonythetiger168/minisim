// difftest_ref.cpp - mvplat as the reference model of DiffTest.
//
// DiffTest (github.com/OpenXiangShan/difftest) checks a RISC-V design
// instruction by instruction: each time the design commits instructions it
// runs the same number on a reference model and compares the registers.
// The reference is a shared library with a fixed set of C functions
// (difftest_init, difftest_regcpy, difftest_exec, ...), the interface NEMU
// and Spike export. This file builds mvplat's engine into such a library,
// libmvplat_ref.so, so any design wired to DiffTest can use mvplat instead:
//
//   emu --diff <prefix>/lib/minisim/libmvplat_ref.so -i prog.bin
//
// One hart, RAM at 0x8000_0000 (2 GiB unless difftest_set_ramsize says
// otherwise) and a 64 KiB flash at 0x1000_0000 and 4 KiB at 0x4000_0000,
// where Rocket Chip and NutShell start, each holding a jump to
// 0x8000_0000 until difftest_load_flash replaces it. Nothing else: the
// design's device accesses are not run on the reference (DiffTest copies
// the design's registers over instead), and interrupts are taken only when
// difftest_raise_intr says the design took one.
//
// The register block DiffTest passes (difftest_regcpy) depends on how the
// design was configured. DiffTest gives its size to difftest_init_v2; two
// layouts are known: integer registers, CSRs and pc (no floating point:
// NutShell), and the same with the floating-point registers and fcsr
// (Rocket Chip). misa then reports IMAC or IMAFDC (with S and U), so a
// design without F also has floating-point instructions illegal here; with
// floating point, mstatus.FS reads Dirty whenever it is not Off, as on
// Rocket Chip. Neither has PMP (as in the DiffTest configurations of
// NEMU and Spike for them): its CSRs are illegal and user mode reaches all
// memory. Misaligned loads and stores trap, and with floating point
// marchid and mimpid are Rocket Chip's (1 and 0x20181004).
// Store comparison (difftest_store_commit) is not done yet: it returns 0.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

#include "vp/devices.hpp"
#include "vp/machine.hpp"

namespace {

using vp::Hart;
using vp::Machine;

constexpr uint64_t RAM_BASE = 0x80000000ull;
struct Flash { uint64_t base, size; };
constexpr Flash FLASHES[] = {{0x10000000ull, 0x10000}, {0x40000000ull, 0x1000}};

// The CSR part of DiffTest's register block, in its order.
struct Csrs {
    uint64_t priv, mstatus, sstatus, mepc, sepc, mtval, stval, mtvec, stvec, mcause, scause, satp, mip, mie,
        mscratch, sscratch, mideleg, medeleg;
};
static_assert(sizeof(Csrs) == 18 * 8);
constexpr unsigned SIZE_INT = (32 + 18 + 1) * 8;            // gpr, CSRs, pc
constexpr unsigned SIZE_FP = (32 + 32 + 18 + 1 + 1) * 8;    // gpr, fpr, CSRs, pc, fcsr

constexpr uint64_t MISA_I = 1u << 8, MISA_M = 1u << 12, MISA_A = 1u << 0, MISA_C = 1u << 2, MISA_F = 1u << 5,
                   MISA_D = 1u << 3, MISA_S = 1u << 18, MISA_U = 1u << 20;

struct Ref {
    Machine m;
    Hart* h = nullptr;
    bool fp = true;
    uint64_t ramSize = 2ull << 30;
    std::vector<vp::Ram*> flash;

    void build() {
        auto ram = std::make_unique<vp::Ram>(ramSize, true);
        ram->name = "ram";
        ram->base = RAM_BASE;
        m.bus.add(std::move(ram));
        for (const Flash& f : FLASHES) {
            auto r = std::make_unique<vp::Ram>(f.size, false);
            r->name = "flash";
            r->base = f.base;
            flash.push_back(r.get());
            m.bus.add(std::move(r));
        }
        m.addHarts(1, RAM_BASE);
        m.jit = false;
        h = m.harts[0].get();
        h->rv64 = true;
        h->refMode = true;
        h->pmpEntries = 0;  // as the DiffTest references for both (CONFIG_PMP_NUM 0)
        h->alignTrap = true;  // both leave misaligned accesses to software
        h->triggers = 0;  // CONFIG_TRIGGER_NUM 0 on both
        if (fp) {  // Rocket Chip, as its DiffTest reference has it
            h->archId = 1;
            h->implId = 0x20181004;
            h->misaWritable = MISA_M | MISA_A | MISA_F | MISA_D | MISA_C;
            h->misalignFetchTval = false;  // Rocket writes 0 to mtval for a misaligned target
            // no delegation of access faults (instruction, load, store)
            h->medelegMask &= ~((1u << 1) | (1u << 5) | (1u << 7));
        }
        h->misa = MISA_I | MISA_M | MISA_A | MISA_C | MISA_S | MISA_U | (fp ? MISA_F | MISA_D : 0);
        // addiw t0, zero, 1; slli t0, t0, 31; jr t0
        const uint32_t stub[] = {0x0010029bu, 0x01f29293u, 0x00028067u};
        for (vp::Ram* f : flash) memcpy(f->memory(), stub, sizeof stub);
        m.start();
    }

    // One instruction, or the trap it raises; WFI does not wait.
    void step() {
        h->stepping = true;
        m.exec(*h, h->cycle + (1ull << 40));
        h->stepping = false;
        h->stopSig = 0;
        h->wfi = false;
        fsDirty();
    }
    // Rocket Chip does not track the floating-point state's Initial and
    // Clean (haveFSDirty off): FS reads Dirty whenever it is not Off, which
    // the spec allows (privileged ISA 3.1.6.6). The block with floating
    // point is Rocket Chip's, so do the same there.
    void fsDirty() {
        if (fp && (h->mstatus & vp::MSTATUS_FS)) h->mstatus |= vp::MSTATUS_FS;
    }

    void csrw(unsigned csr, uint64_t v) {
        const uint8_t p = h->priv;
        h->priv = 3;
        m.csrWrite(*h, csr, v);
        h->priv = p;
    }
    uint64_t csrr(unsigned csr) {
        const uint8_t p = h->priv;
        h->priv = 3;
        uint64_t v = 0;
        m.csrRead(*h, csr, v);
        h->priv = p;
        return v;
    }

    void get(uint8_t* p) {
        memcpy(p, h->x, 32 * 8);
        p += 32 * 8;
        if (fp) { memcpy(p, h->f, 32 * 8); p += 32 * 8; }
        Csrs c;
        c.priv = h->priv;
        c.mstatus = csrr(0x300);
        c.sstatus = csrr(0x100);
        c.mepc = vp::Machine::epcRead(*h, h->mepc);  // as software reads it (bit 1 is 0 without C)
        c.sepc = vp::Machine::epcRead(*h, h->sepc);
        c.mtval = h->mtval;
        c.stval = h->stval;
        c.mtvec = h->mtvec;
        c.stvec = h->stvec;
        c.mcause = h->mcause;
        c.scause = h->scause;
        c.satp = h->satp;
        c.mip = h->mip;
        c.mie = h->mie;
        c.mscratch = h->mscratch;
        c.sscratch = h->sscratch;
        c.mideleg = h->mideleg;
        c.medeleg = h->medeleg;
        memcpy(p, &c, sizeof c);
        p += sizeof c;
        memcpy(p, &h->pc, 8);
        p += 8;
        if (fp) { const uint64_t f = h->fcsr; memcpy(p, &f, 8); }
    }

    void set(const uint8_t* p) {
        memcpy(h->x, p, 32 * 8);
        h->x[0] = 0;
        p += 32 * 8;
        if (fp) { memcpy(h->f, p, 32 * 8); p += 32 * 8; }
        Csrs c;
        memcpy(&c, p, sizeof c);
        p += sizeof c;
        // mstatus with its own WARL rules; sstatus is a view of it.
        csrw(0x300, c.mstatus);
        fsDirty();
        h->mepc = c.mepc;
        h->sepc = c.sepc;
        h->mtval = c.mtval;
        h->stval = c.stval;
        h->mtvec = c.mtvec;
        h->stvec = c.stvec;
        h->mcause = c.mcause;
        h->scause = c.scause;
        h->satp = c.satp;
        m.setMipSw(*h, (uint32_t)c.mip & (vp::MIP_SSIP | vp::MIP_STIP | vp::MIP_SEIP));
        h->mie = (uint32_t)c.mie;
        h->mscratch = c.mscratch;
        h->sscratch = c.sscratch;
        h->mideleg = (uint32_t)c.mideleg;
        h->medeleg = (uint32_t)c.medeleg;
        h->priv = (uint8_t)c.priv;
        memcpy(&h->pc, p, 8);
        p += 8;
        if (fp) { uint64_t f; memcpy(&f, p, 8); h->fcsr = (uint32_t)f & 0xff; }
        h->resv = false;
        h->flushTlb();
        h->flushDecoded();
    }

    // An interrupt the design took (or 0xc, debug mode, not supported).
    void raise(uint64_t no) {
        const unsigned cause = (unsigned)(no & 0x3f);
        if (cause >= 32) return;
        m.trap(*h, cause, 0, true);
    }

    void display() {
        static const char* names[32] = {"$0", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0",
                                        "a1", "a2", "a3", "a4", "a5", "a6", "a7", "s2", "s3", "s4", "s5",
                                        "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
        for (int i = 0; i < 32; i++)
            printf("%4s: 0x%016llx%s", names[i], (unsigned long long)h->x[i], i % 4 == 3 ? "\n" : " ");
        printf("pc: 0x%016llx priv: %u mstatus: 0x%016llx mcause: 0x%016llx mepc: 0x%016llx\n",
               (unsigned long long)h->pc, h->priv, (unsigned long long)csrr(0x300), (unsigned long long)h->mcause,
               (unsigned long long)h->mepc);
        printf("satp: 0x%016llx scause: 0x%016llx sepc: 0x%016llx mip: 0x%x mie: 0x%x\n",
               (unsigned long long)h->satp, (unsigned long long)h->scause, (unsigned long long)h->sepc, h->mip,
               h->mie);
        fflush(stdout);
    }
};

Ref* ref = nullptr;
uint64_t ramSizeReq = 0;

void start(bool fp) {
    delete ref;
    ref = new Ref;
    ref->fp = fp;
    if (ramSizeReq) ref->ramSize = ramSizeReq;
    ref->build();
}

void loadFlash(const uint8_t* p, size_t n) {
    for (vp::Ram* f : ref->flash) {
        memset(f->memory(), 0, f->size);
        memcpy(f->memory(), p, std::min<size_t>(n, f->size));
    }
    ref->h->flushDecoded();
}

}  // namespace

extern "C" {

enum { DIFFTEST_TO_DUT = 0, DIFFTEST_TO_REF = 1 };

__attribute__((visibility("default"))) void difftest_init_v2(unsigned stateSize) {
    if (stateSize != SIZE_INT && stateSize != SIZE_FP) {
        fprintf(stderr,
                "mvplat reference: DiffTest's register block is %u bytes; mvplat knows %u (integer "
                "registers, CSRs, pc) and %u (with floating point)\n",
                stateSize, SIZE_INT, SIZE_FP);
        exit(1);
    }
    start(stateSize == SIZE_FP);
}

// Older DiffTest calls this without saying the block's size: the layout with
// floating point.
__attribute__((visibility("default"))) void difftest_init(int) { start(true); }

__attribute__((visibility("default"))) void difftest_set_ramsize(size_t n) { ramSizeReq = n; }

__attribute__((visibility("default"))) void difftest_memcpy(uint64_t addr, void* buf, size_t n, bool direction) {
    uint8_t* p = ref->m.memSpan(addr, n, true);
    if (!p) {
        fprintf(stderr, "mvplat reference: no memory at 0x%llx for %zu bytes\n", (unsigned long long)addr, n);
        exit(1);
    }
    if (direction == DIFFTEST_TO_REF) {
        memcpy(p, buf, n);
        ref->h->flushDecoded();
    } else {
        memcpy(buf, p, n);
    }
}

__attribute__((visibility("default"))) void difftest_regcpy(void* dut, bool direction, bool) {
    if (direction == DIFFTEST_TO_REF) ref->set((const uint8_t*)dut);
    else ref->get((uint8_t*)dut);
}

__attribute__((visibility("default"))) void difftest_csrcpy(void*, bool) {}
__attribute__((visibility("default"))) void difftest_uarchstatus_sync(void*) {}
__attribute__((visibility("default"))) void update_dynamic_config(void*) {}

__attribute__((visibility("default"))) void difftest_exec(uint64_t n) {
    for (uint64_t i = 0; i < n; i++) ref->step();
}

__attribute__((visibility("default"))) void difftest_raise_intr(uint64_t no) { ref->raise(no); }

__attribute__((visibility("default"))) void difftest_skip_one(bool isRVC, bool wen, uint32_t wdest, uint64_t wdata) {
    ref->h->pc += isRVC ? 2 : 4;
    if (wen && wdest) ref->h->x[wdest] = wdata;
    ref->h->instret++;
}

// DiffTest's guidance for one instruction (struct ExecutionGuide, without the
// hypervisor fields): the design took a page fault, so take it here too,
// with its tval, even if this side's page tables would have allowed the
// access (they may differ in the A and D bits).
struct ExecutionGuide {
    bool force_raise_exception;
    uint64_t exception_num, mtval, stval;
    bool force_set_jump_target;
    uint64_t jump_target;
};
__attribute__((visibility("default"))) void difftest_guided_exec(void* p) {
    const ExecutionGuide& g = *(const ExecutionGuide*)p;
    if (!g.force_raise_exception) { ref->step(); return; }
    const unsigned c = (unsigned)g.exception_num;
    Hart& h = *ref->h;
    const bool toS = h.priv <= 1 && ((h.medeleg >> c) & 1);
    ref->m.trap(h, c, toS ? g.stval : g.mtval, false);
}

__attribute__((visibility("default"))) int difftest_store_commit(uint64_t*, uint64_t*, uint8_t*) { return 0; }

__attribute__((visibility("default"))) void difftest_display() { ref->display(); }
__attribute__((visibility("default"))) void isa_reg_display() { ref->display(); }

__attribute__((visibility("default"))) void difftest_load_flash_v2(const uint8_t* p, size_t n) { loadFlash(p, n); }
__attribute__((visibility("default"))) void difftest_load_flash(const char* path, size_t n) {
    if (!path) return;
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "mvplat reference: cannot read %s\n", path);
        exit(1);
    }
    std::vector<uint8_t> b(n);
    size_t got = fread(b.data(), 1, n, f);
    fclose(f);
    loadFlash(b.data(), got);
}

__attribute__((visibility("default"))) void difftest_close() {
    delete ref;
    ref = nullptr;
}

}  // extern "C"
