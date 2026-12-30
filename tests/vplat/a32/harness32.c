// harness32.c - runs gen32.py's random AArch32 instruction blocks as a
// static Linux (armhf) program, the same binary on the reference (QEMU
// user mode) and on mvplat (under an arm64 Linux kernel, AArch32 at EL0),
// and prints each block's registers, APSR, FPSCR and a hash of its scratch
// buffer. No C library: it makes its own system calls.
typedef unsigned u32;
typedef unsigned long long u64;
struct St { u32 r[13], apsr, fpscr, pad; u64 d[32]; };
extern void (*const blocks[])(struct St*);
extern const int nblocks;
static u32 scratch[1024] __attribute__((aligned(64)));
static u64 rng;
static u64 rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static long sys3(long n, long a, long b, long c) {
    register long r7 __asm__("r7") = n, r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
    return r0;
}
static char buf[512];
static unsigned bn;
static void flush(void) { sys3(4, 1, (long)buf, bn); bn = 0; }
static void ch(char c) { buf[bn++] = c; if (bn == sizeof buf) flush(); }
static void hex(u64 v, int n) { for (int k = n - 1; k >= 0; k--) ch("0123456789abcdef"[(v >> (4 * k)) & 15]); }
static const u64 fpd[] = {0, 0x8000000000000000ull, 0x3ff0000000000000ull, 0xbff8000000000000ull, 0x7ff0000000000000ull, 0xfff0000000000000ull,
                          0x7ff8000000000001ull, 0x7ff0000000000123ull, 0x0000000000000001ull, 0x000fffffffffffffull, 0x4340000000000001ull, 0x41dfffffffc00000ull,
                          0xc1e0000000000000ull, 0x3fe0000000000000ull, 0x400921fb54442d18ull, 0x7fefffffffffffffull};
static const u32 fps[] = {0, 0x80000000u, 0x3f800000u, 0xbfc00000u, 0x7f800000u, 0xff800000u, 0x7fc00001u, 0x7f800123u,
                          0x00000001u, 0x007fffffu, 0x4b000001u, 0x4effffffu, 0xcf000000u, 0x3f000000u, 0x40490fdbu, 0x7f7fffffu};
static u32 val32(void) {
    const u64 x = rnd();
    switch (x & 7) {
        case 0: return fps[(x >> 8) & 15];
        case 1: return (u32)(x >> 16) & 0xff;
        case 2: return (u32)((x >> 16) & 1 ? -(int)((x >> 20) & 0xff) : (int)((x >> 20) & 0xffff));
        case 3: return ((u32)(x >> 24) & 0x7fffff) | 0x3f000000u | (u32)(x >> 60) << 28;
        default: return (u32)(x >> 16);
    }
}
static u64 val64(void) {
    const u64 x = rnd();
    switch (x & 7) {
        case 0: return fpd[(x >> 8) & 15];
        case 1: return (u64)val32() << 32 | val32();
        case 2: return ((x >> 12) & 0xfffffffffffffull) | 0x3fe0000000000000ull | (x >> 63) << 63;
        default: return rnd();
    }
}
void _start(void) {
    struct St s;
    for (int b = 0; b < nblocks; b++) {
        rng = 0x9e3779b97f4a7c15ull * (u64)(b + 1);
        for (int k = 0; k < 13; k++) s.r[k] = val32();
        s.r[11] = (u32)scratch;
        s.apsr = (u32)rnd() & 0xf80f0000u;
        s.fpscr = (u32)rnd() & 0x07c00000u;  // AHP, DN, FZ, RMode
        if (rnd() & 1) s.fpscr &= ~0x03000000u;
        for (int k = 0; k < 32; k++) s.d[k] = val64();
        for (int k = 0; k < 1024; k++) scratch[k] = (u32)rnd();
        blocks[b](&s);
        u32 h = 2166136261u;
        for (int k = 0; k < 1024; k++) { h ^= scratch[k]; h *= 16777619u; }
        ch('B'); hex(b, 4); ch('\n');
        for (int k = 0; k < 13; k++) { hex(s.r[k], 8); ch(' '); }
        hex(s.apsr & 0xf80f0000u, 8); ch(' '); hex(s.fpscr, 8); ch(' '); hex(h, 8); ch('\n');
        for (int k = 0; k < 32; k++) { hex(s.d[k], 16); ch((k & 7) == 7 ? '\n' : ' '); }
    }
    ch('E'); ch('N'); ch('D'); ch('\n');
    flush();
    sys3(1, 0, 0, 0);
    for (;;) {}
}
