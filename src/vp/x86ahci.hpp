// x86ahci.hpp - a SATA controller for mvplat's x86-64 PC, written from the
// Serial ATA AHCI 1.3.1 specification, with ATA (ACS-3) disks and ATAPI
// (MMC / SPC) CD/DVD drives on its ports. It sits at PCI 00:1f.2 with the
// class code of an AHCI controller (01 06 01) and the IDs of the Q35's
// controller, so operating systems use their standard AHCI drivers.
//
// The controller runs a command when software sets its bit in PxCI with the
// port started (PxCMD.ST): it reads the command header and table from guest
// memory, moves the data through the PRDT, writes the D2H register FIS (and
// a PIO setup FIS for PIO reads) to the port's received-FIS area, and raises
// the port interrupt (INTx, or MSI when enabled). Commands finish at once.
// An error (an aborted command, a SCSI check condition) sets PxTFD.ERR and
// PxIS.TFES and leaves the command in PxCI until software stops the port,
// as the specification has it.
//
// Disks are raw images, mapped: writes stay in the run unless -disk-write.
#pragma once

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "x86pci.hpp"

namespace vp {
namespace x86 {

struct AhciDrive {
    bool atapi = false;
    uint8_t* img = nullptr;
    size_t mapped = 0;
    uint64_t bytes = 0;
    std::string path;
    // ATAPI sense: key, additional sense code and qualifier
    uint8_t senseKey = 0, asc = 0, ascq = 0;
    bool mediaChanged = true;

    ~AhciDrive() { if (img) munmap(img, mapped); }
    void open(const std::string& p, bool writeBack, bool cd) {
        atapi = cd;
        path = p;
        int fd = ::open(p.c_str(), writeBack && !cd ? O_RDWR : O_RDONLY);
        if (fd < 0) throw std::runtime_error("cannot open the disk image " + p);
        struct stat st;
        const unsigned blk = cd ? 2048 : 512;
        if (fstat(fd, &st) != 0 || (uint64_t)st.st_size < blk) {
            ::close(fd);
            throw std::runtime_error("the disk image " + p + " is smaller than one sector");
        }
        bytes = (uint64_t)st.st_size / blk * blk;
        mapped = (size_t)st.st_size;
        void* m = mmap(nullptr, mapped, PROT_READ | PROT_WRITE, writeBack && !cd ? MAP_SHARED : MAP_PRIVATE | MAP_NORESERVE, fd, 0);
        ::close(fd);
        if (m == MAP_FAILED) throw std::runtime_error("cannot map the disk image " + p);
        img = (uint8_t*)m;
    }
    uint64_t sectors() const { return bytes / 512; }
};

struct Ahci : PciFn {
    static constexpr unsigned PORTS = 6;
    std::unique_ptr<AhciDrive> drive[PORTS];

    Ahci() {
        name = "sata";
        ids(0x8086, 0x2922, 0x010601, 2, 0x1af4, 0x1100);
        cfg[0x3d] = 1;  // INTA
        addBar(5, 0x2000, false);
        addMsi(0x80);
        // SATA capability (index-data pair: none)
        addCap(0xa8, 0x12);
        cfg[0xaa] = 0x10;
        hbaReset();
    }

    void attach(unsigned p, std::unique_ptr<AhciDrive> d) {
        drive[p] = std::move(d);
        linkUp(p);
    }

    Acc barRead(unsigned i, uint64_t off, unsigned n, uint64_t& v) override {
        v = 0;
        if (i != 5) return Acc::Ok;
        for (unsigned k = 0; k < n; k += 4) v |= (uint64_t)reg((unsigned)(off + k) & ~3u) << 8 * k;
        if (n < 4) v = (v >> 8 * (off & 3)) & ((1ull << 8 * n) - 1);
        return Acc::Ok;
    }
    Acc barWrite(unsigned i, uint64_t off, unsigned n, uint64_t v) override {
        if (i != 5) return Acc::Ok;
        if (n == 8) { setReg((unsigned)off, (uint32_t)v); setReg((unsigned)off + 4, (uint32_t)(v >> 32)); return Acc::Ok; }
        if (n < 4) {  // a narrow write: merge into the register
            const unsigned a = (unsigned)off & ~3u, sh = 8 * (unsigned)(off & 3);
            const uint32_t m = (uint32_t)(((1ull << 8 * n) - 1) << sh);
            uint32_t cur = reg(a);
            // write-1-to-clear registers take only the written bits
            const unsigned r = a >= 0x100 ? (a - 0x100) % 0x80 : a;
            if ((a == 0x08) || (a >= 0x100 && (r == 0x10 || r == 0x30))) cur = 0;
            setReg(a, (cur & ~m) | ((uint32_t)v << sh & m));
            return Acc::Ok;
        }
        setReg((unsigned)off, (uint32_t)v);
        return Acc::Ok;
    }

private:
    struct Port {
        uint32_t clb = 0, clbu = 0, fb = 0, fbu = 0, is = 0, ie = 0, cmd = 0, tfd = 0x7f, sig = 0xffffffff;
        uint32_t ssts = 0, sctl = 0, serr = 0, sact = 0, ci = 0;
        bool stalled = false;  // an error waits for software to stop the port
    };
    Port port_[PORTS];
    uint32_t ghc_ = 0x80000000u, is_ = 0;

    static constexpr uint32_t CAP = 0x80000000u /* S64A */ | 1u << 24 /* SCLO */ | 3u << 20 /* ISS: 6 Gb/s */ |
                                    1u << 18 /* SAM */ | 31u << 8 /* 32 slots */ | (PORTS - 1);

    void resetFn() override { hbaReset(); }
    void hbaReset() {
        ghc_ = 0x80000000u;
        is_ = 0;
        for (unsigned p = 0; p < PORTS; p++) {
            port_[p] = Port{};
            linkUp(p);
        }
        irqUpdate(false);
    }
    // the device's signature after COMINIT
    void linkUp(unsigned p) {
        Port& P = port_[p];
        if (!drive[p]) { P.ssts = 0; P.tfd = 0x7f; P.sig = 0xffffffff; return; }
        P.ssts = 0x133;  // device present, Gen 3, active
        P.tfd = drive[p]->atapi ? 0x00 : 0x50;
        P.sig = drive[p]->atapi ? 0xeb140101u : 0x00000101u;
    }
    uint32_t reg(unsigned a) {
        switch (a) {
            case 0x00: return CAP;
            case 0x04: return ghc_;
            case 0x08: return is_;
            case 0x0c: return (1u << PORTS) - 1;  // PI
            case 0x10: return 0x00010301;         // 1.3.1
            case 0x24: return 0;                  // CAP2
            default: break;
        }
        if (a < 0x100 || a >= 0x100 + 0x80 * PORTS) return 0;
        const Port& P = port_[(a - 0x100) / 0x80];
        switch ((a - 0x100) % 0x80) {
            case 0x00: return P.clb;
            case 0x04: return P.clbu;
            case 0x08: return P.fb;
            case 0x0c: return P.fbu;
            case 0x10: return P.is;
            case 0x14: return P.ie;
            case 0x18: return P.cmd;
            case 0x20: return P.tfd;
            case 0x24: return P.sig;
            case 0x28: return P.ssts;
            case 0x2c: return P.sctl;
            case 0x30: return P.serr;
            case 0x34: return P.sact;
            case 0x38: return P.ci;
            default: return 0;
        }
    }
    void setReg(unsigned a, uint32_t v) {
        if (a == 0x04) {
            if (v & 1) { hbaReset(); return; }
            ghc_ = 0x80000000u | (v & 2);
            irqUpdate(false);
            return;
        }
        if (a == 0x08) { is_ &= ~v; irqUpdate(false); return; }
        if (a < 0x100 || a >= 0x100 + 0x80 * PORTS) return;
        const unsigned p = (a - 0x100) / 0x80;
        Port& P = port_[p];
        switch ((a - 0x100) % 0x80) {
            case 0x00: P.clb = v & ~0x3ffu; break;
            case 0x04: P.clbu = v; break;
            case 0x08: P.fb = v & ~0xffu; break;
            case 0x0c: P.fbu = v; break;
            case 0x10: P.is &= ~v; portIrq(p, false); break;
            case 0x14: P.ie = v & 0xfdc000ffu; portIrq(p, false); break;
            case 0x18: {
                const uint32_t keep = P.cmd & ~0x0f3f00ffu;
                uint32_t c = (v & 0x0f3f001fu) | keep;
                if (c & 8) { P.tfd &= ~0x88u; c &= ~8u; }  // CLO: clear BSY and DRQ
                c &= 0x0fffffffu;                           // ICC: reads 0
                if (c & 0x10) c |= 1u << 14; else c &= ~(1u << 14);  // FR follows FRE
                if (c & 1) c |= 1u << 15;
                else {  // stopped: the commands are forgotten
                    c &= ~(1u << 15);
                    P.ci = 0;
                    P.sact = 0;
                    P.stalled = false;
                }
                if (drive[p]) c |= 1u << 16 | (drive[p]->atapi ? 1u << 24 : 0);  // CPS (cold presence)
                P.cmd = c;
                run(p);
                break;
            }
            case 0x20: case 0x24: case 0x28: break;  // read-only
            case 0x2c:
                P.sctl = v;
                if ((v & 0xf) == 1) { P.ssts = 0; P.tfd = 0x80; }
                else if ((v & 0xf) == 0 && P.ssts == 0) {  // COMRESET released: the device signs on
                    linkUp(p);
                    if (drive[p]) {
                        P.serr |= 1u << 26;  // exchanged
                        sigFis(p);
                    }
                }
                break;
            case 0x30: P.serr &= ~v; break;
            case 0x34: if (P.cmd & 1) P.sact |= v; break;
            case 0x38: if (P.cmd & 1) { P.ci |= v; run(p); } break;
            default: break;
        }
    }

    // ---------------------------------------------------------------- interrupts
    void portIrq(unsigned p, bool event) {
        if (port_[p].is & port_[p].ie) is_ |= 1u << p;
        irqUpdate(event);
    }
    void irqUpdate(bool event) {
        const bool lvl = (ghc_ & 2) && is_;
        if (msiOn()) {
            if (lvl && event) { irq(false); irq(true); }
            else if (!lvl) irq(false);
            return;
        }
        irq(lvl);
    }

    // ------------------------------------------------------------- the FISes
    uint64_t fisBase(unsigned p) const { return (uint64_t)port_[p].fbu << 32 | port_[p].fb; }
    void d2h(unsigned p, uint8_t status, uint8_t error, const uint8_t* regs = nullptr) {
        uint8_t f[20] = {0x34, 0x40, status, error};
        if (regs) memcpy(f + 4, regs, 16);
        if (port_[p].cmd & 0x10) dmaWrite(fisBase(p) + 0x40, f, sizeof f);
        port_[p].tfd = (uint32_t)error << 8 | status;
    }
    void pioSetup(unsigned p, uint8_t status, uint32_t count) {
        uint8_t f[20] = {0x5f, 0x60, status, 0};
        f[15] = status;  // E_Status
        f[16] = (uint8_t)count;
        f[17] = (uint8_t)(count >> 8);
        if (port_[p].cmd & 0x10) dmaWrite(fisBase(p) + 0x20, f, sizeof f);
    }
    void sigFis(unsigned p) {
        const bool cd = drive[p]->atapi;
        uint8_t regs[16] = {};
        regs[0] = 1;                       // LBA low
        regs[1] = cd ? 0x14 : 0;           // LBA mid
        regs[2] = cd ? 0xeb : 0;           // LBA high
        regs[8] = 1;                       // count
        d2h(p, cd ? 0x00 : 0x50, 0x01, regs);
        port_[p].is |= 1;  // DHRS
        portIrq(p, true);
    }

    // ------------------------------------------------------------ commands
    struct Prd { uint64_t addr; uint32_t len; };
    void run(unsigned p) {
        Port& P = port_[p];
        if (!(P.cmd & 1) || P.stalled) return;
        for (unsigned s = 0; s < 32 && P.ci; s++) {
            if (!(P.ci >> s & 1)) continue;
            exec(p, s);
            if (P.stalled) return;
        }
    }
    void exec(unsigned p, unsigned slot) {
        Port& P = port_[p];
        const uint64_t hdrAt = ((uint64_t)P.clbu << 32 | P.clb) + 32ull * slot;
        uint32_t h[4];
        dmaRead(hdrAt, h, sizeof h);
        const uint64_t ctba = ((uint64_t)h[3] << 32 | h[2]) & ~0x7full;
        const unsigned prdtl = h[0] >> 16;
        uint8_t fis[64], acmd[16];
        dmaRead(ctba, fis, sizeof fis);
        dmaRead(ctba + 0x40, acmd, sizeof acmd);
        std::vector<Prd> prd;
        for (unsigned i = 0; i < prdtl && i < 65535; i++) {
            uint32_t e[4];
            dmaRead(ctba + 0x80 + 16ull * i, e, sizeof e);
            prd.push_back({((uint64_t)e[1] << 32 | e[0]) & ~1ull, (e[3] & 0x3fffff) + 1});
        }
        uint32_t done = 0;
        bool ok = true, pio = false;
        if (fis[0] != 0x27) ok = false;
        else if (!(fis[1] & 0x80)) {  // a control FIS: SRST set, then cleared
            if (!(fis[15] & 4) && drive[p]) sigFis(p);
        } else if (!drive[p]) ok = false;
        else if (drive[p]->atapi) ok = atapiCmd(p, fis, acmd, prd, done, pio);
        else ok = ataCmd(p, fis, prd, done, pio);
        h[1] = done;
        dmaWrite(hdrAt + 4, &h[1], 4);  // PRDBC
        if (!ok) {
            P.stalled = true;
            P.is |= 1u << 30;  // TFES
            portIrq(p, true);
            return;
        }
        P.ci &= ~(1u << slot);
        P.is |= pio ? 3 : 1;  // PSS for PIO data-in, DHRS
        portIrq(p, true);
    }
    // data between the drive (at byte `pos`) and the PRDT; false past the end
    bool xfer(AhciDrive& d, uint64_t pos, uint64_t len, const std::vector<Prd>& prd, bool toMem, uint32_t& done) {
        if (pos + len > d.bytes || pos + len < pos) return false;
        uint64_t k = 0;
        for (auto& e : prd) {
            if (k >= len) break;
            const uint32_t n = (uint32_t)std::min<uint64_t>(e.len, len - k);
            if (toMem) dmaWrite(e.addr, d.img + pos + k, n);
            else dmaRead(e.addr, d.img + pos + k, n);
            k += n;
        }
        done = (uint32_t)k;
        return k == len;
    }
    uint32_t toMem(const void* src, uint32_t len, const std::vector<Prd>& prd) {
        uint32_t k = 0;
        for (auto& e : prd) {
            if (k >= len) break;
            const uint32_t n = std::min<uint32_t>(e.len, len - k);
            dmaWrite(e.addr, (const uint8_t*)src + k, n);
            k += n;
        }
        return k;
    }
    static void str(uint16_t* w, unsigned at, unsigned words, const char* s) {
        char b[80];
        memset(b, ' ', sizeof b);
        memcpy(b, s, std::min<size_t>(strlen(s), words * 2));
        for (unsigned i = 0; i < words; i++) w[at + i] = (uint16_t)((uint8_t)b[2 * i] << 8 | (uint8_t)b[2 * i + 1]);
    }
    void identify(unsigned p, uint16_t* w) {
        const AhciDrive& d = *drive[p];
        memset(w, 0, 512);
        char serial[21];
        snprintf(serial, sizeof serial, "MVPLAT%04u", p);
        str(w, 10, 10, serial);
        str(w, 23, 4, "1.0");
        if (d.atapi) {
            str(w, 27, 20, "MVPLAT VIRTUAL DVD-ROM");
            w[0] = 0x85c0;  // ATAPI, CD/DVD, removable, 12-byte packets
            w[49] = 0x0300;
            w[53] = 0x0006;
            w[63] = 0x0007; w[64] = 0x0003;
            w[65] = w[66] = w[67] = w[68] = 120;
            w[80] = 0x01f0;
            w[88] = 0x407f;
        } else {
            str(w, 27, 20, "MVPLAT VIRTUAL SATA DISK");
            const uint64_t n = d.sectors();
            w[0] = 0x0040;
            w[1] = (uint16_t)std::min<uint64_t>(n / (16 * 63), 16383); w[3] = 16; w[6] = 63;
            w[47] = 0x8010;
            w[49] = 0x0300;
            w[50] = 0x4000;
            w[53] = 0x0006;
            w[54] = w[1]; w[55] = 16; w[56] = 63;
            const uint32_t chs = (uint32_t)std::min<uint64_t>(n, (uint64_t)w[1] * 16 * 63);
            w[57] = (uint16_t)chs; w[58] = (uint16_t)(chs >> 16);
            w[59] = 0x0110;
            const uint32_t lba28 = (uint32_t)std::min<uint64_t>(n, 0x0fffffff);
            w[60] = (uint16_t)lba28; w[61] = (uint16_t)(lba28 >> 16);
            w[63] = 0x0007; w[64] = 0x0003;
            w[65] = w[66] = w[67] = w[68] = 120;
            w[76] = 0x000e;  // SATA Gen 1 to 3
            w[80] = 0x03f0;  // ATA/ATAPI-4 to ACS-3
            w[82] = 0x4060; w[83] = 0x7400; w[84] = 0x4000;
            w[85] = 0x4060; w[86] = 0x3400; w[87] = 0x4000;
            w[88] = 0x407f;
            for (unsigned i = 0; i < 4; i++) w[100 + i] = (uint16_t)(n >> 16 * i);
            w[106] = 0x4000;
            w[217] = 1;  // not rotating
        }
        // integrity word
        w[255] = 0xa5;
        uint8_t s = 0;
        const uint8_t* b = (const uint8_t*)w;
        for (unsigned i = 0; i < 511; i++) s = (uint8_t)(s + b[i]);
        w[255] = (uint16_t)(0xa5 | (uint8_t)-s << 8);
    }
    bool ataCmd(unsigned p, const uint8_t* f, const std::vector<Prd>& prd, uint32_t& done, bool& pio) {
        AhciDrive& d = *drive[p];
        const uint8_t c = f[2];
        const uint64_t lba48 = (uint64_t)f[4] | (uint64_t)f[5] << 8 | (uint64_t)f[6] << 16 | (uint64_t)f[8] << 24 |
                               (uint64_t)f[9] << 32 | (uint64_t)f[10] << 40;
        const uint64_t lba28 = (uint64_t)f[4] | (uint64_t)f[5] << 8 | (uint64_t)f[6] << 16 | (uint64_t)(f[7] & 0xf) << 24;
        uint32_t cnt48 = (uint32_t)(f[12] | f[13] << 8);
        if (!cnt48) cnt48 = 65536;
        uint32_t cnt28 = f[12] ? f[12] : 256;
        auto abort = [&] { d2h(p, 0x51, 0x04); return false; };
        auto good = [&] { d2h(p, 0x50, 0x00); return true; };
        switch (c) {
            case 0xec: {
                uint16_t w[256];
                identify(p, w);
                done = toMem(w, 512, prd);
                pio = true;
                pioSetup(p, 0x50, 512);
                return good();
            }
            case 0x25: case 0x24: case 0x29: case 0x35: case 0x34: case 0x39: {  // 48-bit
                const bool rd = c == 0x25 || c == 0x24 || c == 0x29;
                if (!xfer(d, lba48 * 512, (uint64_t)cnt48 * 512, prd, rd, done)) { d2h(p, 0x51, 0x10); return false; }
                if (rd && c != 0x25) { pio = true; pioSetup(p, 0x50, 512); }
                return good();
            }
            case 0xc8: case 0x20: case 0x21: case 0xc4: case 0xca: case 0x30: case 0x31: case 0xc5: {  // 28-bit
                const bool rd = c == 0xc8 || c == 0x20 || c == 0x21 || c == 0xc4;
                if (!xfer(d, lba28 * 512, (uint64_t)cnt28 * 512, prd, rd, done)) { d2h(p, 0x51, 0x10); return false; }
                if (rd && c != 0xc8) { pio = true; pioSetup(p, 0x50, 512); }
                return good();
            }
            case 0x40: case 0x42: return good();  // read verify
            case 0xe7: case 0xea: case 0xef: case 0xc6: case 0x91: case 0xe0: case 0xe1: case 0xe2: case 0xe3:
            case 0x10: case 0xf5:
                return good();
            case 0xe5: {  // check power mode: active
                uint8_t regs[16] = {};
                regs[8] = 0xff;
                d2h(p, 0x50, 0, regs);
                return true;
            }
            case 0x27: case 0xf8: {  // read native max address (ext)
                const uint64_t m = d.sectors() - 1;
                uint8_t regs[16] = {(uint8_t)m, (uint8_t)(m >> 8), (uint8_t)(m >> 16), 0x40, (uint8_t)(m >> 24), (uint8_t)(m >> 32), (uint8_t)(m >> 40)};
                d2h(p, 0x50, 0, regs);
                return true;
            }
            default: return abort();
        }
    }

    // ----------------------------------------------------------------- ATAPI
    bool atapiCmd(unsigned p, const uint8_t* f, const uint8_t* cdb, const std::vector<Prd>& prd, uint32_t& done, bool& pio) {
        AhciDrive& d = *drive[p];
        const uint8_t c = f[2];
        if (c == 0xa1) {
            uint16_t w[256];
            identify(p, w);
            done = toMem(w, 512, prd);
            pio = true;
            pioSetup(p, 0x50, 512);
            d2h(p, 0x50, 0);
            return true;
        }
        if (c == 0x08) { sigFis(p); return true; }  // device reset
        if (c == 0xef) { d2h(p, 0x50, 0); return true; }
        if (c != 0xa0) {  // IDENTIFY DEVICE and the rest: aborted, with the signature
            uint8_t regs[16] = {1, 0x14, 0xeb};
            regs[8] = 1;
            d2h(p, 0x51, 0x04, regs);
            return false;
        }
        std::vector<uint8_t> out;
        auto check = [&](uint8_t key, uint8_t a, uint8_t q) {
            d.senseKey = key; d.asc = a; d.ascq = q;
            d2h(p, 0x51, (uint8_t)(key << 4));
            return false;
        };
        auto be16 = [&](unsigned at) { return (unsigned)(cdb[at] << 8 | cdb[at + 1]); };
        auto be32 = [&](unsigned at) { return (uint32_t)cdb[at] << 24 | (uint32_t)cdb[at + 1] << 16 | (uint32_t)cdb[at + 2] << 8 | cdb[at + 3]; };
        auto put32 = [&](size_t at, uint32_t v) { out[at] = (uint8_t)(v >> 24); out[at + 1] = (uint8_t)(v >> 16); out[at + 2] = (uint8_t)(v >> 8); out[at + 3] = (uint8_t)v; };
        const uint64_t blocks = d.bytes / 2048;
        const bool dvd = d.bytes > 700ull * 1024 * 1024;
        unsigned alloc = 0xffff;
        switch (cdb[0]) {
            case 0x00:  // TEST UNIT READY
                if (d.mediaChanged) { d.mediaChanged = false; return check(6, 0x28, 0); }  // medium may have changed
                break;
            case 0x03:  // REQUEST SENSE
                out.assign(18, 0);
                out[0] = 0x70; out[2] = d.senseKey; out[7] = 10; out[12] = d.asc; out[13] = d.ascq;
                d.senseKey = d.asc = d.ascq = 0;
                alloc = cdb[4];
                break;
            case 0x12:  // INQUIRY
                if (cdb[1] & 1) return check(5, 0x24, 0);
                out.assign(36, 0);
                out[0] = 0x05; out[1] = 0x80; out[2] = 0x05; out[3] = 0x32; out[4] = 31;
                memcpy(&out[8], "MVPLAT  ", 8);
                memcpy(&out[16], "VIRTUAL DVD-ROM ", 16);
                memcpy(&out[32], "1.0 ", 4);
                alloc = be16(3);
                break;
            case 0x1b: case 0x1e: case 0xbb: case 0x2b: break;  // start / stop, prevent removal, set speed, seek
            case 0x25:  // READ CAPACITY
                out.assign(8, 0);
                put32(0, (uint32_t)(blocks - 1));
                put32(4, 2048);
                break;
            case 0x28: case 0xa8: {  // READ (10), READ (12)
                const uint64_t lba = be32(2);
                const uint64_t n = cdb[0] == 0x28 ? be16(7) : be32(6);
                if (lba + n > blocks) return check(5, 0x21, 0);
                if (!xfer(d, lba * 2048, n * 2048, prd, true, done)) return check(3, 0x11, 0);
                d2h(p, 0x50, 0);
                return true;
            }
            case 0x43: {  // READ TOC / PMA / ATIP
                const bool msf = cdb[1] & 2;
                const unsigned fmt = cdb[2] & 0xf ? cdb[2] & 0xf : cdb[9] >> 6;
                auto addr = [&](size_t at, uint32_t lba) {
                    if (msf) { const uint32_t f2 = lba + 150; out[at + 1] = (uint8_t)(f2 / 4500); out[at + 2] = (uint8_t)(f2 / 75 % 60); out[at + 3] = (uint8_t)(f2 % 75); }
                    else put32(at, lba);
                };
                if (fmt == 0) {
                    out.assign(20, 0);
                    out[1] = 18; out[2] = 1; out[3] = 1;
                    out[5] = 0x14; out[6] = 1; addr(8, 0);           // track 1: data
                    out[13] = 0x14; out[14] = 0xaa; addr(16, (uint32_t)blocks);  // lead-out
                } else if (fmt == 1) {
                    out.assign(12, 0);
                    out[1] = 10; out[2] = 1; out[3] = 1;
                    out[5] = 0x14; out[6] = 1; addr(8, 0);
                } else return check(5, 0x24, 0);
                alloc = be16(7);
                break;
            }
            case 0x46: {  // GET CONFIGURATION: the profile list and the current profile
                out.assign(16, 0);
                put32(0, 12);
                out[6] = 0; out[7] = dvd ? 0x10 : 0x08;
                out[8] = 0; out[9] = 0; out[10] = 0x03; out[11] = 4;  // feature 0: profile list
                out[12] = 0; out[13] = dvd ? 0x10 : 0x08; out[14] = 1;  // current
                alloc = be16(7);
                break;
            }
            case 0x4a: {  // GET EVENT STATUS NOTIFICATION (polled): media
                if (!(cdb[1] & 1)) return check(5, 0x24, 0);
                out.assign(8, 0);
                out[1] = 6; out[2] = 4; out[3] = 0x10;
                out[5] = 2;  // media present
                alloc = be16(7);
                break;
            }
            case 0x51:  // READ DISC INFORMATION
                out.assign(34, 0);
                out[1] = 32; out[2] = 0x0e; out[3] = 1; out[4] = 1; out[5] = 1; out[6] = 1;
                alloc = be16(7);
                break;
            case 0x5a: {  // MODE SENSE (10): the capabilities page, or none
                const unsigned page = cdb[2] & 0x3f;
                out.assign(8, 0);
                if (page == 0x2a || page == 0x3f) {
                    const uint8_t cap[28] = {0x2a, 26, 0x3f, 0, 0x71, 0x73, 0x29, 0x23, 0x10, 0x8a, 0, 2, 2, 0, 0x10, 0x8a};
                    out.insert(out.end(), cap, cap + sizeof cap);
                }
                out[1] = (uint8_t)(out.size() - 2);
                alloc = be16(7);
                break;
            }
            case 0xbd:  // MECHANISM STATUS
                out.assign(8, 0);
                alloc = be16(8);
                break;
            default: return check(5, 0x20, 0);  // invalid command
        }
        if (out.size() > alloc) out.resize(alloc);
        if (!out.empty()) done = toMem(out.data(), (uint32_t)out.size(), prd);
        d2h(p, 0x50, 0);
        return true;
    }
};

}  // namespace x86
}  // namespace vp
