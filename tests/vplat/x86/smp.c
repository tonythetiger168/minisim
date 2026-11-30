// smp.c - several processors on the x86-64 model (run with -harts 4): the
// boot processor wakes the others with INIT and STARTUP IPIs; each starts in
// real mode at 0x8000 (the trampoline below), enters long mode and counts
// in. Then all of them add to one counter with LOCK XADD, take a spin lock
// built on XCHG, CMPXCHG16B a shared pair, and send each other IPIs.
// Prints "smp: all passed".
#include "rt.h"

#define NCPU 4
#define ITER 20000
volatile uint32_t up;  // processors in (the trampoline counts)
static volatile uint32_t done, ipis[NCPU];
static volatile uint64_t sum, lockWord, guarded;
static volatile uint64_t pair[2] __attribute__((aligned(16)));
uint8_t stacks[NCPU][8192] __attribute__((aligned(16)));
static struct __attribute__((packed)) { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, r; } idt[256] __attribute__((aligned(16)));
extern volatile uint32_t trampCr3;  // in the trampoline: the page tables to use

#define APIC 0xfee00000ull
static uint32_t ard(unsigned r) { return *(volatile uint32_t*)(APIC + r); }
static void awr(unsigned r, uint32_t v) { *(volatile uint32_t*)(APIC + r) = v; }
static void ipi(unsigned dest, uint32_t lo) {
    awr(0x310, dest << 24);
    awr(0x300, lo);
    while (ard(0x300) & 0x1000) {}  // delivery status
}

// The trampoline, linked at 0x8000: real mode to long mode with the boot
// processor's page tables, then apMain on the stack its arrival number picks.
__asm__(".section .tramp, \"ax\"\n"
        ".code16\n"
        "tramp:\n cli\n xor %ax, %ax\n mov %ax, %ds\n"
        " lgdtl tgdtr\n"
        " mov %cr4, %eax\n or $0x620, %eax\n mov %eax, %cr4\n"  // PAE, OSFXSR, OSXMMEXCPT
        " mov trampCr3, %eax\n mov %eax, %cr3\n"
        " mov $0xc0000080, %ecx\n rdmsr\n or $0x100, %eax\n wrmsr\n"  // EFER.LME
        " mov %cr0, %eax\n and $0x9ffffffb, %eax\n or $0x80000023, %eax\n mov %eax, %cr0\n"  // PG, PE, MP, NE; not EM, CD, NW
        " ljmpl $0x10, $tramp64\n"
        ".code64\n"
        "tramp64:\n mov $0x18, %ax\n mov %ax, %ds\n mov %ax, %es\n mov %ax, %ss\n"
        " mov $1, %eax\n lock xadd %eax, up(%rip)\n"
        " mov %eax, %edi\n inc %eax\n shl $13, %rax\n lea stacks(%rip), %rsp\n add %rax, %rsp\n"
        " movabs $apMain, %rax\n call *%rax\n"
        "1: hlt\n jmp 1b\n"
        ".balign 8\n"
        "tgdt:\n .quad 0\n .quad 0\n .quad 0x00af9a000000ffff\n .quad 0x00cf92000000ffff\n"  // as the boot processor's
        "tgdtr:\n .word 31\n .long tgdt\n"
        "trampCr3:\n .long 0\n"
        ".text\n");

void ipiC(void) {
    uint32_t id = ard(0x20) >> 24;
    ipis[id]++;
    awr(0xb0, 0);
}
__asm__(".text\n ivec:\n push %rax\n push %rcx\n push %rdx\n push %rsi\n push %rdi\n push %r8\n push %r9\n push %r10\n push %r11\n"
        " mov %rsp, %rax\n and $-16, %rsp\n push %rax\n push %rax\n call ipiC\n pop %rax\n mov %rax, %rsp\n"
        " pop %r11\n pop %r10\n pop %r9\n pop %r8\n pop %rdi\n pop %rsi\n pop %rdx\n pop %rcx\n pop %rax\n iretq\n");
extern char ivec[];

static void work(unsigned me) {
    struct __attribute__((packed)) { uint16_t l; uint64_t b; } id = {sizeof idt - 1, (uint64_t)idt};
    __asm__ volatile("lidt %0" : : "m"(id));
    awr(0xf0, 0x1ff);
    for (int i = 0; i < ITER; i++) {
        __atomic_fetch_add(&sum, 1, __ATOMIC_SEQ_CST);
        // a spin lock: XCHG, then a plain read-modify-write it protects
        while (__atomic_exchange_n(&lockWord, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("pause");
        guarded = guarded + 1;
        __atomic_store_n(&lockWord, 0, __ATOMIC_RELEASE);
        // CMPXCHG16B: both halves move together
        if ((i & 15) == 0) {
            uint64_t lo, hi;
            for (;;) {
                lo = pair[0]; hi = pair[1];
                uint8_t ok;
                uint64_t a = lo, d = hi;
                __asm__ volatile("lock cmpxchg16b %1\n setz %0" : "=q"(ok), "+m"(*(volatile __int128*)pair), "+a"(a), "+d"(d) : "b"(lo + 1), "c"(hi + 1) : "cc", "memory");
                if (ok) break;
            }
        }
    }
    // an IPI to the next processor
    ipi((me + 1) % NCPU, 0x4050);
    __asm__ volatile("sti");
    while (!ipis[me]) __asm__ volatile("hlt");
    __asm__ volatile("cli");
    __atomic_fetch_add(&done, 1, __ATOMIC_SEQ_CST);
}

void apMain(unsigned n) {
    (void)n;
    work(ard(0x20) >> 24);
    for (;;) __asm__ volatile("cli\n hlt");
}

int main(void) {
    uint64_t a = (uint64_t)ivec;
    idt[0x50].lo = (uint16_t)a; idt[0x50].attr = 0x8e;
    idt[0x50].mid = (uint16_t)(a >> 16); idt[0x50].hi = (uint32_t)(a >> 32);
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    idt[0x50].sel = cs;
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    trampCr3 = (uint32_t)cr3;
    awr(0xf0, 0x1ff);
    // INIT, then STARTUP twice (vector 8: 0x8000), to all but self
    awr(0x310, 0);
    awr(0x300, 0xc4500);
    while (ard(0x300) & 0x1000) {}
    for (int k = 0; k < 2; k++) {
        awr(0x300, 0xc4608);
        while (ard(0x300) & 0x1000) {}
    }
    for (long i = 0; i < 5000000 && up < NCPU - 1; i++) __asm__ volatile("pause");
    int fails = 0;
    if (up != NCPU - 1) { puts_("FAIL processors up: "); putdec(up); putch('\n'); fails++; }
    work(0);
    for (long i = 0; i < 50000000 && done < NCPU; i++) __asm__ volatile("pause");
    if (done != NCPU) { puts_("FAIL finished: "); putdec(done); putch('\n'); fails++; }
    if (sum != (uint64_t)NCPU * ITER) { puts_("FAIL LOCK XADD sum "); putdec((int64_t)sum); putch('\n'); fails++; }
    if (guarded != (uint64_t)NCPU * ITER) { puts_("FAIL spin lock count "); putdec((int64_t)guarded); putch('\n'); fails++; }
    if (pair[0] != pair[1] || pair[0] != (uint64_t)NCPU * (ITER / 16 + (ITER % 16 != 0))) { puts_("FAIL CMPXCHG16B pair\n"); fails++; }
    for (int i = 0; i < NCPU; i++) if (ipis[i] != 1) { puts_("FAIL IPI count on "); putdec(i); putch('\n'); fails++; }
    puts_(fails ? "smp: failed\n" : "smp: all passed\n");
    return fails ? 1 : 0;
}
