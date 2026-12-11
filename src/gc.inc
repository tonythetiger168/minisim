// Class objects that nothing refers to any more (8.7: "the memory of an object
// that is no longer referenced is reclaimed"). Always on in msim, also with
// -compile (mixed mode keeps every signal in S.sigs). MSIM_GC_THRESHOLD=0
// collects every time slot (a stress test for the suite).
//
// A handle is the first signal of its object (newObject), and nothing types
// the signals that hold one, so the collector is conservative: any 64-bit
// value that names a signal of an object, or that signal + 1 (a ref slot's
// address, 13.5.2), keeps the object. It runs between time slots, when no
// process is in the middle of an instruction, and marks from:
//   - every signal that is not a slot of an object (statics, frames, temps),
//   - containers whose id is not an object slot (dynStore),
//   - pending NBAs, $strobe / $monitor arguments, deferred assertion captures,
//   - the `this` of every live frame (Frame::self, kept in frameList),
//   - an object a process is waiting on (a waiter on one of its signals),
//   - VPI handles to class objects and their properties (extraRoots).
// Values wider than 64 bits (unpacked structs) are read at every bit offset
// a handle member can sit at (g_gcResMask, set when such types are laid out).
// An unreachable object's containers and random state are dropped, and its
// signals go back to a pool for the next object of the same class.
#ifndef MINISIM_GC_INC
#define MINISIM_GC_INC
namespace gc {
struct Obj { int n; const FrameLayout* lay; };
inline std::map<int, Obj>& objs() { static std::map<int, Obj> m; return m; }   // base -> object
inline std::unordered_map<const FrameLayout*, std::vector<int>>& pool() { static std::unordered_map<const FrameLayout*, std::vector<int>> m; return m; }
inline bool on = false;
// Counted in signals (an object of n slots counts n): collect once 1M signals
// were made since the last run, or half of all signals if that is more.
inline size_t sinceLast = 0, threshold = 1u << 20, minThreshold = 1u << 20, runs = 0, freedTotal = 0;
inline bool verbose = false;

// A new object of layout L: its signals, from the pool when one is free.
inline int alloc(const FrameLayout& L) {
    int obj;
    auto& p = pool()[&L];
    if (!p.empty()) { obj = p.back(); p.pop_back(); }
    else obj = g_allocSigs(L);
    objs()[obj] = Obj{(int)L.w.size(), &L};
    sinceLast += L.w.size() ? L.w.size() : 1;
    return obj;
}

struct Marker {
    std::vector<std::pair<int, Obj>> v;   // objects by base, sorted
    std::vector<char> mark;
    std::vector<int> work;
    int lo = 0, hi = -1;                  // first and one past the last object signal
    void build() {
        v.assign(objs().begin(), objs().end());
        mark.assign(v.size(), 0);
        if (!v.empty()) { lo = v.front().first; hi = v.back().first + v.back().second.n; }
    }
    // Index of the object signal s is in, or -1.
    int find(int64_t s) const {
        if (s < lo || s >= hi) return -1;
        size_t a = 0, b = v.size();
        while (a < b) { size_t m = (a + b) / 2; if (v[m].first <= s) a = m + 1; else b = m; }
        if (!a) return -1;
        const auto& [base, o] = v[a - 1];
        return s < base + o.n ? (int)(a - 1) : -1;
    }
    void word(uint64_t u) {
        if (u == 0 || u > (uint64_t)hi) return;
        int k = find((int64_t)u);
        if (k < 0) k = find((int64_t)u - 1);
        if (k >= 0 && !mark[(size_t)k]) { mark[(size_t)k] = 1; work.push_back(k); }
    }
    static uint64_t limb(const Val& x, size_t i, bool unk) {
        if (i == 0) return unk ? x.x : x.v;
        size_t j = i - 1;
        if (j >= x.hi.size()) return 0;
        return unk ? x.hi[j].x : x.hi[j].v;
    }
    void val(const Val& x) {
        if (x.real || x.str) return;
        if (x.w <= 64 || x.hi.empty()) { if (!x.x) word(x.v); return; }
        size_t n = x.hi.size() + 1;
        for (int r = 0; r < 64; r++) {
            if (!(g_gcResMask >> r & 1)) continue;
            for (size_t i = 0; i < n; i++) {
                int64_t at = (int64_t)i * 64 + r;
                if (at + 64 > x.w) break;
                uint64_t a = limb(x, i, false), ax = limb(x, i, true);
                uint64_t b = r ? limb(x, i + 1, false) : 0, bx = r ? limb(x, i + 1, true) : 0;
                uint64_t u = r ? (a >> r | b << (64 - r)) : a, ux = r ? (ax >> r | bx << (64 - r)) : ax;
                if (!ux) word(u);
            }
        }
    }
    void dyn(const DynObj& d) {
        for (const Val& e : d.vec) val(e);
        for (const auto& [k, e] : d.map) {
            if (k.s.empty()) { word((uint64_t)k.i); word((uint64_t)k.i ^ (1ull << 63)); }
            val(e);
        }
        val(d.dflt);
    }
    void expr(const E& e) {
        if (!e) return;
        if (e->op == Op::Const) val(e->k);
        if (e->sig >= 0 && e->sig < kRel) word((uint64_t)e->sig);
        expr(e->at);
        for (const auto& k : e->kids) expr(k);
    }
};

// More roots, from outside the kernel (VPI's object handles, set by msim).
inline void (*extraRoots)(Marker&) = nullptr;
inline void collect() {
    Marker m;
    m.build();
    if (m.v.empty()) return;
    // Roots: every signal outside an object, and the containers they hold.
    std::vector<char> inObj(S.sigs.size(), 0);
    for (auto& [b, o] : m.v)
        for (int k = 0; k < o.n && (size_t)(b + k) < inObj.size(); k++) inObj[(size_t)(b + k)] = 1;
    for (size_t s = 0; s < S.sigs.size(); s++) if (!inObj[s]) m.val(S.sigs[s].val);
    for (auto& [id, d] : dynStore()) if ((size_t)id >= inObj.size() || !inObj[(size_t)id]) m.dyn(d);
    for (auto* q : {&S.nbaq, &S.nbaRun, &S.reNbaq}) for (auto& n : *q) { m.val(n.v); m.word((uint64_t)n.s); }
    for (auto& [t, q] : S.laterNba) for (auto& n : q) { m.val(n.v); m.word((uint64_t)n.s); }
    for (auto& p : S.postq) for (auto& e : p.args) m.expr(e);
    for (auto& f : S.fmons) for (auto& e : f.args) m.expr(e);
    for (auto& e : S.mon.args) m.expr(e);
    for (auto* q : {&S.defObs, &S.defFin}) for (auto& r : *q) for (auto& [x, v] : r.caps) m.val(v);
    for (Frame* f = frameList().gcNext; f; f = f->gcNext) m.word((uint64_t)f->self);   // live frames' `this`
    if (extraRoots) extraRoots(m);
    for (size_t k = 0; k < m.v.size(); k++) {   // an object a process waits on
        auto& [b, o] = m.v[k];
        for (int j = 0; j < o.n; j++)
            if ((size_t)(b + j) < S.waiters.size() && !S.waiters[(size_t)(b + j)].empty()) {
                if (!m.mark[k]) { m.mark[k] = 1; m.work.push_back((int)k); }
                break;
            }
    }
    // Trace: an object's slots and its containers.
    while (!m.work.empty()) {
        int k = m.work.back();
        m.work.pop_back();
        auto& [b, o] = m.v[(size_t)k];
        for (int j = 0; j < o.n; j++) m.val(S.sigs[(size_t)(b + j)].val);
        for (auto& [off, sh] : o.lay->dyn)
            if (auto it = dynStore().find(b + off); it != dynStore().end()) m.dyn(it->second);
    }
    // Sweep.
    size_t freed = 0;
    for (size_t k = 0; k < m.v.size(); k++) {
        if (m.mark[k]) continue;
        auto& [b, o] = m.v[k];
        for (auto& [off, sh] : o.lay->dyn) dynStore().erase(b + off);
        objRng().erase(b);
        for (int j = 0; j < o.n; j++) S.sigs[(size_t)(b + j)].val = make(0, ~0ull, S.sigs[(size_t)(b + j)].w);
        pool()[o.lay].push_back(b);
        objs().erase(b);
        freed++;
    }
    runs++;
    freedTotal += freed;
    if (verbose)
        std::cerr << "msim: gc: at time " << S.now << ": " << m.v.size() << " objects, " << freed << " freed\n";
}
// Between time slots: collect once enough objects were made since the last time.
inline void step() {
    if (!on || sinceLast < threshold) return;
    collect();
    threshold = minThreshold ? std::max<size_t>(minThreshold, S.sigs.size() / 2) : 0;   // 0: every time slot (a stress test)
    sinceLast = 0;
}
}   // namespace gc
#endif
