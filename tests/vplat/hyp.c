// hyp.c - the H extension (hypervisor) on an RV64 hart: the H and VS CSRs,
// two-stage translation (VS stage under vsatp, G stage Sv39x4 under hgatp)
// through MPRV with MPV and through HLV/HSV, guest-page faults with
// mtval2 / mtinst / mstatus.GVA, running in VS-mode (S CSRs are the VS ones,
// H CSRs and SRET with VTSR are virtual-instruction faults, ECALL is
// cause 10), a trap delegated to VS through medeleg and hedeleg, and a VS
// timer interrupt from hvip delegated through hideleg.
#include "rt.h"

void exit(int code) { exit_(code); }

static int fails, checks;
static void check(const char* what, uint64_t got, uint64_t want) {
    checks++;
    if (got != want) {
        puts_("FAIL "); puts_(what); puts_(": got "); putx((uint32_t)(got >> 32)); putx((uint32_t)got);
        puts_(" want "); putx((uint32_t)(want >> 32)); putx((uint32_t)want); puts_("\n");
        fails++;
    }
}

// The M-mode trap handler: record the trap; ECALL from VS (cause 10) goes
// back to M at `resume` with the stack the M code had; anything else steps
// over the 4-byte instruction and returns to the mode it came from.
volatile uint64_t lastCause, lastTval, lastTval2, lastTinst, lastStatus, resume, savedSp;
__attribute__((naked, aligned(4))) void handler(void) {
    __asm__ volatile(
        "csrrw sp, mscratch, sp\n"
        "sd t0, 0(sp)\n"
        "sd t1, 8(sp)\n"
        "csrr t0, mcause\n"
        "la t1, lastCause\n"  "sd t0, 0(t1)\n"
        "csrr t0, mtval\n"
        "la t1, lastTval\n"   "sd t0, 0(t1)\n"
        "csrr t0, 0x34b\n"  // mtval2
        "la t1, lastTval2\n"  "sd t0, 0(t1)\n"
        "csrr t0, 0x34a\n"  // mtinst
        "la t1, lastTinst\n"  "sd t0, 0(t1)\n"
        "csrr t0, mstatus\n"
        "la t1, lastStatus\n" "sd t0, 0(t1)\n"
        "csrr t0, mcause\n"
        "li t1, 10\n"
        "beq t0, t1, 1f\n"
        "csrr t0, mepc\n"
        "addi t0, t0, 4\n"
        "csrw mepc, t0\n"
        "ld t0, 0(sp)\n"
        "ld t1, 8(sp)\n"
        "csrrw sp, mscratch, sp\n"
        "mret\n"
        "1:\n"
        "la t0, resume\n" "ld t0, 0(t0)\n"
        "csrw mepc, t0\n"
        "li t0, 3 << 11\n" "csrs mstatus, t0\n"  // MPP = M, so MPV is ignored and cleared
        "ld t0, 0(sp)\n"
        "ld t1, 8(sp)\n"
        "csrrw sp, mscratch, sp\n"
        "mret\n");
}
static uint64_t trapStack[64] __attribute__((aligned(16)));

// Run fn in VS-mode (MPP = S, MPV = 1) until it does an ECALL.
static void inVs(void (*fn)(void)) {
    __asm__ volatile(
        "la t0, 1f\n"
        "la t1, resume\n" "sd t0, 0(t1)\n"
        "la t1, savedSp\n" "sd sp, 0(t1)\n"
        "li t0, 3 << 11\n" "csrc mstatus, t0\n"
        "li t0, 1 << 11\n" "csrs mstatus, t0\n"
        "li t0, 1\n" "slli t0, t0, 39\n" "csrs mstatus, t0\n"  // MPV
        "csrw mepc, %0\n"
        "mret\n"
        "1:\n"
        "la t1, savedSp\n" "ld sp, 0(t1)\n"
        :
        : "r"(fn)
        : "t0", "t1", "t2", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "s1", "s2", "s3", "s4", "s5", "s6",
          "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6", "ra", "memory");
}

// G stage (Sv39x4): a 16 KiB root, 2048 entries. groot[0] maps GPA 0..1 GiB
// (the UART, the finisher) and groot[2] GPA 0x80000000 (code and data), both
// identity 1 GiB pages, user (every G-stage access is a user one). GPA
// 0x100000000 and up are not mapped.
static uint64_t groot[2048] __attribute__((aligned(16384)));
// VS stage (Sv39): vroot[2] identity for 0x80000000, vroot[0] for the UART;
// vroot[1] maps VA 0x40000000 to GPA 0x80000000.
static uint64_t vroot[512] __attribute__((aligned(4096)));
static volatile uint64_t target = 0x1122334455667788ull;

#define PTE_V 1
#define PTE_RWXAD (2 | 4 | 8 | 0x40 | 0x80)
#define PTE_U 0x10
static uint64_t leaf(uint64_t pa, uint64_t perm) { return (pa >> 12) << 10 | perm | PTE_V; }

#define MPRV (1ull << 17)
#define MPV (1ull << 39)
#define GVA (1ull << 38)
#define MPP_S (1ull << 11)

// A load or store through MPRV with MPP = S and MPV = 1: two-stage
// translation from M-mode. The trap cause or 0.
static uint64_t vload(uint64_t va, uint64_t* v) {
    uint64_t r = 0;
    lastCause = 0;
    __asm__ volatile("csrc mstatus, %3\n"
                     "csrs mstatus, %2\n"
                     "ld t1, 0(%1)\n"
                     "mv %0, t1\n"
                     "csrc mstatus, %2\n"
                     : "+r"(r)
                     : "r"(va), "r"(MPRV | MPV | MPP_S), "r"(3ull << 11)
                     : "t1", "memory");
    *v = lastCause ? 0 : r;
    return lastCause;
}
static uint64_t vstore(uint64_t va, uint64_t v) {
    lastCause = 0;
    __asm__ volatile("csrc mstatus, %3\n"
                     "csrs mstatus, %2\n"
                     "sd %1, 0(%0)\n"
                     "csrc mstatus, %2\n"
                     :
                     : "r"(va), "r"(v), "r"(MPRV | MPV | MPP_S), "r"(3ull << 11)
                     : "memory");
    return lastCause;
}
static void hfence(void) { __asm__ volatile(".insn r 0x73, 0, 0x31, x0, x0, x0\n" ::: "memory"); }  // HFENCE.GVMA

// --- code that runs in VS-mode
volatile uint64_t vsSstatus, vsSatp, vsCause, vsTval, vsSepcOk, vsTimer, vsHcause;
static void vsCsrs(void) {
    vsSstatus = csr_read(sstatus);  // vsstatus
    vsSatp = csr_read(satp);        // vsatp
    csr_write(sscratch, 0x5a5a);    // vsscratch
    lastCause = 0;
    (void)csr_read(0x600);          // hstatus: virtual instruction, stepped over
    vsHcause = lastCause;
    __asm__ volatile("ecall");
}
static void vsSret(void) {
    __asm__ volatile("sret");  // hstatus.VTSR: virtual instruction, stepped over
    __asm__ volatile("wfi");   // hstatus.VTW: virtual instruction
    __asm__ volatile("ecall");
}
// VS trap handler: record vscause / vstval through scause / stval; an
// exception steps over its instruction; an interrupt ends the VS run.
__attribute__((naked, aligned(4))) void vsHandler(void) {
    __asm__ volatile(
        "csrr t0, scause\n" "la t1, vsCause\n" "sd t0, 0(t1)\n"
        "csrr t0, stval\n"  "la t1, vsTval\n"  "sd t0, 0(t1)\n"
        "csrr t0, scause\n"
        "bltz t0, 1f\n"
        "csrr t0, sepc\n" "addi t0, t0, 4\n" "csrw sepc, t0\n"
        "sret\n"
        "1: ecall\n");
}
static void vsIllegal(void) {
    csr_write(stvec, (uintptr_t)vsHandler);  // vstvec
    (void)csr_read(mscratch);  // M CSR from VS: illegal, delegated to VS
    vsSepcOk = 1;
    __asm__ volatile("ecall");
}
static void vsWaitTimer(void) {
    csr_write(stvec, (uintptr_t)vsHandler);
    csr_set(sie, 1u << 5);       // vsie.STIE = hie.VSTIE
    csr_set(sstatus, 1u << 1);   // vsstatus.SIE: the VS timer comes in
    for (volatile int i = 0; i < 1000; i++) {}
    vsTimer = 0xdead;            // not reached: the handler ends the run
    __asm__ volatile("ecall");
}

static void hyp(void) {
    csr_write(pmpaddr0, ~0ull >> 10);  // PMP: everything to S and U
    csr_write(pmpcfg0, 0x1f);
    check("misa.H", csr_read(misa) >> 7 & 1, 1);
    check("hstatus.VSXL = 64", csr_read(0x600) >> 32 & 3, 2);
    csr_write(0x602, ~0ull);
    check("hedeleg: not ecall from HS/VS/M, not guest faults", csr_read(0x602), 0xb1ff);
    csr_write(0x602, 0);
    csr_write(0x603, ~0ull);
    check("hideleg: the VS interrupts", csr_read(0x603), 0x444);
    csr_write(0x603, 0);
    check("mideleg: VS and SGEI read as one", csr_read(mideleg) & 0x1444, 0x1444);
    csr_write(0x645, 1u << 2);
    check("hvip.VSSIP shows in hip and mip", (csr_read(0x644) >> 2 & 1) | (csr_read(mip) >> 2 & 1) << 1, 3);
    csr_write(0x645, 0);

    uint64_t v;
    const uint64_t off = (uintptr_t)&target - 0x80000000;
    // Both stages bare: GPA = VA = PA.
    check("MPRV+MPV, both stages bare: load", vload((uintptr_t)&target, &v), 0);
    check("  value", v, target);
    // G stage on.
    groot[0] = leaf(0, PTE_RWXAD | PTE_U);
    groot[2] = leaf(0x80000000, PTE_RWXAD | PTE_U);
    csr_write(0x680, 8ull << 60 | (uintptr_t)groot >> 12);
    hfence();
    check("G stage Sv39x4: load", vload((uintptr_t)&target, &v), 0);
    check("  value", v, target);
    check("unmapped GPA: load guest-page fault", vload(0x100000008ull, &v), 21);
    check("  mtval is the address", lastTval, 0x100000008ull);
    check("  mtval2 is the GPA >> 2", lastTval2, 0x100000008ull >> 2);
    check("  mstatus.GVA", (lastStatus & GVA) != 0, 1);
    check("  mstatus.MPV (from M, MPRV does not set it)", (lastStatus & MPV) != 0, 0);
    groot[2] = leaf(0x80000000, PTE_RWXAD);
    hfence();
    check("G-stage page without U: guest-page fault", vload((uintptr_t)&target, &v), 21);
    groot[2] = leaf(0x80000000, (PTE_RWXAD & ~4) | PTE_U);
    hfence();
    check("G-stage page read-only: store guest-page fault", vstore((uintptr_t)&target, 1), 23);
    check("  the value is unchanged", target, 0x1122334455667788ull);
    groot[2] = leaf(0x80000000, PTE_RWXAD | PTE_U);
    hfence();
    // VS stage on as well.
    vroot[0] = leaf(0, PTE_RWXAD);
    vroot[2] = leaf(0x80000000, PTE_RWXAD);
    vroot[1] = leaf(0x80000000, PTE_RWXAD);
    csr_write(0x280, 8ull << 60 | (uintptr_t)vroot >> 12);
    hfence();
    check("two stages: VA 0x40000000 -> GPA 0x80000000: load", vload(0x40000000 + off, &v), 0);
    check("  value", v, target);
    vroot[1] = 0;
    hfence();
    check("VS-stage PTE invalid: load page fault", vload(0x40000000 + off, &v), 13);
    check("  no GPA (mtval2 0)", lastTval2, 0);
    // A VS-stage pointer to a GPA the G stage does not map: the implicit PTE
    // read faults, and mtinst says so (the 64-bit read pseudoinstruction).
    vroot[1] = ((0x100000000ull >> 12) << 10) | PTE_V;
    hfence();
    check("VS page table at an unmapped GPA: guest-page fault", vload(0x40000000 + off, &v), 21);
    check("  mtval2 is the PTE's GPA >> 2", lastTval2, (0x100000000ull + ((0x40000000 + off) >> 21 & 0x1ff) * 8) >> 2);
    check("  mtinst is the implicit-read pseudoinstruction", lastTinst, 0x3000);
    vroot[1] = leaf(0x80000000, PTE_RWXAD);
    hfence();

    // HLV.D and HSV.D from M (hstatus.SPVP = 1: as VS).
    csr_set(0x600, 1u << 8);
    uint64_t hv;
    __asm__ volatile(".insn r 0x73, 4, 0x36, %0, %1, x0\n" : "=r"(hv) : "r"(0x40000000 + off) : "memory");  // HLV.D
    check("HLV.D through both stages", hv, target);
    __asm__ volatile(".insn r 0x73, 4, 0x37, x0, %0, %1\n" ::"r"(0x40000000 + off), "r"(0x99ull) : "memory");  // HSV.D
    check("HSV.D through both stages", target, 0x99);
    target = 0x1122334455667788ull;
    __asm__ volatile(".insn r 0x73, 4, 0x30, %0, %1, x0\n" : "=r"(hv) : "r"(0x40000000 + off + 7) : "memory");  // HLV.B
    check("HLV.B sign-extends", hv, 0x11);

    // Run in VS-mode.
    csr_write(sstatus, 0);
    csr_write(0x200, 1u << 13);  // vsstatus.FS = initial
    inVs(vsCsrs);
    check("VS: sstatus is vsstatus", vsSstatus >> 13 & 3, 1);
    check("VS: satp is vsatp", vsSatp >> 60, 8);
    check("VS: sscratch wrote vsscratch", csr_read(0x240), 0x5a5a);
    check("VS: ECALL is cause 10", lastCause, 10);
    check("VS: reading hstatus is a virtual-instruction fault", vsHcause, 22);
    csr_set(0x600, 1u << 22 | 1u << 21);  // VTSR, VTW
    lastCause = 0;
    inVs(vsSret);
    csr_write(0x600, csr_read(0x600) & ~(1ull << 22 | 1ull << 21));
    check("VS: after SRET (VTSR) and WFI (VTW) faults, ECALL", lastCause, 10);

    // An illegal instruction in VS, delegated by medeleg and hedeleg to VS.
    csr_write(medeleg, 1u << 2);
    csr_write(0x602, 1u << 2);
    vsCause = 0;
    inVs(vsIllegal);
    check("delegated to VS: vscause 2", vsCause, 2);
    check("  vstval is the instruction (csrr rd, mscratch)", vsTval & 0xfffff07f, 0x34002073);
    check("  sret back to VS went on", vsSepcOk, 1);
    csr_write(medeleg, 0);
    csr_write(0x602, 0);

    // A VS timer interrupt: hvip.VSTIP, delegated with hideleg, comes to the
    // guest as a supervisor timer interrupt (cause 5).
    csr_write(0x603, 1u << 6);
    csr_write(0x645, 1u << 6);
    vsCause = 0;
    vsTimer = 0;
    inVs(vsWaitTimer);
    check("VS timer: scause is interrupt 5", vsCause, (1ull << 63) | 5);
    check("  taken before the loop ended", vsTimer, 0);
    csr_write(0x645, 0);
    csr_write(0x603, 0);
}

int main(void) {
    csr_write(mscratch, (uintptr_t)&trapStack[64]);
    csr_write(mtvec, (uintptr_t)handler);
    hyp();
    if (fails) { puts_("hyp: "); putd(fails); puts_(" of "); putd(checks); puts_(" checks failed\n"); exit_(1); }
    puts_("hyp: "); putd(checks); puts_(" checks passed, all\n");
    exit_(0);
}
