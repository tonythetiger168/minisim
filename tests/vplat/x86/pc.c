// pc.c - the PC chipset around the processors: the 8259 pair delivering
// through LINT0 in virtual wire mode (the PIT on IRQ 0, the HPET's legacy
// timer 1 on IRQ 8 through the slave, masks, IRR / ISR, EOI, the special
// cases of a masked LINT0), the 8042 (self test, controller byte, keyboard
// and mouse reset and ID, IRQ 1), PCI configuration space through ports
// 0xcf8 / 0xcfc and ECAM, and the firmware configuration interface (fw_cfg:
// the signature, items, the file directory, a DMA read). Prints "pc: all
// passed".
#include "rt.h"

static struct __attribute__((packed)) { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, r; } idt[256] __attribute__((aligned(16)));
static volatile unsigned count[256];
static volatile int fails;

#define APIC 0xfee00000ull
static uint32_t ard(unsigned r) { return *(volatile uint32_t*)(APIC + r); }
static void awr(unsigned r, uint32_t v) { *(volatile uint32_t*)(APIC + r) = v; }
static uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static uint32_t inl(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(p)); }
static void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(p) : "memory"); }
#define HPET(o) (*(volatile uint64_t*)(0xfed00000ull + (o)))

// vectors 0x20..0x2f: the 8259s; the handler counts and sends the EOIs
void picC(uint64_t vec) {
    count[vec]++;
    if (vec >= 0x28) outb(0xa0, 0x20);
    outb(0x20, 0x20);
}
#define STUB(n) "p" #n ": push %rdi\n mov $" #n ", %edi\n jmp pcommon\n"
__asm__(".text\n" STUB(0x20) STUB(0x21) STUB(0x22) STUB(0x23) STUB(0x24) STUB(0x25) STUB(0x26) STUB(0x27)
        STUB(0x28) STUB(0x29) STUB(0x2a) STUB(0x2b) STUB(0x2c) STUB(0x2d) STUB(0x2e) STUB(0x2f)
        "pcommon:\n push %rax\n push %rcx\n push %rdx\n push %rsi\n push %r8\n push %r9\n push %r10\n push %r11\n"
        " mov %rsp, %rax\n and $-16, %rsp\n push %rax\n push %rax\n call picC\n pop %rax\n mov %rax, %rsp\n"
        " pop %r11\n pop %r10\n pop %r9\n pop %r8\n pop %rsi\n pop %rdx\n pop %rcx\n pop %rax\n pop %rdi\n iretq\n"
        "spur:\n iretq\n");
extern char p0x20[], p0x21[], p0x22[], p0x23[], p0x24[], p0x25[], p0x26[], p0x27[];
extern char p0x28[], p0x29[], p0x2a[], p0x2b[], p0x2c[], p0x2d[], p0x2e[], p0x2f[], spur[];

static void gate(unsigned v, void* h) {
    uint64_t a = (uint64_t)h;
    idt[v].lo = (uint16_t)a; idt[v].sel = 0x10; idt[v].attr = 0x8e;
    idt[v].mid = (uint16_t)(a >> 16); idt[v].hi = (uint32_t)(a >> 32);
}
static void check(int ok, const char* what) {
    if (!ok) { fails++; puts_("FAIL "); puts_(what); putch('\n'); }
}
static int waitFor(unsigned v, unsigned n) {
    for (long i = 0; i < 2000 && count[v] < n; i++) __asm__ volatile("sti\n hlt\n cli");
    return count[v] >= n;
}
static void spin(long n) { for (volatile long i = 0; i < n; i++) {} }

static uint32_t cfg(unsigned dev, unsigned fn, unsigned reg) {
    outl(0xcf8, 0x80000000u | dev << 11 | fn << 8 | (reg & 0xfc));
    return inl(0xcfc);
}
static void cfgw(unsigned dev, unsigned fn, unsigned reg, uint32_t v) {
    outl(0xcf8, 0x80000000u | dev << 11 | fn << 8 | (reg & 0xfc));
    outl(0xcfc, v);
}
static volatile uint32_t* ecam(unsigned dev, unsigned fn, unsigned reg) {
    return (volatile uint32_t*)(0xe0000000ull | dev << 15 | fn << 12 | reg);
}

// fw_cfg
static void fwSel(uint16_t k) { outw(0x510, k); }
static void fwRead(void* d, unsigned n) { uint8_t* p = d; while (n--) *p++ = inb(0x511); }
static uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }
static struct { uint32_t control, length; uint64_t address; } __attribute__((aligned(16))) dma;
static uint8_t e820[64];

int main(void) {
    char* hs[] = {p0x20, p0x21, p0x22, p0x23, p0x24, p0x25, p0x26, p0x27, p0x28, p0x29, p0x2a, p0x2b, p0x2c, p0x2d, p0x2e, p0x2f};
    for (int i = 0; i < 16; i++) gate(0x20 + i, hs[i]);
    gate(0xff, spur);
    struct __attribute__((packed)) { uint16_t l; uint64_t b; } id = {sizeof idt - 1, (uint64_t)idt};
    __asm__ volatile("lidt %0" : : "m"(id));
    awr(0xf0, 0x1ff);

    // ---- the 8259s: vectors 0x20 / 0x28, cascade on IRQ 2, 8086 mode
    outb(0x20, 0x11); outb(0x21, 0x20); outb(0x21, 0x04); outb(0x21, 0x01);
    outb(0xa0, 0x11); outb(0xa1, 0x28); outb(0xa1, 0x02); outb(0xa1, 0x01);
    outb(0x21, 0xfe);  // IRQ 0 only
    outb(0xa1, 0xff);
    check(inb(0x21) == 0xfe && inb(0xa1) == 0xff, "the masks read back");
    // the PIT at 1 kHz; LINT0 still masked: nothing arrives
    outb(0x43, 0x34);
    outb(0x40, 1193 & 0xff);
    outb(0x40, 1193 >> 8);
    spin(3000000);
    __asm__ volatile("sti\n nop\n nop\n cli");
    check(count[0x20] == 0, "LINT0 masked: no 8259 interrupt");
    outb(0x20, 0x0a);  // OCW3: read IRR
    check(inb(0x20) & 1, "IRQ 0 waits in the IRR");
    // virtual wire mode: LINT0 ExtINT
    awr(0x350, 0x700);
    check(waitFor(0x20, 3), "the PIT through the 8259 and LINT0");
    outb(0x20, 0x0b);  // OCW3: read ISR
    check(inb(0x20) == 0, "the ISR is clear after the EOIs");
    // masked at the 8259
    outb(0x21, 0xff);
    unsigned c = count[0x20];
    spin(3000000);
    __asm__ volatile("sti\n nop\n nop\n cli");
    check(count[0x20] <= c + 1, "a masked IRQ 0 stops");
    outb(0x43, 0x30);  // stop the rate generator

    // the HPET's legacy replacement: timer 1 on IRQ 8, the slave's input 0
    outb(0x21, 0xfb);  // the cascade
    outb(0xa1, 0xfe);  // IRQ 8
    HPET(0x10) = 3;    // enable, legacy routing
    HPET(0x100 + 0x20) = 4;  // timer 1: interrupt enable, edge
    HPET(0x108 + 0x20) = HPET(0xf0) + 2000;
    check(waitFor(0x28, 1), "HPET timer 1 on IRQ 8 through the slave 8259");
    HPET(0x10) = 0;
    outb(0x21, 0xff);
    outb(0xa1, 0xff);
    awr(0x350, 0x10700);

    // ---- the 8042: controller self test, the controller byte, the keyboard
    // and the mouse answering, a byte through IRQ 1 on the 8259
    #define KWAIT() for (long w = 0; w < 100000 && !(inb(0x64) & 1); w++) {}
    outb(0x64, 0xaa); KWAIT();
    check(inb(0x60) == 0x55, "8042 self test");
    check(inb(0x64) & 4, "8042 system flag after the self test");
    outb(0x64, 0x60); outb(0x60, 0x44);  // translation on, interrupts off
    outb(0x64, 0x20); KWAIT();
    check(inb(0x60) == 0x44, "8042 controller byte");
    outb(0x60, 0xff); KWAIT();
    uint8_t k1 = inb(0x60); KWAIT();
    uint8_t k2 = inb(0x60);
    check(k1 == 0xfa && k2 == 0xaa, "keyboard reset: ACK, self test passed");
    outb(0x60, 0xf2); KWAIT(); k1 = inb(0x60); KWAIT(); k2 = inb(0x60); KWAIT();
    uint8_t k3 = inb(0x60);
    check(k1 == 0xfa && k2 == 0xab && (k3 == 0x83 || k3 == 0x41), "keyboard ID");
    outb(0x64, 0xd4); outb(0x60, 0xff); KWAIT();
    check((inb(0x64) & 0x21) == 0x21, "a mouse byte: OBF and AUX");
    k1 = inb(0x60); KWAIT(); k2 = inb(0x60); KWAIT(); k3 = inb(0x60);
    check(k1 == 0xfa && k2 == 0xaa && k3 == 0x00, "mouse reset: ACK, AA, ID 0");
    // IRQ 1 through the 8259: the controller puts a byte in as if typed
    outb(0x21, 0xfd);
    awr(0x350, 0x700);
    outb(0x64, 0x60); outb(0x60, 0x45);  // keyboard interrupt on
    outb(0x64, 0xd2); outb(0x60, 0x1e);
    check(waitFor(0x21, 1), "IRQ 1 for a keyboard byte, through the 8259");
    check(inb(0x60) == 0x1e, "the byte written with 0xd2");
    outb(0x64, 0xd2); outb(0x60, 0x9e);
    check(waitFor(0x21, 2), "a second IRQ 1 after the first byte was read");
    inb(0x60);
    outb(0x21, 0xff);
    awr(0x350, 0x10700);

    // ---- PCI configuration space
    check(cfg(0, 0, 0) == 0x29c08086, "00.0 through 0xcf8: the host bridge");
    check(cfg(0x1f, 0, 0) == 0x29188086, "1f.0 through 0xcf8: the LPC bridge");
    check((cfg(0x1f, 0, 8) >> 8) == 0x060100, "1f.0's class code");
    check(cfg(5, 0, 0) == 0xffffffff, "an empty slot reads all ones");
    check(*ecam(0, 0, 0) == 0x29c08086 && *ecam(0x1f, 0, 0) == 0x29188086, "the same through ECAM");
    check(*ecam(9, 0, 0) == 0xffffffff, "an empty slot through ECAM");
    cfgw(0x1f, 0, 0x60, 0x0b0a8005);
    check(*ecam(0x1f, 0, 0x60) == 0x0b0a8005, "a register written through 0xcf8 reads back through ECAM");
    *ecam(0x1f, 0, 0x60) = 0x80808080;
    check(cfg(0x1f, 0, 0x60) == 0x80808080, "and the other way");
    cfgw(0, 0, 0, 0x12345678);
    check(cfg(0, 0, 0) == 0x29c08086, "the IDs are read-only");
    check((cfg(0x1f, 0, 0x40) & 0xff81) == 0x0601, "PMBASE: the ACPI block at 0x600");
    outl(0xcf8, 0x80000000u);
    check(inl(0xcf8) == 0x80000000u, "0xcf8 reads back");

    // ---- fw_cfg
    char sig[5] = {0};
    fwSel(0);
    fwRead(sig, 4);
    check(sig[0] == 'Q' && sig[1] == 'E' && sig[2] == 'M' && sig[3] == 'U', "fw_cfg signature");
    uint32_t idv = 0;
    fwSel(1);
    fwRead(&idv, 4);
    check(idv & 2, "fw_cfg offers DMA");
    uint16_t ncpu = 0;
    fwSel(5);
    fwRead(&ncpu, 2);
    check(ncpu == 1, "fw_cfg: one processor");
    uint64_t ram = 0;
    fwSel(3);
    fwRead(&ram, 8);
    check(ram == 1ull << 30, "fw_cfg: 1 GiB of RAM");
    // find etc/e820 in the directory
    uint32_t n = 0;
    fwSel(0x19);
    fwRead(&n, 4);
    n = be32(n);
    uint16_t key = 0;
    uint32_t size = 0;
    for (uint32_t i = 0; i < n; i++) {
        struct { uint32_t size; uint16_t sel, r; char name[56]; } e;
        fwRead(&e, sizeof e);
        const char* want = "etc/e820";
        int same = 1;
        for (int j = 0; j < 9; j++) if (e.name[j] != want[j]) same = 0;
        if (same) { key = __builtin_bswap16(e.sel); size = be32(e.size); }
    }
    check(n >= 4 && key >= 0x20 && size == 40, "fw_cfg: etc/e820 in the file directory");
    // read it by DMA: select and read in one go
    dma.control = be32((uint32_t)key << 16 | 0x08 | 0x02);
    dma.length = be32(size);
    dma.address = __builtin_bswap64((uint64_t)e820);
    outl(0x514, 0);
    outl(0x518, be32((uint32_t)(uint64_t)&dma));
    uint64_t a0, n0;
    __builtin_memcpy(&a0, e820, 8);
    __builtin_memcpy(&n0, e820 + 8, 8);
    check(dma.control == 0 && a0 == 0 && n0 == 1ull << 30 && e820[16] == 1, "fw_cfg DMA: the e820 map");
    check(inl(0x514) == be32(0x51454d55), "the DMA register reads \"QEMU\"");

    puts_(fails ? "pc: failed\n" : "pc: all passed\n");
    return fails ? 1 : 0;
}
