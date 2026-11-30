// x86pci.hpp - PCI on mvplat's x86-64 PC, written from the PCI Local Bus
// 3.0 and PCI Express Base specifications: configuration space through
// ports 0xcf8 / 0xcfc (configuration mechanism #1) and through memory
// (ECAM, 256 MiB at 0xe0000000), base address registers with sizing, the
// command register's enables, INTx (by the swizzle the DSDT's _PRT gives, on
// I/O APIC inputs 16..23) and MSI. Devices answer through the windows their
// BARs are assigned in: 32-bit memory below 4 GiB, 64-bit memory above the
// RAM and I/O ports 0xc000..0xffff.
//
// The host bridge and the LPC bridge have the register layout of a Q35
// chipset (the PCIEXBAR, PAM and PMBASE registers of the Intel 3 Series
// Express chipset and I/O Controller Hub 9 datasheets) and its IDs, which
// firmware written for virtual machines (EDK2's OVMF) recognizes; the
// processor stays the vendor-neutral one of x86.hpp.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

#include "bus.hpp"

namespace vp {
namespace x86 {

class Machine;

// One PCI function: 4 KiB of configuration space, with the writable bits in
// a mask.
struct PciFn {
    uint8_t cfg[4096] = {};
    uint8_t wm[4096] = {};  // bits software may write
    unsigned dev = 0, fn = 0;
    struct Bar { uint64_t size = 0; bool io = false, m64 = false; };
    Bar bar[6];
    Platform* p = nullptr;  // for DMA
    std::function<void(PciFn&)> intxChanged;
    std::function<void(uint64_t, uint32_t)> msiSend;
    std::string name;
    bool line = false;  // INTx asserted by the device
    unsigned msiAt = 0;

    virtual ~PciFn() = default;
    uint16_t r16(unsigned o) const { return (uint16_t)(cfg[o] | cfg[o + 1] << 8); }
    uint32_t r32(unsigned o) const { uint32_t v; memcpy(&v, &cfg[o], 4); return v; }
    void w16(unsigned o, uint16_t v) { memcpy(&cfg[o], &v, 2); }
    void w32(unsigned o, uint32_t v) { memcpy(&cfg[o], &v, 4); }
    void ids(uint16_t vendor, uint16_t device, uint32_t cls, uint8_t rev = 0, uint16_t subVendor = 0, uint16_t subId = 0) {
        w16(0, vendor);
        w16(2, device);
        cfg[8] = rev;
        cfg[9] = (uint8_t)cls; cfg[10] = (uint8_t)(cls >> 8); cfg[11] = (uint8_t)(cls >> 16);
        w16(0x2c, subVendor);
        w16(0x2e, subId);
        wm[4] = 0x47;   // I/O, memory, bus master, parity error response
        wm[5] = 0x05;   // SERR#, INTx disable
        wm[0x0c] = 0xff;  // cache line size
        wm[0x0d] = 0xff;  // latency timer
        wm[0x3c] = 0xff;  // interrupt line
    }
    // BAR i: a power-of-two size; I/O, 32-bit or 64-bit memory.
    void addBar(unsigned i, uint64_t size, bool io, bool m64 = false, bool pref = false) {
        bar[i] = {size, io, m64};
        const unsigned o = 0x10 + 4 * i;
        if (io) {
            w32(o, 1);
            const uint32_t m = (uint32_t)~(size - 1) & 0xfffc;
            memcpy(&wm[o], &m, 4);
        } else {
            w32(o, (m64 ? 4u : 0u) | (pref ? 8u : 0u));
            const uint64_t m = ~(size - 1) & ~0xfull;
            const uint32_t lo = (uint32_t)m, hi = m64 ? (uint32_t)(m >> 32) : 0;
            memcpy(&wm[o], &lo, 4);
            if (m64) memcpy(&wm[o + 4], &hi, 4);
        }
    }
    // A capability at `at` (linked in front of the list).
    void addCap(unsigned at, uint8_t id) {
        cfg[at] = id;
        cfg[at + 1] = cfg[0x34];
        cfg[0x34] = (uint8_t)at;
        cfg[6] |= 0x10;
    }
    // MSI with a 64-bit address (PCI 3.0, 6.8.1), one vector.
    void addMsi(unsigned at) {
        addCap(at, 0x05);
        w16(at + 2, 0x0080);
        wm[at + 2] = 0x01;  // MSI enable (one message: MME stays 0)
        for (unsigned i = 4; i < 14; i++) wm[at + i] = 0xff;
        wm[at + 4] &= 0xfc;
        msiAt = at;
    }
    uint64_t barBase(unsigned i) const {
        if (!bar[i].size) return 0;
        const unsigned o = 0x10 + 4 * i;
        if (bar[i].io) return r32(o) & 0xfffc;
        uint64_t b = r32(o) & ~0xfu;
        if (bar[i].m64) b |= (uint64_t)r32(o + 4) << 32;
        return b;
    }
    bool ioOn() const { return cfg[4] & 1; }
    bool memOn() const { return cfg[4] & 2; }
    bool master() const { return cfg[4] & 4; }
    bool msiOn() const { return msiAt && (cfg[msiAt + 2] & 1); }

    virtual uint32_t cfgRead(unsigned off, unsigned n) {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; i++) v |= (uint32_t)cfgByte(off + i) << 8 * i;
        return v;
    }
    virtual uint8_t cfgByte(unsigned r) const {
        if (r == 6) return (uint8_t)((cfg[6] & ~0x08) | (line && !msiOn() ? 0x08 : 0));  // interrupt status
        return cfg[r];
    }
    virtual void cfgWrite(unsigned off, unsigned n, uint32_t v) {
        const bool wasCmd = off <= 5 && off + n > 4;
        for (unsigned i = 0; i < n && off + i < 4096; i++) {
            const uint8_t m = wm[off + i], b = (uint8_t)(v >> 8 * i);
            cfg[off + i] = (uint8_t)((cfg[off + i] & ~m) | (b & m));
        }
        written(off, n);
        if (wasCmd && intxChanged) intxChanged(*this);
    }
    virtual void written(unsigned, unsigned) {}
    // A BAR access, at offset `off` into BAR i.
    virtual Acc barRead(unsigned, uint64_t, unsigned, uint64_t& v) { v = ~0ull; return Acc::Ok; }
    virtual Acc barWrite(unsigned, uint64_t, unsigned, uint64_t) { return Acc::Ok; }
    virtual void advance(uint64_t) {}
    virtual uint64_t nextEventPs(uint64_t) const { return UINT64_MAX; }
    virtual bool live() const { return false; }
    virtual void start() {}
    virtual void finish() {}
    // A system reset: the configuration space as it was at the start (BARs
    // unassigned, decoding off, MSI off), then the function's own state.
    std::vector<uint8_t> cfg0;
    virtual void resetFn() {}
    void resetAll() {
        if (cfg0.size() == sizeof cfg) memcpy(cfg, cfg0.data(), sizeof cfg);
        if (line) { line = false; if (intxChanged) intxChanged(*this); }
        resetFn();
    }

    // The device's interrupt: MSI on a rising edge when enabled, else INTx.
    void irq(bool level) {
        const bool was = line;
        line = level;
        if (msiOn()) {
            if (level && !was && master() && msiSend) {
                const uint64_t a = (uint64_t)r32(msiAt + 8) << 32 | r32(msiAt + 4);
                msiSend(a, r16(msiAt + 12));
            }
            return;
        }
        if (intxChanged) intxChanged(*this);
    }
    bool intxOut() const { return line && !msiOn() && !(cfg[5] & 0x04) && cfg[0x3d]; }

    // DMA (bus master) to and from guest memory.
    bool dmaRead(uint64_t a, void* dst, size_t n) {
        if (!p) return false;
        if (uint8_t* s = p->memSpan(a, n, false)) { memcpy(dst, s, n); return true; }
        uint8_t* d = (uint8_t*)dst;
        for (size_t i = 0; i < n; i++) if (!p->masterRead(a + i, d[i], nullptr)) d[i] = 0xff;
        return true;
    }
    bool dmaWrite(uint64_t a, const void* src, size_t n) {
        if (!p) return false;
        if (uint8_t* s = p->memSpan(a, n, true)) { memcpy(s, src, n); return true; }
        const uint8_t* d = (const uint8_t*)src;
        for (size_t i = 0; i < n; i++) p->masterWrite(a + i, d[i], nullptr);
        return true;
    }
};

// The Q35 host bridge (00.0): PCIEXBAR at 0x60, the PAM registers, SMRAM.
// ECAM stays at 0xe0000000 whatever PCIEXBAR says (firmware sets that).
struct Q35Host : PciFn {
    Q35Host() {
        name = "host-bridge";
        ids(0x8086, 0x29c0, 0x060000, 0, 0x1af4, 0x1100);
        cfg[0x0e] = 0;
        for (unsigned r = 0x40; r < 0x100; r++) wm[r] = 0xff;
        w32(0x60, 0xe0000000u | 1);  // PCIEXBAR: 256 MiB, enabled
    }
};

// The LPC bridge (1f.0): PMBASE (0x40, the ACPI block, kept at 0x600),
// ACPI_CNTL, the PIRQ routing registers, RCBA. Multi-function, as on Q35.
struct Q35Lpc : PciFn {
    Q35Lpc() {
        name = "lpc";
        ids(0x8086, 0x2918, 0x060100, 2, 0x1af4, 0x1100);
        cfg[0x0e] = 0x80;
        for (unsigned r = 0x40; r < 0x100; r++) wm[r] = 0xff;
        w32(0x40, 0x601);
        wm[0x40] = 0x80;  // PMBASE: bits 15..7; bit 0 reads 1 (I/O)
        cfg[0x44] = 0x80;  // ACPI enabled
        for (unsigned r = 0x60; r < 0x64; r++) cfg[r] = 0x80;  // PIRQA..D: not routed
        for (unsigned r = 0x68; r < 0x6c; r++) cfg[r] = 0x80;  // PIRQE..H
    }
};

class PciHost {
public:
    static constexpr uint64_t ECAM = 0xe0000000, ECAM_SIZE = 256ull << 20;
    std::vector<std::unique_ptr<PciFn>> fns;
    std::function<void(unsigned gsi, bool)> setGsi;
    std::function<void(uint64_t, uint32_t)> msi;
    std::function<void()> reset;
    uint32_t addr = 0;   // 0xcf8
    uint8_t rcr = 0;     // 0xcf9

    PciFn* add(std::unique_ptr<PciFn> f, unsigned dev, unsigned fn = 0) {
        f->dev = dev;
        f->fn = fn;
        f->intxChanged = [this](PciFn&) { driveIntx(); };
        f->msiSend = [this](uint64_t a, uint32_t d) { if (msi) msi(a, d); };
        fns.push_back(std::move(f));
        return fns.back().get();
    }
    PciFn* at(unsigned bus, unsigned dev, unsigned fn) const {
        if (bus != 0) return nullptr;
        for (auto& f : fns) if (f->dev == dev && f->fn == fn) return f.get();
        return nullptr;
    }
    // The input of INTx `pin` (1 = INTA) of device `dev`: the DSDT's _PRT.
    static unsigned gsiOf(unsigned dev, unsigned pin) { return 16 + ((dev + pin - 1) & 3); }
    void driveIntx() {
        bool lv[4] = {};
        for (auto& f : fns) if (f->intxOut()) lv[(f->dev + f->cfg[0x3d] - 1) & 3] = true;
        for (unsigned i = 0; i < 4; i++)
            if (lv[i] != gsiLevel_[i]) { gsiLevel_[i] = lv[i]; if (setGsi) setGsi(16 + i, lv[i]); }
    }
    uint32_t cfgRead(unsigned bus, unsigned dev, unsigned fn, unsigned off, unsigned n) {
        PciFn* f = at(bus, dev, fn);
        if (!f) return n == 4 ? 0xffffffffu : (1u << 8 * n) - 1;
        return f->cfgRead(off, n);
    }
    void cfgWrite(unsigned bus, unsigned dev, unsigned fn, unsigned off, unsigned n, uint32_t v) {
        if (PciFn* f = at(bus, dev, fn)) f->cfgWrite(off, n, v);
    }
    // A memory or I/O access in a window: the function whose enabled BAR
    // holds it.
    bool find(uint64_t a, bool io, PciFn*& f, unsigned& bi, uint64_t& off) {
        if (last_ && hit(last_, lastBar_, a, io, off)) { f = last_; bi = lastBar_; return true; }
        for (auto& fp : fns)
            for (unsigned i = 0; i < 6; i++)
                if (hit(fp.get(), i, a, io, off)) { f = last_ = fp.get(); bi = lastBar_ = i; return true; }
        return false;
    }

    // ports 0xcf8..0xcff, with 0xcf9 (reset control) inside
    struct CfgPort : Device {
        PciHost* h = nullptr;
        CfgPort() { type = "pci-cfg"; size = 8; }
        Acc read(uint64_t off, unsigned n, uint64_t& v, const Who&) override {
            v = ~0ull >> (64 - 8 * n);
            if (off == 0 && n == 4) v = h->addr;
            else if (off == 1 && n == 1) v = h->rcr;
            else if (off >= 4 && (h->addr >> 31))
                v = h->cfgRead(h->addr >> 16 & 0xff, h->addr >> 11 & 0x1f, h->addr >> 8 & 7, (h->addr & 0xfc) + (unsigned)(off - 4), n);
            return Acc::Ok;
        }
        Acc write(uint64_t off, unsigned n, uint64_t v, const Who&) override {
            if (off == 0 && n == 4) h->addr = (uint32_t)v & 0x80fffffc;
            else if (off == 1 && n == 1) {
                if ((v & 4) && !(h->rcr & 4) && h->reset) h->reset();
                h->rcr = (uint8_t)(v & 0x0a);
            } else if (off >= 4 && (h->addr >> 31))
                h->cfgWrite(h->addr >> 16 & 0xff, h->addr >> 11 & 0x1f, h->addr >> 8 & 7, (h->addr & 0xfc) + (unsigned)(off - 4), n, (uint32_t)v);
            return Acc::Ok;
        }
    };
    // ECAM: bus << 20 | device << 15 | function << 12 | register
    struct Ecam : Device {
        PciHost* h = nullptr;
        Ecam() { type = "pci-ecam"; base = ECAM; size = ECAM_SIZE; }
        Acc read(uint64_t off, unsigned n, uint64_t& v, const Who&) override {
            if (n == 8) {
                v = h->cfgRead((unsigned)(off >> 20), off >> 15 & 0x1f, off >> 12 & 7, off & 0xfff, 4);
                v |= (uint64_t)h->cfgRead((unsigned)(off >> 20), off >> 15 & 0x1f, off >> 12 & 7, (off & 0xfff) + 4, 4) << 32;
            } else v = h->cfgRead((unsigned)(off >> 20), off >> 15 & 0x1f, off >> 12 & 7, off & 0xfff, n);
            return Acc::Ok;
        }
        Acc write(uint64_t off, unsigned n, uint64_t v, const Who&) override {
            if (n == 8) {
                h->cfgWrite((unsigned)(off >> 20), off >> 15 & 0x1f, off >> 12 & 7, off & 0xfff, 4, (uint32_t)v);
                h->cfgWrite((unsigned)(off >> 20), off >> 15 & 0x1f, off >> 12 & 7, (off & 0xfff) + 4, 4, (uint32_t)(v >> 32));
            } else h->cfgWrite((unsigned)(off >> 20), off >> 15 & 0x1f, off >> 12 & 7, off & 0xfff, n, (uint32_t)v);
            return Acc::Ok;
        }
    };
    // A window BARs are assigned in (memory, or I/O ports with `io`).
    struct Window : Device {
        PciHost* h = nullptr;
        bool io = false;
        Window() { type = "pci-window"; }
        Acc read(uint64_t off, unsigned n, uint64_t& v, const Who&) override {
            PciFn* f;
            unsigned i;
            uint64_t o;
            if (!h->find(base + off, io, f, i, o)) { v = ~0ull >> (64 - 8 * n); return Acc::Ok; }
            return f->barRead(i, o, n, v);
        }
        Acc write(uint64_t off, unsigned n, uint64_t v, const Who&) override {
            PciFn* f;
            unsigned i;
            uint64_t o;
            if (!h->find(base + off, io, f, i, o)) return Acc::Ok;
            return f->barWrite(i, o, n, v);
        }
        void advance(uint64_t now) override { if (primary) for (auto& f : h->fns) f->advance(now); }
        uint64_t nextEventPs(uint64_t now) const override {
            uint64_t t = UINT64_MAX;
            if (primary) for (auto& f : h->fns) t = std::min(t, f->nextEventPs(now));
            return t;
        }
        bool live() const override {
            bool l = false;
            if (primary) for (auto& f : h->fns) l |= f->live();
            return l;
        }
        void start() override {
            if (primary)
                for (auto& f : h->fns) { f->cfg0.assign(f->cfg, f->cfg + sizeof f->cfg); f->start(); }
        }
        void reset() override {
            if (!primary) return;
            h->addr = 0;
            h->rcr = 0;
            for (auto& f : h->fns) f->resetAll();
        }
        void finish() override { if (primary) for (auto& f : h->fns) f->finish(); }
        bool primary = false;  // the one that passes time on to the functions
    };

private:
    static bool hit(PciFn* f, unsigned i, uint64_t a, bool io, uint64_t& off) {
        const PciFn::Bar& b = f->bar[i];
        if (!b.size || b.io != io || !(io ? f->ioOn() : f->memOn())) return false;
        const uint64_t base = f->barBase(i);
        if (!base || a < base || a - base >= b.size) return false;
        off = a - base;
        return true;
    }
    PciFn* last_ = nullptr;
    unsigned lastBar_ = 0;
    bool gsiLevel_[4] = {};
};

}  // namespace x86
}  // namespace vp
