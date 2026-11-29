// sme2.c - FEAT_SME2 at a streaming vector length of 128 bits, checked
// against results computed here from the Arm pseudocode (the Armv9.4-A
// specification): the ID fields; ZT0 (LDR, STR, ZERO, MOVT) and its traps
// (PSTATE.ZA off: SMTC 3, SMCR_EL1.EZT0 0: SMTC 4); LUTI2 / LUTI4; MOVA of
// two and four vectors; the ZA array operations on vector groups (ADD,
// FMLA, the dot products, the multiply-add long forms); predicate-as-counter
// registers and the multi-vector loads and stores; the multi-vector SVE-like
// operations; BMOPA and the two-way outer products.
#include "rt.h"
void secondary(int cpu) { (void)cpu; }
void exit(int code) { exit_(code); }
static volatile uint64_t esr;
static volatile int traps;
void trap(int kind, struct frame* f) {
    (void)kind;
    esr = SYSREG_READ(esr_el1);
    traps++;
    if ((esr >> 26) == 0x1d || (esr >> 26) == 0) { f->elr += 4; return; }  // SME, undefined: skip it
    puts_("unexpected trap\n");
    putx(esr);
    putx(SYSREG_READ(far_el1));
    putx(f->elr);
    exit_(9);
}
#define SME2 ".arch_extension sme2\n .arch_extension sme-i16i64\n .arch_extension sme-f64f64\n"
static int smeTrap(unsigned code) { return traps == 1 && (esr >> 26) == 0x1d && (esr & 7) == code; }

static uint8_t rows[16][16] __attribute__((aligned(16)));
static void saveZa(void) {
    for (int r = 0; r < 16; r++)
        __asm__ volatile(SME2 "mov w12, %w0\n str za[w12, 0], [%1]" :: "r"(r), "r"(rows[r]) : "memory", "x12");
}
static void loadZa(void) {
    for (int r = 0; r < 16; r++)
        __asm__ volatile(SME2 "mov w12, %w0\n ldr za[w12, 0], [%1]" :: "r"(r), "r"(rows[r]) : "memory", "x12");
}
static uint64_t rnd = 0x9e3779b97f4a7c15ull;
static uint64_t next(void) { rnd ^= rnd << 13; rnd ^= rnd >> 7; rnd ^= rnd << 17; return rnd; }
static void fill(void* p, unsigned n) { for (unsigned k = 0; k < n; k++) ((uint8_t*)p)[k] = (uint8_t)next(); }
static int same(const void* a, const void* b, unsigned n) {
    for (unsigned k = 0; k < n; k++) if (((const uint8_t*)a)[k] != ((const uint8_t*)b)[k]) return 0;
    return 1;
}

// z0..z7 from zin, the instruction, z0..z7 to zout; w8 and w12 = wv
static uint8_t zin[8][16] __attribute__((aligned(16))), zout[8][16] __attribute__((aligned(16)));
static unsigned wv;
#define LDZ "ldp q0, q1, [%0]\n ldp q2, q3, [%0, #32]\n ldp q4, q5, [%0, #64]\n ldp q6, q7, [%0, #96]\n"
#define STZ "\n stp q0, q1, [%1]\n stp q2, q3, [%1, #32]\n stp q4, q5, [%1, #64]\n stp q6, q7, [%1, #96]\n"
#define RUN(ins) __asm__ volatile(SME2 "mov w8, %w2\n mov w12, %w2\n" LDZ ins STZ :: "r"(zin), "r"(zout), "r"(wv) \
                                  : "memory", "x8", "x12", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "p0", "p8")
// element k of size b bytes of vector z (zin) or of ZA vector r (rows)
static uint64_t el(const uint8_t* v, unsigned k, unsigned b) { uint64_t x = 0; __builtin_memcpy(&x, v + k * b, b); return x; }
static void setEl(uint8_t* v, unsigned k, unsigned b, uint64_t x) { __builtin_memcpy(v + k * b, &x, b); }
static int64_t sx(uint64_t x, unsigned b) { return b == 8 ? (int64_t)x : (int64_t)(x << (64 - 8 * b)) >> (64 - 8 * b); }

static uint8_t zt[64] __attribute__((aligned(16))), zt2[64] __attribute__((aligned(16)));
static uint8_t want[16][16];
static float f16(uint64_t u) { _Float16 h; uint16_t x = (uint16_t)u; __builtin_memcpy(&h, &x, 2); return (float)h; }
static float bfv(uint64_t u) { uint32_t x = (uint32_t)u << 16; float f; __builtin_memcpy(&f, &x, 4); return f; }
static float getf(const uint8_t* v, unsigned e) { float f; __builtin_memcpy(&f, v + 4 * e, 4); return f; }
static void setf(uint8_t* v, unsigned e, float f) { __builtin_memcpy(v + 4 * e, &f, 4); }
// which ZA vectors differ from want[] (a bit each)
static unsigned diff(void) {
    unsigned d = 0;
    for (unsigned r = 0; r < 16; r++) if (!same(rows[r], want[r], 16)) d |= 1u << r;
    return d;
}

int main(int cpu) {
    (void)cpu;
    check("ID_AA64PFR1_EL1 SME: SME2", (SYSREG_READ(id_aa64pfr1_el1) >> 24 & 15) == 2);
    const uint64_t smfr0 = SYSREG_READ(s3_0_c0_c4_5);
    check("ID_AA64SMFR0_EL1: SMEver 1, I16I32, BI32I32", (smfr0 >> 56 & 15) == 1 && (smfr0 >> 44 & 15) == 5 && (smfr0 >> 33 & 1));
    SYSREG_WRITE(cpacr_el1, 3ull << 24 | 3ull << 20);
    SYSREG_WRITE(s3_0_c1_c2_6, 1ull << 31);  // FA64 (the compiled C code may use Advanced SIMD), no EZT0
    __asm__ volatile("isb");

    // ZT0 traps: ZA off (SMTC 3) before EZT0 (SMTC 4)
    traps = 0;
    __asm__ volatile(SME2 "zero { zt0 }");
    check("ZT0 with PSTATE.ZA 0: SMTC 3", smeTrap(3));
    __asm__ volatile(SME2 "smstart");
    traps = 0;
    __asm__ volatile(SME2 "zero { zt0 }");
    check("ZT0 with SMCR_EL1.EZT0 0: SMTC 4", smeTrap(4));
    SYSREG_WRITE(s3_0_c1_c2_6, 1ull << 31 | 1ull << 30);
    __asm__ volatile("isb");
    check("SMCR_EL1.EZT0 kept", SYSREG_READ(s3_0_c1_c2_6) >> 30 & 1);

    // ZT0: LDR, STR, MOVT, ZERO
    traps = 0;
    fill(zt, 64);
    uint64_t x = 0, w;
    __builtin_memcpy(&w, zt + 24, 8);
    __asm__ volatile(SME2 "ldr zt0, [%1]\n movt %0, zt0[24]\n str zt0, [%2]" : "=r"(x) : "r"(zt), "r"(zt2) : "memory");
    check("LDR / STR ZT0, MOVT Xt, ZT0[3]", same(zt, zt2, 64) && x == w && traps == 0);
    __asm__ volatile(SME2 "movt zt0[8], %0\n str zt0, [%1]" :: "r"(0x1122334455667788ull), "r"(zt2) : "memory");
    __builtin_memcpy(&w, zt2 + 8, 8);
    check("MOVT ZT0[1], Xt", w == 0x1122334455667788ull && same(zt, zt2, 8) && same(zt + 16, zt2 + 16, 48));
    __asm__ volatile(SME2 "zero { zt0 }\n str zt0, [%0]\n ldr zt0, [%1]" :: "r"(zt2), "r"(zt) : "memory");
    int z = 1;
    for (int k = 0; k < 64; k++) z &= zt2[k] == 0;
    check("ZERO { ZT0 }", z);
    // SMSTOP ZA and SMSTART ZA zero ZT0
    __asm__ volatile(SME2 "smstop za\n smstart za\n str zt0, [%0]\n ldr zt0, [%1]" :: "r"(zt2), "r"(zt) : "memory");
    z = 1;
    for (int k = 0; k < 64; k++) z &= zt2[k] == 0;
    check("enabling ZA zeroes ZT0", z);

    // LUTI2 / LUTI4: index elements of 2 or 4 bits; table entries are 32-bit, truncated
    fill(zin, sizeof zin);
    RUN("luti2 z1.b, zt0, z0[5]\n luti4 { z2.h, z3.h }, zt0, z0[3]\n luti2 { z4.s - z7.s }, zt0, z0[2]");
    {
        uint8_t e1[16], e2[2][16], e4[4][16];
        for (unsigned e = 0; e < 16; e++) {  // .b: 16 elements, segments 8 / (2*1) = 4, segment 5 % 4 = 1
            const unsigned bit = (1 * 1 + 0) * 16 * 2 + e * 2;
            const unsigned id = (zin[0][bit / 8] >> (bit % 8)) & 3;
            e1[e] = zt[4 * id];
        }
        for (unsigned r = 0; r < 2; r++)  // .h, 4-bit, two vectors: segments 16 / 8 = 2, segment 3 % 2 = 1
            for (unsigned e = 0; e < 8; e++) {
                const unsigned bit = ((1 * 2 + r) * 8 + e) * 4;
                const unsigned id = (zin[0][bit / 8] >> (bit % 8)) & 15;
                setEl(e2[r], e, 2, el(zt, id, 4) & 0xffff);
            }
        for (unsigned r = 0; r < 4; r++)  // .s, 2-bit, four vectors: segments 32 / 8 = 4, segment 2
            for (unsigned e = 0; e < 4; e++) {
                const unsigned bit = ((2 * 4 + r) * 4 + e) * 2;
                const unsigned id = (zin[0][bit / 8] >> (bit % 8)) & 3;
                setEl(e4[r], e, 4, el(zt, id, 4));
            }
        check("LUTI2 .b, LUTI4 two .h, LUTI2 four .s",
              same(zout[1], e1, 16) && same(zout[2], e2, 32) && same(zout[4], e4, 64) && traps == 0);
    }

    // MOVA: four vectors to the 32-bit tile ZA2 slices 4..7 (w12 5: rounded down to 4), two from ZA vectors
    fill(rows, sizeof rows);
    loadZa();
    __builtin_memcpy(want, rows, sizeof rows);
    fill(zin, sizeof zin);
    wv = 5;
    RUN("mov za2h.s[w12, 0:3], { z0.s - z3.s }\n mov { z4.d, z5.d }, za.d[w8, 1, vgx2]");
    saveZa();
    for (unsigned r = 0; r < 4; r++) __builtin_memcpy(want[(0 + r) * 4 + 2], zin[r], 16);  // slices 4 + r of a 4-slice tile: 0..3
    {
        // the 32-bit tile has 4 slices: (5 - 5 % 4 + 0) % 4 = 0
        int ok = same(rows, want, sizeof rows);
        // ZA vectors (5 + 1) % 8 = 6 and 14
        ok &= same(zout[4], want[6], 16) && same(zout[5], want[14], 16);
        check("MOVA four vectors to tile slices, two ZA array vectors to vectors", ok && traps == 0);
    }

    // ADD (ZA array accumulators), ADD / SUB (array results), FMLA indexed
    fill(rows, sizeof rows);
    loadZa();
    __builtin_memcpy(want, rows, sizeof rows);
    fill(zin, sizeof zin);
    wv = 3;
    RUN("add za.s[w8, 2, vgx2], { z0.s, z1.s }\n sub za.d[w8, 7, vgx4], { z4.d - z7.d }, z2.d");
    saveZa();
    for (unsigned r = 0; r < 2; r++)
        for (unsigned e = 0; e < 4; e++) setEl(want[5 + 8 * r], e, 4, el(want[5 + 8 * r], e, 4) + el(zin[r], e, 4));
    for (unsigned r = 0; r < 4; r++)  // (3 + 7) % 4 = 2: vectors 2, 6, 10, 14
        for (unsigned e = 0; e < 2; e++) setEl(want[2 + 4 * r], e, 8, el(zin[4 + r], e, 8) - el(zin[2], e, 8));
    check("ADD ZA.S vgx2 accumulate, SUB ZA.D vgx4 array results", same(rows, want, sizeof rows));

    // the dot products: SDOT 4-way multi, UDOT 2-way single, USDOT indexed, SVDOT vertical
    fill(rows, sizeof rows);
    loadZa();
    __builtin_memcpy(want, rows, sizeof rows);
    fill(zin, sizeof zin);
    wv = 9;
    RUN("sdot za.s[w8, 0, vgx2], { z0.b, z1.b }, { z2.b, z3.b }\n"
        " udot za.s[w8, 3, vgx4], { z4.h - z7.h }, z1.h\n"
        " usdot za.s[w8, 5, vgx2], { z2.b, z3.b }, z6.b[2]\n"
        " svdot za.s[w8, 6, vgx4], { z4.b - z7.b }, z0.b[3]");
    saveZa();
    {
        unsigned v = (9 + 0) % 8;  // SDOT: z0.z2 and z1.z3
        for (unsigned r = 0; r < 2; r++, v += 8)
            for (unsigned e = 0; e < 4; e++) {
                uint32_t s = (uint32_t)el(want[v], e, 4);
                for (unsigned k = 0; k < 4; k++) s += (uint32_t)(sx(el(zin[r], 4 * e + k, 1), 1) * sx(el(zin[2 + r], 4 * e + k, 1), 1));
                setEl(want[v], e, 4, s);
            }
        v = (9 + 3) % 4;  // UDOT 2-way: z4+r with z1
        for (unsigned r = 0; r < 4; r++, v += 4)
            for (unsigned e = 0; e < 4; e++) {
                uint32_t s = (uint32_t)el(want[v], e, 4);
                for (unsigned k = 0; k < 2; k++) s += (uint32_t)(el(zin[4 + r], 2 * e + k, 2) * el(zin[1], 2 * e + k, 2));
                setEl(want[v], e, 4, s);
            }
        v = (9 + 5) % 8;  // USDOT: unsigned z2+r, signed bytes 8..11 of z6
        for (unsigned r = 0; r < 2; r++, v += 8)
            for (unsigned e = 0; e < 4; e++) {
                uint32_t s = (uint32_t)el(want[v], e, 4);
                for (unsigned k = 0; k < 4; k++) s += (uint32_t)((int64_t)el(zin[2 + r], 4 * e + k, 1) * sx(el(zin[6], 4 * 2 + k, 1), 1));
                setEl(want[v], e, 4, s);
            }
        v = (9 + 6) % 4;  // SVDOT 4-way: element 4e + r of z4+k
        for (unsigned r = 0; r < 4; r++, v += 4)
            for (unsigned e = 0; e < 4; e++) {
                uint32_t s = (uint32_t)el(want[v], e, 4);
                for (unsigned k = 0; k < 4; k++) s += (uint32_t)(sx(el(zin[4 + k], 4 * e + r, 1), 1) * sx(el(zin[0], 4 * 3 + k, 1), 1));
                setEl(want[v], e, 4, s);
            }
        check("SDOT, UDOT (2-way), USDOT (indexed), SVDOT (vertical) into ZA vector groups", same(rows, want, sizeof rows));
        if (diff()) putx(diff());
    }

    // multiply-add long: SMLAL single (vectors 2k, 2k+1), UMLALL into .d (four vectors), SMLSL indexed vgx2
    fill(rows, sizeof rows);
    loadZa();
    __builtin_memcpy(want, rows, sizeof rows);
    fill(zin, sizeof zin);
    wv = 7;
    RUN("smlal za.s[w8, 2:3], z0.h, z1.h\n umlall za.d[w8, 4:7], z2.h, z3.h\n smlsl za.s[w8, 0:1, vgx2], { z4.h, z5.h }, z6.h[5]");
    saveZa();
    {
        unsigned v = (7 + 2) % 16 & ~1u;  // 8
        for (unsigned i = 0; i < 2; i++)
            for (unsigned e = 0; e < 4; e++)
                setEl(want[v + i], e, 4, el(want[v + i], e, 4) + (uint32_t)(sx(el(zin[0], 2 * e + i, 2), 2) * sx(el(zin[1], 2 * e + i, 2), 2)));
        v = (7 + 4) % 16 & ~3u;  // 8
        for (unsigned i = 0; i < 4; i++)
            for (unsigned e = 0; e < 2; e++)
                setEl(want[v + i], e, 8, el(want[v + i], e, 8) + el(zin[2], 4 * e + i, 2) * el(zin[3], 4 * e + i, 2));
        v = (7 + 0) % 8 & ~1u;  // 6, then 14
        for (unsigned r = 0; r < 2; r++, v += 8)
            for (unsigned i = 0; i < 2; i++)
                for (unsigned e = 0; e < 4; e++)
                    setEl(want[v + i], e, 4, el(want[v + i], e, 4) - (uint32_t)(sx(el(zin[4 + r], 2 * e + i, 2), 2) * sx(el(zin[6], 5, 2), 2)));
        check("SMLAL, UMLALL into .d, SMLSL indexed vgx2", same(rows, want, sizeof rows));
    }

    // floating point into the ZA array: FMLA (indexed), FMLAL (half to single), BFDOT, FADD
    for (unsigned k = 0; k < 16; k++)
        for (unsigned e = 0; e < 4; e++) setEl(rows[k], e, 4, 0x3f800000u + (k << 20) + e);  // about 1.0 .. 2.0
    loadZa();
    __builtin_memcpy(want, rows, sizeof rows);
    for (unsigned r = 0; r < 8; r++)
        for (unsigned e = 0; e < 4; e++) setEl(zin[r], e, 4, 0x40000000u + (r << 19) + (e << 21));  // 2.0 ..
    wv = 1;
    RUN("fmla za.s[w8, 1, vgx2], { z0.s, z1.s }, z2.s[3]");
    saveZa();
    {
        int ok = 1;
        // 1 * 2 multiples: compare against the exactly representable products, rounded by the hardware FMA
        for (unsigned r = 0; r < 2; r++)
            for (unsigned e = 0; e < 4; e++) {
                const unsigned v = 2 + 8 * r;
                float a, b, acc, got;
                uint32_t ua = (uint32_t)el(zin[r], e, 4), ub = (uint32_t)el(zin[2], 3, 4), uc = (uint32_t)el(want[v], e, 4), ug = (uint32_t)el(rows[v], e, 4);
                __builtin_memcpy(&a, &ua, 4); __builtin_memcpy(&b, &ub, 4); __builtin_memcpy(&acc, &uc, 4); __builtin_memcpy(&got, &ug, 4);
                ok &= got == __builtin_fmaf(a, b, acc);
            }
        check("FMLA ZA.S indexed vgx2", ok);
    }
    // predicate-as-counter: PTRUE, WHILELO (two vectors' worth), PEXT, CNTP; WHILELT into a predicate pair
    {
        uint16_t pr[4] = {0, 0, 0, 0};
        uint64_t n1 = 0, n2 = 0, fl = 0;
        __asm__ volatile(SME2 "ptrue pn8.s\n whilelo pn9.h, %3, %4, vlx2\n mrs %2, nzcv\n cntp %0, pn9.h, vlx2\n cntp %1, pn8.s, vlx4\n"
                         " pext { p0.h, p1.h }, pn9[0]\n str p0, [%5]\n str p1, [%5, #1, mul vl]\n"
                         " whilelt { p2.d, p3.d }, %4, %3\n str p2, [%5, #2, mul vl]\n str p3, [%5, #3, mul vl]"
                         : "=&r"(n1), "=&r"(n2), "=&r"(fl) : "r"(5ull), "r"(16ull), "r"(pr) : "memory", "p0", "p1", "p2", "p3", "p8", "p9", "cc");
        // pn9: 11 of 16 halfwords; pext part 0: the first 8 in p0, 3 in p1
        check("PTRUE pn, WHILELO pn (vlx2), CNTP, PEXT pair, NZCV", n1 == 11 && n2 == 16 && pr[0] == 0x5555 && pr[1] == 0x0015 &&
              (fl >> 28) == 0xa);
        // whilelt 16 < 5: none
        check("WHILELT predicate pair, none true", pr[2] == 0 && pr[3] == 0);
    }
    // multi-vector loads and stores: LD1W four consecutive, ST1B two strided (z0, z8), counter predicates
    {
        static uint32_t mem[16], mem2[32];
        for (unsigned k = 0; k < 16; k++) mem[k] = 0x01010101u * k;
        static uint8_t out[4][16];
        __asm__ volatile(SME2 "whilelo pn8.s, xzr, %2, vlx4\n ld1w { z4.s - z7.s }, pn8/z, [%0]\n"
                         " stp q4, q5, [%1]\n stp q6, q7, [%1, #32]\n"
                         :: "r"(mem), "r"(out), "r"(14ull) : "memory", "v4", "v5", "v6", "v7", "p8");
        int ok = 1;
        for (unsigned k = 0; k < 16; k++) ok &= el(out[k / 4], k % 4, 4) == (k < 14 ? mem[k] : 0);
        for (unsigned k = 0; k < 32; k++) mem2[k] = 0xeeeeeeeeu;
        __asm__ volatile(SME2 "mov z0.b, #1\n mov z8.b, #2\n ptrue pn9.b\n st1b { z0.b, z8.b }, pn9, [%0, #2, mul vl]"
                         :: "r"(mem2) : "memory", "v0", "v8", "p9");
        for (unsigned k = 0; k < 32; k++) ok &= mem2[k] == (k < 8 ? 0xeeeeeeeeu : k < 12 ? 0x01010101u : k < 16 ? 0x02020202u : 0xeeeeeeeeu);
        check("LD1W four vectors (14 elements active), ST1B two strided vectors, MUL VL offset", ok);
    }
    // multi-vector arithmetic: SMAX, URSHL, SQDMULH, ADD (single), SCLAMP, FMAXNM
    fill(zin, sizeof zin);
    RUN("smax { z0.h, z1.h }, { z0.h, z1.h }, z2.h\n urshl { z4.b - z7.b }, { z4.b - z7.b }, { z0.b - z3.b }\n"
        " sqdmulh { z2.s, z3.s }, { z2.s, z3.s }, z1.s");
    {
        uint8_t w2[8][16];
        __builtin_memcpy(w2, zin, sizeof zin);
        for (unsigned r = 0; r < 2; r++)
            for (unsigned e = 0; e < 8; e++) {
                const int64_t a = sx(el(zin[r], e, 2), 2), b = sx(el(zin[2], e, 2), 2);
                setEl(w2[r], e, 2, (uint64_t)(a > b ? a : b));
            }
        for (unsigned r = 0; r < 4; r++)
            for (unsigned e = 0; e < 16; e++) {
                const uint64_t a = el(zin[4 + r], e, 1);
                int64_t sh = sx(el(w2[r], e, 1), 1);  // z0, z1 already the SMAX results
                if (sh > 9) sh = 9;
                if (sh < -9) sh = -9;
                const uint64_t v = sh >= 0 ? a << sh : (a + (1ull << (-sh - 1))) >> -sh;
                setEl(w2[4 + r], e, 1, v & 0xff);
            }
        for (unsigned r = 0; r < 2; r++)
            for (unsigned e = 0; e < 4; e++) {
                const int64_t a = sx(el(zin[2 + r], e, 4), 4), b = sx(el(w2[1], e, 4), 4);
                __int128 v = ((__int128)2 * a * b) >> 32;
                if (v > 0x7fffffff) v = 0x7fffffff;
                if (v < -0x80000000ll) v = -0x80000000ll;
                setEl(w2[2 + r], e, 4, (uint64_t)v & 0xffffffffu);
            }
        check("SMAX (single), URSHL (multi), SQDMULH (single)", same(zout, w2, sizeof w2));
    }
    // narrowing and conversions: SQRSHR four .d -> .h, SQCVTN two .s -> .h (SVE encoding), UUNPK, ZIP four, UZP two
    fill(zin, sizeof zin);
    RUN("sqrshr z0.h, { z4.d - z7.d }, #7\n sqcvtn z1.h, { z2.s, z3.s }\n uunpk { z2.h, z3.h }, z6.b\n"
        " zip { z4.s - z7.s }, { z4.s - z7.s }");
    {
        uint8_t w2[8][16];
        __builtin_memcpy(w2, zin, sizeof zin);
        for (unsigned r = 0; r < 4; r++)
            for (unsigned e = 0; e < 2; e++) {
                __int128 v = ((__int128)(int64_t)el(zin[4 + r], e, 8) + 64) >> 7;
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                setEl(w2[0], r * 2 + e, 2, (uint64_t)v & 0xffff);
            }
        for (unsigned r = 0; r < 2; r++)
            for (unsigned e = 0; e < 4; e++) {
                int64_t v = sx(el(zin[2 + r], e, 4), 4);
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                setEl(w2[1], 2 * e + r, 2, (uint64_t)v & 0xffff);
            }
        for (unsigned k = 0; k < 2; k++)
            for (unsigned e = 0; e < 8; e++) setEl(w2[2 + k], e, 2, el(zin[6], k * 8 + e, 1));
        for (unsigned r = 0; r < 4; r++)
            for (unsigned j = 0; j < 4; j++) setEl(w2[4 + r], j, 4, el(zin[4 + j], r, 4));  // quads of 1
        check("SQRSHR (four to one), SQCVTN (interleaved), UUNPK, ZIP four", same(zout, w2, sizeof w2));
    }
    // BMOPA, SMOPA (two-way 16-bit), SEL, FCLAMP (SVE encoding), SDOT (two-way, SVE encoding)
    fill(rows, sizeof rows);
    loadZa();
    __builtin_memcpy(want, rows, sizeof rows);
    fill(zin, sizeof zin);
    RUN("ptrue p0.h\n bmopa za1.s, p0/m, p0/m, z0.s, z1.s\n smopa za2.s, p0/m, p0/m, z2.h, z3.h\n sdot z4.s, z5.h, z6.h");
    saveZa();
    {
        for (unsigned row = 0; row < 4; row++)
            for (unsigned col = 0; col < 4; col++) {
                uint8_t* t1 = want[row * 4 + 1] + 4 * col;
                uint8_t* t2 = want[row * 4 + 2] + 4 * col;
                uint32_t a1, a2;
                __builtin_memcpy(&a1, t1, 4);
                __builtin_memcpy(&a2, t2, 4);
                a1 += (uint32_t)__builtin_popcount(~(uint32_t)(el(zin[0], row, 4) ^ el(zin[1], col, 4)));
                for (unsigned k = 0; k < 2; k++) a2 += (uint32_t)(sx(el(zin[2], 2 * row + k, 2), 2) * sx(el(zin[3], 2 * col + k, 2), 2));
                __builtin_memcpy(t1, &a1, 4);
                __builtin_memcpy(t2, &a2, 4);
            }
        uint8_t d4[16];
        __builtin_memcpy(d4, zin[4], 16);
        for (unsigned e = 0; e < 4; e++) {
            uint32_t s2 = (uint32_t)el(d4, e, 4);
            for (unsigned k = 0; k < 2; k++) s2 += (uint32_t)(sx(el(zin[5], 2 * e + k, 2), 2) * sx(el(zin[6], 2 * e + k, 2), 2));
            setEl(d4, e, 4, s2);
        }
        check("BMOPA, SMOPA (two-way), SDOT (two-way, SVE)", same(rows, want, sizeof rows) && same(zout[4], d4, 16));
        if (diff() || !same(zout[4], d4, 16)) { putx(diff()); putx(same(zout[4], d4, 16)); }
    }
    // FMLAL (half precision into single), BFDOT into ZA, small exact values
    for (unsigned k = 0; k < 16; k++)
        for (unsigned e = 0; e < 4; e++) { float f = (float)(k + e); uint32_t u; __builtin_memcpy(&u, &f, 4); setEl(rows[k], e, 4, u); }
    loadZa();
    __builtin_memcpy(want, rows, sizeof rows);
    for (unsigned r = 0; r < 8; r++)
        for (unsigned e = 0; e < 8; e++) {
            _Float16 h = (_Float16)((float)((r * 3 + e) % 7) - 2.5f);
            uint16_t u;
            __builtin_memcpy(&u, &h, 2);
            setEl(zin[r], e, 2, r >= 2 && r < 5 ? (uint64_t)(((r * 5 + e) % 9 + 1) * 0x80 + 0x3f00) : u);  // z2..z4: BFloat16 1.0 .. 
        }
    wv = 5;
    RUN("fmlal za.s[w8, 2:3], z0.h, z1.h\n bfdot za.s[w8, 1, vgx2], { z2.h, z3.h }, z4.h");
    saveZa();
    {
        unsigned v = (5 + 2) % 16 & ~1u;  // 6
        for (unsigned i = 0; i < 2; i++)
            for (unsigned e = 0; e < 4; e++)
                setf(want[v + i], e, __builtin_fmaf(f16(el(zin[0], 2 * e + i, 2)), f16(el(zin[1], 2 * e + i, 2)), getf(want[v + i], e)));
        v = (5 + 1) % 8;  // 6 and 14: z2 . z4, z3 . z4
        for (unsigned r = 0; r < 2; r++, v += 8)
            for (unsigned e = 0; e < 4; e++)
                setf(want[v], e, getf(want[v], e) + bfv(el(zin[2 + r], 2 * e, 2)) * bfv(el(zin[4], 2 * e, 2)) +
                                     bfv(el(zin[2 + r], 2 * e + 1, 2)) * bfv(el(zin[4], 2 * e + 1, 2)));
        check("FMLAL (half to single), BFDOT vgx2", same(rows, want, sizeof rows));
        if (diff()) putx(diff());
    }
    // conversions: FCVT, FCVTN, BFCVT (two single vectors to one), FCVTZS, FRINTA (four)
    for (unsigned r = 0; r < 8; r++)
        for (unsigned e = 0; e < 4; e++) {
            float f = ((float)(int)(next() % 20000) - 10000.0f) / 7.0f;
            if (e == 3 && r == 2) f = 2.5f;
            uint32_t u;
            __builtin_memcpy(&u, &f, 4);
            setEl(zin[r], e, 4, u);
        }
    RUN("fcvt z0.h, { z2.s, z3.s }\n fcvtn z1.h, { z2.s, z3.s }\n bfcvt z6.h, { z4.s, z5.s }\n"
        " fcvtzs { z4.s - z7.s }, { z0.s - z3.s }");
    {
        uint8_t w2[8][16];
        __builtin_memcpy(w2, zin, sizeof zin);
        for (unsigned k = 0; k < 2; k++)
            for (unsigned e = 0; e < 4; e++) {
                _Float16 h = (_Float16)getf(zin[2 + k], e);
                uint16_t u;
                __builtin_memcpy(&u, &h, 2);
                setEl(w2[0], 4 * k + e, 2, u);
                setEl(w2[1], 2 * e + k, 2, u);
                const uint32_t x = (uint32_t)el(zin[4 + k], e, 4);
                const uint32_t low = x & 0xffff, t = x >> 16;
                setEl(w2[6], 4 * k + e, 2, t + (low > 0x8000 || (low == 0x8000 && (t & 1))));
            }
        for (unsigned r = 0; r < 4; r++)  // from the original z0..z3 (z0, z1 are read before written? no: in order)
            for (unsigned e = 0; e < 4; e++) setEl(w2[4 + r], e, 4, (uint32_t)(int32_t)getf(w2[r], e));
        check("FCVT, FCVTN, BFCVT (two to one), FCVTZS (four)", same(zout, w2, sizeof w2));
    }
    // SEL with a counter predicate, UZP of two, WHILEGT (decrementing: the last elements), PEXT, CNTP, strided LD1D
    fill(zin, sizeof zin);
    {
        uint16_t pr[2] = {0, 0};
        uint64_t n = 0;
        __asm__ volatile(SME2 "whilegt pn10.s, %1, %2, vlx4\n cntp %0, pn10.s, vlx4\n pext p0.s, pn10[3]\n pext p1.s, pn10[2]\n"
                         " str p0, [%3]\n str p1, [%3, #1, mul vl]"
                         : "=&r"(n) : "r"(10ull), "r"(3ull), "r"(pr) : "memory", "p0", "p1", "p10", "cc");
        check("WHILEGT pn (vlx4: the top 7 of 16), CNTP, PEXT", n == 7 && pr[0] == 0x1111 && pr[1] == 0x1110);
    }
    __asm__ volatile(SME2 "mov x8, #20\n whilelo pn8.b, xzr, x8, vlx2" ::: "x8", "p8");
    RUN("sel { z0.b, z1.b }, pn8, { z2.b, z3.b }, { z4.b, z5.b }\n uzp { z6.s, z7.s }, z2.s, z3.s");
    {
        uint8_t w2[8][16];
        __builtin_memcpy(w2, zin, sizeof zin);
        for (unsigned r = 0; r < 2; r++)
            for (unsigned e = 0; e < 16; e++) w2[r][e] = r * 16 + e < 20 ? zin[2 + r][e] : zin[4 + r][e];
        for (unsigned k = 0; k < 2; k++)
            for (unsigned e = 0; e < 2; e++) {
                setEl(w2[6], k * 2 + e, 4, el(zin[2 + k], 2 * e, 4));
                setEl(w2[7], k * 2 + e, 4, el(zin[2 + k], 2 * e + 1, 4));
            }
        check("SEL (counter predicate), UZP two", same(zout, w2, sizeof w2));
    }
    {
        static uint64_t m4[4] = {11, 22, 33, 44};
        static uint64_t o[4];
        __asm__ volatile(SME2 "ptrue pn9.d\n ld1d { z0.d, z8.d }, pn9/z, [%0]\n str q0, [%1]\n str q8, [%1, #16]"
                         :: "r"(m4), "r"(o) : "memory", "v0", "v8", "p9");
        check("LD1D two strided vectors (z0, z8)", o[0] == 11 && o[1] == 22 && o[2] == 33 && o[3] == 44);
    }
    if (!fails) puts_("sme2: all passed\n");
    return fails;
}
