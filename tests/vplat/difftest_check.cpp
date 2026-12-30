// difftest_check.cpp - drives a DiffTest reference library the way DiffTest
// does, for the test of libmvplat_ref.so (src/vp/difftest_ref.cpp).
//
//   difftest_check [-fp] [-other LIB] [-max N] LIB prog.elf
//
// Loads the program into LIB's memory through difftest_memcpy, starts at its
// entry, and steps one instruction at a time with difftest_exec until the
// program writes tohost; exits 0 if it wrote 1 (passed). -fp uses the
// register block with floating point (difftest_init_v2's size says which).
// With -other LIB2 (another reference, Spike's say) both run in lockstep
// from the same state and their registers are compared after every
// instruction, as DiffTest compares the design with its reference.
// Where the design would take an interrupt (one pending in mip, enabled in
// mie and allowed by the mode and mstatus), the driver stands in for it and
// calls difftest_raise_intr instead of difftest_exec, as DiffTest does when
// the design takes one.
#include <dlfcn.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "vp/elf.hpp"

namespace {

struct Lib {
    void* h = nullptr;
    void (*init_v2)(unsigned) = nullptr;
    void (*init)(int) = nullptr;
    void (*memcpy_)(uint64_t, void*, size_t, bool) = nullptr;
    void (*regcpy)(void*, bool, bool) = nullptr;
    void (*exec)(uint64_t) = nullptr;
    void (*raise_intr)(uint64_t) = nullptr;
    void (*set_ramsize)(size_t) = nullptr;
    void open(const char* path) {
        h = dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
        if (!h) { fprintf(stderr, "difftest_check: %s\n", dlerror()); exit(2); }
        auto need = [&](const char* n) {
            void* f = dlsym(h, n);
            if (!f) { fprintf(stderr, "difftest_check: %s has no %s\n", path, n); exit(2); }
            return f;
        };
        init_v2 = (void (*)(unsigned))dlsym(h, "difftest_init_v2");
        init = (void (*)(int))need("difftest_init");
        memcpy_ = (void (*)(uint64_t, void*, size_t, bool))need("difftest_memcpy");
        regcpy = (void (*)(void*, bool, bool))need("difftest_regcpy");
        exec = (void (*)(uint64_t))need("difftest_exec");
        raise_intr = (void (*)(uint64_t))need("difftest_raise_intr");
        set_ramsize = (void (*)(size_t))dlsym(h, "difftest_set_ramsize");
    }
};

const char* const XNAMES[32] = {"$0", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0",
                                "a1", "a2", "a3", "a4", "a5", "a6", "a7", "s2", "s3", "s4", "s5",
                                "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
const char* const CNAMES[18] = {"priv",  "mstatus", "sstatus", "mepc",   "sepc",     "mtval",
                                "stval", "mtvec",   "stvec",   "mcause", "scause",   "satp",
                                "mip",   "mie",     "mscratch", "sscratch", "mideleg", "medeleg"};

std::string name(unsigned i, bool fp) {
    if (i < 32) return XNAMES[i];
    if (fp && i < 64) return "f" + std::to_string(i - 32);
    unsigned c = i - (fp ? 64 : 32);
    if (c < 18) return CNAMES[c];
    if (c == 18) return "pc";
    return "fcsr";
}

// The interrupt the design takes in this state, or -1: the highest priority
// one pending and enabled (privileged spec 3.1.9), in M unless delegated.
int interrupt(const std::vector<uint64_t>& r, unsigned csr) {
    const uint64_t priv = r[csr], mstatus = r[csr + 1], mip = r[csr + 12], mie = r[csr + 13],
                   mideleg = r[csr + 16];
    const uint64_t pend = mip & mie;
    if (!pend) return -1;
    const bool mOn = priv < 3 || (mstatus & 8), sOn = priv < 1 || (priv == 1 && (mstatus & 2));
    for (int c : {11, 3, 7, 9, 1, 5}) {
        if (!((pend >> c) & 1)) continue;
        if ((mideleg >> c) & 1 ? sOn : mOn) return c;
    }
    return -1;
}

}  // namespace

int main(int argc, char** argv) {
    bool fp = false;
    const char* other = nullptr;
    uint64_t max = 50000000;
    std::vector<const char*> pos;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "-fp") fp = true;
        else if (a == "-other" && i + 1 < argc) other = argv[++i];
        else if (a == "-max" && i + 1 < argc) max = strtoull(argv[++i], nullptr, 0);
        else pos.push_back(argv[i]);
    }
    if (pos.size() != 2) {
        fprintf(stderr, "usage: difftest_check [-fp] [-other LIB] [-max N] LIB prog.elf\n");
        return 2;
    }
    const unsigned words = fp ? 32 + 32 + 18 + 1 + 1 : 32 + 18 + 1;
    const unsigned pcIndex = fp ? 82 : 50;
    vp::Elf elf = vp::readElf(pos[1]);
    auto it = elf.syms.find("tohost");
    if (it == elf.syms.end()) { fprintf(stderr, "difftest_check: %s has no tohost\n", pos[1]); return 2; }
    const uint64_t tohost = it->second;

    std::vector<Lib> libs(other ? 2 : 1);
    libs[0].open(pos[0]);
    if (other) libs[1].open(other);
    for (Lib& l : libs) {
        if (l.set_ramsize) l.set_ramsize(256ull << 20);
        if (l.init_v2) l.init_v2(words * 8);
        else l.init(0);
        for (auto& s : elf.segs) l.memcpy_(s.addr, s.data.data(), s.data.size(), true);
    }
    std::vector<uint64_t> a(words), b(words);
    libs[0].regcpy(a.data(), false, false);
    a[pcIndex] = elf.entry;
    for (Lib& l : libs) l.regcpy(a.data(), true, false);

    uint64_t prevPc = elf.entry;
    const unsigned csr = fp ? 64 : 32;
    for (uint64_t n = 0; n < max; n++) {
        libs[0].regcpy(a.data(), false, false);
        const int irq = interrupt(a, csr);
        for (Lib& l : libs) {
            if (irq >= 0) l.raise_intr((uint64_t)irq | 1ull << 63);
            else l.exec(1);
        }
        if (other) {
            libs[0].regcpy(a.data(), false, false);
            libs[1].regcpy(b.data(), false, false);
            if (a != b) {
                printf("difftest_check: after instruction %llu (at 0x%llx) the references differ:\n",
                       (unsigned long long)n + 1, (unsigned long long)prevPc);
                for (unsigned i = 0; i < words; i++)
                    if (a[i] != b[i])
                        printf("  %-9s 0x%016llx  other 0x%016llx\n", name(i, fp).c_str(), (unsigned long long)a[i],
                               (unsigned long long)b[i]);
                return 1;
            }
            prevPc = a[pcIndex];
        }
        uint64_t th = 0;
        libs[0].memcpy_(tohost, &th, 8, false);
        if (th) {
            printf("difftest_check: tohost %llu after %llu instructions%s\n", (unsigned long long)th,
                   (unsigned long long)n + 1, other ? ", the references agreed on every one" : "");
            return th == 1 ? 0 : 1;
        }
    }
    printf("difftest_check: no tohost after %llu instructions\n", (unsigned long long)max);
    return 1;
}
