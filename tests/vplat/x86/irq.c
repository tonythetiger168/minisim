// irq.c - interrupts on the x86-64 PC model: the local APIC timer (periodic,
// one-shot, TSC deadline), a self IPI, the PIT and an HPET timer through the
// I/O APIC, x2APIC mode, and an interrupt held back by IF and by the task
// priority. Prints "irq: all passed".
#include "rt.h"

static struct __attribute__((packed)) { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, r; } idt[256] __attribute__((aligned(16)));
static volatile unsigned count[256];
static volatile int fails;
static int x2;  // x2APIC mode: the EOI through the MSR

#define APIC 0xfee00000ull
static uint32_t ard(unsigned r) { return *(volatile uint32_t*)(APIC + r); }
static void awr(unsigned r, uint32_t v) { *(volatile uint32_t*)(APIC + r) = v; }
static void wrmsr(uint32_t m, uint64_t v) { __asm__ volatile("wrmsr" : : "c"(m), "a"((uint32_t)v), "d"((uint32_t)(v >> 32))); }
static uint64_t rdmsr(uint32_t m) { uint32_t lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(m)); return lo | (uint64_t)hi << 32; }
static uint64_t rdtsc(void) { uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return lo | (uint64_t)hi << 32; }
static void ioapic(unsigned pin, uint64_t e) {
    volatile uint32_t* sel = (uint32_t*)0xfec00000, *win = (uint32_t*)0xfec00010;
    *sel = 0x10 + 2 * pin + 1; *win = (uint32_t)(e >> 32);
    *sel = 0x10 + 2 * pin; *win = (uint32_t)e;
}
#define HPET(o) (*(volatile uint64_t*)(0xfed00000ull + (o)))

void irqC(uint64_t vec) {
    count[vec]++;
    if (x2) wrmsr(0x80b, 0); else awr(0xb0, 0);
}
// stubs for vectors 0x40..0x47: save the caller-saved registers, count, EOI
#define STUB(n) "i" #n ": push %rdi\n mov $" #n ", %edi\n jmp icommon\n"
__asm__(".text\n" STUB(0x40) STUB(0x41) STUB(0x42) STUB(0x43) STUB(0x44) STUB(0x45) STUB(0x46) STUB(0x47)
        "icommon:\n push %rax\n push %rcx\n push %rdx\n push %rsi\n push %r8\n push %r9\n push %r10\n push %r11\n"
        " mov %rsp, %rax\n and $-16, %rsp\n push %rax\n push %rax\n call irqC\n pop %rax\n mov %rax, %rsp\n"
        " pop %r11\n pop %r10\n pop %r9\n pop %r8\n pop %rsi\n pop %rdx\n pop %rcx\n pop %rax\n pop %rdi\n iretq\n"
        "spur:\n iretq\n");
extern char i0x40[], i0x41[], i0x42[], i0x43[], i0x44[], i0x45[], i0x46[], i0x47[], spur[];

static void gate(unsigned v, void* h) {
    uint64_t a = (uint64_t)h;
    idt[v].lo = (uint16_t)a; idt[v].sel = 0x10; idt[v].attr = 0x8e;
    idt[v].mid = (uint16_t)(a >> 16); idt[v].hi = (uint32_t)(a >> 32);
}
static void check(int ok, const char* what) {
    if (!ok) { fails++; puts_("FAIL "); puts_(what); putch('\n'); }
}
// wait with interrupts on until count[v] reaches n (or give up)
static int waitFor(unsigned v, unsigned n) {
    for (long i = 0; i < 2000 && count[v] < n; i++) __asm__ volatile("sti\n hlt\n cli");
    return count[v] >= n;
}
static void spin(long n) { for (volatile long i = 0; i < n; i++) {} }

int main(void) {
    char* hs[] = {i0x40, i0x41, i0x42, i0x43, i0x44, i0x45, i0x46, i0x47};
    for (int i = 0; i < 8; i++) gate(0x40 + i, hs[i]);
    gate(0xff, spur);
    struct __attribute__((packed)) { uint16_t l; uint64_t b; } id = {sizeof idt - 1, (uint64_t)idt};
    __asm__ volatile("lidt %0" : : "m"(id));
    awr(0xf0, 0x1ff);  // software enable, spurious vector 0xff
    awr(0x80, 0);      // TPR 0
    check((ard(0x30) & 0xff) >= 0x14, "APIC version register");

    // periodic timer, divide by 1
    awr(0x3e0, 0xb);
    awr(0x320, 0x20040);
    awr(0x380, 20000);
    check(waitFor(0x40, 5), "local APIC timer, periodic");
    awr(0x320, 0x10040);  // masked
    unsigned c = count[0x40];
    spin(100000);
    check(count[0x40] == c || count[0x40] == c + 1, "a masked timer stops");
    check(ard(0x390) <= 20000, "current count");

    // one-shot
    c = count[0x40];
    awr(0x320, 0x40);
    awr(0x380, 5000);
    check(waitFor(0x40, c + 1), "local APIC timer, one-shot");
    __asm__ volatile("sti");
    spin(200000);
    __asm__ volatile("cli");
    check(count[0x40] == c + 1, "a one-shot timer fires once");
    check(ard(0x390) == 0, "a one-shot timer ends at 0");

    // TSC deadline
    awr(0x320, 0x40041);
    wrmsr(0x6e0, rdtsc() + 20000);
    check(waitFor(0x41, 1), "TSC deadline timer");
    check(rdmsr(0x6e0) == 0, "the deadline clears when it fires");

    // self IPI, and the priority mask: TPR 0x50 holds back vector 0x42
    awr(0x80, 0x50);
    awr(0x300, 0x40042);
    __asm__ volatile("sti\n nop\n nop\n cli");
    check(count[0x42] == 0, "TPR holds back a lower-priority interrupt");
    awr(0x80, 0);
    __asm__ volatile("sti\n nop\n nop\n cli");
    check(count[0x42] == 1, "self IPI after the TPR drops");
    // IF: held back until STI, then taken after the instruction that follows it
    awr(0x300, 0x40043);
    spin(1000);
    check(count[0x43] == 0, "IF clear holds back an interrupt");
    __asm__ volatile("sti\n nop\n cli");
    check(count[0x43] == 1, "taken after STI");

    // PIT channel 0, rate generator, through I/O APIC pin 2 (ISA IRQ 0)
    ioapic(2, 0x44);
    outb(0x43, 0x34);
    outb(0x40, 1193 & 0xff);
    outb(0x40, 1193 >> 8);
    check(waitFor(0x44, 3), "PIT through I/O APIC pin 2");
    ioapic(2, 0x10044);
    outb(0x43, 0x30);  // one-shot, never loaded: stops the rate generator

    // HPET timer 2, one-shot, edge, I/O APIC pin 20
    check((HPET(0) & 0xff) != 0 && (HPET(0) >> 8 & 0x1f) == 2 && HPET(0) >> 32 == 10000000, "HPET capabilities: revision, 3 timers, 10 ns");
    const uint64_t route = HPET(0x100 + 2 * 0x20) >> 32;
    check(route >> 20 & 1, "HPET timer 2 can route to pin 20");
    ioapic(20, 0x45);
    HPET(0x10) = 1;  // enable
    HPET(0x100 + 2 * 0x20) = 20 << 9 | 4;  // pin 20, interrupt enable, edge
    HPET(0x108 + 2 * 0x20) = HPET(0xf0) + 1000;  // 10 us at 100 MHz
    check(waitFor(0x45, 1), "HPET timer 2 through I/O APIC pin 20");
    ioapic(20, 0x10045);

    // x2APIC: the ID and a self IPI through the MSRs
    wrmsr(0x1b, rdmsr(0x1b) | 1 << 10);
    x2 = 1;
    check(rdmsr(0x802) == 0, "x2APIC ID");
    wrmsr(0x83f, 0x46);  // SELF IPI
    __asm__ volatile("sti\n nop\n nop\n cli");
    check(count[0x46] == 1, "x2APIC self IPI");
    wrmsr(0x832, 0x47);  // LVT timer, one-shot
    wrmsr(0x838, 3000);
    check(waitFor(0x47, 1), "x2APIC timer");

    puts_(fails ? "irq: failed\n" : "irq: all passed\n");
    return fails ? 1 : 0;
}
