// x86flash.hpp - the PC's firmware flash: a CFI flash part with the Intel /
// Sharp command set (as in Intel's StrataFlash datasheets, 8 bits wide),
// mapped below 4 GiB, which UEFI firmware for virtual machines (OVMF's
// QemuFlash driver) detects and keeps its variables in:
//
//   0xff / 0x00  read array      0x70  read status    0x50  clear status
//   0x10 / 0x40  program a byte  0x20, 0xd0  erase a 4 KiB block
//   0x90  read identifier        0x98  query (both read 0 here)
//
// In read-array mode the processors read and run from it as from memory;
// otherwise reads go through the device and give the status (0x80: ready).
// What is written stays for the run, across resets; a file given for it
// (-bios-vars) is written back at the end when it changed.
#pragma once

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "bus.hpp"

namespace vp {
namespace x86 {

class Pflash : public Device {
public:
    static constexpr uint64_t BLOCK = 4096;
    std::string writeBack;                  // the file to write at the end, if any
    std::function<void(unsigned)> changed;  // after a mode change: drop processor `hart`'s mappings of it

    explicit Pflash(std::vector<uint8_t> img) : data_(std::move(img)) { type = "flash"; size = data_.size(); }
    uint8_t* memory() override { return mode_ == ARRAY ? data_.data() : nullptr; }
    bool writable() const override { return false; }
    bool ordered() const override { return false; }

    Acc read(uint64_t off, unsigned n, uint64_t& v, const Who&) override {
        v = 0;
        for (unsigned i = 0; i < n && off + i < size; i++) {
            const uint8_t b = mode_ == ARRAY ? data_[off + i] : mode_ == STATUS ? status_ : 0;
            v |= (uint64_t)b << 8 * i;
        }
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned n, uint64_t v, const Who& w) override {
        const uint8_t cmd = (uint8_t)v;
        const Mode was = mode_;
        if (pending_ == PROGRAM) {
            for (unsigned i = 0; i < n && off + i < size; i++) data_[off + i] = (uint8_t)(v >> 8 * i);
            pending_ = NONE;
            status_ |= 0x80;
            dirty_ = true;
        } else if (pending_ == ERASE) {
            pending_ = NONE;
            if (cmd == 0xd0) {
                memset(&data_[off & ~(BLOCK - 1)], 0xff, (size_t)std::min<uint64_t>(BLOCK, size - (off & ~(BLOCK - 1))));
                status_ |= 0x80;
                dirty_ = true;
            } else status_ |= 0xb0;  // a command sequence error
        } else {
            switch (cmd) {
                case 0x10: case 0x40: pending_ = PROGRAM; mode_ = STATUS; break;
                case 0x20: pending_ = ERASE; mode_ = STATUS; break;
                case 0x50: status_ = 0; mode_ = ARRAY; break;
                case 0x70: mode_ = STATUS; break;
                case 0x90: case 0x98: mode_ = QUERY; break;
                case 0x00: case 0xff: mode_ = ARRAY; break;
                default: break;
            }
        }
        if (changed && (mode_ != was || dirty_)) changed(w.hart);
        return Acc::Ok;
    }
    void reset() override { mode_ = ARRAY; pending_ = NONE; status_ = 0x80; }
    void finish() override {
        if (writeBack.empty() || !dirty_) return;
        namespace fs = std::filesystem;
        const fs::path target(writeBack);
        const auto status = fs::symlink_status(target);
        if (!fs::is_regular_file(status))
            throw std::runtime_error("cannot replace non-regular flash image " + writeBack);

        // Create an exclusive sibling: errors must not change the previous image,
        // and the final rename must not cross filesystems.
        std::random_device random;
        fs::path pending;
        FILE* f = nullptr;
        for (unsigned i = 0; i < 16 && !f; ++i) {
            pending = target;
            pending += ".mvplat-" + std::to_string(random()) + ".tmp";
#ifdef _WIN32
            f = _wfopen(pending.c_str(), L"wbx");
#else
            f = fopen(pending.c_str(), "wbx");
#endif
            if (!f && errno != EEXIST) break;
        }
        if (!f) throw std::runtime_error("cannot stage flash image " + writeBack);
        try {
            const bool written = fwrite(data_.data(), 1, data_.size(), f) == data_.size();
            const bool flushed = fflush(f) == 0;
            const bool closed = fclose(f) == 0; // also close on write/flush error
            if (!written || !flushed || !closed)
                throw std::runtime_error("cannot save complete flash image " + writeBack);
            fs::permissions(pending, status.permissions());
            fs::rename(pending, target);
            dirty_ = false;
        } catch (...) {
            std::error_code ignored;
            fs::remove(pending, ignored);
            throw;
        }
    }

private:
    enum Mode { ARRAY, STATUS, QUERY } mode_ = ARRAY;
    enum Pending { NONE, PROGRAM, ERASE } pending_ = NONE;
    std::vector<uint8_t> data_;
    uint8_t status_ = 0x80;
    bool dirty_ = false;
};

}  // namespace x86
}  // namespace vp
