// fa64bare.c - fa64.sh's program for mvplat: the same, with SMCR_EL1.FA64
// as -DFA64 says: I for an SME exception (EC 0x1d), U for an undefined
// instruction, S for anything else.
#include "rt.h"
extern void body(void);
static char out[1 << 16]; static unsigned pos;
static void hex(uint64_t v) { for (int i = 28; i >= 0; i -= 4) out[pos++] = "0123456789abcdef"[(v >> i) & 15]; }
uint64_t scratch[1024] __attribute__((aligned(4096)));
void trap(int kind, struct frame* f) {
    const uint64_t esr = SYSREG_READ(esr_el1), ec = esr >> 26;
    out[pos++] = ec == 0x1d ? 'I' : ec == 0 ? 'U' : 'S'; out[pos++] = ' ';
    hex(f->elr - (uint64_t)body); out[pos++] = '\n';
    f->elr += 4; (void)kind;
}
void secondary(int cpu) { (void)cpu; }
void exit(int code) { exit_(code); }
int main(int cpu) {
    (void)cpu;
    SYSREG_WRITE(cpacr_el1, 3u << 24 | 3u << 20 | 3u << 16); __asm__ volatile("isb");
    SYSREG_WRITE(s3_0_c1_c2_6, FA64); __asm__ volatile("isb");
    body();
    for (unsigned i = 0; i < pos; i++) { char s[2] = {out[i], 0}; puts_(s); }
    return 0;
}
