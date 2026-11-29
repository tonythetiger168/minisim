// fa64lin.c - fa64.sh's program for QEMU's user-mode emulator: runs the
// instructions of body() (in streaming mode) and prints, for each that
// raises SIGILL or SIGSEGV, I or S and its offset in body().
#include <stdint.h>
extern void body(void);
extern char body_end[];
static long sys(long n, long a, long b, long c, long d) {
    register long x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}
static char out[1 << 20]; static unsigned pos;
static void hex(uint64_t v) { for (int i = 28; i >= 0; i -= 4) out[pos++] = "0123456789abcdef"[(v >> i) & 15]; }
extern void restorer(void);
__asm__(".global restorer\nrestorer: mov x8, #139\n svc #0\n");
uint64_t scratch[1024] __attribute__((aligned(4096)));
static void handler(int sig, void* info, void* uc) {
    (void)info;
    uint64_t* pc = (uint64_t*)((char*)uc + 440);
    out[pos++] = sig == 4 ? 'I' : 'S'; out[pos++] = ' ';
    hex(*pc - (uint64_t)body); out[pos++] = '\n';
    *pc += 4;
}
struct ksa { void* h; unsigned long flags; void* restorer; unsigned long mask; };
void _start(void) {
    struct ksa sa = {handler, 0x04000000 | 0x40000000 | 4, restorer, 0};  // SA_RESTORER | SA_NODEFER
    sys(134, 4, (long)&sa, 0, 8);
    sys(134, 11, (long)&sa, 0, 8);
    sys(134, 7, (long)&sa, 0, 8);
    body();
    sys(64, 1, (long)out, pos, 0);
    sys(93, 0, 0, 0, 0);
}
