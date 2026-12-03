// x86machine.hpp - the x86-64 PC platform of mvplat: processors (x86.hpp),
// memory with the processors' paging, the I/O port space, the local APICs,
// interrupt and exception delivery, and the run loop. The instructions are
// in x86exec.inc (decoder and integer), x86sys.inc (system instructions,
// CPUID, MSRs), x86sse.inc (SSE to AVX2) and x86fpu.inc (x87); the PC
// devices (I/O APIC, HPET, PIT, CMOS clock, port 0x61) in x86dev.hpp.
//
// Written from the Intel SDM (volumes 2 and 3) and the AMD64 manuals. The
// processors take turns, a quantum of cycles each, one instruction a cycle;
// devices advance between quanta.
#pragma once

#include <algorithm>
#include <chrono>
#include <thread>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "bus.hpp"
#include "wtrack.hpp"
#include "x86.hpp"

namespace vp {
namespace x86 {

class IoApic;

// Feature switches the platform may turn off (CPUID follows them).
struct Features {
    bool sse3 = true, ssse3 = true, sse41 = true, sse42 = true, popcnt = true, avx = true, avx2 = true, fma = true, f16c = true;
    bool bmi1 = true, bmi2 = true, lzcnt = true, movbe = true, cx16 = true, x2apic = true;
    bool tscDeadline = true, rdtscp = true, nx = true, pdpe1gb = true, fsgsbase = false, xsave = true;
    bool rdrand = false;
    std::string vendor = "MvplatX86CPU";
    uint32_t signature = 0x000606a0;  // CPUID 1 EAX: family 6; model and stepping name no product
};

class Machine : public Platform {
public:
    Bus bus;   // memory
    Bus io;    // I/O ports (a device's base is its first port)
    std::vector<std::unique_ptr<Cpu>> cpus;
    IoApic* ioapic = nullptr;
    Features feat;
    uint64_t cyclePs_ = 1000;  // 1 GHz
    bool paceInit_ = false;
    std::chrono::steady_clock::time_point paceWall_;
    uint64_t paceSim_ = 0;
    uint64_t quantum = 10000;
    uint64_t maxCycles = UINT64_MAX;
    std::atomic<bool> exit_{false};
    int exitCode = 0;
    bool quiet = false;
    unsigned undefReports = 0;
    bool mt = false;
    unsigned threads = 0;
    std::recursive_mutex devMu_;
    std::atomic<uint64_t> tscFloor_{0};
    std::string program;
    std::function<void(const std::string&)> output = [](const std::string& s) { std::cout << s << std::flush; };
    std::function<void(unsigned, bool)> irqHook;  // setIrq: to the I/O APIC (x86dev.hpp)
    bool resetRequested = false;
    // Called on the simulator's thread once each pass of the run loop (a
    // host display or input, such as the VNC server, hooks in here).
    std::function<void()> poll;
    // Keep simulated time from running ahead of the wall clock while every
    // processor idles (an interactive session), and never end the run for
    // want of an interrupt: the host may still send one.
    bool pace = false;
    bool reboot = false;     // a reset restarts the system (firmware runs) instead of ending the run
    unsigned resets = 0;
    bool fastOn = !getenv("MVPLAT_X86_NOCACHE");  // the decoded-instruction cache (x86fast.inc)
    bool jitOn = fastOn && !getenv("MVPLAT_X86_NOJIT");
    bool msrLog = getenv("MVPLAT_X86_MSRLOG") != nullptr;  // report MSRs the model does not have  // the translator (x86jit.inc)
    uint64_t traceLeft = getenv("MVPLAT_X86_TRACE") ? strtoull(getenv("MVPLAT_X86_TRACE"), nullptr, 0) : 0;

    // Platform
    void setIrq(unsigned src, bool level) override { if (irqHook) irqHook(src, level); }
    unsigned hartCount() const override { return (unsigned)cpus.size(); }
    uint64_t tickPs() const override { return cyclePs_; }
    uint64_t cyclePs() const override { return cyclePs_; }
    void requestExit(int code) override { exit_ = true; exitCode = code; }
    void irqChanged() override {}
    void out(const std::string& s) override { output(s); }
    bool masterRead(uint64_t a, uint8_t& v, const Device*) override {
        Device* d = bus.find(a);
        if (!d) return false;
        if (d->memory()) { v = d->memory()[a - d->base]; return true; }
        uint64_t x;
        if (d->read(a - d->base, 1, x, Who{}) != Acc::Ok) return false;
        v = (uint8_t)x;
        return true;
    }
    bool masterWrite(uint64_t a, uint8_t v, const Device*) override {
        Device* d = bus.find(a);
        if (!d) return false;
        if (d->memory()) { if (!d->writable()) return false; d->memory()[a - d->base] = v; return true; }
        return d->write(a - d->base, 1, v, Who{}) == Acc::Ok;
    }
    uint8_t* memSpan(uint64_t a, uint64_t n, bool write) override {
        Device* d = bus.find(a);
        if (!d || !d->memory() || a + n > d->base + d->size || (write && !d->writable())) return nullptr;
        return d->memory() + (a - d->base);
    }

    struct DevLock {
        std::recursive_mutex* m;
        explicit DevLock(Machine& M) : m(M.mt ? &M.devMu_ : nullptr) { if (m) m->lock(); }
        ~DevLock() { if (m) m->unlock(); }
    };

    void addCpus(unsigned n) {
        for (unsigned i = 0; i < n; i++) {
            auto c = std::make_unique<Cpu>();
            c->id = i;
            c->apic.id = i;
            c->apicBase = 0xfee00000 | (i == 0 ? 0x100 : 0) | 0x800;  // BSP, enabled
            reset(*c);
            c->waitSipi = i != 0;
            cpus.push_back(std::move(c));
        }
    }

    // Power-on / INIT state (SDM vol. 3, 10.1.1): real mode at F000:FFF0.
    void reset(Cpu& c, bool init = false) {
        std::memset(c.r, 0, sizeof c.r);
        c.r[2] = 0x600;  // EDX: family 6 (as a reset value only)
        c.rip = 0xfff0;
        c.fl = 2;
        for (auto& s : c.sg) { s = Seg{}; }
        c.sg[CS].sel = 0xf000;
        c.sg[CS].base = 0xffff0000;
        c.sg[CS].attr = 0x9b;
        c.ldtr = Seg{};
        c.ldtr.attr = 0x82;
        c.tr = Seg{};
        c.tr.attr = 0x8b;
        c.gdtBase = c.idtBase = 0;
        c.gdtLim = c.idtLim = 0xffff;
        c.cr0 = CR0_ET | CR0_CD | CR0_NW | (init ? c.cr0 & (CR0_CD | CR0_NW) : 0);
        c.cr2 = c.cr3 = c.cr4 = 0;
        c.efer = 0;
        c.xcr0 = 1;
        c.cpl = 0;
        c.halted = c.intShadow = c.nmiBlocked = false;
        c.mxcsr = 0x1f80;
        c.fcw = 0x40;
        c.fsw = 0;
        c.ftw = 0;
        Lapic& a = c.apic;
        uint32_t id = a.id;
        bool x2 = false;
        a = Lapic{};
        a.id = id;
        a.x2 = x2;
        if (!init) c.apicBase = (c.apicBase & ~0xc00ull) | 0x800;
        c.flushTlb();
    }

    // A system reset with the firmware: every device back to its power-on
    // state (memory kept), the first processor at the reset vector, the
    // others waiting for a start-up IPI. Time goes on.
    void systemReset() {
        resetRequested = false;
        exitCode = 0;
        resets++;
        if (!quiet) std::cerr << "mvplat: the system resets\n";
        for (auto& d : bus.devices()) d->reset();
        for (auto& d : io.devices()) d->reset();
        intr_.store(false, std::memory_order_release);
        for (auto& c : cpus) {
            reset(*c);
            c->waitSipi = c->id != 0;
            c->pending.store(false, std::memory_order_release);
            c->nmiPending = c->initPending = false;
            c->sipiVector = -1;
            c->faultDepth = 0;
            c->apic.timerFire = UINT64_MAX;
            if (c->jit) c->jit->flush();
        }
    }

    // ------------------------------------------------------------ the run
    uint64_t now() const {
        uint64_t t = UINT64_MAX;
        for (auto& c : cpus) if (!c->waitSipi) t = std::min(t, c->cycle);
        if (t == UINT64_MAX) for (auto& c : cpus) t = std::min(t, c->cycle);
        return t;
    }
    uint64_t instructions() const {
        uint64_t n = 0;
        for (auto& c : cpus) n += c->insns;
        return n;
    }

    int run() {
        for (auto& d : bus.devices()) d->start();
        for (auto& d : io.devices()) d->start();
        while (!exit_) {
            const uint64_t t0 = now();
            if (t0 >= maxCycles) break;
            uint64_t end = std::min(maxCycles, t0 + quantum);
            const uint64_t nowPs = t0 * cyclePs_;
            auto cut = [&](Bus& b) {
                for (auto& d : b.devices()) {
                    uint64_t e = d->nextEventPs(nowPs);
                    if (e != UINT64_MAX) end = std::min(end, std::max(t0 + 1, e / cyclePs_ + 1));
                }
            };
            cut(bus);
            cut(io);
            for (auto& c : cpus)
                if (!c->waitSipi && c->apic.timerFire > t0) end = std::min(end, c->apic.timerFire);
            bool ran = false;
            for (auto& c : cpus) {
                if (c->waitSipi && !c->pending) { if (c->cycle < end) c->cycle = end; continue; }
                if (runCpu(*c, end)) ran = true;
                if (exit_) break;
            }
            if (resetRequested) {
                if (reboot) { systemReset(); continue; }
                if (!quiet && exitCode == 0) std::cerr << "mvplat: the system asked for a reset\n";
                break;
            }
            if (poll) poll();
            const uint64_t t1 = now();
            for (auto& d : bus.devices()) d->advance(t1 * cyclePs_);
            for (auto& d : io.devices()) d->advance(t1 * cyclePs_);
            if (!ran) {
                uint64_t next = UINT64_MAX;
                for (auto& c : cpus) if (!c->waitSipi) next = std::min(next, c->apic.timerFire);
                auto ev = [&](Bus& b) {
                    for (auto& d : b.devices()) {
                        uint64_t e = d->nextEventPs(t1 * cyclePs_);
                        if (e != UINT64_MAX) next = std::min(next, e / cyclePs_ + 1);
                    }
                };
                ev(bus);
                ev(io);
                bool live = false;
                for (auto& d : bus.devices()) live |= d->live();
                for (auto& d : io.devices()) live |= d->live();
                bool any = false;
                for (auto& c : cpus) any |= c->pending.load();
                if (any) continue;
                if (next == UINT64_MAX && !live && !pace) {
                    if (!quiet) std::cerr << "mvplat: every processor waits for an interrupt that cannot come\n";
                    exitCode = 3;
                    break;
                }
                if (next == UINT64_MAX) next = t1 + quantum;
                next = std::min(next, maxCycles);
                if (pace) next = paceTo(t1, next);
                for (auto& c : cpus) if (c->cycle < next) c->cycle = next;
            }
        }
        for (auto& d : bus.devices()) d->finish();
        for (auto& d : io.devices()) d->finish();
        return exitCode;
    }

    // An idle skip from t1 to next, paced: simulated time may be behind the
    // wall clock (then it catches up at once) but not ahead of it; the skip
    // is cut to 10 ms of wall time so the host is polled often.
    uint64_t paceTo(uint64_t t1, uint64_t next) {
        using clk = std::chrono::steady_clock;
        if (!paceInit_) { paceInit_ = true; paceWall_ = clk::now(); paceSim_ = t1; }
        const uint64_t step = 10000000000ull / cyclePs_;  // 10 ms in cycles
        if (next > t1 + step) next = t1 + step;
        const auto simNs = std::chrono::nanoseconds((next - paceSim_) * cyclePs_ / 1000);
        const auto wall = clk::now() - paceWall_;
        if (simNs > wall) {
            const auto ahead = simNs - wall;
            if (ahead > std::chrono::seconds(1)) { paceWall_ = clk::now(); paceSim_ = next; }  // simulated time jumped: start again
            else std::this_thread::sleep_for(ahead);
        }
        return next;
    }

    // Runs one processor up to cycle `end`. False when it only waited.
    bool runCpu(Cpu& c, uint64_t end) {
        bool ran = false;
        while (c.cycle < end && !exit_) {
            if (c.cycle >= c.apic.timerFire) apicTimer(c);
            if (c.pending.load(std::memory_order_relaxed) || c.nmiPending) {
                if (!c.intShadow) interruptCheck(c);
                if (c.waitSipi) { c.cycle = end; break; }
            }
            if (c.halted) { c.cycle = std::min(end, c.apic.timerFire > c.cycle ? c.apic.timerFire : end); continue; }
            ran = true;
            if (!traceLeft) {
                // the common case: straight-line instructions up to the next timer event
                while (c.cycle < end && c.cycle < c.apic.timerFire) {
                    if (jitOn && c.long64() && !(c.fl & F_TF)) {
                        if (const unsigned k = jitRun(c, std::min(end, c.apic.timerFire) - c.cycle)) {
                            c.cycle += k;
                            c.insns += k;
                            c.jitInsns += k;
                            if (c.pending.load(std::memory_order_relaxed) || c.nmiPending || c.halted || exit_ || resetRequested) break;
                            continue;
                        }
                    }
                    step(c);
                    c.cycle++;
                    c.insns++;
                    if (c.pending.load(std::memory_order_relaxed) || c.nmiPending || c.halted || exit_ || resetRequested) break;
                }
                if (resetRequested) break;
                continue;
            }
            if (traceLeft) {
                traceLeft--;
                fprintf(stderr, "x86 %u: [%x %llx] %04x:%016llx rax=%llx rcx=%llx rdx=%llx rbx=%llx rsp=%llx rbp=%llx rsi=%llx rdi=%llx fl=%llx\n", c.id, c.sg[CS].attr, (unsigned long long)c.efer, c.sg[CS].sel,
                        (unsigned long long)c.rip, (unsigned long long)c.r[0], (unsigned long long)c.r[1], (unsigned long long)c.r[2],
                        (unsigned long long)c.r[3], (unsigned long long)c.r[4], (unsigned long long)c.r[5], (unsigned long long)c.r[6],
                        (unsigned long long)c.r[7], (unsigned long long)c.fl);
            }
            step(c);
            c.cycle++;
            c.insns++;
            if (resetRequested) break;
        }
        return ran;
    }

    // ------------------------------------------------------ the local APIC
    // Something for processor `t`'s APIC: a fixed vector (edge, or level
    // with `level` set for the TMR), NMI, INIT or start-up.
    void apicAccept(Cpu& t, unsigned mode, unsigned vec, bool level) {
        DevLock l(*this);
        switch (mode) {
            case 0: case 1:  // fixed, lowest priority
                if (vec < 16) { Lapic::setBit(t.apic.irr, 0); break; }  // illegal vector: error, ignored
                Lapic::setBit(t.apic.irr, vec);
                if (level) Lapic::setBit(t.apic.tmr, vec); else Lapic::clrBit(t.apic.tmr, vec);
                break;
            case 4: t.nmiPending = true; break;
            case 5: t.initPending = true; t.sipiVector = -1; break;  // a STARTUP after it, before the processor runs, still counts
            case 6: if ((t.waitSipi || t.initPending) && t.sipiVector < 0) t.sipiVector = (int)vec; break;
            default: return;  // SMI, ExtINT: none here
        }
        t.halted = t.halted && true;
        t.pending.store(true, std::memory_order_release);
    }
    // Is processor t one of the destinations?
    bool apicMatch(Cpu& t, uint32_t dest, bool logical, bool x2) {
        const Lapic& a = t.apic;
        if (!logical) return x2 ? (dest == 0xffffffff || dest == a.id) : ((dest & 0xff) == 0xff || (dest & 0xff) == (a.id & 0xff));
        if (x2 || a.x2) {
            if (dest == 0xffffffff) return true;
            uint32_t ldr = a.x2 ? ((a.id >> 4) << 16 | 1u << (a.id & 15)) : a.ldr;
            return (dest >> 16) == (ldr >> 16) && (dest & ldr & 0xffff);
        }
        const uint32_t ldr = a.ldr >> 24;
        dest &= 0xff;
        if (dest == 0xff) return true;
        if ((a.dfr >> 28) == 0xf) return (ldr & dest) != 0;    // flat
        return (ldr >> 4) == (dest >> 4) && (ldr & dest & 0xf);  // cluster
    }
    // An interrupt message (from an I/O APIC, an MSI or an IPI).
    void apicSend(Cpu* from, uint32_t dest, bool logical, unsigned mode, unsigned vec, bool level, unsigned shorthand, bool x2) {
        for (auto& tp : cpus) {
            Cpu& t = *tp;
            bool hit = false;
            switch (shorthand) {
                case 0: hit = apicMatch(t, dest, logical, x2); break;
                case 1: hit = &t == from; break;
                case 2: hit = true; break;
                case 3: hit = &t != from; break;
            }
            if (!hit) continue;
            if (!(t.apic.svr & 0x100) && mode <= 1) continue;  // a disabled APIC takes no fixed interrupts
            apicAccept(t, mode, vec, level);
            if (mode == 1 && shorthand == 0) break;  // lowest priority: one of them
        }
    }
    std::function<void(unsigned)> eoiHook;  // level EOIs to the I/O APIC
    // The 8259's output (x86dev.hpp) on the first processor's LINT0, and
    // its interrupt acknowledge, which gives the vector.
    std::atomic<bool> intr_{false};
    std::function<unsigned()> intAck;
    void extIntr(bool level) {
        intr_.store(level, std::memory_order_release);
        if (level && !cpus.empty()) cpus[0]->pending.store(true, std::memory_order_release);
    }
    // Does LINT0 pass the 8259's interrupt: the APIC is off, or LINT0 is
    // unmasked with ExtINT delivery (virtual wire mode).
    static bool lint0Ext(const Cpu& c) {
        if (!(c.apicBase & 0x800)) return true;
        const uint32_t l = c.apic.lvt[Lapic::L_LINT0];
        return !(l & 0x10000) && (l >> 8 & 7) == 7;
    }
    void apicEoi(Cpu& c) {
        int v = Lapic::highest(c.apic.isr);
        if (v < 0) return;
        Lapic::clrBit(c.apic.isr, (unsigned)v);
        c.pending = true;
        if (Lapic::bit(c.apic.tmr, (unsigned)v) && eoiHook) { DevLock l(*this); eoiHook((unsigned)v); }
    }
    uint64_t apicDivisor(const Lapic& a) const {
        unsigned d = (a.divide & 3) | (a.divide >> 1 & 4);
        return d == 7 ? 1 : 2ull << d;
    }
    void apicTimerArm(Cpu& c) {
        Lapic& a = c.apic;
        const unsigned mode = a.lvt[Lapic::L_TIMER] >> 17 & 3;
        if (mode == 2) {  // TSC deadline
            if (!a.tscDeadline) { a.timerFire = UINT64_MAX; return; }
            int64_t cyc = (int64_t)a.tscDeadline - c.tscOffset;
            a.timerFire = cyc <= (int64_t)c.cycle ? c.cycle : (uint64_t)cyc;
            return;
        }
        if (!a.initCount) { a.timerFire = UINT64_MAX; return; }
        const uint64_t per = (uint64_t)a.initCount * apicDivisor(a);
        uint64_t f = a.timerStart + per;
        if (f <= c.cycle) {
            if (mode == 1) f = c.cycle + per - (c.cycle - a.timerStart) % per;  // periodic: the next boundary
            else f = UINT64_MAX;  // one-shot: it counted down to 0 already
        }
        a.timerFire = f;
    }
    uint32_t apicCurrent(const Cpu& c) const {
        const Lapic& a = c.apic;
        if (!a.initCount || (a.lvt[Lapic::L_TIMER] >> 17 & 3) == 2) return 0;
        uint64_t el = (c.cycle - a.timerStart) / apicDivisor(a);
        if ((a.lvt[Lapic::L_TIMER] >> 17 & 3) == 1) return a.initCount - (uint32_t)(el % a.initCount);
        return el >= a.initCount ? 0 : a.initCount - (uint32_t)el;
    }
    void apicTimer(Cpu& c) {
        Lapic& a = c.apic;
        const uint32_t lvt = a.lvt[Lapic::L_TIMER];
        const unsigned mode = lvt >> 17 & 3;
        if (!(lvt & 0x10000)) apicAccept(c, 0, lvt & 0xff, false);
        if (mode == 1 && a.initCount) {
            const uint64_t per = (uint64_t)a.initCount * apicDivisor(a);
            a.timerStart = a.timerFire;
            a.timerFire += per;
            if (a.timerFire <= c.cycle) {  // skipped periods while idle
                a.timerStart = c.cycle - (c.cycle - a.timerStart) % per;
                a.timerFire = a.timerStart + per;
            }
        } else {
            a.timerFire = UINT64_MAX;
            if (mode == 2) a.tscDeadline = 0;
        }
    }
    uint64_t tsc(Cpu& c) {
        uint64_t v = c.cycle + (uint64_t)c.tscOffset;
        if (cpus.size() == 1) return v;
        uint64_t f = tscFloor_.load(std::memory_order_relaxed);
        while (v > f && !tscFloor_.compare_exchange_weak(f, v, std::memory_order_relaxed)) {}
        return std::max(v, f);
    }
    // A register of the APIC, by its xAPIC offset >> 4.
    uint64_t apicRead(Cpu& c, unsigned r) {
        Lapic& a = c.apic;
        switch (r) {
            case 0x2: return a.x2 ? a.id : a.id << 24;
            case 0x3: return 0x50014 | (a.x2 ? 0 : 0);  // version 0x14, 6 LVT entries
            case 0x8: return a.tpr;
            case 0x9: return 0;
            case 0xa: return (uint32_t)a.ppr();
            case 0xd: return a.x2 ? ((a.id >> 4) << 16 | 1u << (a.id & 15)) : a.ldr;
            case 0xe: return a.x2 ? 0 : a.dfr;
            case 0xf: return a.svr;
            case 0x28: return a.esr;
            case 0x2f: return a.lvt[Lapic::L_CMCI];
            case 0x30: return a.x2 ? ((uint64_t)a.icrHi << 32 | a.icrLo) : a.icrLo;
            case 0x31: return a.icrHi;
            case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37: return a.lvt[r - 0x31];
            case 0x38: return a.initCount;
            case 0x39: return apicCurrent(c);
            case 0x3e: return a.divide;
            default:
                if (r >= 0x10 && r < 0x18) return a.isr[r - 0x10];
                if (r >= 0x18 && r < 0x20) return a.tmr[r - 0x18];
                if (r >= 0x20 && r < 0x28) return a.irr[r - 0x20];
                return 0;
        }
    }
    void apicWrite(Cpu& c, unsigned r, uint64_t v) {
        Lapic& a = c.apic;
        const uint32_t w = (uint32_t)v;
        switch (r) {
            case 0x2: if (!a.x2) a.id = w >> 24; break;
            case 0x8: a.tpr = w & 0xff; c.pending = true; break;
            case 0xb: apicEoi(c); break;
            case 0xd: if (!a.x2) a.ldr = w & 0xff000000; break;
            case 0xe: if (!a.x2) a.dfr = w | 0x0fffffff; break;
            case 0xf:
                a.svr = w & 0x13ff;
                if (!(a.svr & 0x100)) for (auto& l : a.lvt) l |= 0x10000;
                c.pending = true;
                break;
            case 0x28: a.esr = 0; break;
            case 0x2f: a.lvt[Lapic::L_CMCI] = w & 0x117ff; break;
            case 0x30: {
                if (a.x2) { a.icrLo = w; a.icrHi = (uint32_t)(v >> 32); }
                else a.icrLo = w & ~0x1000u;
                const unsigned mode = a.icrLo >> 8 & 7, vec = a.icrLo & 0xff, sh = a.icrLo >> 18 & 3;
                const bool logical = a.icrLo >> 11 & 1;
                if (mode == 5 && !(a.icrLo >> 14 & 1) && (a.icrLo >> 15 & 1)) break;  // INIT level de-assert
                const uint32_t dest = a.x2 ? a.icrHi : a.icrHi >> 24;
                apicSend(&c, dest, logical, mode, vec, false, sh, a.x2);
                break;
            }
            case 0x31: if (!a.x2) a.icrHi = w & 0xff000000; break;
            case 0x32: {
                const bool deadline = feat.tscDeadline;
                a.lvt[Lapic::L_TIMER] = w & (deadline ? 0x710ff : 0x310ff);
                if (!(a.svr & 0x100)) a.lvt[Lapic::L_TIMER] |= 0x10000;
                apicTimerArm(c);
                break;
            }
            case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
                a.lvt[r - 0x31] = w & (r == 0x37 ? 0x100ff : 0x1a7ff);
                if (!(a.svr & 0x100)) a.lvt[r - 0x31] |= 0x10000;
                c.pending = true;  // LINT0 may now take the 8259's interrupt
                break;
            case 0x38:
                if ((a.lvt[Lapic::L_TIMER] >> 17 & 3) == 2) break;
                a.initCount = w;
                a.timerStart = c.cycle;
                apicTimerArm(c);
                break;
            case 0x3e: a.divide = w & 0xb; apicTimerArm(c); break;
            case 0x3f: if (a.x2) apicAccept(c, 0, w & 0xff, false); break;  // SELF IPI
            default: break;
        }
    }
    bool apicMmio(const Cpu& c, uint64_t pa) const {
        return (c.apicBase & 0x800) && !c.apic.x2 && (pa & ~0xfffull) == (c.apicBase & ~0xfffull);
    }

    // ------------------------------------------------ interrupt delivery
    void interruptCheck(Cpu& c) {
        c.pending.store(false, std::memory_order_relaxed);
        if (c.initPending) {
            DevLock l(*this);
            c.initPending = false;
            if (c.id != 0 || true) {
                const uint64_t apicBase = c.apicBase;
                const Lapic keep = c.apic;
                reset(c, true);
                c.apicBase = apicBase;
                c.apic.id = keep.id;
                c.apic.x2 = keep.x2;
                const int sipi = c.sipiVector;  // a STARTUP that came after the INIT
                c.waitSipi = true;
                c.sipiVector = sipi;
            }
        }
        if (c.waitSipi) {
            DevLock l(*this);
            if (c.sipiVector < 0) return;
            c.waitSipi = false;
            c.halted = false;
            c.sg[CS].sel = (uint16_t)(c.sipiVector << 8);
            c.sg[CS].base = (uint64_t)c.sipiVector << 12;
            c.rip = 0;
            c.sipiVector = -1;
        }
        if (c.nmiPending && !c.nmiBlocked) {
            c.nmiPending = false;
            c.nmiBlocked = true;
            c.halted = false;
            raise(c, X_NMI, false, 0, c.rip, true);
            return;
        }
        if (c.nmiPending) c.pending = true;
        if (c.id == 0 && intr_.load(std::memory_order_acquire) && intAck && lint0Ext(c)) {
            if (!(c.fl & F_IF)) return;  // as below
            unsigned vec;
            {
                DevLock l(*this);
                if (!intr_) { c.pending = true; return; }
                vec = intAck() & 0xff;
            }
            c.halted = false;
            raise(c, vec, false, 0, c.rip, true);
            c.pending = true;
            return;
        }
        int v;
        {
            DevLock l(*this);
            v = c.apic.deliverable();
            if (v >= 0 && !(c.fl & F_IF)) return;  // waits for IF: STI, POPF, IRET and SYSRET that set it set pending again
            if (v >= 0) {
                Lapic::clrBit(c.apic.irr, (unsigned)v);
                Lapic::setBit(c.apic.isr, (unsigned)v);
            }
        }
        if (v < 0) return;
        c.halted = false;
        raise(c, (unsigned)v, false, 0, c.rip, true);
        c.pending = true;  // another may be waiting
    }

    // Takes exception / interrupt `vec` with the return address `ret`.
    // ext: from outside (an interrupt), soft: INT n / INT3 / INTO (the gate's
    // DPL is checked).
    void raise(Cpu& c, unsigned vec, bool hasErr, uint32_t err, uint64_t ret, bool ext, bool soft = false) {
        if (c.faultDepth >= 3) { tripleFault(c); return; }
        c.faultDepth++;
        try {
            if (!c.pm()) deliverReal(c, vec, ret);
            else if (c.lma()) deliverLong(c, vec, hasErr, err, ret, ext, soft);
            else deliverProt(c, vec, hasErr, err, ret, ext, soft);
        } catch (const Fault& f) {
            const unsigned depth = c.faultDepth;
            c.faultDepth = 0;
            if (depth >= 2 || vec == X_DF) { tripleFault(c); return; }
            c.faultDepth = 2;
            (void)f;
            try {
                if (c.lma()) deliverLong(c, X_DF, true, 0, ret, true, false);
                else if (c.pm()) deliverProt(c, X_DF, true, 0, ret, true, false);
                else deliverReal(c, X_DF, ret);
            } catch (const Fault&) {
                c.faultDepth = 0;
                tripleFault(c);
                return;
            }
        }
        c.faultDepth = 0;
        c.intShadow = false;
    }
    void tripleFault(Cpu& c) {
        if (!quiet)
            std::cerr << "mvplat: processor " << c.id << " triple-faulted at rip " << std::hex << c.rip << std::dec
                      << " (the system resets)\n";
        resetRequested = true;
        exitCode = 4;
    }
    void deliverReal(Cpu& c, unsigned vec, uint64_t ret) {
        const uint64_t ent = c.idtBase + vec * 4;
        if (vec * 4 + 3 > c.idtLim) faultE(X_GP, vec * 8 + 2);
        const uint32_t iv = (uint32_t)rdPhysLin(c, ent, 4);
        push16(c, (uint16_t)c.fl);
        push16(c, c.sg[CS].sel);
        push16(c, (uint16_t)ret);
        c.fl &= ~(F_IF | F_TF | F_AC | F_RF);
        loadRealSeg(c, CS, (uint16_t)(iv >> 16));
        c.rip = iv & 0xffff;
    }
    // A gate (8 bytes in protected mode, 16 in long mode).
    void deliverLong(Cpu& c, unsigned vec, bool hasErr, uint32_t err, uint64_t ret, bool ext, bool soft) {
        const uint32_t xe = ext ? 1 : 0;
        if (vec * 16 + 15 > c.idtLim) faultE(X_GP, vec * 8 + 2 + xe);
        const uint64_t lo = rdSys(c, c.idtBase + vec * 16, 8), hi = rdSys(c, c.idtBase + vec * 16 + 8, 8);
        const unsigned type = (unsigned)(lo >> 40) & 0xf, dpl = (unsigned)(lo >> 45) & 3;
        if (type != 0xe && type != 0xf) faultE(X_GP, vec * 8 + 2 + xe);
        if (soft && dpl < c.cpl) faultE(X_GP, vec * 8 + 2);
        if (!(lo >> 47 & 1)) faultE(X_NP, vec * 8 + 2 + xe);
        const uint16_t sel = (uint16_t)(lo >> 16);
        const uint64_t target = (lo & 0xffff) | (lo >> 32 & 0xffff0000) | (hi << 32);
        const unsigned ist = (unsigned)(lo >> 32) & 7;
        if (!(sel & ~3)) faultE(X_GP, xe);
        const uint64_t cd = descriptor(c, sel, xe);
        const uint16_t cattr = attrOf(cd);
        if (!(cattr & 0x10) || !(cattr & 8)) faultE(X_GP, (sel & ~3) | xe);
        if (!(cattr & 0x80)) faultE(X_NP, (sel & ~3) | xe);
        if (!(cattr >> 13 & 1)) faultE(X_GP, (sel & ~3) | xe);  // must be a 64-bit code segment
        const unsigned cdpl = cattr >> 5 & 3;
        const unsigned newCpl = (cattr & 4) ? c.cpl : cdpl;  // conforming: stays
        if (newCpl > c.cpl) faultE(X_GP, (sel & ~3) | xe);
        uint64_t rsp = c.r[4];
        const Seg oldSs = c.sg[SS];
        uint16_t newSsSel = c.sg[SS].sel;
        if (ist) rsp = rdSys(c, c.tr.base + 0x24 + (ist - 1) * 8, 8);
        else if (newCpl < c.cpl) rsp = rdSys(c, c.tr.base + 4 + newCpl * 8, 8);
        if (newCpl < c.cpl) newSsSel = (uint16_t)newCpl;
        rsp &= ~0xfull;
        uint64_t fr[6];
        unsigned n = 0;
        if (hasErr) fr[n++] = err;
        fr[n++] = ret;
        fr[n++] = c.sg[CS].sel;
        fr[n++] = c.fl;
        fr[n++] = c.r[4];
        fr[n++] = oldSs.sel;
        const bool sup = newCpl < 3;
        for (unsigned i = 0; i < n; i++) wrLinPriv(c, rsp - 8 * (n - i), 8, fr[i], sup);
        rsp -= 8 * n;
        c.r[4] = rsp;
        if (newCpl != c.cpl) {
            Seg s{};
            s.sel = newSsSel;
            s.attr = 0;
            s.base = 0;
            s.limit = 0;
            c.sg[SS] = s;
            c.sg[SS].attr = (uint16_t)(0x93 | newCpl << 5);  // null SS, usable for 64-bit code
        }
        c.sg[CS].sel = (uint16_t)((sel & ~3) | newCpl);
        c.sg[CS].base = 0;
        c.sg[CS].limit = 0xffffffff;
        c.sg[CS].attr = cattr;
        setCpl(c, newCpl);
        c.fl &= ~(F_TF | F_NT | F_RF | F_VM);
        if (type == 0xe) c.fl &= ~F_IF;
        c.rip = target;
    }
    void deliverProt(Cpu& c, unsigned vec, bool hasErr, uint32_t err, uint64_t ret, bool ext, bool soft) {
        const uint32_t xe = ext ? 1 : 0;
        if (vec * 8 + 7 > c.idtLim) faultE(X_GP, vec * 8 + 2 + xe);
        const uint64_t g = rdSys(c, c.idtBase + vec * 8, 8);
        const unsigned type = (unsigned)(g >> 40) & 0xf, dpl = (unsigned)(g >> 45) & 3;
        if (type != 0xe && type != 0xf && type != 6 && type != 7) faultE(X_GP, vec * 8 + 2 + xe);  // no task gates
        if (soft && dpl < c.cpl) faultE(X_GP, vec * 8 + 2);
        if (!(g >> 47 & 1)) faultE(X_NP, vec * 8 + 2 + xe);
        const bool g32 = type >= 0xe;
        const uint16_t sel = (uint16_t)(g >> 16);
        const uint32_t target = (uint32_t)((g & 0xffff) | (g32 ? (g >> 32 & 0xffff0000) : 0));
        const uint64_t cd = descriptor(c, sel, xe);
        const uint16_t cattr = attrOf(cd);
        if (!(cattr & 0x10) || !(cattr & 8)) faultE(X_GP, (sel & ~3) | xe);
        if (!(cattr & 0x80)) faultE(X_NP, (sel & ~3) | xe);
        const unsigned newCpl = (cattr & 4) ? c.cpl : (cattr >> 5 & 3);
        const bool fromV86 = c.fl & F_VM;
        uint32_t esp = (uint32_t)c.r[4];
        Seg ss = c.sg[SS];
        uint32_t fr[10];
        unsigned n = 0;
        const bool outer = newCpl < c.cpl || fromV86;
        if (outer) {
            const uint32_t tssEsp = (uint32_t)rdSys(c, c.tr.base + 4 + newCpl * 8, 4);
            const uint16_t tssSs = (uint16_t)rdSys(c, c.tr.base + 8 + newCpl * 8, 2);
            const uint64_t sd = descriptor(c, tssSs, xe);
            ss = segFromDesc(tssSs, sd);
            if (fromV86) {
                fr[n++] = c.sg[GS].sel; fr[n++] = c.sg[FS].sel; fr[n++] = c.sg[DS].sel; fr[n++] = c.sg[ES].sel;
            }
            fr[n++] = c.sg[SS].sel;
            fr[n++] = (uint32_t)c.r[4];
            esp = tssEsp;
        }
        fr[n++] = (uint32_t)c.fl;
        fr[n++] = c.sg[CS].sel;
        fr[n++] = (uint32_t)ret;
        if (hasErr) fr[n++] = err;
        const unsigned w = g32 ? 4 : 2;
        const uint32_t mask = ss.D() ? 0xffffffff : 0xffff;
        uint32_t sp = esp;
        const bool sup = newCpl < 3;
        for (unsigned i = 0; i < n; i++) {
            sp -= w;
            wrLinPriv(c, ss.base + (sp & mask), w, fr[i], sup);
        }
        if (outer) c.sg[SS] = ss;
        c.r[4] = (c.r[4] & ~(uint64_t)mask) | (sp & mask);
        if (fromV86) for (unsigned s : {ES, DS, FS, GS}) { c.sg[s] = Seg{}; c.sg[s].attr = 0; }
        c.sg[CS] = segFromDesc((uint16_t)((sel & ~3) | newCpl), cd);
        setCpl(c, newCpl);
        c.fl &= ~(F_TF | F_NT | F_RF | F_VM);
        if (type == 0xe || type == 6) c.fl &= ~F_IF;
        c.rip = target;
    }

    // --------------------------------------------------- segments
    static uint16_t attrOf(uint64_t d) { return (uint16_t)(d >> 40 & 0xf0ff); }
    static Seg segFromDesc(uint16_t sel, uint64_t d) {
        Seg s;
        s.sel = sel;
        s.base = (d >> 16 & 0xffffff) | (d >> 32 & 0xff000000);
        uint32_t lim = (uint32_t)((d & 0xffff) | (d >> 32 & 0xf0000));
        s.attr = attrOf(d);
        if (s.attr & 0x8000) lim = lim << 12 | 0xfff;
        s.limit = lim;
        return s;
    }
    // The 8-byte descriptor for a selector (GDT or LDT); #GP(sel) past the limit.
    uint64_t descriptor(Cpu& c, uint16_t sel, uint32_t xe = 0) {
        const bool ldt = sel & 4;
        const uint64_t base = ldt ? c.ldtr.base : c.gdtBase;
        const uint32_t lim = ldt ? c.ldtr.limit : c.gdtLim;
        if ((sel | 7u) > lim) faultE(X_GP, (sel & ~3u) | xe);
        return rdSys(c, base + (sel & ~7u), 8);
    }
    void setCpl(Cpu& c, unsigned cpl) {
        if (c.cpl != cpl) { c.cpl = cpl; }
    }
    void loadRealSeg(Cpu& c, unsigned s, uint16_t sel) {
        c.sg[s].sel = sel;
        c.sg[s].base = (uint64_t)sel << 4;
        if (c.fl & F_VM) { c.sg[s].limit = 0xffff; c.sg[s].attr = s == CS ? 0xfb : 0xf3; }
    }
    // MOV / POP / Lxs to a data segment register or SS.
    void loadSeg(Cpu& c, unsigned s, uint16_t sel) {
        if (!c.pm() || (c.fl & F_VM)) { loadRealSeg(c, s, sel); return; }
        if (!(sel & ~3)) {
            if (s == SS && !(c.long64() && c.cpl < 3 && (sel & 3) == c.cpl)) faultE(X_GP, 0);
            c.sg[s].sel = sel;
            c.sg[s].attr = s == SS ? (uint16_t)(0x93 | c.cpl << 5) : 0;  // unusable
            if (s != FS && s != GS) c.sg[s].base = 0;
            if (s == FS || s == GS) c.sg[s].base = c.long64() ? 0 : 0;
            return;
        }
        const uint64_t d = descriptor(c, sel);
        const uint16_t a = attrOf(d);
        const unsigned rpl = sel & 3, dpl = a >> 5 & 3;
        if (!(a & 0x10)) faultE(X_GP, sel & ~3u);
        if (s == SS) {
            if ((a & 0xa) != 2 || rpl != c.cpl || dpl != c.cpl) faultE(X_GP, sel & ~3u);
            if (!(a & 0x80)) faultE(X_SS, sel & ~3u);
        } else {
            if ((a & 0xa) == 8) faultE(X_GP, sel & ~3u);  // execute-only code
            if (!((a & 0xc) == 0xc) && (dpl < c.cpl || dpl < rpl)) faultE(X_GP, sel & ~3u);
            if (!(a & 0x80)) faultE(X_NP, sel & ~3u);
        }
        c.sg[s] = segFromDesc(sel, d);
        if (!(a & 1)) setAccessed(c, sel);
    }
    void setAccessed(Cpu& c, uint16_t sel) {
        const uint64_t base = (sel & 4) ? c.ldtr.base : c.gdtBase;
        const uint64_t a = base + (sel & ~7u) + 5;
        uint8_t v = (uint8_t)rdSys(c, a, 1);
        wrSys(c, a, 1, v | 1);
    }
    // Far transfers: CS from a code segment descriptor at privilege `cpl`.
    void loadCs(Cpu& c, uint16_t sel, uint64_t d, unsigned cpl) {
        c.sg[CS] = segFromDesc((uint16_t)((sel & ~3) | cpl), d);
        if (c.lma() && c.sg[CS].L()) { c.sg[CS].base = 0; c.sg[CS].limit = 0xffffffff; }
        setCpl(c, cpl);
    }

    // ------------------------------------------------------- memory
    // A physical page in host memory (RAM or ROM), or null.
    uint8_t* hostPage(uint64_t pa, bool write) {
        Device* d = bus.find(pa);
        if (!d || !d->memory() || (pa | 0xfff) >= d->base + d->size) return nullptr;
        if (write && !d->writable()) return nullptr;
        return d->memory() + ((pa & ~0xfffull) - d->base);
    }
    uint8_t* hostAt(uint64_t pa) {
        Device* d = bus.find(pa);
        if (!d || !d->memory()) return nullptr;
        return d->memory() + (pa - d->base);
    }
    // A physical access through the bus (devices, the local APIC).
    uint64_t physRead(Cpu& c, uint64_t pa, unsigned n) {
        if (apicMmio(c, pa)) {
            DevLock l(*this);
            uint64_t v = apicRead(c, (unsigned)(pa & 0xff0) >> 4);
            return (pa & 0xf) ? 0 : (n >= 4 ? (uint32_t)v : v & ((1ull << (8 * n)) - 1));
        }
        Device* d = bus.find(pa);
        if (!d) return n == 8 ? ~0ull : (1ull << (8 * n)) - 1;  // nothing there: all ones
        if (d->memory()) {
            if (pa + n > d->base + d->size) { uint64_t v = 0; for (unsigned i = 0; i < n; i++) v |= physRead(c, pa + i, 1) << 8 * i; return v; }
            return ramLoad(d->memory() + (pa - d->base), n);
        }
        DevLock l(*this);
        uint64_t v = 0;
        d->nread++;
        if (d->read(pa - d->base, n, v, Who{c.id, c.cycle, true}) != Acc::Ok) return ~0ull >> (64 - 8 * n);
        return v;
    }
    void physWrite(Cpu& c, uint64_t pa, unsigned n, uint64_t v) {
        if (apicMmio(c, pa)) {
            if (!(pa & 0xf)) { DevLock l(*this); apicWrite(c, (unsigned)(pa & 0xff0) >> 4, (uint32_t)v); }
            return;
        }
        Device* d = bus.find(pa);
        if (!d) return;
        if (d->memory() && d->writable()) {  // read-only memory takes writes as a device (a flash part's commands)
            if (pa + n > d->base + d->size) { for (unsigned i = 0; i < n; i++) physWrite(c, pa + i, 1, v >> 8 * i); return; }
            ramStore(d->memory() + (pa - d->base), v, n);
            return;
        }
        DevLock l(*this);
        d->nwrite++;
        d->write(pa - d->base, n, v, Who{c.id, c.cycle, true});
    }

    // Translation of a linear address (SDM vol. 3, chapter 4). acc: 0 read,
    // 1 write, 2 fetch. user: an access at CPL 3 (not an implicit
    // supervisor access). Sets A and D. Throws #PF.
    uint64_t xlate(Cpu& c, uint64_t lin, int acc, bool user) {
        if (!(c.cr0 & CR0_PG)) return c.lma() ? lin : (lin & 0xffffffffull);
        auto pf = [&](bool present) -> uint64_t {
            c.cr2 = lin;
            uint32_t e = (present ? 1 : 0) | (acc == 1 ? 2 : 0) | (user ? 4 : 0) | (acc == 2 && (c.efer & EFER_NXE) ? 0x10 : 0);
            faultE(X_PF, e);
        };
        const bool wp = c.cr0 & CR0_WP;
        bool canW = true, canU = true, nx = false;
        uint64_t pte = 0, pteAddr[5];
        unsigned depth = 0;
        auto entry = [&](uint64_t a) -> uint64_t {
            pteAddr[depth++] = a;
            uint8_t* h = hostAt(a);
            if (!h) return 0;
            return ramLoad(h, 8);
        };
        uint64_t pa;
        const uint64_t addrMask = 0x000ffffffffff000ull;
        if (c.lma()) {
            if ((uint64_t)((int64_t)(lin << 16) >> 16) != lin) faultE(X_GP, 0);
            uint64_t table = c.cr3 & addrMask;
            unsigned level = 4;
            for (;;) {
                const unsigned shift = 12 + 9 * (level - 1);
                pte = entry(table + ((lin >> shift) & 0x1ff) * 8);
                if (!(pte & 1)) return pf(false);
                if ((pte & ((c.efer & EFER_NXE) ? 0x0000000000000000ull : (1ull << 63))) ) return pf(true);
                canW &= (pte >> 1) & 1;
                canU &= (pte >> 2) & 1;
                if ((c.efer & EFER_NXE) && (pte >> 63)) nx = true;
                if (level <= 3 && level >= 2 && (pte & 0x80)) {  // 1 GiB or 2 MiB page
                    const uint64_t bs = 1ull << shift;
                    pa = (pte & addrMask & ~(bs - 1)) | (lin & (bs - 1));
                    break;
                }
                if (level == 1) { pa = (pte & addrMask) | (lin & 0xfff); break; }
                table = pte & addrMask;
                level--;
            }
        } else if (c.cr4 & CR4_PAE) {
            uint64_t pdpte = entry((c.cr3 & 0xffffffe0) + ((lin >> 30) & 3) * 8);
            if (!(pdpte & 1)) return pf(false);
            uint64_t table = pdpte & addrMask;
            pte = entry(table + ((lin >> 21) & 0x1ff) * 8);
            if (!(pte & 1)) return pf(false);
            canW &= (pte >> 1) & 1;
            canU &= (pte >> 2) & 1;
            if ((c.efer & EFER_NXE) && (pte >> 63)) nx = true;
            if (pte & 0x80) pa = (pte & addrMask & ~0x1fffffull) | (lin & 0x1fffff);
            else {
                pte = entry((pte & addrMask) + ((lin >> 12) & 0x1ff) * 8);
                if (!(pte & 1)) return pf(false);
                canW &= (pte >> 1) & 1;
                canU &= (pte >> 2) & 1;
                if ((c.efer & EFER_NXE) && (pte >> 63)) nx = true;
                pa = (pte & addrMask) | (lin & 0xfff);
            }
        } else {
            lin &= 0xffffffff;
            auto e32 = [&](uint64_t a) -> uint64_t {
                pteAddr[depth++] = a | 1ull << 63;  // 4-byte entry
                uint8_t* h = hostAt(a);
                return h ? ramLoad(h, 4) : 0;
            };
            pte = e32((c.cr3 & 0xfffff000) + ((lin >> 22) & 0x3ff) * 4);
            if (!(pte & 1)) return pf(false);
            canW &= (pte >> 1) & 1;
            canU &= (pte >> 2) & 1;
            if ((pte & 0x80) && (c.cr4 & CR4_PSE)) pa = (pte & 0xffc00000) | (pte >> 13 & 0xff) << 32 | (lin & 0x3fffff);
            else {
                pte = e32((pte & 0xfffff000) + ((lin >> 12) & 0x3ff) * 4);
                if (!(pte & 1)) return pf(false);
                canW &= (pte >> 1) & 1;
                canU &= (pte >> 2) & 1;
                pa = (pte & 0xfffff000) | (lin & 0xfff);
            }
        }
        if (user && !canU) return pf(true);
        if (acc == 1 && !canW && (user || wp)) return pf(true);
        if (acc == 2 && nx) return pf(true);
        if (!user && acc == 2 && canU && (c.cr4 & CR4_SMEP)) return pf(true);
        // accessed bits on every level, dirty on the last
        for (unsigned i = 0; i < depth; i++) {
            const bool four = pteAddr[i] >> 63;
            const uint64_t a = pteAddr[i] & ~(1ull << 63);
            uint8_t* h = hostAt(a);
            if (!h) continue;
            uint64_t v = ramLoad(h, four ? 4 : 8);
            uint64_t nv = v | 0x20;
            if (i == depth - 1 && acc == 1) nv |= 0x40;
            if (nv != v) {
                if (four) __atomic_fetch_or((uint32_t*)h, (uint32_t)(nv & ~v), __ATOMIC_RELAXED);
                else __atomic_fetch_or((uint64_t*)h, nv & ~v, __ATOMIC_RELAXED);
            }
        }
        return pa;
    }

    // The fast path's entry for a page, filled after a translation.
    void fill(Cpu& c, Cpu::Fast* t, uint64_t lin, bool user, uint64_t pa, bool write) {
        if (apicMmio(c, pa)) return;
        uint8_t* h = hostPage(pa, write);
        if (!h) return;
        Cpu::Fast& f = t[(lin >> 12) & (Cpu::FAST_N - 1)];
        f.key = (lin >> 12) << 1 | (user ? 1 : 0);
        f.host = h;
    }
    bool userAcc(const Cpu& c) const { return c.cpl == 3; }

    // Linear reads and writes of 1, 2, 4 or 8 bytes, at the current
    // privilege, any alignment.
    inline __attribute__((always_inline)) uint64_t rdLin(Cpu& c, uint64_t lin, unsigned n, bool user) {
        if (!c.lma()) lin &= 0xffffffff;
        const uint64_t key = (lin >> 12) << 1 | (user ? 1 : 0);
        const Cpu::Fast& f = c.fastR[(lin >> 12) & (Cpu::FAST_N - 1)];
        if (__builtin_expect(f.key == key && (lin & 0xfff) + n <= 0x1000, 1)) return ramLoad(f.host + (lin & 0xfff), n);
        return rdLinSlow(c, lin, n, user);
    }
    __attribute__((noinline)) uint64_t rdLinSlow(Cpu& c, uint64_t lin, unsigned n, bool user) {
        if ((lin & 0xfff) + n <= 0x1000) {
            const uint64_t pa = xlate(c, lin, 0, user);
            fill(c, c.fastR, lin, user, pa, false);
            return physRead(c, pa, n);
        }
        uint64_t v = 0;
        for (unsigned i = 0; i < n; i++) v |= rdLin(c, lin + i, 1, user) << 8 * i;
        return v;
    }
    inline __attribute__((always_inline)) void wrLin(Cpu& c, uint64_t lin, unsigned n, uint64_t v, bool user) {
        if (!c.lma()) lin &= 0xffffffff;
        const uint64_t key = (lin >> 12) << 1 | (user ? 1 : 0);
        const Cpu::Fast& f = c.fastW[(lin >> 12) & (Cpu::FAST_N - 1)];
        if (__builtin_expect(f.key == key && (lin & 0xfff) + n <= 0x1000, 1)) { ramStore(f.host + (lin & 0xfff), v, n); return; }
        wrLinSlow(c, lin, n, v, user);
    }
    __attribute__((noinline)) void wrLinSlow(Cpu& c, uint64_t lin, unsigned n, uint64_t v, bool user) {
        if ((lin & 0xfff) + n <= 0x1000) {
            const uint64_t pa = xlate(c, lin, 1, user);
            fill(c, c.fastW, lin, user, pa, true);
            physWrite(c, pa, n, v);
            return;
        }
        // across a page: both pages must translate before anything is written
        const uint64_t lin2 = (lin | 0xfff) + 1;
        xlate(c, lin, 1, user);
        xlate(c, lin2, 1, user);
        for (unsigned i = 0; i < n; i++) wrLin(c, lin + i, 1, v >> 8 * i, user);
    }
    // Implicit supervisor accesses (descriptor tables, the TSS, the stack of
    // an interrupt into ring 0).
    uint64_t rdSys(Cpu& c, uint64_t lin, unsigned n) { return rdLin(c, lin, n, false); }
    void wrSys(Cpu& c, uint64_t lin, unsigned n, uint64_t v) { wrLin(c, lin, n, v, false); }
    void wrLinPriv(Cpu& c, uint64_t lin, unsigned n, uint64_t v, bool sup) { wrLin(c, lin, n, v, !sup); }
    uint64_t rdPhysLin(Cpu& c, uint64_t lin, unsigned n) { return rdLin(c, lin, n, false); }
    // Bytes, for SSE and FXSAVE: every page checked before the first byte moves.
    void rdBytes(Cpu& c, uint64_t lin, void* dst, unsigned n, bool user) {
        uint8_t* o = (uint8_t*)dst;
        if (!c.lma()) lin &= 0xffffffff;
        if ((lin & 0xfff) + n <= 0x1000) {
            Cpu::Fast& f = c.fastR[(lin >> 12) & (Cpu::FAST_N - 1)];
            if (f.key == ((lin >> 12) << 1 | (user ? 1 : 0))) { memcpy(o, f.host + (lin & 0xfff), n); return; }
        }
        for (unsigned i = 0; i < n;) {
            unsigned k = std::min<unsigned>(n - i, 8);
            k = std::min<unsigned>(k, 0x1000 - (unsigned)((lin + i) & 0xfff));
            unsigned kk = k >= 8 ? 8 : k >= 4 ? 4 : k >= 2 ? 2 : 1;
            uint64_t v = rdLin(c, lin + i, kk, user);
            memcpy(o + i, &v, kk);
            i += kk;
        }
    }
    void wrBytes(Cpu& c, uint64_t lin, const void* src, unsigned n, bool user) {
        const uint8_t* s = (const uint8_t*)src;
        if (!c.lma()) lin &= 0xffffffff;
        if ((lin & 0xfff) + n <= 0x1000) {
            Cpu::Fast& f = c.fastW[(lin >> 12) & (Cpu::FAST_N - 1)];
            if (f.key == ((lin >> 12) << 1 | (user ? 1 : 0))) { memcpy(f.host + (lin & 0xfff), s, n); return; }
            xlate(c, lin, 1, user);
        } else {
            xlate(c, lin, 1, user);
            xlate(c, lin + n - 1, 1, user);
        }
        for (unsigned i = 0; i < n;) {
            unsigned k = std::min<unsigned>(n - i, 8);
            k = std::min<unsigned>(k, 0x1000 - (unsigned)((lin + i) & 0xfff));
            unsigned kk = k >= 8 ? 8 : k >= 4 ? 4 : k >= 2 ? 2 : 1;
            uint64_t v = 0;
            memcpy(&v, s + i, kk);
            wrLin(c, lin + i, kk, v, user);
            i += kk;
        }
    }

    // Stack pushes for real-mode interrupts.
    void push16(Cpu& c, uint16_t v) {
        const uint32_t mask = c.sg[SS].D() ? 0xffffffff : 0xffff;
        const uint64_t sp = (c.r[4] - 2) & mask;
        wrLin(c, c.sg[SS].base + sp, 2, v, false);
        c.r[4] = (c.r[4] & ~(uint64_t)mask) | sp;
    }

    // --------------------------------------------------- I/O ports
    std::function<void(Cpu&, unsigned port, unsigned n, uint64_t v)> ioWriteHook;
    uint64_t portIn(Cpu& c, unsigned port, unsigned n) {
        Device* d = io.find(port);
        if (!d) return ~0ull >> (64 - 8 * n);
        DevLock l(*this);
        uint64_t v = 0;
        if (d->read(port - d->base, n, v, Who{c.id, c.cycle, true}) != Acc::Ok) return ~0ull >> (64 - 8 * n);
        return v & (~0ull >> (64 - 8 * n));
    }
    void portOut(Cpu& c, unsigned port, unsigned n, uint64_t v) {
        Device* d = io.find(port);
        if (!d) return;
        DevLock l(*this);
        d->write(port - d->base, n, v, Who{c.id, c.cycle, true});
    }

#include "x86exec.inc"
#include "x86sys.inc"
#include "x86sse.inc"
#include "x86avx.inc"
#include "x86fpu.inc"
#include "x86fast.inc"
#include "x86jit.inc"
#if MVPLAT_X87_NATIVE
#include "x86fpuhost.inc"
#endif
};

}  // namespace x86
}  // namespace vp
