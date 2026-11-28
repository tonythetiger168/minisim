// fakegfx.c - a stand-in for gfxstream's libgfxstream_backend.so with the
// same "stream_renderer" entry points, for testing mvplat's virtio-gpu 3D
// without a renderer or a Vulkan driver (tests/mvplat.sh builds it as a
// shared library; gpu3d.c drives it). It keeps what the device asks for and
// answers in ways the test can see:
//   capset 3, version 1, 8 bytes "FAKECAPS"
//   a fence is reached on another thread, a moment later
//   a blob is a memfd with a header page in front of its data (as lavapipe
//     has it), the data filled with 0xb10b0000 + word index; export_blob
//     gives the memfd
//   a command buffer is 32-bit words: {1, x} writes x to the first word of
//     resource 5's blob; {2, x} fails unless that word is x (so the guest's
//     writes are seen); anything else is accepted
//   transfer_read_iov of a resource fills the box with pixels 0x00RRGGBB,
//     red 0x40, green 4*y, blue 2*x (B8G8R8X8 bytes)
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

struct param { uint64_t key, value; };
struct fence { uint32_t flags; uint64_t fence_id; uint32_t ctx_id; uint8_t ring_idx; };
struct handle { int64_t os_handle; uint32_t handle_type; };
struct box { uint32_t x, y, z, w, h, d; };
struct create_blob { uint32_t blob_mem, blob_flags; uint64_t blob_id, size; };
struct command { uint32_t ctx_id, cmd_size; uint8_t* cmd; uint32_t n; void* f; };
typedef void (*fence_cb)(void*, struct fence*);

static fence_cb cb;
static void* user;
static int blobFd[64];
static uint64_t blobSize[64];
static uint8_t* blobMap[64];  // header page + data, kept mapped

int stream_renderer_init(struct param* p, uint64_t n) {
    for (uint64_t i = 0; i < n; i++) {
        if (p[i].key == 1) user = (void*)(uintptr_t)p[i].value;
        if (p[i].key == 3) cb = (fence_cb)(uintptr_t)p[i].value;
    }
    return cb ? 0 : -1;
}
void stream_renderer_teardown(void) {}
void stream_renderer_get_cap_set(uint32_t set, uint32_t* v, uint32_t* n) { *v = set == 3; *n = set == 3 ? 8 : 0; }
void stream_renderer_fill_caps(uint32_t set, uint32_t ver, void* caps) { (void)ver; if (set == 3) memcpy(caps, "FAKECAPS", 8); }
int stream_renderer_context_create(uint32_t ctx, uint32_t nlen, const char* name, uint32_t init) {
    (void)nlen; (void)name;
    return ctx == 1 && (init & 0xff) == 3 ? 0 : -1;
}
void stream_renderer_context_destroy(uint32_t ctx) { (void)ctx; }
int stream_renderer_resource_create(void* a, struct iovec* iov, uint32_t n) { (void)a; (void)iov; (void)n; return 0; }
void stream_renderer_resource_unref(uint32_t r) {
    if (r < 64 && blobFd[r] > 0) {
        close(blobFd[r]); blobFd[r] = 0;
        munmap(blobMap[r], blobSize[r] + 4096); blobMap[r] = 0;
    }
}
int stream_renderer_resource_attach_iov(int r, struct iovec* iov, int n) { (void)r; (void)iov; (void)n; return 0; }
void stream_renderer_resource_detach_iov(int r, struct iovec** iov, int* n) { (void)r; *iov = 0; *n = 0; }
void stream_renderer_ctx_attach_resource(int c, int r) { (void)c; (void)r; }
void stream_renderer_ctx_detach_resource(int c, int r) { (void)c; (void)r; }
int stream_renderer_transfer_write_iov(uint32_t h, uint32_t c, int l, uint32_t s, uint32_t ls, struct box* b, uint64_t o,
                                       struct iovec* iov, unsigned n) {
    (void)h; (void)c; (void)l; (void)s; (void)ls; (void)b; (void)o; (void)iov; (void)n;
    return 0;
}
int stream_renderer_transfer_read_iov(uint32_t h, uint32_t c, uint32_t l, uint32_t stride, uint32_t ls, struct box* b,
                                      uint64_t o, struct iovec* iov, int n) {
    (void)h; (void)c; (void)l; (void)ls; (void)o;
    if (!iov || n != 1 || !stride) return 0;  // into the guest's backing: nothing to show
    for (uint32_t y = b->y; y < b->y + b->h; y++)
        for (uint32_t x = b->x; x < b->x + b->w; x++) {
            uint64_t at = (uint64_t)y * stride + 4ull * x;
            if (at + 4 > iov->iov_len) continue;
            uint32_t v = 0x400000u | (4 * y) << 8 | (2 * x);
            memcpy((uint8_t*)iov->iov_base + at, &v, 4);
        }
    return 0;
}
static uint32_t* blobWords(uint32_t r, void** m) {
    *m = 0;
    if (r >= 64 || !blobMap[r]) return 0;
    return (uint32_t*)(blobMap[r] + 4096);
}
int stream_renderer_submit_cmd(struct command* c) {
    if (c->cmd_size < 8) return 0;
    uint32_t w[2];
    memcpy(w, c->cmd, 8);
    if (w[0] != 1 && w[0] != 2) return 0;
    void* m;
    uint32_t* p = blobWords(5, &m);
    if (!p) return -1;
    int r = 0;
    if (w[0] == 1) p[0] = w[1];
    else r = p[0] == w[1] ? 0 : -1;
    (void)m;
    return r;
}
int stream_renderer_create_blob(uint32_t ctx, uint32_t r, const struct create_blob* b, const struct iovec* iov,
                                uint32_t n, const struct handle* h) {
    (void)ctx; (void)iov; (void)n; (void)h;
    if (r >= 64 || !b->size) return -1;
    int fd = memfd_create("fakeblob", 0);
    if (fd < 0 || ftruncate(fd, (off_t)b->size + 4096 + 32)) return -1;
    blobFd[r] = fd; blobSize[r] = b->size;
    blobMap[r] = mmap(0, b->size + 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (blobMap[r] == MAP_FAILED) { blobMap[r] = 0; return -1; }
    memset(blobMap[r], 0xee, 4096);  // the header, which the guest must not see
    void* m;
    uint32_t* p = blobWords(r, &m);
    for (uint64_t i = 0; i < b->size / 4; i++) p[i] = 0xb10b0000u + (uint32_t)i;
    return 0;
}
int stream_renderer_export_blob(uint32_t r, struct handle* h) {
    if (r >= 64 || blobFd[r] <= 0) return -1;
    h->os_handle = dup(blobFd[r]);
    h->handle_type = 4;
    return 0;
}
int stream_renderer_resource_map(uint32_t r, void** hva, uint64_t* n) { (void)r; *hva = 0; *n = 0; return -1; }
int stream_renderer_resource_unmap(uint32_t r) { (void)r; return 0; }
int stream_renderer_resource_map_info(uint32_t r, uint32_t* info) { (void)r; *info = 1; return 0; }
void stream_renderer_flush(uint32_t r) { (void)r; }

static void* later(void* a) {
    struct fence* f = (struct fence*)a;
    struct timespec t = {0, 2000000};  // 2 ms
    nanosleep(&t, 0);
    cb(user, f);
    return 0;
}
int stream_renderer_create_fence(const struct fence* f) {
    static struct fence fs[256];
    static unsigned k;
    struct fence* c = &fs[k++ % 256];
    *c = *f;
    pthread_t t;
    if (pthread_create(&t, 0, later, c)) return -1;
    pthread_detach(t);
    return 0;
}
