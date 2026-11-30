// jit.c - the x86-64 model's translator (x86jit.inc) against its
// interpreter: code run once (interpreted) and the same code run often
// (translated) give the same results; a page fault in the middle of a
// translated block is taken at the right instruction with the flags of the
// instructions before it, and a faulting read-modify-write changes nothing;
// code that rewrites the instruction after it in the same block runs the
// new instruction. Prints a hash of the results (the same with
// MVPLAT_X86_NOJIT=1) and "jit: all passed".
#include "rt.h"

static struct __attribute__((packed)) { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, r; } idt[256] __attribute__((aligned(16)));
static uint64_t pml4[512] __attribute__((aligned(4096))), pdpt[512] __attribute__((aligned(4096)));
static uint64_t pd0[512] __attribute__((aligned(4096))), pt0[512] __attribute__((aligned(4096)));
static uint32_t probe[1024] __attribute__((aligned(4096)));
static int fails;
static void check(int ok, const char* what) {
    if (!ok) { fails++; puts_("FAIL "); puts_(what); putch('\n'); }
}

// ------------------------------------------------ the same code, cold and hot
static volatile uint64_t gbuf[8];
static const uint64_t table[16] = {
    0x0123456789abcdefull, 0xfedcba9876543210ull, 0x8000000000000000ull, 0x7fffffffffffffffull,
    1, 2, 3, 0xffffffffffffffffull, 0x5555555555555555ull, 0xaaaaaaaaaaaaaaaaull,
    0x00000000ffffffffull, 0xffffffff00000000ull, 0x0000ffff0000ffffull, 42, 0x8000, 0x80};
__attribute__((noinline)) static uint64_t helper(uint64_t x, uint64_t y) { return (x * 31) ^ (y >> 5) ^ (x < y); }
__attribute__((noinline)) static uint64_t mix(uint64_t s) {
    uint64_t a = s, b = s * 0x9e3779b97f4a7c15ull, c = s ^ 0x1234, d = 7;
    // AH..BH and byte arithmetic
    __asm__ volatile("mov %0, %%rax\n mov %1, %%rbx\n addb %%ah, %%bh\n xorb %%bl, %%ah\n subb $3, %%al\n"
                     " cmpb %%bh, %%al\n adcb %%ah, %%bl\n mov %%rax, %0\n mov %%rbx, %1"
                     : "+r"(a), "+r"(b) : : "rax", "rbx", "cc");
    // ADC / SBB chains, 32-bit forms (the upper half cleared)
    __asm__ volatile("add %2, %0\n adc %3, %1\n sbb %2, %1\n adc $5, %0\n addl $0x7fffffff, %k3\n sbbl %k2, %k3"
                     : "+r"(a), "+r"(c), "+r"(b), "+r"(d) : : "cc");
    // CMOVcc and Jcc on signed and unsigned compares
    uint64_t m = a < b ? a : b;
    m ^= (int64_t)c > (int64_t)d ? c : d;
    m += (int32_t)a <= (int32_t)b ? 3 : 11;
    if ((m & 0xff) == 0x5a) m = ~m;
    // memory: read-modify-write, rip-relative, index and scale, MOVZX / MOVSX
    gbuf[s & 7] += a;
    gbuf[(s >> 3) & 7] ^= b;
    __asm__ volatile("addq %1, %0\n orl $0x55, %0\n subb $1, %0" : "+m"(gbuf[2]) : "r"(c) : "cc");
    m += table[(a >> 7) & 15] + (uint64_t)(int64_t)((volatile int8_t*)gbuf)[s & 63] + ((volatile uint16_t*)gbuf)[(s >> 2) & 31];
    // shifts and rotates by constants, PUSH / POP, LEA
    m = (m << 7 | m >> 57) ^ (m >> 3) ^ (uint64_t)((int64_t)m >> 11);
    __asm__ volatile("push %0\n push %1\n pop %0\n pop %1\n lea 7(%0,%1,4), %1\n sarl $3, %k0" : "+r"(m), "+r"(a));
    // a call and a return
    m += helper(m, a);
    // INC / DEC keep CF, NOT, NEG, IMUL's three forms, SETcc, 16-bit forms, AL / eAX immediates
    __asm__ volatile("stc\n incq %0\n adc $0, %1\n clc\n decl %k1\n adc $0, %0\n notq %2\n negq %0\n adc %2, %1\n"
                     " imul %2, %1\n imul $-77, %0, %2\n imul $5, %k1, %k2\n incw %w0\n addw $0x7fff, %w1\n adc %w0, %w2\n"
                     " cmp $0x40, %%al\n sbb $3, %%eax\n xor $0x5a, %%al\n test $0x80, %%al\n setnz %%cl\n"
                     " cmp %1, %2\n setl %b2\n setbe %%ch\n pause\n nop\n xchg %%ax, %%ax\n add %%rcx, %0"
                     : "+a"(a), "+r"(c), "+r"(d) : "c"(0ull) : "cc");
    __asm__ volatile("incb %0\n decw %1\n negl %2\n setge %3\n notw %4"
                     : "+m"(((volatile uint8_t*)gbuf)[9]), "+m"(((volatile uint16_t*)gbuf)[9]), "+m"(((volatile uint32_t*)gbuf)[7]),
                       "=m"(((volatile uint8_t*)gbuf)[33]), "+m"(((volatile uint16_t*)gbuf)[21]) : : "cc");
    // shifts by constants: the flags each leaves (AF and OF as the interpreter has them)
    {
        uint64_t f1, f2, f3, f4, f5, x = m | 0x8001;
        __asm__ volatile("shl $3, %0\n pushfq\n pop %1\n shrl $1, %k0\n pushfq\n pop %2\n sarw $5, %w0\n pushfq\n pop %3\n"
                         " shlb $1, %b0\n pushfq\n pop %4\n shl $63, %0\n pushfq\n pop %5"
                         : "+r"(x), "=r"(f1), "=r"(f2), "=r"(f3), "=r"(f4), "=r"(f5) : : "cc");
        m ^= x ^ ((f1 & 0x8d5) | (f2 & 0x8d5) << 12 | (f3 & 0x8d5) << 24 | (f4 & 0x8d5) << 36 | (f5 & 0x8d5) << 48);
    }
    // a call and a jump through a register and through memory
    static uint64_t (*volatile fp)(uint64_t, uint64_t) = helper;
    m += fp(a, d);
    uint64_t (*rp)(uint64_t, uint64_t) = fp;
    m ^= rp(m, c);
    // TEST, then flags kept across a load
    uint32_t t;
    __asm__ volatile("test %2, %1\n mov %3, %0\n jz 1f\n add $9, %0\n1:" : "=&r"(t) : "r"(m), "r"(b), "m"(gbuf[1]) : "cc");
    return m ^ a ^ b ^ c ^ t ^ gbuf[0] ^ gbuf[5];
}
static void resetBuf(void) { for (int i = 0; i < 8; i++) gbuf[i] = 0x1111111111111111ull * (uint64_t)(i + 1); }

// ------------------------------------------------ page faults in a block
struct Frame { uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax, vec, err, rip, cs, fl, rsp, ss; };
static volatile uint64_t lastFl, lastErr, pfCount;
#define PV 0x100  // the probe page's entry in pt0: linear 0x100000
void trapC(struct Frame* f) {
    lastFl = f->fl;
    lastErr = f->err;
    pfCount++;
    pt0[PV] |= f->err & 1 ? 2 : 1;  // not present: map it; a write to a read-only page: make it writable
    __asm__ volatile("invlpg (%0)" : : "r"(0x100000ull) : "memory");
}
__asm__(".text\n v14: push $14\n"
        " push %rax\n push %rbx\n push %rcx\n push %rdx\n push %rsi\n push %rdi\n push %rbp\n"
        " push %r8\n push %r9\n push %r10\n push %r11\n push %r12\n push %r13\n push %r14\n push %r15\n"
        " mov %rsp, %rdi\n mov %rsp, %rbx\n and $-16, %rsp\n call trapC\n mov %rbx, %rsp\n"
        " pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %r11\n pop %r10\n pop %r9\n pop %r8\n"
        " pop %rbp\n pop %rdi\n pop %rsi\n pop %rdx\n pop %rcx\n pop %rbx\n pop %rax\n add $16, %rsp\n iretq\n"
        // pfLoad(x, y, p): the ZF of x == y survives a fault in the load after it
        "pfLoad:\n cmp %rsi, %rdi\n mov (%rdx), %ecx\n mov $0, %eax\n jne 1f\n mov $7, %eax\n1: add %ecx, %eax\n ret\n"
        // pfRmw(x, y, p): an add to *p that faults on the write
        "pfRmw:\n cmp %rsi, %rdi\n addl $1, (%rdx)\n ret\n");
extern char v14[];
unsigned pfLoad(uint64_t x, uint64_t y, volatile uint32_t* p);
void pfRmw(uint64_t x, uint64_t y, volatile uint32_t* p);

// ------------------------------------------------ code rewritten in its block
// mov %dil, 1(%rip) (the byte after it: the immediate of the next MOV); mov $0, %eax; ret
static uint8_t scode[64] __attribute__((aligned(64))) = {0x40, 0x88, 0x3d, 1, 0, 0, 0, 0xb8, 0, 0, 0, 0, 0xc3};
// mov $0, %eax; ret: rewritten from outside between calls (its block is
// reached straight from the caller's, through the indirect-jump table)
static uint8_t scode2[4096] __attribute__((aligned(4096))) = {0xb8, 0, 0, 0, 0, 0xc3};

int main(void) {
    // the interrupt table (#PF), own page tables: the first 2 MiB in 4 KiB pages
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    const uint64_t h = (uint64_t)v14;
    idt[14].lo = (uint16_t)h; idt[14].sel = cs; idt[14].attr = 0x8e;
    idt[14].mid = (uint16_t)(h >> 16); idt[14].hi = (uint32_t)(h >> 32);
    struct __attribute__((packed)) { uint16_t l; uint64_t b; } id = {sizeof idt - 1, (uint64_t)idt};
    __asm__ volatile("lidt %0" : : "m"(id));
    for (int i = 0; i < 4; i++) pdpt[i] = (uint64_t)i << 30 | 0x83;
    pdpt[0] = (uint64_t)pd0 | 3;
    for (int i = 0; i < 512; i++) pd0[i] = (uint64_t)i << 21 | 0x83;
    pd0[0] = (uint64_t)pt0 | 3;
    for (int i = 0; i < 512; i++) pt0[i] = (uint64_t)i << 12 | 3;
    pml4[0] = (uint64_t)pdpt | 3;
    pt0[PV] = (uint64_t)probe | 3;
    uint64_t cr0;
    __asm__ volatile("mov %0, %%cr3\n mov %%cr0, %1" : : "r"(pml4), "r"(cr0) : "memory");
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0 | 1 << 16));  // WP

    // cold, then hot
    resetBuf();
    const uint64_t cold = mix(12345);
    uint64_t hash = 0;
    for (uint64_t i = 0; i < 200; i++) {
        resetBuf();
        hash = hash * 0x100000001b3ull ^ mix(i * 0x2545f4914f6cdd1dull);
    }
    resetBuf();
    const uint64_t hot = mix(12345);
    check(cold == hot, "the same results interpreted and translated");
    puts_("jit: hash ");
    puthex(hash, 16);
    putch('\n');

    // a fault in the middle of a block: not present, then mapped by the handler
    volatile uint32_t* pv = (volatile uint32_t*)(0x100000 + 64);
    probe[16] = 100;
    unsigned bad = 0;
    pfCount = 0;
    for (int i = 0; i < 40; i++) {
        pt0[PV] &= ~1ull;
        __asm__ volatile("invlpg (%0)" : : "r"(0x100000ull) : "memory");
        const unsigned r = pfLoad(5, 5, pv);
        if (r != 107 || !(lastFl & 0x40) || (lastErr & 1)) bad++;
    }
    check(!bad && pfCount == 40, "a not-present fault in a block: the flags before it, the load again");
    // a write fault in a read-modify-write: nothing written, flags as before
    probe[16] = 0;
    bad = 0;
    pfCount = 0;
    for (int i = 0; i < 40; i++) {
        pt0[PV] &= ~2ull;
        __asm__ volatile("invlpg (%0)" : : "r"(0x100000ull) : "memory");
        pfRmw(3, 3, pv);
        if (!(lastFl & 0x40) || (lastErr & 3) != 3) bad++;
    }
    check(!bad && pfCount == 40 && probe[16] == 40, "a write fault in a read-modify-write: once, the flags before it");

    // code that rewrites the next instruction of its block
    unsigned (*fn)(unsigned) = (unsigned (*)(unsigned))(void*)scode;
    bad = 0;
    for (unsigned i = 1; i <= 60; i++)
        if (fn(i) != i) bad++;
    check(!bad, "a store into the next instruction of the block");
    unsigned (*fn2)(void) = (unsigned (*)(void))(void*)scode2;
    bad = 0;
    for (unsigned i = 1; i <= 200; i++) {
        ((volatile uint8_t*)scode2)[1] = (uint8_t)i;
        if (fn2() != (uint8_t)i) bad++;
    }
    check(!bad, "code rewritten between runs of a block reached from another");

    puts_(fails ? "jit: failed\n" : "jit: all passed\n");
    return fails ? 1 : 0;
}
