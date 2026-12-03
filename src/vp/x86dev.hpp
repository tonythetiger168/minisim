// x86dev.hpp - the PC devices of mvplat's x86-64 platform, written from
// their public specifications: the I/O APIC (82093AA datasheet), the HPET
// (IA-PC HPET specification 1.0a), the 8254 timer with port 0x61, the 8259
// interrupt controllers (in front of the first processor's LINT0, for
// firmware and software that does not use the I/O APIC), the CMOS
// clock (MC146818), the 8042 with a PS/2 keyboard and mouse, the ACPI reset
// and sleep ports,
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
    void reset() override {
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
    void reset() override {
        conf_ = status_ = base_ = 0;
        for (unsigned t = 0; t < N; t++) { tm_[t] = Timer{}; if (irq) irq(pin(t), false); }
    }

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
    void reset() override {
        for (auto& c : ch_) c = Ch{};
        p61_ = 0;
        armed_ = false;
        if (irq0) irq0(false);
    }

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
    void reset() override {
        irr_ = isr_ = base_ = prio_ = 0;
        imr_ = 0xff;
        icw_ = 0;
        ic4_ = sngl_ = ltim_ = autoEoi_ = rotateAeoi_ = readIsr_ = poll_ = specialMask_ = false;
        elcr = 0;
        update();
    }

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
    void reset() override { idx_ = 0; }  // the battery-backed memory stays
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

// The 8042 keyboard controller with a PS/2 keyboard and a PS/2 mouse
// (IBM PC AT technical reference; the PS/2 keyboard and mouse command sets):
// data at port 0x60, status and controller commands at 0x64. The controller
// byte enables IRQ 1 and IRQ 12 and the translation of the keyboard's scan
// code set 2 to set 1; 0xfe and clearing bit 0 of the output port reset the
// machine. Keys come from -keys-at (text typed at a simulated time).
class I8042 : public Device {
public:
    Machine* m = nullptr;
    std::function<void(unsigned, bool)> irq;  // ISA IRQ 1 or 12
    std::vector<std::pair<uint64_t, std::string>> timed;  // text to type, at ps
    I8042() { type = "i8042"; size = 1; }
    void reset() override {
        out_.clear();
        ccb_ = 0x45 & ~0x01 & ~0x02; outPort_ = 0x03; last_ = pend_ = 0;
        sys_ = lastCmd_ = false;
        for (unsigned i = 0; i < 2; i++) if (irqUp_[i]) { irqUp_[i] = false; if (irq) irq(i ? 12 : 1, false); }
        kArg_ = 0; set_ = 2; kOn_ = true; f0_ = false;
        mArg_ = 0; rate_ = 100; res_ = 2; scale_ = 1; mid_ = 0;
        mOn_ = mRemote_ = false;
    }

    // status port and command port (0x64), through I8042Cmd
    uint8_t status() const {
        uint8_t s = 0x10 | (sys_ ? 4 : 0) | (lastCmd_ ? 8 : 0);
        if (!out_.empty()) s |= 1 | (out_.front().aux ? 0x20 : 0);
        return s;
    }
    void command(uint8_t c) {
        lastCmd_ = true;
        switch (c) {
            case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
            case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: case 0x2f:
            case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
            case 0x38: case 0x39: case 0x3a: case 0x3b: case 0x3c: case 0x3d: case 0x3e: case 0x3f:
                push(c == 0x20 ? ccb_ : ram_[c & 0x1f], false, true); break;
            case 0xa7: ccb_ |= 0x20; break;
            case 0xa8: ccb_ &= (uint8_t)~0x20; break;
            case 0xa9: push(0x00, false, true); break;
            case 0xaa: sys_ = true; push(0x55, false, true); break;
            case 0xab: push(0x00, false, true); break;
            case 0xad: ccb_ |= 0x10; break;
            case 0xae: ccb_ &= (uint8_t)~0x10; break;
            case 0xc0: push(0xa0, false, true); break;  // input port: no keylock
            case 0xd0: push(outPort_, false, true); break;
            case 0xfe: if (m) m->resetRequested = true; break;
            default:
                if (c >= 0x60 && c <= 0x7f) { pend_ = c; break; }
                if (c >= 0xd1 && c <= 0xd4) { pend_ = c; break; }
                if (c >= 0xf0 && !(c & 1)) { if (m) m->resetRequested = true; }  // pulse the reset line
                break;
        }
    }
    Acc read(uint64_t, unsigned, uint64_t& v, const Who&) override {
        if (out_.empty()) { v = last_; return Acc::Ok; }
        last_ = out_.front().b;
        v = last_;
        out_.erase(out_.begin());
        // reading empties the output buffer: the line drops, and the next
        // byte, if any, raises it again (an edge each)
        if (irq) {
            if (irqUp_[0]) { irqUp_[0] = false; irq(1, false); }
            if (irqUp_[1]) { irqUp_[1] = false; irq(12, false); }
        }
        kick();
        return Acc::Ok;
    }
    Acc write(uint64_t, unsigned, uint64_t v, const Who&) override {
        const uint8_t b = (uint8_t)v;
        lastCmd_ = false;
        if (pend_) {
            const uint8_t c = pend_;
            pend_ = 0;
            if (c == 0x60) ccb_ = b;
            else if (c > 0x60 && c <= 0x7f) ram_[c & 0x1f] = b;
            else if (c == 0xd1) { outPort_ = b; if (!(b & 1) && m) m->resetRequested = true; }
            else if (c == 0xd2) push(b, false, true);
            else if (c == 0xd3) push(b, true, true);
            else if (c == 0xd4) mouseCmd(b);
            kick();
            return Acc::Ok;
        }
        ccb_ &= (uint8_t)~0x10;  // writing to the keyboard enables its clock
        kbdCmd(b);
        kick();
        return Acc::Ok;
    }
    // A key from a host keyboard (a VNC client): an X11 keysym, pressed or
    // released. False for a keysym with no PC key.
    bool hostKeysym(uint32_t ks, bool down) {
        uint8_t code = 0;
        bool ext = false;
        if (!keysymCode(ks, code, ext)) return false;
        if (!kOn_ || (ccb_ & 0x10)) return true;
        if (ext) key(0xe0);
        if (!down) key(0xf0);
        key(code);
        kick();
        return true;
    }
    // Pointer motion from the host: dx right, dy down (screen), dz wheel
    // (positive down), buttons 1 left, 2 right, 4 middle. Becomes PS/2
    // packets while the guest has the mouse streaming.
    void hostMouse(int dx, int dy, int dz, unsigned buttons) {
        if (!mOn_ || mRemote_ || (ccb_ & 0x20)) return;
        dy = -dy;  // PS/2 counts up
        do {
            const int x = std::clamp(dx, -255, 255), y = std::clamp(dy, -255, 255), z = std::clamp(dz, -8, 7);
            dx -= x; dy -= y; dz -= z;
            push((uint8_t)(0x08 | (buttons & 7) | (x < 0 ? 0x10 : 0) | (y < 0 ? 0x20 : 0)), true);
            push((uint8_t)x, true);
            push((uint8_t)y, true);
            if (mid_ == 3) push((uint8_t)(z & 0x0f), true);
        } while (dx || dy || (mid_ == 3 && dz));
        kick();
    }
    // The set 2 make code of an X11 keysym, and whether it has the E0 prefix.
    static bool keysymCode(uint32_t ks, uint8_t& code, bool& ext) {
        ext = false;
        if (ks >= 0x20 && ks < 0x7f) {
            bool shift;
            code = keyOf((char)(ks >= 'A' && ks <= 'Z' ? ks + 32 : ks), shift);
            return code != 0;
        }
        if (ks >= 0xffbe && ks <= 0xffc9) {  // F1..F12
            static const uint8_t f[12] = {0x05, 0x06, 0x04, 0x0c, 0x03, 0x0b, 0x83, 0x0a, 0x01, 0x09, 0x78, 0x07};
            code = f[ks - 0xffbe];
            return true;
        }
        static const struct { uint32_t ks; uint8_t code; bool ext; } map[] = {
            {0xff08, 0x66, false}, {0xff09, 0x0d, false}, {0xfe20, 0x0d, false}, {0xff0d, 0x5a, false},
            {0xff1b, 0x76, false}, {0xff63, 0x70, true}, {0xffff, 0x71, true}, {0xff50, 0x6c, true},
            {0xff57, 0x69, true}, {0xff55, 0x7d, true}, {0xff56, 0x7a, true}, {0xff51, 0x6b, true},
            {0xff52, 0x75, true}, {0xff53, 0x74, true}, {0xff54, 0x72, true},
            {0xffe1, 0x12, false}, {0xffe2, 0x59, false}, {0xffe3, 0x14, false}, {0xffe4, 0x14, true},
            {0xffe9, 0x11, false}, {0xffea, 0x11, true}, {0xffe7, 0x1f, true}, {0xffe8, 0x27, true},
            {0xffeb, 0x1f, true}, {0xffec, 0x27, true}, {0xff67, 0x2f, true}, {0xfe03, 0x11, true},
            {0xffe5, 0x58, false}, {0xff7f, 0x77, false}, {0xff14, 0x7e, false},
            {0xff8d, 0x5a, true}, {0xffaf, 0x4a, true}, {0xffaa, 0x7c, false}, {0xffad, 0x7b, false},
            {0xffab, 0x79, false}, {0xffae, 0x71, false},
            {0xffb0, 0x70, false}, {0xffb1, 0x69, false}, {0xffb2, 0x72, false}, {0xffb3, 0x7a, false},
            {0xffb4, 0x6b, false}, {0xffb5, 0x73, false}, {0xffb6, 0x74, false}, {0xffb7, 0x6c, false},
            {0xffb8, 0x75, false}, {0xffb9, 0x7d, false}};
        for (auto& k : map) if (k.ks == ks) { code = k.code; ext = k.ext; return true; }
        return false;
    }

    bool live() const override { return !timed.empty(); }
    uint64_t nextEventPs(uint64_t) const override { return timed.empty() ? UINT64_MAX : timed.front().first; }
    void advance(uint64_t now) override {
        while (!timed.empty() && timed.front().first <= now) {
            typeText(timed.front().second);
            timed.erase(timed.begin());
        }
        kick();
    }

private:
    struct Byte { uint8_t b; bool aux, raw; };  // raw: from the controller, not translated
    std::vector<Byte> out_;
    uint8_t ccb_ = 0x45 & ~0x01 & ~0x02, outPort_ = 0x03, ram_[32] = {}, last_ = 0, pend_ = 0;
    bool sys_ = false, lastCmd_ = false, irqUp_[2] = {};
    // keyboard state
    uint8_t kArg_ = 0;  // a command waiting for its argument
    uint8_t set_ = 2;
    bool kOn_ = true;
    bool f0_ = false;    // translating: a set 2 break prefix seen
    // mouse state
    uint8_t mArg_ = 0, rate_ = 100, res_ = 2, scale_ = 1, mid_ = 0, rates_[3] = {};
    bool mOn_ = false, mRemote_ = false;

    void push(uint8_t b, bool aux, bool raw = false) { out_.push_back({b, aux, raw}); }
    // a byte from the keyboard: through the set 2 to set 1 translation when
    // the controller byte asks for it
    void key(uint8_t b) {
        if (!(ccb_ & 0x40)) { push(b, false); return; }
        if (b == 0xf0) { f0_ = true; return; }
        uint8_t t = b < 0x80 ? kXlat[b] : b == 0x83 ? 0x41 : b;  // F7 is the one set 2 code above 0x7f
        if (f0_) { t |= 0x80; f0_ = false; }
        push(t, false);
    }
    void kbdCmd(uint8_t b) {
        if (kArg_) {
            const uint8_t c = kArg_;
            kArg_ = 0;
            if (c == 0xf0) { key(0xfa); if (b == 0) key(set_ == 1 ? 0x43 : set_ == 2 ? 0x41 : 0x3f); else if (b <= 3) set_ = b; }
            else key(0xfa);  // 0xed LEDs, 0xf3 typematic
            return;
        }
        switch (b) {
            case 0xed: case 0xf3: case 0xf0: key(0xfa); kArg_ = b; break;
            case 0xee: key(0xee); break;
            case 0xf2: key(0xfa); key(0xab); key(0x83); break;
            case 0xf4: kOn_ = true; key(0xfa); break;
            case 0xf5: kOn_ = false; key(0xfa); break;
            case 0xf6: set_ = 2; key(0xfa); break;
            case 0xff: set_ = 2; kOn_ = true; key(0xfa); key(0xaa); break;
            default: key(0xfa); break;
        }
    }
    void mouseCmd(uint8_t b) {
        if (mArg_) {
            const uint8_t c = mArg_;
            mArg_ = 0;
            if (c == 0xf3) {
                rate_ = b;
                rates_[0] = rates_[1]; rates_[1] = rates_[2]; rates_[2] = b;
                if (rates_[0] == 200 && rates_[1] == 100 && rates_[2] == 80) mid_ = 3;  // the wheel mouse sequence
            } else if (c == 0xe8) res_ = b & 3;
            push(0xfa, true);
            return;
        }
        switch (b) {
            case 0xe6: scale_ = 1; push(0xfa, true); break;
            case 0xe7: scale_ = 2; push(0xfa, true); break;
            case 0xe8: case 0xf3: push(0xfa, true); mArg_ = b; break;
            case 0xe9:
                push(0xfa, true);
                push((uint8_t)((mRemote_ ? 0x40 : 0) | (mOn_ ? 0x20 : 0) | (scale_ == 2 ? 0x10 : 0)), true);
                push(res_, true);
                push(rate_, true);
                break;
            case 0xea: mRemote_ = false; push(0xfa, true); break;
            case 0xf0: mRemote_ = true; push(0xfa, true); break;
            case 0xeb: push(0xfa, true); push(0x08, true); push(0, true); push(0, true); if (mid_ == 3) push(0, true); break;
            case 0xf2: push(0xfa, true); push(mid_, true); break;
            case 0xf4: mOn_ = true; push(0xfa, true); break;
            case 0xf5: mOn_ = false; push(0xfa, true); break;
            case 0xf6: rate_ = 100; res_ = 2; scale_ = 1; push(0xfa, true); break;
            case 0xff: mOn_ = false; rate_ = 100; res_ = 2; scale_ = 1; mid_ = 0; push(0xfa, true); push(0xaa, true); push(0x00, true); break;
            default: push(0xfe, true); break;  // resend: not a command
        }
    }
    // A character typed: its key (with shift) pressed and released, in set 2.
    // TEXT with named keys in braces: {up} {down} {left} {right} {home}
    // {end} {pgup} {pgdn} {ins} {del} {f1}..{f12} {enter} {tab} {esc}
    // {space} {bs}, with modifiers as {alt+n}, {shift+tab}, {ctrl+alt+del};
    // a brace that starts no known key is typed as it is
    void typeText(const std::string& t) {
        for (size_t i = 0; i < t.size(); i++) {
            if (t[i] == '{') {
                const size_t e = t.find('}', i + 1);
                if (e != std::string::npos && e > i + 1 && namedKey(t.substr(i + 1, e - i - 1))) { i = e; continue; }
            }
            typeChar(t[i]);
        }
    }
    bool namedKey(std::string n) {
        for (auto& c : n) c = (char)tolower((unsigned char)c);
        std::vector<uint8_t> mods;
        for (;;) {
            const size_t plus = n.find('+');
            if (plus == std::string::npos || plus + 1 == n.size()) break;
            const std::string m = n.substr(0, plus);
            if (m == "shift") mods.push_back(0x12);
            else if (m == "ctrl") mods.push_back(0x14);
            else if (m == "alt") mods.push_back(0x11);
            else return false;
            n = n.substr(plus + 1);
        }
        static const struct { const char* name; uint8_t code; bool ext; } keys[] = {
            {"up", 0x75, true}, {"down", 0x72, true}, {"left", 0x6b, true}, {"right", 0x74, true},
            {"home", 0x6c, true}, {"end", 0x69, true}, {"pgup", 0x7d, true}, {"pgdn", 0x7a, true},
            {"ins", 0x70, true}, {"del", 0x71, true}, {"enter", 0x5a, false}, {"tab", 0x0d, false},
            {"esc", 0x76, false}, {"space", 0x29, false}, {"bs", 0x66, false},
            {"f1", 0x05, false}, {"f2", 0x06, false}, {"f3", 0x04, false}, {"f4", 0x0c, false},
            {"f5", 0x03, false}, {"f6", 0x0b, false}, {"f7", 0x83, false}, {"f8", 0x0a, false},
            {"f9", 0x01, false}, {"f10", 0x09, false}, {"f11", 0x78, false}, {"f12", 0x07, false}};
        uint8_t code = 0;
        bool ext = false, shift = false;
        for (auto& k : keys) if (n == k.name) { code = k.code; ext = k.ext; }
        if (!code && n.size() == 1) { code = keyOf(n[0], shift); if (shift) mods.push_back(0x12); }
        if (!code) return false;
        if (!kOn_ || (ccb_ & 0x10)) return true;
        for (uint8_t m : mods) key(m);
        if (ext) key(0xe0);
        key(code);
        if (ext) key(0xe0);
        key(0xf0); key(code);
        for (size_t i = mods.size(); i-- > 0;) { key(0xf0); key(mods[i]); }
        return true;
    }
    void typeChar(char ch) {
        if (!kOn_ || (ccb_ & 0x10)) return;
        bool shift = false;
        const uint8_t k = keyOf(ch, shift);
        if (!k) return;
        if (shift) key(0x12);
        key(k);
        key(0xf0); key(k);
        if (shift) { key(0xf0); key(0x12); }
    }
    static uint8_t keyOf(char ch, bool& shift) {
        static const char* lower = "`1234567890-=qwertyuiop[]\\asdfghjkl;'zxcvbnm,./";
        static const char* upper = "~!@#$%^&*()_+QWERTYUIOP{}|ASDFGHJKL:\"ZXCVBNM<>?";
        static const uint8_t codes[] = {0x0e, 0x16, 0x1e, 0x26, 0x25, 0x2e, 0x36, 0x3d, 0x3e, 0x46, 0x45, 0x4e, 0x55,
                                        0x15, 0x1d, 0x24, 0x2d, 0x2c, 0x35, 0x3c, 0x43, 0x44, 0x4d, 0x54, 0x5b, 0x5d,
                                        0x1c, 0x1b, 0x23, 0x2b, 0x34, 0x33, 0x3b, 0x42, 0x4b, 0x4c, 0x52,
                                        0x1a, 0x22, 0x21, 0x2a, 0x32, 0x31, 0x3a, 0x41, 0x49, 0x4a};
        if (ch == ' ') return 0x29;
        if (ch == '\n' || ch == '\r') return 0x5a;
        if (ch == '\t') return 0x0d;
        if (ch == '\b') return 0x66;
        if (ch == 0x1b) return 0x76;
        for (unsigned i = 0; lower[i]; i++) {
            if (lower[i] == ch) return codes[i];
            if (upper[i] == ch) { shift = true; return codes[i]; }
        }
        return 0;
    }
    // The interrupt for the byte at the front, rising when it is loaded.
    void kick() {
        const bool any = !out_.empty();
        const bool aux = any && out_.front().aux;
        const bool k = any && !aux && (ccb_ & 1);
        const bool a = any && aux && (ccb_ & 2);
        if (irq) {
            if (k != irqUp_[0]) { irqUp_[0] = k; irq(1, k); }
            if (a != irqUp_[1]) { irqUp_[1] = a; irq(12, a); }
        }
    }
    // the controller's translation of set 2 codes to set 1
    static constexpr uint8_t kXlat[128] = {
        0xff, 0x43, 0x41, 0x3f, 0x3d, 0x3b, 0x3c, 0x58, 0x64, 0x44, 0x42, 0x40, 0x3e, 0x0f, 0x29, 0x59,
        0x65, 0x38, 0x2a, 0x70, 0x1d, 0x10, 0x02, 0x5a, 0x66, 0x71, 0x2c, 0x1f, 0x1e, 0x11, 0x03, 0x5b,
        0x67, 0x2e, 0x2d, 0x20, 0x12, 0x05, 0x04, 0x5c, 0x68, 0x39, 0x2f, 0x21, 0x14, 0x13, 0x06, 0x5d,
        0x69, 0x31, 0x30, 0x23, 0x22, 0x15, 0x07, 0x5e, 0x6a, 0x72, 0x32, 0x24, 0x16, 0x08, 0x09, 0x5f,
        0x6b, 0x33, 0x25, 0x17, 0x18, 0x0b, 0x0a, 0x60, 0x6c, 0x34, 0x35, 0x26, 0x27, 0x19, 0x0c, 0x61,
        0x6d, 0x73, 0x28, 0x74, 0x1a, 0x0d, 0x62, 0x6e, 0x3a, 0x36, 0x1c, 0x1b, 0x75, 0x2b, 0x63, 0x76,
        0x55, 0x56, 0x77, 0x78, 0x79, 0x7a, 0x0e, 0x7b, 0x7c, 0x4f, 0x7d, 0x4b, 0x47, 0x7e, 0x7f, 0x6f,
        0x52, 0x53, 0x50, 0x4c, 0x4d, 0x48, 0x01, 0x45, 0x57, 0x4e, 0x51, 0x4a, 0x37, 0x49, 0x46, 0x54};
};

// Port 0x64 of the 8042: status on reads, controller commands on writes.
class I8042Cmd : public Device {
public:
    I8042* k = nullptr;
    I8042Cmd() { type = "i8042-cmd"; size = 1; }
    Acc read(uint64_t, unsigned, uint64_t& v, const Who&) override { v = k->status(); return Acc::Ok; }
    Acc write(uint64_t, unsigned, uint64_t v, const Who&) override { k->command((uint8_t)v); return Acc::Ok; }
};

// Small ports: port 0x92 (fast A20 and reset), the debug console 0xe9, the
// exit port 0xf4 and port 0x80.
class PortMisc : public Device {
public:
    Machine* m = nullptr;
    unsigned at = 0;  // which one this is
    PortMisc(unsigned port, unsigned n) { type = "port"; base = port; size = n; at = port; }
    Acc read(uint64_t off, unsigned, uint64_t& v, const Who&) override {
        v = 0;
        if (at == 0x92) v = a20_;
        if (at == 0xe9) v = 0xe9;
        return Acc::Ok;
    }
    Acc write(uint64_t off, unsigned, uint64_t v, const Who&) override {
        switch (at) {
            case 0x92: a20_ = (uint8_t)(v & 2); if (v & 1) m->resetRequested = true; break;
            case 0xe9: m->out(std::string(1, (char)v)); break;
            case 0xf4: m->requestExit((int)(v & 0xff)); break;
            default: break;
        }
        return Acc::Ok;
    }

private:
    uint8_t a20_ = 2;

public:
    void reset() override { a20_ = 2; }
};

// The ACPI sleep control register of a hardware-reduced platform: SLP_TYP 5
// with SLP_EN is soft-off.
// ACPI fixed hardware at I/O 0x600 (the FADT points here): PM1a event block
// 0x600 (status, enable), PM1a control 0x604 (SCI_EN reads 1: the system is
// in ACPI mode; SLP_TYP 0 or 5 with SLP_EN is soft-off, which ends the run) and
// the 32-bit PM timer at 0x608, 3.579545 MHz from the asking CPU's cycle.
class AcpiPm : public Device {
public:
    Machine* m = nullptr;
    AcpiPm() { type = "acpi-pm"; size = 12; }
    void reset() override { sts_ = en_ = 0; cnt_ = 1; }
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
        // soft-off: SLP_TYP 0 (what the DSDT's \_S5 says, and what OVMF
        // writes) or 5
        if ((cnt_ & 0x2000) && ((cnt_ >> 10 & 7) == 0 || (cnt_ >> 10 & 7) == 5)) m->requestExit(0);
        cnt_ &= (uint16_t)~0x2000;  // SLP_EN reads 0
        return Acc::Ok;
    }

private:
    uint16_t sts_ = 0, en_ = 0, cnt_ = 1;
};

}  // namespace x86
}  // namespace vp
