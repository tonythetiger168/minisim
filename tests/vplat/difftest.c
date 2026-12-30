// difftest.c - a program for the DiffTest reference library
// (src/vp/difftest_ref.cpp, tests/vplat/difftest_check.cpp). Bare machine:
// only RAM, no device. Integer, multiply and divide, atomics, traps (ecall,
// illegal instruction, a trip to user mode), CSRs and, built with F and D,
// floating point. It ends by writing (result << 1) | 1 to tohost.
#include <stdint.h>

volatile uint64_t tohost __attribute__((section(".tohost")));

void exit(int code) {
    tohost = ((uint64_t)code << 1) | 1;
    for (;;) {}
}

static volatile uint64_t traps, lastCause;
extern void trap_entry(void);
extern void user_code(void);
__asm__(
    ".align 4\n"
    "trap_entry:\n"
    "  csrw mscratch, t0\n"
    "  la t0, traps\n"
    "  ld t1, 0(t0)\n"
    "  addi t1, t1, 1\n"
    "  sd t1, 0(t0)\n"
    "  csrr t1, mcause\n"
    "  la t0, lastCause\n"
    "  sd t1, 0(t0)\n"
    "  li t0, 8\n"                 // ecall from U: back to M after user_code's ecall
    "  beq t1, t0, 1f\n"
    "  csrr t0, mepc\n"            // others: skip the 4-byte instruction
    "  addi t0, t0, 4\n"
    "  csrw mepc, t0\n"
    "  csrr t0, mscratch\n"
    "  mret\n"
    "1:\n"
    "  csrr t0, mepc\n"
    "  addi t0, t0, 4\n"
    "  csrw mepc, t0\n"
    "  li t0, 0x1800\n"            // MPP = M: return to the caller in M
    "  csrs mstatus, t0\n"
    "  csrr t0, mscratch\n"
    "  mret\n"
    ".align 4\n"
    "user_code:\n"
    "  addi a0, a0, 7\n"
    "  mul a0, a0, a0\n"
    "  ecall\n"
    "  ret\n");

static uint64_t mix(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    return x ^ (x >> 33);
}

static uint64_t ints(void) {
    uint64_t s = 1;
    for (uint64_t i = 1; i < 400; i++) {
        uint64_t a = mix(i), b = mix(s) | 1;
        s += a / b + a % b + (uint64_t)((int64_t)a / (int64_t)b) + (a * b) + ((__uint128_t)a * b >> 64);
        s ^= (uint32_t)a / ((uint32_t)b | 1) + (uint64_t)(int64_t)(int32_t)(a >> 7);
        s = (s << (i & 63)) | (s >> ((64 - i) & 63));
    }
    return s;
}

static uint64_t atomics(void) {
    static volatile uint64_t cell;
    static volatile uint32_t word;
    uint64_t s = 0;
    for (int i = 0; i < 64; i++) {
        s += __atomic_fetch_add(&cell, (uint64_t)i * 3, __ATOMIC_SEQ_CST);
        s += __atomic_fetch_xor(&word, (uint32_t)i * 0x9e3779b9u, __ATOMIC_SEQ_CST);
        uint64_t exp = cell;
        __atomic_compare_exchange_n(&cell, &exp, exp + 11, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        s += __atomic_fetch_or(&cell, 1ull << (i & 63), __ATOMIC_SEQ_CST);
    }
    return s + cell + word;
}

#ifdef __riscv_flen
static double fsqrt_d(double x) { double r; __asm__("fsqrt.d %0, %1" : "=f"(r) : "f"(x)); return r; }
static double fmadd_d(double a, double b, double c) {
    double r;
    __asm__("fmadd.d %0, %1, %2, %3" : "=f"(r) : "f"(a), "f"(b), "f"(c));
    return r;
}
static uint64_t floats(void) {
    double d = 1.0, acc = 0;
    float f = 0.5f;
    for (int i = 1; i < 200; i++) {
        d = d * 1.000123 + 1.0 / i;
        acc += fsqrt_d(d) - (double)(int64_t)(d * 3.7);
        f = f * 1.25f - (float)i / 7.0f;
        acc += f;
        acc = fmadd_d(acc, 0.999, (double)(uint32_t)i);
    }
    uint64_t r;
    __builtin_memcpy(&r, &acc, 8);
    uint64_t fl;
    __asm__ volatile("frflags %0" : "=r"(fl));
    return r ^ fl;
}
#endif

static uint64_t traps_and_csrs(void) {
    __asm__ volatile("csrw mtvec, %0" ::"r"(trap_entry));
    __asm__ volatile("ecall");                    // from M
    __asm__ volatile(".word 0xffffffff");         // illegal
    __asm__ volatile("csrw mscratch, %0" ::"r"(0x1234ull));
    uint64_t sc;
    __asm__ volatile("csrr %0, mscratch" : "=r"(sc));
    // To user mode and back: MPP = U, mepc = user_code, mret; user_code's
    // ecall comes back to M after it.
    uint64_t a0 = 5;
    __asm__ volatile(
        "li t0, 0x1800\n"
        "csrc mstatus, t0\n"
        "la t0, 1f\n"
        "mv ra, t0\n"
        "csrw mepc, %1\n"
        "mret\n"
        "1:\n"
        : "+r"(a0)
        : "r"(user_code)
        : "t0", "ra", "memory");
    // misa, mstatus as seen here, the trap count and cause.
    uint64_t misa, ms;
    __asm__ volatile("csrr %0, misa" : "=r"(misa));
    __asm__ volatile("csrr %0, mstatus" : "=r"(ms));
    return sc + a0 * 3 + traps * 101 + lastCause + misa + (ms & 0x1888);
}

int main(void) {
#ifdef __riscv_flen
    __asm__ volatile("csrs mstatus, %0" ::"r"(0x2000ull));  // FS = Initial
#endif
    uint64_t s = ints();
    s = mix(s + atomics());
#ifdef __riscv_flen
    s = mix(s + floats());
#endif
    s = mix(s + traps_and_csrs());
    // Pass if traps were taken as expected: two in M plus the user ecall.
    return traps == 3 && lastCause == 8 && s != 0 ? 0 : 3;
}
