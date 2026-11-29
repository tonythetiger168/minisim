// mte.c - the Memory Tagging Extension (FEAT_MTE, MTE2, MTE3): the ID
// fields; IRG (the RGSR_EL1 LFSR, GCR_EL1 exclusions), GMI, ADDG, SUBG,
// SUBP, SUBPS; LDG, STG, STZG, ST2G, STZ2G and their index forms, STGP,
// LDGM, STGM, STZGM, DC GVA, DC GZVA; tag access off (SCTLR_EL1.ATA 0);
// the tag check of loads and stores to Normal Tagged memory (MAIR 0xf0):
// synchronous (DFSC 0x11, FAR with the tag), asynchronous (TFSR_EL1),
// asymmetric; PSTATE.TCO (MSR, the TCO register, set on exception entry,
// kept in SPSR_EL1 bit 25), TCR_EL1.TCMA1, the EL0 controls for LDTR /
// STTR (ATA0, TCF0); a page checked after its tags change; memory not
// tagged (MAIR 0xff) never checked. Expected values follow the Armv9.4-A
// pseudocode (ChooseNonExcludedTag, NextRandomTagBit, CheckTag). Run with
// -mte; without it, the ID fields say no MTE and IRG, MSR TCO are UNDEFINED.
#include "rt.h"
void secondary(int cpu) { (void)cpu; }
void exit(int code) { exit_(code); }

static volatile uint64_t esr, far, spsr_seen;
static volatile int traps;
void trap(int kind, struct frame* f) {
    (void)kind;
    esr = SYSREG_READ(esr_el1);
    far = SYSREG_READ(far_el1);
    spsr_seen = f->spsr;
    traps++;
    const unsigned ec = (unsigned)(esr >> 26);
    if (ec == 0x25 || ec == 0x00) {  // data abort, undefined: skip the instruction, x0 = 0xdead
        f->x[0] = 0xdead;
        f->elr += 4;
        return;
    }
    puts_("unexpected trap\n");
    exit_(9);
}

extern uint64_t __pt[];
static uint8_t tbuf[4 * 4096] __attribute__((aligned(4096)));  // mapped tagged at HI
#define AF (1ull << 10)
#define SH (3ull << 8)
#define ATTR(n) ((uint64_t)(n) << 2)
#define AP_EL0 (1ull << 6)
#define HI 0xffffff8000000000ull
#define TAG(a, t) (((uint64_t)(a) & ~(15ull << 56)) | (uint64_t)(t) << 56)
#define TAGOF(a) ((unsigned)((uint64_t)(a) >> 56) & 15)

#define SCTLR_ATA (1ull << 43)
#define SCTLR_ATA0 (1ull << 42)
#define TCF(v) ((uint64_t)(v) << 40)
#define TCF0(v) ((uint64_t)(v) << 38)

static uint64_t sctlr0;
static void sctlr(uint64_t bits) {
    SYSREG_WRITE(sctlr_el1, sctlr0 | bits);
    __asm__ volatile("isb");
}
static uint64_t ld8(uint64_t a) {
    register uint64_t x0 __asm__("x0") = 0;
    __asm__ volatile("ldr %0, [%1]" : "+r"(x0) : "r"(a) : "memory");
    return x0;
}
static uint64_t st8(uint64_t a, uint64_t v) {
    register uint64_t x0 __asm__("x0") = v;
    __asm__ volatile("str %0, [%1]" : "+r"(x0) : "r"(a) : "memory");
    return x0;  // 0xdead after a fault
}
static uint64_t ldtr8(uint64_t a) {
    register uint64_t x0 __asm__("x0") = 0;
    __asm__ volatile("ldtr %0, [%1]" : "+r"(x0) : "r"(a) : "memory");
    return x0;
}
static uint64_t ldg(uint64_t a) {
    uint64_t r = a;
    __asm__ volatile("ldg %0, [%1]" : "+r"(r) : "r"(a) : "memory");
    return r;
}
static void stg(uint64_t a) { __asm__ volatile("stg %0, [%0]" :: "r"(a) : "memory"); }

// the pseudocode's tag choice, for the expected values
static unsigned choose(unsigned tag, unsigned offset, unsigned exclude) {
    if ((exclude & 0xffff) == 0xffff) return 0;
    if (offset == 0) while (exclude >> tag & 1) tag = (tag + 1) & 15;
    while (offset) {
        offset--;
        tag = (tag + 1) & 15;
        while (exclude >> tag & 1) tag = (tag + 1) & 15;
    }
    return tag;
}
static uint64_t seed;  // RGSR_EL1.SEED<15:0>
static unsigned randomTag(void) {
    unsigned tag = 0;
    for (int k = 0; k < 4; k++) {
        const unsigned top = (unsigned)((seed >> 5) ^ (seed >> 3) ^ (seed >> 2) ^ seed) & 1;
        seed = (uint64_t)top << 15 | seed >> 1;
        tag |= top << k;
    }
    return tag;
}

int main(int cpu) {
    (void)cpu;
    if (!(SYSREG_READ(id_aa64pfr1_el1) >> 8 & 15)) {  // without -mte: none of it
        uint64_t r;
        traps = 0;
        __asm__ volatile("mov x0, #0\n irg x0, x0\n mov %0, x0" : "=r"(r) :: "x0");
        check("no MTE: IRG undefined", traps == 1 && (esr >> 26) == 0);
        __asm__ volatile("mov x0, #0\n .inst 0xd503409f\n mov %0, x0" : "=r"(r) :: "x0");  // MSR TCO, #0
        check("no MTE: MSR TCO undefined", traps == 2);
        if (fails) { puts_("mte: "); putd((uint64_t)fails); puts_(" failed\n"); exit_(1); }
        puts_("mte: not implemented (no -mte), all passed\n");
        exit_(0);
    }
    check("ID_AA64PFR1_EL1 MTE 3", (SYSREG_READ(id_aa64pfr1_el1) >> 8 & 15) == 3);
    check("GMID_EL1 BS 4", (SYSREG_READ(s3_1_c0_c0_4) & 15) == 4);

    // RAM at its own address, Normal (MAIR attr 1, 0xff); tbuf at HI,
    // Normal Tagged (attr 2, 0xf0), the fourth page EL0 read/write; tbuf at
    // HI + 16 KiB untagged (attr 1)
    uint64_t* l1lo = __pt;
    uint64_t* l1hi = __pt + 512;
    uint64_t* l2hi = __pt + 1024;
    uint64_t* l3hi = __pt + 1536;
    for (int i = 0; i < 2048; i++) __pt[i] = 0;
    l1lo[0] = 0x00000000ull | AF | 1;
    l1lo[1] = 0x40000000ull | AF | SH | ATTR(1) | 1;
    l1hi[0] = (uint64_t)l2hi | 3;
    l2hi[0] = (uint64_t)l3hi | 3;
    for (int k = 0; k < 4; k++) {
        l3hi[k] = ((uint64_t)tbuf + 4096 * k) | AF | SH | ATTR(2) | (k == 3 ? AP_EL0 | 1ull << 53 : 0) | 3;
        l3hi[4 + k] = ((uint64_t)tbuf + 4096 * k) | AF | SH | ATTR(1) | 3;
    }
    const uint64_t tcr = 25ull | 1ull << 8 | 1ull << 10 | 3ull << 12 | 25ull << 16 | 1ull << 24 | 1ull << 26 |
                         3ull << 28 | 2ull << 30 | 2ull << 32 | 1ull << 37 | 1ull << 38;
    SYSREG_WRITE(mair_el1, 0xf0ff00ull);
    SYSREG_WRITE(tcr_el1, tcr);
    SYSREG_WRITE(ttbr0_el1, (uint64_t)l1lo);
    SYSREG_WRITE(ttbr1_el1, (uint64_t)l1hi);
    __asm__ volatile("dsb sy; isb");
    sctlr0 = SYSREG_READ(sctlr_el1) | 1 | 1 << 2 | 1 << 12;
    sctlr(0);
    const uint64_t T = HI, U = HI + 0x4000;  // tagged, the same memory untagged

    // ATA 0: IRG, ADDG give tag 0, LDG reads 0, STG does nothing
    uint64_t r;
    SYSREG_WRITE(s3_0_c1_c0_6, 0);  // GCR_EL1
    __asm__ volatile("irg %0, %1" : "=r"(r) : "r"(TAG(T, 5)));
    check("ATA 0: IRG tag 0", TAGOF(r) == 0);
    __asm__ volatile("addg %0, %1, #16, #3" : "=r"(r) : "r"(TAG(T, 5)));
    check("ATA 0: ADDG tag 0, address + 16", r == TAG(T + 16, 0));
    stg(TAG(T, 7));
    check("ATA 0: LDG 0", TAGOF(ldg(TAG(T, 9))) == 0);

    sctlr(SCTLR_ATA);
    check("ATA 1: STG did nothing", TAGOF(ldg(T)) == 0);

    // IRG with RRND 0: RGSR_EL1 TAG and SEED (NextRandomTagBit)
    seed = 0xace1;
    SYSREG_WRITE(s3_0_c1_c0_5, seed << 8 | 3);  // RGSR_EL1
    SYSREG_WRITE(s3_0_c1_c0_6, 0x0011);       // exclude tags 0 and 4
    unsigned last = 3, ok = 1;
    for (int k = 0; k < 20; k++) {
        __asm__ volatile("irg %0, %1, %2" : "=r"(r) : "r"(T), "r"((uint64_t)0x0100));  // and tag 8
        last = choose(last, randomTag(), 0x0111);
        if (TAGOF(r) != last || (r & ~(15ull << 56)) != (T & ~(15ull << 56))) ok = 0;
    }
    check("IRG: the RGSR_EL1 LFSR, exclusions from GCR_EL1 and Xm", ok);
    const uint64_t rg = SYSREG_READ(s3_0_c1_c0_5);
    check("IRG: RGSR_EL1 TAG and SEED updated", (rg & 15) == last && (rg >> 8 & 0xffff) == seed);
    // RRND 1: never an excluded tag
    SYSREG_WRITE(s3_0_c1_c0_6, 1u << 16 | 0xfff0);
    ok = 1;
    unsigned seen = 0;
    for (int k = 0; k < 64; k++) {
        __asm__ volatile("irg %0, %1" : "=r"(r) : "r"(T));
        if (TAGOF(r) > 3) ok = 0;
        seen |= 1u << TAGOF(r);
    }
    check("IRG RRND: tags 0-3 only, all of them seen", ok && seen == 15);
    SYSREG_WRITE(s3_0_c1_c0_6, 0xffff);
    __asm__ volatile("irg %0, %1" : "=r"(r) : "r"(TAG(T, 6)));
    check("IRG: all excluded gives 0", TAGOF(r) == 0);

    // ADDG, SUBG: ChooseNonExcludedTag with GCR_EL1.Exclude
    SYSREG_WRITE(s3_0_c1_c0_6, 0x0006);
    __asm__ volatile("addg %0, %1, #32, #3" : "=r"(r) : "r"(TAG(T, 0)));
    check("ADDG: tag 0 + 3 skipping 1, 2 = 5", r == TAG(T + 32, 5));
    __asm__ volatile("addg %0, %1, #0, #0" : "=r"(r) : "r"(TAG(T, 1)));
    check("ADDG #0: an excluded tag moves on", r == TAG(T, 3));
    __asm__ volatile("subg %0, %1, #1008, #15" : "=r"(r) : "r"(TAG(T + 2048, 14)));
    check("SUBG: address - 1008, tag 14 + 15 (wrapping, skipping 1, 2)", r == TAG(T + 2048 - 1008, choose(14, 15, 6)));
    // GMI, SUBP, SUBPS
    __asm__ volatile("gmi %0, %1, %2" : "=r"(r) : "r"(TAG(T, 9)), "r"((uint64_t)0x10));
    check("GMI", r == (0x10 | 1u << 9));
    __asm__ volatile("subp %0, %1, %2" : "=r"(r) : "r"(TAG(0x1000, 3) | 0xa0ull << 56), "r"(TAG(0x1100, 7)));
    check("SUBP: the 56-bit addresses", r == (uint64_t)-0x100);
    uint64_t nzcv;
    __asm__ volatile("subps %0, %2, %3\n mrs %1, nzcv" : "=r"(r), "=r"(nzcv) : "r"(TAG(T, 3)), "r"(TAG(T, 4)));
    check("SUBPS: equal addresses, Z and C", r == 0 && (nzcv >> 28) == 6);
    __asm__ volatile("subps %0, %2, %3\n mrs %1, nzcv" : "=r"(r), "=r"(nzcv) : "r"((uint64_t)0x10), "r"((uint64_t)0x20));
    check("SUBPS: negative, N", r == (uint64_t)-0x10 && (nzcv >> 28) == 8);

    // STG, LDG and the index forms
    for (unsigned k = 0; k < sizeof tbuf; k++) tbuf[k] = 0x5a;
    stg(TAG(T + 0x100, 0xa));
    check("STG / LDG", TAGOF(ldg(T + 0x100)) == 0xa && TAGOF(ldg(T + 0x10f)) == 0xa && TAGOF(ldg(T + 0x110)) == 0);
    check("LDG: Xt keeps its other bits", ldg(TAG(T + 0x100, 3)) == TAG(T + 0x100, 0xa));
    uint64_t a = TAG(T + 0x200, 4);
    __asm__ volatile("stg %0, [%0, #32]!" : "+r"(a) :: "memory");
    check("STG pre-index", a == TAG(T + 0x220, 4) && TAGOF(ldg(T + 0x220)) == 4);
    a = TAG(T + 0x300, 6);
    __asm__ volatile("stg %0, [%0], #-16" : "+r"(a) :: "memory");
    check("STG post-index", a == TAG(T + 0x2f0, 6) && TAGOF(ldg(T + 0x300)) == 6);
    __asm__ volatile("mov x9, %0\n ldg x9, [%1, #-16]\n mov %0, x9" : "+r"(a) : "r"(T + 0x310) : "x9");
    check("LDG with an offset", TAGOF(a) == 6);
    a = TAG(T + 0x400, 0xc);
    __asm__ volatile("st2g %0, [%0]" :: "r"(a) : "memory");
    check("ST2G: two granules", TAGOF(ldg(T + 0x400)) == 0xc && TAGOF(ldg(T + 0x410)) == 0xc && TAGOF(ldg(T + 0x420)) == 0);
    check("STG, ST2G keep the data", tbuf[0x400] == 0x5a && tbuf[0x41f] == 0x5a);
    a = TAG(T + 0x500, 0xd);
    __asm__ volatile("stzg %0, [%0]" :: "r"(a) : "memory");
    check("STZG: tag and 16 zero bytes", TAGOF(ldg(T + 0x500)) == 0xd && tbuf[0x500] == 0 && tbuf[0x50f] == 0 && tbuf[0x510] == 0x5a);
    a = TAG(T + 0x600, 0xe);
    __asm__ volatile("stz2g %0, [%0, #32]" :: "r"(a) : "memory");
    check("STZ2G: two granules, 32 zero bytes", TAGOF(ldg(T + 0x630)) == 0xe && tbuf[0x620] == 0 && tbuf[0x63f] == 0 && tbuf[0x640] == 0x5a && tbuf[0x61f] == 0x5a);
    a = TAG(T + 0x700, 0x3);
    __asm__ volatile("stgp %1, %2, [%0, #16]" :: "r"(a), "r"(0x1111111111111111ull), "r"(0x2222222222222222ull) : "memory");
    check("STGP: data and the address's tag", TAGOF(ldg(T + 0x710)) == 3 && *(volatile uint64_t*)&tbuf[0x710] == 0x1111111111111111ull &&
                                                   *(volatile uint64_t*)&tbuf[0x718] == 0x2222222222222222ull);
    __asm__ volatile("mov x0, #0\n stg %1, [%1]\n mov %0, x0" : "=r"(r) : "r"(T + 0x808) : "x0", "memory");
    check("STG unaligned: alignment fault", r == 0xdead && (esr & 0x3f) == 0x21 && (esr >> 6 & 1));

    // LDGM, STGM, STZGM (64-byte blocks), DC GVA, DC GZVA
    __asm__ volatile("stgm %0, [%1]" :: "r"(0xfedcba9876543210ull), "r"(T + 0x840) : "memory");
    check("STGM: tags from the nibbles at address<7:4>", TAGOF(ldg(T + 0x840)) == 4 && TAGOF(ldg(T + 0x870)) == 7 && TAGOF(ldg(T + 0x880)) == 0);
    __asm__ volatile("ldgm %0, [%1]" : "=r"(r) : "r"(T + 0x860));
    check("LDGM", r == 0x76540000ull);
    __asm__ volatile("stzgm %0, [%1]" :: "r"(0x9ull), "r"(T + 0x900) : "memory");
    check("STZGM", TAGOF(ldg(T + 0x930)) == 9 && tbuf[0x900] == 0 && tbuf[0x93f] == 0 && tbuf[0x940] == 0x5a);
    __asm__ volatile("dc gva, %0" :: "r"(TAG(T + 0xa10, 0xb)) : "memory");
    check("DC GVA: the block's tags", TAGOF(ldg(T + 0xa00)) == 0xb && TAGOF(ldg(T + 0xa30)) == 0xb && tbuf[0xa00] == 0x5a);
    __asm__ volatile("dc gzva, %0" :: "r"(TAG(T + 0xb00, 0x2)) : "memory");
    check("DC GZVA: tags and zeros", TAGOF(ldg(T + 0xb30)) == 2 && tbuf[0xb00] == 0 && tbuf[0xb3f] == 0 && tbuf[0xb40] == 0x5a);
    stg(TAG(U + 0xc00, 5));
    check("untagged memory: LDG 0, STG ignored", TAGOF(ldg(U + 0xc00)) == 0 && TAGOF(ldg(T + 0xc00)) == 0);

    // tag checks: TCF 0 none
    stg(TAG(T + 0x1000, 5));
    traps = 0;
    r = ld8(TAG(T + 0x1000, 6));
    check("TCF 0: no check", traps == 0);
    // TCF 1: synchronous; the page checked after its tags change
    sctlr(SCTLR_ATA | TCF(1));
    r = ld8(TAG(T + 0x1000, 5));
    check("TCF 1: the right tag loads", traps == 0 && r == 0x5a5a5a5a5a5a5a5aull);
    r = ld8(TAG(T + 0x1000, 6));
    check("TCF 1: a wrong tag faults (EC 0x25, DFSC 0x11, read)", traps == 1 && r == 0xdead && (esr >> 26) == 0x25 &&
                                                                  (esr & 0x3f) == 0x11 && !(esr >> 6 & 1) && far == TAG(T + 0x1000, 6));
    r = st8(TAG(T + 0x1008, 4), 1);
    check("TCF 1: a store faults (WnR), nothing written", traps == 2 && r == 0xdead && (esr >> 6 & 1) && tbuf[0x1008] == 0x5a);
    check("the fault's SPSR_EL1: TCO 0", !(spsr_seen >> 25 & 1));
    stg(TAG(T + 0x1000, 6));
    traps = 0;
    r = ld8(TAG(T + 0x1000, 5));
    check("TCF 1: tags changed by STG are checked at once", traps == 1);
    r = ld8(TAG(T + 0x1010, 0));
    check("an access in the next granule (tag 0) passes", traps == 1);
    traps = 0;
    {  // an access across two granules checks both
        register uint64_t x0 __asm__("x0") = 0;
        __asm__ volatile("ldr %0, [%1]" : "+r"(x0) : "r"(TAG(T + 0x100c, 6)) : "memory");
        check("across granules: the second one checked", traps == 1);
    }
    check("untagged memory: never checked", (traps = 0, ld8(TAG(U + 0x1000, 9)), traps == 0));
    // TCO
    traps = 0;
    __asm__ volatile("msr tco, #1");
    r = ld8(TAG(T + 0x1000, 1));
    check("TCO 1: no check", traps == 0);
    check("MRS TCO", SYSREG_READ(s3_3_c4_c2_7) == 1ull << 25);
    SYSREG_WRITE(s3_3_c4_c2_7, 0);
    r = ld8(TAG(T + 0x1000, 1));
    check("MSR TCO 0: checked again", traps == 1);
    // TCMA1: tag 0xf in the upper half unchecked
    SYSREG_WRITE(tcr_el1, tcr | 1ull << 58);
    __asm__ volatile("isb");
    traps = 0;
    r = ld8(TAG(T + 0x1000, 0xf));
    check("TCMA1: tag 0xf not checked", traps == 0);
    r = ld8(TAG(T + 0x1000, 0xe));
    check("TCMA1: tag 0xe checked", traps == 1);
    SYSREG_WRITE(tcr_el1, tcr);
    __asm__ volatile("isb");
    // atomics and exclusives
    traps = 0;
    {
        uint64_t old = 0;
        __asm__ volatile("mov x0, #0\n ldadd %2, x0, [%1]\n mov %0, x0" : "=r"(old) : "r"(TAG(T + 0x1000, 2)), "r"(1ull) : "x0", "memory");
        check("LDADD: checked", traps == 1 && old == 0xdead && (esr >> 6 & 1));
        __asm__ volatile("mov x0, #0\n cas x0, %2, [%1]\n mov %0, x0" : "=r"(old) : "r"(TAG(T + 0x1000, 2)), "r"(1ull) : "x0", "memory");
        check("CAS: checked", traps == 2);
        __asm__ volatile("mov x0, #0\n ldxr x0, [%1]\n mov %0, x0" : "=r"(old) : "r"(TAG(T + 0x1000, 2)) : "x0", "memory");
        check("LDXR: checked", traps == 3);
    }
    // TCF 2: asynchronous, TFSR_EL1.TF1 (the upper half)
    SYSREG_WRITE(s3_0_c5_c6_0, 0);
    sctlr(SCTLR_ATA | TCF(2));
    traps = 0;
    r = ld8(TAG(T + 0x1000, 3));
    check("TCF 2: no exception", traps == 0 && r == 0x5a5a5a5a5a5a5a5aull);
    check("TCF 2: TFSR_EL1.TF1", SYSREG_READ(s3_0_c5_c6_0) == 2);
    SYSREG_WRITE(s3_0_c5_c6_0, 0);
    r = ld8(TAG(T + 0x1000, 6));
    check("TCF 2: the right tag reports nothing", SYSREG_READ(s3_0_c5_c6_0) == 0);
    // TCF 3: asymmetric, loads synchronous, stores asynchronous
    sctlr(SCTLR_ATA | TCF(3));
    r = ld8(TAG(T + 0x1000, 3));
    check("TCF 3: a load faults", traps == 1);
    r = st8(TAG(T + 0x1000, 3), 0x77);
    check("TCF 3: a store reports, and is done", traps == 1 && r == 0x77 && SYSREG_READ(s3_0_c5_c6_0) == 2 && tbuf[0x1000] == 0x77);
    SYSREG_WRITE(s3_0_c5_c6_0, 0);
    // EL0 controls for LDTR: ATA0, TCF0 (the fourth page, EL0 read/write)
    stg(TAG(T + 0x3000, 8));
    sctlr(SCTLR_ATA | TCF(1));
    traps = 0;
    r = ldtr8(TAG(T + 0x3000, 1));
    check("LDTR: TCF0 0, not checked", traps == 0);
    sctlr(SCTLR_ATA | TCF(1) | SCTLR_ATA0 | TCF0(1));
    r = ldtr8(TAG(T + 0x3000, 1));
    check("LDTR: TCF0 1, ATA0 1: checked", traps == 1 && (esr & 0x3f) == 0x11);
    r = ldtr8(TAG(T + 0x3000, 8));
    check("LDTR: the right tag", traps == 1);
    sctlr(SCTLR_ATA | SCTLR_ATA0 | TCF0(2));
    SYSREG_WRITE(s3_0_c5_c6_1, 0);
    r = ldtr8(TAG(T + 0x3000, 1));
    check("LDTR: TCF0 2: TFSRE0_EL1.TF1", traps == 1 && SYSREG_READ(s3_0_c5_c6_1) == 2 && SYSREG_READ(s3_0_c5_c6_0) == 0);
    // a page used while unchecked, then checked: SCTLR_EL1 writes empty the fast tables
    sctlr(SCTLR_ATA);
    traps = 0;
    for (int k = 0; k < 4; k++) r = ld8(TAG(T + 0x1000, 3));
    sctlr(SCTLR_ATA | TCF(1));
    r = ld8(TAG(T + 0x1000, 3));
    check("checked from the SCTLR_EL1 write on", traps == 1);
    // exception entry sets TCO; ERET restores it
    __asm__ volatile("msr tco, #1");
    r = ld8(TAG(T + 0x1000, 3));  // no fault: TCO
    __asm__ volatile("msr tco, #0");
    traps = 0;
    {
        uint64_t t0;
        __asm__ volatile("msr tco, #1\n mov x0, #0\n .inst 0x00000000\n mrs %0, s3_3_c4_c2_7\n msr tco, #0" : "=r"(t0) :: "x0", "memory");
        check("an exception keeps TCO 1 in SPSR_EL1 and ERET restores it", traps == 1 && (spsr_seen >> 25 & 1) && t0 == 1ull << 25);
    }
    sctlr(0);

    if (fails) { puts_("mte: "); putd((uint64_t)fails); puts_(" failed\n"); exit_(1); }
    puts_("mte: all passed\n");
    exit_(0);
}
