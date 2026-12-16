// xje2mem.c - streaming and random memory kernels for mvplat -cpumodel xj-e2:
// what the L1 D prefetcher (prefetch=1|2) does to memcpy, memset and a sum
// over 1 MiB, and to a random pointer chase it cannot predict.
#include "rt.h"
void exit(int code) { exit_(code); }
static inline uint64_t cyc(void) { uint64_t v; __asm__ volatile("csrr %0, mcycle" : "=r"(v)); return v; }
static void cpy(uint64_t* d, const uint64_t* s, unsigned n) { for (unsigned i = 0; i < n; i += 4) { uint64_t a = s[i], b = s[i+1], c = s[i+2], e = s[i+3]; d[i] = a; d[i+1] = b; d[i+2] = c; d[i+3] = e; } }
static void set(uint64_t* d, unsigned n) { for (unsigned i = 0; i < n; i++) d[i] = i; }
static uint64_t sum(const uint64_t* s, unsigned n) { uint64_t t = 0; for (unsigned i = 0; i < n; i++) t += s[i]; return t; }
static uint64_t chase(uint64_t p, unsigned n) { for (unsigned i = 0; i < n; i++) p = *(volatile uint64_t*)p; return p; }
static void rep(const char* n, uint64_t c) { puts_(n); puts_(" "); putd((uint32_t)c); puts_("\n"); }
int main(int hart) {
    if (hart) return 0;
    uint64_t* A = (uint64_t*)0x84000000u; uint64_t* B = (uint64_t*)0x85000000u;
    uint64_t t;
    set(A, 1u << 17); // 1 MiB
    t = cyc(); cpy(B, A, 8192); rep("memcpy64k", cyc() - t);        // L2 hits (A in L2? partly)
    t = cyc(); cpy(B, A, 1u << 17); rep("memcpy1m", cyc() - t);     // from memory
    t = cyc(); set(B, 1u << 17); rep("memset1m", cyc() - t);
    t = cyc(); volatile uint64_t s = sum(A, 1u << 17); (void)s; rep("sum1m", cyc() - t);
    // a random ring over 256 KiB (lines in a scrambled order): prefetching ahead does not help
    uint64_t base = 0x86000000u; unsigned n = 4096; uint32_t x = 12345;
    static uint16_t perm[4096];
    for (unsigned i = 0; i < n; i++) perm[i] = (uint16_t)i;
    for (unsigned i = n - 1; i > 0; i--) { x = x * 1103515245u + 12345u; unsigned j = (x >> 8) % (i + 1); uint16_t q = perm[i]; perm[i] = perm[j]; perm[j] = q; }
    for (unsigned i = 0; i < n; i++) *(volatile uint64_t*)(base + perm[i] * 64ull) = base + perm[(i + 1) % n] * 64ull;
    t = cyc(); chase(base + perm[0] * 64ull, n); rep("chase256k", cyc() - t);
    return 0;
}
