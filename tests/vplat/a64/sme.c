// sme.c - the Scalable Matrix Extension (FEAT_SME) at a streaming vector
// length of 128 bits: the ID fields; the CPACR_EL1.SMEN trap (EC 0x1d,
// SMTC 0); SMSTART / SMSTOP and SVCR (entering streaming mode zeroes the
// vector registers and sets FPSR to 0x0800009f, enabling ZA zeroes it);
// SVE in streaming mode with CPACR_EL1.ZEN 0; the streaming (SMTC 2), ZA
// (SMTC 3) and illegal-instruction (SMTC 1, SMCR_EL1.FA64 0) traps; RDSVL; TPIDR2_EL0; and results where the reference used
// by the random tests (QEMU 8.2) is not right: 8-bit integer outer products
// into 32-bit tiles, 16-bit unsigned products of 2^31 or more, inactive
// elements of a vertical tile slice load (zeroed), and no FPSR flags and
// default NaNs from FMOPA.
#include "rt.h"
void secondary(int cpu) { (void)cpu; }
void exit(int code) { exit_(code); }
static volatile uint64_t esr;
static volatile int traps;
void trap(int kind, struct frame* f) {
    (void)kind;
    esr = SYSREG_READ(esr_el1);
    traps++;
    if ((esr >> 26) == 0x1d) { f->elr += 4; return; }  // SME: skip the instruction
    puts_("unexpected trap\n");
    putx(esr);
    exit_(9);
}
#define SME ".arch_extension sme\n .arch_extension sme-i16i64\n .arch_extension sme-f64f64\n"
static unsigned smtc(void) { return (unsigned)(esr & 7); }
static int smeTrap(unsigned code) { return traps == 1 && (esr >> 26) == 0x1d && smtc() == code; }

static uint8_t rows[16][16] __attribute__((aligned(16)));
// the ZA array to rows[] (needs PSTATE.ZA only)
static void saveZa(void) {
    for (int r = 0; r < 16; r++)
        __asm__ volatile(SME "mov w12, %w0\n str za[w12, 0], [%1]" :: "r"(r), "r"(rows[r]) : "memory", "x12");
}
static void loadZa(void) {
    for (int r = 0; r < 16; r++)
        __asm__ volatile(SME "mov w12, %w0\n ldr za[w12, 0], [%1]" :: "r"(r), "r"(rows[r]) : "memory", "x12");
}
static uint32_t za32(int tile, int row, int col) { uint32_t v; __builtin_memcpy(&v, rows[row * 4 + tile] + 4 * col, 4); return v; }
static uint64_t za64(int tile, int row, int col) { uint64_t v; __builtin_memcpy(&v, rows[row * 8 + tile] + 8 * col, 8); return v; }

static int8_t n8[16], m8[16];
static uint16_t n16[8], m16[8];
static float f32n[4], f32m[4];

int main(int cpu) {
    (void)cpu;
    check("ID_AA64PFR1_EL1 SME (2: SME2)", (SYSREG_READ(id_aa64pfr1_el1) >> 24 & 15) == 2);
    const uint64_t smfr = SYSREG_READ(s3_0_c0_c4_5);
    check("ID_AA64SMFR0_EL1: FA64 I16I64 F64F64 I8I32 F16F32 B16F32 F32F32",
          (smfr >> 63) && (smfr >> 52 & 15) == 15 && (smfr >> 48 & 1) && (smfr >> 36 & 15) == 15 && (smfr >> 32 & 13) == 13);

    // CPACR_EL1.SMEN 0: SMSTART traps, SMTC 0
    traps = 0;
    __asm__ volatile(SME "smstart");
    check("SMEN 0: SMSTART traps (EC 0x1d, SMTC 0)", smeTrap(0));
    // SMEN and FPEN on, ZEN off: SVE works in streaming mode only
    SYSREG_WRITE(cpacr_el1, 3ull << 24 | 3ull << 20);
    SYSREG_WRITE(s3_0_c1_c2_6, 1ull << 31);  // SMCR_EL1.FA64: the compiled C code may use Advanced SIMD
    __asm__ volatile("isb");
    traps = 0;
    uint64_t svl = 0;
    __asm__ volatile(SME "rdsvl %0, #1" : "=r"(svl));
    check("RDSVL outside streaming mode: 16 bytes", svl == 16 && traps == 0);
    __asm__ volatile("fmov d0, #1.0\n msr fpsr, %0" :: "r"(0x8000000ull) : "v0");
    __asm__ volatile(SME "smstart sm");
    uint64_t d0, fpsr, cnt;
    __asm__ volatile("fmov %0, d0\n mrs %1, fpsr" : "=r"(d0), "=r"(fpsr));
    check("SMSTART SM: SVCR 1, Z registers zero, FPSR 0x0800009f", SYSREG_READ(s3_3_c4_c2_2) == 1 && d0 == 0 && fpsr == 0x0800009f);
    __asm__ volatile(SME "ptrue p0.s\n cntp %0, p0, p0.s" : "=r"(cnt));
    check("SVE in streaming mode with ZEN 0", cnt == 4 && traps == 0);
    __asm__ volatile(SME "mova z0.s, p0/m, za0h.s[w12, 0]" ::: "v0");
    check("MOVA with PSTATE.ZA 0: SMTC 3", smeTrap(3));
    // without FA64: Advanced SIMD vector instructions, FFR and gathers are refused (SMTC 1)
    SYSREG_WRITE(s3_0_c1_c2_6, 0);
    __asm__ volatile("isb");
    traps = 0;
    __asm__ volatile("add v0.4s, v1.4s, v2.4s" ::: "v0");
    const int t1 = smeTrap(1);
    __asm__ volatile(SME "fadd s0, s1, s2\n ldr q3, [%0]\n fmov w1, s1" :: "r"(rows) : "v0", "v3", "x1");
    const int t2 = traps == 1;
    __asm__ volatile(SME ".arch_extension sve\n setffr" ::: "memory");
    const int t3 = traps == 2 && smtc() == 1;
    SYSREG_WRITE(s3_0_c1_c2_6, 1ull << 31);
    __asm__ volatile("isb");
    __asm__ volatile("add v0.4s, v1.4s, v2.4s" ::: "v0");
    check("FA64 0: ADD (vector) and SETFFR refused, scalar FP and LDR allowed; FA64 1: all", t1 && t2 && t3 && traps == 2);
    traps = 0;

    __asm__ volatile(SME "smstop sm\n smstart za");
    check("SMSTOP SM, SMSTART ZA: SVCR 2", SYSREG_READ(s3_3_c4_c2_2) == 2);
    traps = 0;
    for (int r = 0; r < 16; r++)
        for (int k = 0; k < 16; k++) rows[r][k] = (uint8_t)(r * 16 + k + 1);
    loadZa();
    for (int r = 0; r < 16; r++)
        for (int k = 0; k < 16; k++) rows[r][k] = 0;
    saveZa();
    check("LDR / STR ZA outside streaming mode", traps == 0 && rows[3][5] == 3 * 16 + 6 && rows[15][15] == 0);
    __asm__ volatile(SME "mova z1.s, p0/m, za0h.s[w12, 0]" ::: "v1");
    check("MOVA outside streaming mode: SMTC 2", smeTrap(2));
    traps = 0;
    __asm__ volatile(SME "revd z1.q, p0/m, z2.q" ::: "v1");
    check("REVD outside streaming mode: SMTC 2", smeTrap(2));
    __asm__ volatile(SME "smstop za\n smstart za");
    saveZa();
    check("ZA enabled again: zero", rows[3][5] == 0 && rows[0][0] == 0);
    SYSREG_WRITE(s3_3_c4_c2_2, 3);
    check("MSR SVCR", SYSREG_READ(s3_3_c4_c2_2) == 3);
    SYSREG_WRITE(s3_3_c13_c0_5, 0x1234);
    check("TPIDR2_EL0", SYSREG_READ(s3_3_c13_c0_5) == 0x1234);

    // SMOPA / SUMOPA into 32-bit tiles: sums of four 8-bit products
    for (int k = 0; k < 16; k++) { n8[k] = (int8_t)(k * 37 - 100); m8[k] = (int8_t)(120 - k * 29); }
    __asm__ volatile(SME "zero {za}\n ptrue p0.b\n ptrue p1.b, vl8\n ldr z0, [%0]\n ldr z1, [%1]\n"
                     " smopa za1.s, p0/m, p1/m, z0.b, z1.b\n sumopa za2.s, p0/m, p0/m, z0.b, z1.b\n umops za3.s, p1/m, p0/m, z0.b, z1.b"
                     :: "r"(n8), "r"(m8) : "v0", "v1", "p0", "p1", "memory");
    saveZa();
    int ok = 1;
    for (int r = 0; r < 4; r++)
        for (int col = 0; col < 4; col++) {
            int32_t s1 = 0, s2 = 0;
            uint32_t s3 = 0;
            for (int k = 0; k < 4; k++) {
                const int a = 4 * r + k, b = 4 * col + k;
                if (b < 8) s1 += n8[a] * m8[b];
                s2 += n8[a] * (uint8_t)m8[b];
                if (a < 8) s3 -= (uint32_t)(uint8_t)n8[a] * (uint8_t)m8[b];
            }
            ok &= za32(1, r, col) == (uint32_t)s1 && za32(2, r, col) == (uint32_t)s2 && za32(3, r, col) == s3;
        }
    check("SMOPA, SUMOPA, UMOPS (8-bit into 32-bit)", ok);

    // UMOPA into 64-bit tiles with products of 2^31 or more
    for (int k = 0; k < 8; k++) { n16[k] = (uint16_t)(0xffff - k * 3); m16[k] = (uint16_t)(0xfff0 - k * 7); }
    __asm__ volatile(SME "zero {za}\n ptrue p0.h\n ldr z0, [%0]\n ldr z1, [%1]\n umopa za5.d, p0/m, p0/m, z0.h, z1.h"
                     :: "r"(n16), "r"(m16) : "v0", "v1", "p0", "memory");
    saveZa();
    ok = 1;
    for (int r = 0; r < 2; r++)
        for (int col = 0; col < 2; col++) {
            uint64_t s = 0;
            for (int k = 0; k < 4; k++) s += (uint64_t)n16[4 * r + k] * m16[4 * col + k];
            ok &= za64(5, r, col) == s;
        }
    check("UMOPA (16-bit into 64-bit)", ok);

    // LD1W into a vertical slice: inactive elements become zero
    static uint32_t src[4] = {11, 22, 33, 44};
    for (int r = 0; r < 16; r++)
        for (int k = 0; k < 16; k++) rows[r][k] = 0xee;
    loadZa();
    __asm__ volatile(SME "mov w13, #2\n ptrue p2.s, vl1\n ld1w {za1v.s[w13, 1]}, p2/z, [%0]" :: "r"(src) : "x13", "p2", "memory");
    saveZa();
    check("LD1W vertical slice: inactive elements zero",
          za32(1, 0, 3) == 11 && za32(1, 1, 3) == 0 && za32(1, 2, 3) == 0 && za32(1, 3, 3) == 0 && za32(1, 1, 2) == 0xeeeeeeee);

    // FMOPA: no FPSR flags, default NaN with FPCR.DN 0
    f32n[0] = 1.0f / 3, f32n[1] = __builtin_nanf("0x123"), f32n[2] = 1e30f, f32n[3] = 2;
    f32m[0] = 3, f32m[1] = 1e30f, f32m[2] = 1, f32m[3] = 1;
    __asm__ volatile("msr fpcr, xzr\n msr fpsr, xzr");
    __asm__ volatile(SME "zero {za}\n ptrue p0.s\n ldr z0, [%0]\n ldr z1, [%1]\n fmopa za0.s, p0/m, p0/m, z0.s, z1.s"
                     :: "r"(f32n), "r"(f32m) : "v0", "v1", "p0", "memory");
    __asm__ volatile("mrs %0, fpsr" : "=r"(fpsr));
    saveZa();
    check("FMOPA: no FPSR flags (inexact, overflow)", fpsr == 0 && za32(0, 2, 1) == 0x7f800000u);
    check("FMOPA: default NaN", za32(0, 1, 0) == 0x7fc00000u && za32(0, 0, 0) == 0x3f800000u);

    __asm__ volatile(SME "smstop");
    check("SMSTOP: SVCR 0", SYSREG_READ(s3_3_c4_c2_2) == 0);
    if (!fails) puts_("sme: all passed\n");
    return fails;
}
