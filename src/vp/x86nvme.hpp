// x86nvme.hpp - an NVM Express controller for mvplat's x86-64 PC, written
// from the NVM Express Base Specification 1.4: one namespace of 512-byte
// blocks from a raw image, the admin queue and up to 16 I/O queue pairs,
// PRP data pointers (with PRP lists), and the admin commands an operating
// system needs (Identify, Create / Delete I/O queues, Get / Set Features,
// Get Log Page, Abort, Asynchronous Event Request, which never completes)
// and the NVM commands Read, Write, Flush, Write Zeroes and Dataset
// Management. A command runs when its submission queue's tail doorbell is
// written; its completion is posted at once, with an interrupt (INTx, or
// MSI when enabled) for a queue that asks for one.
//
// PCI class 01 08 02 (NVMe), IDs 1b36:0010 (the ID virtual machines'
// NVMe controllers carry); BAR0 (64-bit, 16 KiB) holds the registers and
// the doorbells (stride 4 bytes) from 0x1000.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "x86ahci.hpp"

namespace vp {
namespace x86 {

struct Nvme : PciFn {
    static constexpr unsigned NQ = 17;  // admin + 16 I/O
    std::unique_ptr<AhciDrive> disk;    // the namespace's image (512-byte blocks)
    unsigned index = 0;                 // for the serial number

    Nvme() {
        name = "nvme";
        ids(0x1b36, 0x0010, 0x010802, 2, 0x1af4, 0x1100);
        cfg[0x3d] = 1;
        addBar(0, 0x4000, false, true);
        addMsi(0x80);
        // PCI Express capability (endpoint), so drivers see a PCIe device
        addCap(0x60, 0x10);
        cfg[0x62] = 0x02;
        reset();
    }

    Acc barRead(unsigned i, uint64_t off, unsigned n, uint64_t& v) override {
        v = 0;
        if (i != 0) return Acc::Ok;
        uint8_t b[8] = {};
        for (unsigned k = 0; k < n; k++) b[k] = byteAt((unsigned)off + k);
        memcpy(&v, b, n);
        return Acc::Ok;
    }
    Acc barWrite(unsigned i, uint64_t off, unsigned n, uint64_t v) override {
        if (i != 0) return Acc::Ok;
        if (off >= 0x1000) {  // doorbells
            const unsigned d = (unsigned)(off - 0x1000) / 4;
            if (d / 2 < NQ) doorbell(d / 2, d & 1, (uint32_t)v);
            return Acc::Ok;
        }
        if (n == 8) { reg32((unsigned)off, (uint32_t)v); reg32((unsigned)off + 4, (uint32_t)(v >> 32)); }
        else if (n == 4) reg32((unsigned)off, (uint32_t)v);
        return Acc::Ok;
    }

private:
    struct Sq { uint64_t base = 0; uint32_t size = 0, head = 0, tail = 0; uint16_t cq = 0; bool on = false; };
    struct Cq { uint64_t base = 0; uint32_t size = 0, head = 0, tail = 0; bool phase = true, ien = false, on = false; };
    Sq sq_[NQ];
    Cq cq_[NQ];
    uint32_t cc_ = 0, csts_ = 0, aqa_ = 0, intms_ = 0;
    uint64_t asq_ = 0, acq_ = 0;

    static constexpr uint64_t CAP = 1023ull /* MQES */ | 1ull << 16 /* CQR */ | 20ull << 24 /* TO: 10 s */ | 1ull << 37 /* NVM */;

    void resetFn() override { reset(); cc_ = aqa_ = 0; asq_ = acq_ = 0; }
    void reset() {
        for (auto& s : sq_) s = Sq{};
        for (auto& c : cq_) c = Cq{};
        csts_ = 0;
        intms_ = 0;
        irqUpdate(false);
    }
    uint32_t reg(unsigned a) const {
        switch (a) {
            case 0x00: return (uint32_t)CAP;
            case 0x04: return (uint32_t)(CAP >> 32);
            case 0x08: return 0x00010400;
            case 0x0c: case 0x10: return intms_;
            case 0x14: return cc_;
            case 0x1c: return csts_;
            case 0x24: return aqa_;
            case 0x28: return (uint32_t)asq_;
            case 0x2c: return (uint32_t)(asq_ >> 32);
            case 0x30: return (uint32_t)acq_;
            case 0x34: return (uint32_t)(acq_ >> 32);
            default: return 0;
        }
    }
    uint8_t byteAt(unsigned a) const { return a < 0x1000 ? (uint8_t)(reg(a & ~3u) >> 8 * (a & 3)) : 0; }
    void reg32(unsigned a, uint32_t v) {
        switch (a) {
            case 0x0c: intms_ |= v; irqUpdate(false); break;
            case 0x10: intms_ &= ~v; irqUpdate(false); break;
            case 0x14: {
                const bool was = cc_ & 1;
                cc_ = v;
                if ((v & 1) && !was) {  // enable: the admin queues from AQA, ASQ, ACQ
                    sq_[0] = Sq{asq_ & ~0xfffull, (aqa_ & 0xfff) + 1, 0, 0, 0, true};
                    cq_[0] = Cq{acq_ & ~0xfffull, (aqa_ >> 16 & 0xfff) + 1, 0, 0, true, true, true};
                    csts_ |= 1;
                } else if (!(v & 1) && was) {
                    reset();
                }
                if (v >> 14 & 3) csts_ = (csts_ & ~0xcu) | 0x8;  // shutdown: done at once
                break;
            }
            case 0x1c: break;
            case 0x24: aqa_ = v & 0x0fff0fff; break;
            case 0x28: asq_ = (asq_ & ~0xffffffffull) | v; break;
            case 0x2c: asq_ = (asq_ & 0xffffffffull) | (uint64_t)v << 32; break;
            case 0x30: acq_ = (acq_ & ~0xffffffffull) | v; break;
            case 0x34: acq_ = (acq_ & 0xffffffffull) | (uint64_t)v << 32; break;
            default: break;
        }
    }

    // ------------------------------------------------------------ interrupts
    bool pending() const {
        for (auto& c : cq_) if (c.on && c.ien && c.head != c.tail) return true;
        return false;
    }
    void irqUpdate(bool event) {
        const bool lvl = !(intms_ & 1) && pending();
        if (msiOn()) {
            if (lvl && event) { irq(false); irq(true); }
            else if (!lvl) irq(false);
            return;
        }
        irq(lvl);
    }

    void doorbell(unsigned q, bool cqHead, uint32_t v) {
        if (!(csts_ & 1)) return;
        if (cqHead) {
            Cq& c = cq_[q];
            if (c.on && v < c.size) c.head = v;
            irqUpdate(false);
            return;
        }
        Sq& s = sq_[q];
        if (!s.on || v >= s.size) return;
        s.tail = v;
        while (s.head != s.tail) {
            uint32_t cmd[16];
            dmaRead(s.base + 64ull * s.head, cmd, sizeof cmd);
            s.head = (s.head + 1) % s.size;
            uint32_t dw0 = 0;
            uint16_t status = q == 0 ? admin(cmd, dw0) : io(cmd);
            if (status == 0xffff) continue;  // no completion (an asynchronous event request)
            complete(s.cq, q, (uint16_t)(cmd[0] >> 16), status, dw0);
        }
    }
    void complete(unsigned cqi, unsigned sqi, uint16_t cid, uint16_t status, uint32_t dw0) {
        Cq& c = cq_[cqi];
        if (!c.on) return;
        uint32_t e[4] = {dw0, 0, sq_[sqi].head | (uint32_t)sqi << 16, (uint32_t)cid | (c.phase ? 1u << 16 : 0) | (uint32_t)status << 17};
        dmaWrite(c.base + 16ull * c.tail, e, sizeof e);
        c.tail = (c.tail + 1) % c.size;
        if (c.tail == 0) c.phase = !c.phase;
        irqUpdate(true);
    }

    // --------------------------------------------------------------- PRPs
    // The data of a command: (address, length) pieces from PRP1 / PRP2.
    std::vector<std::pair<uint64_t, uint32_t>> prps(uint64_t p1, uint64_t p2, uint64_t len) {
        std::vector<std::pair<uint64_t, uint32_t>> o;
        const uint64_t page = 4096;
        uint32_t first = (uint32_t)std::min<uint64_t>(len, page - (p1 & (page - 1)));
        o.push_back({p1, first});
        uint64_t left = len - first;
        if (!left) return o;
        if (left <= page) { o.push_back({p2, (uint32_t)left}); return o; }
        uint64_t list = p2;
        while (left) {
            const unsigned n = (unsigned)((page - (list & (page - 1))) / 8);
            std::vector<uint64_t> ents(n);
            dmaRead(list, ents.data(), 8ull * n);
            for (unsigned i = 0; i < n && left; i++) {
                if (i == n - 1 && left > page) { list = ents[i]; break; }  // the next page of the list
                const uint32_t k = (uint32_t)std::min<uint64_t>(left, page);
                o.push_back({ents[i], k});
                left -= k;
            }
        }
        return o;
    }
    void toMem(uint64_t p1, uint64_t p2, const void* src, uint32_t len) {
        uint32_t k = 0;
        for (auto& [a, n] : prps(p1, p2, len)) { dmaWrite(a, (const uint8_t*)src + k, n); k += n; }
    }

    // ----------------------------------------------------------- admin queue
    static void str(uint8_t* d, const char* s, size_t n) {
        memset(d, ' ', n);
        memcpy(d, s, std::min(strlen(s), n));
    }
    uint16_t admin(const uint32_t* c, uint32_t& dw0) {
        const uint8_t op = (uint8_t)c[0];
        const uint64_t p1 = (uint64_t)c[7] << 32 | c[6], p2 = (uint64_t)c[9] << 32 | c[8];
        switch (op) {
            case 0x06: {  // Identify
                std::vector<uint8_t> d(4096, 0);
                const unsigned cns = c[10] & 0xff;
                const uint64_t nsze = disk ? disk->sectors() : 0;
                if (cns == 1) {  // controller
                    d[0] = 0x36; d[1] = 0x1b; d[2] = 0xf4; d[3] = 0x1a;
                    char sn[21];
                    snprintf(sn, sizeof sn, "MVPLATNVME%04u", index);
                    str(&d[4], sn, 20);
                    str(&d[24], "MVPLAT VIRTUAL NVME DISK", 40);
                    str(&d[64], "1.0", 8);
                    d[77] = 5;                    // MDTS: 2^5 pages (128 KiB)
                    d[80] = 0x00; d[81] = 0x04; d[82] = 0x01; d[83] = 0x00;  // version 1.4
                    d[111] = 1;                   // controller type: I/O
                    d[256] = 0;                   // OACS
                    d[258] = 3;                   // ACL
                    d[259] = 3;                   // AERL
                    d[260] = 0x02;                // FRMW: slot 1
                    d[261] = 0x02;                // LPA
                    d[512] = 0x66;                // SQES: 64 bytes
                    d[513] = 0x44;                // CQES: 16 bytes
                    d[516] = 1;                   // NN: one namespace
                    d[520] = 0x08;                // ONCS: Write Zeroes
                    d[525] = 1;                   // VWC: a volatile write cache (Flush)
                    str(&d[768], "nqn.2026-11.org.mvplat:nvme", 256);
                    for (size_t i = 768 + 27; i < 1024; i++) d[i] = 0;
                } else if (cns == 0) {  // namespace 1
                    if (c[1] != 1 && c[1] != 0xffffffff) return 0x0b;  // invalid namespace
                    for (int i = 0; i < 8; i++) { d[i] = (uint8_t)(nsze >> 8 * i); d[8 + i] = d[i]; d[16 + i] = d[i]; }
                    d[25] = 0;   // NLBAF: one format
                    d[26] = 0;   // FLBAS: format 0
                    d[128 + 2] = 9;  // LBA format 0: 2^9 bytes
                } else if (cns == 2) {  // active namespaces
                    d[0] = 1;
                } else if (cns == 3) {  // namespace identification descriptors: none
                } else return 0x02;  // invalid field
                toMem(p1, p2, d.data(), 4096);
                return 0;
            }
            case 0x05: {  // Create I/O Completion Queue
                const unsigned q = c[10] & 0xffff, size = (c[10] >> 16) + 1;
                if (!q || q >= NQ || cq_[q].on) return 0x101;  // invalid queue identifier
                if (!(c[11] & 1)) return 0x02;                // physically contiguous only
                cq_[q] = Cq{p1 & ~0xfffull, size, 0, 0, true, (c[11] & 2) != 0, true};
                return 0;
            }
            case 0x01: {  // Create I/O Submission Queue
                const unsigned q = c[10] & 0xffff, size = (c[10] >> 16) + 1, cq = c[11] >> 16;
                if (!q || q >= NQ || sq_[q].on) return 0x101;
                if (!cq || cq >= NQ || !cq_[cq].on) return 0x100;  // completion queue invalid
                sq_[q] = Sq{p1 & ~0xfffull, size, 0, 0, (uint16_t)cq, true};
                return 0;
            }
            case 0x00: {  // Delete I/O Submission Queue
                const unsigned q = c[10] & 0xffff;
                if (!q || q >= NQ || !sq_[q].on) return 0x101;
                sq_[q] = Sq{};
                return 0;
            }
            case 0x04: {  // Delete I/O Completion Queue
                const unsigned q = c[10] & 0xffff;
                if (!q || q >= NQ || !cq_[q].on) return 0x101;
                cq_[q] = Cq{};
                irqUpdate(false);
                return 0;
            }
            case 0x09: case 0x0a: {  // Set / Get Features
                const unsigned fid = c[10] & 0xff;
                if (fid == 0x07) { dw0 = (NQ - 2) | (NQ - 2) << 16; return 0; }  // number of queues: 16 each
                if (fid == 0x06) { dw0 = op == 0x0a ? 1 : 0; return 0; }          // volatile write cache
                dw0 = 0;
                return 0;
            }
            case 0x02: {  // Get Log Page: zeros
                const uint32_t n = ((c[10] >> 16 & 0xfff) | (c[11] & 0xffff) << 16) + 1;
                std::vector<uint8_t> d(std::min<uint32_t>(n * 4, 1u << 20), 0);
                if ((c[10] & 0xff) == 0x02 && d.size() > 1) d[1] = 0x1f, d[2] = 0x01;  // SMART: 300 K
                toMem(p1, p2, d.data(), (uint32_t)d.size());
                return 0;
            }
            case 0x08: dw0 = 1; return 0;     // Abort: not aborted
            case 0x0c: return 0xffff;         // Asynchronous Event Request: held
            default: return 0x01;             // invalid opcode
        }
    }
    // ----------------------------------------------------------- the NVM set
    uint16_t io(const uint32_t* c) {
        const uint8_t op = (uint8_t)c[0];
        if (!disk) return 0x0b;
        if (c[1] != 1) return 0x0b;  // invalid namespace
        const uint64_t lba = (uint64_t)c[11] << 32 | c[10];
        const uint64_t n = (c[12] & 0xffff) + 1ull;
        const uint64_t p1 = (uint64_t)c[7] << 32 | c[6], p2 = (uint64_t)c[9] << 32 | c[8];
        switch (op) {
            case 0x00: case 0x09: return 0;  // Flush, Dataset Management
            case 0x01: case 0x02: case 0x08: {
                if (lba + n > disk->sectors() || lba + n < lba) return 0x80;  // LBA out of range
                uint8_t* at = disk->img + lba * 512;
                if (op == 0x08) { memset(at, 0, n * 512); return 0; }
                uint64_t k = 0;
                for (auto& [a, len] : prps(p1, p2, n * 512)) {
                    if (op == 0x02) dmaWrite(a, at + k, len);
                    else dmaRead(a, at + k, len);
                    k += len;
                }
                return 0;
            }
            default: return 0x01;
        }
    }
};

}  // namespace x86
}  // namespace vp
