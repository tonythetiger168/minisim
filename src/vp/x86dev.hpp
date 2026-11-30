// x86dev.hpp - the PC devices of mvplat's x86-64 platform, written from
// their public specifications: the I/O APIC (82093AA datasheet), the HPET
// (IA-PC HPET specification 1.0a), the 8254 timer with port 0x61, the 8259
// interrupt controllers (in front of the first processor's LINT0, for
// firmware and software that does not use the I/O APIC), the CMOS
// clock (MC146818), the 8042's reset line, the ACPI reset and sleep ports,
// and the debug ports (0xe9 console, 0xf4 exit).
#pragma once

#include <ctime>

#include "bus.hpp"
#include "x86machine.hpp"

namespace vp {
namespace x86 {

class IoApic : public Device {
public:
    static constexpr unsigned PINS = 24;
    Machine* m = nullptr;
    IoApic() { type = "ioapic"; size = 0x1000; }
    void reset() {
        for (auto& e : red_) e = 0x10000;  // masked
        sel_ = 0;
        id_ = 0;
    }
    // A device's interrupt line (a pin, 0..23); level true = asserted.
    void set(unsigned pin, bool level) {
        if (pin >= PINS) return;
        const bool was = line_[pin];
        line_[pin] = level;
        const uint64_t e = red_[pin];
        const bool levelTrig = e >> 15 & 1;
        if (levelTrig) { if (level) deliver(pin); }
        else if (level && !was) deliver(pin);
    }
    void eoi(unsigned vec) {
        for (unsigned p = 0; p < PINS; p++) {
            uint64_t& e = red_[p];
            if ((e & 0xff) == vec && (e >> 15 & 1) && (e >> 14 & 1)) {
                e &= ~(1ull << 14);
                if (line_[p]) deliver(p);
            }
        }
    }
    Acc read(uint64_t off, unsigned, uint64_t& v, const Who&) override {
        if (off == 0) v = sel_;
        else if (off == 0x10) v = reg(sel_);
        else v = 0;
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned, uint64_t v, const Who&) override {
        if (off == 0) sel_ = (uint8_t)v;
        else if (off == 0x10) setReg(sel_, (uint32_t)v);
        else if (off == 0x40) eoi((unsigned)v & 0xff);
        return Acc::Ok;
    }

private:
    uint32_t reg(unsigned r) const {
        if (r == 0) return id_ << 24;
        if (r == 1) return (PINS - 1) << 16 | 0x20;
        if (r == 2) return id_ << 24;
        if (r >= 0x10 && r < 0x10 + 2 * PINS) {
            const uint64_t e = red_[(r - 0x10) / 2];
            return (r & 1) ? (uint32_t)(e >> 32) : (uint32_t)e;
        }
        return 0xffffffff;
    }
    void setReg(unsigned r, uint32_t v) {
        if (r == 0) { id_ = v >> 24 & 0xf; return; }
        if (r >= 0x10 && r < 0x10 + 2 * PINS) {
            const unsigned p = (r - 0x10) / 2;
            uint64_t& e = red_[p];
            if (r & 1) e = (e & 0xffffffffull) | (uint64_t)(v & 0xff000000) << 32;
            else e = (e & ~0xffffffffull) | (v & ~0x5000u) | (e & 0x5000);  // delivery status, remote IRR: read-only
            if (!(e >> 16 & 1) && line_[p] && (e >> 15 & 1)) deliver(p);
        }
    }
    void deliver(unsigned pin) {
        uint64_t& e = red_[pin];
        if (e >> 16 & 1) return;  // masked
        const bool levelTrig = e >> 15 & 1;
        if (levelTrig && (e >> 14 & 1)) return;  // waiting for the EOI
        if (levelTrig) e |= 1ull << 14;
        const unsigned mode = (unsigned)(e >> 8 & 7);
        const bool logical = e >> 11 & 1;
        const uint32_t dest = (uint32_t)(e >> 56);
        if (m) m->apicSend(nullptr, dest, logical, mode == 1 ? 0 : mode, (unsigned)(e & 0xff), levelTrig, 0, false);
    }
    uint64_t red_[PINS] = {};
    bool line_[PINS] = {};
    uint8_t sel_ = 0;
    uint32_t id_ = 0;
};

// HPET: 3 timers, a 64-bit counter at 100 MHz.
class Hpet : public Device {
public:
    static constexpr uint64_t PERIOD_FS = 10000000;  // 10 ns
    static constexpr unsigned N = 3;
    std::function<void(unsigned, bool)> irq;  // (I/O APIC pin, level)
    Hpet() { type = "hpet"; size = 0x400; }

    Acc read(uint64_t off, unsigned n, uint64_t& v, const Who& w) override {
        catchUp(w);
        const unsigned sh = (unsigned)(off & 7) * 8;
        uint64_t r = 0;
        const uint64_t a = off & ~7ull;
        if (a == 0x000) r = PERIOD_FS << 32 | 0x8000 | 0x2000 | (N - 1) << 8 | 1;
        else if (a == 0x010) r = conf_;
        else if (a == 0x020) r = status_;
        else if (a == 0x0f0) r = counter();
        else if (a >= 0x100 && a < 0x100 + 0x20 * N) {
            const unsigned t = (unsigned)(a - 0x100) / 0x20, k = (unsigned)(a - 0x100) % 0x20;
            const Timer& T = tm_[t];
            if (k == 0) r = (T.conf & 0x7f4e) | 0x30 | (uint64_t)(t == 0 ? 0x00f00004 : t == 1 ? 0x00f00100 : 0x00f00000) << 32;
            else if (k == 8) r = (T.conf & 0x100) ? (uint32_t)T.cmp : T.cmp;
            else r = 0;
        }
        v = (n == 8) ? r : (r >> sh) & ((1ull << (8 * n)) - 1);
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned n, uint64_t v, const Who& w) override {
        catchUp(w);
        const uint64_t a = off & ~7ull;
        const unsigned sh = (unsigned)(off & 7) * 8;
        auto merge = [&](uint64_t old) {
            if (n == 8) return v;
            const uint64_t m = ((1ull << (8 * n)) - 1) << sh;
            return (old & ~m) | ((v << sh) & m);
        };
        if (a == 0x010) {
            const uint64_t c = merge(conf_) & 3;
            const bool wasOn = conf_ & 1;
            if (!wasOn && (c & 1)) { startPs_ = nowPs_; }
            if (wasOn && !(c & 1)) { base_ = counter(); }
            conf_ = c;
            for (unsigned t = 0; t < N; t++) update(t);
        } else if (a == 0x020) {
            const uint64_t clr = merge(0);
            status_ &= ~clr;
            for (unsigned t = 0; t < N; t++) update(t);
        } else if (a == 0x0f0) {
            if (!(conf_ & 1)) base_ = merge(base_);
        } else if (a >= 0x100 && a < 0x100 + 0x20 * N) {
            const unsigned t = (unsigned)(a - 0x100) / 0x20, k = (unsigned)(a - 0x100) % 0x20;
            Timer& T = tm_[t];
            if (k == 0) {
                T.conf = merge(T.conf) & 0x7f4e;
                if (t > 0) T.conf &= ~8ull;  // only timer 0 is periodic
            } else if (k == 8) {
                uint64_t nv = merge(T.cmp);
                if (T.conf & 0x100) nv = (uint32_t)nv;
                if ((T.conf & 8) && (T.conf & 0x40)) { T.cmp = nv; T.conf &= ~0x40ull; }
                else if (T.conf & 8) T.period = nv - 0, T.cmp = nv;  // periodic: the period and the first match
                else T.cmp = nv;
                if (T.conf & 8) { if (!T.period) T.period = nv; }
                T.armed = true;
            }
            update(t);
        }
        return Acc::Ok;
    }
    void advance(uint64_t now) override { if (now > nowPs_) nowPs_ = now; fire(); }
    uint64_t nextEventPs(uint64_t now) const override {
        if (!(conf_ & 1)) return UINT64_MAX;
        uint64_t best = UINT64_MAX;
        const uint64_t cnt = counterAt(now);
        for (unsigned t = 0; t < N; t++) {
            const Timer& T = tm_[t];
            if (!(T.conf & 4) || !T.armed) continue;
            const uint64_t cmp = T.cmp;
            const uint64_t delta = (T.conf & 0x100) ? (uint32_t)(cmp - cnt) : cmp - cnt;
            const uint64_t ps = delta > (UINT64_MAX / 10001) ? UINT64_MAX : now + delta * (PERIOD_FS / 1000);
            best = std::min(best, ps);
        }
        return best;
    }
    bool live() const override {
        if (!(conf_ & 1)) return false;
        for (auto& T : tm_) if ((T.conf & 4) && T.armed) return true;
        return false;
    }

private:
    struct Timer {
        uint64_t conf = 0, cmp = ~0ull, period = 0;
        bool armed = false;
    };
    uint64_t counterAt(uint64_t ps) const {
        if (!(conf_ & 1)) return base_;
        return base_ + (ps - startPs_) / (PERIOD_FS / 1000);
    }
    uint64_t counter() const { return counterAt(nowPs_); }
    void catchUp(const Who& w) {
        if (!p) return;
        const uint64_t t = w.cycle * p->cyclePs();
        if (t > nowPs_) nowPs_ = t;
        fire();
    }
    unsigned pin(unsigned t) const {
        if (conf_ & 2) { if (t == 0) return 2; if (t == 1) return 8; }
        return (unsigned)(tm_[t].conf >> 9 & 0x1f);
    }
    void fire() {
        if (!(conf_ & 1)) return;
        const uint64_t cnt = counter();
        for (unsigned t = 0; t < N; t++) {
            Timer& T = tm_[t];
            if (!T.armed) continue;
            const bool m32 = T.conf & 0x100;
            const uint64_t d = m32 ? (uint32_t)(cnt - T.cmp) : cnt - T.cmp;
            const bool reached = m32 ? d < 0x80000000u : (int64_t)d >= 0;
            if (!reached) continue;
            if (T.conf & 8) {
                const uint64_t per = T.period ? T.period : 1;
                const uint64_t k = d / per + 1;
                T.cmp += k * per;
                if (m32) T.cmp = (uint32_t)T.cmp;
            } else T.armed = false;
            if (T.conf & 4) {
                if (T.conf & 2) { status_ |= 1ull << t; update(t); }
                else if (irq) { irq(pin(t), true); irq(pin(t), false); }
            }
        }
    }
    void update(unsigned t) {
        if (!irq) return;
        const Timer& T = tm_[t];
        if (T.conf & 2) irq(pin(t), (status_ >> t & 1) && (T.conf & 4));
    }
    uint64_t conf_ = 0, status_ = 0, base_ = 0, startPs_ = 0, nowPs_ = 0;
    Timer tm_[N];
};

// 8254 timer (ports 0x40..0x43) and port 0x61.
class Pit : public Device {
public:
    static constexpr uint64_t HZ = 1193182;
    std::function<void(bool)> irq0;
    Pit() { type = "pit"; size = 4; }  // 0x40..0x43; port 0x61 through Port61

    Acc read(uint64_t off, unsigned, uint64_t& v, const Who& w) override {
        catchUp(w);
        if (off == 0x21) {  // port 0x61
            const uint64_t ticks = nowPs_ / 15000000;  // refresh toggles every 15 us
            v = (p61_ & 3) | ((ticks & 1) ? 0x10 : 0) | (out(2) ? 0x20 : 0);
            return Acc::Ok;
        }
        if (off > 2) { v = 0xff; return Acc::Ok; }
        Ch& c = ch_[off];
        if (c.statusLatched) { c.statusLatched = false; v = c.status; return Acc::Ok; }
        uint16_t val;
        if (c.latched) val = c.latch;
        else val = count((unsigned)off);
        switch (c.rw) {
            case 1: v = val & 0xff; c.latched = false; break;
            case 2: v = val >> 8; c.latched = false; break;
            default:
                v = c.readHi ? val >> 8 : val & 0xff;
                if (c.readHi) c.latched = false;
                c.readHi = !c.readHi;
                break;
        }
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned, uint64_t v, const Who& w) override {
        catchUp(w);
        const uint8_t b = (uint8_t)v;
        if (off == 0x21) { p61_ = b & 0x0f; if (!(b & 1)) ch_[2].gateLow = true; else if (ch_[2].gateLow) { ch_[2].gateLow = false; ch_[2].start = nowPs_; } return Acc::Ok; }
        if (off == 3) {
            const unsigned sc = b >> 6;
            if (sc == 3) {  // read-back
                for (unsigned i = 0; i < 3; i++) {
                    if (!(b >> (1 + i) & 1)) continue;
                    Ch& c = ch_[i];
                    if (!(b & 0x20)) { c.latched = true; c.latch = count(i); c.readHi = false; }
                    if (!(b & 0x10)) { c.statusLatched = true; c.status = (uint8_t)((out(i) ? 0x80 : 0) | c.rw << 4 | c.mode << 1); }
                }
                return Acc::Ok;
            }
            Ch& c = ch_[sc];
            const unsigned rw = b >> 4 & 3;
            if (rw == 0) { c.latched = true; c.latch = count(sc); c.readHi = false; return Acc::Ok; }
            c.rw = rw;
            c.mode = b >> 1 & 7;
            if (c.mode > 5) c.mode -= 4;
            c.loaded = false;
            c.writeHi = false;
            c.readHi = false;
            if (sc == 0) { armed_ = false; }
            return Acc::Ok;
        }
        if (off > 2) return Acc::Ok;
        Ch& c = ch_[off];
        switch (c.rw) {
            case 1: c.reload = (uint16_t)((c.reload & 0xff00) | b); load((unsigned)off); break;
            case 2: c.reload = (uint16_t)((c.reload & 0xff) | b << 8); load((unsigned)off); break;
            default:
                if (!c.writeHi) { c.reload = (uint16_t)((c.reload & 0xff00) | b); c.writeHi = true; }
                else { c.reload = (uint16_t)((c.reload & 0xff) | b << 8); c.writeHi = false; load((unsigned)off); }
                break;
        }
        return Acc::Ok;
    }
    void advance(uint64_t now) override { if (now > nowPs_) nowPs_ = now; tick(); }
    uint64_t nextEventPs(uint64_t) const override { return armed_ ? nextPs_ : UINT64_MAX; }
    bool live() const override { return armed_; }

private:
    struct Ch {
        uint16_t reload = 0, latch = 0;
        uint8_t status = 0;
        unsigned rw = 3, mode = 0;
        bool loaded = false, latched = false, statusLatched = false, readHi = false, writeHi = false, gateLow = true;
        uint64_t start = 0;
    };
    uint64_t period(unsigned i) const { const uint64_t r = ch_[i].reload ? ch_[i].reload : 65536; return r; }
    uint64_t ticks(unsigned i) const {
        const Ch& c = ch_[i];
        if (i == 2 && !(p61_ & 1)) return 0;
        return nowPs_ > c.start ? (unsigned __int128)(nowPs_ - c.start) * HZ / 1000000000000ull : 0;
    }
    uint16_t count(unsigned i) const {
        const Ch& c = ch_[i];
        if (!c.loaded) return c.reload;
        const uint64_t t = ticks(i), per = period(i);
        if (c.mode == 0 || c.mode == 1 || c.mode == 4 || c.mode == 5) return t >= per ? (uint16_t)(0 - (t - per)) : (uint16_t)(per - t);
        return (uint16_t)(per - t % per);
    }
    bool out(unsigned i) const {
        const Ch& c = ch_[i];
        if (!c.loaded) return c.mode != 0;
        const uint64_t t = ticks(i), per = period(i);
        switch (c.mode) {
            case 0: return t >= per;
            case 2: return t % per != per - 1;
            case 3: return t % per < (per + 1) / 2;
            default: return true;
        }
    }
    void load(unsigned i) {
        Ch& c = ch_[i];
        c.loaded = true;
        c.start = nowPs_;
        if (i == 0) {
            armed_ = c.mode == 0 || c.mode == 2 || c.mode == 3;
            nextPs_ = c.start + psOf(period(0));
        }
    }
    static uint64_t psOf(uint64_t t) { return (uint64_t)((unsigned __int128)t * 1000000000000ull / HZ); }
    void catchUp(const Who& w) {
        if (!p) return;
        const uint64_t t = w.cycle * p->cyclePs();
        if (t > nowPs_) nowPs_ = t;
        tick();
    }
    void tick() {
        while (armed_ && nowPs_ >= nextPs_) {
            if (irq0) { irq0(true); irq0(false); }
            if (ch_[0].mode == 0) { armed_ = false; break; }
            const uint64_t per = psOf(period(0));
            nextPs_ += per;
            if (nextPs_ + 64 * per < nowPs_) nextPs_ = nowPs_ - (nowPs_ - nextPs_) % per + per;
        }
    }
    Ch ch_[3];
    uint8_t p61_ = 0;
    uint64_t nowPs_ = 0, nextPs_ = 0;
    bool armed_ = false;
};

// Port 0x61: the 8254's channel 2 gate and output.
class Port61 : public Device {
public:
    Pit* pit = nullptr;
    Port61() { type = "port61"; size = 1; }
    Acc read(uint64_t, unsigned n, uint64_t& v, const Who& w) override { return pit->read(0x21, n, v, w); }
    Acc write(uint64_t, unsigned n, uint64_t v, const Who& w) override { return pit->write(0x21, n, v, w); }
};

// One 8259A interrupt controller (Intel 8259A datasheet): ICW1..4, the mask
// (OCW1), EOIs and priority rotation (OCW2), reading IRR / ISR and polling
// (OCW3), special mask, automatic EOI, edge or level inputs (ICW1's LTIM, or
// the edge / level control register at 0x4d0 / 0x4d1). The master's output
// goes to the first processor's LINT0 (ExtINT, as in virtual wire mode, or
// straight to INTR while that APIC is off); the slave sits on input 2.
class Pic : public Device {
public:
    Machine* m = nullptr;
    Pic* slave = nullptr;   // on the master
    Pic* master = nullptr;  // on the slave
    uint8_t elcr = 0;       // level-triggered inputs (0x4d0 / 0x4d1)
    Pic() { type = "pic"; size = 2; }

    // An input line: level true = high.
    void input(unsigned irq, bool level) {
        const uint8_t b = (uint8_t)(1u << irq);
        const bool was = lines_ & b;
        if (level) lines_ |= b; else lines_ &= (uint8_t)~b;
        if (levelMode(irq)) { if (level) irr_ |= b; else irr_ &= (uint8_t)~b; }
        else if (level && !was) irr_ |= b;
        update();
    }
    // The interrupt acknowledge cycle: the vector, with the cascade.
    unsigned ack() {
        const int irq = best();
        if (irq < 0) {  // nothing left: the spurious IRQ 7
            update();
            return base_ | 7;
        }
        const uint8_t b = (uint8_t)(1u << irq);
        if (!levelMode((unsigned)irq)) irr_ &= (uint8_t)~b;
        else if (!(lines_ & b)) irr_ &= (uint8_t)~b;
        if (autoEoi_) { if (rotateAeoi_) prio_ = (uint8_t)((irq + 1) & 7); }
        else isr_ |= b;
        unsigned v = base_ | (unsigned)irq;
        if (slave && irq == 2 && !sngl_) v = slave->ack();
        update();
        return v;
    }
    bool output() const { return out_; }

    Acc read(uint64_t off, unsigned, uint64_t& v, const Who&) override {
        if (poll_) { poll_ = false; const int irq = best(); if (irq >= 0) { ack(); v = 0x80 | (unsigned)irq; } else v = 0; return Acc::Ok; }
        if (off == 1) v = imr_;
        else v = readIsr_ ? isr_ : irr_;
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned, uint64_t v, const Who&) override {
        const uint8_t b = (uint8_t)v;
        if (off == 0) {
            if (b & 0x10) {  // ICW1
                icw_ = 2;
                ic4_ = b & 1;
                sngl_ = b & 2;
                ltim_ = b & 8;
                imr_ = 0; isr_ = 0; irr_ = 0; prio_ = 0;
                specialMask_ = false; autoEoi_ = false; readIsr_ = false;
                irr_ = ltim_ ? lines_ : 0;
                update();
                return Acc::Ok;
            }
            if (b & 0x08) {  // OCW3
                if (b & 2) readIsr_ = b & 1;
                if (b & 4) poll_ = true;
                if (b & 0x40) specialMask_ = b & 0x20;
                update();
                return Acc::Ok;
            }
            // OCW2
            const unsigned cmd = b >> 5, lvl = b & 7;
            switch (cmd) {
                case 0: rotateAeoi_ = false; break;
                case 4: rotateAeoi_ = true; break;
                case 1: case 5: {  // non-specific EOI (and rotate)
                    const int irq = highestIsr();
                    if (irq >= 0) { isr_ &= (uint8_t)~(1u << irq); if (cmd == 5) prio_ = (uint8_t)((irq + 1) & 7); }
                    break;
                }
                case 3: isr_ &= (uint8_t)~(1u << lvl); break;                         // specific EOI
                case 7: isr_ &= (uint8_t)~(1u << lvl); prio_ = (uint8_t)((lvl + 1) & 7); break;  // and rotate
                case 6: prio_ = (uint8_t)((lvl + 1) & 7); break;                     // set priority
                default: break;
            }
            update();
            return Acc::Ok;
        }
        switch (icw_) {
            case 2: base_ = b & 0xf8; icw_ = sngl_ ? (ic4_ ? 4 : 0) : 3; return Acc::Ok;
            case 3: icw_ = ic4_ ? 4 : 0; return Acc::Ok;
            case 4: autoEoi_ = b & 2; icw_ = 0; return Acc::Ok;
            default: break;
        }
        imr_ = b;  // OCW1
        update();
        return Acc::Ok;
    }

private:
    bool levelMode(unsigned irq) const { return ltim_ || (elcr >> irq & 1) || (slave && irq == 2); }
    // The input with the highest priority, counting from prio_.
    int highestIsr() const {
        for (unsigned i = 0; i < 8; i++) { const unsigned q = (prio_ + i) & 7; if (isr_ >> q & 1) return (int)q; }
        return -1;
    }
    // The request to take: the first requested and unmasked input, counting
    // from the lowest priority's successor, unless one in service comes
    // first (in special mask mode, masked inputs in service do not count).
    int best() const {
        const uint8_t req = irr_ & (uint8_t)~imr_;
        if (!req) return -1;
        const uint8_t isr = specialMask_ ? (uint8_t)(isr_ & ~imr_) : isr_;
        for (unsigned i = 0; i < 8; i++) {
            const unsigned q = (prio_ + i) & 7;
            if (req >> q & 1) return (int)q;
            if (isr >> q & 1) return -1;
        }
        return -1;
    }
    void update() {
        const bool o = best() >= 0;
        if (o == out_) return;
        out_ = o;
        if (master) master->input(2, o);
        else if (m) m->extIntr(o);
    }
    uint8_t irr_ = 0, isr_ = 0, imr_ = 0xff, lines_ = 0, base_ = 0, prio_ = 0;
    unsigned icw_ = 0;
    bool ic4_ = false, sngl_ = false, ltim_ = false, autoEoi_ = false, rotateAeoi_ = false;
    bool readIsr_ = false, poll_ = false, specialMask_ = false, out_ = false;
};

// The edge / level control registers of the two 8259s (0x4d0, 0x4d1).
class Elcr : public Device {
public:
    Pic* pic[2] = {};
    Elcr() { type = "elcr"; size = 2; }
    Acc read(uint64_t off, unsigned n, uint64_t& v, const Who&) override {
        v = 0;
        for (unsigned i = 0; i < n && off + i < 2; i++) v |= (uint64_t)pic[off + i]->elcr << 8 * i;
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned n, uint64_t v, const Who&) override {
        for (unsigned i = 0; i < n && off + i < 2; i++)
            pic[off + i]->elcr = (uint8_t)(v >> 8 * i) & (off + i == 0 ? 0xf8 : 0xde);  // IRQ 0-2, 8, 13 are edge
        return Acc::Ok;
    }
};

// MC146818 clock at ports 0x70, 0x71: the time is `epoch` plus the simulated
// time, the same every run.
class Cmos : public Device {
public:
    int64_t epoch = 1767225600;  // 2026-01-01 00:00 UTC
    Cmos() { type = "cmos"; size = 2; ram_[0x0a] = 0x26; ram_[0x0b] = 0x02; ram_[0x0d] = 0x80; }
    void setByte(unsigned i, uint8_t v) { if (i < 128) ram_[i] = v; }
    Acc read(uint64_t off, unsigned, uint64_t& v, const Who& w) override {
        if (off == 0) { v = idx_; return Acc::Ok; }
        const unsigned i = idx_ & 0x7f;
        if (i <= 9 || i == 0x32) {
            const uint64_t ps = p ? w.cycle * p->cyclePs() : 0;
            const time_t t = (time_t)(epoch + (int64_t)(ps / 1000000000000ull));
            struct tm tm;
            gmtime_r(&t, &tm);
            int val = 0;
            switch (i) {
                case 0: val = tm.tm_sec; break;
                case 2: val = tm.tm_min; break;
                case 4: val = tm.tm_hour; break;
                case 6: val = tm.tm_wday + 1; break;
                case 7: val = tm.tm_mday; break;
                case 8: val = tm.tm_mon + 1; break;
                case 9: val = tm.tm_year % 100; break;
                case 0x32: val = 19 + tm.tm_year / 100; break;
                default: val = ram_[i]; v = (uint64_t)val; return Acc::Ok;
            }
            v = (ram_[0x0b] & 4) ? (uint64_t)val : (uint64_t)((val / 10) << 4 | val % 10);
            return Acc::Ok;
        }
        v = ram_[i];
        if (i == 0x0c) ram_[i] = 0;
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned, uint64_t v, const Who&) override {
        if (off == 0) idx_ = (uint8_t)v;
        else {
            const unsigned i = idx_ & 0x7f;
            if (i == 0x0a) ram_[i] = (uint8_t)((v & 0x7f) | 0);
            else if (i != 0x0c && i != 0x0d) ram_[i] = (uint8_t)v;
        }
        return Acc::Ok;
    }

private:
    uint8_t ram_[128] = {};
    uint8_t idx_ = 0;
};

// Small ports: the 8042 at 0x60 / 0x64 (only the reset line), port 0xcf9
// (reset), the debug console 0xe9, the exit port 0xf4 and port 0x80.
class PortMisc : public Device {
public:
    Machine* m = nullptr;
    unsigned at = 0;  // which one this is
    PortMisc(unsigned port, unsigned n) { type = "port"; base = port; size = n; at = port; }
    Acc read(uint64_t off, unsigned, uint64_t& v, const Who&) override {
        v = 0;
        if (at == 0x64) v = 0x1c;  // 8042 status: nothing to read, no input waiting
        if (at == 0xe9) v = 0xe9;
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned, uint64_t v, const Who&) override {
        switch (at) {
            case 0x64: if ((v & 0xff) == 0xfe) m->resetRequested = true; break;
            case 0xcf9: if (v & 4) m->resetRequested = true; break;
            case 0xe9: m->out(std::string(1, (char)v)); break;
            case 0xf4: m->requestExit((int)(v & 0xff)); break;
            default: break;
        }
        return Acc::Ok;
    }
};

// The ACPI sleep control register of a hardware-reduced platform: SLP_TYP 5
// with SLP_EN is soft-off.
// ACPI fixed hardware at I/O 0x600 (the FADT points here): PM1a event block
// 0x600 (status, enable), PM1a control 0x604 (SCI_EN reads 1: the system is
// in ACPI mode; SLP_TYP 5 with SLP_EN is soft-off, which ends the run) and
// the 32-bit PM timer at 0x608, 3.579545 MHz from the asking CPU's cycle.
class AcpiPm : public Device {
public:
    Machine* m = nullptr;
    AcpiPm() { type = "acpi-pm"; size = 12; }
    Acc read(uint64_t off, unsigned n, uint64_t& v, const Who& w) override {
        uint8_t r[12] = {};
        r[0] = (uint8_t)sts_; r[1] = (uint8_t)(sts_ >> 8);
        r[2] = (uint8_t)en_; r[3] = (uint8_t)(en_ >> 8);
        r[4] = (uint8_t)(cnt_ | 1); r[5] = (uint8_t)(cnt_ >> 8);
        if (off + n > 8) {
            const uint64_t ps = p ? w.cycle * p->cyclePs() : 0;
            const uint32_t t = (uint32_t)((unsigned __int128)ps * 3579545 / 1000000000000ull);
            memcpy(&r[8], &t, 4);
        }
        v = 0;
        for (unsigned i = 0; i < n && off + i < 12; i++) v |= (uint64_t)r[off + i] << 8 * i;
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned n, uint64_t v, const Who&) override {
        for (unsigned i = 0; i < n; i++) {
            const unsigned a = (unsigned)off + i;
            const uint16_t b = (uint16_t)(v >> 8 * i & 0xff);
            const unsigned sh = (a & 1) * 8;
            if (a < 2) sts_ &= (uint16_t)~(b << sh);  // write 1 to clear
            else if (a < 4) en_ = (uint16_t)((en_ & ~(0xff << sh)) | b << sh);
            else if (a < 6) cnt_ = (uint16_t)((cnt_ & ~(0xff << sh)) | b << sh);
        }
        if ((cnt_ & 0x2000) && ((cnt_ >> 10 & 7) == 5)) m->requestExit(0);
        cnt_ &= (uint16_t)~0x2000;  // SLP_EN reads 0
        return Acc::Ok;
    }

private:
    uint16_t sts_ = 0, en_ = 0, cnt_ = 1;
};

}  // namespace x86
}  // namespace vp
