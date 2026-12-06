// x86e1000.hpp - an Intel 82574L gigabit Ethernet controller on PCI
// Express (8086:10D3), the network adapter of mvplat's PC: operating systems
// have drivers for it out of the box (Linux e1000e, Windows). Written from
// Intel's public "82574 GbE Controller Family Datasheet":
//
//   BAR0  registers (128 KiB); BAR2  I/O window (IOADDR at 0, IODATA at 4)
//   NVM   read through EERD: the MAC address, checksum 0xBABA
//   PHY   through MDIC at PHY address 1: BMCR/BMSR/IDs/autonegotiation, the
//         link always up at 1000 Mb/s full duplex
//   RX    queue 0, legacy or extended descriptors (RFCTL.EXSTEN), address
//         filters (RA, MTA, unicast / multicast promiscuous, broadcast),
//         the CRC appended unless RCTL.SECRC strips it
//   TX    queue 0, legacy descriptors (with the CSO/CSS checksum) and the
//         extended context / data descriptors: IP and TCP/UDP checksum
//         insertion and TCP segmentation (TSO, IPv4 and IPv6)
//   IRQ   ICR / ICS / IMS / IMC / IAM with CTRL_EXT.IAME, MSI or INTx
//         (no MSI-X; interrupt moderation timers are kept but not run)
//
// Frames go to and come from a NetLink (netlink.hpp).
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "netlink.hpp"
#include "x86pci.hpp"

namespace vp {
namespace x86 {

struct E1000e : PciFn {
    NetLink link;
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

    E1000e() {
        name = "e1000e";
        ids(0x8086, 0x10d3, 0x020000, 0, 0x8086, 0x0000);
        cfg[0x3d] = 1;
        addBar(0, 0x20000, false);
        addBar(2, 0x20, true);
        // power management (PCI PM 1.2): D0 / D3hot
        addCap(0xc8, 0x01);
        w16(0xca, 0x0023);
        wm[0xcc] = 0x03;
        addMsi(0xd0);
        addCap(0xe0, 0x10);  // PCI Express, endpoint
        cfg[0xe2] = 0x02;
        w32(0xe4, 0x00008cc1);  // device capabilities: 256-byte payload, role-based errors
        wm[0xe8] = 0xff; wm[0xe9] = 0xff;  // device control
        w32(0xec, 0x00000c11);  // link: 2.5 GT/s, x1
        w16(0xf2, 0x1011);      // link status: x1, 2.5 GT/s, slot clock
        reset();
    }

    Acc barRead(unsigned i, uint64_t off, unsigned n, uint64_t& v) override {
        v = 0;
        if (i == 2) {
            if (off == 0) v = ioaddr_;
            else if (off == 4) v = reg(ioaddr_ & 0x1fffc);
            return Acc::Ok;
        }
        if (i != 0) return Acc::Ok;
        const unsigned o = (unsigned)off & ~3u;
        uint64_t r = reg(o);
        if (n == 8) r |= (uint64_t)reg(o + 4) << 32;
        v = r >> 8 * (off & 3);
        if (n < 8) v &= (1ull << 8 * n) - 1;
        return Acc::Ok;
    }
    Acc barWrite(unsigned i, uint64_t off, unsigned n, uint64_t v) override {
        if (i == 2) {
            if (off == 0) ioaddr_ = (uint32_t)v;
            else if (off == 4) set(ioaddr_ & 0x1fffc, (uint32_t)v);
            return Acc::Ok;
        }
        if (i != 0) return Acc::Ok;
        const unsigned o = (unsigned)off & ~3u;
        if (n == 8) { set(o, (uint32_t)v); set(o + 4, (uint32_t)(v >> 32)); return Acc::Ok; }
        if (n == 4) { set(o, (uint32_t)v); return Acc::Ok; }
        // a narrow write: merge into the register
        const unsigned sh = 8 * (unsigned)(off & 3);
        const uint32_t m = (n == 2 ? 0xffffu : 0xffu) << sh;
        set(o, (r_[o / 4] & ~m) | ((uint32_t)v << sh & m));
        return Acc::Ok;
    }

    bool live() const override { return link.live(); }
    uint64_t nextEventPs(uint64_t now) const override {
        if (!link.rx.empty() && rxReady()) return now + 1000000;  // 1 us
        return link.nextEventPs(now);
    }
    void advance(uint64_t now) override {
        link.poll(now);
        receive();
    }
    void resetFn() override { reset(); }

private:
    // register offsets
    enum : unsigned {
        CTRL = 0x0, STATUS = 0x8, EECD = 0x10, EERD = 0x14, CTRL_EXT = 0x18, MDIC = 0x20,
        ICR = 0xc0, ITR = 0xc4, ICS = 0xc8, IMS = 0xd0, IMC = 0xd8, IAM = 0xe0,
        RCTL = 0x100, TCTL = 0x400, PBA = 0x1000,
        RDBAL = 0x2800, RDBAH = 0x2804, RDLEN = 0x2808, RDH = 0x2810, RDT = 0x2818,
        TDBAL = 0x3800, TDBAH = 0x3804, TDLEN = 0x3808, TDH = 0x3810, TDT = 0x3818,
        STATS = 0x4000, RXCSUM = 0x5000, RFCTL = 0x5008, MTA = 0x5200, RA = 0x5400,
        SWSM = 0x5b50,
        GPRC = 0x4074, BPRC = 0x4078, MPRC = 0x407c, GPTC = 0x4080, GORCL = 0x4088, GORCH = 0x408c,
        GOTCL = 0x4090, GOTCH = 0x4094, TORL = 0x40c0, TORH = 0x40c4, TOTL = 0x40c8, TOTH = 0x40cc,
        TPR = 0x40d0, TPT = 0x40d4,
    };
    // interrupt causes
    enum : uint32_t { TXDW = 1, TXQE = 2, LSC = 4, RXDMT0 = 0x10, RXO = 0x40, RXT0 = 0x80, ASSERTED = 0x80000000u };

    std::vector<uint32_t> r_ = std::vector<uint32_t>(0x20000 / 4, 0);
    uint16_t nvm_[64] = {};
    uint16_t phy_[32] = {};
    uint32_t ioaddr_ = 0;
    // the transmit context (from a context descriptor)
    struct Ctx { uint8_t ipcss = 0, ipcso = 0, tucss = 0, tucso = 0, tucmd = 0, hdrlen = 0; uint16_t ipcse = 0, tucse = 0, mss = 0; uint32_t paylen = 0; };
    Ctx ctx_;
    std::vector<uint8_t> tx_;  // the frame being gathered
    uint8_t txPopts_ = 0;
    bool txTse_ = false, txLegacyIc_ = false;
    uint8_t txCso_ = 0, txCss_ = 0;

    uint32_t& R(unsigned o) { return r_[o / 4]; }
    uint32_t R(unsigned o) const { return r_[o / 4]; }

    void reset() {
        std::fill(r_.begin(), r_.end(), 0);
        R(STATUS) = 0x80 | 0x2 | 0x1;  // 1000 Mb/s, link up, full duplex
        R(EECD) = 0x100 | 0x200 | 2u << 11;  // NVM present, auto-read done, 256 words
        R(CTRL) = 0x40;  // set link up
        R(PBA) = 0x00140014;  // 20 KiB / 20 KiB
        R(RA) = (uint32_t)mac[0] | mac[1] << 8 | mac[2] << 16 | (uint32_t)mac[3] << 24;
        R(RA + 4) = (uint32_t)mac[4] | mac[5] << 8 | 0x80000000u;  // address valid
        R(0x0f00) = 0;  // EXTCNF_CTRL
        R(0x5b54) = 0;  // FWSM: no firmware
        // NVM: the MAC address, and the checksum word that makes words
        // 0x00..0x3f add up to 0xBABA
        memset(nvm_, 0, sizeof nvm_);
        for (unsigned k = 0; k < 3; k++) nvm_[k] = (uint16_t)(mac[2 * k] | mac[2 * k + 1] << 8);
        nvm_[0x08] = 0x1234; nvm_[0x09] = 0x5678;  // PBA number
        nvm_[0x0d] = 0x10d3; nvm_[0x0e] = 0x8086;  // device, vendor
        nvm_[0x0b] = 0x0000; nvm_[0x0c] = 0x8086;  // subsystem, its vendor
        uint16_t s = 0;
        for (unsigned k = 0; k < 0x3f; k++) s = (uint16_t)(s + nvm_[k]);
        nvm_[0x3f] = (uint16_t)(0xbaba - s);
        phyReset();
        tx_.clear();
        ctx_ = Ctx{};
        if (line) irq(false);
    }
    void phyReset() {
        memset(phy_, 0, sizeof phy_);
        phy_[0] = 0x1140;  // autonegotiation on, full duplex, 1000 Mb/s
        phy_[1] = 0x796d;  // link up, autonegotiation complete
        phy_[2] = 0x0141; phy_[3] = 0x0cb1;  // the BME1000 PHY
        phy_[4] = 0x0de1;
        phy_[5] = 0xcde1;  // the partner: everything
        phy_[6] = 0x000f;
        phy_[9] = 0x0e00;
        phy_[10] = 0x3c00;  // the partner: 1000BASE-T full duplex, receivers OK
        phy_[15] = 0x3000;
        phy_[17] = 0xac00;  // 1000 Mb/s, full duplex, resolved, link up
    }

    uint32_t reg(unsigned o) {
        if (o >= 0x20000) return 0;
        switch (o) {
            case ICR: {
                uint32_t v = R(ICR);
                if (v & R(IMS)) v |= ASSERTED;
                // cleared on read while an interrupt is asserted, or while none is enabled;
                // with CTRL_EXT.IAME the read also masks the IAM causes
                if ((v & ASSERTED) || !R(IMS)) {
                    if ((v & ASSERTED) && (R(CTRL_EXT) & (1u << 27))) R(IMS) &= ~R(IAM);
                    R(ICR) = 0;
                    update(false);
                }
                return v;
            }
            case STATUS: return (R(STATUS) & ~(1u << 19)) | ((R(CTRL) & 4) ? 0 : 1u << 19);  // GIO master enabled
            case SWSM: {  // the SMBI semaphore: set by a read that finds it clear
                const uint32_t v = R(SWSM);
                R(SWSM) |= 1;
                return v;
            }
            case IMC: case ICS: return 0;
            default: break;
        }
        if (o >= STATS && o < STATS + 0x100) {  // statistics: clear on read
            const uint32_t v = R(o);
            R(o) = 0;
            return v;
        }
        return R(o);
    }
    void set(unsigned o, uint32_t v) {
        if (o >= 0x20000) return;
        switch (o) {
            case CTRL:
                if (v & (1u << 26)) { reset(); return; }  // device reset
                if (v & (1u << 31)) phyReset();
                R(CTRL) = v & ~(1u << 26 | 1u << 31);
                return;
            case STATUS: return;
            case EECD: R(EECD) = (R(EECD) & 0x7f00) | (v & ~0x7f00u); return;
            case EERD:
                R(EERD) = v & ~2u;
                if (v & 1) {
                    const unsigned a = v >> 2 & 0x3fff;
                    R(EERD) = (v & 0xfffc) | 2u | (uint32_t)(a < 64 ? nvm_[a] : 0xffff) << 16;
                }
                return;
            case MDIC: {
                const unsigned regn = v >> 16 & 31, phy = v >> 21 & 31, op = v >> 26 & 3;
                uint32_t d = v & 0xffff;
                bool err = phy != 1;
                if (!err && op == 1) {  // write
                    if (regn == 0) {
                        if (d & 0x8000) phyReset();
                        phy_[0] = (uint16_t)(d & ~0x8200u);  // reset and restart autonegotiation clear themselves
                        if (d & 0x0200) R(ICR) |= LSC;
                    } else if (regn != 1 && regn != 2 && regn != 3 && regn != 17) phy_[regn] = (uint16_t)d;
                } else if (!err && op == 2) {
                    d = phy_[regn];
                }
                R(MDIC) = (v & 0x0fff0000u) | (d & 0xffff) | 1u << 28 | (err ? 1u << 30 : 0);
                if (v & (1u << 29)) { R(ICR) |= 0x200; update(true); }  // MDAC
                return;
            }
            case ICS: R(ICR) |= v; update(true); return;
            case IMS: R(IMS) |= v; update(true); return;
            case IMC: R(IMS) &= ~v; update(false); return;
            case ICR: R(ICR) &= ~v; update(false); return;  // write 1 to clear
            case RCTL: R(RCTL) = v; receive(); return;
            case RDT: R(RDT) = v & 0xffff; receive(); return;
            case RDH: R(RDH) = v & 0xffff; return;
            case TDT: R(TDT) = v & 0xffff; transmit(); return;
            case TCTL: R(TCTL) = v; transmit(); return;
            case SWSM: R(SWSM) = v; return;
            default: break;
        }
        R(o) = v;
    }

    // ------------------------------------------------------------ interrupts
    void update(bool event) {
        const bool lvl = (R(ICR) & R(IMS)) != 0;
        if (msiOn()) {
            if (lvl && event) { irq(false); irq(true); }
            else if (!lvl) irq(false);
            return;
        }
        irq(lvl);
    }
    void cause(uint32_t c) {
        R(ICR) |= c;
        update(true);
    }

    // ------------------------------------------------------------ receive
    unsigned rxCount() const { return R(RDLEN) / 16; }
    bool rxReady() const { return (R(RCTL) & 2) && rxCount() && R(RDH) != R(RDT) && master(); }
    unsigned bufSize() const {
        static const unsigned sz[4] = {2048, 1024, 512, 256};
        unsigned b = sz[R(RCTL) >> 16 & 3];
        if (R(RCTL) & (1u << 25)) b *= 16;  // BSEX
        return b;
    }
    bool accept(const std::vector<uint8_t>& f) const {
        const uint32_t rctl = R(RCTL);
        const uint8_t* d = f.data();
        if (rctl & 8) return true;  // unicast promiscuous
        if (d[0] & 1) {
            if (!memcmp(d, "\xff\xff\xff\xff\xff\xff", 6)) return rctl & (1u << 15);
            if (rctl & 0x10) return true;  // multicast promiscuous
            const unsigned mo = rctl >> 12 & 3;
            unsigned h;
            switch (mo) {
                case 0: h = (d[4] >> 4 | (unsigned)d[5] << 4); break;
                case 1: h = (d[4] >> 3 | (unsigned)d[5] << 5); break;
                case 2: h = (d[4] >> 2 | (unsigned)d[5] << 6); break;
                default: h = (d[4] | (unsigned)d[5] << 8); break;
            }
            h &= 0xfff;
            return R(MTA + (h >> 5) * 4) >> (h & 31) & 1;
        }
        for (unsigned k = 0; k < 16; k++) {
            const uint32_t lo = R(RA + 8 * k), hi = R(RA + 8 * k + 4);
            if (!(hi & 0x80000000u)) continue;
            const uint8_t a[6] = {(uint8_t)lo, (uint8_t)(lo >> 8), (uint8_t)(lo >> 16), (uint8_t)(lo >> 24), (uint8_t)hi, (uint8_t)(hi >> 8)};
            if (!memcmp(a, d, 6)) return true;
        }
        return false;
    }
    static uint32_t crc32(const uint8_t* p, size_t n) {
        uint32_t c = 0xffffffffu;
        for (size_t i = 0; i < n; i++) {
            c ^= p[i];
            for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320u & (0u - (c & 1)));
        }
        return ~c;
    }
    unsigned rxFree() const {
        const unsigned n = rxCount(), h = R(RDH), t = R(RDT);
        return t >= h ? t - h : n - h + t;
    }
    // Frames from the link go into the guest's receive buffers while it has
    // some; the rest wait for it to give more (RDT).
    void receive() {
        bool any = false;
        while (!link.rx.empty()) {
            if (!(R(RCTL) & 2)) { link.rx.pop_front(); continue; }  // receiver off: dropped
            std::vector<uint8_t>& f = link.rx.front();
            if (!accept(f)) { link.rx.pop_front(); continue; }
            if (!rxReady()) break;
            std::vector<uint8_t> b = f;
            if (!(R(RCTL) & (1u << 26))) {  // the CRC stays
                const uint32_t c = crc32(b.data(), b.size());
                for (int k = 0; k < 4; k++) b.push_back((uint8_t)(c >> 8 * k));
            }
            const unsigned bs = bufSize();
            if (rxFree() * bs < b.size()) break;
            const bool ext = R(RFCTL) & (1u << 15);
            const uint64_t ring = (uint64_t)R(RDBAH) << 32 | R(RDBAL);
            for (size_t off = 0; off < b.size(); off += bs) {
                const unsigned h = R(RDH);
                const uint64_t da = ring + 16ull * h;
                uint8_t desc[16];
                dmaRead(da, desc, 16);
                uint64_t buf;
                memcpy(&buf, desc, 8);
                const size_t k = std::min<size_t>(bs, b.size() - off);
                dmaWrite(buf, b.data() + off, k);
                const bool eop = off + k == b.size();
                const uint8_t st = (uint8_t)(1 | (eop ? 2 : 0) | 4);  // DD, EOP, IXSM: no checksum indication
                memset(desc, 0, 16);
                if (ext) {
                    desc[8] = st;
                    desc[12] = (uint8_t)k; desc[13] = (uint8_t)(k >> 8);
                } else {
                    memcpy(desc, &buf, 8);
                    desc[8] = (uint8_t)k; desc[9] = (uint8_t)(k >> 8);
                    desc[12] = st;
                }
                dmaWrite(da, desc, 16);
                R(RDH) = (h + 1) % rxCount();
            }
            stat(GPRC, 1); stat(TPR, 1);
            stat64(GORCL, b.size()); stat64(TORL, b.size());
            if (f[0] & 1) stat(!memcmp(f.data(), "\xff\xff\xff\xff\xff\xff", 6) ? BPRC : MPRC, 1);
            link.rx.pop_front();
            link.delivered();
            any = true;
        }
        if (any) {
            uint32_t c = RXT0;
            const unsigned rdmts = R(RCTL) >> 8 & 3;  // free below 1/2, 1/4, 1/8 of the ring
            if (rxCount() && rxFree() <= (rxCount() >> (rdmts + 1))) c |= RXDMT0;
            cause(c);
        }
    }
    void stat(unsigned o, uint32_t n) { R(o) += n; }
    void stat64(unsigned o, uint64_t n) {
        const uint64_t v = ((uint64_t)R(o + 4) << 32 | R(o)) + n;
        R(o) = (uint32_t)v; R(o + 4) = (uint32_t)(v >> 32);
    }

    // ------------------------------------------------------------ transmit
    static uint32_t sum(const uint8_t* p, size_t n, uint32_t s = 0) {
        for (size_t i = 0; i + 1 < n; i += 2) s += (uint32_t)p[i] << 8 | p[i + 1];
        if (n & 1) s += (uint32_t)p[n - 1] << 8;
        return s;
    }
    static uint16_t fold(uint32_t s) {
        while (s >> 16) s = (s & 0xffff) + (s >> 16);
        return (uint16_t)~s;
    }
    // The checksum of f[start..end] (end inclusive, 0: the frame's end), with
    // `extra` added, written at `at`.
    static void csum(std::vector<uint8_t>& f, unsigned start, unsigned at, unsigned end, uint32_t extra = 0) {
        if (start >= f.size() || at + 2 > f.size()) return;
        const size_t last = end && end < f.size() ? end : f.size() - 1;
        if (last < start) return;
        const uint16_t c = fold(sum(&f[start], last - start + 1, extra));
        f[at] = (uint8_t)(c >> 8); f[at + 1] = (uint8_t)c;
    }
    void out(std::vector<uint8_t> f) {
        stat(GPTC, 1); stat(TPT, 1);
        stat64(GOTCL, f.size()); stat64(TOTL, f.size());
        if (R(RCTL) & (1u << 6) /* loopback */) { link.rx.push_back(f); return; }
        link.send(std::move(f));
    }
    void transmit() {
        if (!(R(TCTL) & 2) || !master()) return;
        const unsigned n = R(TDLEN) / 16;
        if (!n) return;
        const uint64_t ring = (uint64_t)R(TDBAH) << 32 | R(TDBAL);
        bool done = false, rsDone = false;
        while (R(TDH) != R(TDT) && R(TDH) < n) {
            const unsigned h = R(TDH);
            const uint64_t da = ring + 16ull * h;
            uint8_t d[16];
            dmaRead(da, d, 16);
            uint64_t addr;
            uint32_t dw2, dw3;
            memcpy(&addr, d, 8);
            memcpy(&dw2, d + 8, 4);
            memcpy(&dw3, d + 12, 4);
            const bool dext = dw2 & (1u << 29);
            const unsigned dtyp = dw2 >> 20 & 15;
            bool rs = dw2 & (1u << 27);
            if (dext && dtyp == 0) {  // context
                ctx_.ipcss = d[0]; ctx_.ipcso = d[1]; ctx_.ipcse = (uint16_t)(d[2] | d[3] << 8);
                ctx_.tucss = d[4]; ctx_.tucso = d[5]; ctx_.tucse = (uint16_t)(d[6] | d[7] << 8);
                ctx_.paylen = dw2 & 0xfffff;
                ctx_.tucmd = (uint8_t)(dw2 >> 24);
                ctx_.hdrlen = (uint8_t)(dw3 >> 8);
                ctx_.mss = (uint16_t)(dw3 >> 16);
            } else {
                unsigned len;
                bool eop;
                if (dext) {  // data
                    len = dw2 & 0xfffff;
                    eop = dw2 & (1u << 24);
                    if (tx_.empty()) { txPopts_ = (uint8_t)(dw3 >> 8); txTse_ = dw2 & (1u << 26); txLegacyIc_ = false; }
                } else {  // legacy
                    len = dw2 & 0xffff;
                    eop = dw2 & (1u << 24);
                    txLegacyIc_ = dw2 & (1u << 26);
                    txCso_ = (uint8_t)(dw2 >> 16);
                    txCss_ = (uint8_t)(dw3 >> 8);
                    txPopts_ = 0; txTse_ = false;
                }
                const size_t at = tx_.size();
                if (len && at + len <= 256 * 1024) {
                    tx_.resize(at + len);
                    dmaRead(addr, &tx_[at], len);
                }
                if (eop) { frame(); tx_.clear(); }
            }
            if (rs) {
                d[12] |= 1;  // DD
                dmaWrite(da + 12, d + 12, 1);
                rsDone = true;
            }
            R(TDH) = (h + 1) % n;
            done = true;
        }
        if (done) cause((rsDone ? TXDW : 0) | (R(TDH) == R(TDT) ? TXQE : 0));
    }
    // A gathered frame: its offloads, then out.
    void frame() {
        std::vector<uint8_t>& f = tx_;
        if (txLegacyIc_) { csum(f, txCss_, txCso_, 0); out(f); return; }
        if (!txTse_) {
            if (txPopts_ & 1) csum(f, ctx_.ipcss, ctx_.ipcso, ctx_.ipcse);
            if (txPopts_ & 2) csum(f, ctx_.tucss, ctx_.tucso, ctx_.tucse);
            out(f);
            return;
        }
        // TCP segmentation: the header (hdrlen bytes) in front of each MSS of
        // the payload; lengths, IDs, sequence numbers and checksums fixed up
        const unsigned hl = ctx_.hdrlen, mss = ctx_.mss ? ctx_.mss : 1460;
        if (hl >= f.size() || hl < ctx_.tucss + 20u) { out(f); return; }
        const bool ip4 = ctx_.tucmd & 2, tcp = ctx_.tucmd & 1;
        const size_t pay = f.size() - hl;
        const unsigned ip = ctx_.ipcss, l4 = ctx_.tucss;
        uint32_t seq0 = 0;
        uint16_t id0 = 0;
        if (tcp) seq0 = (uint32_t)f[l4 + 4] << 24 | (uint32_t)f[l4 + 5] << 16 | (uint32_t)f[l4 + 6] << 8 | f[l4 + 7];
        if (ip4) id0 = (uint16_t)(f[ip + 4] << 8 | f[ip + 5]);
        const uint8_t flags0 = tcp ? f[l4 + 13] : 0;
        unsigned k = 0;
        for (size_t off = 0; off < pay; off += mss, k++) {
            const size_t m = std::min<size_t>(mss, pay - off);
            const bool last = off + m >= pay;
            std::vector<uint8_t> s(f.begin(), f.begin() + hl);
            s.insert(s.end(), f.begin() + (long)(hl + off), f.begin() + (long)(hl + off + m));
            if (ip4) {
                const unsigned tl = (unsigned)(s.size() - ip);
                s[ip + 2] = (uint8_t)(tl >> 8); s[ip + 3] = (uint8_t)tl;
                const uint16_t id = (uint16_t)(id0 + k);
                s[ip + 4] = (uint8_t)(id >> 8); s[ip + 5] = (uint8_t)id;
                if (txPopts_ & 1) {
                    s[ctx_.ipcso] = s[ctx_.ipcso + 1] = 0;
                    csum(s, ip, ctx_.ipcso, ctx_.ipcse ? ctx_.ipcse : l4 - 1);
                }
            } else {  // IPv6: the payload length
                const unsigned pl = (unsigned)(s.size() - ip - 40);
                s[ip + 4] = (uint8_t)(pl >> 8); s[ip + 5] = (uint8_t)pl;
            }
            const unsigned l4len = (unsigned)(s.size() - l4);
            if (tcp) {
                const uint32_t seq = seq0 + (uint32_t)off;
                for (int b = 0; b < 4; b++) s[l4 + 4 + b] = (uint8_t)(seq >> (24 - 8 * b));
                uint8_t fl = flags0;
                if (!last) fl &= (uint8_t)~0x09;  // FIN, PSH on the last only
                if (k) fl &= (uint8_t)~0x80;      // CWR on the first only
                s[l4 + 13] = fl;
            } else {
                s[l4 + 4] = (uint8_t)(l4len >> 8); s[l4 + 5] = (uint8_t)l4len;
            }
            // the driver put the pseudo-header's sum without the length there
            if (txPopts_ & 2) csum(s, l4, ctx_.tucso, 0, l4len);
            out(std::move(s));
        }
    }
};

}  // namespace x86
}  // namespace vp
