// cores.c - the instruction-level core models (-cpu a53, -cpu a35): what
// the ID registers say, the cache geometry they report, and that an
// instruction of a later architecture version (an LSE atomic, a
// non-hint PAuth instruction) is UNDEFINED while the hint-space PAuth and
// BTI instructions stay NOPs. Prints the values; tests/mvplat.sh checks
// them for each core.
#include "rt.h"
static volatile int undefs;
void secondary(int cpu) { (void)cpu; }
void exit(int code) { exit_(code); }

void trap(int kind, struct frame* f) {
    (void)kind;
    if ((SYSREG_READ(esr_el1) >> 26) == 0) undefs++;
    f->elr += 4;
}
static void show(const char* n, uint64_t v) { puts_(n); puts_(" "); putx(v); puts_("\n"); }

int main(int cpu) {
    (void)cpu;
    show("midr", SYSREG_READ(midr_el1));
    show("pfr0", SYSREG_READ(id_aa64pfr0_el1));
    show("pfr1", SYSREG_READ(id_aa64pfr1_el1));
    show("isar0", SYSREG_READ(id_aa64isar0_el1));
    show("isar1", SYSREG_READ(id_aa64isar1_el1));
    show("ctr", SYSREG_READ(ctr_el0));
    show("clidr", SYSREG_READ(clidr_el1));
    for (int s = 0; s < 3; s++) {
        SYSREG_WRITE(csselr_el1, s == 0 ? 0 : s == 1 ? 1 : 2);
        __asm__ volatile("isb");
        show(s == 0 ? "ccsidr-l1d" : s == 1 ? "ccsidr-l1i" : "ccsidr-l2", SYSREG_READ(ccsidr_el1));
    }
    uint64_t word = 5, old = 0;
    undefs = 0;
    __asm__ volatile(".arch_extension lse\n ldadd %1, %0, [%2]" : "=r"(old) : "r"(1ull), "r"(&word) : "memory");
    puts_(undefs ? "lse undefined\n" : "lse ran\n");
    (void)word; (void)old;
    undefs = 0;
    uint64_t p = 0x1234, mod = 7;
    __asm__ volatile(".arch armv8.3-a\n pacia %0, %1" : "+r"(p) : "r"(mod));
    puts_(undefs ? "pacia undefined\n" : "pacia ran\n");
    undefs = 0;
    __asm__ volatile("hint #25\n hint #34\n hint #29" ::: "x30");  // paciasp, bti c, autiasp
    puts_(undefs ? "hints undefined\n" : "hints nop\n");
    puts_("cores: done\n");
    exit_(0);
}
