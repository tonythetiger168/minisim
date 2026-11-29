// sve.c - the Scalable Vector Extension (FEAT_SVE, FEAT_SVE2) at a vector
// length of 128 bits: the ID fields; the CPACR_EL1.ZEN trap (EC 0x19);
// ZCR_EL1; RDVL, CNTB; first-faulting and non-faulting loads at the end of
// a mapped page (FFR cleared from the faulting element, no exception after
// the first element; a fault on the first element of LDFF1 taken; none for
// LDNF1); WHILERW / WHILEWR with a difference below one element (the
// Arm ARM pseudocode: all true); and a predicated loop over an array.
#include "rt.h"
void secondary(int cpu) { (void)cpu; }
void exit(int code) { exit_(code); }
static volatile uint64_t esr, far;
static volatile int traps;
void trap(int kind, struct frame* f) {
    (void)kind;
    esr = SYSREG_READ(esr_el1);
    far = SYSREG_READ(far_el1);
    traps++;
    const unsigned ec = (unsigned)(esr >> 26);
    if (ec == 0x19 || ec == 0x25) { f->elr += 4; return; }  // SVE access, data abort: skip the instruction
    puts_("unexpected trap\n");
    exit_(9);
}

extern uint64_t __pt[];
static uint64_t page[512] __attribute__((aligned(4096)));
#define AF (1ull << 10)
#define SH (3ull << 8)
#define NORMAL (1ull << 2)
#define HI 0xffffff8000000000ull
#define SVE ".arch_extension sve2\n"

static uint64_t rdvl(void) { uint64_t v = 0; __asm__ volatile(SVE "rdvl %0, #1" : "+r"(v)); return v; }
static uint64_t cntb(void) { uint64_t v; __asm__ volatile(SVE "cntb %0" : "=r"(v)); return v; }

// LDFF1D / LDNF1D of two elements at a, then RDFFR: the elements and FFR
struct ld { uint64_t e0, e1, ffr; };
static struct ld ldff(uint64_t a) {
    uint64_t out[2] = {0x1111, 0x2222}, ffr = 0;
    __asm__ volatile(SVE "ptrue p0.d\n setffr\n mov z0.d, #-1\n ldff1d z0.d, p0/z, [%2]\n rdffr p1.b\n"
                     " st1d z0.d, p0, [%1]\n str p1, [%3]\n"
                     :: "r"(0), "r"(out), "r"(a), "r"(&ffr) : "memory", "v0", "p0", "p1");
    return (struct ld){out[0], out[1], ffr};
}
static struct ld ldnf(uint64_t a) {
    uint64_t out[2] = {0x1111, 0x2222}, ffr = 0;
    __asm__ volatile(SVE "ptrue p0.d\n setffr\n mov z0.d, #-1\n ldnf1d z0.d, p0/z, [%2]\n rdffr p1.b\n"
                     " st1d z0.d, p0, [%1]\n str p1, [%3]\n"
                     :: "r"(0), "r"(out), "r"(a), "r"(&ffr) : "memory", "v0", "p0", "p1");
    return (struct ld){out[0], out[1], ffr};
}
static uint64_t whilewr(uint64_t a, uint64_t b) {
    uint64_t p = 0;
    __asm__ volatile(SVE "whilewr p2.d, %1, %2\n str p2, [%0]" :: "r"(&p), "r"(a), "r"(b) : "memory", "p2");
    return p;
}
static uint64_t whilerw(uint64_t a, uint64_t b) {
    uint64_t p = 0;
    __asm__ volatile(SVE "whilerw p2.s, %1, %2\n str p2, [%0]" :: "r"(&p), "r"(a), "r"(b) : "memory", "p2");
    return p;
}
// sum of n 32-bit values with WHILELO, a governed load and UADDV
static uint64_t sum(const uint32_t* v, uint64_t n) {
    uint64_t s = 0, i = 0;
    __asm__ volatile(SVE "mov z1.d, #0\n"
                     "1: whilelo p0.s, %1, %3\n b.none 2f\n ld1w z0.s, p0/z, [%2, %1, lsl #2]\n"
                     " add z1.s, p0/m, z1.s, z0.s\n incw %1\n b 1b\n"
                     "2: ptrue p0.s\n uaddv d2, p0, z1.s\n fmov %0, d2\n"
                     : "+r"(s), "+r"(i) : "r"(v), "r"(n) : "memory", "v0", "v1", "v2", "p0", "cc");
    return s;
}

static uint32_t arr[37];

int main(int cpu) {
    (void)cpu;
    check("ID_AA64PFR0_EL1 SVE", (SYSREG_READ(id_aa64pfr0_el1) >> 32 & 15) == 1);
    check("ID_AA64ZFR0_EL1 SVEver: SVE2", (SYSREG_READ(s3_0_c0_c4_4) & 15) == 1);

    // CPACR_EL1.ZEN 0: an SVE instruction traps with EC 0x19
    traps = 0;
    const uint64_t v0 = rdvl();
    check("ZEN 0: trap", traps == 1 && (esr >> 26) == 0x19 && v0 == 0);
    SYSREG_WRITE(cpacr_el1, 3ull << 20 | 3ull << 16);
    __asm__ volatile("isb");
    check("RDVL, CNTB: 16 bytes", rdvl() == 16 && cntb() == 16 && traps == 1);
    SYSREG_WRITE(s3_0_c1_c2_0, 3);  // ZCR_EL1.LEN 3 (512 bits): the length stays 128
    __asm__ volatile("isb");
    check("ZCR_EL1", (SYSREG_READ(s3_0_c1_c2_0) & 15) == 3 && rdvl() == 16);

    // a page at HI followed by an unmapped one
    uint64_t* l1lo = __pt;
    uint64_t* l1hi = __pt + 512;
    uint64_t* l2hi = __pt + 1024;
    uint64_t* l3hi = __pt + 1536;
    for (int i = 0; i < 2048; i++) __pt[i] = 0;
    l1lo[0] = 0x00000000ull | AF | 1;
    l1lo[1] = 0x40000000ull | AF | SH | NORMAL | 1;
    l1hi[0] = (uint64_t)l2hi | 3;
    l2hi[0] = (uint64_t)l3hi | 3;
    l3hi[0] = (uint64_t)page | AF | SH | NORMAL | 3;
    const uint64_t tcr = 25ull | 1ull << 8 | 1ull << 10 | 3ull << 12 | 25ull << 16 | 1ull << 24 | 1ull << 26 |
                         3ull << 28 | 2ull << 30 | 2ull << 32;
    SYSREG_WRITE(mair_el1, 0xff00ull);
    SYSREG_WRITE(tcr_el1, tcr);
    SYSREG_WRITE(ttbr0_el1, (uint64_t)l1lo);
    SYSREG_WRITE(ttbr1_el1, (uint64_t)l1hi);
    __asm__ volatile("dsb sy; isb");
    SYSREG_WRITE(sctlr_el1, SYSREG_READ(sctlr_el1) | 1 | 1 << 2 | 1 << 12);
    __asm__ volatile("isb");
    page[510] = 0xaaaa;
    page[511] = 0xbbbb;
    __asm__ volatile("dsb sy");

    traps = 0;
    struct ld r = ldff(HI + 4080);
    check("LDFF1D in the page", r.e0 == 0xaaaa && r.e1 == 0xbbbb && (r.ffr & 0xffff) == 0xffff && traps == 0);
    r = ldff(HI + 4088);
    check("LDFF1D across the end: FFR from element 1 cleared, no trap",
          r.e0 == 0xbbbb && r.e1 == 0 && (r.ffr & 0xffff) == 0x00ff && traps == 0);
    r = ldff(HI + 4096);
    check("LDFF1D, the first element faults: data abort", traps == 1 && (esr >> 26) == 0x25 && far == HI + 4096);
    r = ldnf(HI + 4096);
    check("LDNF1D, the first element faults: FFR 0, no trap", r.e0 == 0 && r.e1 == 0 && (r.ffr & 0xffff) == 0 && traps == 1);
    r = ldnf(HI + 4088);
    check("LDNF1D across the end", r.e0 == 0xbbbb && r.e1 == 0 && (r.ffr & 0xffff) == 0x00ff && traps == 1);

    // WHILEWR / WHILERW: (Xm - Xn) DIV esize; 0 or less: all true
    check("WHILEWR, 1 byte apart (.d): all", (whilewr(0x1000, 0x1001) & 0xffff) == 0x0101);
    check("WHILEWR, 8 bytes apart (.d): one", (whilewr(0x1000, 0x1008) & 0xffff) == 0x0001);
    check("WHILEWR, behind: all", (whilewr(0x1008, 0x1000) & 0xffff) == 0x0101);
    check("WHILERW, 8 bytes behind (.s): two", (whilerw(0x1008, 0x1000) & 0xffff) == 0x0011);
    check("WHILERW, same: all", (whilerw(0x1000, 0x1000) & 0xffff) == 0x1111);

    uint32_t lane[4] = {0, 0, 0, 0};  // the four 32-bit lanes of z1, each wrapping
    for (unsigned i = 0; i < 37; i++) { arr[i] = i * 2654435761u; lane[i % 4] += arr[i]; }
    check("predicated loop", sum(arr, 37) == (uint64_t)lane[0] + lane[1] + lane[2] + lane[3]);
    if (!fails) puts_("sve: all passed\n");
    return fails;
}
