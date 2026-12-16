// xje2.c - micro-benchmarks for mvplat -cpumodel xj-e2: each kernel's cycle
// count (mcycle around it, second run: warm caches and predictor) against
// the value the E2 timing rules give by hand (xj_e2.hpp, docs/VPLAT.md).
// Without the model every instruction is one cycle, so the counts differ
// and the program says so.
#include "rt.h"

void exit(int code) { exit_(code); }

#define RUN(name, setup, body)                                                    \
    static uint64_t name(void) {                                                  \
        uint64_t a, b;                                                            \
        __asm__ volatile(setup "\n csrr %0, mcycle\n" body "\n csrr %1, mcycle"   \
                         : "=&r"(a), "=&r"(b)                                     \
                         :                                                        \
                         : "t0", "t1", "t2", "t3", "ft0", "ft1", "memory");      \
        return b - a;                                                             \
    }

// 64 independent ALU instructions: two a cycle.
RUN(k_pairs, "li t1, 0\n li t2, 0", ".rept 32\n addi t1, t1, 1\n addi t2, t2, 1\n .endr")
// 64 dependent ALU instructions: one a cycle (forwarding).
RUN(k_chain, "li t1, 0", ".rept 64\n addi t1, t1, 1\n .endr")
// 32 loads, each the next one's address: load to use is 2 cycles.
RUN(k_ldchain, "la t1, self", ".rept 32\n ld t1, 0(t1)\n .endr")
// 16 dependent multiplies: 3 cycles each.
RUN(k_mul, "li t1, 3\n li t2, 1", ".rept 16\n mul t1, t1, t2\n .endr")
// 8 dependent double adds: 4 cycles each.
RUN(k_fadd, "fmv.d.x ft0, zero\n fmv.d.x ft1, zero", ".rept 8\n fadd.d ft0, ft0, ft1\n .endr")
// 8 loads chasing lines 8 KiB apart: one L1 set, 8 lines for 4 ways, so
// each misses L1 and hits the L2 (14 cycles load to use).
RUN(k_l2, "li t1, 0x84000000", ".rept 8\n ld t1, 0(t1)\n .endr")
// 16 loads chasing lines 64 KiB apart: one L2 set, 16 lines for 8 ways, so
// each goes to memory (134 cycles load to use).
RUN(k_mem, "li t1, 0x85000000", ".rept 16\n ld t1, 0(t1)\n .endr")

static uint64_t self __attribute__((used));

static void ring(uint64_t base, uint64_t stride, int n) {
    for (int i = 0; i < n; i++) *(volatile uint64_t*)(base + i * stride) = base + ((i + 1) % n) * stride;
}

int main(int hart) {
    if (hart) return 0;
    self = (uint64_t)&self;
    ring(0x84000000u, 8192, 8);
    ring(0x85000000u, 65536, 16);
    csr_set(mstatus, 1u << 13);  // FS: the FPU on
    struct { const char* n; uint64_t (*f)(void); uint64_t want; } k[] = {
        {"pairs", k_pairs, 33}, {"chain", k_chain, 65}, {"ldchain", k_ldchain, 64}, {"mul", k_mul, 48},
        {"fadd", k_fadd, 32},   {"l2", k_l2, 112},       {"mem", k_mem, 2144},
    };
    int bad = 0;
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) {
        k[i].f();
        uint64_t c = k[i].f();
        puts_(k[i].n);
        puts_(" ");
        putd((uint32_t)c);
        if (c != k[i].want) { puts_(" (want "); putd((uint32_t)k[i].want); puts_(")"); bad = 1; }
        puts_("\n");
    }
    puts_(bad ? "xje2: cycle counts differ\n" : "xje2: all cycle counts exact\n");
    return 0;
}
