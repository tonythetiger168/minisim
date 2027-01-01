// minisim.cpp - event-driven HDL simulator kernel with C++20 coroutines
// Build: g++ -std=c++20 -O2 minisim.cpp -o minisim && ./minisim
// View:  gtkwave dump.vcd
//
// Verilog            -> here
// initial begin..end -> Task with straight-line code
// always @(posedge c)-> Task with for(;;){ co_await Wait{S,c,POS}; ... }
// #10                -> co_await Delay{S,10}   (#0 goes to the inactive region)
// @(sig)             -> co_await Wait{S,sig,ANY}
// a <= b             -> S.nba(a, b)
// $display           -> print in the region the process is running in
// $strobe            -> postponed region, after NBA
// $monitor           -> one postponed line per slot if a watched value changed
// $finish            -> S.finished = true
// task/function      -> Call / Ret in this coroutine (exec.inc)
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <coroutine>
#include <cstdint>
#include <deque>
#include <fstream>
#include <iostream>
#include <atomic>
#include <array>
#include <set>
#include <bit>
#include <charconv>
#include <chrono>
#include <climits>
#include <functional>
#include <map>
#include <set>
#include <queue>
#include <sstream>
#include <memory>
#include <string>
#include <thread>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
using namespace std;

// msim -compile builds the kernel once into an object of its own (msim.cpp
// kernelObject) and each generated file defines MINISIM_CLIENT: the large,
// rarely inlined kernel functions marked MSIM_KDEF are then only declared
// there, so a C++ build of a design does not compile them again. The
// kernel object defines MINISIM_KERNEL_TU and emits every one of them; any
// other program that includes this file keeps them inline.
#if defined(MINISIM_KERNEL_TU)
#define MSIM_KDEF
#else
#define MSIM_KDEF inline
#endif
using Handle = coroutine_handle<>;

#include "prog.hpp"
#include "dpiconv.hpp"
#include <dlfcn.h>
#include "cpu.hpp"
#include "profile.hpp"
#include "sva.hpp"
#include "sva_engine.hpp"
#include "clocking.hpp"
#include "cover.hpp"
#include "tchk.hpp"
#include "specify.hpp"
#include "sdf.hpp"
#ifdef MINISIM_FST
#include "fstapi.h"
#endif
// The value and width first: they and the flags fill the first 64 bytes, so
// reading a signal touches one cache line. With the name first the value
// straddled two (OpenC910 in event mode: 1 L1 miss per 40 instructions).
// msim -xprop's edge record (bit 0 before the last change and its time) is
// in Sim::edgeP0 / edgeAt, kept only with edgeTrack: Sig is 128 bytes, two
// whole lines.
struct alignas(64) Sig { Val val; int w; bool net; bool hide = false; uint8_t kind = NR_WIRE; uint8_t fl = 0; vector<Drv> drv; string name; };
static_assert(offsetof(Sig, drv) <= 64 && sizeof(Sig) == 128, "Sig: value, width and flags in the first line");  // fl: SF_HELD / SF_LISTEN (force, 10.6)  // hide: array element, kept out of the VCD  // drv: one contribution per driver; net: wire, else reg
// `fired` is shared by all waiters of one multi-event wait: the first hit sets it,
// the others become stale and are dropped. Null for a plain single-event wait.
struct Waiter { Handle h; Edge e; shared_ptr<bool> fired; bool late = false; };

// A process: a coroutine that starts suspended and is owned by the Sim.
struct Task {
    struct promise_type {
        Task get_return_object() { return Task{coroutine_handle<promise_type>::from_promise(*this)}; }
        suspend_always initial_suspend() noexcept { return {}; }
        suspend_always final_suspend() noexcept { return {}; }
        void return_void() {}
        void unhandled_exception() { terminate(); }
    };
    coroutine_handle<promise_type> h;
};
// msim -compile mixed mode (codegen.hpp Codegen::mix): the compiled library's
// process n that codegen could not compile, started in msim's interpreter.
inline Task (*g_mixInterp)(int n) = nullptr;
// ...and the instructions its compiled code runs with msim's own code
// (containers, objects: Codegen::msimIns), as const Instr*.
inline const void* const* g_mixIns = nullptr;

// A small thread pool for Sim::parallelFor. Each batch is split into one
// contiguous range per thread (thread k takes items [n*k/T, n*(k+1)/T)), so a
// batch costs one wake-up and one counter update per thread, not per item,
// and neighbouring result slots are written by the same thread. Workers spin
// briefly between batches, then sleep on an atomic wait.
// Default worker count: the hardware threads, but at most 8. Measured on a
// 20-core / 28-thread i7-14700 (bench/wide.sv): 4 to 12 threads were fastest,
// 20 was slower than 8, and 24 or more was 5-50x slower, because one
// descheduled thread holds up every batch. -threads N still picks any count
// up to the hardware threads.
// Counting physical cores, not hardware threads: an SMT sibling shares its
// core's execution units, and on a hybrid part the E cores are slower and
// hold up every batch (cpu.hpp). So the default is one thread per P core
// (every core when not hybrid), at most 8; -threads N goes up to every
// logical CPU, siblings last.
inline int defaultThreads() {
    int n = cpuTopo().fastCores();
    return n < 1 ? 1 : (n > 8 ? 8 : n);
}
#ifdef MINISIM_CLIENT
int maxThreads();
#else
MSIM_KDEF int maxThreads() { return std::max(1, cpuTopo().logical()); }
#endif
// Pin pool thread k to cpuTopo().order[k]: the same items of a batch then
// stay in the same core's cache, and N threads sit on N distinct physical
// cores. -1 (default): pin unless under a hypervisor, where a pinned thread
// waits for its virtual CPU (WSL2 on an i7-14700: 8 pinned threads 2.3 s,
// unpinned 0.8 s). msim -pin / -no-pin force it.
inline int g_pin = -1;
inline bool pinThreads() { return g_pin < 0 ? !cpuTopo().hypervisor : g_pin > 0; }

struct Pool {
    // Each thread starts on its own contiguous range of a batch (so the same
    // items keep landing on the same core's cache), takes it in chunks, and
    // then steals unclaimed chunks from the other ranges. A thread the OS has
    // descheduled (a busy desktop, a VM with as many threads as CPUs) then
    // holds up a batch only for the chunk it is in the middle of. With fixed
    // ranges and no stealing, a batch waited for every descheduled worker,
    // which made a loaded run 10x or more slower than one thread.
    //
    // A slot's claim packs the batch number (high 32 bits) with its next item
    // (low 32 bits), so a worker that wakes up late can never take an item of
    // a batch it did not see published.
    static constexpr int kMaxThreads = 64;
    using Job = void (*)(void*, size_t);
    struct alignas(64) Slot {
        atomic<uint64_t> claim{0};
        atomic<size_t> end{0}, chunk{1};
        // The batch this thread is called to. Only the threads a batch uses are
        // woken: one left out sleeps on, so a batch on 2 of 8 threads costs no
        // wake-up (a futex call, a context switch) of the other 6.
        // 32 bits: libstdc++ waits on a 4-byte atomic with a futex on its own
        // address. A 64-bit one shares 16 hashed buckets, and every notify
        // wakes the whole bucket: with 64-byte slots all gates hashed to one
        // bucket, so each wake-up woke every sleeping thread of the pool.
        atomic<uint32_t> gate{0};
        atomic<uint32_t> sleeping{0};   // the worker is in (or entering) gate.wait()
    };
    Slot slots[kMaxThreads];
    vector<thread> ts;
    atomic<uint64_t> gen{0};       // the last batch number (its low 32 bits)
    alignas(64) atomic<uint32_t> finished{0};   // items of the current batch that are done
    atomic<uint32_t> mainSleeping{0};
    // Chunks being run. run() returns only at 0: a chunk still running after
    // its batch was counted done read the caller's frame after it was gone
    // (a carve run under load: SIGSEGV in a runCombs item on a worker).
    alignas(64) atomic<uint32_t> inflight{0};
    // MSIM_POOLDBG: chunks still running their items (not yet counted). One
    // seen when a batch is counted done is the early finish the wait covers;
    // inflight alone is also briefly set by a chunk between its count and
    // its decrement, which is harmless.
    atomic<uint32_t> running{0};
    static inline const bool poolDbg = std::getenv("MSIM_POOLDBG") != nullptr;
    atomic<size_t> total{0};       // items in the current batch
    Job job = nullptr;             // written before a batch is published, read after a claim
    void* ctx = nullptr;
    atomic<bool> stop{false};
    atomic<int> active{1};         // threads taking part in the current batch
    int size() const { return (int)ts.size() + 1; }
    bool pinned = false;
    static void pinSelf(int id) {
        const auto& o = cpuTopo().order;
        if (!o.empty()) pinToCpu(o[(size_t)id % o.size()]);
    }
    void ensure(int n) {
        n = std::min(n, kMaxThreads);
        if (n > 1 && !pinned && pinThreads()) { pinned = true; pinSelf(0); }
        while (!capped && (int)ts.size() < n - 1) {
            int id = (int)ts.size() + 1;
            bool pin = pinned;
            // A loaded machine (many simulators at once, a container's thread
            // limit) can refuse a thread: run on the ones there are. Thrown
            // out of here, it ended the run (std::terminate, abort).
#if __cpp_exceptions
            try {
                ts.emplace_back([this, id, pin] { if (pin) pinSelf(id); worker(id); });
            } catch (const std::system_error&) {
                capped = true;
            }
#else   // compiled code (-fno-exceptions): the refusal still ends the run
            ts.emplace_back([this, id, pin] { if (pin) pinSelf(id); worker(id); });
#endif
        }
    }
    bool capped = false;   // the OS refused a thread: the pool stays this size
    // In the child of a fork() taken between batches (annexd.inc snapshots):
    // the workers were not copied. Forget their handles (a join or detach of
    // a thread of the parent is not allowed) and start from an empty pool;
    // ensure() starts new workers on the next batch.
    void afterFork() {
        for (auto& t : ts) new (&t) thread();   // drop the handle, no join
        ts.clear();
        for (auto& sl : slots) { sl.gate.store(0); sl.sleeping.store(0); }
        gen.store(0);
        finished.store(0);
        mainSleeping.store(0);
        inflight.store(0);
        running.store(0);
        capped = false;
        pinned = false;
    }
    ~Pool() {
        stop = true;
        uint32_t g = (uint32_t)(gen.fetch_add(1) + 1);
        for (auto& sl : slots) { sl.gate.store(g); sl.gate.notify_all(); }
        for (auto& t : ts) t.join();
    }
    // Take chunks of slot s in batch b until it is empty. False once the
    // batch is over, so stealing can stop early.
    bool drain(Slot& s, uint32_t b) {
        uint64_t c = s.claim.load(memory_order_acquire);
        for (;;) {
            if ((uint32_t)(c >> 32) != b) return false;
            // end and chunk may already be the next batch's: run() closes the
            // claim before it changes them (release), so a thread that read a
            // new value here (acquire) fails the CAS below. Without that, a
            // thread still holding this batch's exhausted claim took a chunk
            // of the next batch's range under this batch's number: it ran
            // after this batch was counted done, and its count made the next
            // batch end early while its items were still running (a carve run
            // under load: SIGSEGV in a runCombs item on a worker).
            size_t lo = (size_t)(uint32_t)c, n = s.end.load(memory_order_acquire);
            if (lo >= n) return true;
            size_t hi = std::min(n, lo + s.chunk.load(memory_order_acquire));
            if (!s.claim.compare_exchange_weak(c, ((uint64_t)b << 32) | hi,
                                               memory_order_acq_rel, memory_order_acquire)) continue;
            inflight.fetch_add(1);
            if (poolDbg) running.fetch_add(1);
            for (size_t i = lo; i < hi; i++) job(ctx, i);
            if (poolDbg) running.fetch_sub(1);
            // The chunk that completes the batch wakes run() if it sleeps.
            if (finished.fetch_add((uint32_t)(hi - lo)) + (hi - lo) == total.load(memory_order_relaxed) &&
                mainSleeping.load())
                finished.notify_one();
            inflight.fetch_sub(1);
            c = s.claim.load(memory_order_acquire);
        }
    }
    void work(int id, uint32_t b) {
        int T = active.load(memory_order_relaxed);
        if (id >= T) return;
        static const bool noSteal = std::getenv("MSIM_NOSTEAL") != nullptr;   // debugging: each thread its own share only
        if (noSteal) { drain(slots[id], b); return; }
        for (int k = 0; k < T; k++)
            if (!drain(slots[(id + k) % T], b)) return;
    }
    void worker(int id) {
        uint32_t seen = 0;
        Slot& me = slots[id];
        for (;;) {
            uint32_t g;
            int spins = 0;
            while ((g = me.gate.load(memory_order_acquire)) == seen) {
                // Spin for the next batch; yield, which lets any other
                // runnable thread have the CPU; then sleep.
                // A thread left out of the last batch sleeps at once, so it
                // does not spin on an SMT sibling of a thread that is working.
                if (id < active.load(memory_order_relaxed) && ++spins < 4000) relax();
                else if (id < active.load(memory_order_relaxed) && spins < 20000) this_thread::yield();
                else {
                    // Announce the sleep, then look again (both seq_cst): either
                    // run() sees `sleeping` and wakes us, or we see its gate.
                    me.sleeping.store(1);
                    if (me.gate.load() == seen) me.gate.wait(seen);
                    me.sleeping.store(0);
                }
            }
            seen = g;
            if (stop) return;
            work(id, (uint32_t)g);
        }
    }
    static void relax() {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
    }
    // Run items [0, n) on the first `use` threads (0: all of them).
    void run(size_t n, Job j, void* c, int use = 0) {
        uint32_t b = (uint32_t)(gen.load(memory_order_relaxed) + 1);
        if (b == 0) b = 1;   // 0 is every gate's start value
        size_t T = (size_t)(use > 0 && use < size() ? use : size());
        active.store((int)T, memory_order_relaxed);
        job = j;
        ctx = c;
        total.store(n, memory_order_relaxed);
        finished.store(0, memory_order_relaxed);
        for (size_t t = 0; t < T; t++) {
            size_t lo = n * t / T, hi = n * (t + 1) / T;
            // Close the slot first (this batch's number, no items left): a
            // thread still draining the last batch then fails its CAS, even if
            // it reads the end and chunk below (see drain).
            slots[t].claim.store(((uint64_t)b << 32) | 0xffffffffu, memory_order_relaxed);
            slots[t].end.store(hi, memory_order_release);
            slots[t].chunk.store(std::max<size_t>(1, (hi - lo) / 4), memory_order_release);
            slots[t].claim.store(((uint64_t)b << 32) | lo, memory_order_release);
        }
        gen.store(b, memory_order_release);   // the only writer while the pool runs
        for (size_t t = 1; t < T; t++) {
            slots[t].gate.store(b);
            if (slots[t].sleeping.load()) slots[t].gate.notify_one();   // no syscall for a spinning thread
        }
        work(0, b);
        // Wait for chunks other threads are still running: spin, yield, then sleep.
        for (int spins = 0;; spins++) {
            uint32_t d = finished.load(memory_order_acquire);
            if (d >= n) break;
            if (spins < 4000) relax();
            else if (spins < 20000) this_thread::yield();
            else {
                mainSleeping.store(1);
                if (finished.load() == d) finished.wait(d);
                mainSleeping.store(0);
            }
        }
        if (poolDbg)
            if (uint32_t r = running.load()) fprintf(stderr, "msim: pool: batch counted done with %u chunk(s) still running items\n", r);
        if (inflight.load(memory_order_acquire)) [[unlikely]] {
            while (inflight.load(memory_order_acquire)) this_thread::yield();
        }
    }
};

struct ProcCtl;
// A deferred assertion report waiting to mature (16.4.1): the assertion, the
// process that queued it and that process's flush count then, and the
// action's captured argument values.
struct DeferRep {
    int id;
    bool pass;
    shared_ptr<ProcCtl> ctl;
    uint64_t epoch, killGen;
    vector<pair<Expr*, Val>> caps;
};
// Event regions of one time slot (4.4.2), for the code that depends on them.
enum Region : uint8_t { R_ACTIVE, R_OBSERVED, R_REACTIVE, R_POSTPONED };
// The time wheel: pending times and the processes waiting for each. Kept as
// a vector sorted latest first, so the next time is at the back and taking it
// is a pop; emptied bucket vectors are kept for reuse. A std::map here cost
// two allocations and frees per time step (a clock toggling every few ticks
// is most of them).
struct Wheel {
    struct Bucket { uint64_t first; vector<Handle> second; };
    vector<Bucket> b;                 // descending by time
    vector<vector<Handle>> spare;
    vector<Handle>& operator[](uint64_t t) {
        // Most inserts are the latest time or already present: look from the front.
        size_t lo = 0, hi = b.size();
        while (lo < hi) {             // first index with time <= t
            size_t mid = (lo + hi) / 2;
            if (b[mid].first > t) lo = mid + 1; else hi = mid;
        }
        if (lo < b.size() && b[lo].first == t) return b[lo].second;
        vector<Handle> v;
        if (!spare.empty()) { v = std::move(spare.back()); spare.pop_back(); }
        b.insert(b.begin() + (ptrdiff_t)lo, Bucket{t, std::move(v)});
        return b[lo].second;
    }
    bool empty() const { return b.empty(); }
    Bucket* begin() { return &b.back(); }   // the earliest time
    void erase(Bucket* it) {                // only the earliest
        (void)it;
        b.back().second.clear();
        spare.push_back(std::move(b.back().second));
        b.pop_back();
    }
    void clear() { b.clear(); }
    // The earliest bucket, moved to time t (> its own): its handles wait again.
    void retimeFront(uint64_t t) {
        // Still the earliest (a clock whose next edge comes before anything
        // else waits): the time changes in place, nothing moves.
        if (b.size() < 2 || b[b.size() - 2].first > t) { b.back().first = t; return; }
        Bucket bk = std::move(b.back());
        b.pop_back();
        size_t lo = 0, hi = b.size();
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (b[mid].first > t) lo = mid + 1; else hi = mid;
        }
        if (lo < b.size() && b[lo].first == t) {
            b[lo].second.insert(b[lo].second.end(), bk.second.begin(), bk.second.end());
            bk.second.clear();
            spare.push_back(std::move(bk.second));
            return;
        }
        bk.first = t;
        b.insert(b.begin() + (ptrdiff_t)lo, std::move(bk));
    }
};

struct Sim {
    uint64_t resumeN = 1;   // kernel resumes of a process so far (VPI cbEnterThread)
    vector<Sig> sigs;
    vector<vector<Waiter>> waiters;                  // dynamic sensitivity
    vector<Handle> lateBuf;                          // set(): woken always blocks, queued last
    vector<Handle> all;                              // owned coroutines
    // Assertion action blocks (16.14.3) not yet run: most finish on their
    // first resume and are freed then, so a pass action that runs on every
    // clock does not keep one coroutine per run until the end (gigabytes in
    // a long run). One that waits joins `all`.
    std::unordered_set<void*> oneShot;
    deque<Handle> active, inactive;                  // active / inactive regions
    struct NbaItem { int s; Val v; int hi, lo; bool cb = false; };    // hi < 0: whole signal; cb: a clocking drive (14.16)
    vector<NbaItem> nbaq, nbaRun;                    // NBA region; nbaRun is the batch being applied
    // Postponed region, after NBA and before time advances. `mon` marks the
    // single $monitor slot; anything else is a $strobe, in schedule order.
    // A postponed print: $strobe, $monitor (mon), or to a file with $fstrobe /
    // $fmonitor (file, fd; fmon is the $fmonitor's index).
    struct Post { bool mon = false; string fmt; vector<E> args; bool file = false; uint32_t fd = 0; int fmon = -1; };
    // $fmonitor (21.3.2): any number can be active at once; $fclose of the
    // descriptor ends one (on = false).
    struct FMon { bool on = true, queued = false; uint32_t fd; string fmt; vector<E> args; vector<int> watch; };
    vector<FMon> fmons;
    deque<Post> postq;
    // The reactive region set (4.4.2.6-4.4.2.8): reactive, re-inactive
    // (#0 from the reactive region) and re-NBA. Assertion action blocks run
    // here. `region` says which region the running code is in.
    deque<Handle> observedQ, reactive, reInactive;
    vector<NbaItem> reNbaq;
    Region region = R_ACTIVE;
    bool rare = false;   // something may be queued in observed, the reactive set, defFin or ticked
    // Pending deferred assertion reports (16.4.1): observed (#0) ones mature
    // in the observed region, final ones in the postponed region.
    vector<DeferRep> defObs, defFin;
    // Sampled values (16.5.1). Each (signal, shadow) pair: the shadow holds
    // the signal's value from the preponed region of this time slot. At time
    // 0 it keeps the default sampled value (the declaration's initial value).
    vector<pair<int, int>> shadows;
    // Free checker variables (17.7.2): signal, and whether it takes a new
    // random value in every time step (an active one).
    vector<pair<int, bool>> freeVars;
    Val freeValue(int s) {
        int w = sigs[s].w;
        uint64_t r = urandomNext(urandomState());
        if (w > 32) r |= (uint64_t)urandomNext(urandomState()) << 32;
        return make(w >= 64 ? r : (r & ((1ull << w) - 1)), 0, w, 0);
    }
    uint64_t freeAt = 0;   // the time step freeStep last ran in
    void freeStep() {
        for (auto [s, every] : freeVars)
            if (every) set(s, freeValue(s));
    }
    // Clocks of $past / $rose / ... (sva.hpp SampleClock); ticked: the ones
    // that ticked in this slot, shifted at the end of the slot.
    vector<SampleClock> sclocks;
    vector<int> ticked;
    uint64_t sampledAt = 0;
    struct Mon {
        bool on = false, queued = false;
        bool off = false;   // $monitoroff (21.2.3)
        string fmt;
        vector<E> args;
        vector<int> watch;
    } mon;
    Wheel wheel;                                     // time wheel
    uint64_t now = 0, lastDump = ~0ULL;
    bool finished = false;
    int exitCode = 0;                                // the process exit status ($fatal sets 1)
    string vcdPath = "dump.vcd";                     // empty: no waveform
    string vcdTop = "top";   // name of the root VCD scope (the top module)
    // msim -vcd-arrays [N]: unpacked array elements go to the waveform too,
    // as m[3], for arrays of at most N elements. 0 (the default): memories
    // are left out, as $dumpvars does (21.7.1.2).
    size_t dumpArrays = 0;
    // msim -vcd-class [N]: class objects in the waveform. A view signal named
    // h.prop shows a property of the object the handle signal `handle` points
    // to; `offs` are property slots from that object (all but the last are
    // handle properties to follow). It is x while a handle on the way is
    // null, and is refreshed at the end of each time slot (viewTail).
    struct ObjView { int sig, handle; vector<int> offs; };
    vector<ObjView> objViews;
    // msim -vcd-sva / -vcd-power (statview.inc): a count or state of the
    // simulator itself (an assertion's failures, a power domain's simstate)
    // as a signal, refreshed with the object views at the end of each slot.
    struct StatView { int sig; std::function<uint64_t()> get; };
    vector<StatView> statViews;
    bool hasViews() const { return !objViews.empty() || !statViews.empty(); }
    string timescale = "1ns";                        // one tick, for the VCD header
    ofstream vcd;
    // VCD text is built here and written in large blocks (an ostream insert
    // per character was most of the cost of dumping), with each signal's
    // identifier made once in header().
    string vbuf;
    vector<string> vcdIds;
    void flushVcd() {
        if (!vbuf.empty() && vcd.is_open()) vcd.write(vbuf.data(), (streamsize)vbuf.size());
        vbuf.clear();
    }
    // FST output instead of VCD when vcdPath ends in ".fst" (built with libfst).
    void* fst = nullptr;
    bool fstParallel = true;
    size_t fstPending = 0;                           // value-change bytes since the last block
    vector<uint32_t> fstH;                           // FST handle per signal (0: not dumped)
    string fstBuf;
    bool waving() const { return vcd.is_open() || fst != nullptr; }
    // VCD tasks (21.7.1). msim -vcd dumps every signal from time 0 and the
    // design's $dumpfile / $dumpvars are ignored; without -vcd, $dumpvars
    // opens $dumpfile's file (default dump.vcd) at the end of its time slot,
    // with the selected signals. $dumpoff / $dumpon / $dumpall / $dumpflush /
    // $dumplimit work on either.
    bool dumpCli = false, dumpPend = false, dumpOff = false, dumpStopped = false;
    string dumpFile = "dump.vcd";
    bool dumpNamed = false, vendorNoted = false, vendorLate = false;   // a file was named; the FSDB / VPD note was printed
    vector<char> dumpSel;                            // empty: every signal
    uint64_t dumpLimit = 0;                          // bytes; 0: no limit
    bool dumped(size_t i) const {
        return !sigs[i].hide && (dumpSel.empty() || (i < dumpSel.size() && dumpSel[i]));
    }

    Sim() {
        g_sformat = &Sim::sformat;
        g_fcloseHook = &Sim::closeHook;
    }

    // ---- multi-core: deterministic parallel batches ----
    // `threads` workers (default: defaultThreads(); msim -threads N).
    // Only work that reads signals and writes into its own buffer runs in
    // parallel: the value of a combinational process, or the NBAs of a
    // clocked process. Results are committed afterwards on this thread in a
    // fixed order (rank, process index), so the output does not depend on the
    // thread count or on timing. -threads 1 runs the same code serially.
    int threads = 1;
    static constexpr size_t kMinParallel = 32;
    static inline thread_local bool tlInPar __attribute__((tls_model("initial-exec"))) = false;   // inside a parallelFor task; initial-exec: design.so reads it without a __tls_get_addr call
    Pool pool;
    // `use`: run on at most this many threads (0: `threads`).
    template <class F>
    void parallelFor(size_t n, F&& f0, int use = 0) {
        auto& f = f0;
        using FF = std::remove_reference_t<F>;
        // A small batch is cheaper on this thread than a wake-up of the pool.
        // Nested (a task that calls parallelFor) runs on its own thread.
        int T = use > 0 ? std::min(use, threads) : threads;
        if (T <= 1 || n < kMinParallel || tlInPar) { for (size_t i = 0; i < n; i++) f(i); return; }
        pool.ensure(threads);
        tlInPar = true;
        if (Pool::poolDbg) [[unlikely]] {
            // MSIM_POOLDBG: a stamp in this frame, checked by each item after
            // it ran. A stale stamp: the item outlived this call (its frame,
            // which holds f, is gone), whatever the pool's counts said.
            static std::atomic<uint64_t> serial{0};
            struct Stamp { std::atomic<uint64_t> id; FF* f; } st{serial.fetch_add(1) + 1, &f};
            pool.run(n, [](void* c, size_t i) {
                tlInPar = true;
                auto* sp = static_cast<Stamp*>(c);
                const uint64_t id = sp->id.load();
                (*sp->f)(i);
                if (sp->id.load() != id) fprintf(stderr, "msim: pool: item %zu ran past its parallelFor (stamp %llu, now %llu)\n", i, (unsigned long long)id, (unsigned long long)sp->id.load());
            }, &st, T);
            st.id.store(0);
            tlInPar = false;
            return;
        }
        pool.run(n, [](void* c, size_t i) { tlInPar = true; (*static_cast<FF*>(c))(i); }, &f, T);
        tlInPar = false;
    }

    // Picks the thread count of one repeated parallel step by measuring it:
    // each candidate (1, 2, 4, ... up to `threads`) runs kTry steps, the
    // fastest is used for the next kKeep, then they are measured again. A
    // step of a few microseconds is slower on 8 threads than on 2 (the batch
    // hand-off costs more than the work), and the best count depends on the
    // machine (cores, SMT, P/E cores) and the design, so no fixed default
    // fits. Results never depend on it: only the speed does.
    struct Tuner {
        // kWarm steps of each candidate are not timed: right after a switch,
        // threads that just left the batch may still be spinning.
        static constexpr int kWarm = 32, kTry = 256, kKeep = 1 << 16;
        int cand = 0, n = 0, best = 1;   // cand: index into 1, 2, 4, ...; -1 = exploiting
        int64_t sum = 0, bestNs = INT64_MAX;
        std::chrono::steady_clock::time_point t0;
        int pick(int maxT) {
            if (maxT <= 1) return 1;
            static const int fixed = [] { const char* e = std::getenv("MSIM_TUNE_FIXED"); return e ? std::atoi(e) : 0; }();   // debugging: no tuning
            if (fixed > 0) return std::min(fixed, maxT);
            if (cand < 0) {
                if (++n < kKeep) return best;
                cand = 0; n = 0; sum = 0; bestNs = INT64_MAX;   // re-measure
            }
            t0 = std::chrono::steady_clock::now();
            return std::min(1 << cand, maxT);
        }
        void done(int maxT) {
            if (maxT <= 1 || cand < 0) return;
            if (++n <= kWarm) return;
            sum += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
            if (n < kWarm + kTry) return;
            int t = std::min(1 << cand, maxT);
            bool worse = bestNs != INT64_MAX && sum > 2 * bestNs;   // more threads will not win back a 2x loss
            if (sum < bestNs) { bestNs = sum; best = t; }
            n = 0; sum = 0;
            if (t >= maxT || worse) { cand = -1; return; }
            cand++;
        }
    };
    Tuner domainTune[3];   // cycle domain (codegen.hpp): fused step, NBA compute, commit
    Tuner combTune, partTune, seqTune;   // the event-driven batches: comb levels, partitions, clocked processes
    // parallelFor with the thread count `t` picks. A batch too small for the
    // pool runs here and is not measured.
    template <class F>
    void parallelTuned(Tuner& t, size_t n, F&& f) {
        // Most batches are one function (a compiled domain's comb pass): no
        // tuning, no environment lookup.
        if (n < kMinParallel || threads <= 1 || tlInPar) { for (size_t i = 0; i < n; i++) f(i); return; }
        static const char* dbgSerial = std::getenv("MSIM_SERIAL");   // debug: c, p, s = comb, partitions, clocked
        const char which = &t == &combTune ? 'c' : &t == &partTune ? 'p' : 's';
        if (threads <= 1 || n < kMinParallel || tlInPar || (dbgSerial && std::strchr(dbgSerial, which))) { for (size_t i = 0; i < n; i++) f(i); return; }
        int use = t.pick(threads);
        parallelFor(n, std::forward<F>(f), use);
        t.done(threads);
    }

    // ---- static combinational schedule (prog.hpp: combShape / combSchedule) ----
    // combs[r] is the process of rank r. Ranks are in topological order and
    // sorted by level (longest path from a non-combinational input), so two
    // ranks of one level never feed each other. A change on a signal marks
    // the ranks that read it; when the active region is empty the kernel takes
    // the lowest pending level, computes every marked rank of it (in parallel
    // when `compute` is set), and commits them in rank order. Each rank runs
    // at most once per wave. `curComb` is the committing one: its own writes
    // do not mark it again (a process is not woken by itself).
    struct Comb {
        void (*fn)(const void*);            // whole body, serial
        Val (*compute)(const void*);        // optional: the value of a one-assign body (no side effects)
        void (*commit)(const void*, Val);   // ...and its write
        const void* ctx;
        int level;
        bool onCycle = false;   // feeds itself through other ranks: see settleWrites
    };
    vector<Comb> combs;
    // A rank on a cycle of ranks marks the ranks that read a signal only when
    // the signal ends its run changed. A block that writes a default and then
    // its value (`o = 0; if (c) o = b;`) changes o and back on every run; a
    // reader woken by that change, writing its own default the same way, would
    // wake the first block again forever at one time step. The intermediate
    // values are not seen by any other process of the cycle (none runs in
    // between), so only the final ones count.
    bool combDefer = false;
    vector<int> deferSigs;
    vector<Val> deferOld;
    vector<char> deferMark;
    __attribute__((noinline)) void deferNote(int s) {
        if ((size_t)s >= deferMark.size()) deferMark.resize(sigs.size(), 0);
        if (deferMark[s]) return;
        deferMark[s] = 1;
        deferSigs.push_back(s);
        deferOld.push_back(sigs[s].val);
    }
    void runDeferred(int r) {
        const Comb& c = combs[r];
        combDefer = true;
        if (c.compute) c.commit(c.ctx, c.compute(c.ctx));
        else c.fn(c.ctx);
        combDefer = false;
        settleDeferred();
    }
    // The signals a deferred run changed: wake their readers, combinational
    // ranks and processes alike, once, on the value the run ended with.
    void settleDeferred() {
        for (size_t k = 0; k < deferSigs.size(); k++) {
            int s = deferSigs[k];
            deferMark[s] = 0;
            if (sameVal(sigs[s].val, deferOld[k])) continue;
            wakeOn(s, bit0(deferOld[k]), bit0(sigs[s].val));
        }
        deferSigs.clear();
        deferOld.clear();
    }
    vector<vector<int>> combOf;                      // signal -> ranks that read it
    vector<char> combPend;
    // The pending combinational processes, lowest rank first: one bit per
    // rank. A heap push and pop per wake was a tenth of Ibex's run time.
    // Pending ranks: a bit per rank and a summary bit per 64-rank word, so
    // the lowest one is found in two steps however sparse they are
    // (OpenTitan has ~400,000 ranks, a few of them pending at a time).
    struct RankQ {
        vector<uint64_t> bits, sum;
        size_t n = 0, lo = 0;   // count; no bit is set below word `lo`
        bool empty() const { return n == 0; }
        size_t size() const { return n; }
        __attribute__((noinline)) void grow(size_t w) { bits.resize(w + 1, 0); sum.resize((w >> 6) + 1, 0); }
        void push(int r) {
            size_t w = (size_t)r >> 6;
            if (__builtin_expect(w >= bits.size(), 0)) grow(w);
            uint64_t b = 1ULL << (r & 63);
            if (bits[w] & b) return;
            bits[w] |= b;
            sum[w >> 6] |= 1ULL << (w & 63);
            n++;
            if (w < lo) lo = w;
        }
        int top() {
            if (!bits[lo]) {
                size_t s = lo >> 6;
                uint64_t m = sum[s] & (~0ULL << (lo & 63));
                while (!m) m = sum[++s];
                lo = s * 64 + (size_t)__builtin_ctzll(m);
            }
            return (int)(lo * 64 + (size_t)__builtin_ctzll(bits[lo]));
        }
        void pop() {
            int r = top();
            size_t w = (size_t)r >> 6;
            bits[w] &= bits[w] - 1;
            if (!bits[w]) sum[w >> 6] &= ~(1ULL << (w & 63));
            if (--n == 0) lo = 0;
        }
    };
    RankQ combq;
    int curComb = -1;
    vector<int> combBatch;
    vector<Val> combVals;
    // Register the next rank. `ins` is the process's wait list.
    void addComb(void (*fn)(const void*), const void* ctx, const vector<int>& ins, int level = 0,
                 Val (*compute)(const void*) = nullptr, void (*commit)(const void*, Val) = nullptr) {
        int r = (int)combs.size();
        combs.push_back({fn, compute, commit, ctx, level});
        combPend.push_back(0);
        if (combOf.size() < sigs.size()) combOf.resize(sigs.size());
        for (int s : ins) combOf[s].push_back(r);
        markComb(r);  // runs once at time 0, as the process would have
    }
    __attribute__((always_inline)) void markComb(int r) {
        if (combPend[r]) return;
        combPend[r] = 1;
        combq.push(r);
    }
    // MSIM_LOOPDBG=N: after N comb runs at one time step, list the next
    // runs (rank, function, changed signals) on stderr and stop.
    long loopDbg = getenv("MSIM_LOOPDBG") ? atol(getenv("MSIM_LOOPDBG")) : 0;
    long loopCnt = 0; uint64_t loopAt = ~0ULL; vector<Val> loopSnap;
    __attribute__((noinline)) void loopTrace(int r) {
        if (now != loopAt) { loopAt = now; loopCnt = 0; }
        if (++loopCnt < loopDbg) return;
        if (loopSnap.empty()) { loopSnap.resize(sigs.size()); for (size_t i = 0; i < sigs.size(); i++) loopSnap[i] = sigs[i].val; }
        else for (size_t i = 0; i < sigs.size(); i++) if (!sameVal(loopSnap[i], sigs[i].val)) {
            fprintf(stderr, "   chg %zu %s = v%llx x%llx w%d\n", i, sigs[i].name.c_str(), (unsigned long long)sigs[i].val.v, (unsigned long long)sigs[i].val.x, sigs[i].w); loopSnap[i] = sigs[i].val; }
        Dl_info di{}; const char* nm = dladdr((void*)combs[r].fn, &di) && di.dli_sname ? di.dli_sname : "?";
        fprintf(stderr, "loop t=%llu run %ld rank %d %s %p onCycle=%d level=%d\n", (unsigned long long)now, loopCnt, r, nm, (void*)combs[r].fn, (int)combs[r].onCycle, combs[r].level);
        if (loopCnt > loopDbg + 3000) { fflush(stderr); _exit(3); }
    }
    void runCombs() {
        // One process queued (the domain's comb pass, the clock cone): run
        // it without the level batch. Another it queues runs below.
        if (combq.size() == 1 && !loopDbg && !noDomFast && !prof::P().on) [[likely]] {
            const int r = combq.top();
            const Comb& c = combs[r];
            if (!c.onCycle) {
                combq.pop();
                combPend[r] = 0;
                curComb = r;
                if (c.compute) c.commit(c.ctx, c.compute(c.ctx));
                else c.fn(c.ctx);
                curComb = -1;
            }
        }
        while (!combq.empty()) {
            int level = combs[combq.top()].level;
            combBatch.clear();
            bool cyc = false;
            while (!combq.empty() && combs[combq.top()].level == level) {
                int r = combq.top();
                combq.pop();
                combPend[r] = 0;
                combBatch.push_back(r);
                cyc |= combs[r].onCycle;
            }
            // A batch for one thread: each process computes and writes in
            // turn. The processes of one level do not read each other (none
            // is on a comb cycle), so this is what computing them all first
            // gives, without a Val buffer per process.
            if (!cyc && !loopDbg && !prof::P().on && !noDomFast && (combBatch.size() < kMinParallel || threads <= 1 || tlInPar)) [[likely]] {
                for (int r : combBatch) {
                    const Comb& c = combs[r];
                    curComb = r;
                    if (c.compute) c.commit(c.ctx, c.compute(c.ctx));
                    else c.fn(c.ctx);
                }
                curComb = -1;
                continue;
            }
            // One process at this level (the domain's comb pass, the clock
            // cone): run it, without the batch's buffers and the pool.
            if (combBatch.size() == 1 && !loopDbg && !prof::P().on && !noDomFast) [[likely]] {
                const int r = combBatch[0];
                const Comb& c = combs[r];
                curComb = r;
                if (c.onCycle && !c.compute) runDeferred(r);
                else if (c.compute) c.commit(c.ctx, c.compute(c.ctx));
                else c.fn(c.ctx);
                curComb = -1;
                continue;
            }
            combVals.resize(combBatch.size());
            if (prof::P().on) [[unlikely]] {   // msim -profile: one at a time, each timed
                for (int r : combBatch) {
                    uint64_t t = prof::Profiler::nowNs();
                    curComb = r;
                    if (combs[r].onCycle) runDeferred(r);
                    else if (combs[r].compute) combs[r].commit(combs[r].ctx, combs[r].compute(combs[r].ctx));
                    else combs[r].fn(combs[r].ctx);
                    curComb = -1;
                    prof::P().charge(prof::P().combEnt[r], prof::Profiler::nowNs() - t);
                }
                continue;
            }
            parallelTuned(combTune, combBatch.size(), [&](size_t k) {
                const Comb& c = combs[combBatch[k]];
                if (c.compute) combVals[k] = c.compute(c.ctx);
            });
            for (size_t k = 0; k < combBatch.size(); k++) {
                int r = combBatch[k];
                if (__builtin_expect(loopDbg != 0, 0)) loopTrace(r);
                curComb = r;
                if (combs[r].onCycle && !combs[r].compute) runDeferred(r);
                else if (combs[r].compute) combs[r].commit(combs[r].ctx, combVals[k]);
                else combs[r].fn(combs[r].ctx);
                curComb = -1;
            }
        }
    }

    // ---- partitions: independent islands of logic, updated in parallel ----
    // Like Verilator's macro-tasks. Signals written by combinational processes
    // or by a clocked process's NBAs are grouped with every combinational
    // process that reads them (union-find), so two partitions share no written
    // signal and no combinational process. In the NBA region, the NBAs that
    // land in a partition are applied, and its combinational processes
    // re-evaluated in rank order, by one thread, one partition per task.
    // A partition is used only when nothing outside it can observe its
    // signals mid-region: no VCD, no $monitor, no coroutine waiting on one of
    // its signals, and no clocked process triggered by one. Otherwise its NBAs
    // go through the ordinary serial path, which gives the same values.
    struct Part {
        vector<int> combs;     // ranks, ascending
        vector<int> written;   // signals owned by this partition
        bool edgeSource = false;  // some clocked process is triggered by one of `written`
        vector<NbaItem> items; // this region's NBAs, in queue order
        vector<char> pend;     // per entry of `combs`
        int cur = -1;          // entry being evaluated
        vector<pair<int, Val>> changed;   // with a waveform open: changes to dump afterwards, in order
        bool wave = false;
    };
    vector<Part> parts;
    vector<int> sigPart;       // signal -> partition, or -1
    vector<int> combLocal;     // rank -> index in its partition's `combs`
    vector<int> partsBusy;
    vector<NbaItem> nbaSerial;
    static inline thread_local Part* tlPart __attribute__((tls_model("initial-exec"))) = nullptr;
    // `seqTargets`: the fixed NBA targets of each clocked process (an NBA whose
    // target is chosen at run time falls back to the serial path by itself).
    void buildPartitions(const vector<vector<int>>& combOuts, const vector<vector<int>>& combIns,
                         const vector<int>& seqTargets);   // kernel object (MSIM_KDEF below)
    // set() inside a partition task: only this partition reads the signal.
    // Stores a value nothing watches (Instr::tmp): no change detection, no
    // wake-ups, safe from a clocked batch running in parallel.
    // A quiet temporary (msim.cpp quietTemps): a store, unless a waveform
    // or $monitor looks (simv -vcd decides at run time), then set().
    void pokeQ(int s, Val nv, int hi, int lo) {
        if (__builtin_expect(observed || g_cov, 0)) {
            if (hi >= 0) setPart(s, nv, hi, lo); else set(s, std::move(nv));
            return;
        }
        poke(s, std::move(nv), hi, lo);
    }
    void poke(int s, Val nv, int hi, int lo) {
        Sig& g = sigs[s];
        // Up to 64 bits of a wide temporary (an inlined function's array,
        // written bit by bit): in place, without copying the whole value.
        if (hi >= 0 && lo >= 0 && hi >= lo && hi - lo < 64 && hi < g.w && g.w > 64 && nv.hi.empty() && !nv.real && !nv.str &&
            !g.val.real && !g.val.str && g.val.w == g.w && (int)g.val.hi.size() == (g.w - 1) / 64) {
            const int n = hi - lo + 1;
            const uint64_t m = n == 64 ? ~0ULL : (1ULL << n) - 1, x = nv.x & m, z = nv.z & m, v = nv.v & m & ~x;
            const int l0 = lo >> 6, sh = lo & 63, l1 = hi >> 6;
            auto put = [&](int l, uint64_t mm, uint64_t V, uint64_t X, uint64_t Z) {
                uint64_t& pv = l ? g.val.hi[l - 1].v : g.val.v;
                uint64_t& px = l ? g.val.hi[l - 1].x : g.val.x;
                uint64_t& pz = l ? g.val.hi[l - 1].z : g.val.z;
                pv = (pv & ~mm) | V; px = (px & ~mm) | X; pz = (pz & ~mm) | Z;
            };
            put(l0, m << sh, v << sh, x << sh, z << sh);
            if (l1 != l0) put(l1, m >> (64 - sh), v >> (64 - sh), x >> (64 - sh), z >> (64 - sh));
            g.val.sgn = false;
            return;
        }
        // get(): the stored value's own width may not be the signal's yet
        // (a variable never written whole keeps its 1-bit default).
        if (hi >= 0) nv = v_insert(get(s), nv, hi, lo);
        nv = maskWidth(nv, g.w);
        nv.sgn = false;
        g.val = nv;
    }
    void setLocal(int s, Val nv) {
        Sig& g = sigs[s];
        if (nv == g.val) return;
        Part& pt = *tlPart;
        // Toggle masks of a partition's own signals are written only by the
        // thread running it (the per-signal table is sized beforehand).
        if (g_cov) covToggle(s, g.val, nv);
        if (pt.wave) pt.changed.emplace_back(s, nv);
        g.val = nv;
        for (int r : combOf[s]) {
            int k = combLocal[r];
            if (k != pt.cur) pt.pend[k] = 1;
        }
    }
    void runPart(Part& pt) {
        tlPart = &pt;
        for (auto& n : pt.items) set(n.s, n.hi >= 0 ? v_insert(get(n.s), n.v, n.hi, n.lo) : n.v);
        pt.items.clear();
        // A partition's ranks only feed higher ranks: one forward sweep.
        for (size_t k = 0; k < pt.combs.size(); k++) {
            if (!pt.pend[k]) continue;
            pt.pend[k] = 0;
            pt.cur = (int)k;
            const Comb& c = combs[pt.combs[k]];
            c.fn(c.ctx);
        }
        pt.cur = -1;
        tlPart = nullptr;
    }
    bool partUsable(const Part& pt) const {
        if (pt.edgeSource) return false;
        for (int x : pt.written)
            if (!waiters[x].empty()) return false;
        return true;
    }
    // One NBA of the batch (consumed). A part select merges into the value
    // as it is now. Most leave the bits as they were (a register keeping its
    // value): for a wide signal that is found on its limbs, without copying
    // the whole vector (OpenC910: copying them was half of applyNba).
    void nbaOne(NbaItem& n) {
        if (n.hi < 0) { set(n.s, std::move(n.v)); return; }
        const Sig& g = sigs[(size_t)n.s];
        if (g.w <= 64) { setPart(n.s, n.v, n.hi, n.lo); return; }
        const Val& cur = g.val;
        if (n.lo >= 0 && n.hi >= n.lo && n.hi < g.w && n.hi - n.lo < 64 && n.v.hi.empty() && !n.v.real && !n.v.str &&
            !(g.fl & (SF_HELD | SF_PART | SF_PATHV)) && !tlPart && cur.w == g.w && (int)cur.hi.size() == (g.w - 1) / 64 &&
            !cur.real && !cur.str) {
            const int w = n.hi - n.lo + 1, l = n.lo >> 6, sh = n.lo & 63;
            const uint64_t m = w >= 64 ? ~0ULL : (1ULL << w) - 1;
            auto field = [&](auto get1) {
                uint64_t r = get1(l) >> sh;
                if (sh && sh + w > 64) r |= get1(l + 1) << (64 - sh);
                return r & m;
            };
            const uint64_t cx = field([&](int i) { return i ? cur.hi[i - 1].x : cur.x; });
            const uint64_t cz = field([&](int i) { return i ? cur.hi[i - 1].z : cur.z; });
            const uint64_t cv = field([&](int i) { return i ? cur.hi[i - 1].v : cur.v; }) & ~cx;
            const uint64_t x = n.v.x & m, z = n.v.z & m, v = n.v.v & m & ~x;
            if (v == cv && x == cx && z == cz) return;
        }
        set(n.s, v_insert(get(n.s), n.v, n.hi, n.lo));
    }
    void applyNba() {
        if (fastCommit) {
            // A compiled cycle domain: its NBAs are one marker item (s < 0).
            // Partitions are never built alongside it.
            for (auto& n : nbaRun) {
                if (n.s < 0) { fastCommit(); continue; }
                nbaOne(n);
            }
            return;
        }
        // A waveform and coverage keep the partitions parallel: each records
        // its changes (dumped below, in partition order) and toggles.
        if (parts.empty() || mon.on || !fmons.empty()) {
            // Partial writes merge into the value as it is *now*, so two NBAs to
            // different bits of one reg in the same slot both take effect.
            for (auto& n : nbaRun) nbaOne(n);
            return;
        }
        nbaSerial.clear();
        partsBusy.clear();
        for (auto& n : nbaRun) {
            int p = (size_t)n.s < sigPart.size() ? sigPart[n.s] : -1;   // frame and object signals come later
            if (p >= 0) {
                if (parts[p].items.empty()) partsBusy.push_back(p);
                parts[p].items.push_back(n);
            } else
                nbaSerial.push_back(n);
        }
        // A partition that something outside could observe goes serial, keeping queue order.
        size_t keep = 0;
        for (int p : partsBusy) {
            if (partUsable(parts[p])) { partsBusy[keep++] = p; continue; }
            for (auto& n : parts[p].items) nbaSerial.push_back(n);
            parts[p].items.clear();
        }
        partsBusy.resize(keep);
        for (auto& n : nbaSerial) nbaOne(n);
        if (!std::is_sorted(partsBusy.begin(), partsBusy.end())) std::sort(partsBusy.begin(), partsBusy.end());
        bool wave = waving();
        if (g_cov && togRise.size() < sigs.size()) { togRise.resize(sigs.size()); togFall.resize(sigs.size()); }
        for (int p : partsBusy) parts[p].wave = wave;
        parallelTuned(partTune, partsBusy.size(), [&](size_t k) { runPart(parts[partsBusy[k]]); });
        if (wave)
            for (int p : partsBusy) {
                for (auto& [sg, v] : parts[p].changed) dump(sg, v);
                parts[p].changed.clear();
            }
    }

    // ---- clocked processes as functions (prog.hpp: seqShape) ----
    // A process that waits on fixed events and then only schedules NBAs
    // (always @(posedge clk) RTL) runs as a function that writes its NBAs into
    // its own buffer. All triggered ones in a slot run as one batch, in
    // parallel, and their NBAs join the queue in process order.
    struct Seq { void (*fn)(const void*, vector<NbaItem>&); const void* ctx; };
    vector<Seq> seqs;
    vector<vector<pair<int, Edge>>> seqOf;           // signal -> (process, edge)
    vector<char> seqPend;
    vector<int> seqq;
    vector<vector<NbaItem>> seqBufs;
    vector<vector<pair<int, Edge>>> seqEv;          // process -> what it waits on
    void addSeq(void (*fn)(const void*, vector<NbaItem>&), const void* ctx, const vector<pair<int, Edge>>& ev) {
        int id = (int)seqs.size();
        seqs.push_back({fn, ctx});
        seqPend.push_back(0);
        seqEpoch.push_back(0);
        seqEv.push_back(ev);
        if (seqOf.size() < sigs.size()) seqOf.resize(sigs.size());
        for (auto& [sg, e] : ev) seqOf[sg].push_back({id, e});
    }
    // Clocked processes that wait on the same events (every flop of a clock
    // domain with the same reset: thousands in an SoC) always wake
    // together. Each such set becomes one process at the place of its first
    // member that runs the members in order, so an edge wakes, queues and
    // dispatches one entry instead of each flop. MSIM_NOSEQGROUP=1: off.
    struct SeqGroup { vector<Seq> m; };
    vector<std::unique_ptr<SeqGroup>> seqGroups;
    bool seqsGrouped = false;
    static void seqGroupRun(const void* c, vector<NbaItem>& nb) {
        for (const Seq& m : static_cast<const SeqGroup*>(c)->m) m.fn(m.ctx, nb);
    }
    void groupSeqs() {
        seqsGrouped = true;
        static const bool off = std::getenv("MSIM_NOSEQGROUP") != nullptr;
        if (off || prof::P().on || seqs.size() < 8) return;
        std::map<vector<pair<int, Edge>>, vector<int>> by;
        for (size_t id = 0; id < seqs.size() && id < seqEv.size(); id++) {
            if ((int)id == fastSeqId || seqEv[id].empty()) continue;
            auto k = seqEv[id];
            std::sort(k.begin(), k.end());
            k.erase(std::unique(k.begin(), k.end()), k.end());
            by[std::move(k)].push_back((int)id);
        }
        vector<char> gone(seqs.size(), 0);
        for (auto& [k, ids] : by) {
            if (ids.size() < 4) continue;
            auto g = std::make_unique<SeqGroup>();
            for (int id : ids) g->m.push_back(seqs[(size_t)id]);
            seqs[(size_t)ids[0]] = {seqGroupRun, g.get()};
            for (size_t j = 1; j < ids.size(); j++) gone[(size_t)ids[j]] = 1;
            for (auto& [sg, e] : k)
                std::erase_if(seqOf[(size_t)sg], [&](const pair<int, Edge>& q) { return gone[(size_t)q.first] != 0; });
            seqGroups.push_back(std::move(g));
        }
    }
    // The woken processes in process order. A clock edge of an SoC wakes
    // thousands, in sorted runs per clock signal: through a bitset of the
    // process ids it takes one pass (std::sort was 15% of OpenTitan's run).
    vector<uint64_t> seqBits;
    void sortSeqq() {
        if (seqq.size() < 64) { std::sort(seqq.begin(), seqq.end()); return; }
        const size_t W = (seqs.size() + 63) >> 6;
        if (seqBits.size() < W) seqBits.resize(W, 0);
        for (int id : seqq) seqBits[(size_t)id >> 6] |= 1ULL << (id & 63);
        seqq.clear();
        for (size_t w = 0; w < W; w++)
            for (uint64_t b = seqBits[w]; b; b &= b - 1) seqq.push_back((int)(w * 64 + (size_t)__builtin_ctzll(b)));
        std::fill(seqBits.begin(), seqBits.begin() + (ptrdiff_t)W, 0);
    }
    // A clocked function's NBA to a register nothing else writes (codegen:
    // CodegenSig::soleNba) is left out when it would not change the value:
    // most registers keep theirs on most edges (OpenTitan: 99% of its NBAs),
    // and an update that changes nothing has no effect at all. Not when a
    // process runs again before the NBA region with an NBA of its first run
    // still queued (a glitch on its clock): the second run's value must
    // still replace that one.
    bool nbaNoSkip = false;
    uint32_t nbaEpoch = 1;          // the NBA regions so far
    vector<uint32_t> seqEpoch;      // per clocked process: the NBA region its queued NBAs wait for
    // Inline: every compiled NBA asks it, and a large design built at -O1
    // would call it out of line. The narrow case here, the rest in nbaKeepAll.
    [[gnu::always_inline]] bool nbaKeep(int s, const Val& nv) const {
        const Sig& g = sigs[(size_t)s];
        const Val& cur = g.val;
        if (__builtin_expect(!nbaNoSkip && g.w <= 64 && !(g.fl & (SF_HELD | SF_PART | SF_PATHV)) && !nv.real && !nv.str && !cur.real && !cur.str &&
                             cur.hi.empty(), 1)) {
            const uint64_t m = g.w >= 64 ? ~0ULL : ((1ULL << g.w) - 1);
            const uint64_t x = nv.x & m;   // as set() masks it
            return (nv.v & m & ~x) != (cur.v & m & ~cur.x) || x != (cur.x & m) || (nv.z & m) != (cur.z & m);
        }
        return nbaKeepAll(s, nv);
    }
    // The same for a constant part select v[hi:lo] <= nv: false when those
    // bits already hold nv (as nbaOne / setPart would find).
    [[gnu::always_inline]] bool nbaKeepPart(int s, const Val& nv, int hi, int lo) const {
        const Sig& g = sigs[(size_t)s];
        const Val& cur = g.val;
        if (__builtin_expect(!nbaNoSkip && g.w <= 64 && hi < g.w && !(g.fl & (SF_HELD | SF_PART | SF_PATHV)) && nv.hi.empty() && !nv.real &&
                             !nv.str && !cur.real && !cur.str && cur.hi.empty(), 1)) {
            const int n = hi - lo + 1;
            const uint64_t m = n >= 64 ? ~0ULL : ((1ULL << n) - 1);
            const uint64_t x = nv.x & m, z = nv.z & m, v = nv.v & m & ~x;
            const uint64_t cx = (cur.x >> lo) & m, cz = (cur.z >> lo) & m, cv = (cur.v >> lo) & m & ~cx;
            return v != cv || x != cx || z != cz;
        }
        return nbaKeepPartAll(s, nv, hi, lo);
    }
    [[gnu::noinline]] bool nbaKeepPartAll(int s, const Val& nv, int hi, int lo) const {
        if (nbaNoSkip) return true;
        const Sig& g = sigs[(size_t)s];
        const Val& cur = g.val;
        if ((g.fl & (SF_HELD | SF_PART | SF_PATHV)) || nv.real || nv.str || cur.real || cur.str || hi >= g.w || hi - lo >= 64 || !nv.hi.empty() ||
            cur.w != g.w || (int)cur.hi.size() != (g.w - 1) / 64)
            return true;
        const int w = hi - lo + 1, l = lo >> 6, sh = lo & 63;
        const uint64_t m = w >= 64 ? ~0ULL : (1ULL << w) - 1;
        auto field = [&](auto get1) {
            uint64_t r = get1(l) >> sh;
            if (sh && sh + w > 64) r |= get1(l + 1) << (64 - sh);
            return r & m;
        };
        const uint64_t cx = field([&](int i) { return i ? cur.hi[i - 1].x : cur.x; });
        const uint64_t cz = field([&](int i) { return i ? cur.hi[i - 1].z : cur.z; });
        const uint64_t cv = field([&](int i) { return i ? cur.hi[i - 1].v : cur.v; }) & ~cx;
        const uint64_t x = nv.x & m, z = nv.z & m, v = nv.v & m & ~x;
        return v != cv || x != cx || z != cz;
    }
    [[gnu::noinline]] bool nbaKeepAll(int s, const Val& nv) const {
        if (nbaNoSkip) return true;
        const Sig& g = sigs[(size_t)s];
        const Val& cur = g.val;
        if ((g.fl & (SF_HELD | SF_PART | SF_PATHV)) || nv.real || nv.str || cur.real || cur.str) return true;
        if (g.w > 64 || !cur.hi.empty()) return !sameAsMasked(nv, cur, g.w);   // as set() compares a wide value
        const uint64_t m = g.w >= 64 ? ~0ULL : ((1ULL << g.w) - 1);
        const uint64_t x = nv.x & m;   // as set() masks it
        return (nv.v & m & ~x) != (cur.v & m & ~cur.x) || x != (cur.x & m) || (nv.z & m) != (cur.z & m);
    }
    uint64_t seqRun = 0;   // counts runSeqs: the compiled clock groups of one run share a twoNow() (codegen dseq)
    // MSIM_NODOMFAST: the general paths of runSeqs and runCombs for every batch.
    const bool noDomFast = getenv("MSIM_NODOMFAST") != nullptr;
    void runSeqs() {
        seqRun++;
        if (!std::is_sorted(seqq.begin(), seqq.end())) sortSeqq();
        if (seqBufs.size() < seqq.size()) seqBufs.resize(seqq.size());
        // Only the compiled cycle domain's clock groups (a clock edge of a
        // -compile run): one after another into one list, as below.
        if (fastSeqId >= 0 && !prof::P().on && !noDomFast) [[likely]] {
            const auto domFn = seqs[fastSeqId].fn;
            bool all = true, skip = false;
            for (int id : seqq) { all &= seqs[id].fn == domFn; skip |= seqEpoch[(size_t)id] == nbaEpoch; }
            if (all) {
                nbaNoSkip |= skip;
                auto& b = seqBufs[0];
                b.clear();
                for (int id : seqq) {
                    const size_t n0 = b.size();
                    seqs[id].fn(seqs[id].ctx, b);
                    seqPend[id] = 0;
                    if (b.size() != n0) seqEpoch[(size_t)id] = nbaEpoch;
                }
                if (nbaq.empty()) nbaq.swap(b);
                else nbaq.insert(nbaq.end(), std::make_move_iterator(b.begin()), std::make_move_iterator(b.end()));
                seqq.clear();
                nbaNoSkip = false;
                return;
            }
        }
        // The compiled cycle domain's clock groups (one dseq each) share the
        // NBA slots and their list: those run one after another, here.
        // Counted once: with -compile most batches are the domain's, and then
        // nothing is left for parallelTuned to walk.
        const auto domFn = fastSeqId >= 0 ? seqs[fastSeqId].fn : nullptr;
        auto dom = [&](size_t k) { return seqs[seqq[k]].fn == domFn; };
        size_t nDom = 0;
        if (domFn)
            for (size_t k = 0; k < seqq.size(); k++) nDom += dom(k);
        const bool anyDom = nDom > 0;
        for (int id : seqq) nbaNoSkip |= seqEpoch[(size_t)id] == nbaEpoch;
        // A batch for one thread (as parallelTuned would run it): one list
        // for all, as the domain's batches above, instead of a buffer per
        // process (a clock edge of a large event-driven design wakes
        // thousands; their buffers were a cache miss each).
        if (!anyDom && (seqq.size() < kMinParallel || threads <= 1 || tlInPar) && !prof::P().on && !noDomFast) [[likely]] {
            auto& b = seqBufs[0];
            b.clear();
            for (int id : seqq) {
                const size_t n0 = b.size();
                seqs[id].fn(seqs[id].ctx, b);
                seqPend[id] = 0;
                if (b.size() != n0) seqEpoch[(size_t)id] = nbaEpoch;
            }
            if (nbaq.empty()) nbaq.swap(b);
            else nbaq.insert(nbaq.end(), std::make_move_iterator(b.begin()), std::make_move_iterator(b.end()));
            seqq.clear();
            nbaNoSkip = false;
            return;
        }
        if (prof::P().on) [[unlikely]] {   // msim -profile: one at a time, each timed
            for (size_t k = 0; k < seqq.size(); k++) {
                uint64_t t = prof::Profiler::nowNs();
                seqBufs[k].clear();
                seqs[seqq[k]].fn(seqs[seqq[k]].ctx, seqBufs[k]);
                prof::P().charge(prof::P().seqEnt[seqq[k]], prof::Profiler::nowNs() - t);
            }
        } else {
            if (nDom < seqq.size())
                parallelTuned(seqTune, seqq.size(), [&](size_t k) {
                    if (anyDom && dom(k)) return;
                    seqBufs[k].clear();
                    seqs[seqq[k]].fn(seqs[seqq[k]].ctx, seqBufs[k]);
                });
            if (anyDom)
                for (size_t k = 0; k < seqq.size(); k++)
                    if (dom(k)) {
                        seqBufs[k].clear();
                        seqs[seqq[k]].fn(seqs[seqq[k]].ctx, seqBufs[k]);
                    }
        }
        for (size_t k = 0; k < seqq.size(); k++) {
            seqPend[seqq[k]] = 0;
            if (!seqBufs[k].empty()) seqEpoch[(size_t)seqq[k]] = nbaEpoch;
            nbaq.insert(nbaq.end(), std::make_move_iterator(seqBufs[k].begin()), std::make_move_iterator(seqBufs[k].end()));   // the buffer is cleared before its next use
        }
        seqq.clear();
        nbaNoSkip = false;
    }

    // ---- compiled cycle domain (msim -compile, codegen.hpp) ----
    // Like Verilator's eval(): the clocked processes that share one event
    // list run as one function that stores their NBAs in fixed slots, and
    // `fastCommit` writes those slots and then re-evaluates every static
    // combinational process in rank order (registered as the single comb
    // rank `fastComb`). Writes go through fw(), which stores the value
    // directly when nothing else can see the signal change; otherwise it is
    // an ordinary set(), so VCD, $monitor and waiting processes still work.
    void (*fastCommit)() = nullptr;
    // Called from a clocked batch: true when nothing but the domain's own
    // comb rank can run before the NBA region (processes woken by the same
    // edge already ran in the active region). The domain then commits and
    // settles its logic at once, which also covers that pending comb rank.
    bool fuseOk() {
        if (!inactive.empty()) return false;
        if (combq.empty()) return true;
        if (combq.size() != 1 || combq.top() != fastComb) return false;
        combq.pop();
        combPend[fastComb] = 0;
        return true;
    }
    int fastSeqId = -1, fastComb = -1;
    vector<char> quiet;   // signal -> at most 64 bits, and only the cycle domain reacts to it
    void fastInit() {
        quiet.assign(sigs.size(), 1);
        for (size_t s = 0; s < sigs.size(); s++) {
            if (sigs[s].w > 64) quiet[s] = 0;   // (a net whose one continuous assign msim merged into a plain write has no driver and is stored like a variable)
            if (s < tranOf.size() && !tranOf[s].empty()) quiet[s] = 0;   // a tran net: drive() resolves its group
            if (s < mosOf.size() && !mosOf[s].empty()) quiet[s] = 0;   // a MOS data input: drive() passes its strength on
            if (s < seqOf.size())
                if (!seqOf[s].empty()) quiet[s] = 0;   // a clock: set() detects its edges
            if (s < combOf.size())
                for (int r : combOf[s]) if (r != fastComb) quiet[s] = 0;
        }
    }
    bool observed = false;   // a VCD is open or $monitor was armed: every change is seen
    // The common case inline: a narrow signal nobody else watches is a store.
    __attribute__((always_inline)) void fw(int s, const Val& nv) {
        Sig& g = sigs[s];
        if (__builtin_expect(quiet[s] && !observed && !g_cov && waiters[s].empty(), 1)) {
            uint64_t m = mask(g.w);
            g.val.v = nv.v & m;
            g.val.x = nv.x & m;
            g.val.z = nv.z & m;
            g.val.real = nv.real;
            g.val.str = nv.str;
            return;
        }
        fwSlow(s, nv);
    }
    // The same for a known (2-state) value, without building a Val.
    __attribute__((always_inline)) void fwv(int s, uint64_t v) {
        Sig& g = sigs[s];
        if (__builtin_expect(quiet[s] && !observed && !g_cov && waiters[s].empty(), 1)) {
            g.val.v = v & mask(g.w);
            g.val.x = 0;
            g.val.z = 0;
            g.val.real = false;
            g.val.str = false;
            return;
        }
        // A watched signal that keeps its value (a reset or an enable the
        // clock cone rewrites at every edge): fwSlow's first test, without the call.
        if (g.w <= 64 && !g_cov && g.val.hi.empty() && (g.val.v & mask(g.w)) == (v & mask(g.w)) && !(g.val.x & mask(g.w)) &&
            !(g.val.z & mask(g.w)) && !g.val.real && !g.val.str)
            return;
        if (g.w == 1) { fwBit(s, v & 1); return; }
        fwSlow(s, make(v & mask(g.w), 0, g.w));
    }
    // A known one-bit signal flips (a clock copy the clock cone writes, two
    // a cycle): the edge wakes its clocked batches and comb ranks directly,
    // as set() would, when nothing else watches it (no waiter, waveform,
    // $monitor, coverage, force, VPI or path delay). Otherwise set().
    const bool noFwBit = std::getenv("MSIM_NOFWBIT") != nullptr;
    bool edgeOff = noFwBit;   // bitEdgeOk's design-wide tests in one flag (set where they turn on)
    __attribute__((noinline)) void fwBit(int s, uint64_t n) {
        if (!bitEdgeOk(s, n)) { fwSlow(s, make(n, 0, 1)); return; }
        bitEdge(s, n);
    }
    // A known one-bit value that changes, and nothing but clocked batches
    // and comb ranks watches the signal: bitEdge does all set() would.
    __attribute__((always_inline)) bool bitEdgeOk(int s, uint64_t n) const {
        const Sig& g = sigs[s];
        // edgeOff: edgeTrack, a path delay source (pathIn) or MSIM_NOFWBIT.
        // A $monitor or $fmonitor sets observed.
        return !(g.fl || g.val.x || g.val.z || g.val.real || g.val.str || !g.val.hi.empty() || g_cov || observed || edgeOff || tlPart ||
                 !waiters[s].empty() || (g.val.v & 1) == n);
    }
    // A procedural write of a one-bit variable (a testbench clock,
    // `always #5 clk = ~clk`): the direct edge, or set() for anything else.
    __attribute__((always_inline)) void setOneBit(int s, const Val& nv) {
        if (__builtin_expect(!(nv.x | nv.z) && !nv.real && !nv.str && nv.hi.empty() && bitEdgeOk(s, nv.v & 1), 1)) bitEdge(s, nv.v & 1);
        else set(s, nv);
    }
    // A write of up to 64 bits of a variable at a run-time position (v[i] = b,
    // v[i +: w] = ...): in place, without copying a wide value twice, when
    // nothing but comb processes reads it; else set() as before.
    void setBitsV(int s, const Val& nv, int hi, int lo) {
        Sig& g = sigs[s];
        const int n = hi - lo + 1;
        if (__builtin_expect(hi >= 0 && lo >= 0 && n >= 1 && n <= 64 && hi < g.w && !nv.real && !nv.str && nv.hi.empty() &&
                             !g.fl && !g.val.real && !g.val.str && !g_cov && !observed && !edgeTrack && (!tlPart || !tlPart->wave) && waiters[s].empty() &&
                             pathIn.empty() && fmons.empty() && !mon.on && !noFwBit && g.drv.empty() &&
                             ((size_t)s >= seqOf.size() || seqOf[s].empty()), 1)) {
            // x and z bits too (a box filled from an x state); value bits
            // under x are 0, as set() keeps them.
            const uint64_t m = n == 64 ? ~0ULL : (1ULL << n) - 1, x = nv.x & m, z = nv.z & m, v = nv.v & m & ~x;
            const int l0 = lo >> 6, sh = lo & 63, l1 = hi >> 6;
            if ((int)g.val.hi.size() < l1) g.val.hi.resize(l1);
            // Limb 0 is the v, x, z fields of Val itself, the others in hi.
            auto get3 = [&](int l, uint64_t& V, uint64_t& X, uint64_t& Z) {
                if (l == 0) { V = g.val.v; X = g.val.x; Z = g.val.z; } else { const Limb& q = g.val.hi[l - 1]; V = q.v; X = q.x; Z = q.z; }
            };
            auto put3 = [&](int l, uint64_t V, uint64_t X, uint64_t Z) {
                if (l == 0) { g.val.v = V; g.val.x = X; g.val.z = Z; } else g.val.hi[l - 1] = Limb{V, X, Z};
            };
            uint64_t V0, X0, Z0, V1 = 0, X1 = 0, Z1 = 0;
            get3(l0, V0, X0, Z0);
            const uint64_t m0 = m << sh;
            uint64_t nV0 = (V0 & ~m0) | (v << sh), nX0 = (X0 & ~m0) | (x << sh), nZ0 = (Z0 & ~m0) | (z << sh);
            bool same = nV0 == V0 && nX0 == X0 && nZ0 == Z0;
            uint64_t nV1 = 0, nX1 = 0, nZ1 = 0, m1 = 0;
            if (l1 != l0) {
                get3(l1, V1, X1, Z1);
                m1 = m >> (64 - sh);
                nV1 = (V1 & ~m1) | (v >> (64 - sh)), nX1 = (X1 & ~m1) | (x >> (64 - sh)), nZ1 = (Z1 & ~m1) | (z >> (64 - sh));
                same = same && nV1 == V1 && nX1 == X1 && nZ1 == Z1;
            }
            if (same) return;
            if (__builtin_expect(combDefer, 0) && !tlPart) deferNote(s);
            put3(l0, nV0, nX0, nZ0);
            if (l1 != l0) put3(l1, nV1, nX1, nZ1);
            g.val.sgn = false;
            if (tlPart) {   // a partition's own signal, as setLocal
                for (int r : combOf[s]) { int k = combLocal[r]; if (k != tlPart->cur) tlPart->pend[k] = 1; }
                return;
            }
            if ((size_t)s < combOf.size() && !combDefer)
                for (int r : combOf[s]) if (r != curComb) markComb(r);
            return;
        }
        set(s, hi >= 0 ? v_insert(get(s), nv, hi, lo) : nv);
    }
    // Bits [hi:lo] of a signal wider than 64 bits, from a comb pass (any
    // number of bits): compared where they are, and written there when
    // setBitsV may write in place, without copying the whole value twice
    // (a 72-bit field of a 17k-bit bus copied the bus at every write).
    // Anything else: fw of the whole value, as before.
    void fwPart(int s, const Val& nv, int hi, int lo) {
        Sig& g = sigs[s];
        const int n = hi - lo + 1;
        if (__builtin_expect(lo >= 0 && n >= 1 && hi < g.w && !nv.real && !nv.str && !g.val.real && !g.val.str &&
                             (int)g.val.hi.size() == limbCount(g.w) - 1, 1)) {
            auto chunk = [&](int k, int m, uint64_t& V, uint64_t& X, uint64_t& Z) {   // bits [k+m-1:k] of nv
                const int l = k >> 6, sh = k & 63;
                V = limbV(nv, l) >> sh; X = limbX(nv, l) >> sh; Z = limbZ(nv, l) >> sh;
                if (sh && sh + m > 64) { V |= limbV(nv, l + 1) << (64 - sh); X |= limbX(nv, l + 1) << (64 - sh); Z |= limbZ(nv, l + 1) << (64 - sh); }
                const uint64_t mm = m == 64 ? ~0ULL : (1ULL << m) - 1;
                V &= mm; X &= mm; Z &= mm;
            };
            auto cur = [&](int k, int m, uint64_t& V, uint64_t& X, uint64_t& Z) {   // bits [k+m-1:k] of the signal
                const int l = k >> 6, sh = k & 63;
                V = limbV(g.val, l) >> sh; X = limbX(g.val, l) >> sh; Z = limbZ(g.val, l) >> sh;
                if (sh && sh + m > 64) { V |= limbV(g.val, l + 1) << (64 - sh); X |= limbX(g.val, l + 1) << (64 - sh); Z |= limbZ(g.val, l + 1) << (64 - sh); }
                const uint64_t mm = m == 64 ? ~0ULL : (1ULL << m) - 1;
                V &= mm; X &= mm; Z &= mm;
            };
            bool same = true;
            for (int k = 0; k < n && same; k += 64) {
                const int m = std::min(64, n - k);
                uint64_t a, b, c, d, e, f;
                chunk(k, m, a, b, c);
                cur(lo + k, m, d, e, f);
                same = a == d && b == e && c == f;
            }
            // fwSlow's no-change test for a wide signal, on these bits only.
            if (same && !(g.fl & (SF_HELD | SF_PART | SF_PATHV)) && tlPart == nullptr) return;
            if (!same && !g.fl && !g_cov && !observed && !edgeTrack && (!tlPart || !tlPart->wave) && waiters[s].empty() &&
                pathIn.empty() && fmons.empty() && !mon.on && !noFwBit && g.drv.empty() && !noFwPart &&
                ((size_t)s >= seqOf.size() || seqOf[s].empty())) {
                // setBitsV's write, 64 bits at a time (its value bits under x are 0).
                if (__builtin_expect(combDefer, 0) && !tlPart) deferNote(s);
                for (int k = 0; k < n; k += 64) {
                    const int m = std::min(64, n - k);
                    uint64_t V, X, Z;
                    chunk(k, m, V, X, Z);
                    V &= ~X;
                    const int b = lo + k, l0 = b >> 6, sh = b & 63;
                    const uint64_t mm = m == 64 ? ~0ULL : (1ULL << m) - 1, m0 = mm << sh;
                    setLimb(g.val, l0, (limbV(g.val, l0) & ~m0) | (V << sh), (limbX(g.val, l0) & ~m0) | (X << sh), (limbZ(g.val, l0) & ~m0) | (Z << sh));
                    if (sh && sh + m > 64) {
                        const uint64_t m1 = mm >> (64 - sh);
                        setLimb(g.val, l0 + 1, (limbV(g.val, l0 + 1) & ~m1) | (V >> (64 - sh)), (limbX(g.val, l0 + 1) & ~m1) | (X >> (64 - sh)),
                                (limbZ(g.val, l0 + 1) & ~m1) | (Z >> (64 - sh)));
                    }
                }
                g.val.sgn = false;
                if (tlPart) {
                    for (int r : combOf[s]) { int k = combLocal[r]; if (k != tlPart->cur) tlPart->pend[k] = 1; }
                    return;
                }
                if ((size_t)s < combOf.size() && !combDefer)
                    for (int r : combOf[s]) if (r != curComb) markComb(r);
                return;
            }
        }
        fw(s, v_insert(get(s), nv, hi, lo));
    }
    const bool noFwPart = std::getenv("MSIM_NOFWPART") != nullptr;   // MSIM_NOFWPART=1: no in-place write in fwPart
    // The clocked processes waiting on s for this edge. A clock wakes many:
    // grow the queue once and fill it, rather than a push_back per process.
    void queueSeqs(int s, bool pos, bool neg) {
        if ((size_t)s >= seqOf.size() || seqOf[s].empty()) return;
        const auto& so = seqOf[s];
        // reserve, then push_back inline: resize() zero-filled the slots out
        // of line first (std::vector::_M_default_append), 2% of Ibex.
        if (seqq.capacity() < seqq.size() + so.size()) seqq.reserve(2 * (seqq.size() + so.size()));
        // Bit e of `want`: an edge of kind e (ANY, POS, NEG) wakes its process.
        const unsigned want = 1u << ANY | (unsigned)pos << POS | (unsigned)neg << NEG;
        char* const pend = seqPend.data();
        for (auto& [id, e] : so)
            if ((want >> e & 1) && !pend[id]) {
                pend[id] = 1;
                seqq.push_back(id);
            }
    }
    void bitEdge(int s, uint64_t n) {
        Sig& g = sigs[s];
        if (__builtin_expect(combDefer, 0)) deferNote(s);
        g.val.v = n;
        g.val.sgn = false;
        const bool pos = n == 1, neg = !pos;
        if (__builtin_expect(combDefer, 0)) return;   // settleDeferred
        if ((size_t)s < combOf.size())
            for (int r : combOf[s]) if (r != curComb) markComb(r);
        queueSeqs(s, pos, neg);
    }
    __attribute__((always_inline)) void fwdv(int s, int d, uint64_t v, int s0, int s1) {
        Sig& g = sigs[s];
        if (__builtin_expect(quiet[s] && g.drv.size() == 1 && s0 != STR_HIZ && s1 != STR_HIZ, 1)) {
            Drv& dr = g.drv[0];
            dr.v.v = v & mask(g.w);
            dr.v.x = 0;
            dr.v.z = 0;
            dr.s0 = (uint8_t)s0;
            dr.s1 = (uint8_t)s1;
            fwv(s, v);
            return;
        }
        drive(s, d, make(v & mask(g.w), 0, g.w), s0, s1);
    }
    // Bits [hi:lo] (at most 64) of signal s already hold the known value u.
    bool samePart(int s, int hi, int lo, uint64_t u) const {
        const Val& c = sigs[s].val;
        if (hi >= sigs[s].w) return false;
        int n = hi - lo + 1, li = lo / 64, off = lo % 64;
        uint64_t v = limbV(c, li) >> off, x = limbX(c, li) >> off;
        if (off && off + n > 64) { v |= limbV(c, li + 1) << (64 - off); x |= limbX(c, li + 1) << (64 - off); }
        uint64_t m = mask(n);
        return (v & m) == (u & m) && (x & m) == 0;
    }
    __attribute__((noinline)) void fwSlow(int s, const Val& in) {
        Sig& g = sigs[s];
        // Only a waveform (or coverage) watches a quiet signal: compare, store
        // and record the change. A full set() would also queue the domain's
        // comb pass and scan for waiters, which made -vcd runs 20x slower.
        // Most writes of a comb pass store what is already there.
        if (g.w <= 64 && g.val.hi.empty() && !g_cov) {
            uint64_t m = mask(g.w);
            // A variable's initial x fills the whole word, and value bits under x mean nothing: x to x is no change.
            uint64_t ix = in.x & m, cx = g.val.x & m;
            if ((in.v & m & ~ix) == (g.val.v & m & ~cx) && ix == cx && (in.z & m) == (g.val.z & m) && in.real == g.val.real && in.str == g.val.str) return;
        }
        // A wide write that keeps the value (set()'s own first test), before
        // set() copies the Val: most comb passes rewrite what is there.
        if (g.w > 64 && !(g.fl & (SF_HELD | SF_PART | SF_PATHV)) && tlPart == nullptr && sameAsMasked(in, g.val, g.w)) return;
        bool waveOnly = !mon.on && !g.fl;
        if (!quiet[s] || !waiters[s].empty() || (observed && !waveOnly)) {
#ifdef MSIM_FWSTAT
            { static struct St { std::map<std::string, long> m; ~St() { std::vector<std::pair<long, std::string>> v; for (auto& [k, c] : m) v.push_back({c, k});
                std::sort(v.rbegin(), v.rend()); for (size_t i = 0; i < v.size() && i < 400; i++) std::fprintf(stderr, "FW %ld %s\n", v[i].first, v[i].second.c_str()); } } st;
              std::string why = !quiet[s] ? (!seqOf[s].empty() ? "seq " : "comb ") : !waiters[s].empty() ? "wait " : "obs ";
              if (!quiet[s] && seqOf[s].empty()) { why = "comb"; if (sigs[s].w > 64) why += ":wide"; if ((size_t)s < combOf.size()) for (int r : combOf[s]) why += r == fastComb ? ":all" : ":r" + std::to_string(r); why += " "; }
              st.m[why + sigs[s].name]++; }
#endif
            set(s, in); return; }
        if (g.w <= 64 && g.val.hi.empty()) {   // the common case, without copying a Val
            uint64_t m = mask(g.w), x = in.x & m, v = in.v & m & ~x, z = in.z & m;
            if (v == (g.val.v & m & ~g.val.x) && x == (g.val.x & m) && z == (g.val.z & m)) return;
            if (g_cov) covToggle(s, g.val, Val{v, x, g.w, z});
            g.val.v = v; g.val.x = x; g.val.z = z;
            g.val.real = in.real; g.val.str = in.str; g.val.sgn = false;
            if (observed) dump(s);
            return;
        }
        Val nv = maskWidth(in, g.w);
        if (nv == g.val) return;
        if (g_cov) covToggle(s, g.val, nv);
        g.val = std::move(nv);
        if (observed) dump(s);
    }
    // A continuous assign: the net's only driver, strong 0 and 1, resolves to its value.
    __attribute__((always_inline)) void fwd(int s, int d, const Val& v, int s0, int s1) {
        Sig& g = sigs[s];
        if (__builtin_expect(quiet[s] && g.drv.size() == 1 && s0 != STR_HIZ && s1 != STR_HIZ, 1)) {
            uint64_t m = mask(g.w);
            Drv& dr = g.drv[0];
            dr.v.v = v.v & m & ~v.x;   // make(): an unknown bit's v is 0
            dr.v.x = v.x & m;
            dr.v.z = v.z & dr.v.x;
            dr.s0 = (uint8_t)s0;
            dr.s1 = (uint8_t)s1;
            fw(s, dr.v);
            return;
        }
        drive(s, d, v, s0, s1);
    }
    // A testbench wrote a private signal: re-evaluate the domain's comb logic.
    void markFast() { if (fastComb >= 0) markComb(fastComb); }
    // fastCommit's own comb pass: its writes must not queue the pass again.
    void fastCombs(void (*all)(const void*)) {
        int saved = curComb;
        curComb = fastComb;
        if (combDefer) all(nullptr);
        else {
            combDefer = true;
            all(nullptr);
            combDefer = false;
            settleDeferred();
        }
        curComb = saved;
    }

    // Set at the end of a normal run: the process exits next, so the
    // coroutine frames are left to the OS (on OpenTitan, freeing them took
    // seconds of malloc work after the last time step).
    bool leakAtExit = false;
    ~Sim() {
        if (leakAtExit) {
            closeWaves();
            (void)new decltype(sigs)(std::move(sigs));   // a million signals on a large SoC
            (void)new decltype(combOf)(std::move(combOf));
            (void)new decltype(seqOf)(std::move(seqOf));
            (void)new decltype(waiters)(std::move(waiters));
            return;
        }
        for (auto h : all) h.destroy();
        for (void* p : oneShot) Handle::from_address(p).destroy();
        closeWaves();
    }
    void closeWaves() {
        if (hasViews()) viewTail();   // the slot $finish ended
        evcdClose();
#ifdef MINISIM_FST
        if (fst) { fstWriterClose((fstWriterContext*)fst); fst = nullptr; }
#endif
        if (vcd.is_open()) { flushVcd(); vcd.close(); }
    }

    // A wire (`net`) starts as Z, including before the first drive().
    // A variable (reg/logic) starts as X. The flag is stored so the VCD
    // header can emit `$var wire` or `$var reg`.
    // msim -xprop (SF_XPROP_EDGE): set() keeps each signal's bit 0 from
    // before its last change and the time of that change (Sig::p0, at).
    bool edgeTrack = false;
    vector<uint8_t> edgeP0;    // per signal, with edgeTrack: bit 0 before its last change (2 = x)
    vector<uint64_t> edgeAt;   // ...and the time of that change
    uint64_t xAt = ~0ULL;   // the last time step in which bit 0 of a signal changed from or to x (kept with edgeTrack)
    int sig(const string& n, int w, bool net = false);   // kernel object (MSIM_KDEF below)
    void spawn(Task t) { all.push_back(t.h); wheel[now].push_back(t.h); }
    // msim -compile: a testbench clock process (codegen toggleClock), after
    // time 0 always waiting at its `#half clk = ~clk` loop. When it is all
    // that happens at a time step, run() flips the clock and puts the process
    // back in the wheel itself. MSIM_NOFASTCLK at run time turns it off.
    struct FastClock { void* h; int s; uint64_t half; };
    vector<FastClock> fastClocks;
    void addFastClock(coroutine_handle<Task::promise_type> h, int s, uint64_t half) {
        static const bool off = getenv("MSIM_NOFASTCLK") != nullptr;
        if (!off) fastClocks.push_back({h.address(), s, half});
    }
    // The clock flip of a time step with nothing else in it, as the process would do it.
    bool fastTick(Wheel::Bucket* it) {
        if (it->second.size() != 1 || it->first == 0) return false;
        const void* h = it->second[0].address();
        const FastClock* c = nullptr;
        for (const FastClock& f : fastClocks) if (f.h == h) { c = &f; break; }
        if (!c || !dead.empty() || vpiRegion || !freeVars.empty() || !shadows.empty() || !laterNba.empty() || !laterDrv.empty() ||
            !combq.empty() || !active.empty() || !seqq.empty() || !nbaq.empty() || prof::P().on)
            return false;
        const uint64_t nb = ~sigs[c->s].val.v & 1;
        if (!bitEdgeOk(c->s, nb)) return false;
        now = it->first;
        g_simTime = now;
        wheel.retimeFront(now + c->half);
        ++resumeN;
        bitEdge(c->s, nb);
        return true;
    }
    // Resolved nets: each continuous driver owns a slot (starts as Z).
    // s0/s1 are that driver's strength spec. Omitted means strong0 and strong1,
    // which is the default for a continuous assign with no strength written.
    int newDriver(int s) {
        sigs[s].drv.push_back(Drv{allz(sigs[s].w), STR_STRONG, STR_STRONG});
        return (int)sigs[s].drv.size() - 1;
    }
    // MOS switches pass the strength of their data input (28.13, 28.14).
    // Each switch is two drivers of its output (one for the 0 strength, one
    // for the 1); a link gives such a driver the strength its data bit has
    // now, and a change of the data net's drivers that changes that strength
    // drives the output again, even when the data value stays the same.
    struct MosLink { int out, drv, src, bit; bool resist, part, port = false; };   // port: both strengths, as they are
    vector<MosLink> mosLinks;
    vector<vector<int>> mosOf;                // data signal -> its links
    unordered_map<uint64_t, int> mosAt;       // (out, drv) -> link
    int mosDepth = 0;
    static uint64_t mosKey(int s, int d) { return (uint64_t)(uint32_t)s << 32 | (uint32_t)d; }
    void addMos(int out, int drv, int src, int bit, bool resist, bool part, bool port = false) {
        if (mosOf.size() < sigs.size()) mosOf.resize(sigs.size());
        mosAt[mosKey(out, drv)] = (int)mosLinks.size();
        mosOf[(size_t)src].push_back((int)mosLinks.size());
        mosLinks.push_back({out, drv, src, bit, resist, part, port});
    }
    // The strength with which bit b of signal s is driven to level lvl (0 or 1):
    // its strongest driver of that level (or of x). A variable, or a net
    // msim writes directly, is strong; supply nets are supply; an undriven
    // tri0 / tri1 adds its pull and an undriven trireg holds its charge (28.15).
    uint8_t levelStrength(int s, int b, int lvl) {
        const Sig& g = sigs[(size_t)s];
        if (g.kind == NR_SUPPLY0 || g.kind == NR_SUPPLY1) return STR_SUPPLY;
        // A net joined by switches has the drivers of its whole group (28.8),
        // as its value does.
        vector<Drv> group;
        const vector<Drv>* drv = &g.drv;
        if (!tranOf.empty() && (size_t)s < tranOf.size() && !tranOf[(size_t)s].empty()) {
            vector<int> seen;
            uint8_t kind = 0;
            group = tranDrivers(s, true, seen, kind);
            drv = &group;
        }
        if (drv->empty()) return g.drv.empty() ? STR_STRONG : STR_HIZ;
        uint8_t best = STR_HIZ;
        for (const Drv& dr : *drv) {
            int v = bitAt(dr.v, b);
            if (v == 2 || v == lvl) best = std::max(best, lvl ? dr.s1 : dr.s0);
        }
        if ((g.kind == NR_TRI0 && lvl == 0) || (g.kind == NR_TRI1 && lvl == 1)) best = std::max<uint8_t>(best, STR_PULL);   // its pull (6.6.5)
        if (best == STR_HIZ && g.kind == NR_TRIREG) return chargeOf(s);
        return best;
    }
    void mosStrength(const MosLink& L, int& s0, int& s1) {
        if (L.port) {
            // A net whose value arrives after a delay (a path output, wire #d)
            // takes it at strong strength (30.4, 28.16), and its drivers can
            // be ahead of its value: the port passes strong then too.
            if ((!timedOut.empty() && (size_t)L.src < timedOut.size() && timedOut[(size_t)L.src]) ||
                (!netDelay.empty() && netDelay.count(L.src))) { s0 = s1 = STR_STRONG; return; }
            s0 = levelStrength(L.src, L.bit, 0); s1 = levelStrength(L.src, L.bit, 1); return;
        }
        if (L.part) s1 = tranReduce(levelStrength(L.src, L.bit, 1), L.resist);
        else s0 = tranReduce(levelStrength(L.src, L.bit, 0), L.resist);
    }
    __attribute__((noinline)) void mosAgain(int src) {
        if (mosDepth > 16) return;   // a ring of switches: stop rather than recurse forever
        mosDepth++;
        for (int id : mosOf[(size_t)src]) {
            const MosLink& L = mosLinks[(size_t)id];
            const Drv& dr = sigs[(size_t)L.out].drv[(size_t)L.drv];
            int s0 = dr.s0, s1 = dr.s1;
            mosStrength(L, s0, s1);
            if (s0 != dr.s0 || s1 != dr.s1) drive(L.out, L.drv, dr.v, s0, s1);
        }
        mosDepth--;
    }

    void drive(int s, int d, Val v, int s0 = STR_STRONG, int s1 = STR_STRONG) {
        auto& g = sigs[s];
        if (__builtin_expect(!mosAt.empty(), 0)) {
            auto it = mosAt.find(mosKey(s, d));
            if (it != mosAt.end()) mosStrength(mosLinks[(size_t)it->second], s0, s1);
        }
        g.drv[d].v = g.w <= 64 ? make(v.v, v.x, g.w, v.z) : clipRead(v, g.w);
        g.drv[d].s0 = (uint8_t)s0;
        g.drv[d].s1 = (uint8_t)s1;
        if (__builtin_expect(!mosOf.empty(), 0) && (size_t)s < mosOf.size() && !mosOf[(size_t)s].empty()) mosAgain(s);
        if (__builtin_expect(!varPathDrv.empty(), 0) && !applyingVar) {   // a variable path output's port (30.4)
            auto vp = varPathDrv.find({s, d});
            if (vp != varPathDrv.end()) {
                Val nv = g.drv[d].v, cur = vp->second.second;
                g.drv[d].v = cur;   // the port keeps its old value until the path delay passes
                Val from = projected(s, PQ_VAR - d, cur);
                if (sameVal(from, nv)) return;
                Lim L = pathLim(vp->second.first, from, nv);
                pulseSchedule(s, PQ_VAR - d, cur, nv, L, styleOf(vp->second.first), (uint8_t)s0, (uint8_t)s1);
                return;
            }
        }
        if (__builtin_expect(!loadsOf.empty(), 0)) shadowDrive(s, d);   // 32.4.4: loads that see each source's delay
        if (__builtin_expect(!tranOf.empty(), 0) && (size_t)s < tranOf.size() && !tranOf[(size_t)s].empty()) { tranResolve(s); return; }
        // One driver that drives both 0 and 1 resolves to its own value
        // (X stays X, Z stays Z). Skip the per-bit strength walk.
        Val r = g.kind != NR_WIRE ? resolveNet(g.kind, g.drv.data(), g.drv.size(), g.w, g.val)   // wand, tri0, ... (6.6)
              : (g.drv.size() == 1 && s0 != STR_HIZ && s1 != STR_HIZ) ? g.drv[0].v
                                                                       : resolveDrives(g.drv.data(), g.drv.size(), g.w);
        if (__builtin_expect(!decay.empty(), 0) && g.kind == NR_TRIREG) decayArm(s, r);   // 28.16.2
        if (!timedOut.empty() && (size_t)s < timedOut.size() && timedOut[s]) {   // 30.5.3, 30.7, 32.4.4
            if (shadowed(s)) return;   // its value comes from the delayed sources (shadowOf)
            Val from = projected(s, PQ_PATH, g.val);
            if (sameVal(from, r)) return;   // already on its way, or there
            Lim L = pathLim(s, from, r);
            if (!netDelay.empty()) {   // a net delay on a path output is a distributed delay too (30.6)
                auto nd = netDelay.find(s);
                if (nd != netDelay.end()) L.d = std::max<uint64_t>(L.d, pickDelay(nd->second, from, r));
            }
            pulseSchedule(s, PQ_PATH, g.val, r, L, styleOf(s), STR_STRONG, STR_STRONG);
            return;
        }
        if (!netDelay.empty()) {   // wire #d w (28.16): the resolved value arrives d later
            auto nd = netDelay.find(s);
            if (nd != netDelay.end()) { schedule(s, -1, r, g.val, nd->second, STR_STRONG, STR_STRONG); return; }
        }
        set(s, r);
    }

    // Pulse filtering (30.7): the changes on their way to a path output
    // (slot PQ_PATH), or of one source's driver as a load sees it through an
    // interconnect delay (slot PQ_SRC - driver, 32.4.4). Each entry is one
    // future change; an unlimited number may be pending.
    enum { PQ_PATH = -2, PQ_DECAY = -3, PQ_SRC = -10, PQ_VAR = -1000000 };
    // trireg nets (28.16.2): the charge strength when not medium, and the
    // charge decay time. When the drivers turn off, the held 0 or 1 becomes
    // x after the decay time unless a driver turns on first.
    struct Decay { uint64_t ticks = 0; uint64_t gen = 0; bool on = false; };
    unordered_map<int, Decay> decay;
    unordered_map<int, uint8_t> charge;
    uint8_t chargeOf(int s) const {
        if (charge.empty()) return STR_MEDIUM;
        auto it = charge.find(s);
        return it == charge.end() ? STR_MEDIUM : it->second;
    }
    // r: the net's new resolved value. A decay time of 0 makes held bits x at once.
    void decayArm(int s, Val& r) {
        auto it = decay.find(s);
        if (it == decay.end() || !it->second.on) return;
        Decay& dc = it->second;
        dc.gen++;
        const Sig& g = sigs[(size_t)s];
        Val dr = resolveDrives(g.drv.data(), g.drv.size(), g.w);
        bool held = false;
        for (int b = 0; b < g.w; b++)
            if (bitAt(dr, b) == 3) {
                held = true;
                if (dc.ticks == 0 && bitAt(r, b) < 2) setBit(r, b, 2);
            }
        if (!held || dc.ticks == 0) return;
        laterDrv[now + dc.ticks].push_back({s, PQ_DECAY, dc.gen, 0, 0});
        wheel[now + dc.ticks];
    }
    void decayFire(int s, uint64_t gen) {
        auto it = decay.find(s);
        if (it == decay.end() || it->second.gen != gen) return;   // a driver changed since
        const Sig& g = sigs[(size_t)s];
        Val dr = resolveDrives(g.drv.data(), g.drv.size(), g.w);
        Val nv = g.val;
        for (int b = 0; b < g.w; b++)
            if (bitAt(dr, b) == 3 && bitAt(nv, b) < 2) setBit(nv, b, 2);
        if (!sameVal(nv, g.val)) set(s, nv);
    }
    // The port connections of variable path outputs: (net, driver) -> the
    // variable and the value the driver last passed on.
    map<pair<int, int>, pair<int, Val>> varPathDrv;
    bool applyingPathVar = false;   // a delayed change of an SF_PATHV variable is landing
    bool applyingVar = false;
    struct PEv { uint64_t t, gen; Val v; uint8_t s0, s1; };
    map<pair<int, int>, vector<PEv>> pq;
    struct Lim { uint64_t d = 0, rj = 0, er = 0; };
    Val projected(int s, int slot, const Val& cur) {
        auto it = pq.find({s, slot});
        return it == pq.end() || it->second.empty() ? cur : it->second.back().v;
    }
    uint8_t styleOf(int s) const {
        uint8_t st = 0;
        if (auto it = pulseStyles().find(s); it != pulseStyles().end()) st = it->second;
        const PulseOpts& o = pulseOpts();
        if (o.detect >= 0) st = (uint8_t)(o.detect ? st | PS_DETECT : st & ~PS_DETECT);
        if (o.showCancelled >= 0) st = (uint8_t)(o.showCancelled ? st | PS_SHOWCANCELLED : st & ~PS_SHOWCANCELLED);
        return st;
    }
    void pqPush(int s, int slot, uint64_t t, const Val& v, uint8_t s0, uint8_t s1) {
        uint64_t gen = ++pendGen;
        auto& q = pq[{s, slot}];
        auto at = q.end();   // keep the queue in time order
        while (at != q.begin() && (at - 1)->t > t) --at;
        q.insert(at, PEv{t, gen, v, s0, s1});
        laterDrv[t].push_back({s, slot, gen, s0, s1});
        wheel[t];
    }
    // The bits of `lead` that differ from `before`, as x: a pulse filtered to x.
    static Val pulseX(const Val& before, const Val& lead) {
        Val x = lead;
        for (int b = 0; b < lead.w; b++)
            if (bitAt(before, b) != bitAt(lead, b)) setBit(x, b, 2);
        return x;
    }
    // A new change v of signal s (slot), with the delay and pulse limits of
    // its transition. The last pending change is the pulse's leading edge
    // and v its trailing edge: a pulse at least as wide as the error limit
    // passes, one at least as wide as the reject limit becomes x (from the
    // leading edge, or at once with on-detect), a narrower one disappears.
    // A trailing edge due before its leading edge cancels it, or with
    // showcancelled makes x between the two (from now with on-detect)
    // (30.7.4).
    void pulseSchedule(int s, int slot, const Val& cur, const Val& v, Lim L, uint8_t style, uint8_t s0, uint8_t s1);   // kernel object (MSIM_KDEF below)
    void applyOrPush(int s, int slot, uint64_t t, const Val& v, uint8_t s0, uint8_t s1) {
        if (t == now) applySlot(s, slot, v, s0, s1);
        else pqPush(s, slot, t, v, s0, s1);
    }
    void applySlot(int s, int slot, const Val& v, uint8_t s0, uint8_t s1) {
        if (slot == PQ_PATH) {
            applyingPathVar = true;
            set(s, v);
            applyingPathVar = false;
            return;
        }
        if (slot <= PQ_VAR) {
            int d = PQ_VAR - slot;
            auto vp = varPathDrv.find({s, d});
            if (vp != varPathDrv.end()) vp->second.second = v;
            applyingVar = true;
            drive(s, d, v, s0, s1);
            applyingVar = false;
            return;
        }
        auto& sh = shadowOf[s];
        int d = PQ_SRC - slot;
        if ((size_t)d >= sh.drv.size()) return;
        sh.drv[(size_t)d] = Drv{v, s0, s1};
        const Sig& net = sigs[(size_t)sh.net];
        Val r = net.kind != NR_WIRE ? resolveNet(net.kind, sh.drv.data(), sh.drv.size(), sigs[(size_t)s].w, sigs[(size_t)s].val)
                                    : resolveDrives(sh.drv.data(), sh.drv.size(), sigs[(size_t)s].w);
        set(s, r);
    }
    // A pending change (laterDrv) of a pulse queue is due: apply it unless
    // it was cancelled.
    bool runPulse(int s, int slot, uint64_t gen) {
        auto it = pq.find({s, slot});
        if (it == pq.end()) return true;
        auto& q = it->second;
        for (size_t k = 0; k < q.size(); k++) {
            if (q[k].gen != gen) continue;
            PEv e = q[k];
            q.erase(q.begin() + (long)k);
            applySlot(s, slot, e.v, e.s0, e.s1);
            break;
        }
        return true;
    }

    // Interconnect delays from each source of a net with several sources to
    // one load (32.4.4): the load's value is the resolution of the net's
    // drivers, each seen through its own delay. shadowOf[load] keeps those
    // delayed drivers; loadsOf[net] lists the loads.
    struct Shadow {
        int net = -1;
        vector<Drv> drv;
        Delay12 all;                        // PORT / NETDELAY: from every source
        map<int, Delay12> from;             // INTERCONNECT: from one driver of the net
    };
    unordered_map<int, Shadow> shadowOf;
    unordered_map<int, vector<int>> loadsOf;
    bool shadowed(int s) const { return !shadowOf.empty() && shadowOf.count(s); }
    Shadow& addShadow(int load, int net) {
        auto [it, fresh] = shadowOf.try_emplace(load);
        if (fresh) {
            it->second.net = net;
            it->second.drv = sigs[(size_t)net].drv;
            loadsOf[net].push_back(load);
            if ((size_t)load < timedOut.size()) timedOut[(size_t)load] = 1;
        }
        return it->second;
    }
    void shadowDrive(int net, int d);   // kernel object (MSIM_KDEF below)
    // A gate or UDP driver with SDF DEVICE delays (32.4.1): inertial, by
    // the transition's delay.
    void driveGate(int s, int d, Val v, uint8_t s0, uint8_t s1, const uint64_t* dl) {
        auto& g = sigs[s];
        Val nv = g.w <= 64 ? make(v.v, v.x, g.w, v.z) : clipRead(v, g.w);
        const Val& cur = g.drv[(size_t)d].v;
        scheduleIn(s, d, nv, cur, delay12(dl, cur, nv), s0, s1);
    }

    // Specify path outputs and interconnect loads (30.4, 32.4.4). timedOut[s]
    // marks a net whose resolved value takes a path or interconnect delay;
    // lastChg is the time each path input last changed (30.5.3).
    vector<uint8_t> timedOut, pathIn;
    vector<uint64_t> lastChg;
    unordered_map<int, vector<int>> pathsTo;               // output -> pathRecs() indices
    unordered_map<int, Delay12> icDelay;                   // load port -> interconnect delay (every source)
    bool (*pathCond)(const E&) = nullptr;                  // a path condition holds (x counts)
    // Sizes the tables once the design is lowered and annotated.
    void setupPaths() {
        timedOut.assign(sigs.size(), 0);
        pathIn.assign(sigs.size(), 0);
        lastChg.assign(sigs.size(), 0);
        pathsTo.clear();
        auto& P = pathRecs();
        varPathDrv.clear();
        for (size_t k = 0; k < P.size(); k++) {
            pathsTo[P[k].dst].push_back((int)k);
            pathIn[(size_t)P[k].src] = 1;
            if (!P[k].dstVar) { timedOut[(size_t)P[k].dst] = 1; continue; }
            bool linked = false;
            for (const PortLink& l : outLinks())
                if (l.formal == P[k].dst) {
                    linked = true;
                    varPathDrv[{l.net, l.drv}] = {P[k].dst, sigs[(size_t)l.net].drv[(size_t)l.drv].v};
                    if (now == 0) sigs[(size_t)l.net].val = allx(sigs[(size_t)l.net].w);   // x until the first value arrives
                }
            if (!linked && P[k].dstIface) sigs[(size_t)P[k].dst].fl |= SF_PATHV;   // 25.6
        }
        // No path: pathIn stays empty, which the fast writes (bitEdgeOk,
        // setBitsV) test for. Sized, it sent every one-bit edge and every
        // in-place bit write through set() and a whole-vector copy.
        if (P.empty()) { pathIn.clear(); pathIn.shrink_to_fit(); lastChg.clear(); lastChg.shrink_to_fit(); }
        else edgeOff = true;
        for (auto& [sg, d] : icDelay) timedOut[(size_t)sg] = 1;
        for (auto& [sg, sh] : shadowOf) timedOut[(size_t)sg] = 1;
        // Like a net delay, a delayed net with drivers is x until its first
        // value arrives (28.16).
        for (size_t k = 0; k < timedOut.size(); k++)
            if (timedOut[k] && !sigs[k].drv.empty() && now == 0) sigs[k].val = allx(sigs[k].w);
    }
    // The delay of one transition: each changed bit's from/to levels pick
    // one of the 12 delays; a vector takes the smallest.
    template <class D> static uint64_t delay12(const D& d, const Val& from, const Val& to) {
        uint64_t best = ~0ULL;
        int w = to.w;
        for (int k = 0; k < w; k++) {
            int f = bitAt(from, k), t = bitAt(to, k);
            if (f == t) continue;
            best = std::min<uint64_t>(best, d[(size_t)transIdx(f, t)]);
        }
        return best == ~0ULL ? 0 : best;
    }
    // Delay and pulse limits of a change: a vector takes the transition
    // with the smallest delay among its changed bits.
    template <class D> static Lim lim12(const D& x, const Val& from, const Val& to) {
        Lim L;
        bool any = false;
        for (int k = 0; k < to.w; k++) {
            int f = bitAt(from, k), t = bitAt(to, k);
            if (f == t) continue;
            int i = transIdx(f, t);
            if (!any || x.d[i] < L.d) { L = {x.d[i], x.rj[i], x.er[i]}; any = true; }
        }
        return L;
    }
    // 30.5.3: the paths to s whose input changed most recently and whose
    // condition holds (an ifnone path when no conditional path between the
    // same ports holds) are active; the delay is the smallest of theirs.
    // With no active path there is no path delay. An interconnect delay to
    // a load port comes after the path delay of a path ending there.
    Lim pathLim(int s, const Val& from, const Val& to);   // kernel object (MSIM_KDEF below)
    // Bidirectional switches (28.8). Nets joined by switches that are on form
    // one group; every net in it takes the resolution of all the group's
    // drivers. A driver seen through a switch is reduced (28.13.1): supply
    // becomes strong through a tran, and each rtran lowers it one more step.
    // A switch with an X or Z control is resolved both ways: bits that
    // differ become X.
    // A switch with w >= 0 joins only bits [aLo, aLo+w) of a to [bLo, bLo+w)
    // of b (an inout port on a part of a net).
    struct TranSw { int a, b; bool resist; int aLo = 0, bLo = 0, w = -1; int state = -1; };   // state: 0 off, 1 on, 2 unknown
    vector<TranSw> trans;
    vector<vector<int>> tranOf;   // net -> its switches
    void addTran(int a, int b, bool resist, int aLo = 0, int bLo = 0, int w = -1) {
        if (tranOf.size() != sigs.size()) tranOf.resize(sigs.size());
        tranOf[(size_t)a].push_back((int)trans.size());
        tranOf[(size_t)b].push_back((int)trans.size());
        trans.push_back({a, b, resist, aLo, bLo, w});
    }
    void tranCtl(int id, int st) {
        if (trans[(size_t)id].state == st) return;
        trans[(size_t)id].state = st;
        tranResolve(trans[(size_t)id].a);
        tranResolve(trans[(size_t)id].b);
    }
    static uint8_t tranReduce(uint8_t s, bool resist) {
        static const uint8_t r[8] = {STR_HIZ, STR_SMALL, STR_SMALL, STR_MEDIUM, STR_MEDIUM, STR_WEAK, STR_PULL, STR_PULL};
        if (resist) return r[s & 7];
        return s == STR_SUPPLY ? STR_STRONG : s;
    }
    // The value net n sees: the drivers of every net it reaches through
    // switches that are on (and, when unkOn, those with an unknown control).
    Val tranValue(int n, bool unkOn, vector<int>& seen) {
        uint8_t kind;
        vector<Drv> all = tranDrivers(n, unkOn, seen, kind);
        const Sig& g = sigs[(size_t)n];
        return kind != NR_WIRE ? resolveNet(kind, all.data(), all.size(), g.w, g.val)
                               : resolveDrives(all.data(), all.size(), g.w);
    }
    // Those drivers, as n's bits and with the strengths they arrive with
    // (28.13, 28.14), and the kind of net the group resolves as.
    vector<Drv> tranDrivers(int n, bool unkOn, vector<int>& seen, uint8_t& kindOut, bool lh = false) {
        // Best path to each net: the fewest resistive steps, then any switch
        // at all. Bit b of n is bit b + delta of the net reached, for b in [lo, hi).
        // A net can be reached more than once, each time for a different
        // range of n's bits (an inout port on {p[0], p[1]}), so a path is
        // keyed by the net, the shift and the first bit.
        struct Reach { int k; bool crossed; int delta, lo, hi; bool unk = false; };   // unk: through a switch whose control is x or z
        const Sig& g = sigs[(size_t)n];
        map<std::tuple<int, int, int>, Reach> best;
        deque<std::tuple<int, int, int>> q{{n, 0, 0}};
        best[{n, 0, 0}] = {0, false, 0, 0, g.w};
        while (!q.empty()) {
            auto key = q.front(); q.pop_front();
            int m = std::get<0>(key);
            Reach r = best[key];
            for (int id : tranOf[(size_t)m]) {
                const TranSw& t = trans[(size_t)id];
                if (t.state == 0 || t.state < 0 || (t.state == 2 && !unkOn && !lh)) continue;
                // From m across the switch: m is its a or its b terminal, or
                // both when it joins two parts of one net (tran(a[0], a[1])).
                for (int side = 0; side < 2; side++) {
                    bool fromA = side == 0;
                    if ((fromA ? t.a : t.b) != m) continue;
                    int o = fromA ? t.b : t.a;
                    Reach nb{r.k + (t.resist ? 1 : 0), true, r.delta, r.lo, r.hi, r.unk || t.state == 2};
                    if (t.w >= 0) {   // only the joined bits, moved to o's place
                        int mLo = fromA ? t.aLo : t.bLo, oLo = fromA ? t.bLo : t.aLo;
                        nb.lo = std::max(r.lo, mLo - r.delta);
                        nb.hi = std::min(r.hi, mLo + t.w - r.delta);
                        nb.delta = r.delta + oLo - mLo;
                        if (nb.lo >= nb.hi) continue;
                    }
                    std::tuple<int, int, int> ok{o, nb.delta, nb.lo};
                    auto it = best.find(ok);
                    if (it != best.end() && it->second.k <= nb.k) continue;
                    best[ok] = nb;
                    q.push_back(ok);
                }
            }
        }
        vector<Drv> all;
        uint8_t kind = g.kind;
        for (auto& [key, r] : best) {
            int m = std::get<0>(key);
            if (seen.empty() || seen.back() != m) seen.push_back(m);   // keys of one net are neighbours
            const Sig& sm = sigs[(size_t)m];
            if (kind == NR_WIRE && sm.kind != NR_WIRE && r.lo == 0 && r.hi == g.w) kind = sm.kind;   // a wire joined to a tri1 is pulled too
            bool same = r.delta == 0 && r.lo == 0 && r.hi == g.w && sm.w == g.w;
            for (Drv d : sm.drv) {
                if (r.crossed) {
                    d.s0 = tranReduce(d.s0, false);
                    d.s1 = tranReduce(d.s1, false);
                }
                for (int k = 0; k < r.k; k++) { d.s0 = tranReduce(d.s0, true); d.s1 = tranReduce(d.s1, true); }
                if (lh && r.unk) {   // maybe on, maybe off: a 0 arrives as L (0 or z), a 1 as H (28.12.1)
                    Drv l = d, h = d;
                    l.s1 = STR_HIZ; h.s0 = STR_HIZ;
                    for (int b = 0; b < sm.w; b++) {
                        int v = bitAt(d.v, b);
                        setBit(l.v, b, v == 0 || v == 2 ? 2 : 3);
                        setBit(h.v, b, v == 1 || v == 2 ? 2 : 3);
                    }
                    if (!same) {
                        Val lv = make(0, 0, g.w), hv = make(0, 0, g.w);
                        for (int b = 0; b < g.w; b++) {
                            bool in = b >= r.lo && b < r.hi;
                            setBit(lv, b, in ? bitAt(l.v, b + r.delta) : 3);
                            setBit(hv, b, in ? bitAt(h.v, b + r.delta) : 3);
                        }
                        l.v = lv; h.v = hv;
                    }
                    all.push_back(l); all.push_back(h);
                    continue;
                }
                if (!same) {   // as n's bits: those outside the joined range are Z
                    Val v = make(0, 0, g.w);
                    for (int b = 0; b < g.w; b++) setBit(v, b, b >= r.lo && b < r.hi ? bitAt(d.v, b + r.delta) : 3);
                    d.v = v;
                }
                all.push_back(d);
            }
        }
        kindOut = kind;
        return all;
    }
    void tranResolve(int s) {
        vector<int> group, scratch;
        Val v = tranValue(s, true, group);
        bool unknown = false;
        for (int m : group)
            for (int id : tranOf[(size_t)m]) if (trans[(size_t)id].state == 2) unknown = true;
        vector<pair<int, Val>> vals;
        for (int m : group) {
            Val on = m == s ? v : tranValue(m, true, scratch);
            if (unknown) {
                Val off = tranValue(m, false, scratch);
                for (int b = 0; b < sigs[(size_t)m].w; b++)
                    if (bitAt(on, b) != bitAt(off, b)) setBit(on, b, 2);
            }
            vals.push_back({m, on});
        }
        for (auto& [m, val] : vals) set(m, val);
        // Links that pass on a group member's strength (MOS data, ports) see
        // the group's drivers: they may have changed with no new value.
        if (!mosOf.empty())
            for (int m : group)
                if ((size_t)m < mosOf.size() && !mosOf[(size_t)m].empty()) mosAgain(m);
    }
    Val get(int s) const {
        return sigs[s].w <= 64 ? make(sigs[s].val.v, sigs[s].val.x, sigs[s].w, sigs[s].val.z)
                               : clipRead(sigs[s].val, sigs[s].w);
    }
    // A nonblocking assignment from the reactive region set goes to re-NBA (4.4.2.8).
    void nba(int s, Val v, int hi = -1, int lo = 0) {
        if (region == R_REACTIVE) { reNbaq.push_back({s, v, hi, lo}); rare = true; }
        else nbaq.push_back({s, v, hi, lo});
    }

    // Delayed drivers and net delays (10.3.3, 28.16). Each (signal, driver)
    // has at most one update in flight; d = -1 is the net delay of signal s,
    // applied to its resolved value. A new value that differs from the one in
    // flight cancels it, and one equal to the current value schedules nothing.
    unordered_map<int, vector<uint64_t>> netDelay;   // signal -> rise, fall, turn-off ticks
    struct Pend { Val v; uint64_t gen = 0; bool live = false; };
    map<pair<int, int>, Pend> pend;
    struct LaterDrv { int s, d; uint64_t gen; uint8_t s0, s1; };
    map<uint64_t, vector<LaterDrv>> laterDrv;
    uint64_t pendGen = 0;
    static bool sameVal(const Val& a, const Val& b) {
        return a.w == b.w && a == b;
    }
    // Table 28-9 for one bit (0, 1, x = 2, z = 3); 10.3.3 for vectors.
    static uint64_t pickDelay(const vector<uint64_t>& dl, const Val& from, const Val& to) {
        size_t n = dl.size();
        if (n == 1) return dl[0];
        uint64_t rise = dl[0], fall = dl[1];
        uint64_t off = n == 3 ? dl[2] : std::min(rise, fall);
        uint64_t lo = std::min({rise, fall, off});
        if (to.w == 1) {
            int b = (to.x & 1) ? ((to.z & 1) ? 3 : 2) : (int)(to.v & 1);
            return b == 1 ? rise : b == 0 ? fall : b == 3 ? off : lo;
        }
        bool allZ = true, zero = true, fromZero = true;
        for (int k = 0; k < to.w; k++) {
            int t = bitAt(to, k), f = bitAt(from, k);   // 0, 1, 2 = x, 3 = z
            if (t == 3 && f == 3) continue;   // a bit this driver leaves alone (assign #(r, f) v[3] = ...)
            if (t != 3) allZ = false;
            if (t != 0) zero = false;
            if (f != 0) fromZero = false;
        }
        if (allZ) return off;
        if (zero && !fromZero) return fall;
        return rise;
    }
    void schedule(int s, int d, Val v, const Val& cur, const vector<uint64_t>& dl, uint8_t s0, uint8_t s1) {
        uint64_t t = sameVal(v, cur) ? 0 : pickDelay(dl, cur, v);
        scheduleIn(s, d, std::move(v), cur, t, s0, s1);
    }
    // The same with the delay t already chosen for the change from cur to v.
    void scheduleIn(int s, int d, Val v, const Val& cur, uint64_t t, uint8_t s0, uint8_t s1) {
        auto& p = pend[{s, d}];
        if (p.live) {
            if (sameVal(v, p.v)) return;   // already on its way
            p.live = false;
        }
        if (sameVal(v, cur)) return;
        if (t == 0) { apply(s, d, v, s0, s1); return; }
        p.v = v;
        p.gen = ++pendGen;
        p.live = true;
        laterDrv[now + t].push_back({s, d, p.gen, s0, s1});
        wheel[now + t];
    }
    void apply(int s, int d, const Val& v, uint8_t s0, uint8_t s1) {
        if (d >= 0) drive(s, d, v, s0, s1);
        else set(s, v);
    }
    // A driver with a delay: schedule its new value.
    void driveLater(int s, int d, Val v, uint8_t s0, uint8_t s1, const vector<uint64_t>& dl) {
        auto& g = sigs[s];
        Val nv = g.w <= 64 ? make(v.v, v.x, g.w, v.z) : clipRead(v, g.w);
        schedule(s, d, nv, g.drv[d].v, dl, s0, s1);
    }
    void runLaterDrv() {
        auto it = laterDrv.find(now);
        if (it == laterDrv.end()) return;
        auto batch = std::move(it->second);
        laterDrv.erase(it);
        for (auto& l : batch) {
            if (l.d == PQ_DECAY) { decayFire(l.s, l.gen); continue; }   // 28.16.2
            if (l.d <= PQ_PATH) { runPulse(l.s, l.d, l.gen); continue; }   // 30.7, 32.4.4
            auto pi = pend.find({l.s, l.d});
            if (pi == pend.end() || !pi->second.live || pi->second.gen != l.gen) continue;   // cancelled
            Val v = pi->second.v;
            pi->second.live = false;
            apply(l.s, l.d, v, l.s0, l.s1);
        }
    }
    // a <= #d b: an NBA in the slot d ticks from now (9.4.5). The empty wheel
    // entry makes the kernel stop at that time even if nothing else does.
    map<uint64_t, vector<NbaItem>> laterNba;
    // Processes ended by disable / disable fork (9.6). Their pending delays
    // are dropped, so they do not keep time going.
    unordered_set<void*> dead;
    void nbaAt(uint64_t t, int s, Val v, int hi = -1, int lo = 0) {
        if (t == now) { nba(s, v, hi, lo); return; }
        laterNba[t].push_back({s, v, hi, lo});
        wheel[t];
    }
    static int bit0(const Val& v) { return (v.x & 1) ? 2 : (int)(v.v & 1); }

    // Format a $display / $write line (IEEE 1800 21.2.1).
    //   %b %o %h/%x  full width, MSB first. A digit whose bits are all x is x,
    //                all z is z; a digit that is only partly unknown is X / Z.
    //   %d           right-justified to the width of the largest value (as
    //                Icarus does). A signed value prints with a minus sign.
    //                An all-X value is "x", all-Z is "z", partly unknown "X"/"Z".
    //   %c           the low 8 bits as a character
    //   %s           the value as 8-bit characters; leading zero bytes are
    //                spaces, and %0s drops them
    //   %t           a time, right-justified to 20 columns
    //   %m           the scope name (minisim has one: the top module)
    //   %0<f>        no padding: %0d / %0t drop the spaces, %0b / %0h / %0o
    //                drop leading zeros. %<n><f> pads to at least n columns.
    //   %%           a percent sign
    // An argument without a matching specifier is ignored, and a specifier
    // without an argument is printed as written.
    // %f %e %g (21.2.1.3): a real, or an integer converted to one; prec < 0
    // is the C default of 6. `R` is a real argument with no specifier.
    static string fmtReal(char c, double d, int minW, int prec, bool zero) {
        char spec[16], buf[512];
        if (c == 'R') { snprintf(buf, sizeof buf, "%#g", d); return buf; }
        if (prec < 0) prec = 6;
        snprintf(spec, sizeof spec, "%%%s*.*%c", zero ? "" : "", c);
        snprintf(buf, sizeof buf, spec, zero ? 0 : minW, prec, d);
        return buf;
    }
    // %b/%o/%h/%d of a value that does not fit in one limb. Digit rules match
    // the single-word formatter: an all-x digit is x, a mixed digit is X.
    static string fmtWide(char c, Val v, int minW, bool zero) {
        bool zfill = zero && minW > 0;   // %05d / %02h: a zero-filled field
        if (zfill) zero = false;
        auto digits = [&](int bits) {
            int n = (v.w + bits - 1) / bits;
            string s(n, '0');
            for (int d = 0; d < n; d++) {
                int lo = d * bits, hi = std::min(lo + bits, v.w);
                int xz = 0, zz = 0, val = 0, cnt = hi - lo;
                for (int b = 0; b < cnt; b++) {
                    int t = bitAt(v, lo + b);
                    if (t == 3) zz++;
                    else if (t == 2) xz++;
                    else if (t == 1) val |= 1 << b;
                }
                char ch;
                if (zz == cnt) ch = 'z';
                else if (xz + zz == cnt && zz == 0) ch = 'x';
                else if (zz) ch = 'Z';
                else if (xz) ch = 'X';
                else ch = "0123456789abcdef"[val];
                s[n - 1 - d] = ch;
            }
            if (zero) {
                size_t k = s.find_first_not_of('0');
                s = k == string::npos ? "0" : s.substr(k);
            }
            return s;
        };
        string body;
        bool pad = true;
        int natural = 0;
        switch (c) {
            case 'b': body = digits(1); pad = false; break;
            case 'o': body = digits(3); pad = false; break;
            case 'h': case 'x': body = digits(4); pad = false; break;
            case 'c': {
                unsigned char ch = 0;
                for (int b = 0; b < 8; b++) if (bitAt(v, b) == 1) ch |= (unsigned char)(1u << b);
                body = string(1, (char)ch);
                pad = false;
                break;
            }
            case 's': {   // leading zero bytes as spaces (21.2.1.7, 21.2.1.3), a zero byte inside as one too
                for (int b = (v.w + 7) / 8 - 1; b >= 0; b--) {
                    unsigned char ch = 0;
                    for (int k = 0; k < 8 && 8 * b + k < v.w; k++) if (bitAt(v, 8 * b + k) == 1) ch |= (unsigned char)(1u << k);
                    if (ch || !body.empty()) body += ch ? (char)ch : ' ';
                }
                natural = (v.w + 7) / 8;
                break;
            }
            case 't':
            case 'd': {
                int nx, nz;
                countXZ(v, nx, nz);
                bool neg = v.sgn && v.w > 0 && !anyX(v) && bitAt(v, v.w - 1) == 1;
                if (nx == v.w) body = "x";
                else if (nx) body = "X";
                else if (nz == v.w) body = "z";
                else if (nz) body = "Z";
                else if (neg) body = "-" + uToDec(negVal(v));
                else body = uToDec(v);
                if (c == 't') natural = 20;
                else {
                    // Same width Icarus uses: floor((w - signed)*log10(2)) + 1, plus the sign.
                    int nb = v.sgn ? v.w - 1 : v.w;
                    natural = (int)((nb * 146L + 484) / 485);
                    if (v.sgn) natural++;
                    if (natural < 1) natural = 1;
                }
                break;
            }
        }
        if (zfill) {   // the field filled with zeros, after any sign
            size_t at = !body.empty() && body[0] == '-' ? 1 : 0;
            if ((int)body.size() < minW && c != 'c' && c != 's') body.insert(at, string(minW - body.size(), '0'));
            else if ((int)body.size() < minW) body = string(minW - body.size(), ' ') + body;
            return body;
        }
        int width = zero ? 0 : (minW > 0 ? minW : (pad ? natural : 0));
        if ((int)body.size() < width) body = string(width - body.size(), ' ') + body;
        return body;
    }
    static string fmtVal(char c, Val v, int minW, bool zero) {
        bool zfill = zero && minW > 0;   // %05d / %02h: a zero-filled field
        if (zfill) zero = false;
        if (v.str) {   // a string (6.16) prints its text with %s, and as bytes otherwise
            if (c == 's') {
                string t = v_str(v);
                // A literal can hold zero bytes ("\000a"): printed as for a
                // vector, a space each, and the leading ones dropped by %0s.
                if (t.find('\0') != string::npos) {
                    size_t k = 0;
                    if (zero) while (k < t.size() && !t[k]) k++;
                    t = t.substr(k);
                    for (char& ch : t) if (!ch) ch = ' ';
                }
                if (minW > 0 && (int)t.size() < minW) t = string(minW - t.size(), ' ') + t;
                return t;
            }
            const string& t = v_str(v);
            uint64_t b = 0;
            for (char ch : t) b = (b << 8) | (unsigned char)ch;
            v = make(b, 0, std::max(8, std::min(64, (int)t.size() * 8)));
        }
        if (v.real && (c == 'd' || c == 't' || c == 'b' || c == 'o' || c == 'h' || c == 'x' || c == 'c'))
            v = v_rtoi(v, 64, true, false);   // a real printed as an integer is rounded
        if (v.w > 64) return fmtWide(c, v, minW, zero);
        auto digits = [&](int bits) {
            int n = (v.w + bits - 1) / bits;
            string s(n, '0');
            for (int d = 0; d < n; d++) {
                int lo = d * bits, hi = std::min(lo + bits, v.w);
                uint64_t m = mask(hi - lo) << lo;
                uint64_t x = v.x & m, z = v.z & m;
                char ch;
                if (z == m) ch = 'z';
                else if (x == m && !z) ch = 'x';
                else if (z) ch = 'Z';
                else if (x) ch = 'X';
                else ch = "0123456789abcdef"[(v.v & m) >> lo];
                s[n - 1 - d] = ch;
            }
            if (zero) {
                size_t k = s.find_first_not_of('0');
                s = k == string::npos ? "0" : s.substr(k);
            }
            return s;
        };
        string body;
        bool pad = true;   // right-justify %d / %t to their natural width
        int natural = 0;
        switch (c) {
            case 'b': body = digits(1); pad = false; break;
            case 'o': body = digits(3); pad = false; break;
            case 'h': case 'x': body = digits(4); pad = false; break;
            case 'c': body = string(1, char(v.v & 0xff)); pad = false; break;
            case 's': {
                for (int b = (v.w + 7) / 8 - 1; b >= 0; b--) {
                    char ch = char((v.v >> (8 * b)) & 0xff);
                    if (ch || !body.empty()) body += ch ? ch : ' ';
                }
                // A leading zero byte is not printed as a character, but the
                // field keeps one column per byte, as for %d: %s pads with
                // spaces, %0s does not (21.2.1.3, 21.2.1.7).
                natural = (v.w + 7) / 8;
                break;
            }
            case 't':
            case 'd': {
                uint64_t m = mask(v.w);
                int nx = __builtin_popcountll(v.x & ~v.z & m);
                int nz = __builtin_popcountll(v.z & m);
                bool neg = v.sgn && v.w > 0 && !v.x && ((v.v >> (v.w - 1)) & 1);
                if (nx == v.w) body = "x";
                else if (nx) body = "X";
                else if (nz == v.w) body = "z";
                else if (nz) body = "Z";
                else if (neg) {
                    uint64_t mag = (~v.v + 1) & m;
                    if (v.w == 64) mag = ~v.v + 1;
                    body = "-" + to_string(mag);
                } else body = to_string(v.v & m);
                if (c == 't') natural = 20;
                else {
                    natural = (int)((v.w * 146L + 484) / 485);
                    if (v.sgn) natural++;
                    if (natural < 1) natural = 1;
                }
                break;
            }
        }
        if (zfill) {   // the field filled with zeros, after any sign
            size_t at = !body.empty() && body[0] == '-' ? 1 : 0;
            if ((int)body.size() < minW && c != 'c' && c != 's') body.insert(at, string(minW - body.size(), '0'));
            else if ((int)body.size() < minW) body = string(minW - body.size(), ' ') + body;
            return body;
        }
        int width = zero ? 0 : (minW > 0 ? minW : (pad ? natural : 0));
        if ((int)body.size() < width) body = string(width - body.size(), ' ') + body;
        return body;
    }
    // A time in kernel ticks, in the units, precision and suffix $timeformat
    // set (20.4.3), right-justified to its minimum width (or minW if given).
    static string fmtTime(Val v, int minW) {
        const TimeFmt& tf = timeFmt();
        string body;
        if (v.real) {
            double d = v_real(v) * std::pow(10.0, tf.tickExp - tf.units);
            char buf[512];
            snprintf(buf, sizeof buf, "%.*f", std::max(0, tf.prec), d);
            body = buf;
        } else if (anyX(v)) {
            body = fmtVal('d', v, 0, true);
        } else {
            unsigned __int128 t = (unsigned __int128)(v.v & mask(std::min(64, v.w)));
            auto p10 = [](int n) { unsigned __int128 r = 1; while (n-- > 0) r *= 10; return r; };
            int sh = tf.tickExp - tf.units;   // ticks -> units: * 10^sh
            int pr = std::max(0, tf.prec);
            // value * 10^pr, rounded to an integer
            unsigned __int128 q;
            if (sh + pr >= 0) q = t * p10(sh + pr);
            else { unsigned __int128 d = p10(-(sh + pr)); q = (t + d / 2) / d; }
            auto u128 = [](unsigned __int128 x) {
                string r;
                do { r += char('0' + (int)(x % 10)); x /= 10; } while (x);
                return string(r.rbegin(), r.rend());
            };
            unsigned __int128 P = p10(pr);
            body = u128(q / P);
            if (pr > 0) {
                string f = u128(q % P);
                body += "." + string(pr - f.size(), '0') + f;
            }
        }
        body += tf.suffix;
        int w = minW >= 0 ? minW : tf.width;
        if ((int)body.size() < w) body = string(w - body.size(), ' ') + body;
        return body;
    }
    static inline Sim* self = nullptr;   // the simulator, for %v
    // %v (21.2.1.4): two strength characters and a value. The strength of a
    // net bit comes from its drivers, resolved as the net is (28.12); a
    // variable, or a net with no driver that still has a value (tri0, tri1,
    // supply, trireg), gets the strength its kind implies.
    // A vector: each bit, the most significant first, joined by '_' (as
    // other simulators print it; 21.2.1.4 defines scalars).
    static string strengthText(const E& a0, const Reader& rd) {
        E a = a0;
        while (a && a->op == Op::Resize && !a->kids.empty()) a = a->kids[0];
        if (!(a && a->op == Op::Ref && !isRel(a->sig) && !a->at)) return strengthBit(a0, rd, 0);
        int w = eval(a, rd).w;
        if (w <= 1) return strengthBit(a0, rd, 0);
        string r;
        for (int k = w - 1; k >= 0; k--) r += strengthBit(a, rd, k) + (k ? "_" : "");
        return r;
    }
    static string strengthBit(const E& a0, const Reader& rd, int k) {
        static const char* MN[8] = {"Hi", "Sm", "Me", "We", "La", "Pu", "St", "Su"};
        E a = a0;
        while (a && a->op == Op::Resize && !a->kids.empty()) a = a->kids[0];
        int sig = -1, bit = 0;
        if (a && a->op == Op::Ref && !isRel(a->sig) && !a->at) { sig = a->sig; bit = k; }
        else if (a && a->op == Op::Slice && a->hi == a->lo && !a->kids.empty() && a->kids[0] &&
                 a->kids[0]->op == Op::Ref && !isRel(a->kids[0]->sig) && !a->kids[0]->at) {
            sig = a->kids[0]->sig; bit = a->lo;
        }
        int v = bitAt(eval(a0, rd), k);   // 0, 1, 2 = x, 3 = z
        SBit sb;
        bool have = false;
        if (sig >= 0 && self) {
            const Sig& g = self->sigs[sig];
            if ((size_t)sig < self->tranOf.size() && !self->tranOf[(size_t)sig].empty()) {   // the drivers of its switch group (28.8)
                vector<int> seen;
                uint8_t kind;
                vector<Drv> all = self->tranDrivers(sig, false, seen, kind, true);
                if (kind == NR_TRI0 || kind == NR_TRI1) sb = kind == NR_TRI1 ? sbit_1(STR_PULL) : sbit_0(STR_PULL);
                for (const Drv& d : all) {
                    int t = bitAt(d.v, bit);
                    SBit cur = t == 3 ? SBit{} : t == 2 ? sbit_x(d.s0, d.s1) : t == 1 ? sbit_1(d.s1) : sbit_0(d.s0);
                    sb = sbit_resolv(sb, cur);
                }
                have = true;
            } else if (!g.drv.empty() && g.kind == NR_WIRE) {
                for (const Drv& d : g.drv) {
                    int t = bitAt(d.v, bit);
                    SBit cur = t == 3 ? SBit{} : t == 2 ? sbit_x(d.s0, d.s1) : t == 1 ? sbit_1(d.s1) : sbit_0(d.s0);
                    sb = sbit_resolv(sb, cur);
                }
                have = true;
            } else if (g.kind == NR_TRI0 || g.kind == NR_TRI1) {   // its drivers and its own pull (6.6.5)
                sb = g.kind == NR_TRI1 ? sbit_1(STR_PULL) : sbit_0(STR_PULL);
                for (const Drv& d : g.drv) {
                    int t = bitAt(d.v, bit);
                    SBit cur = t == 3 ? SBit{} : t == 2 ? sbit_x(d.s0, d.s1) : t == 1 ? sbit_1(d.s1) : sbit_0(d.s0);
                    sb = sbit_resolv(sb, cur);
                }
                have = true;
            } else if (g.net) {
                unsigned st = g.kind == NR_SUPPLY0 || g.kind == NR_SUPPLY1 ? STR_SUPPLY
                            : g.kind == NR_TRIREG && g.drv.empty() ? self->chargeOf(sig)
                            : (g.kind == NR_TRI0 || g.kind == NR_TRI1) && v == (g.kind == NR_TRI1 ? 1 : 0) ? STR_PULL
                            : STR_STRONG;
                if (v == 3) sb = SBit{};
                else if (g.kind == NR_TRIREG && !g.drv.empty()) {   // a driven trireg: its drivers, else its charge
                    for (const Drv& d : g.drv) {
                        int t = bitAt(d.v, bit);
                        SBit cur = t == 3 ? SBit{} : t == 2 ? sbit_x(d.s0, d.s1) : t == 1 ? sbit_1(d.s1) : sbit_0(d.s0);
                        sb = sbit_resolv(sb, cur);
                    }
                    if (sbit_z(sb)) {
                        uint8_t c = self->chargeOf(sig);
                        sb = v == 1 ? sbit_1(c) : v == 0 ? sbit_0(c) : sbit_x(c, c);
                    }
                } else sb = v == 1 ? sbit_1(st) : v == 0 ? sbit_0(st) : sbit_x(st, st);
                have = true;
            }
        }
        if (!have) sb = v == 3 ? SBit{} : v == 1 ? sbit_1(STR_STRONG) : v == 0 ? sbit_0(STR_STRONG) : sbit_x(STR_STRONG, STR_STRONG);
        if (sbit_z(sb)) return "HiZ";
        int lg = sbit_logic(sb);
        if (lg == 0 || lg == 1) {   // a range of strengths: the highest and the lowest level as digits
            if (sb.s0 == sb.s1) return string(MN[sb.s0]) + (lg ? "1" : "0");
            return std::to_string(std::max(sb.s0, sb.s1)) + std::to_string(std::min(sb.s0, sb.s1)) + (lg ? "1" : "0");
        }
        // x: one strength on both sides, H / L when one side is high
        // impedance (a 1 or z, a 0 or z), else the two levels as digits
        if (sb.s0 == sb.s1) return string(MN[sb.s0]) + "X";
        if (sb.s0 == 0) return string(MN[sb.s1]) + "H";
        if (sb.s1 == 0) return string(MN[sb.s0]) + "L";
        return std::to_string(sb.s0) + std::to_string(sb.s1) + "X";
    }
    // The text of a format and its arguments ($display, $sformatf).
    static string sformat(const string& fmt, const vector<E>& args, const Reader& rd) {
        std::ostringstream cout;
        size_t ai = 0;
        for (size_t i = 0; i < fmt.size(); ++i) {
            char c = fmt[i];
            if (c != '%') { cout << c; continue; }
            size_t start = i;
            if (i + 1 >= fmt.size()) { cout << '%'; break; }
            c = fmt[++i];
            if (c == '%') { cout << '%'; continue; }
            bool zero = false, left = false;
            int minW = 0, prec = -1;
            if (c == '-' && i + 1 < fmt.size()) { left = true; c = fmt[++i]; }   // %-8d: pad on the right
            if (c == '0') { zero = true; if (i + 1 < fmt.size()) c = fmt[++i]; }
            while (isdigit((unsigned char)c) && i + 1 < fmt.size()) { minW = minW * 10 + (c - '0'); c = fmt[++i]; }
            if (c == '.' && i + 1 < fmt.size()) {
                prec = 0;
                c = fmt[++i];
                while (isdigit((unsigned char)c) && i + 1 < fmt.size()) { prec = prec * 10 + (c - '0'); c = fmt[++i]; }
            }
            if (c == 'Y') {   // internal: a format string known only at run time ($sformat, 21.3.3)
                if (ai >= args.size()) continue;
                string f = v_str(eval(args[ai++], rd));
                cout << sformat(f, vector<E>(args.begin() + (long)ai, args.end()), rd);
                ai = args.size();
                continue;
            }
            if (c == 'R') {   // internal: a real argument with no specifier
                if (ai >= args.size()) continue;
                Val v = eval(args[ai++], rd);
                cout << fmtReal('R', v_real(v), 0, -1, false);
                continue;
            }
            if (c == 'Q' && i + 1 < fmt.size()) {   // internal: %p of a container (21.2.1.6)
                char style = fmt[++i];
                if (ai >= args.size()) continue;
                const E& h = args[ai++];
                E slot, sub;   // %QF: each element set into slot, printed by sub
                if (style == 'F') {
                    if (ai + 2 > args.size()) continue;
                    slot = args[ai++];
                    sub = args[ai++];
                }
                auto one = [&](Val v, char st) -> string {
                    if (st == 'F') {   // the element in place of the slot
                        std::function<E(const E&)> put = [&](const E& e) -> E {
                            if (!e) return e;
                            if (e->op == Op::Ref && !e->at && e->sig == slot->sig) {
                                Val k = v;
                                k.sgn = e->sgn;
                                return konst(k);
                            }
                            bool ch = false;
                            std::vector<E> kids;
                            for (auto& kd : e->kids) { kids.push_back(put(kd)); ch |= kids.back() != kd; }
                            if (!ch) return e;
                            auto c = std::make_shared<Expr>(*e);
                            c->kids = std::move(kids);
                            return c;
                        };
                        return v_str(eval(put(sub), rd));
                    }
                    if (st == 's') { v.str = true; return "\"" + v_str(v) + "\""; }
                    if (st == 'R') return fmtReal('R', v_real(v), 0, -1, false);
                    return fmtVal('d', v, 0, true);
                };
                // A container of containers prints each element container nested.
                std::function<void(const DynObj&)> show = [&](const DynObj& o) {
                    auto el = [&](const Val& v) {
                        if (!o.elem) { cout << one(v, style); return; }
                        if (v.x || !v.v) { cout << "'{}"; return; }
                        show(dynStore()[(int)v.v]);
                    };
                    cout << "'{";
                    if (o.kind == 2) {
                        bool first = true;
                        for (const auto& [k, v] : o.map) {
                            if (!first) cout << ", ";
                            first = false;
                            cout << one(o.keyVal(k), o.strKey ? 's' : 'd') << ':';
                            el(v);
                        }
                    } else {
                        for (size_t k = 0; k < o.vec.size(); k++) { if (k) cout << ", "; el(o.vec[k]); }
                    }
                    cout << '}';
                };
                if (h->op == Op::DynById) {   // a container member of a struct (7.2), by its id
                    Val id = eval(h->kids[0], rd);
                    if (id.x || !id.v) cout << "'{}";
                    else show(dynStore()[(int)id.v]);
                    continue;
                }
                show(dynStore()[R(h->sig)]);   // R: a property through a handle, or an automatic container
                continue;
            }
            if ((c == 't' || c == 'T') && ai < args.size()) {   // %t (20.4.3): ticks, printed per $timeformat
                Val v = eval(args[ai++], rd);
                string out = fmtTime(v, (zero || minW > 0) ? minW : -1);
                if (left && (int)out.size() < minW) out += string(minW - out.size(), ' ');
                cout << out;
                continue;
            }
            char lc = (char)tolower((unsigned char)c);
            if (lc == 'm') { cout << "top"; continue; }
            if (lc == 'v' && ai < args.size()) {   // %v (21.2.1.4): strength of a scalar net
                cout << strengthText(args[ai++], rd);
                continue;
            }
            if ((lc == 'u' || lc == 'z') && ai < args.size()) {   // %u / %z: binary, 32-bit words, LSB word first (21.2.1.1)
                Val v = eval(args[ai++], rd);
                int words = std::max(1, (v.w + 31) / 32);
                auto put = [&](uint32_t u) { for (int b = 0; b < 4; b++) cout << (char)((u >> (8 * b)) & 0xff); };
                for (int wd = 0; wd < words; wd++) {
                    uint32_t a = 0, bv = 0;
                    for (int b = 0; b < 32 && wd * 32 + b < v.w; b++) {
                        int t = bitAt(v, wd * 32 + b);   // 0, 1, 2 = x, 3 = z
                        if (lc == 'u') { if (t == 1) a |= 1u << b; continue; }   // x and z write 0
                        if (t == 1 || t == 2) a |= 1u << b;
                        if (t >= 2) bv |= 1u << b;
                    }
                    put(a);
                    if (lc == 'z') put(bv);
                }
                continue;
            }
            bool known = string_view("bohxdcstfeg").find(lc) != string_view::npos;
            if (!known || ai >= args.size()) { cout << fmt.substr(start, i - start + 1); continue; }
            Val v = eval(args[ai++], rd);
            string out = (lc == 'f' || lc == 'e' || lc == 'g') ? fmtReal(lc, v_real(v), left ? 0 : minW, prec, zero)
                                                               : fmtVal(lc, v, left ? 1 : minW, zero);
            if (c == 'E' || c == 'G') for (char& ch : out) ch = (char)toupper((unsigned char)ch);   // %E %G: as C's (21.2.1.3)
            if (left && (int)out.size() < minW) out += string(minW - out.size(), ' ');
            cout << out;
        }
        return cout.str();
    }
    void printSys(const string& fmt, const vector<E>& args, bool newline = true);   // kernel object (MSIM_KDEF below)
    void strobe(const string& fmt, const vector<E>& args) { postq.push_back({false, fmt, args}); }
    void queueMon() {
        if (!mon.on || mon.off || mon.queued) return;
        postq.push_back({true, mon.fmt, mon.args});
        mon.queued = true;
    }
    // A new $monitor cancels the previous one. The call itself schedules a
    // print, like $strobe; a later change in this slot does not schedule another.
    void armMon(const string& fmt, const vector<E>& args) {
        if (fmt == kMonitorOff || fmt == kMonitorOn) {   // 21.2.3
            mon.off = fmt == kMonitorOff;
            if (mon.off) {
                if (mon.queued)
                    for (auto it = postq.begin(); it != postq.end(); ++it)
                        if (it->mon) { postq.erase(it); break; }
                mon.queued = false;
            } else {
                queueMon();   // $monitoron prints the monitored values at once
            }
            return;
        }
        if (mon.queued) {
            for (auto it = postq.begin(); it != postq.end(); ++it)
                if (it->mon) { postq.erase(it); break; }
            mon.queued = false;
        }
        mon.on = true;
        observed = true;
        mon.fmt = fmt;
        mon.args = args;
        mon.watch.clear();
        for (const auto& a : args) collectRefs(a, mon.watch);
        queueMon();
    }
    static void closeHook(uint32_t fd);
    void strobeF(uint32_t fd, const string& fmt, const vector<E>& args) {
        Post p{false, fmt, args, true, fd};
        postq.push_back(std::move(p));
    }
    void queueFMon(size_t k) {
        FMon& m = fmons[k];
        if (!m.on || m.queued) return;
        Post p{false, m.fmt, m.args, true, m.fd, (int)k};
        postq.push_back(std::move(p));
        m.queued = true;
    }
    void armFMon(uint32_t fd, const string& fmt, const vector<E>& args) {
        FMon m;
        m.fd = fd;
        m.fmt = fmt;
        m.args = args;
        for (const auto& a : args) collectRefs(a, m.watch);
        fmons.push_back(std::move(m));
        observed = true;
        queueFMon(fmons.size() - 1);
    }
    // $fclose: the closed descriptor's pending $fstrobe / $fmonitor lines and
    // its $fmonitors end. Closing channels of a multichannel descriptor drops
    // them from it.
    void fileClosed(uint32_t fd) {
        auto left = [&](uint32_t d) -> uint32_t {
            if ((fd & 0x80000000u) || (d & 0x80000000u)) return d == fd ? 0 : d;
            return d & ~(fd & ~1u);   // channel 0 (stdout) is never closed
        };
        for (auto& m : fmons) if (m.on && !(m.fd = left(m.fd))) m.on = false;
        for (auto it = postq.begin(); it != postq.end();) {
            if (it->file && !(it->fd = left(it->fd))) {
                if (it->fmon >= 0) fmons[(size_t)it->fmon].queued = false;
                it = postq.erase(it);
            } else ++it;
        }
    }
    void noteChange(int s) {
        if (__builtin_expect(!fmons.empty(), 0))
            for (size_t k = 0; k < fmons.size(); k++)
                if (fmons[k].on && !fmons[k].queued)
                    for (int w : fmons[k].watch) if (w == s) { queueFMon(k); break; }
        if (!mon.on || mon.queued) return;
        for (int w : mon.watch) if (w == s) { queueMon(); return; }
    }
    void drainPost() {
        while (!postq.empty()) {
            Post p = move(postq.front());
            postq.pop_front();
            if (p.mon) mon.queued = false;
            if (p.file) {
                if (p.fmon >= 0) fmons[(size_t)p.fmon].queued = false;
                fileWrite(p.fd, sformat(p.fmt, p.args, [&](int s) { return get(s); }) + "\n");
                continue;
            }
            printSys(p.fmt, p.args);
        }
    }

    // A value's w bits as '0' / '1' / 'x' / 'z' characters, MSB first.
    static void putBits(char* p, const Val& val, int w) {
        if (w <= 64) {
            uint64_t v = val.v, x = val.x, z = val.z;
            if (!x && std::endian::native == std::endian::little) {
                // Known bits: eight characters per table lookup.
                int i = w;
                for (int r = i % 8; r > 0; r--) *p++ = char('0' + (v >> --i & 1));
                for (; i > 0; i -= 8, p += 8) memcpy(p, &kBitChars[(v >> (i - 8)) & 0xFF], 8);
            } else
                for (int i = w - 1; i >= 0; i--)
                    *p++ = (x >> i & 1) ? ((z >> i & 1) ? 'z' : 'x') : char('0' + (v >> i & 1));
            return;
        }
        for (int i = w - 1; i >= 0; i--) {
            int t = bitAt(val, i);
            *p++ = t == 3 ? 'z' : t == 2 ? 'x' : char('0' + t);
        }
    }
    // Byte b as eight ASCII digits, MSB first, in memory order.
    static constexpr std::array<uint64_t, 256> kBitChars = [] {
        std::array<uint64_t, 256> t{};
        for (int b = 0; b < 256; b++)
            for (int k = 0; k < 8; k++) t[b] |= uint64_t('0' + (b >> (7 - k) & 1)) << (8 * k);
        return t;
    }();
    // One value line, no timestamp. Shared so $dumpvars and later changes match.
    void writeVal(int s);   // kernel object (MSIM_KDEF below)
    void writeVal(int s, const Val& val) {
        if (__builtin_expect(!waveAlias.empty(), 0) && (size_t)s < waveAlias.size() && waveAlias[(size_t)s]) return;
        const int w = sigs[s].w;
#ifdef MINISIM_FST
        if (fst) {
            // FST takes one '0' / '1' / 'x' / 'z' character per bit, MSB first.
            fstBuf.resize((size_t)w);
            putBits(fstBuf.data(), val, w);
            fstWriterEmitValueChange((fstWriterContext*)fst, fstH[s], fstBuf.data());
            // Hand a block to the writer thread every few MB, so it compresses
            // while the simulation goes on. libfst's own block is 128 MB, so a
            // run wrote one or two blocks and then flushed the rest at close.
            fstPending += (size_t)w + 8;
            if (fstPending >= (16u << 20)) { fstWriterFlushContext((fstWriterContext*)fst); fstPending = 0; }
            return;
        }
#endif
        // Signals made after header() (frames, objects) get their id here.
        if ((size_t)s >= vcdIds.size()) {
            size_t from = vcdIds.size();
            vcdIds.resize(sigs.size());
            for (size_t i = from; i < vcdIds.size(); i++) vcdIds[i] = vcdId(i);
        }
        const string& id = vcdIds[s];
        if ((size_t)s < vcdReal.size() && vcdReal[(size_t)s]) {   // r<value> <id> (21.7.2.1)
            double d;
            std::memcpy(&d, &val.v, 8);
            char b[40];
            int n = (val.x & ~0ull) ? std::snprintf(b, sizeof b, "r0 ") : std::snprintf(b, sizeof b, "r%.16g ", d);
            vbuf.append(b, (size_t)n);
        } else if (w == 1) {
            vbuf += (val.x & 1) ? ((val.z & 1) ? 'z' : 'x') : char('0' + (val.v & 1));
        } else {
            size_t at = vbuf.size();
            vbuf.resize(at + 1 + (size_t)w);
            char* p = vbuf.data() + at;
            *p++ = 'b';
            putBits(p, val, w);
            vbuf += ' ';
        }
        vbuf += id;
        vbuf += '\n';
        if (vbuf.size() >= (1u << 16)) flushVcd();
    }
    std::vector<char> vcdReal;   // VCD signals declared as $var real
    // VCD identifier: base-94 over the printable characters '!'..'~'.
    static string vcdId(size_t i) {
        string id;
        do { id += char('!' + i % 94); i /= 94; } while (i);
        return id;
    }
    // msim -compile drops a copy a = b and reads b (msim.cpp substituteWires):
    // a waveform still shows a, with b's value. mirrors[b] lists such a.
    vector<vector<int>> mirrors;
    // A mirror and its source always hold the same value, so the waveform
    // declares them as one: the first of each group header() declares owns
    // the FST handle (VCD identifier), the rest are aliases of it
    // (waveAlias[s] set) and are never written. Each change is written once.
    vector<char> waveAlias;
    void addMirror(int a, int b) {
        if ((size_t)b >= mirrors.size()) mirrors.resize((size_t)b + 1);
        mirrors[(size_t)b].push_back(a);
    }
    void syncMirrors() {
        for (size_t b = 0; b < mirrors.size(); b++)
            for (int a : mirrors[b]) sigs[(size_t)a].val = sigs[b].val;
    }
    void dump(int s) { dump(s, sigs[s].val); }
    void dump(int s, const Val& v) {
        if (__builtin_expect(!mirrors.empty(), 0) && (size_t)s < mirrors.size())
            for (int a : mirrors[(size_t)s]) {
                Val& av = sigs[(size_t)a].val;
                if (v.hi.empty() && av.hi.empty()) { av.v = v.v; av.x = v.x; av.z = v.z; av.real = v.real; av.str = v.str; }
                else av = v;
                // An alias in the waveform (waveAlias) is written by its owner; a mirror
                // with mirrors of its own still passes the value on.
                if ((size_t)a < waveAlias.size() && waveAlias[(size_t)a] && ((size_t)a >= mirrors.size() || mirrors[(size_t)a].empty()))
                    continue;
                dump(a, v);
            }
        if (sigs[s].hide) return;
        if (__builtin_expect(!waveAlias.empty(), 0) && (size_t)s < waveAlias.size() && waveAlias[(size_t)s]) return;
#ifdef MINISIM_FST
        if (fst) {
            if (dumpOff || !dumped((size_t)s)) return;
            if (lastDump != now) { fstWriterEmitTimeChange((fstWriterContext*)fst, now); lastDump = now; }
            writeVal(s, v);
            return;
        }
#endif
        if (!vcd.is_open() || !vcd) return;
        if (dumpOff || dumpStopped || !dumped((size_t)s)) return;
        stamp();
        writeVal(s, v);
        if (dumpLimit && (uint64_t)vcd.tellp() + vbuf.size() >= dumpLimit) {
            vbuf += "$comment Note: $dumplimit reached; dumping stops $end\n";
            dumpStopped = true;
        }
    }
    void stamp() {
#ifdef MINISIM_FST
        if (fst) { if (lastDump != now) { fstWriterEmitTimeChange((fstWriterContext*)fst, now); lastDump = now; } return; }
#endif
        if (lastDump != now) {
            char t[24];
            auto r = std::to_chars(t, t + sizeof t, now);
            vbuf += '#';
            vbuf.append(t, r.ptr);
            vbuf += '\n';
            lastDump = now;
        }
    }
    // Every dumped signal, as X ($dumpoff) or its value ($dumpon, $dumpall).
    void dumpBlock(const char* kw, bool asX) {
        syncMirrors();
        stamp();
        if (!fst) { vbuf += kw; vbuf += '\n'; }
        for (size_t i = 0; i < sigs.size(); i++) {
            if (!dumped(i)) continue;
            if (asX) writeVal((int)i, allx(sigs[i].w));
            else writeVal((int)i);
        }
        if (!fst) vbuf += "$end\n";
    }
    // Selects signals for $dumpvars: sel holds name prefixes of scopes
    // (levels deep, 0 = all below) and exact names of variables.
    void dumpSelect(int64_t levels, const vector<pair<string, bool>>& sel) {
        if (dumpSel.size() != sigs.size()) dumpSel.assign(sigs.size(), 0);
        vector<pair<string, bool>> all;
        if (sel.empty()) all.push_back({"", false});
        const auto& use = sel.empty() ? all : sel;
        if (levels < 0) levels = 0;
        for (size_t i = 0; i < sigs.size(); i++) {
            const string& n = sigs[i].name;
            for (const auto& [p, var] : use) {
                if (n.compare(0, p.size(), p) != 0) continue;
                if (var) {
                    if (n.size() == p.size() || n[p.size()] == '[') { dumpSel[i] = 1; break; }
                    continue;
                }
                if (p.find("::") == string::npos && n.find("::") != string::npos && !sel.empty()) continue;
                int depth = 0, br = 0;
                for (size_t k = p.size(); k < n.size(); k++) {
                    if (n[k] == '[') br++;
                    else if (n[k] == ']') br--;
                    else if (n[k] == '.' && !br) depth++;
                }
                if (levels == 0 || depth < levels) { dumpSel[i] = 1; break; }
            }
        }
    }
    void dumpTask(int cmd, const string& str, int64_t num, const vector<pair<string, bool>>& sel) {
        switch (cmd) {
            case DC_FILE:
                if (dumpCli || waving() || dumpPend) return;
                if (!str.empty()) { dumpFile = str; dumpNamed = true; }
                return;
            case DC_VFILE: {   // $fsdbDumpfile, $vcdplusfile, $shm_open (vendor_tasks.hpp)
                if (dumpCli || waving() || dumpPend) return;
                string f = str;
                bool dflt = !f.empty() && f[0] == '?';
                if (dflt) { if (dumpNamed) return; f = f.substr(1); }
                if (f.empty()) return;
                size_t dot = f.rfind('.'), slash = f.rfind('/');
                if (dot != string::npos && (slash == string::npos || dot > slash)) f.resize(dot);
#ifdef MINISIM_FST
                f += ".fst";
#else
                f += ".vcd";
#endif
                if (!vendorNoted) {
                    cerr << "msim: " << str.substr(dflt ? 1 : 0) << ": FSDB, VPD and SHM are the vendors' own formats; writing " << f
                         << " (open it with mdebug, GTKWave or Surfer)\n";
                    vendorNoted = true;
                }
                dumpFile = f;
                dumpNamed = !dflt;
                return;
            }
            case DC_ARRAYS:   // $fsdbDumpMDA, "+mda": memory elements too, as msim -vcd-arrays
                if (!dumpArrays && !waving()) dumpArrays = 1024;
                return;
            case DC_VVARS:   // $fsdbDumpvars, $vcdpluson, $shm_probe: once dumping, a resume (or more scopes, not kept)
                if (dumpCli) return;
                if (waving()) {
                    if (sel.empty()) { dumpTask(DC_ON, str, num, sel); return; }
                    if (!vendorLate) cerr << "msim: scopes added after the waveform has started are not dumped (the FST holds what the first call chose)\n";
                    vendorLate = true;
                    return;
                }
                [[fallthrough]];
            case DC_VARS:
                if (dumpCli) return;
                if (waving()) { cerr << "msim: $dumpvars after the dump has started is ignored (21.7.1.2)\n"; return; }
                dumpPend = true;
                rare = true;   // slotTail() opens the file at the end of this slot
                if (sel.empty() && num < 0) { dumpSel.assign(sigs.size(), 1); return; }
                dumpSelect(num, sel);
                return;
            case DC_OFF:
                if (dumpOff) return;
                dumpOff = true;
                if (!waving() || dumpStopped) return;
#ifdef MINISIM_FST
                if (fst) { stamp(); fstWriterEmitDumpActive((fstWriterContext*)fst, 0); return; }
#endif
                dumpBlock("$dumpoff", true);
                return;
            case DC_ON:
                if (!dumpOff) return;
                dumpOff = false;
                if (!waving() || dumpStopped) return;
#ifdef MINISIM_FST
                if (fst) { stamp(); fstWriterEmitDumpActive((fstWriterContext*)fst, 1); }
#endif
                dumpBlock("$dumpon", false);
                return;
            case DC_ALL:
                if (waving() && !dumpOff && !dumpStopped) dumpBlock("$dumpall", false);
                return;
            case DC_FLUSH:
#ifdef MINISIM_FST
                if (fst) { fstWriterFlushContext((fstWriterContext*)fst); return; }
#endif
                if (vcd.is_open()) { flushVcd(); vcd.flush(); }
                return;
            case DC_LIMIT:
                dumpLimit = num > 0 ? (uint64_t)num : 0;
                return;
        }
    }
    // Extended VCD (21.7.3): one file per $dumpports call, holding the ports
    // of the modules it names. Values are compared at the end of each time
    // slot, so a run without $dumpports pays nothing.
    struct EvcdPort { int sig; char dir; string id; string inst; };
    // The instance each continuous driver of a signal belongs to ("" the
    // top), filled when the design calls $dumpports.
    std::unordered_map<int, vector<string>> drvScope;
    struct Evcd {
        string path;
        std::ofstream f;
        vector<EvcdPort> ports;
        vector<string> last;
        bool started = false, off = false, stopped = false;
        uint64_t limit = 0, lastT = ~0ULL;
    };
    std::deque<Evcd> evcds;
    // One bit of a port (21.7.4.3.1): which side drives it, with what. The
    // drivers inside the port's module are the DUT (output) side, the rest
    // the test fixture (input) side. A port with no continuous drivers (a
    // variable) shows its value as its direction says.
    struct Side { int n = 0; int s0 = 0, s1 = 0; };   // active drivers, strongest 0 and 1
    static char sideVal(const Side& d) {
        if (!d.n) return 'z';
        return d.s0 > d.s1 ? '0' : d.s1 > d.s0 ? '1' : 'x';
    }
    static int sideStr(const Side& d, char v) { return v == '0' ? d.s0 : v == '1' ? d.s1 : std::max(d.s0, d.s1); }
    string evcdValue(const EvcdPort& p, bool asX) {
        const auto& g = sigs[p.sig];
        const int w = g.w;
        string bits((size_t)w, 'x');
        if (!asX) putBits(bits.data(), g.val, w);
        const vector<string>* sc = nullptr;
        if (!asX && !g.drv.empty())
            if (auto it = drvScope.find(p.sig); it != drvScope.end()) sc = &it->second;
        vector<string> dbits;
        vector<char> inside;
        if (sc) {
            for (size_t d = 0; d < g.drv.size(); d++) {
                string b((size_t)w, 'z');
                putBits(b.data(), g.drv[d].v, w);
                dbits.push_back(std::move(b));
                const string& o = d < sc->size() ? (*sc)[d] : string();
                inside.push_back(p.inst.empty() || o == p.inst || (o.size() > p.inst.size() && o.compare(0, p.inst.size(), p.inst) == 0 &&
                                                                   o[p.inst.size()] == '.'));
            }
        }
        string v = "p", s0, s1;
        for (int k = 0; k < w; k++) {
            char c = bits[(size_t)k];
            if (!sc) {   // no drivers to look at: the value, as the direction says
                int x = c == '0' ? 0 : c == '1' ? 1 : c == 'z' ? 3 : 2;
                v += (p.dir == 'i' ? "DUNZ" : p.dir == 'o' ? "LHXT" : "01?F")[x];
                s0 += x == 0 || x == 2 ? '6' : '0';
                s1 += x == 1 || x == 2 ? '6' : '0';
                continue;
            }
            Side in, out;
            for (size_t d = 0; d < dbits.size(); d++) {
                char b = dbits[d][(size_t)k];
                int a0 = b == '0' || b == 'x' ? g.drv[d].s0 : 0, a1 = b == '1' || b == 'x' ? g.drv[d].s1 : 0;
                if (!a0 && !a1) continue;
                Side& sd = inside[d] ? out : in;
                sd.n++;
                sd.s0 = std::max(sd.s0, a0);
                sd.s1 = std::max(sd.s1, a1);
            }
            char st;
            int str0 = 0, str1 = 0;
            auto strengthOf = [&](char val, int s) {
                if (val == '0') str0 = s;
                else if (val == '1') str1 = s;
                else if (val == 'x') str0 = str1 = s;
            };
            char iv = sideVal(in), ov = sideVal(out);
            if (p.dir != 'b' || !in.n || !out.n) {
                // One side drives (or the direction fixes the side): its value,
                // d/u or l/h when two or more drivers are active.
                bool dut = p.dir == 'o' || (p.dir == 'b' && out.n && !in.n);
                bool fixture = p.dir == 'i' || (p.dir == 'b' && in.n && !out.n);
                Side all = in;
                all.n += out.n;
                all.s0 = std::max(in.s0, out.s0);
                all.s1 = std::max(in.s1, out.s1);
                char val = all.n ? (c == 'z' ? sideVal(all) : c) : 'z';
                int x = val == '0' ? 0 : val == '1' ? 1 : val == 'z' ? 3 : 2;
                bool many = all.n >= 2 && x < 2;
                if (fixture) st = many ? "du"[x] : "DUNZ"[x];
                else if (dut) st = many ? "lh"[x] : "LHXT"[x];
                else {   // an inout nobody drives now: F if a side has no driver at all, f if both are three-stated
                    bool inDrv = false, outDrv = false;
                    for (char d : inside) (d ? outDrv : inDrv) = true;
                    st = x == 3 ? (inDrv && outDrv ? 'f' : 'F') : "01?F"[x];
                }
                strengthOf(val, sideStr(all, val));
            } else if (iv == ov && iv != 'x') {   // both drive the same value (21.7.4.3.2)
                bool sIn = sideStr(in, iv) >= STR_PULL, sOut = sideStr(out, ov) >= STR_PULL;
                if (sIn == sOut) { st = iv; strengthOf(iv, std::max(sideStr(in, iv), sideStr(out, ov))); }
                else if (sIn) { st = iv == '0' ? 'd' : 'u'; strengthOf(iv, sideStr(in, iv)); }
                else { st = iv == '0' ? 'l' : 'h'; strengthOf(iv, sideStr(out, ov)); }
            } else {   // a conflict
                st = iv == '0' ? (ov == '1' ? 'A' : 'a')
                   : iv == '1' ? (ov == '0' ? 'B' : 'b')
                   : ov == '0' ? 'C' : ov == '1' ? 'c' : '?';
                strengthOf('x', std::max(std::max(in.s0, in.s1), std::max(out.s0, out.s1)));
            }
            v += st;
            s0 += (char)('0' + str0);
            s1 += (char)('0' + str1);
        }
        return v + " " + s0 + " " + s1 + " " + p.id + "\n";
    }
    void evcdStamp(Evcd& e) {
        if (e.lastT != now) { e.f << '#' << now << '\n'; e.lastT = now; }
    }
    void evcdBlock(Evcd& e, const char* kw, bool asX) {
        evcdStamp(e);
        e.f << kw << '\n';
        for (size_t k = 0; k < e.ports.size(); k++) {
            string v = evcdValue(e.ports[k], asX);
            e.f << v;
            if (!asX) e.last[k] = v;
        }
        e.f << "$end\n";
    }
    // The end of a time slot: each object view takes the value it shows now.
    void viewTail() {
        if (!waving()) return;
        for (const ObjView& o : objViews) {
            const Val* src = nullptr;
            size_t at = (size_t)o.handle;
            for (size_t k = 0; k < o.offs.size(); k++) {
                const Val& h = sigs[at].val;
                if (h.x || h.v == 0 || h.v >= sigs.size()) break;   // null (or not yet set)
                at = (size_t)h.v + (size_t)o.offs[k];
                if (at >= sigs.size()) break;
                if (k + 1 == o.offs.size()) src = &sigs[at].val;
            }
            Val nv = src ? *src : allx(sigs[o.sig].w);
            if (sameBits(nv, sigs[o.sig].val)) continue;
            sigs[o.sig].val = nv;
            dump(o.sig);
        }
        for (const StatView& v : statViews) {
            Val nv = make(v.get(), 0, sigs[v.sig].w);
            if (sameBits(nv, sigs[v.sig].val)) continue;
            sigs[v.sig].val = nv;
            dump(v.sig);
        }
    }
    // The end of a time slot: the first values, then the ports that changed.
    void evcdTail() {
        for (Evcd& e : evcds) {
            if (!e.f.is_open() || e.stopped) continue;
            if (!e.started) {
                e.started = true;
                evcdBlock(e, "$dumpports", false);
                if (e.off) evcdBlock(e, "$dumpportsoff", true);
                continue;
            }
            if (e.off) continue;
            for (size_t k = 0; k < e.ports.size(); k++) {
                string v = evcdValue(e.ports[k], false);
                if (v == e.last[k]) continue;
                evcdStamp(e);
                e.f << v;
                e.last[k] = std::move(v);
            }
            if (e.limit && (uint64_t)e.f.tellp() >= e.limit) {
                e.f << "$comment Note: $dumpportslimit reached; dumping stops $end\n";
                e.stopped = true;
            }
        }
    }
    void evcdClose() {
        if (evcds.empty()) return;
        evcdTail();
        for (Evcd& e : evcds)
            if (e.f.is_open()) { e.f << "$vcdclose #" << now << " $end\n"; e.f.close(); }
        evcds.clear();
    }
    void dumpPorts(int cmd, const string& file, int64_t num, const vector<pair<string, bool>>& sel) {
        if (cmd == DC_PORTS) {
            string path = file.empty() ? "dumpports.vcd" : file;
            for (Evcd& e : evcds)
                if (e.path == path) { cerr << "msim: $dumpports: " << path << " is already being written; the call is ignored (21.7.3.1)\n"; return; }
            evcds.emplace_back();
            Evcd& e = evcds.back();
            e.path = path;
            e.f.open(path);
            if (!e.f) { cerr << "msim: $dumpports: cannot write " << path << "\n"; evcds.pop_back(); return; }
            std::unordered_map<string, int> byName;
            for (size_t i = 0; i < sigs.size(); i++) byName.emplace(sigs[i].name, (int)i);
            string top = vcdTop.empty() ? string("top") : vcdTop;
            std::ostringstream defs;
            string scope, scopes;
            for (const auto& [enc, vec] : sel) {
                vector<string> fld;
                size_t b = 0, t;
                while ((t = enc.find('\t', b)) != string::npos) { fld.push_back(enc.substr(b, t - b)); b = t + 1; }
                fld.push_back(enc.substr(b));
                if (fld.size() != 6) continue;
                if (fld[5].size() > 1 && fld[5][0] == '#') {   // the signal id itself
                    int id = std::atoi(fld[5].c_str() + 1);
                    if (id >= 0 && (size_t)id < sigs.size()) byName[fld[5]] = id;
                }
                auto it = byName.find(fld[5]);
                if (it == byName.end()) { cerr << "msim: $dumpports: port " << fld[1] << "." << fld[2] << " has no signal and is left out\n"; continue; }
                if (fld[1] != scope) {
                    if (!scope.empty()) defs << "$upscope $end\n";
                    scope = fld[1];
                    scopes += (scopes.empty() ? "" : ", ") + scope;
                    defs << "$scope module " << scope << " $end\n";
                }
                EvcdPort p{it->second, fld[0][0], "<" + std::to_string(e.ports.size()), ""};
                // The instance as signals name it: the path without the top module.
                if (size_t d = fld[1].find('.'); d != string::npos) p.inst = fld[1].substr(d + 1);
                defs << "$var port " << (vec ? "[" + fld[3] + ":" + fld[4] + "]" : string("1")) << " " << p.id << " " << fld[2] << " $end\n";
                e.ports.push_back(p);
            }
            if (!scope.empty()) defs << "$upscope $end\n";
            e.last.assign(e.ports.size(), string());
            e.f << "$version msim $dumpports(" << scopes << ", \"" << path << "\") $end\n"
                << "$timescale " << timescale << " $end\n" << defs.str() << "$enddefinitions $end\n";
            rare = true;   // slotTail() writes the first values at the end of this slot
            return;
        }
        for (Evcd& e : evcds) {
            if (!file.empty() && e.path != file) continue;   // an unknown name: ignored (21.7.3.7)
            switch (cmd) {
                case DC_POFF:
                    if (e.off) break;
                    e.off = true;
                    if (e.started && !e.stopped) evcdBlock(e, "$dumpportsoff", true);
                    break;
                case DC_PON:
                    if (!e.off) break;
                    e.off = false;
                    if (e.started && !e.stopped) evcdBlock(e, "$dumpportson", false);
                    break;
                case DC_PALL:
                    if (e.started && !e.off && !e.stopped) evcdBlock(e, "$dumpportsall", false);
                    break;
                case DC_PFLUSH: e.f.flush(); break;
                case DC_PLIMIT: e.limit = num > 0 ? (uint64_t)num : 0; break;
            }
        }
    }
    // $dumpvars without -vcd: the header and the values at the end of the slot.
    void startDump() {
        dumpPend = false;
        vcdPath = dumpFile;
        header();
        if (!waving()) return;
        if (!fst) { lastDump = now - 1; stamp(); }
        dumpvars();
        if (dumpOff) {
#ifdef MINISIM_FST
            if (fst) { fstWriterEmitDumpActive((fstWriterContext*)fst, 0); return; }
#endif
            dumpBlock("$dumpoff", true);
        }
    }
    // set() only writes a line when a value changes, so a signal still holding
    // its starting value (cnt stays X until the first clock) never appears.
    // Checkpoint every signal at time 0, before the first event. lastDump is
    // left alone so the change records that follow stay byte-for-byte the same.
    void dumpvars() {
#ifdef MINISIM_FST
        if (fst) {
            // FST has no $dumpvars block: the time-0 values are ordinary changes.
            fstWriterEmitTimeChange((fstWriterContext*)fst, now);
            for (size_t i = 0; i < sigs.size(); i++) if (dumped(i)) writeVal((int)i);
            lastDump = now;
            return;
        }
#endif
        if (!vcd.is_open() || !vcd) return;
        vbuf += "$dumpvars\n";
        for (size_t i = 0; i < sigs.size(); i++) if (dumped(i)) writeVal((int)i);
        vbuf += "$end\n";
    }

    // force / assign (10.6). A held signal ignores every other write; its
    // value follows the force expression (or, if there is no force, the
    // procedural continuous assignment), re-evaluated when one of the
    // expression's signals changes. release lets drivers resolve the net
    // again; a variable keeps its value until it is next written.
    // force v[3:0] = e holds those bits only (SF_PART): other writes still
    // change the other bits.
    // SF_PATHV: a variable that is a path output with no port connection of
    // its own (an interface terminal, 25.6): its writes arrive after the path delay.
    enum : uint8_t { SF_HELD = 1, SF_LISTEN = 2, SF_PART = 4, SF_VPI = 8, SF_PATHV = 16 };   // SF_VPI: a VPI value-change callback watches it
    // fpre / apre: a program that runs before fe / ae is read, when the
    // expression calls a function (force b = f(a)): it leaves the result in
    // the signal the expression reads, and its reads are listened to.
    struct PartHold { int hi, lo; E fe, ae; const Prog *fpre = nullptr, *apre = nullptr; };
    struct Hold { E fe, ae; vector<PartHold> parts; const Prog *fpre = nullptr, *apre = nullptr; };
    unordered_map<int, Hold> holds;
    unordered_map<int, vector<int>> holdListeners;   // signal -> held signals whose expression reads it
    void (*holdPreRun)(const Prog*) = nullptr;   // runs a pre program to its end (exec.inc)
    void listenTo(int s, const E& e, const Prog* pre = nullptr) {
        vector<int> refs;
        collectRefs(e, refs);
        if (pre) {   // not what pre writes itself, or it would wake its own hold
            std::unordered_set<int> wr;
            std::vector<const Prog*> seen;
            collectProgWrites(*pre, wr, seen);
            std::erase_if(refs, [&](int r) { return wr.count(r) > 0; });
            for (auto& [r, ed] : combReadSet(*pre))
                if (std::find(refs.begin(), refs.end(), r) == refs.end()) refs.push_back(r);
        }
        for (int r : refs) {
            auto& v = holdListeners[r];
            if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
            sigs[r].fl |= SF_LISTEN;
        }
    }
    // A write to a partly held signal keeps the held bits.
    Val keepHeld(int s, Val nv) {
        auto it = holds.find(s);
        if (it == holds.end()) return nv;
        for (auto& p : it->second.parts)
            if (p.fe || p.ae) nv = v_insert(nv, v_slice(sigs[s].val, p.hi, p.lo), p.hi, p.lo);
        return nv;
    }
    void applyHold(int s);   // kernel object (MSIM_KDEF below)
    // Recompute the flags of s from its holds.
    void holdFlags(int s, const Hold& h) {
        sigs[s].fl &= (uint8_t)~(SF_HELD | SF_PART);
        if (h.fe || h.ae) { sigs[s].fl |= SF_HELD; return; }
        for (auto& p : h.parts) if (p.fe || p.ae) { sigs[s].fl |= SF_PART; return; }
    }
    void holdOn(int s, const E& e, bool force, int hi = -1, int lo = 0, const Prog* pre = nullptr) {
        auto& h = holds[s];
        if (hi < 0) { (force ? h.fe : h.ae) = e; (force ? h.fpre : h.apre) = pre; }
        else {
            PartHold* ph = nullptr;
            for (auto& p : h.parts) if (p.hi == hi && p.lo == lo) ph = &p;
            if (!ph) { h.parts.push_back({hi, lo, nullptr, nullptr}); ph = &h.parts.back(); }
            (force ? ph->fe : ph->ae) = e;
            (force ? ph->fpre : ph->apre) = pre;
        }
        listenTo(s, e, pre);
        holdFlags(s, h);
        applyHold(s);
        if (vpiHoldCb) vpiHoldCb(s, force, true, hi, lo);
    }
    void holdOff(int s, bool force, int hi = -1, int lo = 0) {
        bool had = holds.count(s) > 0;
        holdOffAll(s, force, hi, lo);
        if (had && vpiHoldCb) vpiHoldCb(s, force, false, hi, lo);
    }
    void holdOffAll(int s, bool force, int hi, int lo) {
        auto it = holds.find(s);
        if (it == holds.end()) return;
        Hold& h = it->second;
        if (hi < 0) {
            (force ? h.fe : h.ae) = nullptr;
            // release of the whole signal also ends forces of its parts
            if (force) for (auto& p : h.parts) p.fe = nullptr;
        } else {
            for (auto& p : h.parts) if (p.hi == hi && p.lo == lo) (force ? p.fe : p.ae) = nullptr;
        }
        std::erase_if(h.parts, [](const PartHold& p) { return !p.fe && !p.ae; });
        holdFlags(s, h);
        if (h.fe || h.ae) { applyHold(s); return; }
        if (h.parts.empty()) holds.erase(it);
        else applyHold(s);
        auto& g = sigs[s];
        if (!tranOf.empty() && (size_t)s < tranOf.size() && !tranOf[(size_t)s].empty()) {   // a net joined by switches: its group resolves again (28.8)
            tranResolve(s);
            return;
        }
        if (!g.drv.empty()) {   // a net (or a continuously assigned variable): its drivers take over
            Val r = g.kind != NR_WIRE ? resolveNet(g.kind, g.drv.data(), g.drv.size(), g.w, g.val)
                                      : resolveDrives(g.drv.data(), g.drv.size(), g.w);
            set(s, r);
        } else if (g.net) {   // a net with no drivers: z again (10.6.2), or its pull / charge (6.6)
            Val r = g.kind != NR_WIRE ? resolveNet(g.kind, g.drv.data(), 0, g.w, g.val) : allz(g.w);
            set(s, r);
        }
    }
    void heldInputChanged(int s) {
        auto it = holdListeners.find(s);
        if (it == holdListeners.end()) return;
        vector<int> targets = it->second;
        for (int t : targets) applyHold(t);
    }

    // Toggle coverage (msim -cov): per signal, the bits seen rising 0->1 and
    // falling 1->0 (X and Z do not count), one 64-bit word per 64 bits.
    vector<vector<uint64_t>> togRise, togFall;
    // FSM coverage (msim -cov): for each watched state register, how often
    // it entered each value and made each change. A signal is written by one
    // thread at a time, so its two maps need no lock.
    vector<int> fsmSigs, fsmOf;   // watched signals; signal -> index in fsmSigs, or -1
    vector<std::map<uint64_t, uint64_t>> fsmSeen;
    vector<std::map<std::pair<uint64_t, uint64_t>, uint64_t>> fsmTrans;
    // A one-hot register (hot[i]) is followed from one one-hot value to the
    // next: it may be cleared and have a bit set in the same time step.
    vector<char> fsmHot, fsmHasLast;
    vector<uint64_t> fsmLast;
    void fsmWatch(const vector<int>& watch, const vector<char>& hot = {}) {
        fsmSigs = watch;
        fsmHot = hot;
        fsmHot.resize(watch.size(), 0);
        fsmHasLast.assign(watch.size(), 0);
        fsmLast.assign(watch.size(), 0);
        fsmOf.assign(sigs.size(), -1);
        for (size_t i = 0; i < watch.size(); i++) fsmOf[watch[i]] = (int)i;
        fsmSeen.assign(watch.size(), {});
        fsmTrans.assign(watch.size(), {});
    }
    void covFsm(int f, const Val& o, const Val& n) {
        if (fsmHot[f]) {
            auto hot = [](const Val& v) { return !(v.x | v.z) && v.v && !(v.v & (v.v - 1)); };
            if (!fsmHasLast[f] && hot(o)) { fsmHasLast[f] = 1; fsmLast[f] = o.v; fsmSeen[f][o.v] = 1; }
            if (!hot(n) || (fsmHasLast[f] && fsmLast[f] == n.v)) return;
            if (fsmHasLast[f]) fsmTrans[f][{fsmLast[f], n.v}]++;
            fsmSeen[f][n.v]++;
            fsmHasLast[f] = 1;
            fsmLast[f] = n.v;
            return;
        }
        if (n.x | n.z) return;
        if (!(o.x | o.z)) {
            fsmSeen[f].try_emplace(o.v, 1);   // the value it started with
            fsmTrans[f][{o.v, n.v}]++;
        }
        fsmSeen[f][n.v]++;
    }
    // A register that never changed is in the state it started in.
    void fsmFinish() {
        for (size_t f = 0; f < fsmSigs.size(); f++) {
            const Val& v = sigs[fsmSigs[f]].val;
            if (fsmSeen[f].empty() && !(v.x | v.z)) fsmSeen[f][v.v] = 1;
        }
    }
    void covToggle(int s, const Val& o, const Val& n) {
        if ((size_t)s < fsmOf.size() && fsmOf[s] >= 0 && !(g_covStop & 4)) covFsm(fsmOf[s], o, n);
        if (g_covStop & 2) return;
        if (togRise.size() <= (size_t)s) { togRise.resize(sigs.size()); togFall.resize(sigs.size()); }
        int w = sigs[s].w;
        auto& R = togRise[s];
        auto& F = togFall[s];
        if (R.empty()) { R.assign((size_t)(w + 63) / 64, 0); F.assign(R.size(), 0); }
        if (w <= 64) {
            uint64_t known = ~(o.x | n.x);
            R[0] |= ~o.v & n.v & known;
            F[0] |= o.v & ~n.v & known;
            return;
        }
        for (int i = 0; i < w; i++) {
            int a = bitAt(o, i), b = bitAt(n, i);
            if (a == 0 && b == 1) R[(size_t)i / 64] |= 1ULL << (i % 64);
            else if (a == 1 && b == 0) F[(size_t)i / 64] |= 1ULL << (i % 64);
        }
    }

    // VPI (36-38): hooks set by vpi.inc. vpiChange runs the value-change
    // callbacks of a signal; vpiRegion runs the callbacks of a point in the
    // time slot (VR_*) and says whether any ran. vpiAt counts the
    // cbAfterDelay callbacks due at each time, so that slot is not skipped.
    // vpiHoldCb reports a force / release (force) or procedural assign /
    // deassign of signal s (bits hi:lo, hi < 0 the whole signal).
    // vpiNbaPend: cbNBASynch callbacks wait for the NBA region of this slot.
    enum { VR_START, VR_RW, VR_RO, VR_NBA };
    void (*vpiChange)(int) = nullptr;
    bool (*vpiRegion)(int) = nullptr;
    void (*vpiHoldCb)(int s, bool force, bool on, int hi, int lo) = nullptr;
    SrcLoc holdSrc;   // the force / assign statement running holdOn (VPI drivers and loads, 37.16)
    bool vpiNbaPend = false;
    std::map<uint64_t, int> vpiAt;
    // Most writes store the value the signal already has (an event-driven
    // comb process re-evaluated because one input changed, an NBA of a
    // register that keeps its value): that test first, in a small function,
    // and the rest of set() only for a change.
    void set(int s, Val nv) {
        const Sig& g = sigs[s];
        if (__builtin_expect(g.w <= 64 && !(g.fl & (SF_HELD | SF_PART | SF_PATHV)) && nv.hi.empty() && g.val.hi.empty(), 1)) {
            const uint64_t m = g.w >= 64 ? ~0ULL : ((1ULL << g.w) - 1);
            const uint64_t x = nv.x & m, z = nv.z & m, v = nv.v & m & ~x;
            const Val& cur = g.val;
            if (__builtin_expect(!tlPart, 1)) {
                if (v == (cur.v & m & ~cur.x) && x == (cur.x & m) && z == (cur.z & m)) return;
                if (!nv.real && !nv.str) { commitNarrow(s, v, x, z); return; }
            }
        } else if (g.w > 64 && !(g.fl & (SF_HELD | SF_PART | SF_PATHV)) && tlPart == nullptr && sameAsMasked(nv, g.val, g.w))
            return;   // a wide write that changes nothing: no masked copy
        setChanged(s, std::move(nv));
    }
    // A constant part select write, v[hi:lo] = p: set(s, v_insert(get(s), p,
    // hi, lo)), with the narrow case done on the words and nothing done
    // when the bits already hold p.
    void setPart(int s, const Val& p, int hi, int lo) {
        const Sig& g = sigs[s];
        if (__builtin_expect(g.w <= 64 && hi < g.w && lo >= 0 && hi >= lo && p.hi.empty() && g.val.hi.empty() &&
                             !(g.fl & (SF_HELD | SF_PART | SF_PATHV)), 1)) {
            const uint64_t wm = g.w >= 64 ? ~0ULL : ((1ULL << g.w) - 1);
            const uint64_t m = (hi - lo + 1 >= 64 ? ~0ULL : ((1ULL << (hi - lo + 1)) - 1)) << lo;
            const Val& cur = g.val;
            const uint64_t cx = cur.x & wm, cz = cur.z & wm, cv = cur.v & wm & ~cx;
            const uint64_t x = (cx & ~m) | ((p.x << lo) & m), z = (cz & ~m) | ((p.z << lo) & m), v = ((cv & ~m) | ((p.v << lo) & m)) & ~x;
            if (__builtin_expect(tlPart != nullptr, 0)) { setChanged(s, make(v, x, g.w, z)); return; }
            if (v == cv && x == cx && z == cz) return;
            commitNarrow(s, v, x, z);
            return;
        }
        set(s, v_insert(get(s), p, hi, lo));
    }
    __attribute__((noinline)) void setChanged(int s, Val nv) {
        Sig& g = sigs[s];
        if (__builtin_expect(g.fl & (SF_HELD | SF_PART | SF_PATHV), 0)) {
            if (g.fl & SF_HELD) return;   // forced: other writes are ignored
            if (g.fl & SF_PART) nv = keepHeld(s, nv);   // only some bits are held
            if ((g.fl & SF_PATHV) && !applyingPathVar) {   // 25.6, 30.4: the change arrives after the path delay
                nv = maskWidth(nv, g.w);
                nv.sgn = false;
                Val from = projected(s, PQ_PATH, g.val);
                if (sameVal(from, nv)) return;
                pulseSchedule(s, PQ_PATH, g.val, nv, pathLim(s, from, nv), styleOf(s), STR_STRONG, STR_STRONG);
                return;
            }
        }
        int o, n;
        if (g.w <= 64) {
            uint64_t m = g.w >= 64 ? ~0ULL : ((1ULL << g.w) - 1);
            nv.x &= m; nv.z &= m; nv.v &= m & ~nv.x;   // value bits under x / z mean nothing: x to x is no change
            nv.sgn = false;
            nv.hi.clear();
            if (tlPart) { setLocal(s, nv); return; }
            Val& cur = g.val;   // no limbs: compare and copy the words, as == and = would
            if (cur.hi.empty() ? nv.v == (cur.v & m & ~cur.x) && nv.x == (cur.x & m) && nv.z == (cur.z & m) : nv == cur) return;   // the initial x fills the whole word
            if (__builtin_expect(combDefer, 0)) deferNote(s);
            o = bit0(cur); n = bit0(nv);
            if (g_cov) covToggle(s, cur, nv);
            if (cur.hi.empty()) {
                cur.v = nv.v; cur.x = nv.x; cur.z = nv.z; cur.w = nv.w;
                cur.sgn = false; cur.real = nv.real; cur.str = nv.str;
            } else cur = nv;
        } else {
            nv = maskWidth(nv, g.w);
            if (tlPart) { setLocal(s, nv); return; }
            if (nv == g.val) return;
            if (__builtin_expect(combDefer, 0)) deferNote(s);
            o = bit0(g.val); n = bit0(nv);
            if (g_cov) covToggle(s, g.val, nv);
            g.val = nv;
        }
        if (__builtin_expect(!pathIn.empty(), 0) && (size_t)s < pathIn.size() && pathIn[s]) lastChg[s] = now;
        if (__builtin_expect(edgeTrack, 0)) {   // msim -xprop
            if (edgeP0.size() < sigs.size()) { edgeP0.resize(sigs.size(), 2); edgeAt.resize(sigs.size(), ~0ULL); }
            edgeP0[s] = (uint8_t)o; edgeAt[s] = now;
            if (o == 2 || n == 2) xAt = now;
        }
        if (observed) dump(s);   // a VCD or FST open sets observed (dumpvars)
        noteChange(s);  // $monitor: one postponed line if a watched signal changed
        if (__builtin_expect(sigs[s].fl & SF_VPI, 0)) vpiChange(s);   // cbValueChange (38.36.1)
        if (!combDefer) wakeOn(s, o, n);   // deferred: settleDeferred wakes on the final value
        if (__builtin_expect(sigs[s].fl & SF_LISTEN, 0)) heldInputChanged(s);
    }
    // A narrow (<= 64 bit, no limbs) value that set / setPart found changed:
    // store the masked words and wake readers. Anything rare (dumps, $monitor,
    // coverage, -xprop, VPI, held inputs, deferred combs, path delays) goes
    // the full way through setChanged.
    void commitNarrow(int s, uint64_t v, uint64_t x, uint64_t z) {
        Sig& g = sigs[s];
        if (__builtin_expect(combDefer || g_cov || edgeTrack || observed || !pathIn.empty() || !fmons.empty() || mon.on ||
                             (g.fl & (SF_VPI | SF_LISTEN)), 0)) {
            setChanged(s, make(v, x, g.w, z));
            return;
        }
        Val& cur = g.val;
        const int o = (cur.x & 1) ? 2 : (int)(cur.v & 1), n = (x & 1) ? 2 : (int)(v & 1);
        cur.v = v; cur.x = x; cur.z = z; cur.w = g.w;
        cur.sgn = false; cur.real = false; cur.str = false;
        wakeOn(s, o, n);
    }
    void wakeOn(int s, int o, int n) {
        bool pos = (o != 1 && n == 1) || (o == 0 && n != 0);
        bool neg = (o != 0 && n == 0) || (o == 1 && n != 1);
        // Wake matching waiters and compact the rest in place (no allocation).
        auto& ws = waiters[s];
        size_t keep = 0;
        // An always woken at the top of its body (its sensitivity list) runs
        // after the processes this event resumes in mid-body: an initial
        // past a wait, a task, a fork branch. 4.7 leaves the order open;
        // this is the order of other simulators, and testbenches that set a
        // signal on a clock edge from an initial rely on it.
        size_t nLate = 0;
        for (size_t j = 0; j < ws.size(); j++) {
            Waiter& w = ws[j];
            if (w.fired && *w.fired) continue;  // stale: sibling event already woke it
            if (w.e == ANY || (w.e == POS && pos) || (w.e == NEG && neg)) {
                if (w.fired) *w.fired = true;
                if (w.late) {
                    if (nLate == lateBuf.size()) lateBuf.push_back(w.h); else lateBuf[nLate] = w.h;
                    nLate++;
                } else active.push_back(w.h);
            } else {
                if (keep != j) ws[keep] = std::move(w);
                keep++;
            }
        }
        ws.erase(ws.begin() + (ptrdiff_t)keep, ws.end());
        for (size_t j = 0; j < nLate; j++) active.push_back(lateBuf[j]);
        if ((size_t)s < combOf.size() && !combDefer)
            for (int r : combOf[s])
                if (r != curComb) {
#ifdef MSIM_FWSTAT
                    if (r == fastComb) { static struct St { std::map<std::string, long> m; ~St() { for (auto& [k, c] : m) std::fprintf(stderr, "MARK %ld %s\n", c, k.c_str()); } } st; st.m[sigs[s].name]++; }
#endif
                    markComb(r);
                }
        queueSeqs(s, pos, neg);
    }

    void runObserved();
    void matureFinal();
    // msim -profile (profile.hpp): a process resumed and timed, and the NBA region.
    void profResume(Handle h) {
        int e = prof::P().ofHandle(h.address());
        uint64_t t = prof::Profiler::nowNs();
        h.resume();
        prof::P().charge(e, prof::Profiler::nowNs() - t);
        if (h.done()) prof::P().byHandle.erase(h.address());   // its frame may be reused
    }
    void timedNba() {
        if (!prof::P().on) [[likely]] { applyNba(); return; }
        uint64_t t = prof::Profiler::nowNs();
        applyNba();
        prof::P().chargeRegion(prof::Profiler::NBA, prof::Profiler::nowNs() - t);
    }
    // The regions after NBA (4.5), once the active set is empty: observed,
    // the reactive set, postponed, and the end-of-slot $past shift. False
    // when all are empty and time can advance. `rare` is set whenever work is
    // queued for any of them but postponed, so a design without assertions
    // or programs pays one flag test per pass.
    bool slotTail() {
        if (vpiRegion && vpiRegion(VR_RW)) return true;   // cbReadWriteSynch (38.36.2)
        if (!observedQ.empty() || !defObs.empty() || !concPending().empty()) {   // observed (4.4.2.5)
            if (prof::P().on) [[unlikely]] {
                uint64_t t = prof::Profiler::nowNs();
                runObserved();
                prof::P().chargeRegion(prof::Profiler::OBSERVED, prof::Profiler::nowNs() - t);
            } else runObserved();
            return true;
        }   // observed (4.4.2.5)
        if (!reactive.empty() || !reInactive.empty() || !reNbaq.empty()) {
            // Once the reactive set starts, it runs until it is empty, and
            // only then does the active set run again (4.5).
            for (;;) {
                if (!reactive.empty()) {                   // reactive (4.4.2.6)
                    Handle h = reactive.front(); reactive.pop_front();
                    region = R_REACTIVE;
                    if (!h.done()) ++resumeN;   // VPI cbEnterThread
                    if (prof::P().on) [[unlikely]] { if (!h.done()) profResume(h); }
                    else if (!h.done()) h.resume();
                    region = R_ACTIVE;
                    if (!oneShot.empty())
                        if (auto it = oneShot.find(h.address()); it != oneShot.end()) {
                            oneShot.erase(it);
                            if (h.done()) h.destroy();
                            else all.push_back(h);
                        }
                } else if (!reInactive.empty()) {          // re-inactive (#0 in the reactive set)
                    for (auto h : reInactive) reactive.push_back(h);
                    reInactive.clear();
                } else if (!reNbaq.empty()) {              // re-NBA
                    nbaRun.clear();
                    nbaRun.swap(reNbaq);
                    // Of several clocking drives of the same output maturing here,
                    // only the last value is driven (14.16.2).
                    bool anyCb = false;
                    for (auto& n : nbaRun) anyCb = anyCb || n.cb;
                    if (anyCb) {
                        std::set<std::tuple<int, int, int>> later;
                        vector<NbaItem> keep;
                        for (size_t k = nbaRun.size(); k-- > 0;) {
                            auto& n = nbaRun[k];
                            if (n.cb && !later.insert({n.s, n.hi, n.lo}).second) continue;
                            keep.push_back(std::move(n));
                        }
                        nbaRun.assign(std::make_move_iterator(keep.rbegin()), std::make_move_iterator(keep.rend()));
                    }
                    timedNba();
                } else break;
            }
            return true;
        }
        if (!postq.empty() || !defFin.empty()) {           // postponed ($strobe, $monitor, assert final)
            region = R_POSTPONED;
            uint64_t pt = prof::P().on ? prof::Profiler::nowNs() : 0;
            matureFinal();
            region = R_ACTIVE;
            drainPost();
            if (pt) prof::P().chargeRegion(prof::Profiler::POSTPONED, prof::Profiler::nowNs() - pt);
            return true;
        }
        if (dumpPend) { startDump(); return true; }        // $dumpvars in this slot: the values it ends with
        if (vpiRegion && vpiRegion(VR_RO)) return true;   // cbReadOnlySynch
        if (!ticked.empty()) { shiftSampled(); return true; }   // end of slot: $past lines shift
        if (hasViews()) { viewTail(); if (evcds.empty()) return false; }   // msim -vcd-class / -vcd-sva: as $dumpports
        if (!evcds.empty()) { evcdTail(); return false; }   // $dumpports: rare stays set, every slot ends here
        rare = false;
        return false;
    }
    // The end of a slot where sample clocks ticked: shift each $past line
    // (sva.hpp SampleClock). Shadows still hold this slot's sampled values.
    void shiftSampled() {
        auto rd = [&](int s) { return get(s); };
        for (int c : ticked) {
            SampleClock& k = sclocks[c];
            if (k.gate && truth(eval(k.gate, rd)) != 1) continue;
            for (auto& ln : k.lines) {
                for (size_t j = ln.stages.size(); j-- > 1;) sigs[ln.stages[j]].val = sigs[ln.stages[j - 1]].val;
                Val v = eval(ln.src, rd);
                int s0 = ln.stages[0];
                sigs[s0].val = sigs[s0].w <= 64 ? make(v.v, v.x, sigs[s0].w, v.z) : maskWidth(v, sigs[s0].w);
            }
        }
        ticked.clear();
    }

    void header() {
        if (vcdPath.empty()) return;
        if (dumpArrays) {
            // Elements are hidden when they are made; show those of the small
            // arrays. Only the last name component counts: blk[2].x is not one.
            auto base = [](const string& n) {
                size_t dot = n.rfind('.');
                size_t br = n.find('[', dot == string::npos ? 0 : dot + 1);
                return br == string::npos ? string() : n.substr(0, br);
            };
            unordered_map<string, size_t> count;
            for (const Sig& g : sigs)
                if (g.hide && g.name.find('$') == string::npos)
                    if (string b = base(g.name); !b.empty()) count[b]++;
            for (Sig& g : sigs)
                if (g.hide && g.name.find('$') == string::npos)
                    if (string b = base(g.name); !b.empty() && count[b] <= dumpArrays) g.hide = false;
        }
        observed = true;   // every change is written: the cycle domain uses set()
        syncMirrors();
        bool asFst = vcdPath.size() > 4 && vcdPath.compare(vcdPath.size() - 4, 4, ".fst") == 0;
#ifdef MINISIM_FST
        if (asFst) {
            auto* f = fstWriterCreate(vcdPath.c_str(), 1);
            if (!f) { cerr << "cannot write " << vcdPath << "\n"; return; }
            fst = f;
            fstWriterSetPackType(f, FST_WR_PT_LZ4);
#ifdef MINISIM_FST_PARALLEL
            // Compress and write finished blocks on libfst's own thread. Only
            // with a libfst built with FST_WRITER_PARALLEL, which the build
            // says with MINISIM_FST_PARALLEL (libfst exits otherwise).
            if (fstParallel && !getenv("MINISIM_FST_SERIAL")) fstWriterSetParallelMode(f, 1);
#endif
            fstWriterSetTimescaleFromString(f, timescale.c_str());
            fstH.assign(sigs.size(), 0);
        }
#else
        if (asFst) { cerr << "msim: this build has no FST support (built without libfst); writing VCD to " << vcdPath << "\n"; }
#endif
        if (!fst) {
            vcd.open(vcdPath);
            if (!vcd) { cerr << "cannot write " << vcdPath << "\n"; return; }
            vcd << "$timescale " << timescale << " $end\n";
        }
        // Hierarchical scopes: u.v.x is variable x in scope v inside scope u
        // under the top module, so a waveform viewer shows the instance tree.
        // Scopes keep the order their first signal was declared in.
        struct Scope { string name; vector<size_t> vars; vector<Scope> kids; };
        Scope root{vcdTop.empty() ? string("top") : vcdTop, {}, {}};
        for (size_t i = 0; i < sigs.size(); i++) {
            if (!dumped(i)) continue;
            Scope* sc = &root;
            const string& n = sigs[i].name;
            size_t b = 0, e;
            while ((e = n.find('.', b)) != string::npos) {
                string part = n.substr(b, e - b);
                auto it = std::find_if(sc->kids.begin(), sc->kids.end(), [&](const Scope& k) { return k.name == part; });
                if (it == sc->kids.end()) { sc->kids.push_back({part, {}, {}}); sc = &sc->kids.back(); }
                else sc = &*it;
                b = e + 1;
            }
            sc->vars.push_back(i);
        }
        // Mirror groups (msim -compile wire substitution): source -> members
        // of the same width; owner[g] is the member declared first.
        vector<int> groupOf(sigs.size(), -1);
        for (size_t b = 0; b < mirrors.size(); b++) {
            if (mirrors[b].empty() || !dumped(b) || sigs[b].val.real) continue;
            groupOf[b] = (int)b;
            for (int a : mirrors[b])
                if (dumped((size_t)a) && sigs[(size_t)a].w == sigs[b].w && !sigs[(size_t)a].val.real) groupOf[(size_t)a] = (int)b;
        }
        std::unordered_map<int, size_t> owner;   // group -> the signal declared first
        waveAlias.assign(mirrors.empty() ? 0 : sigs.size(), 0);
        auto ownerOf = [&](size_t i) -> long {   // -1: declare it itself
            if (groupOf.empty() || groupOf[i] < 0) return -1;
            auto [it, fresh] = owner.emplace(groupOf[i], i);
            if (fresh) return -1;
            waveAlias[i] = 1;
            return (long)it->second;
        };
        std::function<void(const Scope&)> emit = [&](const Scope& sc) {
#ifdef MINISIM_FST
            if (fst) {
                auto* f = (fstWriterContext*)fst;
                fstWriterSetScope(f, FST_ST_VCD_MODULE, sc.name.c_str(), nullptr);
                for (size_t i : sc.vars) {
                    const string& n = sigs[i].name;
                    size_t d = n.rfind('.');
                    string leaf = d == string::npos ? n : n.substr(d + 1);
                    long o = ownerOf(i);
                    fstH[i] = fstWriterCreateVar(f, sigs[i].net ? FST_VT_VCD_WIRE : FST_VT_VCD_REG, FST_VD_IMPLICIT,
                                                 (uint32_t)sigs[i].w, leaf.c_str(), o < 0 ? 0 : fstH[(size_t)o]);
                }
                for (const Scope& k : sc.kids) emit(k);
                fstWriterSetUpscope(f);
                return;
            }
#endif
            vcd << "$scope module " << sc.name << " $end\n";
            for (size_t i : sc.vars) {
                const string& n = sigs[i].name;
                size_t d = n.rfind('.');
                bool rl = sigs[i].val.real && sigs[i].w == 64;   // a real or shortreal variable (6.12, 21.7.2.1)
                if (rl) { if (vcdReal.size() <= i) vcdReal.resize(sigs.size()); vcdReal[i] = 1; }
                long o = ownerOf(i);
                vcd << "$var " << (rl ? "real" : sigs[i].net ? "wire" : "reg") << " " << sigs[i].w << " " << vcdId(o < 0 ? i : (size_t)o) << " "
                    << (d == string::npos ? n : n.substr(d + 1)) << " $end\n";
            }
            for (const Scope& k : sc.kids) emit(k);
            vcd << "$upscope $end\n";
        };
        emit(root);
        if (!fst) {
            vcd << "$enddefinitions $end\n";
            vcdIds.resize(sigs.size());
            for (size_t i = 0; i < sigs.size(); i++) vcdIds[i] = vcdId(i);
        }
    }

    // After the last slot ($finish, no more events, or the time limit):
    // final blocks run in the same time, in one pass (9.2.3).
    void runFinal(const vector<Task>& ts) {
        if (ts.empty()) return;
        wheel.clear(); laterNba.clear(); laterDrv.clear(); active.clear(); inactive.clear(); nbaq.clear(); nbaEpoch++;
        observedQ.clear(); reactive.clear(); reInactive.clear(); reNbaq.clear(); defObs.clear(); defFin.clear();
        for (int id : seqq) seqPend[id] = 0;
        seqq.clear();
        finished = false;
        // One at a time: $finish in a final procedure ends the simulation
        // at once, so the final procedures after it do not run (9.2.3).
        for (auto& t : ts) {
            if (finished) break;
            spawn(t);
            run(~0ULL, false);
        }
    }
    void run(uint64_t end, bool start = true);   // kernel object (MSIM_KDEF below)
};

// ---- kernel-object members (out of the class: built once in the kernel object, msim -compile) ----
#ifndef MINISIM_CLIENT
MSIM_KDEF void Sim::run(uint64_t end, bool start) {
    if (start) { dumpCli = !vcdPath.empty(); header(); dumpvars(); if (hasViews()) rare = true; }
    if (!seqsGrouped) groupSeqs();
    if (!combq.empty()) wheel[now];  // a design of only combinational logic still gets its time-0 slot
    while (!wheel.empty() && !finished) {
        if (g_gcStep) g_gcStep();   // reclaim class objects between time slots (gc.inc)
        if (g_snapStep) g_snapStep();   // failure snapshots (snap:: below)
        auto it = wheel.begin();
        if (it->first > end) break;
        if (fastClocks.empty() || !fastTick(it)) {
        uint64_t t = it->first;
        bool any = laterNba.count(t) > 0 || laterDrv.count(t) > 0 || !combq.empty() || (vpiRegion && vpiAt.count(t)) ||
                   !active.empty() || !seqq.empty() || !nbaq.empty();   // work queued between slots (msim -i: force, deposit)
        for (auto h : it->second)
            if (dead.empty() || !dead.count(h.address())) { active.push_back(h); any = true; }
        wheel.erase(it);
        if (!any) continue;   // only disabled processes were waiting here
        now = t;
        g_simTime = now;
        if (!freeVars.empty() && now && now != freeAt) { freeStep(); freeAt = now; }   // active free checker variables (17.7.2)
        if (vpiRegion) vpiRegion(VR_START);   // cbNextSimTime, cbAtStartOfSimTime, cbAfterDelay
        if (!shadows.empty() && now && now != sampledAt) {   // preponed (4.4.2.1): once per time step
            for (auto [src, sh] : shadows) sigs[sh].val = sigs[src].val;
            sampledAt = now;
        }
        runLaterDrv();   // delayed continuous assignments and net delays due now (active region)
        if (auto ln = laterNba.find(now); ln != laterNba.end()) {
            for (auto& n : ln->second) nbaq.push_back(n);
            laterNba.erase(ln);
        }
        }
        for (;;) {                                         // one time slot
            if (!active.empty()) {                         // active
                Handle h = active.front(); active.pop_front();
                if (!h.done()) ++resumeN;   // VPI cbEnterThread
                if (prof::P().on) [[unlikely]] { if (!h.done()) profResume(h); }
                else if (!h.done()) h.resume();
            } else if (!seqq.empty()) {                    // clocked processes, one parallel batch
                runSeqs();
            } else if (!combq.empty()) {                   // levelized combinational logic
                runCombs();
            } else if (!inactive.empty()) {                // inactive (#0)
                for (auto h : inactive) active.push_back(h);
                inactive.clear();
            } else if (!nbaq.empty() || vpiNbaPend) {      // NBA
                if (vpiNbaPend && vpiRegion(VR_NBA)) continue;   // cbNBASynch first (38.36.2)
                if (nbaq.empty()) continue;
                // Swap, not move: both buffers keep their capacity across slots.
                nbaRun.clear();
                nbaRun.swap(nbaq);
                nbaEpoch++;
                timedNba();
            } else if (rare || !postq.empty()) {           // observed, reactive set, postponed
                if (!slotTail()) break;                    // then, and only then, time advances
            } else break;
        }
    }
}

MSIM_KDEF void Sim::printSys(const string& fmt, const vector<E>& args, bool newline) {
    std::cout << sformat(fmt, args, [&](int s) { return get(s); });
    if (newline) std::cout << '\n';
}

MSIM_KDEF void Sim::applyHold(int s) {
    auto it = holds.find(s);
    if (it == holds.end()) return;
    auto rd = [&](int x) { return get(x); };
    const E& e = it->second.fe ? it->second.fe : it->second.ae;
    uint8_t fl = sigs[s].fl;
    if (e) {
        if (const Prog* pre = it->second.fe ? it->second.fpre : it->second.apre; pre && holdPreRun) {
            holdPreRun(pre);
            it = holds.find(s);   // the program may have touched other holds
            if (it == holds.end()) return;
        }
        Val v = eval(e, rd);
        sigs[s].fl &= (uint8_t)~(SF_HELD | SF_PART);
        set(s, v);
        sigs[s].fl = fl;
        return;
    }
    Val v = sigs[s].val;
    for (auto& p : it->second.parts) {
        const E& pe = p.fe ? p.fe : p.ae;
        if (const Prog* pre = p.fe ? p.fpre : p.apre; pe && pre && holdPreRun) holdPreRun(pre);
        if (pe) v = v_insert(v, eval(pe, rd), p.hi, p.lo);
    }
    sigs[s].fl &= (uint8_t)~(SF_HELD | SF_PART);
    set(s, v);
    sigs[s].fl = fl;
}
MSIM_KDEF void Sim::buildPartitions(const vector<vector<int>>& combOuts, const vector<vector<int>>& combIns,
                     const vector<int>& seqTargets) {
    size_t ns = sigs.size();
    combOf.resize(ns);
    seqOf.resize(ns);
    vector<int> up(ns);
    for (size_t i = 0; i < ns; i++) up[i] = (int)i;
    auto find = [&](int x) { while (up[x] != x) x = up[x] = up[up[x]]; return x; };
    auto unite = [&](int a, int b) { a = find(a); b = find(b); if (a != b) up[max(a, b)] = min(a, b); };
    vector<char> owned(ns, 0);
    for (auto& o : combOuts) for (int x : o) owned[x] = 1;
    for (int x : seqTargets) owned[x] = 1;
    for (size_t r = 0; r < combOuts.size(); r++) {
        int first = -1;
        for (int x : combOuts[r]) { if (first < 0) first = x; else unite(first, x); }
        for (int x : combIns[r])
            if (owned[x]) { if (first < 0) first = x; else unite(first, x); }
    }
    vector<int> id(ns, -1);
    parts.clear();
    sigPart.assign(ns, -1);
    for (size_t x = 0; x < ns; x++) {
        if (!owned[x]) continue;
        int root = find((int)x);
        if (id[root] < 0) { id[root] = (int)parts.size(); parts.emplace_back(); }
        sigPart[x] = id[root];
        parts[id[root]].written.push_back((int)x);
    }
    combLocal.assign(combs.size(), -1);
    for (size_t r = 0; r < combOuts.size(); r++) {
        if (combOuts[r].empty()) continue;
        Part& pt = parts[sigPart[combOuts[r][0]]];
        combLocal[r] = (int)pt.combs.size();
        pt.combs.push_back((int)r);
    }
    for (auto& pt : parts) {
        pt.pend.assign(pt.combs.size(), 0);
        for (int x : pt.written)
            if ((size_t)x < seqOf.size() && !seqOf[x].empty()) pt.edgeSource = true;
    }
}

MSIM_KDEF void Sim::pulseSchedule(int s, int slot, const Val& cur, const Val& v, Lim L, uint8_t style, uint8_t s0, uint8_t s1) {
    L.rj = std::min(L.rj, L.d);
    L.er = std::min(std::max(L.er, L.rj), L.d);
    auto& q = pq[{s, slot}];
    uint64_t tB = now + L.d;
    if (q.empty()) {
        if (L.d == 0) { applySlot(s, slot, v, s0, s1); return; }
        pqPush(s, slot, tB, v, s0, s1);
        return;
    }
    PEv lead = q.back();
    Val before = q.size() > 1 ? q[q.size() - 2].v : cur;
    bool detect = style & PS_DETECT;
    if (tB < lead.t) {   // a negative pulse (30.7.4.2)
        q.pop_back();
        if (style & PS_SHOWCANCELLED) {
            Val x = pulseX(before, lead.v);
            if (detect) applyOrPush(s, slot, now, x, lead.s0, lead.s1);
            else pqPush(s, slot, tB, x, lead.s0, lead.s1);
            pqPush(s, slot, lead.t, v, s0, s1);
            return;
        }
        if (!sameVal(v, before)) pqPush(s, slot, tB, v, s0, s1);
        return;
    }
    uint64_t width = tB - lead.t;
    if (width >= L.er) { pqPush(s, slot, tB, v, s0, s1); return; }
    if (width >= L.rj) {   // filtered to x
        Val x = pulseX(before, lead.v);
        q.pop_back();
        if (detect) applyOrPush(s, slot, now, x, lead.s0, lead.s1);
        else pqPush(s, slot, lead.t, x, lead.s0, lead.s1);
        pqPush(s, slot, tB, v, s0, s1);
        return;
    }
    q.pop_back();   // rejected
    if (!sameVal(v, before)) pqPush(s, slot, tB, v, s0, s1);
}

MSIM_KDEF void Sim::writeVal(int s) { writeVal(s, sigs[s].val); }

MSIM_KDEF void Sim::shadowDrive(int net, int d) {
    auto li = loadsOf.find(net);
    if (li == loadsOf.end()) return;
    const Drv& now_ = sigs[(size_t)net].drv[(size_t)d];
    for (int load : li->second) {
        Shadow& sh = shadowOf[load];
        if ((size_t)d >= sh.drv.size()) continue;
        auto fi = sh.from.find(d);
        const Delay12& D = fi != sh.from.end() ? fi->second : sh.all;
        int slot = PQ_SRC - d;
        Val from = projected(load, slot, sh.drv[(size_t)d].v);
        if (sameVal(from, now_.v)) continue;
        Lim L = lim12(D, from, now_.v);
        pulseSchedule(load, slot, sh.drv[(size_t)d].v, now_.v, L, 0, now_.s0, now_.s1);
    }
}

MSIM_KDEF Sim::Lim Sim::pathLim(int s, const Val& from, const Val& to) {
    Lim t;
    auto pt = pathsTo.find(s);
    if (pt != pathsTo.end()) {
        auto& P = pathRecs();
        auto& ids = pt->second;
        auto on = [&](const PathRec& p) {
            if (p.hasCond) return !pathCond || pathCond(p.condE);
            if (!p.ifnone) return true;
            for (int j : ids) {
                const PathRec& q = P[(size_t)j];
                if (q.hasCond && q.src == p.src && (!pathCond || pathCond(q.condE))) return false;
            }
            return true;
        };
        uint64_t latest = 0;
        bool any = false;
        for (int j : ids) {
            const PathRec& p = P[(size_t)j];
            if (!on(p)) continue;
            uint64_t lc = lastChg[(size_t)p.src];
            Lim d = lim12(p, from, to);
            // 30.6: delays inside the module (gates, assignments) that
            // already passed count toward the path delay; the larger of
            // the two applies.
            d.d = lc + d.d > now ? lc + d.d - now : 0;
            if (!any || lc > latest || (lc == latest && d.d < t.d)) { latest = lc; t = d; any = true; }
        }
    }
    if (!icDelay.empty()) {
        auto ic = icDelay.find(s);
        if (ic != icDelay.end()) {
            Lim d = lim12(ic->second, from, to);
            t.d += d.d; t.rj += d.rj; t.er += d.er;
        }
    }
    return t;
}

MSIM_KDEF int Sim::sig(const string& n, int w, bool net) {
    self = this;
    // An unpacked array element is named "m[3]". The VCD leaves memories
    // out, as $dumpvars does by default (21.7.1.2).
    // A name with '$' is internal (an event's last-trigger time).
    // A variable starts at X and a net at Z, across every limb. Widths of
    // 64 or less keep the single-word initial value they had before.
    Val init = net ? allz(w) : (w > 64 ? allx(w) : Val{});
    // Only the last name component decides "array element": u.m[3] is
    // one, blk[2].x (a signal in a generate block) is not.
    size_t dot = n.rfind('.');
    bool elem = n.find('[', dot == string::npos ? 0 : dot + 1) != string::npos;
    sigs.emplace_back();
    { Sig& g = sigs.back(); g.name = n; g.w = w; g.val = init; g.net = net; g.hide = elem || n.find('$') != string::npos; }
    if (n.starts_with("_xp$")) edgeTrack = edgeOff = true;   // a temporary of msim -xprop: the design asks about edges
    waiters.emplace_back();
    return (int)sigs.size() - 1;
}
#endif

// A simv built as several files (msim -compile of a large design) defines S
// once, in design.cpp: the other files do not compile its constructor and
// destructor and everything they reach.
#ifdef MINISIM_EXTERN_S
extern Sim S;

// msim -compile: the DPI-C libraries simv loads (codegen.hpp
// compileDpiLibs, pushed by its main) and the C function of an import,
// looked up once per call site. The interpreter has its own (dpi.inc).
inline std::vector<std::string>& cdpiLibs() { static std::vector<std::string> v; return v; }
inline void* cdpiSym(const char* name) {
    static std::vector<void*> libs = [] {
        std::vector<void*> h;
        for (auto& p : cdpiLibs()) {
            void* l = dlopen(p.c_str(), RTLD_LAZY | RTLD_GLOBAL);
            if (!l) { std::cerr << "simv: DPI: cannot load " << p << ": " << dlerror() << "\n"; std::exit(1); }
            h.push_back(l);
        }
        return h;
    }();
    for (void* l : libs) if (void* f = dlsym(l, name)) return f;
    if (void* f = dlsym(RTLD_DEFAULT, name)) return f;
    std::cerr << "simv: DPI: no C function \"" << name << "\"\n";
    std::exit(1);
}
#else
inline Sim S;
#endif

// ---- Failure snapshots (as LightSSS): always on, no switch ----
// Every so often (MSIM_SNAPSHOT_SECONDS of wall time, default 10) the run
// forks a copy of itself between time slots; the copy waits, costing only
// the pages the run changes afterwards. The last two are kept. When the run
// ends with a non-zero status ($fatal, msim_fail), the newest copy wakes up,
// opens a waveform msim_fail_<time>.vcd and a log msim_fail_<time>.log, and
// runs again up to the failure, which shows the cycles before it. A run
// that passes, or ends before the first interval, keeps nothing.
// A DPI model can ask for a snapshot now (msim_snapshot_now), say it is
// the replay (msim_in_replay) and end the run as failed (msim_fail).
namespace snap {
struct Copy { pid_t pid; int fd; uint64_t time; };
inline std::vector<Copy> copies;           // oldest first
inline bool off = false;                   // msim -i, or no fork() wanted
inline bool inReplay = false;
inline bool want = false;                  // msim_snapshot_now
inline bool forked = false;                // this process is a fork of msim (a snapshot or a -fork-runs run)
inline uint64_t failTime = 0;
inline unsigned ticks = 0;
inline std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
inline double interval() {
    static double s = [] { const char* e = getenv("MSIM_SNAPSHOT_SECONDS"); double v = e ? atof(e) : 10.0; return v > 0 ? v : 10.0; }();
    return s;
}
inline long kb(const char* file, const char* key) {   // a "Key: N kB" line of /proc
    FILE* f = fopen(file, "r");
    if (!f) return -1;
    char line[256];
    long v = -1;
    size_t n = strlen(key);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, n)) { v = atol(line + n); break; }
    fclose(f);
    return v;
}
inline void flushOut() {
    std::cout.flush();
    std::cerr.flush();
    fflush(nullptr);
    S.flushVcd();
    if (S.vcd.is_open()) S.vcd.flush();
}
// A forked process: workers and snapshots are the parent's.
inline void becomeChild() {
    forked = true;
    S.pool.afterFork();
    for (auto& c : copies) close(c.fd);
    copies.clear();
    last = std::chrono::steady_clock::now();
}
inline void replayWaves() {
    std::string base = "msim_fail_" + std::to_string(failTime);
    int fd = open((base + ".log").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
    if (S.vcd.is_open()) S.vcd.close();
    S.fst = nullptr;
    S.vcdPath = base + ".vcd";
    S.header();
    if (S.waving()) { S.lastDump = S.now - 1; S.stamp(); S.dumpvars(); }
    std::cerr << "msim: replay from the snapshot at time " << S.now << " to the failure at time " << failTime << "\n";
}
inline void take() {
    // A copy can cost as much memory as the run: none without room for one.
    long avail = kb("/proc/meminfo", "MemAvailable:"), rss = kb("/proc/self/status", "VmRSS:");
    if (avail >= 0 && rss >= 0 && avail < rss) return;
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) return;   // an exec ($reset, $restart) closes them: the copies end
    flushOut();
    pid_t pid = fork();
    if (pid < 0) { close(p[0]); close(p[1]); return; }
    if (pid == 0) {   // the snapshot: wait for the word
        close(p[1]);
        int fd = p[0];
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() == 1) _exit(0);
        becomeChild();
        uint64_t t = 0;
        char cmd = 0;
        if (read(fd, &cmd, 1) != 1 || cmd != 'R' || read(fd, &t, sizeof t) != (ssize_t)sizeof t) _exit(0);
        close(fd);
        inReplay = true;
        failTime = t;
        replayWaves();
        return;   // the run goes on from here
    }
    close(p[0]);
    copies.push_back({pid, p[1], S.now});
    if (copies.size() > 2) {   // keep the last two
        close(copies.front().fd);   // end of file: it exits
        waitpid(copies.front().pid, nullptr, 0);
        copies.erase(copies.begin());
    }
}
inline void step() {
    if (inReplay) {
        if (S.now > failTime) { std::cerr << "msim: the replay passed the failure time " << failTime << " without failing\n"; S.finished = true; }
        return;
    }
    if (off || (++ticks & 1023) && !want) return;
    auto now = std::chrono::steady_clock::now();
    if (!want && std::chrono::duration<double>(now - last).count() < interval()) return;
    want = false;
    take();
    last = std::chrono::steady_clock::now();
}
// At the end of the run (exit status `rc`): replay the newest snapshot if it failed.
inline void end(int rc) {
    if (inReplay || copies.empty()) {
        for (auto& c : copies) close(c.fd);
        copies.clear();
        return;
    }
    Copy c = copies.back();
    copies.pop_back();
    for (auto& o : copies) { close(o.fd); waitpid(o.pid, nullptr, 0); }
    copies.clear();
    if (rc == 0) { close(c.fd); waitpid(c.pid, nullptr, 0); return; }
    flushOut();
    char cmd = 'R';
    uint64_t t = S.now;
    bool ok = write(c.fd, &cmd, 1) == 1 && write(c.fd, &t, sizeof t) == (ssize_t)sizeof t;
    close(c.fd);
    int st = 0;
    waitpid(c.pid, &st, 0);
    if (ok) std::cerr << "msim: failed at time " << t << ": replayed from time " << c.time << " into msim_fail_" << t
                      << ".vcd and msim_fail_" << t << ".log\n";
}
inline void atExit() { end(S.exitCode); }
inline const bool installed = [] {
    g_snapStep = step;
    std::atexit(atExit);
    return true;
}();
}   // namespace snap

#ifndef MINISIM_CLIENT   // the DPI entry points: defined once, in the kernel object or msim
extern "C" {
MSIM_KDEF __attribute__((used, visibility("default"))) void msim_snapshot_now() { snap::want = true; }
MSIM_KDEF __attribute__((used, visibility("default"))) int msim_in_replay() { return snap::inReplay ? 1 : 0; }
MSIM_KDEF __attribute__((used, visibility("default"))) void msim_fail(const char* msg) {
    std::cout.flush();
    std::cerr << "msim: failure at time " << S.now << ": " << (msg ? msg : "") << "\n";
    if (S.exitCode < 1) S.exitCode = 1;
    S.finished = true;
}
}
#endif
// msim -xprop (SF_XPROP_EDGE): how signal s changed in this time step, seen
// as a posedge (or negedge). With `level` the process tests the signal's
// level, as for an asynchronous reset: once the level is known it does not
// matter whether the edge happened, so x -> active is a certain edge.
inline int edgeClassNow(int s, bool neg, bool level) {
    if (s < 0 || (size_t)s >= S.sigs.size()) return 0;
    const Sig& g = S.sigs[s];
    if ((size_t)s >= S.edgeAt.size() || S.edgeAt[s] != S.now) return 0;
    int o = S.edgeP0[s], n = Sim::bit0(g.val), from = neg ? 1 : 0, to = 1 - from;
    if (level) return n == to && o != to ? 1 : o == from && n == 2 ? 2 : 0;
    if (o == from && n == to) return 1;
    return (o == 2 && n == to) || (o == from && n == 2) ? 2 : 0;
}
inline const bool g_edgeClassSet = (g_edgeClass = edgeClassNow, true);
inline void Sim::closeHook(uint32_t fd) { S.fileClosed(fd); }

// Frames and objects (expr.hpp): blocks of hidden signals made at run time.
static int allocFrameSigs(const FrameLayout& L) {
    int base = -1;
    for (size_t k = 0; k < L.w.size(); k++) {
        int s = S.sig("$f", L.w[k]);
        if (!k) base = s;
    }
    return base;
}
// A frame's slots start at their initial values, with no events: nothing
// can be waiting on a frame that is just being made.
static void initFrameSigs(const FrameLayout& L, int base) {
    for (size_t k = 0; k < L.w.size(); k++) {
        Val v = L.init[k];
        int w = L.w[k];
        if (w <= 64) { uint64_t m = mask(w); v.v &= m; v.x &= m; v.z &= m; v.hi.clear(); }
        v.sgn = false;
        S.sigs[base + (int)k].val = v;
    }
    for (auto& [off, o] : L.dyn) dynStore()[base + off] = o;
}
[[noreturn]] static void nullAccess() {
    cerr << "error: null object access at time " << S.now << runLocStr() << "\n";
    exit(1);
}
static Val getSig(int s) { return S.get(s); }
static bool isA(int obj, int cls);
static const bool frameHooks = (g_allocSigs = allocFrameSigs, g_initSigs = initFrameSigs, g_nullAccess = nullAccess,
                                g_getSig = getSig, g_isA = isA, true);

// ---- awaiters ----
struct Delay {
    uint64_t n;
    bool await_ready() const { return false; }
    void await_suspend(Handle h) const {
        if (n == 0) {
            if (S.region == R_REACTIVE) { S.reInactive.push_back(h); S.rare = true; }
            else S.inactive.push_back(h);
        }
        else S.wheel[S.now + n].push_back(h);
    }
    void await_resume() const {}
};
// A program process (24.3.1) woken in the active region set moves to the
// reactive region, and runs there once the design is quiet.
struct ToReactive {
    bool await_ready() const { return false; }
    void await_suspend(Handle h) const { S.reactive.push_back(h); S.rare = true; }
    void await_resume() const {}
};
struct Wait {
    int sig; Edge e; bool late = false;   // late: an always at its sensitivity list (Sim::set)
    bool await_ready() const { return false; }
    void await_suspend(Handle h) const { S.waiters[sig].push_back({h, e, nullptr, late}); }
    void await_resume() const {}
};
// @(e1 or e2 or ...): resumes once, on whichever event happens first.
// `ev` points at the instruction's event list, which outlives the wait.
struct WaitAny {
    const vector<pair<int, Edge>>* ev;
    bool late = false;
    bool await_ready() const { return false; }
    void await_suspend(Handle h) const {
        auto token = make_shared<bool>(false);
        for (auto& [sg, e] : *ev) {
            auto& ws = S.waiters[sg];
            // A sibling event that keeps firing leaves stale entries on a signal
            // that never changes (always @(posedge clk or negedge rst_n)): drop
            // them whenever the list doubles, so it stays bounded.
            if (ws.size() >= 16 && (ws.size() & (ws.size() - 1)) == 0)
                std::erase_if(ws, [](const Waiter& w) { return w.fired && *w.fired; });
            ws.push_back({h, e, token, late});
        }
    }
    void await_resume() const {}
};

#include "gc.inc"
#include "exec.inc"
#include "rand.inc"
static bool isA(int obj, int cls) { return classIsA((int)S.sigs[obj].val.v, cls); }

// ---- the design + testbench ----
inline int clk, rst, cnt;

// always #5 clk = ~clk;
inline Task clockgen() {
    for (;;) {
        co_await Delay{5};
        S.set(clk, mk(!(S.get(clk).v & 1)));
    }
}
// always @(cnt) $display(...)
inline Task monitor() {
    for (;;) {
        co_await Wait{cnt, ANY};
        Val c = S.get(cnt);
        cout << "t=" << S.now << " cnt=";
        if (c.x & 0xF) cout << "x"; else cout << (c.v & 0xF);
        cout << "\n";
    }
}
// initial begin clk=0; rst=1; #22 rst=0; #100 $finish; end
inline Task stimulus() {
    S.set(clk, mk(0));
    S.set(rst, mk(1));
    co_await Delay{22};
    S.set(rst, mk(0));
    co_await Delay{100};
    cout << "$finish at t=" << S.now << "\n";
    S.finished = true;
}

#ifndef MINISIM_NO_MAIN
int main() {
    clk = S.sig("clk", 1);
    rst = S.sig("rst", 1);
    cnt = S.sig("cnt", 4);
    // always @(posedge clk) if (rst) cnt <= 0; else cnt <= cnt + 1;   (lowered by hand)
    static Prog cp;
    auto I = [](IK k) { Instr i; i.k = k; return i; };
    { Instr i = I(IK::WaitEdge);  i.sig = clk; i.edge = POS; cp.emit(i); }          // 0
    { Instr i = I(IK::JmpIfNot);  i.e = ref(rst); i.target = 4; cp.emit(i); }       // 1
    { Instr i = I(IK::Nba);       i.sig = cnt; i.e = konst(mk(0, 4)); cp.emit(i); } // 2
    { Instr i = I(IK::Jmp);       i.target = 5; cp.emit(i); }                       // 3
    { Instr i = I(IK::Nba);       i.sig = cnt; i.e = bin(Op::Add, ref(cnt), konst(mk(1, 4))); cp.emit(i); } // 4
    { Instr i = I(IK::Jmp);       i.target = 0; cp.emit(i); }                       // 5 (always loops)
    S.spawn(exec(&cp));   // spawn waiters first so they're listening before clk moves
    S.spawn(monitor());
    S.spawn(clockgen());
    S.spawn(stimulus());
    S.run(1000);
}
#endif
