// gfxstream.hpp - the host renderer behind virtio-gpu 3D: Google's gfxstream
// (github.com/google/gfxstream, Apache-2.0), the library Android's virtual
// devices (Cuttlefish, the Android Emulator) draw the guest's Vulkan and
// OpenGL ES with. It is loaded at run time (dlopen), never linked: mvplat
// builds and runs without it, and only a platform that asks for
// "renderer": "gfxstream" needs it. On a host without a GPU it draws through
// Mesa's lavapipe (a Vulkan driver on the CPU, MIT), which it finds as any
// Vulkan program does (the Vulkan loader, VK_ICD_FILENAMES).
//
// The interface is gfxstream's "stream_renderer" C API (its header
// virtio-gpu-gfxstream-renderer.h, version 0.1.2): one renderer per process,
// virtio-gpu resources, contexts, blobs and fences by number. Only the
// declarations this file needs are written here, by their published
// layouts.
#pragma once

#include <dlfcn.h>
#include <sys/uio.h>

#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <string>

namespace vp {
namespace gfx {

struct ResourceCreateArgs {
    uint32_t handle, target, format, bind, width, height, depth, array_size, last_level, nr_samples, flags;
};
struct Fence {
    uint32_t flags;  // FENCE_FLAG_*
    uint64_t fence_id;
    uint32_t ctx_id;
    uint8_t ring_idx;
};
struct Handle {
    int64_t os_handle;
    uint32_t handle_type;
};
struct Box { uint32_t x, y, z, w, h, d; };
struct CreateBlob {
    uint32_t blob_mem, blob_flags;
    uint64_t blob_id, size;
};
struct Command {
    uint32_t ctx_id, cmd_size;
    uint8_t* cmd;
    uint32_t num_in_fences;
    Handle* fences;
};
struct Param { uint64_t key, value; };
struct Debug { uint32_t debug_type; const char* message; };

enum : uint32_t {
    FENCE_FLAG = 1, FENCE_FLAG_RING_IDX = 2,
    HANDLE_MEM_OPAQUE_FD = 1, HANDLE_MEM_DMABUF = 2, HANDLE_MEM_SHM = 4,
    PARAM_USER_DATA = 1, PARAM_RENDERER_FLAGS = 2, PARAM_FENCE_CALLBACK = 3,
    PARAM_DEBUG_CALLBACK = 6, PARAM_RENDERER_FEATURES = 11,
    FLAGS_USE_EGL = 1 << 0, FLAGS_USE_SURFACELESS = 1 << 3, FLAGS_USE_GLES = 1 << 4,
    FLAGS_USE_VK = 1 << 5, FLAGS_USE_EXTERNAL_BLOB = 1 << 6,
};

using FenceCb = void (*)(void* user, Fence* f);
using DebugCb = void (*)(void* user, Debug* d);

// The entry points, looked up once.
struct Api {
    int (*init)(Param*, uint64_t);
    void (*teardown)();
    int (*resource_create)(ResourceCreateArgs*, iovec*, uint32_t);
    void (*resource_unref)(uint32_t);
    void (*context_destroy)(uint32_t);
    int (*submit_cmd)(Command*);
    int (*transfer_read_iov)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, Box*, uint64_t, iovec*, int);
    int (*transfer_write_iov)(uint32_t, uint32_t, int, uint32_t, uint32_t, Box*, uint64_t, iovec*, unsigned);
    void (*get_cap_set)(uint32_t, uint32_t*, uint32_t*);
    void (*fill_caps)(uint32_t, uint32_t, void*);
    int (*resource_attach_iov)(int, iovec*, int);
    void (*resource_detach_iov)(int, iovec**, int*);
    void (*ctx_attach_resource)(int, int);
    void (*ctx_detach_resource)(int, int);
    int (*create_blob)(uint32_t, uint32_t, const CreateBlob*, const iovec*, uint32_t, const Handle*);
    int (*export_blob)(uint32_t, Handle*);
    int (*resource_map)(uint32_t, void**, uint64_t*);
    int (*resource_unmap)(uint32_t);
    int (*context_create)(uint32_t, uint32_t, const char*, uint32_t);
    int (*create_fence)(const Fence*);
    int (*resource_map_info)(uint32_t, uint32_t*);
    void (*flush)(uint32_t);
};

// Load the library: `path`, or $MVPLAT_GFXSTREAM, or libgfxstream_backend.so
// from the library path. Throws with what to do when it is not there.
inline const Api& load(const std::string& path) {
    static std::mutex mu;
    static Api api{};
    static bool done = false;
    std::lock_guard<std::mutex> g(mu);
    if (done) return api;
    std::string p = path;
    if (p.empty()) { const char* e = getenv("MVPLAT_GFXSTREAM"); p = e && *e ? e : "libgfxstream_backend.so"; }
    void* h = dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h)
        throw std::runtime_error("virtio-gpu: cannot load the gfxstream renderer (" + std::string(dlerror()) +
                                 "); build it from github.com/google/gfxstream and give its "
                                 "libgfxstream_backend.so as \"renderer_lib\" or $MVPLAT_GFXSTREAM (docs/VPLAT.md)");
    auto sym = [&](const char* n, bool need = true) {
        void* s = dlsym(h, n);
        if (!s && need) throw std::runtime_error(std::string("virtio-gpu: ") + p + " has no " + n);
        return s;
    };
#define VP_GFX(f, ...) api.f = reinterpret_cast<decltype(api.f)>(sym("stream_renderer_" #f, ##__VA_ARGS__))
    VP_GFX(init); VP_GFX(teardown); VP_GFX(resource_create); VP_GFX(resource_unref);
    VP_GFX(context_destroy); VP_GFX(submit_cmd); VP_GFX(transfer_read_iov); VP_GFX(transfer_write_iov);
    VP_GFX(get_cap_set); VP_GFX(fill_caps); VP_GFX(resource_attach_iov); VP_GFX(resource_detach_iov);
    VP_GFX(ctx_attach_resource); VP_GFX(ctx_detach_resource); VP_GFX(create_blob); VP_GFX(export_blob);
    VP_GFX(resource_map); VP_GFX(resource_unmap); VP_GFX(context_create); VP_GFX(create_fence);
    VP_GFX(resource_map_info, false); VP_GFX(flush, false);
#undef VP_GFX
    done = true;
    return api;
}

}  // namespace gfx
}  // namespace vp
