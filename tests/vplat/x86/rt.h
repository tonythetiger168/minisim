// rt.h - the bare-metal runtime of the x86-64 tests: started by mvplat in
// 64-bit mode at ring 0 with the first 4 GiB mapped one to one; prints on
// COM1 and exits through port 0xf4. Built with -DNATIVE, the same test runs
// as a Linux program on the host, whose processor is then the reference.
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef NATIVE
#include <stdio.h>
#include <stdlib.h>
static inline void putch(char c) { putchar(c); }
static inline void finish(int code) { fflush(stdout); exit(code); }
#else
static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(p)); }
static inline void putch(char c) { outb(0x3f8, (uint8_t)c); }
static inline void finish(int code) { outb(0xf4, (uint8_t)code); for (;;) __asm__ volatile("hlt"); }
#endif
static void puts_(const char* s) { while (*s) putch(*s++); }
static void puthex(uint64_t v, int digits) {
    for (int i = digits - 1; i >= 0; i--) putch("0123456789abcdef"[(v >> (4 * i)) & 15]);
}
static void putdec(int64_t v) {
    char b[24];
    int n = 0;
    uint64_t u = v < 0 ? (uint64_t)-v : (uint64_t)v;
    do b[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) putch('-');
    while (n) putch(b[--n]);
}
int main(void);
#ifndef NATIVE
__attribute__((section(".text.start"), naked, noreturn)) void _start(void) {
    __asm__ volatile(
        "and $-16, %rsp\n"
        "call main\n"
        "mov %eax, %edi\n"
        "mov $0xf4, %dx\n"
        "out %al, %dx\n"
        "1: hlt\n jmp 1b\n");
}
#endif
