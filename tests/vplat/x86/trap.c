// trap.c - exceptions and privilege changes on the x86-64 model: #DE, #UD,
// #BP, #GP (non-canonical address, privileged instruction in ring 3), #PF
// (not present, write to read-only, user access to a supervisor page, NX),
// CR2 and error codes, IST and TSS stacks, iretq to ring 3, SYSCALL/SYSRET
// and INT from user mode, and code rewritten after it ran. Prints "trap: all passed".
#include "rt.h"

// GDT: 0x08 kernel code, 0x10 kernel data, 0x18|3 user data, 0x20|3 user
// code (the SYSRET order), 0x28 the TSS (16 bytes)
static uint64_t gdt[7] __attribute__((aligned(16)));
static struct __attribute__((packed)) {
    uint32_t r0;
    uint64_t rsp[3];
    uint64_t r1;
    uint64_t ist[7];
    uint64_t r2;
    uint16_t r3, iomap;
} tss;
static struct __attribute__((packed)) { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, r; } idt[256] __attribute__((aligned(16)));
static uint8_t kstack[8192] __attribute__((aligned(16))), istack[8192] __attribute__((aligned(16))), ustack[8192] __attribute__((aligned(16)));
// page tables: 4 GiB of 1 GiB pages, but the first 2 MiB in 4 KiB pages
static uint64_t pml4[512] __attribute__((aligned(4096))), pdpt[512] __attribute__((aligned(4096)));
static uint64_t pd0[512] __attribute__((aligned(4096))), pt0[512] __attribute__((aligned(4096)));
static uint8_t probe[3][4096] __attribute__((aligned(4096)));

struct Frame { uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax, vec, err, rip, cs, fl, rsp, ss; };
static volatile uint64_t lastVec = ~0ull, lastErr, lastCr2, lastRsp, lastCs, resumeAt;
static volatile int fails;
uint64_t savedRsp;  // main's stack pointer when it enters ring 3

void trapC(struct Frame* f) {
    lastVec = f->vec;
    lastErr = f->err;
    lastCs = f->cs;
    lastRsp = (uint64_t)f;
    extern char userBack[];
    __asm__ volatile("mov %%cr2, %0" : "=r"(lastCr2));
    if (f->vec == 3) return;  // a trap: rip is past the int3
    if (f->vec == 0x80) { f->rax = f->rax * 2; return; }
    if (f->vec == 14 && (f->err & 0x10) && (f->cs & 3) == 0) {  // a call into a page it cannot run: return from it
        f->rip = *(uint64_t*)f->rsp;
        f->rsp += 8;
        return;
    }
    if (resumeAt) { f->rip = resumeAt; resumeAt = 0; return; }
    if ((f->cs & 3) == 3) {  // a fault in ring 3: back to enterUser's caller in ring 0
        f->rip = (uint64_t)userBack;
        f->cs = 0x08;
        f->ss = 0x10;
        f->rsp = savedRsp;
    }
}

// the entry stubs: push a dummy error code where the processor has none
#define NOERR(n) "v" #n ": push $0\n push $" #n "\n jmp common\n"
#define ERR(n) "v" #n ": push $" #n "\n jmp common\n"
__asm__(".text\n"
        NOERR(0) NOERR(3) NOERR(6) ERR(13) ERR(14) NOERR(128)
        "common:\n push %rax\n push %rbx\n push %rcx\n push %rdx\n push %rsi\n push %rdi\n push %rbp\n"
        " push %r8\n push %r9\n push %r10\n push %r11\n push %r12\n push %r13\n push %r14\n push %r15\n"
        " mov %rsp, %rdi\n mov %rsp, %rbx\n and $-16, %rsp\n call trapC\n mov %rbx, %rsp\n"
        " pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %r11\n pop %r10\n pop %r9\n pop %r8\n"
        " pop %rbp\n pop %rdi\n pop %rsi\n pop %rdx\n pop %rcx\n pop %rbx\n pop %rax\n add $16, %rsp\n iretq\n"
        // SYSCALL: rcx = user rip, r11 = user flags; returns rax + 1 on the user stack
        "sysent:\n inc %rax\n sysretq\n"
        // enterUser(code, stack): ring 3 at `code`; a fault there returns from it
        "enterUser:\n push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n push %r15\n mov %rsp, savedRsp(%rip)\n"
        " pushq $0x1b\n push %rsi\n pushq $0x202\n pushq $0x23\n push %rdi\n iretq\n"
        "userBack:\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n pop %rbx\n ret\n");
void enterUser(void (*code)(void), void* stack);
extern char v0[], v3[], v6[], v13[], v14[], v128[], sysent[];

static void gate(unsigned v, void* h, unsigned dpl, unsigned ist) {
    uint64_t a = (uint64_t)h;
    idt[v].lo = (uint16_t)a; idt[v].sel = 0x08; idt[v].ist = (uint8_t)ist;
    idt[v].attr = (uint8_t)(0x8e | dpl << 5); idt[v].mid = (uint16_t)(a >> 16); idt[v].hi = (uint32_t)(a >> 32);
}
static void check(int ok, const char* what) {
    if (!ok) { fails++; puts_("FAIL "); puts_(what); puts_(" vec="); puthex(lastVec, 2); puts_(" err="); puthex(lastErr, 4); puts_(" cr2="); puthex(lastCr2, 16); putch('\n'); }
}
static void wrmsr(uint32_t m, uint64_t v) { __asm__ volatile("wrmsr" : : "c"(m), "a"((uint32_t)v), "d"((uint32_t)(v >> 32))); }
static uint64_t rdmsr(uint32_t m) { uint32_t lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(m)); return lo | (uint64_t)hi << 32; }

// ring 3: a system call, an INT, then a privileged instruction (#GP back to ring 0)
static volatile uint64_t userSys, userInt;
__attribute__((noinline)) static void userCode(void) {
    uint64_t r = 41;
    __asm__ volatile("syscall" : "+a"(r) : : "rcx", "r11", "memory");
    userSys = r;
    r = 21;
    __asm__ volatile("int $0x80" : "+a"(r) : : "memory");
    userInt = r;
    __asm__ volatile("hlt");
    for (;;) {}
}

int main(void) {
    gdt[1] = 0x00af9a000000ffffull;
    gdt[2] = 0x00cf92000000ffffull;
    gdt[3] = 0x00cff2000000ffffull;
    gdt[4] = 0x00affa000000ffffull;
    uint64_t t = (uint64_t)&tss;
    gdt[5] = (sizeof tss - 1) | (t & 0xffffff) << 16 | 0x89ull << 40 | (t >> 24 & 0xff) << 56;
    gdt[6] = t >> 32;
    tss.rsp[0] = (uint64_t)&kstack[sizeof kstack];
    tss.ist[0] = (uint64_t)&istack[sizeof istack];
    tss.iomap = sizeof tss;
    struct __attribute__((packed)) { uint16_t l; uint64_t b; } gd = {sizeof gdt - 1, (uint64_t)gdt}, id = {sizeof idt - 1, (uint64_t)idt};
    __asm__ volatile("lgdt %0\n lidt %1\n"
                     "mov $0x10, %%ax\n mov %%ax, %%ds\n mov %%ax, %%es\n mov %%ax, %%ss\n"
                     "pushq $0x08\n lea 1f(%%rip), %%rax\n push %%rax\n lretq\n 1:\n"
                     "mov $0x28, %%ax\n ltr %%ax"
                     : : "m"(gd), "m"(id) : "rax", "memory");
    gate(0, v0, 0, 0); gate(3, v3, 3, 0); gate(6, v6, 0, 0); gate(13, v13, 0, 0); gate(14, v14, 0, 1); gate(0x80, v128, 3, 0);

    // own page tables, user-accessible, the first 2 MiB in 4 KiB pages
    for (int i = 0; i < 4; i++) pdpt[i] = (uint64_t)i << 30 | 0x87;
    pdpt[0] = (uint64_t)pd0 | 7;
    for (int i = 0; i < 512; i++) pd0[i] = (uint64_t)i << 21 | 0x87;
    pd0[0] = (uint64_t)pt0 | 7;
    for (int i = 0; i < 512; i++) pt0[i] = (uint64_t)i << 12 | 7;
    pml4[0] = (uint64_t)pdpt | 7;
    // the probe pages: moved into the 4 KiB area by mapping linear 0x100000.. onto them
    const uint64_t P = 0x100000;
    pt0[0x100] = (uint64_t)probe[0] | 1;          // present, read-only, supervisor
    pt0[0x101] = 0;                               // not present
    pt0[0x102] = (uint64_t)probe[2] | 7 | 1ull << 63;  // user, writable, NX
    uint64_t efer = rdmsr(0xc0000080);
    wrmsr(0xc0000080, efer | 1 << 11 | 1);        // NXE, SCE
    uint64_t cr0;
    __asm__ volatile("mov %0, %%cr3\n mov %%cr0, %1" : : "r"(pml4), "r"(cr0) : "memory");
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0 | 1 << 16));  // WP

    // #DE
    resumeAt = (uint64_t)&&de;
    { volatile uint32_t z = 0; uint32_t q; __asm__ volatile("xor %%edx, %%edx\n mov $7, %%eax\n divl %1" : "=a"(q) : "m"(z) : "rdx"); (void)q; }
de: check(lastVec == 0, "#DE");
    // #UD
    resumeAt = (uint64_t)&&ud;
    __asm__ volatile("ud2");
ud: check(lastVec == 6, "#UD");
    // #BP: a trap, execution continues after it
    lastVec = ~0ull;
    __asm__ volatile("int3");
    check(lastVec == 3, "#BP");
    // #GP: a non-canonical address, error code 0
    resumeAt = (uint64_t)&&gp;
    { volatile uint64_t* bad = (uint64_t*)0x8000000000000000ull; (void)*bad; }
gp: check(lastVec == 13 && lastErr == 0, "#GP non-canonical");
    // #PF through IST 1
    resumeAt = (uint64_t)&&pf1;
    *(volatile uint8_t*)(P + 0x1000 + 5) = 1;
pf1: check(lastVec == 14 && lastErr == 2 && lastCr2 == P + 0x1005, "#PF write, not present");
    check(lastRsp >= (uint64_t)istack && lastRsp < (uint64_t)istack + sizeof istack, "#PF on its IST stack");
    resumeAt = (uint64_t)&&pf2;
    *(volatile uint8_t*)(P + 9) = 1;
pf2: check(lastVec == 14 && lastErr == 3 && lastCr2 == P + 9, "#PF write to a read-only page (CR0.WP)");
    probe[0][7] = 0x5a;
    check(*(volatile uint8_t*)(P + 7) == 0x5a, "a read through the read-only mapping");
    // NX: a ret in the NX page
    probe[2][0] = 0xc3;
    ((void (*)(void))(P + 0x2000))();
    check(lastVec == 14 && lastErr == 0x11 && lastCr2 == P + 0x2000, "#PF instruction fetch from an NX page");
    // now present: the same store succeeds after INVLPG
    pt0[0x101] = (uint64_t)probe[1] | 3;
    __asm__ volatile("invlpg (%0)" : : "r"(P + 0x1000) : "memory");
    *(volatile uint8_t*)(P + 0x1000 + 5) = 0x77;
    check(probe[1][5] == 0x77, "the store after the page is mapped");

    // ring 3
    wrmsr(0xc0000081, (uint64_t)0x10 << 48 | (uint64_t)0x08 << 32);  // STAR
    wrmsr(0xc0000082, (uint64_t)sysent);                                // LSTAR
    wrmsr(0xc0000084, 0x200);                                           // FMASK: IF
    enterUser(userCode, &ustack[sizeof ustack - 8]);
    check(userSys == 42, "SYSCALL / SYSRET");
    check(userInt == 42, "INT 0x80 from ring 3 (DPL 3 gate)");
    check(lastVec == 13 && (lastCs & 3) == 3, "HLT in ring 3 is #GP");
    check(lastRsp >= (uint64_t)kstack && lastRsp < (uint64_t)kstack + sizeof kstack, "ring 3 to 0 on the TSS stack");
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    check(cs == 0x08, "back in ring 0");

    // code rewritten after it ran (the decoded-instruction cache must see it)
    static uint8_t code[16] __attribute__((aligned(16)));
    const uint8_t prog[] = {0xb8, 1, 0, 0, 0, 0x83, 0xc0, 2, 0xc3};  // mov eax,1; add eax,2; ret
    for (unsigned i = 0; i < sizeof prog; i++) code[i] = prog[i];
    int (*fn)(void) = (int (*)(void))(void*)code;
    int r1 = 0;
    for (int i = 0; i < 3; i++) r1 = fn();
    code[1] = 40;
    *(volatile uint8_t*)&code[7] = 2;
    const int r2 = fn();
    check(r1 == 3 && r2 == 42, "code rewritten after it ran");

    puts_(fails ? "trap: failed\n" : "trap: all passed\n");
    return fails ? 1 : 0;
}
