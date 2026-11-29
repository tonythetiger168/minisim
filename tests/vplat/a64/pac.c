// pac.c - pointer authentication (FEAT_PAuth) and branch target
// identification (FEAT_BTI): the ID fields; PACIA .. XPACD, PACGA, the PAC
// hints, RETAA, BRAA, BLRAA, BLRAAZ, LDRAA; codes in the bits above the
// address and below the tag byte (TBI), in the top byte for instruction
// addresses with TBID; keys off; a failed check making the pointer fault;
// guarded pages: BTI c / j / jc and PACIASP as landing pads for BR, BR x16
// and BLR, the Branch Target exception with SPSR_EL1.BTYPE, SCTLR_EL1.BT1.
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
    if (ec == 0x0d || ec == 0x21) {  // branch target, instruction abort: back to the caller
        f->x[0] = ec == 0x0d ? 0xdead : 0xbad;
        f->elr = f->x[30];
        f->spsr &= ~0xc00ull;
        return;
    }
    puts_("unexpected trap\n");
    exit_(9);
}

extern uint64_t __pt[];
static uint64_t data[512] __attribute__((aligned(4096)));
#define AF (1ull << 10)
#define SH (3ull << 8)
#define NORMAL (1ull << 2)
#define GP (1ull << 50)
#define HI 0xffffff8000000000ull

// the guarded page (mapped at HI with GP; at its own address without)
__asm__(".section .text.guard, \"ax\"\n.balign 4096\n.global g_page\ng_page:\n"
        "g_btic: bti c\n mov x0, #1\n ret\n"
        "g_btij: bti j\n mov x0, #2\n ret\n"
        "g_none: nop\n mov x0, #3\n ret\n"
        "g_pacsp: paciasp\n autiasp\n mov x0, #4\n ret\n"
        "g_btijc: bti jc\n mov x0, #5\n ret\n"
        "g_tramp: bti c\n br x1\n"
        "g_tramp16: bti c\n mov x16, x1\n br x16\n"
        ".global g_btic, g_btij, g_none, g_pacsp, g_btijc, g_tramp, g_tramp16\n"
        ".text\n"
        // an unguarded BR
        ".global n_br\nn_br: br x1\n"
        // x0: where to put LR, signed LR, LR after AUTIASP
        ".global n_sign\nn_sign: str x30, [x0]\n paciasp\n str x30, [x0, #8]\n autiasp\n str x30, [x0, #16]\n ret\n"
        ".global n_retaa\nn_retaa: paciasp\n mov x0, #7\n retaa\n"
        ".global n_retab\nn_retab: pacibsp\n mov x0, #8\n retab\n"
        ".global n_ret9\nn_ret9: mov x0, #9\n ret\n"
        ".global n_braa\nn_braa: braa x0, x1\n"
        ".global n_blraa\nn_blraa: stp x29, x30, [sp, #-16]!\n blraa x0, x1\n ldp x29, x30, [sp], #16\n ret\n"
        ".global n_blraaz\nn_blraaz: stp x29, x30, [sp, #-16]!\n blraaz x0\n ldp x29, x30, [sp], #16\n ret\n"
        ".global n_1716\nn_1716: mov x17, x0\n mov x16, x1\n pacia1716\n mov x0, x17\n autia1716\n mov x1, x17\n"
        " stp x0, x1, [x2]\n ret\n");
extern char g_page[], g_btic[], g_btij[], g_none[], g_pacsp[], g_btijc[], g_tramp[], g_tramp16[];
uint64_t n_br(uint64_t, uint64_t target);
void n_sign(uint64_t* out);
uint64_t n_retaa(void), n_retab(void), n_ret9(void);
uint64_t n_braa(uint64_t target, uint64_t mod), n_blraa(uint64_t target, uint64_t mod), n_blraaz(uint64_t target);
void n_1716(uint64_t p, uint64_t m, uint64_t* out);
#define G(s) (HI + ((uint64_t)(s) - (uint64_t)g_page))
typedef uint64_t (*fn2)(uint64_t, uint64_t);
__attribute__((noinline)) static uint64_t call(uint64_t f, uint64_t a1) {  // a BLR, not a tail call's BR
    const uint64_t r = ((fn2)f)(0, a1);
    __asm__ volatile("" ::: "memory");
    return r;
}

#define PAC2(ins, p, m) ({ uint64_t _p = (p); __asm__ volatile(#ins " %0, %1" : "+r"(_p) : "r"((uint64_t)(m))); _p; })
#define PAC1(ins, p) ({ uint64_t _p = (p); __asm__ volatile(#ins " %0" : "+r"(_p)); _p; })
#define LOW39 ((1ull << 39) - 1)
#define EN_IA (1ull << 31)
#define EN_IB (1ull << 30)
#define EN_DA (1ull << 27)
#define EN_DB (1ull << 13)
#define BT1 (1ull << 36)

int main(int cpu) {
    (void)cpu;
    check("ID_AA64ISAR1_EL1 API, GPI", (SYSREG_READ(id_aa64isar1_el1) >> 8 & 15) == 1 &&
                                           (SYSREG_READ(id_aa64isar1_el1) >> 28 & 15) == 1);
    check("ID_AA64PFR1_EL1 BT", (SYSREG_READ(id_aa64pfr1_el1) & 15) == 1);

    // translation: RAM at its own address (TTBR0, 39 bits), the guarded
    // page at HI (TTBR1), TBI on in both halves
    uint64_t* l1lo = __pt;
    uint64_t* l1hi = __pt + 512;
    uint64_t* l2hi = __pt + 1024;
    uint64_t* l3hi = __pt + 1536;
    for (int i = 0; i < 2048; i++) __pt[i] = 0;
    l1lo[0] = 0x00000000ull | AF | 1;
    l1lo[1] = 0x40000000ull | AF | SH | NORMAL | 1;
    l1hi[0] = (uint64_t)l2hi | 3;
    l2hi[0] = (uint64_t)l3hi | 3;
    l3hi[0] = (uint64_t)g_page | AF | SH | NORMAL | GP | 3;
    const uint64_t tcr = 25ull | 1ull << 8 | 1ull << 10 | 3ull << 12 | 25ull << 16 | 1ull << 24 | 1ull << 26 |
                         3ull << 28 | 2ull << 30 | 2ull << 32 | 1ull << 37 | 1ull << 38;
    SYSREG_WRITE(mair_el1, 0xff00ull);
    SYSREG_WRITE(tcr_el1, tcr);
    SYSREG_WRITE(ttbr0_el1, (uint64_t)l1lo);
    SYSREG_WRITE(ttbr1_el1, (uint64_t)l1hi);
    __asm__ volatile("dsb sy; isb");
    SYSREG_WRITE(sctlr_el1, SYSREG_READ(sctlr_el1) | 1 | 1 << 2 | 1 << 12);
    __asm__ volatile("isb");

    const uint64_t p = (uint64_t)&data[3];
    // keys not enabled: nothing changes
    check("off: PACIA", PAC2(pacia, p, 5) == p);
    check("off: AUTIA", PAC2(autia, p | 1ull << 45, 5) == (p | 1ull << 45));
    SYSREG_WRITE(apiakeylo_el1, 0x0123456789abcdefull);
    SYSREG_WRITE(apiakeyhi_el1, 0xfedcba9876543210ull);
    SYSREG_WRITE(apibkeylo_el1, 0x1111222233334444ull);
    SYSREG_WRITE(apibkeyhi_el1, 0x5555666677778888ull);
    SYSREG_WRITE(apdakeylo_el1, 0x0f1e2d3c4b5a6978ull);
    SYSREG_WRITE(apdakeyhi_el1, 0x8796a5b4c3d2e1f0ull);
    SYSREG_WRITE(apdbkeylo_el1, 0x13579bdf02468aceull);
    SYSREG_WRITE(apdbkeyhi_el1, 0xeca86420fdb97531ull);
    SYSREG_WRITE(apgakeylo_el1, 0xa5a5a5a55a5a5a5aull);
    SYSREG_WRITE(apgakeyhi_el1, 0x3c3c3c3cc3c3c3c3ull);
    check("key read back", SYSREG_READ(apiakeyhi_el1) == 0xfedcba9876543210ull &&
                               SYSREG_READ(apgakeylo_el1) == 0xa5a5a5a55a5a5a5aull);
    SYSREG_WRITE(sctlr_el1, SYSREG_READ(sctlr_el1) | EN_IA | EN_IB | EN_DA | EN_DB);
    __asm__ volatile("isb");

    const uint64_t qa = PAC2(pacia, p, 5);
    check("PACIA adds a code", qa != p && (qa & LOW39) == (p & LOW39) && !(qa >> 55 & 1) && (qa >> 56) == 0);
    check("AUTIA", PAC2(autia, qa, 5) == p);
    check("AUTIA, wrong modifier", PAC2(autia, qa, 6) == (p | 1ull << 53));
    const uint64_t qb = PAC2(pacib, p, 5);
    check("PACIB differs", qb != qa && (qb & LOW39) == (p & LOW39));
    check("AUTIB", PAC2(autib, qb, 5) == p);
    check("AUTIB, wrong key's code", PAC2(autib, qa, 5) == (p | 1ull << 54));
    check("XPACI", PAC1(xpaci, qa) == p);
    const uint64_t da = PAC2(pacda, p, 0x77);
    check("PACDA, AUTDA", da != p && da != PAC2(pacia, p, 0x77) && PAC2(autda, da, 0x77) == p);
    check("PACDB, AUTDB", PAC2(autdb, PAC2(pacdb, p, 1), 1) == p && PAC2(autdb, PAC2(pacdb, p, 1), 2) != p);
    check("PACIZA, AUTIZA", PAC1(paciza, p) == PAC2(pacia, p, 0) && PAC1(autiza, PAC1(paciza, p)) == p);
    check("PACDZB, AUTDZB, XPACD", PAC1(autdzb, PAC1(pacdzb, p)) == p && PAC1(xpacd, PAC1(pacdzb, p)) == p);
    const uint64_t tagged = p | 0x5aull << 56;
    const uint64_t qt = PAC2(pacda, tagged, 3);
    check("the tag byte stays", (qt >> 56) == 0x5a && PAC2(autda, qt, 3) == tagged);
    const uint64_t up = HI + 0x123;
    const uint64_t qu = PAC2(pacia, up, 9);
    check("upper half: bit 55 kept", qu != up && (qu >> 55 & 1) && (qu & LOW39) == (up & LOW39) && PAC2(autia, qu, 9) == up);
    check("upper half: failure", PAC2(autia, qu, 8) == (up & ~(3ull << 53)) + (1ull << 53));
    // a pointer outside the address range: its code fails to check
    const uint64_t odd = p | 1ull << 45;
    check("non-canonical", PAC2(autia, PAC2(pacia, odd, 5), 5) != odd);
    uint64_t g1, g2, g3;
    __asm__ volatile("pacga %0, %1, %2" : "=r"(g1) : "r"(p), "r"(5ull));
    __asm__ volatile("pacga %0, %1, %2" : "=r"(g2) : "r"(p), "r"(6ull));
    __asm__ volatile("pacga %0, %1, %2" : "=r"(g3) : "r"(p), "r"(5ull));
    check("PACGA", g1 && !(uint32_t)g1 && !(uint32_t)g2 && g1 != g2 && g1 == g3);
    // TBID0: instruction addresses get the top byte too, data ones not
    SYSREG_WRITE(tcr_el1, tcr | 1ull << 51);
    __asm__ volatile("isb");
    const uint64_t qi = PAC2(pacia, p, 5);
    check("TBID0: code in the top byte", qi != qa && (qi & 0x00ffffffffffffffull) == (qa & 0x00ffffffffffffffull) &&
                                             PAC2(autia, qi, 5) == p && PAC2(pacda, p, 0x77) == da);
    check("TBID0: failure at bits 62:61", PAC2(autia, qi, 6) == (p | 1ull << 61));
    SYSREG_WRITE(tcr_el1, tcr);
    __asm__ volatile("isb");
    // the hints and the authenticating branches and loads
    uint64_t lr[3];
    n_sign(lr);
    check("PACIASP, AUTIASP", lr[1] != lr[0] && (lr[1] & LOW39) == (lr[0] & LOW39) && lr[2] == lr[0]);
    uint64_t r2[2];
    n_1716(p, 42, r2);
    check("PACIA1716, AUTIA1716", r2[0] == PAC2(pacia, p, 42) && r2[1] == p);
    check("RETAA", n_retaa() == 7);
    check("RETAB", n_retab() == 8);
    check("BRAA", n_braa(PAC2(pacia, (uint64_t)n_ret9, 11), 11) == 9);
    check("BLRAA", n_blraa(PAC2(pacia, (uint64_t)n_ret9, 12), 12) == 9);
    check("BLRAAZ", n_blraaz(PAC1(paciza, (uint64_t)n_ret9)) == 9);
    traps = 0;
    const uint64_t bad = PAC2(pacia, (uint64_t)n_ret9, 1);
    check("BLRAA, failed: faults", n_blraa(bad, 2) == 0xbad && traps == 1 && (esr >> 26) == 0x21 &&
                                       far == ((uint64_t)n_ret9 | 1ull << 53));
    data[4] = 0x77;
    const uint64_t dz = PAC1(pacdza, (uint64_t)&data[3]);
    uint64_t v, b = dz;
    __asm__ volatile("ldraa %0, [%1, #8]" : "=r"(v) : "r"(b));
    check("LDRAA", v == 0x77);
    __asm__ volatile("ldraa %0, [%1, #8]!" : "=r"(v), "+r"(b));
    check("LDRAA, writeback", v == 0x77 && b == (uint64_t)&data[4]);
    const uint64_t db = PAC1(pacdzb, (uint64_t)&data[5]);
    data[4] = 0x99;
    __asm__ volatile("ldrab %0, [%1, #-8]" : "=r"(v) : "r"(db));
    check("LDRAB, negative offset", v == 0x99);
    // keys off one at a time
    SYSREG_WRITE(sctlr_el1, SYSREG_READ(sctlr_el1) & ~EN_IA);
    __asm__ volatile("isb");
    check("EnIA off", PAC2(pacia, p, 5) == p && PAC2(pacib, p, 5) == qb);
    SYSREG_WRITE(sctlr_el1, SYSREG_READ(sctlr_el1) | EN_IA);
    __asm__ volatile("isb");

    // BTI: the same code, guarded at HI and not at its own address
    traps = 0;
    check("BLR to BTI c", call(G(g_btic), 0) == 1 && traps == 0);
    check("BLR to BTI jc", call(G(g_btijc), 0) == 5 && traps == 0);
    check("BLR to PACIASP", call(G(g_pacsp), 0) == 4 && traps == 0);
    check("BLR to BTI j: exception", call(G(g_btij), 0) == 0xdead && traps == 1 && (esr >> 26) == 0x0d &&
                                         (esr & 3) == 2 && (spsr_seen >> 10 & 3) == 2);
    check("BLR to no landing pad", call(G(g_none), 0) == 0xdead && traps == 2);
    check("BLR, not guarded", call((uint64_t)g_none, 0) == 3 && call((uint64_t)g_btij, 0) == 2 && traps == 2);
    check("guarded BR to BTI j", call(G(g_tramp), G(g_btij)) == 2 && traps == 2);
    check("guarded BR to BTI c: exception", call(G(g_tramp), G(g_btic)) == 0xdead && traps == 3 && (esr & 3) == 3 &&
                                                (spsr_seen >> 10 & 3) == 3);
    check("guarded BR x16 to BTI c", call(G(g_tramp16), G(g_btic)) == 1 && traps == 3);
    check("guarded BR x16 to BTI j", call(G(g_tramp16), G(g_btij)) == 2 && traps == 3);
    check("unguarded BR to BTI c", n_br(0, G(g_btic)) == 1 && traps == 3);
    check("unguarded BR to nothing: exception", n_br(0, G(g_none)) == 0xdead && traps == 4 && (esr & 3) == 1);
    check("guarded BR to PACIASP, BT1 0", call(G(g_tramp), G(g_pacsp)) == 4 && traps == 4);
    SYSREG_WRITE(sctlr_el1, SYSREG_READ(sctlr_el1) | BT1);
    __asm__ volatile("isb");
    check("guarded BR to PACIASP, BT1 1: exception", call(G(g_tramp), G(g_pacsp)) == 0xdead && traps == 5);
    check("BLR to PACIASP, BT1 1", call(G(g_pacsp), 0) == 4 && traps == 5);
    SYSREG_WRITE(sctlr_el1, SYSREG_READ(sctlr_el1) & ~BT1);
    __asm__ volatile("isb");
    if (!fails) puts_("pac: all passed\n");
    return fails;
}
