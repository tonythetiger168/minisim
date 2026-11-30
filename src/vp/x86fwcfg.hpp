// x86fwcfg.hpp - the firmware configuration interface of mvplat's x86-64
// PC, so that firmware written for virtual machines (EDK2's OVMF) finds the
// machine's memory, processors, ACPI tables and a kernel to boot. The
// interface is the one QEMU documents in docs/specs/fw_cfg.rst (written
// here from that description, no code of QEMU's): a 16-bit selector at port
// 0x510, a byte-wide data port at 0x511 and a DMA address register at 0x514
// (big-endian), items by number and a directory of named files.
//
// The ACPI tables go through "etc/table-loader": commands that tell the
// firmware to allocate the table blobs, patch the pointers between them and
// fix their checksums.
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "bus.hpp"

namespace vp {
namespace x86 {

class FwCfg : public Device {
public:
    enum : uint16_t {
        SIGNATURE = 0x00, ID = 0x01, UUID = 0x02, RAM_SIZE = 0x03, NB_CPUS = 0x05, KERNEL_ADDR = 0x07,
        KERNEL_SIZE = 0x08, KERNEL_CMDLINE = 0x09, INITRD_ADDR = 0x0a, INITRD_SIZE = 0x0b, BOOT_DEVICE = 0x0c,
        BOOT_MENU = 0x0e, MAX_CPUS = 0x0f, KERNEL_ENTRY = 0x10, KERNEL_DATA = 0x11, INITRD_DATA = 0x12,
        CMDLINE_ADDR = 0x13, CMDLINE_SIZE = 0x14, CMDLINE_DATA = 0x15, SETUP_ADDR = 0x16, SETUP_SIZE = 0x17,
        SETUP_DATA = 0x18, FILE_DIR = 0x19, FILE_FIRST = 0x20
    };
    FwCfg() { type = "fw-cfg"; size = 12; item(SIGNATURE, std::vector<uint8_t>{'Q', 'E', 'M', 'U'}); item32(ID, 3); }

    void item(uint16_t key, std::vector<uint8_t> data) { items_[key] = std::move(data); }
    void item16(uint16_t key, uint16_t v) { item(key, {(uint8_t)v, (uint8_t)(v >> 8)}); }
    void item32(uint16_t key, uint32_t v) { std::vector<uint8_t> d(4); memcpy(d.data(), &v, 4); item(key, d); }
    void item64(uint16_t key, uint64_t v) { std::vector<uint8_t> d(8); memcpy(d.data(), &v, 8); item(key, d); }
    void file(const std::string& name, std::vector<uint8_t> data) {
        auto it = files_.find(name);
        if (it != files_.end()) { items_[it->second] = std::move(data); rebuildDir(); return; }
        const uint16_t key = (uint16_t)(FILE_FIRST + files_.size());
        files_[name] = key;
        items_[key] = std::move(data);
        rebuildDir();
    }

    Acc read(uint64_t off, unsigned n, uint64_t& v, const Who&) override {
        v = 0;
        if (off == 1) {  // data: one byte at a time (wider reads give the next bytes)
            for (unsigned i = 0; i < n; i++) v |= (uint64_t)next() << 8 * i;
        } else if (off >= 4) {  // the DMA register reads "QEMU CFG", big-endian
            static const uint8_t sig[8] = {'Q', 'E', 'M', 'U', ' ', 'C', 'F', 'G'};
            for (unsigned i = 0; i < n && off - 4 + i < 8; i++) v |= (uint64_t)sig[off - 4 + i] << 8 * i;
        }
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned n, uint64_t v, const Who&) override {
        if (off == 0 && n == 2) select((uint16_t)v);
        else if (off == 4 && n == 4) dmaHi_ = __builtin_bswap32((uint32_t)v);
        else if (off == 4 && n == 8) dma(__builtin_bswap64(v));
        else if (off == 8 && n == 4) dma((uint64_t)dmaHi_ << 32 | __builtin_bswap32((uint32_t)v));
        return Acc::Ok;
    }

private:
    void select(uint16_t key) { sel_ = key; pos_ = 0; }
    const std::vector<uint8_t>* cur() const {
        auto it = items_.find(sel_);
        return it == items_.end() ? nullptr : &it->second;
    }
    uint8_t next() {
        const std::vector<uint8_t>* d = cur();
        if (!d || pos_ >= d->size()) return 0;
        return (*d)[pos_++];
    }
    // FWCfgDmaAccess at `a`: control, length, address (big-endian).
    void dma(uint64_t a) {
        dmaHi_ = 0;
        uint8_t raw[16];
        if (!rd(a, raw, 16)) return;
        uint32_t control, length;
        uint64_t addr;
        memcpy(&control, raw, 4); memcpy(&length, raw + 4, 4); memcpy(&addr, raw + 8, 8);
        control = __builtin_bswap32(control);
        length = __builtin_bswap32(length);
        addr = __builtin_bswap64(addr);
        if (control & 0x08) select((uint16_t)(control >> 16));
        bool err = false;
        if (control & 0x02) {  // read
            std::vector<uint8_t> buf(length, 0);
            for (uint32_t i = 0; i < length; i++) buf[i] = next();
            if (length && !wr(addr, buf.data(), length)) err = true;
        } else if (control & 0x04) {  // skip
            const std::vector<uint8_t>* d = cur();
            pos_ = d ? std::min<size_t>(d->size(), pos_ + length) : pos_;
        } else if (control & 0x10) {  // write: nothing here takes writes
            err = true;
        }
        const uint32_t done = err ? __builtin_bswap32(1u) : 0;
        wr(a, &done, 4);
    }
    bool rd(uint64_t a, void* dst, size_t n) {
        if (uint8_t* s = p->memSpan(a, n, false)) { memcpy(dst, s, n); return true; }
        uint8_t* d = (uint8_t*)dst;
        for (size_t i = 0; i < n; i++) if (!p->masterRead(a + i, d[i], this)) return false;
        return true;
    }
    bool wr(uint64_t a, const void* src, size_t n) {
        if (uint8_t* s = p->memSpan(a, n, true)) { memcpy(s, src, n); return true; }
        const uint8_t* d = (const uint8_t*)src;
        for (size_t i = 0; i < n; i++) if (!p->masterWrite(a + i, d[i], this)) return false;
        return true;
    }
    // FW_CFG_FILE_DIR: a big-endian count, then size, select, reserved, name[56]
    void rebuildDir() {
        std::vector<uint8_t> d(4 + 64 * files_.size(), 0);
        const uint32_t cnt = __builtin_bswap32((uint32_t)files_.size());
        memcpy(d.data(), &cnt, 4);
        size_t i = 0;
        for (auto& [nm, key] : files_) {
            uint8_t* e = d.data() + 4 + 64 * i++;
            const uint32_t sz = __builtin_bswap32((uint32_t)items_[key].size());
            const uint16_t k = __builtin_bswap16(key);
            memcpy(e, &sz, 4);
            memcpy(e + 4, &k, 2);
            strncpy((char*)e + 8, nm.c_str(), 55);
        }
        items_[FILE_DIR] = std::move(d);
    }
    std::map<uint16_t, std::vector<uint8_t>> items_;
    std::map<std::string, uint16_t> files_;
    uint16_t sel_ = 0;
    size_t pos_ = 0;
    uint32_t dmaHi_ = 0;

public:
    void reset() override { sel_ = 0; pos_ = 0; dmaHi_ = 0; }
};

}  // namespace x86
}  // namespace vp
