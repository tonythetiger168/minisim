// gpu3d.c - virtio-gpu 3D (VIRTIO 1.2, 5.7) over PCI, as a driver of
// gfxstream's guest side would use it, on gpu3d.json with the stand-in
// renderer fakegfx.c: the 3D features and the capability set, a context, a
// fenced command whose reply waits for the fence, a blob mapped into the
// host-visible region (shared memory region 1 in BAR2) that the guest and
// the renderer both see, and a 3D resource on the scanout (tests/mvplat.sh
// checks the picture).
#include "rt.h"

#define ECAM 0x30000000u
#define WIN 0x40000000u
#define SHM 0x200000000ull
#define CFG(dev, r) (ECAM + ((dev) << 15) + (r))
#define R16(a) (*(volatile uint16_t*)(uintptr_t)(a))

void exit(int code) { exit_(code); }

static int fails;
static void check(const char* what, int ok) {
    if (!ok) { puts_("FAIL "); puts_(what); puts_("\n"); fails++; }
}

struct desc { uint64_t addr; uint32_t len; uint16_t flags, next; };
#define QN 8
static struct desc desc[QN] __attribute__((aligned(16)));
static volatile uint16_t avail[3 + QN] __attribute__((aligned(2)));
static volatile uint32_t used[1 + 2 * QN] __attribute__((aligned(4)));
static uint16_t nextAvail;
static uint32_t common, notify, mult;

static uint32_t cmd[64];
static uint32_t resp[64];

static void hdr(uint32_t type, uint32_t flags, uint64_t fence, uint32_t ctx, uint32_t ring) {
    for (int i = 0; i < 64; i++) cmd[i] = 0;
    cmd[0] = type; cmd[1] = flags; cmd[2] = (uint32_t)fence; cmd[3] = (uint32_t)(fence >> 32); cmd[4] = ctx;
    cmd[5] = ring;
}
// Post cmd (n bytes) and a reply buffer; wait for the reply (a fenced one
// comes back only when the renderer reaches the fence).
static uint32_t send(unsigned n, unsigned rn, int* waited) {
    for (unsigned i = 0; i < rn / 4; i++) resp[i] = 0xdeadbeef;
    unsigned d = (nextAvail * 2) % QN;
    desc[d] = (struct desc){(uintptr_t)cmd, n, 1, (uint16_t)(d + 1)};
    desc[d + 1] = (struct desc){(uintptr_t)resp, rn, 2, 0};
    uint16_t want = (uint16_t)(((volatile uint16_t*)used)[1] + 1);
    avail[2 + nextAvail % QN] = (uint16_t)d;
    __asm__ volatile("fence" ::: "memory");
    avail[1] = ++nextAvail;
    __asm__ volatile("fence" ::: "memory");
    REG32(notify + R16(common + 0x1e) * mult) = 0;
    int spins = 0;
    while (((volatile uint16_t*)used)[1] != want && spins < 200000000) spins++;
    check("a reply", ((volatile uint16_t*)used)[1] == want);
    if (waited) *waited = spins;
    return resp[0];
}

int main(int hart) {
    (void)hart;
    check("virtio-gpu at 01.0", REG32(CFG(1, 0)) == 0x10501af4u);
    // BAR0: 16 KiB of registers; BAR2: the region, 1 MiB, 64-bit prefetchable.
    REG32(CFG(1, 0x10)) = WIN; REG32(CFG(1, 0x14)) = 0;
    REG32(CFG(1, 0x18)) = 0xffffffffu; REG32(CFG(1, 0x1c)) = 0xffffffffu;
    check("BAR2 sizes as 1 MiB, 64-bit, prefetchable", REG32(CFG(1, 0x18)) == 0xfff0000cu && REG32(CFG(1, 0x1c)) == 0xffffffffu);
    REG32(CFG(1, 0x18)) = (uint32_t)SHM; REG32(CFG(1, 0x1c)) = (uint32_t)(SHM >> 32);
    REG32(CFG(1, 0x04)) = 0x6;
    int shm = 0;
    for (uint32_t c = REG8(CFG(1, 0x34)); c; c = REG8(CFG(1, c + 1))) {
        if (REG8(CFG(1, c)) != 0x09) continue;
        uint32_t type = REG8(CFG(1, c + 3)), off = REG32(CFG(1, c + 8));
        if (type == 1) common = WIN + off;
        if (type == 2) { notify = WIN + off; mult = REG32(CFG(1, c + 16)); }
        if (type == 8) {
            shm = 1;
            check("the region is shmid 1 (host visible) in BAR2", REG8(CFG(1, c + 4)) == 2 && REG8(CFG(1, c + 5)) == 1);
            check("at offset 0, 1 MiB long", off == 0 && REG32(CFG(1, c + 12)) == 0x100000u && REG32(CFG(1, c + 20)) == 0);
            check("its capability is 24 bytes", REG8(CFG(1, c + 2)) == 24);
        }
    }
    check("a shared memory capability", shm);
    REG8(common + 0x14) = 1 | 2;
    REG32(common + 0x00) = 0;
    uint32_t f = REG32(common + 0x04);
    check("VIRGL, RESOURCE_BLOB and CONTEXT_INIT offered", (f & 0x19) == 0x19);
    REG32(common + 0x08) = 0; REG32(common + 0x0c) = 0x19;
    REG32(common + 0x08) = 1; REG32(common + 0x0c) = 1;
    REG8(common + 0x14) = 1 | 2 | 8;
    R16(common + 0x16) = 0;
    R16(common + 0x18) = QN;
    REG32(common + 0x20) = (uint32_t)(uintptr_t)desc; REG32(common + 0x24) = 0;
    REG32(common + 0x28) = (uint32_t)(uintptr_t)avail; REG32(common + 0x2c) = 0;
    REG32(common + 0x30) = (uint32_t)(uintptr_t)used; REG32(common + 0x34) = 0;
    R16(common + 0x1c) = 1;
    REG8(common + 0x14) = 1 | 2 | 8 | 4;
    // num_capsets is the fourth word of the device configuration.
    uint32_t devcfg = 0;
    for (uint32_t c = REG8(CFG(1, 0x34)); c; c = REG8(CFG(1, c + 1)))
        if (REG8(CFG(1, c)) == 0x09 && REG8(CFG(1, c + 3)) == 4) devcfg = WIN + REG32(CFG(1, c + 8));
    check("one capability set", REG32(devcfg + 12) == 1);

    hdr(0x0108, 0, 0, 0, 0);  // GET_CAPSET_INFO 0
    check("capset info", send(32, 40, 0) == 0x1102 && resp[6] == 3 && resp[7] == 1 && resp[8] == 8);
    hdr(0x0109, 0, 0, 0, 0); cmd[6] = 3; cmd[7] = 1;  // GET_CAPSET 3 v1
    check("capset", send(32, 32, 0) == 0x1103 && resp[6] == 0x454b4146u && resp[7] == 0x53504143u);  // "FAKECAPS"
    hdr(0x0200, 0, 0, 1, 0); cmd[6] = 4; cmd[7] = 3; cmd[8] = 0x74736574;  // CTX_CREATE 1, capset 3, "test"
    check("a context", send(24 + 72, 24, 0) == 0x1100);
    hdr(0x0200, 0, 0, 1, 0); cmd[7] = 3;
    check("not twice", send(24 + 72, 24, 0) == 0x1204);

    // A blob of 2 pages, mapped at 64 KiB in the region.
    hdr(0x010c, 0, 0, 1, 0);  // RESOURCE_CREATE_BLOB 5: HOST3D, mappable
    cmd[6] = 5; cmd[7] = 2; cmd[8] = 1; cmd[9] = 0; cmd[10] = 1; cmd[12] = 8192;
    check("a blob", send(56, 24, 0) == 0x1100);
    volatile uint32_t* m = (volatile uint32_t*)(uintptr_t)(SHM + 0x10000);
    check("the region is empty before the map", m[0] == 0);
    hdr(0x0208, 0, 0, 1, 0); cmd[6] = 5; cmd[8] = 0x10000;  // RESOURCE_MAP_BLOB
    check("mapped, cached", send(40, 32, 0) == 0x1106 && resp[6] == 1);
    check("the guest sees the renderer's memory", m[0] == 0xb10b0000u && m[2047] == 0xb10b07ffu);
    hdr(0x0207, 0, 0, 1, 0); cmd[6] = 8; cmd[8] = 1; cmd[9] = 0xc0ffee;  // SUBMIT_3D {1, x}: the renderer writes
    check("submit", send(40, 24, 0) == 0x1100);
    check("the renderer's write is seen", m[0] == 0xc0ffee);
    m[0] = 0x5eed;
    hdr(0x0207, 0, 0, 1, 0); cmd[6] = 8; cmd[8] = 2; cmd[9] = 0x5eed;  // SUBMIT_3D {2, x}: the renderer reads
    check("the guest's write is seen", send(40, 24, 0) == 0x1100);
    hdr(0x0207, 0, 0, 1, 0); cmd[6] = 8; cmd[8] = 2; cmd[9] = 0x1;
    check("a wrong value is not", send(40, 24, 0) == 0x1205);

    // A fenced command: its reply waits for the renderer's fence (on ring 2
    // of context 1), and carries the fence back.
    int waited = 0;
    hdr(0x0207, 1 | 2, 77, 1, 2); cmd[6] = 8;
    check("fenced submit", send(40, 24, &waited) == 0x1100);
    check("the reply carries the fence", resp[1] == 3 && resp[2] == 77 && resp[4] == 1 && (resp[5] & 0xff) == 2);
    check("and came after the fence", waited > 0);

    hdr(0x0209, 0, 0, 1, 0); cmd[6] = 5;  // RESOURCE_UNMAP_BLOB
    check("unmapped", send(32, 24, 0) == 0x1100);
    check("the region is empty again", m[0] == 0);
    hdr(0x0209, 0, 0, 1, 0); cmd[6] = 5;
    check("not twice", send(32, 24, 0) == 0x1203);

    // A 3D resource (B8G8R8X8, 64 x 32) on the scanout.
    hdr(0x0204, 0, 0, 0, 0);
    cmd[6] = 9; cmd[7] = 2; cmd[8] = 2; cmd[9] = 2; cmd[10] = 64; cmd[11] = 32; cmd[12] = 1; cmd[13] = 1;
    check("a 3D resource", send(72, 24, 0) == 0x1100);
    hdr(0x0202, 0, 0, 1, 0); cmd[6] = 9;
    check("attached to the context", send(32, 24, 0) == 0x1100);
    hdr(0x0103, 0, 0, 0, 0); cmd[8] = 64; cmd[9] = 32; cmd[10] = 0; cmd[11] = 9;  // SET_SCANOUT
    check("on the scanout", send(48, 24, 0) == 0x1100);
    hdr(0x0104, 0, 0, 0, 0); cmd[8] = 64; cmd[9] = 32; cmd[10] = 9;  // RESOURCE_FLUSH
    check("flushed", send(48, 24, 0) == 0x1100);
    hdr(0x0201, 0, 0, 1, 0);  // CTX_DESTROY
    check("context gone", send(24, 24, 0) == 0x1100);
    if (!fails) puts_("gpu3d: all checks passed\n");
    return fails;
}
