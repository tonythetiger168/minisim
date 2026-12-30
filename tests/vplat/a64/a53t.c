// a53t.c - micro-benchmarks for the in-order AArch64 cycle models
// (-cpumodel a53, a35) on timed.json, whose counter runs at the core clock
// (CNTVCT_EL0 = the cycle). Each kernel is 256 copies of one instruction
// pattern; the cycles it takes, less the empty kernel's, divided by 256,
// is printed in hundredths of a cycle as "NAME N"; tests/mvplat.sh compares them with the model's
// rules (issue width, ALU, load-to-use, MUL, DIV, FP, FMA latencies).
#include "rt.h"
void secondary(int cpu) { (void)cpu; }
void exit(int code) { exit_(code); }
void trap(int kind, struct frame* f) { (void)kind; (void)f; puts_("unexpected trap\n"); exit_(9); }

static inline uint64_t now(void) {
    uint64_t t;
    __asm__ volatile("isb\n mrs %0, cntvct_el0\n isb" : "=r"(t) :: "memory");
    return t;
}
#define R256(s) ".rept 256\n" s "\n.endr\n"
#define KERNEL(name, body, ...)                                     \
    static uint64_t name(void) {                                    \
        uint64_t best = ~0ull;                                      \
        _Pragma("clang loop unroll(disable)")                       \
        for (int k = 0; k < 3; k++) {                               \
            uint64_t t0 = now();                                    \
            __asm__ volatile(body __VA_ARGS__);                     \
            uint64_t t = now() - t0;                                \
            if (t < best) best = t;                                 \
        }                                                           \
        return best;                                                \
    }
static uint64_t chain[1] __attribute__((aligned(64)));
static double d1 = 1.0, d2 = 1.0;
KERNEL(k_empty, "", ::: "memory")
KERNEL(k_indep, R256("add x9, x9, #1\n add x10, x10, #1"), ::: "x9", "x10")        // 2 a cycle
KERNEL(k_dep, R256("add x9, x9, #1"), ::: "x9")                                    // ALU to ALU: 1
KERNEL(k_load, R256("ldr x9, [x9]"), :: "r"(0) : "x9", "memory")                   // set up below
KERNEL(k_mul, R256("mul x9, x9, x9"), ::: "x9")                                    // MAC: 3
KERNEL(k_div, R256("sdiv x9, x9, x10"), ::: "x9", "x10")                           // DIV X: 12
KERNEL(k_fadd, R256("fadd d0, d0, d1"), ::: "d0", "d1")                            // FP: 4
KERNEL(k_fmadd, R256("fmadd d0, d0, d1, d2"), ::: "d0", "d1", "d2")                // FMA: 8
KERNEL(k_fdiv, R256("fdiv d0, d0, d1"), ::: "d0", "d1")                            // FDIV D: 22
KERNEL(k_ldst, R256("ldr x11, [sp, #-16]\n str x12, [sp, #-8]"), ::: "x11", "memory")  // one memory pipe: 2

static void show(const char* n, uint64_t t, uint64_t base) {
    const uint64_t c = t > base ? t - base : 0;
    puts_(n); puts_(" "); putd((c * 100 + 128) / 256); puts_("\n");
}

int main(int cpu) {
    (void)cpu;
    (void)d1; (void)d2;
    chain[0] = (uint64_t)(uintptr_t)chain;
    if (SYSREG_READ(cntfrq_el0) != 100000000) { puts_("a53t: run on timed.json (counter at the core clock)\n"); exit_(3); }
    uint64_t base = k_empty();
    show("indep2", k_indep(), base);
    show("dep", k_dep(), base);
    // the load chain: x9 points at a word that points at itself
    uint64_t best = ~0ull;
#pragma clang loop unroll(disable)
    for (int k = 0; k < 3; k++) {
        uint64_t t0 = now();
        __asm__ volatile("mov x9, %0\n" R256("ldr x9, [x9]") :: "r"(chain) : "x9", "memory");
        uint64_t t = now() - t0;
        if (t < best) best = t;
    }
    show("load", best, base);
    show("mul", k_mul(), base);
    __asm__ volatile("mov x9, #1000\n mov x10, #3" ::: "x9", "x10");
    show("div", k_div(), base);
    show("fadd", k_fadd(), base);
    show("fmadd", k_fmadd(), base);
    show("fdiv", k_fdiv(), base);
    show("ldst", k_ldst(), base);
    puts_("a53t: done\n");
    exit_(0);
}
