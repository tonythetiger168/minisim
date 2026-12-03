// x86vga.hpp - the display of mvplat's x86-64 PC: a PCI display adapter
// with a linear framebuffer and the "DISPI" mode registers of the Bochs
// display interface (VBE_DISPI_*: resolution, depth, enable, virtual size,
// offsets, memory size), with the PCI IDs (1234:1111) and register BAR that
// firmware for virtual machines expects of it (EDK2's QemuVideoDxe gives
// a UEFI GOP on it, which operating systems then draw into):
//
//   BAR0  framebuffer, 16 MiB, prefetchable
//   BAR2  registers: 0x000 EDID (none: reads 0), 0x400 the VGA ports
//         0x3c0..0x3df (kept, no effect), 0x500 DISPI register i at 0x500 + 2i
//
// The image (32 bits per pixel, B G R X) goes to a PPM file at the end of
// the run (-screen) and, while it changes, every simulated second to
// PREFIX-<ms>.ppm (-frames).
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "x86pci.hpp"

namespace vp {
namespace x86 {

struct StdVga : PciFn {
    static constexpr uint32_t VRAM = 16u << 20;
    std::vector<uint8_t> vram = std::vector<uint8_t>(VRAM, 0);
    std::string screen, frames;
    uint64_t framePs = 1000000000000ull;

    StdVga() {
        name = "display";
        ids(0x1234, 0x1111, 0x030000, 2, 0x1af4, 0x1100);
        addBar(0, VRAM, false, false, true);
        addBar(2, 0x1000, false);
        resetFn();
    }
    void resetFn() override {
        memset(dispi_, 0, sizeof dispi_);
        dispi_[0] = 0xb0c5;
        dispi_[1] = 1024; dispi_[2] = 768; dispi_[3] = 32;
        dispi_[6] = 1024; dispi_[7] = 768;
        dispi_[0xa] = (uint16_t)(VRAM >> 16);
        dirty_++;
    }
    bool enabled() const { return dispi_[4] & 1; }
    unsigned width() const { return dispi_[1]; }
    unsigned height() const { return dispi_[2]; }
    uint64_t changes() const { return dirty_; }  // counts writes that may change the picture

    Acc barRead(unsigned i, uint64_t off, unsigned n, uint64_t& v) override {
        v = 0;
        if (i == 0) {
            if (off + n <= VRAM) memcpy(&v, &vram[off], n);
            return Acc::Ok;
        }
        if (off >= 0x400 && off < 0x420) { for (unsigned k = 0; k < n && off + k < 0x420; k++) v |= (uint64_t)vga_[off - 0x400 + k] << 8 * k; }
        else if (off >= 0x500 && off < 0x518) {
            const unsigned r = (unsigned)(off - 0x500) / 2;
            v = dispi_[r];
            if (n == 1 && (off & 1)) v >>= 8;
            if (n == 4 && r + 1 < 12) v |= (uint64_t)dispi_[r + 1] << 16;
        }
        return Acc::Ok;
    }
    Acc barWrite(unsigned i, uint64_t off, unsigned n, uint64_t v) override {
        if (i == 0) {
            if (off + n <= VRAM) { memcpy(&vram[off], &v, n); dirty_++; }
            return Acc::Ok;
        }
        if (off >= 0x400 && off < 0x420) { for (unsigned k = 0; k < n && off + k < 0x420; k++) vga_[off - 0x400 + k] = (uint8_t)(v >> 8 * k); }
        else if (off >= 0x500 && off < 0x518) {
            const unsigned r = (unsigned)(off - 0x500) / 2;
            setDispi(r, (uint16_t)v);
            if (n == 4 && r + 1 < 12) setDispi(r + 1, (uint16_t)(v >> 16));
        }
        return Acc::Ok;
    }

    // The visible picture as RGB rows (black while the adapter is off).
    std::vector<uint8_t> rgb(unsigned& w, unsigned& h) const {
        w = enabled() ? width() : 640;
        h = enabled() ? height() : 480;
        std::vector<uint8_t> o((size_t)w * h * 3, 0);
        if (!enabled() || dispi_[3] != 32) return o;
        const unsigned vw = dispi_[6] ? dispi_[6] : w;
        for (unsigned y = 0; y < h; y++)
            for (unsigned x = 0; x < w; x++) {
                const size_t s = (((size_t)(y + dispi_[9]) * vw) + x + dispi_[8]) * 4;
                if (s + 4 > VRAM) continue;
                uint8_t* d = &o[((size_t)y * w + x) * 3];
                d[0] = vram[s + 2]; d[1] = vram[s + 1]; d[2] = vram[s];
            }
        return o;
    }
    void writePpm(const std::string& path) const {
        unsigned w, h;
        std::vector<uint8_t> o = rgb(w, h);
        FILE* f = fopen(path.c_str(), "wb");
        if (!f) throw std::runtime_error("cannot write " + path);
        fprintf(f, "P6\n%u %u\n255\n", w, h);
        fwrite(o.data(), 1, o.size(), f);
        fclose(f);
    }
    void advance(uint64_t now) override {
        now_ = now;
        if (frames.empty() || now < nextFrame_) return;
        nextFrame_ = (now / framePs + 1) * framePs;
        frame(now);
    }
    uint64_t nextEventPs(uint64_t) const override { return frames.empty() ? UINT64_MAX : nextFrame_; }
    void finish() override {
        if (!screen.empty()) writePpm(screen);
        frame(now_);
    }

private:
    void setDispi(unsigned r, uint16_t v) {
        if (r == 0 || r == 0xa || r >= 12) return;  // ID, memory size: read-only
        if (r == 3 && v != 8 && v != 15 && v != 16 && v != 24 && v != 32) v = 32;
        dispi_[r] = v;
        if (r == 4 && (v & 1) && !(v & 0x80)) memset(vram.data(), 0, VRAM);  // enabling clears, unless NOCLEARMEM
        if (r == 1 && !(dispi_[4] & 1)) dispi_[6] = v;
        dirty_++;
    }
    void frame(uint64_t now) {
        if (frames.empty() || dirty_ == framed_) return;
        framed_ = dirty_;
        char n[32];
        snprintf(n, sizeof n, "-%09llu.ppm", (unsigned long long)(now / 1000000000ull));
        writePpm(frames + n);
    }
    uint16_t dispi_[12] = {};
    uint8_t vga_[32] = {};
    uint64_t dirty_ = 0, framed_ = 0, now_ = 0, nextFrame_ = 0;
};

}  // namespace x86
}  // namespace vp
