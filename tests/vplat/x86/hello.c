// hello.c - the first x86-64 test: COM1 output, a little arithmetic, and the
// characters given with -input read back from COM1.
#include "rt.h"
static uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
int main(void) {
    puts_("hello from x86-64\n");
    uint64_t f = 1;
    for (int i = 1; i <= 20; i++) f *= (uint64_t)i;
    puts_("20! = "); putdec((int64_t)f); putch('\n');
    // the receiver: input waits until the receive interrupt is enabled (IER bit 0)
    outb(0x3f9, 1);
    char got[16];
    int n = 0;
    for (long t = 0; t < 100000 && n < 15; t++)
        if (inb(0x3fd) & 1) got[n++] = (char)inb(0x3f8);
    got[n] = 0;
    puts_("received '"); puts_(got); puts_("'\n");
    return 0;
}
