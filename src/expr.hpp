// expr.hpp - 4-state (0/1/X/Z) values, Verilog operators and an expression tree.
// Replaces Val/mk/add from minisim2.cpp.
//
// A value wider than 64 bits is a little-endian sequence of Limbs. Each Limb
// is 64 bits of the three planes v (0/1), x (unknown), and z (Z, a subset of
// x). Limb 0 lives in Val::v / Val::x / Val::z, so a value of 64 bits or less
// still has its whole state in those fields and an empty `hi`. Limb k (k > 0)
// is hi[k-1] and holds bits [64k, 64k+63]. Operators walk every limb; the
// single-word path is the same code the 64-bit results were checked with.
//
// Encoding: bit i is unknown if x bit i = 1; otherwise its value is v bit i.
// An unknown bit is Z if z bit i = 1 (z is always a subset of x), else X.
// Most operators treat Z as X and return X (the result has no Z).
// Logical shifts (<<, >>) keep Z on bits that move and fill vacated bits
// with 0. An X or Z bit in the shift count makes the whole result X.
// >>> is an arithmetic right shift: a signed value fills vacated bits with
// its MSB (0, 1, X, or Z). An unsigned >>> is a logical >>.
// Val::sgn is the signedness of an expression result. Nets store bits only;
// a read comes back unsigned and the expression that reads it sets sgn.
// Add, subtract, multiply, divide, remainder, equality, and the relational
// operators are signed only when both operands are signed. Otherwise they
// zero-extend.
// ?: with a known 0/1 condition selects that arm, Z included. With an X or Z
// condition, a bit is kept when both arms have that same 0, 1, X, or Z;
// any other pair becomes X (IEEE 1364/1800 conditional operator).
// slice/concat/insert/index and === / casez / casex also preserve or inspect Z.
// Invariant (enforced by make()): v bits are 0 wherever x bits are 1,
// z is within x, and nothing is set above bit w-1.
//
// Integration with minisim2.cpp:
//   - #include "expr.hpp" and delete its Val / mk / add definitions.
//   - Sim::get(s) should return the stored Val with .w = sigs[s].w.
//   - Evaluate with: eval(expr, [&](int s){ return S.get(s); })
//   - `if (cond)` is: truth(eval(...)) == 1   (X counts as false, like Verilog)
//
// Example (cnt <= cnt + 4'd1):
//   auto e = bin(Op::Add, ref(cnt), konst(mk(1, 4)));
//   S.nba(cnt, eval(e, rd));
#pragma once
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <functional>
#include <initializer_list>
#include <deque>
#include <map>
#include <atomic>
#include <mutex>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <iostream>
#include <sys/wait.h>

// One 64-bit limb of a wide value. v/x/z use the same encoding as Val.
struct Limb {
    uint64_t v = 0, x = 0, z = 0;
    bool operator==(const Limb& o) const { return v == o.v && x == o.x && z == o.z; }
};

// The high limbs of a Val. Most values are 64 bits or less, so this is
// almost always empty, and copying an empty one must cost no more than two
// stores: a std::vector here made Val's copy constructor and assignment
// about a fifth of a -compile run. Only the operations Val uses.
// Limb arrays of up to 32 limbs (2048 bits) come from per-thread free lists:
// wide expressions build and drop many short-lived values (a concatenation
// of slices copies each operand), and malloc / free were about 13% of an
// OpenTitan -compile run. Values made on a worker thread are often dropped
// on the main one, so a list that grows past 2 * kLimbBatch hands a batch
// of kLimbBatch blocks to a shared stack (one spin lock per batch), and an
// empty list takes a batch back from it. Nothing goes back to the system.
struct LimbFree { LimbFree* next; LimbFree* batch; };   // fits in one Limb
inline constexpr uint32_t kLimbPool = 32, kLimbBatch = 256;
struct LimbLocal { LimbFree* head[kLimbPool] = {}; uint32_t n[kLimbPool] = {}; };
inline thread_local LimbLocal limbLocal_ __attribute__((tls_model("initial-exec")));
struct LimbShared {
    std::atomic<bool> lock{false};
    LimbFree* batches = nullptr;   // linked through LimbFree::batch, each kLimbBatch long
};
inline LimbShared limbShared_[kLimbPool];
inline void limbSpin(std::atomic<bool>& l) { while (l.exchange(true, std::memory_order_acquire)) while (l.load(std::memory_order_relaxed)) {} }
__attribute__((noinline)) inline LimbFree* limbRefill(uint32_t c) {
    LimbShared& sh = limbShared_[c];
    if (!sh.batches) return nullptr;   // a stale look is fine: checked again under the lock
    limbSpin(sh.lock);
    LimbFree* b = sh.batches;
    if (b) sh.batches = b->batch;
    sh.lock.store(false, std::memory_order_release);
    if (b) { limbLocal_.head[c] = b->next; limbLocal_.n[c] = kLimbBatch - 1; }
    return b;
}
__attribute__((noinline)) inline void limbSpill(uint32_t c) {
    LimbLocal& L = limbLocal_;
    LimbFree* b = L.head[c];
    LimbFree* t = b;
    for (uint32_t i = 1; i < kLimbBatch; i++) t = t->next;
    L.head[c] = t->next;
    L.n[c] -= kLimbBatch;
    t->next = nullptr;
    LimbShared& sh = limbShared_[c];
    limbSpin(sh.lock);
    b->batch = sh.batches;
    sh.batches = b;
    sh.lock.store(false, std::memory_order_release);
}
inline Limb* limbAlloc(uint32_t n) {   // uninitialized
    if (n <= kLimbPool) {
        LimbLocal& L = limbLocal_;
        const uint32_t c = n - 1;
        if (LimbFree* b = L.head[c]) { L.head[c] = b->next; L.n[c]--; return reinterpret_cast<Limb*>(b); }
        if (LimbFree* b = limbRefill(c)) return reinterpret_cast<Limb*>(b);
    }
    return static_cast<Limb*>(::operator new(sizeof(Limb) * n));
}
inline void limbRelease(Limb* p, uint32_t n) {
    if (!p) return;
    if (n <= kLimbPool) {
        LimbLocal& L = limbLocal_;
        const uint32_t c = n - 1;
        LimbFree* b = reinterpret_cast<LimbFree*>(p);
        b->next = L.head[c];
        L.head[c] = b;
        if (++L.n[c] >= 2 * kLimbBatch) limbSpill(c);
        return;
    }
    ::operator delete(p);
}

class LimbVec {
    Limb* p_ = nullptr;
    uint32_t n_ = 0;
    void copyFrom(const LimbVec& o) {
        n_ = o.n_;
        p_ = n_ ? limbAlloc(n_) : nullptr;
        for (uint32_t i = 0; i < n_; i++) p_[i] = o.p_[i];
    }
public:
    LimbVec() = default;
    LimbVec(std::initializer_list<Limb> l) : p_(l.size() ? limbAlloc((uint32_t)l.size()) : nullptr), n_((uint32_t)l.size()) {
        uint32_t i = 0;
        for (const Limb& x : l) p_[i++] = x;
    }
    LimbVec(const LimbVec& o) { if (o.n_) copyFrom(o); }
    LimbVec(LimbVec&& o) noexcept : p_(o.p_), n_(o.n_) { o.p_ = nullptr; o.n_ = 0; }
    LimbVec& operator=(const LimbVec& o) {
        if (this == &o) return *this;
        if (!n_ && !o.n_) return *this;
        if (n_ == o.n_) { for (uint32_t i = 0; i < n_; i++) p_[i] = o.p_[i]; return *this; }
        limbRelease(p_, n_);
        p_ = nullptr; n_ = 0;
        if (o.n_) copyFrom(o);
        return *this;
    }
    LimbVec& operator=(LimbVec&& o) noexcept {
        if (this != &o) { limbRelease(p_, n_); p_ = o.p_; n_ = o.n_; o.p_ = nullptr; o.n_ = 0; }
        return *this;
    }
    ~LimbVec() { limbRelease(p_, n_); }
    size_t size() const { return n_; }
    bool empty() const { return n_ == 0; }
    void clear() { limbRelease(p_, n_); p_ = nullptr; n_ = 0; }
    void resize(size_t n) {   // new limbs are zero
        if (n == n_) return;
        if (n == 0) { clear(); return; }
        Limb* q = limbAlloc((uint32_t)n);
        for (size_t i = 0; i < n; i++) q[i] = i < n_ ? p_[i] : Limb{};
        limbRelease(p_, n_);
        p_ = q; n_ = (uint32_t)n;
    }
    Limb& operator[](size_t i) { return p_[i]; }
    const Limb& operator[](size_t i) const { return p_[i]; }
    Limb* begin() { return p_; }
    Limb* end() { return p_ + n_; }
    const Limb* begin() const { return p_; }
    const Limb* end() const { return p_ + n_; }
};

struct Val {
    uint64_t v = 0, x = ~0ULL;  // default: all X. Limb 0 (bits [0,63]).
    int w = 1;
    uint64_t z = 0;             // which unknown bits are Z (subset of x)
    bool sgn = false;           // expression result is signed; not stored on a net
    bool real = false;          // v holds an IEEE double (6.12); w is 64
    bool str = false;           // v is a string id (6.16); see strPool
    LimbVec hi;                 // limbs 1.. : hi[k] is bits [64*(k+1), 64*(k+2))
    // Missing high limbs compare as 0, so a 64-bit value (empty hi) still
    // matches the way it did before hi existed.
    bool operator==(const Val& o) const {
        if (v != o.v || x != o.x || z != o.z) return false;
        size_t n = hi.size() > o.hi.size() ? hi.size() : o.hi.size();
        for (size_t i = 0; i < n; i++) {
            Limb a = i < hi.size() ? hi[i] : Limb{};
            Limb b = i < o.hi.size() ? o.hi[i] : Limb{};
            if (!(a == b)) return false;
        }
        return true;
    }
};

inline uint64_t mask(int w) { return w >= 64 ? ~0ULL : ((1ULL << w) - 1); }

// How many limbs a w-bit value occupies, and the mask of limb i.
inline int limbCount(int w) { return w <= 0 ? 1 : (w + 63) / 64; }
inline uint64_t limbMask(int w, int i) {
    int bits = w - i * 64;
    if (bits >= 64) return ~0ULL;
    if (bits <= 0) return 0;
    return (1ULL << bits) - 1;
}
// Up to 64 bits at bit pos of a 2-state value held as n words (-compile's
// fast path for a field picked at run time out of a wide vector,
// (v >> i)[k:0]: firtool's tag and valid bit tables). Bits past the end
// read 0.
inline uint64_t wext(const uint64_t* a, int n, uint64_t pos, int w) {
    const uint64_t wi = pos >> 6, sh = pos & 63;
    if (wi >= (uint64_t)n) return 0;
    uint64_t r = a[wi] >> sh;
    if (sh && wi + 1 < (uint64_t)n) r |= a[wi + 1] << (64 - sh);
    return w >= 64 ? r : r & ((1ULL << w) - 1);
}
// Bits [lo, lo+w) of (a << N), (a >> N) or (a >>> N) for a vector a of vw
// bits held in n words (bits past vw zero). kind: 0 >>, 1 <<, 2 >>> signed.
// big: the shift amount has a set bit past its low word.
inline uint64_t wshf(const uint64_t* a, int n, int vw, int kind, bool big, uint64_t N, uint64_t lo, int w) {
    const uint64_t m = w >= 64 ? ~0ULL : (1ULL << w) - 1;
    const bool sb = kind == 2 && vw > 0 && ((a[(vw - 1) >> 6] >> ((vw - 1) & 63)) & 1);
    if (big || N >= (uint64_t)vw) return sb ? m : 0;
    if (kind == 1) {
        if (N <= lo) return wext(a, n, lo - N, w);
        const uint64_t d = N - lo;
        return d >= (uint64_t)w ? 0 : (wext(a, n, 0, w - (int)d) << d) & m;
    }
    const uint64_t p = lo + N;
    uint64_t r = wext(a, n, p, w);
    if (sb) {   // source bits at vw and above read the sign
        const uint64_t v = p >= (uint64_t)vw ? 0 : (uint64_t)vw - p;
        if (v < (uint64_t)w) r |= ~((1ULL << v) - 1) & m;
    }
    return r;
}
// ---- 2-state values wider than 64 bits in compiled code (codegen fxW) ----
// N words, bits at and above the width w kept 0. The width travels in the
// generated code as a constant; these helpers take it where they need it.
template <int N> struct WV { uint64_t w[N]; };
template <int N> inline uint64_t wvTop(int w) { const int r = w - 64 * (N - 1); return r >= 64 ? ~0ULL : (1ULL << r) - 1; }
template <int N> inline WV<N> wvFix(WV<N> a, int w) { a.w[N - 1] &= wvTop<N>(w); return a; }
// From up to 64 bits: zero- or sign-extended from width fw to w.
template <int N> inline WV<N> wvFrom(uint64_t v, int fw, bool sx, int w) {
    WV<N> r{};
    const bool neg = sx && fw >= 1 && ((v >> (fw - 1)) & 1);
    if (fw < 64) v = neg ? v | ~((1ULL << fw) - 1) : v & ((1ULL << fw) - 1);
    r.w[0] = v;
    for (int i = 1; i < N; i++) r.w[i] = neg ? ~0ULL : 0;
    return wvFix(r, w);
}
// Resize from M words (width fw) to N words (width w), zero- or sign-extending.
template <int N, int M> inline WV<N> wvExt(const WV<M>& a, int fw, bool sx, int w) {
    WV<N> r{};
    const bool neg = sx && ((a.w[(fw - 1) >> 6] >> ((fw - 1) & 63)) & 1);
    for (int i = 0; i < N; i++) {
        uint64_t v = i < M ? a.w[i] : 0;
        if (neg) {
            if (i * 64 >= fw) v = ~0ULL;
            else if (i * 64 + 64 > fw) v |= ~((1ULL << (fw - i * 64)) - 1);
        }
        r.w[i] = v;
    }
    return wvFix(r, w);
}
template <int N> inline WV<N> wvAnd(const WV<N>& a, const WV<N>& b) { WV<N> r; for (int i = 0; i < N; i++) r.w[i] = a.w[i] & b.w[i]; return r; }
template <int N> inline WV<N> wvOr(const WV<N>& a, const WV<N>& b) { WV<N> r; for (int i = 0; i < N; i++) r.w[i] = a.w[i] | b.w[i]; return r; }
template <int N> inline WV<N> wvXor(const WV<N>& a, const WV<N>& b) { WV<N> r; for (int i = 0; i < N; i++) r.w[i] = a.w[i] ^ b.w[i]; return r; }
template <int N> inline WV<N> wvNot(const WV<N>& a, int w) { WV<N> r; for (int i = 0; i < N; i++) r.w[i] = ~a.w[i]; return wvFix(r, w); }
template <int N> inline WV<N> wvAdd(const WV<N>& a, const WV<N>& b, bool sub, int w) {
    WV<N> r;
    unsigned __int128 c = sub ? 1 : 0;
    for (int i = 0; i < N; i++) {
        c += (unsigned __int128)a.w[i] + (sub ? ~b.w[i] : b.w[i]);
        r.w[i] = (uint64_t)c;
        c >>= 64;
    }
    return wvFix(r, w);
}
template <int N> inline WV<N> wvMul(const WV<N>& a, const WV<N>& b, int w) {
    WV<N> r{};
    for (int i = 0; i < N; i++) {
        if (!a.w[i]) continue;
        unsigned __int128 c = 0;
        for (int j = 0; i + j < N; j++) {
            c += (unsigned __int128)a.w[i] * b.w[j] + r.w[i + j];
            r.w[i + j] = (uint64_t)c;
            c >>= 64;
        }
    }
    return wvFix(r, w);
}
template <int N> inline bool wvAny(const WV<N>& a) { uint64_t o = 0; for (int i = 0; i < N; i++) o |= a.w[i]; return o != 0; }
template <int N> inline bool wvAll(const WV<N>& a, int w) {
    for (int i = 0; i < N - 1; i++) if (a.w[i] != ~0ULL) return false;
    return a.w[N - 1] == wvTop<N>(w);
}
template <int N> inline uint64_t wvParity(const WV<N>& a) { uint64_t p = 0; for (int i = 0; i < N; i++) p ^= a.w[i]; return (uint64_t)__builtin_parityll(p); }
template <int N> inline bool wvEq(const WV<N>& a, const WV<N>& b) { uint64_t d = 0; for (int i = 0; i < N; i++) d |= a.w[i] ^ b.w[i]; return d == 0; }
// -1, 0, 1: a below, equal to, above b; signed: the top bit (w - 1) is the sign.
template <int N> inline int wvCmp(const WV<N>& a, const WV<N>& b, bool sg, int w) {
    if (sg) {
        const int t = (w - 1) >> 6, s = (w - 1) & 63;
        const bool na = (a.w[t] >> s) & 1, nb = (b.w[t] >> s) & 1;
        if (na != nb) return na ? -1 : 1;
    }
    for (int i = N - 1; i >= 0; i--) if (a.w[i] != b.w[i]) return a.w[i] < b.w[i] ? -1 : 1;
    return 0;
}
// Bits [lo, lo + w) of a (M words) as N words; past the source width they read 0.
template <int N, int M> inline WV<N> wvSlice(const WV<M>& a, int lo, int w) {
    WV<N> r;
    for (int i = 0; i < N; i++) r.w[i] = wext(a.w, M, (uint64_t)lo + 64 * (uint64_t)i, 64);
    return wvFix(r, w);
}
// Places the low pw bits of v at bit off of r (r's bits there are 0).
template <int N> inline void wvPut(WV<N>& r, int off, uint64_t v, int pw) {
    if (pw < 64) v &= (1ULL << pw) - 1;
    const int wi = off >> 6, sh = off & 63;
    if (wi < N) r.w[wi] |= v << sh;
    if (sh && sh + pw > 64 && wi + 1 < N) r.w[wi + 1] |= v >> (64 - sh);
}
template <int N, int M> inline void wvPutW(WV<N>& r, int off, const WV<M>& p, int pw) {
    for (int i = 0; i < M && i * 64 < pw; i++) wvPut(r, off + i * 64, p.w[i], pw - i * 64 < 64 ? pw - i * 64 : 64);
}
// a << n, a >> n, a >>> n (kind 0 >>, 1 <<, 2 >>> signed), width w; big: n past 2^64.
template <int N> inline WV<N> wvShift(const WV<N>& a, int kind, bool big, uint64_t n, int w) {
    WV<N> r;
    for (int i = 0; i < N; i++) {
        const int fw = 64 * i + 64 > w ? w - 64 * i : 64;
        r.w[i] = wshf(a.w, N, w, kind, big, n, 64 * (uint64_t)i, fw);
    }
    return r;
}
// As a Val of width w (2-state), for a write to a wide signal.
template <int N> inline Val wvVal(const WV<N>& a, int w, bool sg) {
    Val r{a.w[0], 0, w, 0, sg};
    if (N > 1) {
        r.hi.resize(N - 1);
        for (int i = 1; i < N; i++) r.hi[i - 1] = Limb{a.w[i], 0, 0};
    }
    return r;
}
// {0, x} << n as a w-bit Val: the low xw bits of x at bit n (2-state).
inline Val vShlField(uint64_t x, int xw, uint64_t n, int w) {
    Val r{0, 0, w, 0, false};
    const int nl = limbCount(w);
    if (nl > 1) r.hi.resize(nl - 1);
    if (xw < 64) x &= (1ULL << xw) - 1;
    if (n >= (uint64_t)w || !x) return r;
    auto put = [&](int l, uint64_t v) { if (l >= nl) return; v &= limbMask(w, l); if (l == 0) r.v |= v; else r.hi[l - 1].v |= v; };
    const int wi = (int)(n >> 6), sh = (int)(n & 63);
    put(wi, x << sh);
    if (sh && sh + xw > 64) put(wi + 1, x >> (64 - sh));
    return r;
}
template <int N> inline WV<N> wvMux(bool c, const WV<N>& a, const WV<N>& b) { return c ? a : b; }
inline uint64_t limbV(const Val& a, int i) {
    if (i <= 0) return a.v;
    return i - 1 < (int)a.hi.size() ? a.hi[i - 1].v : 0;
}
inline uint64_t limbX(const Val& a, int i) {
    if (i <= 0) return a.x;
    return i - 1 < (int)a.hi.size() ? a.hi[i - 1].x : 0;
}
// Up to 64 bits of a at bit offset off (off + w within a's width): value
// bits, and X or Z bits (compiled code's run-time selects of wide vectors).
inline uint64_t bitsV(const Val& a, uint64_t off, int w) {
    const int l = (int)(off >> 6), sh = (int)(off & 63);
    uint64_t r = limbV(a, l) >> sh;
    if (sh && sh + w > 64) r |= limbV(a, l + 1) << (64 - sh);
    return w >= 64 ? r : r & ((1ULL << w) - 1);
}
inline uint64_t bitsXZ(const Val& a, uint64_t off, int w) {
    const int l = (int)(off >> 6), sh = (int)(off & 63);
    auto xz = [&](int i) { return i <= 0 ? (a.x | a.z) : i - 1 < (int)a.hi.size() ? (a.hi[i - 1].x | a.hi[i - 1].z) : 0; };
    uint64_t r = xz(l) >> sh;
    if (sh && sh + w > 64) r |= xz(l + 1) << (64 - sh);
    return w >= 64 ? r : r & ((1ULL << w) - 1);
}
inline uint64_t limbZ(const Val& a, int i) {
    if (i <= 0) return a.z;
    return i - 1 < (int)a.hi.size() ? a.hi[i - 1].z : 0;
}
inline void setLimb(Val& a, int i, uint64_t v, uint64_t x, uint64_t z) {
    if (i <= 0) { a.v = v; a.x = x; a.z = z; return; }
    if ((int)a.hi.size() < i) a.hi.resize(i);
    a.hi[i - 1] = Limb{v, x, z};
}
// Enforce the make() invariant on every limb and drop limbs past w.
// x and z bits made 0: a 4-state value converted to a 2-state type (6.11.2).
inline Val v_to_2state(Val a) {
    a.x = 0; a.z = 0;
    for (auto& l : a.hi) { l.v &= ~l.x; l.x = 0; l.z = 0; }
    return a;
}
inline Val finish(Val a) {
    if (a.w <= 64) {
        uint64_t m = mask(a.w);
        a.x &= m;
        a.v &= m & ~a.x;
        a.z &= a.x;
        a.hi.clear();
        return a;
    }
    int n = limbCount(a.w);
    if ((int)a.hi.size() != n - 1) a.hi.resize(n - 1);
    auto apply = [](uint64_t& v, uint64_t& x, uint64_t& z, uint64_t m) {
        x &= m;
        v &= m & ~x;
        z &= x;
    };
    apply(a.v, a.x, a.z, ~0ULL);
    for (int i = 1; i < n; i++)
        apply(a.hi[i - 1].v, a.hi[i - 1].x, a.hi[i - 1].z, limbMask(a.w, i));
    return a;
}
[[gnu::noinline]] inline Val makeWide(uint64_t v, uint64_t x, int w, uint64_t z, bool sgn) {
    Val a;
    a.v = v; a.x = x; a.z = z; a.w = w; a.sgn = sgn;
    return finish(a);
}
// Always inlined: a simv built as several files otherwise kept one
// out-of-line copy for every caller (2.5% of Ibex).
[[gnu::always_inline]] inline Val make(uint64_t v, uint64_t x, int w, uint64_t z = 0, bool sgn = false) {
    if (__builtin_expect(w > 64, 0)) return makeWide(v, x, w, z, sgn);
    uint64_t m = mask(w);
    x &= m;
    v &= m & ~x;
    z &= x;
    return Val{v, x, w, z, sgn};
}
// Known 0/1 words, little-endian, no X/Z. Used for literals wider than 64 bits.
inline Val wordsToVal(int w, bool sgn, const uint64_t* p, int nwords) {
    Val a;
    a.w = w;
    a.sgn = sgn;
    int n = limbCount(w);
    if (n > 1) a.hi.resize(n - 1);
    for (int i = 0; i < n; i++) setLimb(a, i, (p && i < nwords) ? p[i] : 0, 0, 0);
    return finish(a);
}
inline bool anyX(const Val& a) {
    if (a.x) return true;
    for (const auto& h : a.hi) if (h.x) return true;
    return false;
}
inline bool anyV(const Val& a) {
    if (a.v) return true;
    for (const auto& h : a.hi) if (h.v) return true;
    return false;
}
inline bool isZero(const Val& a) { return !anyV(a); }
// 0, 1, 2 = X, 3 = Z. A bit past the stored limbs is 0.
inline int bitAt(const Val& a, int i) {
    if (i < 0) return 2;
    uint64_t m = 1ULL << (i & 63);
    uint64_t v = limbV(a, i >> 6), x = limbX(a, i >> 6), z = limbZ(a, i >> 6);
    if (z & m) return 3;
    if (x & m) return 2;
    return (v & m) ? 1 : 0;
}
inline void setBit(Val& a, int i, int t) {
    if (i < 0) return;
    int li = i >> 6;
    uint64_t m = 1ULL << (i & 63);
    uint64_t v = limbV(a, li), x = limbX(a, li), z = limbZ(a, li);
    v &= ~m; x &= ~m; z &= ~m;
    if (t == 1) v |= m;
    else if (t == 2) x |= m;
    else if (t == 3) { x |= m; z |= m; }
    setLimb(a, li, v, x, z);
}
// Copy n bits from src[srcBit] into dst[dstBit]. Bits past either value read as 0.
inline void copyBits(Val& dst, int dstBit, const Val& src, int srcBit, int n) {
    int done = 0;
    while (done < n) {
        int d = dstBit + done, s = srcBit + done;
        int dsh = d & 63, ssh = s & 63;
        int chunk = n - done;
        if (chunk > 64 - dsh) chunk = 64 - dsh;
        if (chunk > 64 - ssh) chunk = 64 - ssh;
        uint64_t sm = chunk == 64 ? ~0ULL : ((1ULL << chunk) - 1);
        uint64_t sv = (limbV(src, s >> 6) >> ssh) & sm;
        uint64_t sx = (limbX(src, s >> 6) >> ssh) & sm;
        uint64_t sz = (limbZ(src, s >> 6) >> ssh) & sm;
        uint64_t dm = sm << dsh;
        int di = d >> 6;
        setLimb(dst, di, (limbV(dst, di) & ~dm) | (sv << dsh),
                (limbX(dst, di) & ~dm) | (sx << dsh),
                (limbZ(dst, di) & ~dm) | (sz << dsh));
        done += chunk;
    }
}
// Mask to w the way set() does: drop bits past w, do not clear v under x.
// maskWidth(nv, w) == cur, without building the masked copy (a wide NBA or
// write that leaves the value as it was: most of them in a large design).
inline bool sameAsMasked(const Val& nv, const Val& cur, int w) {
    const int n = w <= 64 ? 1 : limbCount(w);
    if (n > 1 && (int)nv.hi.size() == n - 1 && (int)cur.hi.size() == n - 1) {   // the usual wide case: both sized to w
        if (nv.v != cur.v || nv.x != cur.x || nv.z != cur.z) return false;
        const Limb* a = nv.hi.begin();
        const Limb* b = cur.hi.begin();
        for (int i = 0; i < n - 2; i++)
            if (a[i].v != b[i].v || a[i].x != b[i].x || a[i].z != b[i].z) return false;
        const uint64_t m = limbMask(w, n - 1);
        return (a[n - 2].v & m) == b[n - 2].v && (a[n - 2].x & m) == b[n - 2].x && (a[n - 2].z & m) == b[n - 2].z;
    }
    for (int i = 0; i < n; i++) {
        const uint64_t m = limbMask(w, i);
        if ((limbV(nv, i) & m) != limbV(cur, i) || (limbX(nv, i) & m) != limbX(cur, i) || (limbZ(nv, i) & m) != limbZ(cur, i)) return false;
    }
    for (int i = n; i <= (int)cur.hi.size(); i++)
        if (limbV(cur, i) | limbX(cur, i) | limbZ(cur, i)) return false;
    return true;
}
inline Val maskWidth(Val nv, int w) {
    if (w <= 64) {
        uint64_t m = mask(w);
        nv.v &= m; nv.x &= m; nv.z &= m;
        nv.hi.clear();
        nv.sgn = false;
        return nv;
    }
    int n = limbCount(w);
    if ((int)nv.hi.size() != n - 1) nv.hi.resize(n - 1);
    uint64_t m = limbMask(w, n - 1);
    nv.hi[n - 2].v &= m;
    nv.hi[n - 2].x &= m;
    nv.hi[n - 2].z &= m;
    nv.w = w;
    nv.sgn = false;
    return nv;
}
// make()'s invariant across every limb. A read of a stored signal uses this.
inline Val clipRead(const Val& src, int w) {
    if (w <= 64) return make(src.v, src.x, w, src.z);
    Val a;
    a.w = w;
    const int n = limbCount(w);
    a.hi.resize((size_t)n - 1);
    a.x = src.x; a.v = src.v & ~a.x; a.z = src.z & a.x;
    const int have = std::min(n - 1, (int)src.hi.size());   // missing source limbs stay 0
    Limb* d = &a.hi[0];
    const Limb* q = have > 0 ? &src.hi[0] : nullptr;
    for (int i = 0; i < have; i++) d[i] = Limb{q[i].v & ~q[i].x, q[i].x, q[i].z & q[i].x};
    if (const uint64_t m = limbMask(w, n - 1); m != ~0ULL) {
        Limb& t = d[n - 2];
        t.x &= m; t.v &= m; t.z &= m;
    }
    return a;
}
// v_slice(clipRead(a, ...), hi, lo) for a constant slice of at most 64 bits
// inside a stored wide signal: read in place, without copying the whole
// value twice (compiled code's struct field reads, a TL-UL port's a_address).
// Bit i to bit 63 - i (msim -compile: a bit-reversing always_comb loop as one word).
inline uint64_t msimRev64(uint64_t x) {
    x = __builtin_bswap64(x);
    x = ((x >> 4) & 0x0f0f0f0f0f0f0f0fULL) | ((x & 0x0f0f0f0f0f0f0f0fULL) << 4);
    x = ((x >> 2) & 0x3333333333333333ULL) | ((x & 0x3333333333333333ULL) << 2);
    return ((x >> 1) & 0x5555555555555555ULL) | ((x & 0x5555555555555555ULL) << 1);
}
inline Val sliceOf(const Val& a, int hi, int lo) {
    const int w = hi - lo + 1, l0 = lo >> 6, sh = lo & 63;
    uint64_t v = limbV(a, l0) >> sh, x = limbX(a, l0) >> sh, z = limbZ(a, l0) >> sh;
    if (sh && sh + w > 64) {
        v |= limbV(a, l0 + 1) << (64 - sh);
        x |= limbX(a, l0 + 1) << (64 - sh);
        z |= limbZ(a, l0 + 1) << (64 - sh);
    }
    return make(v & ~x, x, w, z & x);   // clipRead's invariant
}
// Widen or truncate. signFill replicates bit (a.w-1) into the new high bits,
// including when that bit is X or Z. Truncation keeps the low bits.
inline Val v_slice(Val a, int hi, int lo);
inline Val v_resize(Val a, int w, bool signFill) {
    if (w == a.w) return a;
    if (a.w <= 64 && w <= 64) {
        if (w < a.w) return make(a.v, a.x, w, a.z);
        if (!signFill) return make(a.v, a.x, w, a.z);
        uint64_t sb = 1ULL << (a.w - 1);
        uint64_t hi = mask(w) & ~mask(a.w);
        return make(a.v | ((a.v & sb) ? hi : 0), a.x | ((a.x & sb) ? hi : 0), w,
                    a.z | ((a.z & sb) ? hi : 0));
    }
    if (w < a.w) {
        Val r = v_slice(a, w - 1, 0);
        r.sgn = a.sgn;
        return r;
    }
    Val r = a;
    r.w = w;
    if (limbCount(w) > 1 && (int)r.hi.size() < limbCount(w) - 1) r.hi.resize(limbCount(w) - 1);
    if (!signFill) return finish(r);
    int sb = a.w > 0 ? bitAt(a, a.w - 1) : 0;
    r = finish(r);
    for (int i = a.w; i < w; i++) setBit(r, i, sb);
    r.sgn = a.sgn;
    return finish(r);
}
// Signed iff both operands are. Extend both to that common width first.
inline void align_signed(Val& a, Val& b) {
    bool s = a.sgn && b.sgn;
    int w = a.w > b.w ? a.w : b.w;
    a = v_resize(a, w, s);
    b = v_resize(b, w, s);
    a.sgn = b.sgn = s;
}
// Signed compare of two w-bit patterns. Same sign bit: unsigned order matches.
inline int scmp(uint64_t a, uint64_t b, int w) {
    uint64_t sign = 1ULL << (w >= 64 ? 63 : w - 1);
    bool as = a & sign, bs = b & sign;
    if (as != bs) return as ? -1 : 1;
    if (a == b) return 0;
    return a < b ? -1 : 1;
}
inline Val mk(uint64_t v, int w = 1) { return make(v, 0, w); }
inline Val allx(int w) {
    if (w <= 64) return make(0, ~0ULL, w);
    Val a;
    a.w = w;
    a.x = ~0ULL;
    a.hi.resize(limbCount(w) - 1);
    for (int i = 1; i < limbCount(w); i++) a.hi[i - 1].x = limbMask(w, i);
    return a;
}
inline Val allz(int w) {
    if (w <= 64) return make(0, ~0ULL, w, ~0ULL);
    Val a = allx(w);
    a.z = a.x;
    for (auto& h : a.hi) h.z = h.x;
    return a;
}
// Every bit 1. Pullup of a wide net, and a sized all-ones literal built by hand.
inline Val v_ones(int w) {
    if (w <= 64) return mk(mask(w), w);
    Val a;
    a.w = w;
    a.v = ~0ULL;
    a.x = 0;
    a.z = 0;
    a.hi.resize(limbCount(w) - 1);
    for (int i = 1; i < limbCount(w); i++) a.hi[i - 1].v = limbMask(w, i);
    return a;
}
inline Val xfill(int w, bool sgn = false) { Val a = allx(w); a.sgn = sgn; return a; }
inline int wmax(const Val& a, const Val& b) { return a.w > b.w ? a.w : b.w; }

// 0, 1, or 2 (= X). v is already 0 under X bits, so a known 1 in any limb is true.
[[gnu::noinline]] inline int truthWide(const Val& a) {
    for (const auto& h : a.hi) if (h.v) return 1;
    if (a.x) return 2;
    for (const auto& h : a.hi) if (h.x) return 2;
    return 0;
}
// Always inline: compiled conditions call it everywhere, and a large design
// built at -O1 would otherwise call it out of line.
[[gnu::always_inline]] inline int truth(const Val& a) {
    if (a.v) return 1;
    if (__builtin_expect(a.hi.empty(), 1)) return a.x ? 2 : 0;
    return truthWide(a);
}
inline Val from_truth(int t) { return t == 2 ? allx(1) : mk(t, 1); }

// ---- bitwise (X-aware: 0&X=0, 1|X=1) ----
// One limb of AND/OR/XOR. `kind` 0 and, 1 or, 2 xor. Result z is 0.
inline void bitPlane(uint64_t av, uint64_t ax, uint64_t bv, uint64_t bx, int kind,
                     uint64_t& vv, uint64_t& xx) {
    if (kind == 0) {
        uint64_t a0 = ~ax & ~av, b0 = ~bx & ~bv;
        vv = av & bv;
        xx = (ax | bx) & ~(a0 | b0);
    } else if (kind == 1) {
        vv = av | bv;
        xx = (ax | bx) & ~vv;
    } else {
        vv = av ^ bv;
        xx = ax | bx;
    }
}
inline Val v_bitwise(Val a, Val b, int kind) {
    if (a.w <= 64 && b.w <= 64 && a.hi.empty() && b.hi.empty()) {
        uint64_t vv, xx;
        bitPlane(a.v, a.x, b.v, b.x, kind, vv, xx);
        return make(vv, xx, wmax(a, b), 0, a.sgn && b.sgn);
    }
    int w = wmax(a, b);
    Val r;
    r.w = w;
    r.sgn = a.sgn && b.sgn;
    int n = limbCount(w);
    if (n > 1) r.hi.resize(n - 1);
    for (int i = 0; i < n; i++) {
        uint64_t vv, xx;
        bitPlane(limbV(a, i), limbX(a, i), limbV(b, i), limbX(b, i), kind, vv, xx);
        setLimb(r, i, vv, xx, 0);
    }
    return finish(r);
}
inline Val v_and(Val a, Val b) { return v_bitwise(a, b, 0); }
inline Val v_or(Val a, Val b) { return v_bitwise(a, b, 1); }
inline Val v_xor(Val a, Val b) { return v_bitwise(a, b, 2); }
inline Val v_not(Val a) {
    if (a.w <= 64 && a.hi.empty()) return make(~a.v, a.x, a.w, 0, a.sgn);
    Val r = a;
    r.v = ~a.v; r.z = 0;
    for (size_t i = 0; i < a.hi.size(); i++) { r.hi[i].v = ~a.hi[i].v; r.hi[i].z = 0; }
    return finish(r);
}

// ---- arithmetic: any X input -> all-X result ----
// Both signed: sign-extend to the wider operand, result stays signed.
// Either unsigned: zero-extend, result is unsigned. Two's-complement
// add/sub/mul then matches an unsigned op on those extended bits.
// sub: a + ~b + 1. The bits of ~b above the width do not feed back into
// the bits that finish() keeps.
inline Val addWide(const Val& a, const Val& b, bool sub) {
    int n = limbCount(a.w);
    Val r;
    r.w = a.w;
    r.sgn = a.sgn;
    if (n > 1) r.hi.resize(n - 1);
    uint64_t carry = sub ? 1 : 0;
    for (int i = 0; i < n; i++) {
        uint64_t bv = limbV(b, i);
        if (sub) bv = ~bv;
        unsigned __int128 s = (unsigned __int128)limbV(a, i) + bv + carry;
        setLimb(r, i, (uint64_t)s, 0, 0);
        carry = (uint64_t)(s >> 64);
    }
    return finish(r);
}
inline Val mulWide(const Val& a, const Val& b) {
    int n = limbCount(a.w);
    std::vector<uint64_t> acc(n, 0);
    for (int i = 0; i < n; i++) {
        unsigned __int128 carry = 0;
        for (int j = 0; j < n - i; j++) {
            unsigned __int128 s = (unsigned __int128)acc[i + j] +
                                  (unsigned __int128)limbV(a, i) * limbV(b, j) + carry;
            acc[i + j] = (uint64_t)s;
            carry = s >> 64;
        }
    }
    Val r;
    r.w = a.w;
    r.sgn = a.sgn;
    if (n > 1) r.hi.resize(n - 1);
    for (int i = 0; i < n; i++) setLimb(r, i, acc[i], 0, 0);
    return finish(r);
}
inline Val v_add(Val a, Val b) {
    align_signed(a, b);
    if (a.x || b.x || anyX(a) || anyX(b)) return xfill(a.w, a.sgn);
    if (a.w <= 64) return make(a.v + b.v, 0, a.w, 0, a.sgn);
    return addWide(a, b, false);
}
inline Val v_sub(Val a, Val b) {
    align_signed(a, b);
    if (a.x || b.x || anyX(a) || anyX(b)) return xfill(a.w, a.sgn);
    if (a.w <= 64) return make(a.v - b.v, 0, a.w, 0, a.sgn);
    return addWide(a, b, true);
}
inline Val v_mul(Val a, Val b) {
    align_signed(a, b);
    if (a.x || b.x || anyX(a) || anyX(b)) return xfill(a.w, a.sgn);
    if (a.w <= 64) return make(a.v * b.v, 0, a.w, 0, a.sgn);
    return mulWide(a, b);
}
// Negate a w-bit pattern. The minimum negative value has magnitude 2^(w-1),
// which fits in uint64_t through 64 bits. Negating that pattern with a
// signed integer is undefined at 64 bits, so the magnitude stays unsigned.
inline uint64_t neg_w(uint64_t v, int w) { return (0 - v) & mask(w); }
inline Val negVal(const Val& a) {
    if (a.w <= 64 && a.hi.empty()) return make(neg_w(a.v, a.w), 0, a.w, 0, a.sgn);
    Val z = make(0, 0, a.w, 0, a.sgn);
    return addWide(z, a, true);
}
inline int cmpMag(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
    for (int i = (int)a.size() - 1; i >= 0; i--) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}
inline void subMag(std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
    uint64_t br = 0;
    for (size_t i = 0; i < a.size(); i++) {
        unsigned __int128 aa = a[i];
        unsigned __int128 bb = (unsigned __int128)b[i] + br;
        if (aa < bb) {
            a[i] = (uint64_t)(aa + ((unsigned __int128)1 << 64) - bb);
            br = 1;
        } else {
            a[i] = (uint64_t)(aa - bb);
            br = 0;
        }
    }
}
// Restoring division of two w-bit magnitudes. Remainder has one extra limb
// so a left shift at a multiple of 64 bits does not lose the top bit.
inline void divMag(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b, int w,
                   std::vector<uint64_t>& q, std::vector<uint64_t>& r) {
    int n = (int)a.size();
    q.assign(n, 0);
    std::vector<uint64_t> rem(n + 1, 0), divs(n + 1, 0);
    for (int i = 0; i < n; i++) divs[i] = i < (int)b.size() ? b[i] : 0;
    for (int i = w - 1; i >= 0; i--) {
        uint64_t c = 0;
        for (int k = 0; k <= n; k++) {
            uint64_t nc = rem[k] >> 63;
            rem[k] = (rem[k] << 1) | c;
            c = nc;
        }
        if ((a[i >> 6] >> (i & 63)) & 1) rem[0] |= 1;
        if (cmpMag(rem, divs) >= 0) {
            subMag(rem, divs);
            q[i >> 6] |= 1ULL << (i & 63);
        }
    }
    r.assign(rem.begin(), rem.begin() + n);
    uint64_t m = limbMask(w, n - 1);
    q[n - 1] &= m;
    r[n - 1] &= m;
}
inline std::vector<uint64_t> magOf(const Val& a) {
    int n = limbCount(a.w);
    std::vector<uint64_t> m(n);
    for (int i = 0; i < n; i++) m[i] = limbV(a, i) & limbMask(a.w, i);
    return m;
}
inline Val fromMag(const std::vector<uint64_t>& m, int w, bool sgn) {
    Val a;
    a.w = w;
    a.sgn = sgn;
    int n = limbCount(w);
    if (n > 1) a.hi.resize(n - 1);
    for (int i = 0; i < n; i++) setLimb(a, i, i < (int)m.size() ? m[i] : 0, 0, 0);
    return finish(a);
}
inline Val v_divmod(Val a, Val b, bool rem) {
    align_signed(a, b);
    if (a.x || b.x || anyX(a) || anyX(b) || isZero(b)) return xfill(a.w, a.sgn);
    if (a.w <= 64) {
        uint64_t av = a.v, bv = b.v;
        bool nq = false, nr = false;
        if (a.sgn) {
            uint64_t sign = 1ULL << (a.w >= 64 ? 63 : a.w - 1);
            if (av & sign) { av = neg_w(av, a.w); nq = nr = true; }
            if (bv & sign) { bv = neg_w(bv, a.w); nq = !nq; }
        }
        uint64_t bits = rem ? av % bv : av / bv;
        if (rem ? nr : nq) bits = neg_w(bits, a.w);
        return make(bits, 0, a.w, 0, a.sgn);
    }
    bool nq = false, nr = false;
    Val av = a, bv = b;
    if (a.sgn) {
        if (bitAt(a, a.w - 1) == 1) { av = negVal(a); nq = nr = true; }
        if (bitAt(b, b.w - 1) == 1) { bv = negVal(b); nq = !nq; }
    }
    std::vector<uint64_t> q, r;
    divMag(magOf(av), magOf(bv), a.w, q, r);
    Val out = fromMag(rem ? r : q, a.w, a.sgn);
    if (rem ? nr : nq) out = negVal(out);
    out.sgn = a.sgn;
    return out;
}
inline Val v_div(Val a, Val b) { return v_divmod(a, b, false); }
inline Val v_mod(Val a, Val b) { return v_divmod(a, b, true); }

// ---- comparison (1-bit result) ----
inline bool sameBits(const Val& a, const Val& b) {
    if (a.v != b.v || a.x != b.x || a.z != b.z) return false;
    size_t n = a.hi.size() > b.hi.size() ? a.hi.size() : b.hi.size();
    for (size_t i = 0; i < n; i++) {
        Limb A = i < a.hi.size() ? a.hi[i] : Limb{};
        Limb B = i < b.hi.size() ? b.hi[i] : Limb{};
        if (!(A == B)) return false;
    }
    return true;
}
inline Val v_eq(Val a, Val b) {
    align_signed(a, b);  // sign-extend only when both sides are signed
    if (a.w <= 64 && a.hi.empty() && b.hi.empty()) {
        if ((a.v ^ b.v) & ~a.x & ~b.x) return mk(0);  // a known bit differs
        return (a.x || b.x) ? allx(1) : mk(1);
    }
    bool xz = false;
    int n = limbCount(a.w);
    for (int i = 0; i < n; i++) {
        uint64_t m = limbMask(a.w, i);
        uint64_t av = limbV(a, i), ax = limbX(a, i), bv = limbV(b, i), bx = limbX(b, i);
        if (((av ^ bv) & ~ax & ~bx) & m) return mk(0);
        if ((ax | bx) & m) xz = true;
    }
    return xz ? allx(1) : mk(1);
}
inline Val v_ne(Val a, Val b) { Val e = v_eq(a, b); return e.x ? e : mk(!e.v); }
inline Val v_case_eq(Val a, Val b) { return mk(sameBits(a, b)); }
// casez: Z bits on either side are wildcards. casex: X and Z bits are wildcards.
// Remaining bits compare exactly (an X outside the wildcards must match X).
inline Val v_case_wild(Val a, Val b, bool casex) {
    if (a.w <= 64 && b.w <= 64 && a.hi.empty() && b.hi.empty()) {
        if (casex) {
            uint64_t care = ~(a.x | b.x);
            return mk(((a.v ^ b.v) & care) == 0);
        }
        uint64_t care = ~(a.z | b.z);
        return mk((((a.v ^ b.v) | (a.x ^ b.x)) & care) == 0);
    }
    int w = a.w > b.w ? a.w : b.w;
    int n = limbCount(w);
    for (int i = 0; i < n; i++) {
        uint64_t m = limbMask(w, i);
        uint64_t av = limbV(a, i), ax = limbX(a, i), az = limbZ(a, i);
        uint64_t bv = limbV(b, i), bx = limbX(b, i), bz = limbZ(b, i);
        uint64_t care = casex ? ~(ax | bx) : ~(az | bz);
        uint64_t diff = casex ? (av ^ bv) : ((av ^ bv) | (ax ^ bx));
        if ((diff & care) & m) return mk(0);
    }
    return mk(1);
}
inline Val v_casez_eq(Val a, Val b) { return v_case_wild(a, b, false); }
inline Val v_casex_eq(Val a, Val b) { return v_case_wild(a, b, true); }
inline double v_real(const Val& a) {
    if (a.real) {
        double d;
        std::memcpy(&d, &a.v, 8);
        return d;
    }
    // an integer used as a real. X and Z bits count as 0.
    if (a.w <= 64 && a.hi.empty()) {
        uint64_t v = a.v & ~a.x;
        if (a.sgn && a.w < 64 && a.w > 0 && ((v >> (a.w - 1)) & 1)) v |= ~mask(a.w);
        return a.sgn ? (double)(int64_t)v : (double)v;
    }
    int n = limbCount(a.w);
    std::vector<uint64_t> m(n);
    for (int i = 0; i < n; i++) m[i] = (limbV(a, i) & ~limbX(a, i)) & limbMask(a.w, i);
    bool neg = false;
    if (a.sgn && a.w > 0 && ((m[n - 1] >> ((a.w - 1) & 63)) & 1)) {
        neg = true;
        uint64_t c = 1;
        for (int i = 0; i < n; i++) {
            unsigned __int128 s = (unsigned __int128)(~m[i]) + c;
            m[i] = (uint64_t)s;
            c = (uint64_t)(s >> 64);
        }
        m[n - 1] &= limbMask(a.w, n - 1);
    }
    double acc = 0, scale = 1;
    for (int i = 0; i < n; i++) {
        acc += (double)m[i] * scale;
        scale *= 18446744073709551616.0;
    }
    return neg ? -acc : acc;
}
inline Val mkreal(double d) {
    Val r;
    std::memcpy(&r.v, &d, 8);
    r.x = 0; r.z = 0; r.w = 64; r.real = true;
    return r;
}
// Real to integer (6.12.1): round to nearest, ties away from zero.
inline Val v_rtoi(const Val& a, int w, bool sgn, bool trunc) {
    double d = v_real(a);
    if (std::isnan(d)) return allx(w);
    double r = trunc ? std::trunc(d) : std::round(d);
    if (w <= 64) {
        // the low w bits of the rounded value, also when it does not fit in
        // 64 bits (6.12.2: the integer is truncated to the target's size)
        uint64_t bits;
        if (std::fabs(r) < 9223372036854775808.0) bits = (uint64_t)(int64_t)r;
        else if (!std::isfinite(r)) bits = 0;
        else {
            bits = (uint64_t)std::fmod(std::fabs(r), 18446744073709551616.0);
            if (r < 0) bits = ~bits + 1;
        }
        Val v = make(bits, 0, w);
        v.sgn = sgn;
        return v;
    }
    bool neg = r < 0;
    double mag = neg ? -r : r;
    Val out = make(0, 0, w, 0, sgn);
    if (!std::isfinite(mag)) return out;
    int n = limbCount(w);
    for (int i = 0; i < n && mag >= 1; i++) {
        double chunk = std::fmod(mag, 18446744073709551616.0);
        setLimb(out, i, (uint64_t)chunk, 0, 0);
        mag = std::floor(mag / 18446744073709551616.0);
    }
    out = finish(out);
    out.sgn = sgn;
    if (neg) out = negVal(out);
    out.sgn = sgn;
    return out;
}
enum MathFn { M_LN, M_LOG10, M_EXP, M_SQRT, M_POW, M_FLOOR, M_CEIL, M_SIN, M_COS, M_TAN, M_ASIN, M_ACOS,
              M_ATAN, M_ATAN2, M_HYPOT, M_SINH, M_COSH, M_TANH, M_ASINH, M_ACOSH, M_ATANH,
              M_F32 };   // M_F32: round to shortreal (6.12), not a user function
inline double mathFn(int f, double a, double b) {
    switch (f) {
        case M_LN: return std::log(a);       case M_LOG10: return std::log10(a);
        case M_EXP: return std::exp(a);      case M_SQRT: return std::sqrt(a);
        case M_POW: return std::pow(a, b);   case M_FLOOR: return std::floor(a);
        case M_CEIL: return std::ceil(a);    case M_SIN: return std::sin(a);
        case M_COS: return std::cos(a);      case M_TAN: return std::tan(a);
        case M_ASIN: return std::asin(a);    case M_ACOS: return std::acos(a);
        case M_ATAN: return std::atan(a);    case M_ATAN2: return std::atan2(a, b);
        case M_HYPOT: return std::hypot(a, b); case M_SINH: return std::sinh(a);
        case M_COSH: return std::cosh(a);    case M_TANH: return std::tanh(a);
        case M_ASINH: return std::asinh(a);  case M_ACOSH: return std::acosh(a);
        case M_ATANH: return std::atanh(a);
        case M_F32: return (double)(float)a;
    }
    return 0;
}
struct StrPool {
    std::vector<std::string> text{""};
    std::unordered_map<std::string, uint64_t> id{{"", 0}};
    uint64_t of(const std::string& s) {
        auto [it, fresh] = id.try_emplace(s, text.size());
        if (fresh) text.push_back(s);
        return it->second;
    }
};
inline StrPool& strPool() { static StrPool p; return p; }
inline Val mkstr(const std::string& s) {
    Val r = make(strPool().of(s), 0, 64);
    r.str = true;
    return r;
}
inline const std::string& v_str(const Val& a) {
    static const std::string empty;
    if (!a.str || a.x || a.v >= strPool().text.size()) return empty;
    return strPool().text[a.v];
}
inline std::string bytesToStr(const Val& a) {   // integral to string: 0 bytes dropped
    std::string s;
    for (int b = (a.w + 7) / 8 - 1; b >= 0; b--) {
        unsigned char c = 0;
        if (a.w <= 64) c = (unsigned char)(((a.v & ~a.x) >> (8 * b)) & 0xff);
        else for (int k = 0; k < 8; k++) if (bitAt(a, 8 * b + k) == 1) c |= (unsigned char)(1u << k);
        if (c) s += (char)c;
    }
    return s;
}
// Decimal magnitude of a known value. A single word uses the host conversion.
inline std::string uToDec(const Val& a) {
    if (a.w <= 64 && a.hi.empty()) return std::to_string(a.v & mask(a.w));
    int n = limbCount(a.w);
    std::vector<uint64_t> d(n);
    bool z = true;
    for (int i = 0; i < n; i++) {
        d[i] = limbV(a, i) & limbMask(a.w, i);
        if (d[i]) z = false;
    }
    if (z) return "0";
    std::string s;
    for (;;) {
        bool az = true;
        for (uint64_t x : d) if (x) { az = false; break; }
        if (az) break;
        uint64_t rem = 0;
        for (int i = n - 1; i >= 0; i--) {
            unsigned __int128 cur = ((unsigned __int128)rem << 64) | d[i];
            d[i] = (uint64_t)(cur / 10);
            rem = (uint64_t)(cur % 10);
        }
        s.push_back(char('0' + rem));
    }
    for (size_t i = 0; i < s.size() / 2; i++) {
        char t = s[i];
        s[i] = s[s.size() - 1 - i];
        s[s.size() - 1 - i] = t;
    }
    return s;
}
inline void countXZ(const Val& a, int& nx, int& nz) {
    nx = nz = 0;
    if (a.w <= 0) return;
    for (int i = 0; i < limbCount(a.w); i++) {
        uint64_t m = limbMask(a.w, i);
        uint64_t x = limbX(a, i) & m, z = limbZ(a, i) & m;
        nz += __builtin_popcountll(z);
        nx += __builtin_popcountll(x & ~z);
    }
}
// A delay. X/Z is 0. A magnitude past 64 bits saturates.
inline uint64_t v_time(const Val& v) {
    if (v.x) return 0;
    for (const auto& h : v.hi) if (h.x) return 0;
    for (const auto& h : v.hi) if (h.v) return ~0ULL;
    return v.v;
}
enum StrFn { S_LEN, S_GETC, S_TOUPPER, S_TOLOWER, S_COMPARE, S_ICOMPARE, S_SUBSTR, S_ATOI, S_ATOHEX,
             S_ATOOCT, S_ATOBIN, S_ATOREAL, S_PUTC, S_ITOA, S_HEXTOA, S_OCTTOA, S_BINTOA, S_REALTOA };
// The hook $sformatf uses: the kernel's format engine (set by the kernel).
using Reader = std::function<Val(int)>;
struct Expr;
using E = std::shared_ptr<Expr>;
inline std::string (*g_sformat)(const std::string&, const std::vector<E>&, const Reader&) = nullptr;
// The contents of every dynamic container, by handle signal. A change bumps
// the handle's value, so a process waiting on the container wakes.
inline int64_t v_to_i64(Val v);
struct DynKey {
    int64_t i = 0;     // integral key (unsigned keys have the top bit flipped, so order holds)
    std::string s;     // string key
    bool operator<(const DynKey& o) const { return s != o.s ? s < o.s : i < o.i; }
};
// str.atoreal() (6.16.10): the longest prefix that reads as a real constant
// (5.7.2), whose digits may have underscores after the first; 0 when there
// are no digits. Leading white space and a sign are accepted.
inline double atorealOf(const std::string& s) {
    size_t i = 0;
    std::string t;
    while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) t += s[i++];
    auto digits = [&] {   // digits, then digits or underscores
        size_t n = 0;
        while (i < s.size() && (std::isdigit((unsigned char)s[i]) || (n && s[i] == '_'))) {
            if (s[i] != '_') t += s[i];
            i++, n++;
        }
        return n;
    };
    if (!digits()) return 0;
    if (i + 1 < s.size() && s[i] == '.' && std::isdigit((unsigned char)s[i + 1])) { t += s[i++]; digits(); }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        size_t save = i, len = t.size();
        t += 'e';
        i++;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) t += s[i++];
        if (!digits()) { i = save; t.resize(len); }
    }
    return std::strtod(t.c_str(), nullptr);
}
struct DynObj {
    int kind = 0;               // 0 dynamic array, 1 queue, 2 associative array
    std::vector<Val> vec;
    std::map<DynKey, Val> map;
    Val dflt;                   // what a missing element reads as
    Val typeDflt;               // dflt before a '{default: v} replaced it (7.9.11)
    bool userDflt = false;      // dflt comes from a '{default: v}
    std::shared_ptr<DynObj> elem;   // elements that are containers: their empty shape (an element holds the id)
    int64_t bound = -1;         // queue [$:N]: at most N + 1 elements
    bool strKey = false;        // associative: string index
    bool wideKey = false;       // associative: an integral index wider than 64 bits, kept as big-endian bytes in DynKey::s
    int keyW = 64;
    bool keySgn = true;
    DynKey key(const Val& k) const {
        DynKey d;
        if (strKey) {   // a signal holds a string as its pool id, without the flag
            Val t = k;
            t.str = true;
            d.s = v_str(t);
            return d;
        }
        if (wideKey) {
            Val t = v_resize(k, keyW, false);
            for (int b = (keyW + 7) / 8 - 1; b >= 0; b--) {
                unsigned char c = 0;
                for (int j = 0; j < 8 && 8 * b + j < keyW; j++) if (bitAt(t, 8 * b + j) == 1) c |= (unsigned char)(1u << j);
                d.s += (char)c;
            }
            return d;
        }
        uint64_t u = k.v & ~k.x & mask(keyW);
        if (keySgn && keyW < 64 && ((u >> (keyW - 1)) & 1)) u |= ~mask(keyW);
        d.i = keySgn ? (int64_t)u : (int64_t)(u ^ (1ULL << 63));
        return d;
    }
    Val keyVal(const DynKey& d) const {
        if (strKey) return mkstr(d.s);
        if (wideKey) {
            Val v = make(0, 0, keyW);
            int nb = (int)d.s.size();
            for (int i = 0; i < nb; i++) {
                int b = nb - 1 - i;
                unsigned char c = (unsigned char)d.s[(size_t)i];
                for (int j = 0; j < 8 && 8 * b + j < keyW; j++) if ((c >> j) & 1) setBit(v, 8 * b + j, 1);
            }
            return finish(v);
        }
        uint64_t u = keySgn ? (uint64_t)d.i : ((uint64_t)d.i ^ (1ULL << 63));
        Val v = make(u, 0, keyW);
        v.sgn = keySgn;
        return v;
    }
    size_t size() const { return kind == 2 ? map.size() : vec.size(); }
    Val get(const Val& k) const {
        if (kind == 2) {
            if (k.x && !strKey) return dflt;
            auto it = map.find(key(k));
            return it == map.end() ? dflt : it->second;
        }
        if (k.x) return dflt;
        int64_t i = v_to_i64(k);
        if (i < 0 || i >= (int64_t)vec.size()) return dflt;
        return vec[(size_t)i];
    }
};
inline std::unordered_map<int, DynObj>& dynStore() { static std::unordered_map<int, DynObj> m; return m; }
inline int ucmp(const Val& a, const Val& b) {
    int n = limbCount(a.w > b.w ? a.w : b.w);
    for (int i = n - 1; i >= 0; i--) {
        uint64_t av = limbV(a, i) & limbMask(a.w, i);
        uint64_t bv = limbV(b, i) & limbMask(b.w, i);
        if (av != bv) return av < bv ? -1 : 1;
    }
    return 0;
}
inline int scmpWide(const Val& a, const Val& b) {
    int as = bitAt(a, a.w - 1) == 1, bs = bitAt(b, b.w - 1) == 1;
    if (as != bs) return as ? -1 : 1;
    return ucmp(a, b);
}
inline Val v_wild_eq(Val a, Val b) {
    align_signed(a, b);
    if (a.w <= 64 && a.hi.empty() && b.hi.empty()) {
        uint64_t care = ~b.x;
        if ((a.v ^ b.v) & ~a.x & care) return mk(0);
        return (a.x & care) ? allx(1) : mk(1);
    }
    bool xz = false;
    int n = limbCount(a.w);
    for (int i = 0; i < n; i++) {
        uint64_t m = limbMask(a.w, i);
        uint64_t av = limbV(a, i), ax = limbX(a, i), bv = limbV(b, i), bx = limbX(b, i);
        uint64_t care = ~bx & m;
        if ((av ^ bv) & ~ax & care) return mk(0);
        if (ax & care) xz = true;
    }
    return xz ? allx(1) : mk(1);
}
inline Val v_lt(Val a, Val b) {
    align_signed(a, b);
    if (a.x || b.x || anyX(a) || anyX(b)) return allx(1);
    if (a.w <= 64) {
        if (a.sgn) return mk(scmp(a.v, b.v, a.w) < 0);
        return mk(a.v < b.v);
    }
    if (a.sgn) return mk(scmpWide(a, b) < 0);
    return mk(ucmp(a, b) < 0);
}
inline Val v_le(Val a, Val b) {
    align_signed(a, b);
    if (a.x || b.x || anyX(a) || anyX(b)) return allx(1);
    if (a.w <= 64) {
        if (a.sgn) return mk(scmp(a.v, b.v, a.w) <= 0);
        return mk(a.v <= b.v);
    }
    if (a.sgn) return mk(scmpWide(a, b) <= 0);
    return mk(ucmp(a, b) <= 0);
}
inline Val v_gt(Val a, Val b) { return v_lt(b, a); }
inline Val v_ge(Val a, Val b) { return v_le(b, a); }

// Logical << / >>. Vacated bits are 0. Z that remains in range stays Z.
// Any X or Z in the count (z is part of x) -> all X. The result keeps the
// left operand's signedness so a later widen can sign-extend it.
// v_asr (>>>) sign-fills when the left operand is signed, else it is v_shr.
// A count with a limb above bit 63 set is at least 2^64, which is past any
// width that fits in an int, so the shifted word is all vacated bits.
inline bool shiftUnknown(const Val& n) {
    if (n.x) return true;
    for (const auto& h : n.hi) if (h.x) return true;
    return false;
}
inline bool shiftHuge(const Val& n) {
    for (const auto& h : n.hi) if (h.v) return true;
    return false;
}
inline Val shlBits(const Val& a, int sh) {
    if (sh <= 0) return a;
    if (sh >= a.w) return make(0, 0, a.w, 0, a.sgn);
    Val r = make(0, 0, a.w, 0, a.sgn);
    copyBits(r, sh, a, 0, a.w - sh);
    r.sgn = a.sgn;
    return finish(r);
}
inline Val shrBits(const Val& a, int sh) {
    if (sh <= 0) return a;
    if (sh >= a.w) return make(0, 0, a.w, 0, a.sgn);
    Val r = make(0, 0, a.w, 0, a.sgn);
    copyBits(r, 0, a, sh, a.w - sh);
    r.sgn = a.sgn;
    return finish(r);
}
inline Val v_shl(Val a, Val n) {
    if (shiftUnknown(n)) return xfill(a.w, a.sgn);
    if (!shiftHuge(n) && a.w <= 64 && a.hi.empty()) {
        if (n.v >= 64) return make(0, 0, a.w, 0, a.sgn);
        return make(a.v << n.v, a.x << n.v, a.w, a.z << n.v, a.sgn);
    }
    if (shiftHuge(n) || n.v >= (uint64_t)a.w) return make(0, 0, a.w, 0, a.sgn);
    return shlBits(a, (int)n.v);
}
inline Val v_shr(Val a, Val n) {
    if (shiftUnknown(n)) return xfill(a.w, a.sgn);
    if (!shiftHuge(n) && a.w <= 64 && a.hi.empty()) {
        if (n.v >= 64) return make(0, 0, a.w, 0, a.sgn);
        return make(a.v >> n.v, a.x >> n.v, a.w, a.z >> n.v, a.sgn);
    }
    if (shiftHuge(n) || n.v >= (uint64_t)a.w) return make(0, 0, a.w, 0, a.sgn);
    return shrBits(a, (int)n.v);
}
inline Val v_asr(Val a, Val n) {
    if (!a.sgn) return v_shr(a, n);
    if (shiftUnknown(n)) return xfill(a.w, true);
    if (!shiftHuge(n) && a.w <= 64 && a.hi.empty()) {
        if (n.v == 0) return a;
        uint64_t sb = 1ULL << (a.w - 1);
        uint64_t m = mask(a.w);
        if (n.v >= (uint64_t)a.w) {
            return make((a.v & sb) ? m : 0, (a.x & sb) ? m : 0, a.w, (a.z & sb) ? m : 0, true);
        }
        Val r = v_shr(a, n);
        uint64_t vac = mask((int)n.v) << (a.w - (int)n.v);
        return make(r.v | ((a.v & sb) ? vac : 0), r.x | ((a.x & sb) ? vac : 0), a.w,
                    r.z | ((a.z & sb) ? vac : 0), true);
    }
    int sh = (shiftHuge(n) || n.v >= (uint64_t)a.w) ? a.w : (int)n.v;
    if (sh == 0) return a;
    int sb = a.w > 0 ? bitAt(a, a.w - 1) : 0;
    Val r = sh >= a.w ? make(0, 0, a.w, 0, true) : shrBits(a, sh);
    int from = sh >= a.w ? 0 : a.w - sh;
    for (int i = from; i < a.w; i++) setBit(r, i, sb);
    r.sgn = true;
    return finish(r);
}

// ---- reductions and logical ops ----
inline Val v_red_and(Val a) {
    if (a.w <= 64 && a.hi.empty()) {
        if (mask(a.w) & ~a.x & ~a.v) return mk(0);  // some known 0
        return a.x ? allx(1) : mk(1);
    }
    int n = limbCount(a.w);
    for (int i = 0; i < n; i++) {
        uint64_t m = limbMask(a.w, i);
        if (m & ~limbX(a, i) & ~limbV(a, i)) return mk(0);
    }
    return anyX(a) ? allx(1) : mk(1);
}
inline Val v_red_or(Val a) {
    if (a.w <= 64 && a.hi.empty()) return a.v ? mk(1) : (a.x ? allx(1) : mk(0));
    return anyV(a) ? mk(1) : (anyX(a) ? allx(1) : mk(0));
}
inline Val v_red_xor(Val a) {
    if (a.w <= 64 && a.hi.empty()) return a.x ? allx(1) : mk(__builtin_parityll(a.v));
    if (anyX(a)) return allx(1);
    int p = 0;
    for (int i = 0; i < limbCount(a.w); i++) p ^= __builtin_parityll(limbV(a, i) & limbMask(a.w, i));
    return mk(p);
}
inline Val v_lnot(Val a) { int t = truth(a); return t == 2 ? allx(1) : mk(!t); }
inline Val v_land(Val a, Val b) {
    int p = truth(a), q = truth(b);
    if (p == 0 || q == 0) return mk(0);
    return (p == 1 && q == 1) ? mk(1) : allx(1);
}
inline Val v_lor(Val a, Val b) {
    int p = truth(a), q = truth(b);
    if (p == 1 || q == 1) return mk(1);
    return (p == 0 && q == 0) ? mk(0) : allx(1);
}

// a[i] with a run-time index; out-of-range or unknown index -> X
inline Val v_index(Val a, Val i) {
    if (shiftUnknown(i) || shiftHuge(i) || i.v >= (uint64_t)a.w) return allx(1);
    if (a.w <= 64 && a.hi.empty()) return make(a.v >> i.v, a.x >> i.v, 1, a.z >> i.v);
    return v_slice(a, (int)i.v, (int)i.v);
}
// base with bits [hi:lo] replaced by `part` (for a[hi:lo] = ... style assignments)
inline Val v_insert(Val base, Val part, int hi, int lo) {
    if (base.w <= 64 && base.hi.empty() && hi < 64 && lo >= 0 && lo < 64) {
        uint64_t m = mask(hi - lo + 1) << lo;
        uint64_t pv = part.v << lo;
        uint64_t px = part.x << lo;
        uint64_t pz = part.z << lo;
        return make((base.v & ~m) | (pv & m), (base.x & ~m) | (px & m), base.w, (base.z & ~m) | (pz & m));
    }
    if (hi < lo || lo < 0) return base;
    Val r = base;
    if (limbCount(r.w) > 1 && (int)r.hi.size() < limbCount(r.w) - 1) r.hi.resize(limbCount(r.w) - 1);
    int pw = hi - lo + 1;
    int n = pw;
    if (lo + n > r.w) n = r.w - lo;
    if (n > 0) copyBits(r, lo, part, 0, n);
    return finish(r);
}

// ---- slice a[hi:lo], concat {a,b,...} (first = most significant), ?: ----
inline Val v_slice(Val a, int hi, int lo) {
    int w = hi - lo + 1;
    if (w <= 0) return make(0, 0, 1);
    if (a.hi.empty() && a.w <= 64 && lo >= 0 && hi < a.w)
        return make(a.v >> lo, a.x >> lo, w, a.z >> lo);
    // Bits outside the vector are X. In-range bits are copied over that.
    Val r = allx(w);
    if (lo < 0 || lo >= a.w) return r;
    int n = w;
    if (lo + n > a.w) n = a.w - lo;
    copyBits(r, 0, a, lo, n);
    return finish(r);
}
// The first bit of a[s +: w] (s - w + 1 for a[s -: w]), plus off. An
// extreme index puts the part outside int64_t: then INT64_MAX, a start
// outside any vector.
inline int64_t dynPartStart(int64_t s, int w, bool down, int off = 0) {
    const __int128 l = (__int128)s - (down ? w - 1 : 0) + off;
    return l < INT64_MIN || l > INT64_MAX ? INT64_MAX : (int64_t)l;
}
// w bits of a starting at bit lo; a bit outside a reads x (11.5.1). lo may
// be anywhere in int64_t (a saturated wide index): the range is worked out
// in 128 bits, so lo + w never overflows.
inline Val v_dynslice(Val a, int64_t lo, int w) {
    if (w <= 0) return allx(1);
    const __int128 L = lo, E = L + w;   // bits [L, E) of a
    if (L >= a.w || E <= 0) return allx(w);
    if (w <= 64 && a.w <= 64 && a.hi.empty()) {
        uint64_t v = 0, x = 0, z = 0;
        for (int b = 0; b < w; b++) {
            const __int128 s = L + b;
            if (s < 0 || s >= a.w) { x |= 1ULL << b; continue; }
            v |= ((a.v >> (int)s) & 1) << b;
            x |= ((a.x >> (int)s) & 1) << b;
            z |= ((a.z >> (int)s) & 1) << b;
        }
        return make(v, x, w, z);
    }
    if (w <= 64 && L >= 0 && E <= a.w) {   // a narrow part inside a wide value
        int q = (int)(lo >> 6), sh = (int)(lo & 63);
        uint64_t m = w == 64 ? ~0ULL : (1ULL << w) - 1;
        auto get = [&](uint64_t (*f)(const Val&, int)) {
            uint64_t r = f(a, q) >> sh;
            if (sh && sh + w > 64) r |= f(a, q + 1) << (64 - sh);
            return r & m;
        };
        return make(get(limbV), get(limbX), w, get(limbZ));
    }
    Val r = allx(w);
    // The in-range bits, copied a word at a time over the x fill.
    const int s0 = L < 0 ? 0 : (int)L, s1 = E < a.w ? (int)E : a.w;
    if (s0 < s1) copyBits(r, (int)(s0 - L), a, s0, s1 - s0);
    return finish(r);
}
inline Val v_concat(const std::vector<Val>& parts) {
    int total = 0;
    for (auto& p : parts) total += p.w;
    if (total <= 64) {
        Val r{0, 0, 0};
        for (auto& p : parts) {
            uint64_t rv = p.w >= 64 ? 0 : r.v << p.w, rx = p.w >= 64 ? 0 : r.x << p.w,
                     rz = p.w >= 64 ? 0 : r.z << p.w;
            r = make(rv | p.v, rx | p.x, r.w + p.w, rz | p.z);
        }
        return r;
    }
    Val r = make(0, 0, total);
    int off = 0;
    for (int i = (int)parts.size() - 1; i >= 0; i--) {   // in place: no copy of r per part
        if (parts[i].w <= 0) continue;
        copyBits(r, off, parts[i], 0, parts[i].w);
        off += parts[i].w;
    }
    return r;
}
// X/Z condition: per bit, both arms equal (0, 1, X, or Z) keeps that value;
// otherwise X. A known condition selects that arm unchanged.
inline Val v_mux(Val c, Val a, Val b) {
    int t = truth(c);
    if (t == 1) return a;
    if (t == 0) return b;
    int w = wmax(a, b);
    if (w <= 64 && a.hi.empty() && b.hi.empty()) {
        uint64_t m = mask(w);
        uint64_t same = ~a.x & ~b.x & ~(a.v ^ b.v) & m; // both 0 or both 1; anything else, z with z too, is x (Table 11-20)
        return make(a.v & same, m & ~same, w, 0, a.sgn && b.sgn);
    }
    Val r;
    r.w = w;
    r.sgn = a.sgn && b.sgn;
    int n = limbCount(w);
    if (n > 1) r.hi.resize(n - 1);
    for (int i = 0; i < n; i++) {
        uint64_t m = limbMask(w, i);
        uint64_t av = limbV(a, i), ax = limbX(a, i);
        uint64_t bv = limbV(b, i), bx = limbX(b, i);
        uint64_t same = ~ax & ~bx & ~(av ^ bv) & m;
        setLimb(r, i, av & same, m & ~same, 0);
    }
    return finish(r);
}

// IEEE 1364 drive strength, weakest to strongest. A driver has one level for
// the 0 it can drive and one for the 1. HighZ contributes nothing.
enum : uint8_t {
    STR_HIZ = 0,
    STR_SMALL = 1,
    STR_MEDIUM = 2,
    STR_WEAK = 3,
    STR_LARGE = 4,
    STR_PULL = 5,
    STR_STRONG = 6,
    STR_SUPPLY = 7
};

// One continuous driver. s0 is the strength of a driven 0, s1 of a driven 1.
// The resolved net value is still a plain Val. Strength stays on the driver.
struct Drv {
    Val v;
    uint8_t s0 = STR_STRONG;
    uint8_t s1 = STR_STRONG;
};

// One bit of a resolved net, in the form Icarus Verilog uses.
// A 0 or a 1 is unambiguous: both strengths are that side's strength, and
// both flags match. An X keeps s0 and s1 apart and stays X, even when one
// strength is larger. Z is no drive. Combining bits takes the stronger
// unambiguous value; equal strengths on opposite values become X.
struct SBit {
    unsigned s0 = 0, s1 = 0;
    bool f0 = false, f1 = false;
};
inline bool sbit_z(SBit a) { return a.s0 == 0 && a.s1 == 0; }
inline bool sbit_unamb(SBit a) { return a.s0 == a.s1 && a.f0 == a.f1; }
inline SBit sbit_0(unsigned s) { return s ? SBit{s, s, false, false} : SBit{}; }
inline SBit sbit_1(unsigned s) { return s ? SBit{s, s, true, true} : SBit{}; }
inline SBit sbit_x(unsigned s0, unsigned s1) {
    if (s0 == 0 && s1 == 0) return {};
    return SBit{s0, s1, false, true};
}
inline int sbit_logic(SBit a) {
    if (sbit_z(a)) return 3;
    if (!a.f0 && !a.f1) return 0;
    if (a.f0 && a.f1) return 1;
    return 2;
}
inline SBit sbit_resolv(SBit a, SBit b) {
    if (sbit_z(a)) return b;
    if (sbit_z(b)) return a;
    if (a.s0 == b.s0 && a.s1 == b.s1 && a.f0 == b.f0 && a.f1 == b.f1) return a;
    if (sbit_unamb(a) && sbit_unamb(b)) {
        if (b.s0 > a.s0) return b;
        if (b.s0 == a.s0) return sbit_x(a.s0, a.s0);
        return a;
    }
    if (sbit_unamb(a) || sbit_unamb(b)) {
        SBit u = sbit_unamb(a) ? a : b;
        SBit m = sbit_unamb(a) ? b : a;
        SBit r;
        if (u.s1 > m.s1) { r.s1 = u.s1; r.f1 = u.f1; }
        else { r.s1 = m.s1; r.f1 = m.f1; }
        if (u.s0 > m.s0) { r.s0 = u.s0; r.f0 = u.f0; }
        else { r.s0 = m.s0; r.f0 = m.f0; }
        return r;
    }
    int sv1a = a.f1 ? (int)a.s1 : -(int)a.s1;
    int sv0a = a.f0 ? (int)a.s0 : -(int)a.s0;
    int sv1b = b.f1 ? (int)b.s1 : -(int)b.s1;
    int sv0b = b.f0 ? (int)b.s0 : -(int)b.s0;
    int sv1 = sv1a, sv0 = sv0a;
    if (sv0a > sv1) sv1 = sv0a;
    if (sv1b > sv1) sv1 = sv1b;
    if (sv0b > sv1) sv1 = sv0b;
    if (sv1a < sv0) sv0 = sv1a;
    if (sv1b < sv0) sv0 = sv1b;
    if (sv0b < sv0) sv0 = sv0b;
    SBit r;
    if (sv1 > 0) { r.f1 = true; r.s1 = (unsigned)sv1; }
    else { r.f1 = a.f1 && b.f1; r.s1 = (unsigned)(-sv1); }
    if (sv0 > 0) { r.f0 = true; r.s0 = (unsigned)sv0; }
    else r.s0 = (unsigned)(-sv0);
    if (sbit_z(r)) return {};
    return r;
}

// Net types that resolve differently from wire and tri (6.6.3-6.6.6).
enum NetResolve : uint8_t { NR_WIRE, NR_WAND, NR_WOR, NR_TRI0, NR_TRI1, NR_TRIREG, NR_SUPPLY0, NR_SUPPLY1 };
// The value of a net of kind k from its drivers; `prev` is its current value,
// which a trireg keeps on bits no driver drives (charge storage, 6.6.4).
inline Val resolveDrives(const Drv* d, size_t n, int w);
inline Val resolveNet(uint8_t k, const Drv* d, size_t n, int w, const Val& prev) {
    if (k == NR_TRI0 || k == NR_TRI1) {   // a wire with a pull 0 / pull 1 always driving it (6.6.5)
        std::vector<Drv> all(d, d + n);
        Drv p;
        p.v = k == NR_TRI1 ? v_ones(w) : make(0, 0, w);
        p.s0 = k == NR_TRI0 ? STR_PULL : STR_HIZ;
        p.s1 = k == NR_TRI1 ? STR_PULL : STR_HIZ;
        all.push_back(p);
        return resolveDrives(all.data(), all.size(), w);
    }
    Val r = make(0, 0, w);
    for (int b = 0; b < w; b++) {
        int t = 3;
        if (k == NR_SUPPLY0) t = 0;
        else if (k == NR_SUPPLY1) t = 1;
        else if (k == NR_WAND || k == NR_WOR) {   // wired AND / OR (6.6.3): z drivers do not take part
            bool any0 = false, any1 = false, anyx = false;
            for (size_t i = 0; i < n; i++) {
                int v = bitAt(d[i].v, b);
                if (v == 0) any0 = true; else if (v == 1) any1 = true; else if (v == 2) anyx = true;
            }
            if (k == NR_WAND) t = any0 ? 0 : anyx ? 2 : any1 ? 1 : 3;
            else t = any1 ? 1 : anyx ? 2 : any0 ? 0 : 3;
        } else {
            t = 3;
            if (n) t = bitAt(resolveDrives(d, n, w), b);
            if (t == 3) t = k == NR_TRIREG ? bitAt(prev, b) : 3;
        }
        setBit(r, b, t);
    }
    return r;
}
inline Val resolveDrives(const Drv* d, size_t n, int w) {
    // Every driver at one and the same strength for 0 and 1 (the usual case:
    // several continuous assigns to parts of one net). Then per bit: no
    // driver -> z; drivers that agree -> their value; disagreeing or x -> x.
    // That is word-parallel, with no per-bit strength walk.
    bool same = n > 0 && d[0].s0 == d[0].s1 && d[0].s0 != STR_HIZ;
    for (size_t i = 1; i < n && same; i++) same = d[i].s0 == d[0].s0 && d[i].s1 == d[0].s0;
    if (same) {
        int L = w > 64 ? limbCount(w) : 1;
        Val r = make(0, 0, w);
        for (int j = 0; j < L; j++) {
            uint64_t any0 = 0, any1 = 0, anyx = 0;
            for (size_t i = 0; i < n; i++) {
                const Val& a = d[i].v;
                uint64_t v, x, z;
                if (j == 0) { v = a.v; x = a.x; z = a.z; }
                else if ((size_t)(j - 1) < a.hi.size()) { v = a.hi[j - 1].v; x = a.hi[j - 1].x; z = a.hi[j - 1].z; }
                else { v = 0; x = ~0ULL; z = ~0ULL; }   // no bits here: undriven
                any1 |= v & ~x & ~z;
                any0 |= ~v & ~x & ~z;
                anyx |= x & ~z;
            }
            int top = w - 64 * j;
            uint64_t m = top >= 64 ? ~0ULL : (1ULL << top) - 1;
            uint64_t bad = (anyx | (any0 & any1)) & m;
            uint64_t none = ~(any0 | any1 | anyx) & m;
            uint64_t rv = any1 & ~bad & m, rx = bad | none;
            if (j == 0) { r.v = rv; r.x = rx; r.z = none; }
            else { r.hi[j - 1].v = rv; r.hi[j - 1].x = rx; r.hi[j - 1].z = none; }
        }
        return finish(r);
    }
    if (w > 64) {
        Val r = make(0, 0, w);
        for (int b = 0; b < w; b++) {
            SBit acc;
            for (size_t i = 0; i < n; i++) {
                int t = bitAt(d[i].v, b);
                SBit cur = t == 3 ? SBit{} : t == 2 ? sbit_x(d[i].s0, d[i].s1)
                         : t == 1 ? sbit_1(d[i].s1) : sbit_0(d[i].s0);
                acc = sbit_resolv(acc, cur);
            }
            int lg = sbit_logic(acc);
            if (lg == 1) setBit(r, b, 1);
            else if (lg == 2) setBit(r, b, 2);
            else if (lg == 3) setBit(r, b, 3);
        }
        return finish(r);
    }
    uint64_t rv = 0, rx = 0, rz = 0;
    for (int b = 0; b < w && b < 64; b++) {
        uint64_t bit = 1ULL << b;
        SBit acc;
        for (size_t i = 0; i < n; i++) {
            SBit cur;
            if (d[i].v.z & bit) cur = {};
            else if (d[i].v.x & bit) cur = sbit_x(d[i].s0, d[i].s1);
            else if (d[i].v.v & bit) cur = sbit_1(d[i].s1);
            else cur = sbit_0(d[i].s0);
            acc = sbit_resolv(acc, cur);
        }
        int lg = sbit_logic(acc);
        if (lg == 1) rv |= bit;
        else if (lg == 2) rx |= bit;
        else if (lg == 3) { rx |= bit; rz |= bit; }
    }
    return make(rv, rx, w, rz);
}

// ================= expression tree =================
enum class Op {
    Const, Ref,
    Not, And, Or, Xor, Add, Sub, Mul, Div, Mod,
    Eq, Ne, CaseEq, CaseZEq, CaseXEq, Lt, Le, Gt, Ge, Shl, Shr, Asr, Resize,
    LogNot, LogAnd, LogOr, RedAnd, RedOr, RedXor,
    Slice, Index, Concat, Mux,
    Pow, Time,
    CondCov,   // condition coverage (msim -cov): the && (lo = 0) or || (lo = 1) of the kids' truth
               // values, counted in g_condHits from hi on (see condCovHit). lo | 2: lazy, the
               // kids in order until one decides (condCovLazyEnd)
    WildEq,    // a ==? b: x / z bits of b match anything (11.4.6)
    // real (6.12). Values are doubles in v, with Val::real set.
    FAdd, FSub, FMul, FDiv, FPow, FNeg,
    FCmp,      // hi: 0 <, 1 <=, 2 >, 3 >=, 4 ==, 5 !=; 1-bit result
    IToR,      // integer (signed if its Val is) to real; x and z bits count as 0
    RToI,      // real to an integer of hi bits, rounded (lo = 1: truncated, $rtoi)
    AsReal,    // the 64 bits of kid as a real ($bitstoreal, a real variable)
    FMath,     // hi: a math function id (20.8), one or two kids
    RealTime,  // $realtime: k.v ticks per unit
    // string (6.16). A string value is an id into strPool(); equal text has
    // one id, so == and a change on a string signal compare ids.
    AsStr,     // kid's bits are a string id
    IntToStr,  // the bytes of kid, leading zero bytes dropped (6.16)
    StrToInt,  // the text as bytes, the last char in the low byte, hi bits
    StrCat,    // {a, b, ...}
    StrRep,    // {hi{a}}
    StrCmp,    // hi as FCmp: <, <=, >, >=, ==, !=
    StrMethod, // hi: StrFn; kid 0 is the string
    SFormat,   // $sformatf: fmt, then kids as the arguments
    // Dynamic arrays, queues, associative arrays (7.5, 7.10, 7.8). sig is the
    // container's handle signal; its contents live in dynStore().
    DynGet,    // element kids[0] (index or key); a missing one reads the default
    DynSize,   // size() / num()
    DynExists, // exists(kids[0])
    DynReduce, // hi: 0 sum, 1 product, 2 and, 3 or, 4 xor (7.12.3), at k.w bits
    ArrRead,   // element of an unpacked array; kids are one index per dimension
    DynSlice,  // a[i +: w] / a[i -: w] with i known at run time: hi = w, lo = 1 for -:
    SysFn,     // hi: a SysFnId; kids are its arguments
    // Streaming with containers (11.4.14). DynBits: the elements of container
    // sig packed, the first on top; its width is known only at run time, and
    // it only appears inside StreamPack. StreamPack: kids concatenated at
    // their run-time widths, then cut into lo-bit slices from the right and
    // reversed when lo > 0, then left-aligned into hi bits (hi < 0: as is).
    DynBits, StreamPack,
    DynHas,    // kids[0] inside container sig (11.4.13): 1 if an element matches with ==?, x if none does but one may
    DynElemRef,   // element kids[0] of container sig, itself a container (7.5, 7.10): its id + 1, made if missing
    // Containers inside an unpacked struct (7.2): the struct holds each one's
    // id (0: none yet), at the bit offsets in conts. StructClone: kids[0]
    // with every container copied (a struct is a value). DynAlloc: the id of
    // a new empty container shaped like conts[0].
    StructClone, DynAlloc,
    DynById,   // %p only: the container whose id kids[0] is (0 or X: an empty one)
    Future,    // kids[0] read at the next global clock tick (16.9.4); gone once the assertion is built
    ArrAddr,   // the signal id + 1 of element kids of array arr (0 when an index is outside it)
    // Classes (8). A handle is the first signal id of its object (0: null).
    This,      // the running method's `this`
    IsA,       // 1 if kids[0] is null or an object of class hi or a class derived from it ($cast, 8.16)
    Addr,      // the signal id of slot `sig` of the object kids[0] names, or 0 for null
    AddrOf,    // the signal id that sig (maybe relative) names now: a `ref` argument (13.5.2)
    DynEq,     // containers sig and hi have the same size and equal elements (=== when lo)
    DynStrJoin, // the strings in container sig, joined ({>>{q}} of a string queue, 11.4.14)
    VifSig     // 1 + the signal id of member hi of the interface instance the virtual interface kids[0] names, or 0 (25.9)
};
// System functions computed by Op::SysFn.
enum SysFnId : int {
    SF_CLOG2,        // $clog2 (20.8.1)
    SF_COUNTBITS,    // $countbits (20.9): lo is a mask of 1 << {0, 1, x=2, z=3}
    SF_RANDOM,       // $random with no seed (20.14.1): the simulator's own seed
    SF_RANDOM_SEED,  // $random(seed): {new seed, value}, 64 bits
    SF_DIST_UNIFORM, // $dist_uniform(seed, start, end): {new seed, value}
    SF_URANDOM,      // $urandom (18.13.1)
    SF_URANDOM_SEED, // $urandom(seed)
    SF_URANDOM_RANGE, // $urandom_range(max, min) (18.13.2)
    SF_PLUS_TEST,    // $test$plusargs(prefix) (21.6); also "is there a match" for $value$plusargs
    SF_PLUS_VALUE,   // the text after prefix kid0, read with format letter lo
    SF_PLUS_FMT,     // a $value$plusargs format known at run time: its prefix (lo 0) or its letter (lo 1)
    SF_EVENT_NEW,    // a new event (its two signals, not triggered) for a container element: its id + 1
    SF_TIMEFORMAT,   // $timeformat(units, precision, suffix, width) (20.4.3); returns 0
    // File I/O (21.3). A descriptor with bit 31 set is a file (0x80000000-2 are
    // stdin, stdout, stderr); otherwise each set bit is a channel (bit 0 stdout).
    SF_FOPEN,        // $fopen(name [, mode]): lo = 1 when a mode is given
    SF_FCLOSE,       // $fclose(fd)
    SF_FWRITE,       // write string kid1 to fd kid0
    SF_FFLUSH,       // $fflush([fd])
    SF_FGETC,        // $fgetc(fd): a byte, or -1 at the end
    SF_UNGETC,       // $ungetc(c, fd)
    SF_FEOF,         // $feof(fd)
    SF_FGETS,        // $fgets: reads a line into scanText(), returns its length
    SF_SCAN,         // $fscanf (lo = 1) / $sscanf (lo = 0): kid0 source, kid1 format;
                     // the values go to scanOut(), returns how many were read
    SF_SCAN_GET,     // scanOut()[kid0]
    SF_SCAN_TEXT,    // scanText() as a string
    SF_FTELL,        // $ftell(fd)
    SF_FSEEK,        // $fseek(fd, offset, whence), $rewind(fd) is fseek(fd, 0, 0)
    SF_FERROR,       // $ferror(fd) (21.3.7): 0 for an open descriptor, else EBADF
    SF_SR2BITS,      // $shortrealtobits (20.5)
    SF_BITS2SR,      // $bitstoshortreal
    SF_OBJ_SRANDOM,  // obj.srandom(seed) (18.13.3): kid0 the object
    SF_OBJ_GETSTATE, // obj.get_randstate(): the generator state as a string
    SF_OBJ_SETSTATE, // obj.set_randstate(state)
    SF_CG,           // a covergroup operation (19): lo is the CgOp, run by g_cgHook
    SF_COVAPI,       // $coverage_control/get_max/get/save/merge (20.13, 40.3.2): lo picks one, run by g_covApiHook
    // Power-aware simulation (IEEE 1801-2024), run by g_upfHook: a function of
    // package UPF (lo = UpfOp), or a strategy cell on a port connection
    // (lo = UPF_ISO / UPF_LS with the cell's index above the low 8 bits).
    SF_UPF,
    // ---- DPI / remaining-chapters thread ----
    // $dist_* (20.14, Annex N): {new seed, value}, 64 bits, like SF_DIST_UNIFORM.
    SF_DIST_NORMAL,      // (seed, mean, standard deviation)
    SF_DIST_EXPONENTIAL, // (seed, mean)
    SF_DIST_POISSON,     // (seed, mean)
    SF_DIST_CHI_SQUARE,  // (seed, degrees of freedom)
    SF_DIST_T,           // (seed, degrees of freedom)
    SF_DIST_ERLANG,      // (seed, k, mean)
    SF_SYSTEM,           // $system(command) (20.17): the shell's exit status
    // $q_* (20.15), ctl: 0 initialize(id, type, max), 1 add(id, job, inform), 2 remove(id),
    // 3 the job and 4 the inform value of the last entry removed, 5 full(id),
    // 6 exam(id, code, ticks per unit), 7 the value of the last exam. The result is the status
    // (5: full << 32 | status).
    SF_QUEUE,
    SF_ASSOC_BOUND,      // $low / $high of associative array `sig` (20.7): lo 0 lowest key, 1 highest; x if empty
    SF_FREAD,            // $fread (21.3.4.4): read up to kid1 bytes of fd kid0 into freadBuf(); the count read
    SF_FREAD_GET,        // freadBuf() as a big-endian value of ctl bits (missing bytes read as 0)
    SF_SDF,              // $sdf_annotate (32.9) with arguments known only at run time: g_sdfHook
    // msim -xprop: was the edge that woke this process ambiguous? Each kid
    // is a constant naming one event of its event control: signal << 2 |
    // negedge << 1 | level (the body tests the signal's level). 1 when an
    // edge that happened in this time step went from or to x / z and none
    // certainly happened.
    SF_XPROP_EDGE,
    SF_ANNEXD,           // Annex D optional tasks and functions: lo is the AnnexOp, run by g_annexHook
    SF_VALUE_WIDTH,      // the width in bits of kid0's value, which may be known only at run time (a stream)
    SF_TO_2STATE,        // kid0 with every x and z bit made 0: a 4-state value converted to a 2-state type (6.11.2)
    SF_TR                // transaction recording (trrec): lo is the TrOp
};
// Annex D (annexd.inc): $countdrivers (kid0 the net signal, kid1 the bit;
// AD_COUNT_GET k reads count k of the last call), $log / $nolog, $key /
// $nokey, $input, $reset / $reset_count / $reset_value, $save / $incsave /
// $restart.
enum AnnexOp : int { AD_COUNT, AD_COUNT_GET, AD_LOG, AD_NOLOG, AD_KEY, AD_NOKEY, AD_INPUT,
                     AD_RESET, AD_RESET_COUNT, AD_RESET_VALUE, AD_SAVE, AD_INCSAVE, AD_RESTART };
inline Val (*g_annexHook)(int op, const std::vector<Val>& a) = nullptr;
// The kernel's answer for one event (0 no edge now, 1 a certain edge, 2 an ambiguous one).
inline int (*g_edgeClass)(int sig, bool neg, bool level) = nullptr;
enum UpfOp : int { UPF_SUPPLY_ON, UPF_SUPPLY_OFF, UPF_SUPPLY_PARTIAL_ON, UPF_SET_SUPPLY_STATE, UPF_SET_POWER_STATE,
                   UPF_GET_SUPPLY_VALUE, UPF_ISO, UPF_LS };
inline Val (*g_upfHook)(int op, const std::vector<Val>& a) = nullptr;
// Covergroup operations (19.3, 19.8, 19.9), run by the kernel (cover_rt.inc).
enum CgOp : int { CG_NEW, CG_SAMPLE, CG_GETCOV, CG_INSTCOV, CG_START, CG_STOP, CG_SETNAME, CG_ITEMCOV, CG_ITEMINST, CG_GLOBAL, CG_COUNT, CG_BLOCK, CG_GETOPT, CG_SETOPT };
inline Val (*g_cgHook)(int op, const std::vector<Val>& a) = nullptr;
// 40.3.2: lo 0 control, 1 get_max, 2 get, 3 save, 4 merge. With no hook
// (no design data) every call answers SV_COV_NOCOV (0).
inline Val (*g_covApiHook)(int op, const std::vector<Val>& a) = nullptr;
inline void (*g_sdfHook)(const std::vector<std::string>& a) = nullptr;
// How %t prints (20.4.3). A %t argument arrives in kernel ticks (10^tickExp s).
// The default units are the simulation precision, with no decimals, no
// suffix, and a minimum width of 20.
struct TimeFmt {
    int tickExp = -9;
    int units = -9;
    int prec = 0;
    std::string suffix;
    int width = 20;
};
inline TimeFmt& timeFmt() { static TimeFmt t; return t; }

// A fixed-size unpacked array (IEEE 1800-2023 7.4) is `count` consecutive
// signals starting at `base`, one per element, in row-major order. Each
// dimension keeps its declared [left:right]; offset 0 is the left bound.
// -x-assign 0: an array read with an index outside the array (or with x/z
// bits) gives 0, as Verilator's --x-assign 0 does, not the X of 7.4.6.
// firtool's Verilog reads _GEN[i] of tables narrower than i's range.
inline bool g_oobZero = false;
// -x-initial 0: every variable starts at 0, also those -compile makes itself
// (the pieces of a split register, codegen.hpp PINIT).
inline bool g_xInit0 = false;
struct ArrShape {
    int base = -1;
    int count = 0;
    int elemW = 1;
    bool sgn = false;
    bool twoState = false;   // bit / int elements: an invalid read is 0, not X (7.4.6)
    std::vector<std::pair<int64_t, int64_t>> dims;   // [left, right]
    std::shared_ptr<const DynObj> dynElem;   // int f[2][$]: each element a container of this shape (last: -compile writes the others in order)
    // Flat element offset, or -1 when an index is outside its dimension.
    int64_t offset(const std::vector<int64_t>& idx) const {
        int64_t off = 0;
        for (size_t d = 0; d < dims.size(); d++) {
            auto [l, r] = dims[d];
            int64_t n = (l > r ? l - r : r - l) + 1;
            int64_t i = idx[d];
            int64_t o = l <= r ? i - l : l - i;
            if (o < 0 || o >= n) return -1;
            off = off * n + o;
        }
        return off;
    }
    int64_t size(size_t d) const { auto [l, r] = dims[d]; return (l > r ? l - r : r - l) + 1; }
};
struct Expr {
    std::string fmt;  // SFormat
    Op op;
    Val k;            // Const
    int sig = -1;     // Ref
    int hi = 0, lo = 0;  // Slice, or Resize dest width / sign-fill
    bool sgn = false;    // Ref result, or Resize result
    std::vector<E> kids;
    std::shared_ptr<const ArrShape> arr;   // ArrRead
    // Ref of a class property through a handle (h.x): the object is at[0]'s
    // value, and sig is the property's slot in it. Read only when evaluated,
    // so `h != null && h.x` never touches a null h.
    std::shared_ptr<Expr> at;
    std::shared_ptr<const std::vector<std::pair<int, DynObj>>> conts;   // StructClone, DynAlloc
};

inline E node(Op op, std::vector<E> kids = {}) {
    auto e = std::make_shared<Expr>();
    e->op = op;
    e->kids = std::move(kids);
    return e;
}
inline E konst(Val k) { auto e = node(Op::Const); e->k = k; return e; }
inline E ref(int sig, bool sgn = false) {
    auto e = node(Op::Ref);
    e->sig = sig;
    e->sgn = sgn;
    return e;
}
// Resize to dstW. fill sign-extends when widening; tag is the result's signedness.
// A constant is folded. lo on a Resize node is the sign-fill flag.
inline E resize(E a, int dstW, bool fill, bool tag) {
    if (a && a->op == Op::Const) {
        Val r = v_resize(a->k, dstW, fill && dstW > a->k.w);
        r.sgn = tag;
        return konst(r);
    }
    auto e = node(Op::Resize, {std::move(a)});
    e->hi = dstW;
    e->lo = fill ? 1 : 0;
    e->sgn = tag;
    return e;
}
inline E un(Op op, E a) { return node(op, {a}); }
inline E bin(Op op, E a, E b) { return node(op, {a, b}); }
inline E slice(E a, int hi, int lo) { auto e = node(Op::Slice, {a}); e->hi = hi; e->lo = lo; return e; }
inline E concat(std::vector<E> parts) { return node(Op::Concat, std::move(parts)); }
inline E mux(E c, E a, E b) { return node(Op::Mux, {c, a, b}); }

// Condition coverage (msim -cov), as VCS -cm cond reports it: a condition
// a && b && c (or a || b || c, or the condition of ?:) with n terms has n + 1
// vectors. Vector 0 is the one where no term decides alone (all 1 for &&,
// all 0 for ||); vector i is the one where only term i - 1 has the deciding
// value (0 for &&, 1 for ||). A vector with an x term counts for none.
// g_condHits holds the counters of every condition, one after another.
inline std::vector<uint64_t> g_condHits;
// t[i] is truth() of term i. Returns the truth of the whole condition.
inline int condCovHit(size_t base, bool isOr, const int* t, size_t n) {
    int deciding = isOr ? 1 : 0, at = -1, count = 0;
    bool unknown = false;
    for (size_t i = 0; i < n; i++) {
        if (t[i] == 2) unknown = true;
        else if (t[i] == deciding) { count++; at = (int)i; }
    }
    if (!unknown && count <= 1) __atomic_fetch_add(&g_condHits[base + (size_t)(at + 1)], 1, __ATOMIC_RELAXED);
    return count ? deciding : unknown ? 2 : 1 - deciding;
}

// A condition whose terms may not all be evaluated (a term calls a function
// or reads through a class handle): the terms run in order, as && and || do.
// Vector 0 is still "no term decides"; vector i is "term i - 1 is the first
// that decides", whatever the terms after it would be.
inline int condCovLazyEnd(size_t base, bool isOr, bool unknown, bool decided, size_t at) {
    int deciding = isOr ? 1 : 0;
    if (!unknown) __atomic_fetch_add(&g_condHits[base + (decided ? at + 1 : 0)], 1, __ATOMIC_RELAXED);
    return decided ? deciding : unknown ? 2 : 1 - deciding;
}
template <class... F>
inline Val condCovLazy(size_t base, bool isOr, F&&... terms) {   // for generated code: each term a callable
    int deciding = isOr ? 1 : 0;
    bool unknown = false, decided = false;
    size_t i = 0, at = 0;
    auto step = [&](auto&& f) {
        if (decided) return;
        int t = truth(f());
        if (t == 2) unknown = true;
        else if (t == deciding) { decided = true; at = i; }
        i++;
    };
    (step(terms), ...);
    return from_truth(condCovLazyEnd(base, isOr, unknown, decided, at));
}
// -cm_cond full: counter k is the combination whose term i has the value of
// bit n - 1 - i of k (term 1 is the high bit, as the report lists them).
inline int condCovHitFull(size_t base, bool isOr, const int* t, size_t n) {
    int deciding = isOr ? 1 : 0, count = 0;
    bool unknown = false;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (t[i] == 2) unknown = true;
        else if (t[i] == deciding) count++;
        k = k << 1 | (size_t)(t[i] == 1);
    }
    if (!unknown) __atomic_fetch_add(&g_condHits[base + k], 1, __ATOMIC_RELAXED);
    return count ? deciding : unknown ? 2 : 1 - deciding;
}
// The same for generated code (msim -compile): terms as values, or as the
// 0 / 1 of the 2-state path. mode: 1 = ||, 4 = full.
inline Val condCovVal(size_t base, int mode, std::initializer_list<Val> terms) {
    int ts[64];
    size_t n = 0;
    for (const Val& v : terms) ts[n++] = truth(v);
    return from_truth(mode & 4 ? condCovHitFull(base, mode & 1, ts, n) : condCovHit(base, mode & 1, ts, n));
}
inline uint64_t condCovFast(size_t base, int mode, std::initializer_list<int> terms) {
    return (uint64_t)(mode & 4 ? condCovHitFull(base, mode & 1, terms.begin(), terms.size())
                               : condCovHit(base, mode & 1, terms.begin(), terms.size()));
}

// Current simulation time, for $time / $stime / $realtime (IEEE 1800 20.3).
// The kernel sets it when time advances.
inline uint64_t g_simTime = 0;

// ---- Transaction recording: Questa's $create_transaction_stream /
// $begin_transaction / $add_attribute / $end_transaction and Verdi's
// $fsdbTrans_begin / $fsdbTrans_add_attribute / $fsdbTrans_end, written in
// the text format of UVM's uvm_text_tr_database (IEEE 1800.2 16.4.7), so
// that mdebug -tr reads them as it reads UVM's tr_db.log. Handles are
// numbers from 1 up; 0 is no handle. Times are the simulation's ticks, as
// in the waveform.
enum TrOp { TR_STREAM, TR_BEGIN, TR_ATTR, TR_END, TR_FREE, TR_LINK, TR_LABEL };
namespace trrec {
// msim -tr FILE sets MSIM_TR, so that a compiled simv it runs records there too.
inline std::string& path() {
    static std::string p = getenv("MSIM_TR") && *getenv("MSIM_TR") ? getenv("MSIM_TR") : "transactions.log";
    return p;
}
struct St {
    FILE* f = nullptr;
    uint64_t next = 1;
    std::unordered_map<std::string, uint64_t> streams;   // name -> handle (Verdi names a stream per call)
    std::unordered_map<uint64_t, uint64_t> open;          // transaction -> its stream
    ~St() { if (f) fclose(f); }
};
inline St& st() { static St s; return s; }
inline FILE* out() {
    St& s = st();
    if (!s.f) {
        s.f = fopen(path().c_str(), "w");
        if (!s.f) { std::cerr << "msim: cannot write the transactions to " << path() << "\n"; s.f = stderr; }
    }
    return s.f;
}
inline std::string hexOf(const Val& a) {
    std::string r;
    int w = a.w < 1 ? 1 : a.w;
    for (int n = (w + 3) / 4 - 1; n >= 0; n--) {
        int d = 0;
        bool x = false;
        for (int b = 3; b >= 0; b--) {
            int i = n * 4 + b;
            if (i >= w) continue;
            uint64_t v, xx;
            if (i < 64) { v = a.v; xx = a.x; }
            else if ((size_t)(i / 64 - 1) < a.hi.size()) { v = a.hi[(size_t)(i / 64 - 1)].v; xx = a.hi[(size_t)(i / 64 - 1)].x; }
            else { v = 0; xx = 0; }
            if ((xx >> (i % 64)) & 1) x = true;
            d = d * 2 + (int)((v >> (i % 64)) & 1);
        }
        if (x) r += 'x';
        else if (!r.empty() || d || n == 0) r += "0123456789abcdef"[d];
    }
    return r;
}
inline uint64_t stream(const std::string& name, const std::string& kind) {
    St& s = st();
    auto it = s.streams.find(name);
    if (it != s.streams.end()) return it->second;
    uint64_t h = s.next++;
    s.streams.emplace(name, h);
    std::string nm = name, scope;
    if (size_t d = name.rfind('.'); d != std::string::npos) { nm = name.substr(d + 1); scope = name.substr(0, d); }
    fprintf(out(), "  CREATE_STREAM @%llu {NAME:%s T:%s SCOPE:%s STREAM:%llu}\n", (unsigned long long)g_simTime, nm.c_str(),
            kind.empty() ? "TVM" : kind.c_str(), scope.c_str(), (unsigned long long)h);
    return h;
}
inline Val op(int o, const std::vector<Val>& a) {
    St& s = st();
    auto str = [&](size_t i) { if (i >= a.size()) return std::string(); Val c = a[i]; c.str = true; return v_str(c); };
    auto num = [&](size_t i) -> uint64_t { return i < a.size() && !a[i].x ? a[i].v : 0; };
    auto t = (unsigned long long)g_simTime;
    switch (o) {
        case TR_STREAM: return make(stream(str(0), str(1)), 0, 64, 0);
        case TR_BEGIN: {   // (stream handle or name, transaction name[, parent])
            uint64_t sh = a.size() && a[0].str ? stream(str(0), "") : num(0);
            if (!sh) return make(0, 0, 64, 0);
            uint64_t h = s.next++;
            s.open[h] = sh;
            uint64_t parent = num(2);
            fprintf(out(), "    OPEN_RECORDER @%llu {TXH:%llu STREAM:%llu NAME:%s TIME:%llu TYPE=\"Begin_No_Parent, Link\"}\n", t,
                    (unsigned long long)h, (unsigned long long)sh, str(1).c_str(), t);
            if (parent && s.open.count(parent))
                fprintf(out(), "  LINK @%llu {TXH1:%llu TXH2:%llu RELATION=child}\n", t, (unsigned long long)parent, (unsigned long long)h);
            return make(h, 0, 64, 0);
        }
        case TR_ATTR:   // (transaction, value, name)
        case TR_LABEL: {   // (transaction, label)
            uint64_t h = num(0);
            if (!s.open.count(h) || a.size() < 2) return make(0, 0, 1, 0);
            const Val& v = a[1];
            std::string name = o == TR_LABEL ? "label" : str(2);
            std::string val, radix;
            if (v.str || o == TR_LABEL) { Val c = v; c.str = true; val = v_str(c); radix = "UVM_STRING"; }
            else if (v.real) { char b[64]; snprintf(b, sizeof b, "%g", v_real(v)); val = b; radix = "UVM_REAL"; }
            else { val = hexOf(v); radix = "UVM_HEX"; }
            fprintf(out(), "      SET_ATTR @%llu {TXH:%llu NAME:%s VALUE:%s   RADIX:%s BITS=%d}\n", t, (unsigned long long)h, name.c_str(),
                    val.c_str(), radix.c_str(), v.str ? (int)val.size() * 8 : v.w);
            return make(0, 0, 1, 0);
        }
        case TR_END: {
            uint64_t h = num(0);
            if (!s.open.count(h)) return make(0, 0, 1, 0);
            fprintf(out(), "    CLOSE_RECORDER @%llu {TXH:%llu TIME=%llu}\n", t, (unsigned long long)h, t);
            return make(0, 0, 1, 0);
        }
        case TR_FREE: {
            uint64_t h = num(0);
            if (s.open.erase(h)) fprintf(out(), "    FREE_RECORDER @%llu {TXH:%llu}\n", t, (unsigned long long)h);
            return make(0, 0, 1, 0);
        }
        case TR_LINK: {   // (from, to[, relation])
            uint64_t f = num(0), to = num(1);
            if (!s.open.count(f) || !s.open.count(to)) return make(0, 0, 1, 0);
            std::string r = str(2);
            fprintf(out(), "  LINK @%llu {TXH1:%llu TXH2:%llu RELATION=%s}\n", t, (unsigned long long)f, (unsigned long long)to,
                    r.empty() ? "child" : r.c_str());
            return make(0, 0, 1, 0);
        }
    }
    return make(0, 0, 1, 0);
}
}   // namespace trrec

// a ** b (IEEE 1800 11.4.5, table 11-4). The result has a's width and sign.
// Any X/Z operand gives X. A negative exponent gives 0 except for a base of
// 1 (1), -1 (+-1 by parity), and 0 (X).
inline bool knownOne(const Val& a) {
    if (anyX(a)) return false;
    if ((limbV(a, 0) & limbMask(a.w, 0)) != 1) return false;
    for (int i = 1; i < limbCount(a.w); i++)
        if (limbV(a, i) & limbMask(a.w, i)) return false;
    return true;
}
inline bool knownAllOnes(const Val& a) {
    if (anyX(a)) return false;
    for (int i = 0; i < limbCount(a.w); i++)
        if ((limbV(a, i) & limbMask(a.w, i)) != limbMask(a.w, i)) return false;
    return true;
}
inline Val v_pow(Val a, Val b) {
    int w = a.w;
    if (a.w <= 64 && b.w <= 64 && a.hi.empty() && b.hi.empty()) {
        if (a.x || b.x) return make(0, ~0ULL, w, 0, a.sgn);
        uint64_t m = mask(w);
        uint64_t base = a.v & m;
        bool bneg = b.sgn && b.w > 0 && ((b.v >> (b.w - 1)) & 1);
        if (bneg) {
            bool aneg1 = a.sgn && base == m;  // -1
            if (base == 0) return make(0, ~0ULL, w, 0, a.sgn);
            if (base == 1) return make(1, 0, w, 0, a.sgn);
            if (aneg1) return make((b.v & 1) ? m : 1, 0, w, 0, a.sgn);
            return make(0, 0, w, 0, a.sgn);
        }
        uint64_t e = b.v & mask(b.w), r = 1;
        while (e) {
            if (e & 1) r *= base;
            base *= base;
            e >>= 1;
        }
        return make(r & m, 0, w, 0, a.sgn);
    }
    if (anyX(a) || anyX(b)) return xfill(w, a.sgn);
    bool bneg = b.sgn && b.w > 0 && bitAt(b, b.w - 1) == 1;
    if (bneg) {
        if (isZero(a)) return xfill(w, a.sgn);
        if (knownOne(a)) return make(1, 0, w, 0, a.sgn);
        if (a.sgn && knownAllOnes(a)) {
            if (bitAt(b, 0) == 1) { Val r = v_ones(w); r.sgn = a.sgn; return r; }
            return make(1, 0, w, 0, a.sgn);
        }
        return make(0, 0, w, 0, a.sgn);
    }
    Val r = make(1, 0, w, 0, a.sgn);
    Val base = a;
    std::vector<uint64_t> e = magOf(b);
    auto zero = [&]() { for (uint64_t x : e) if (x) return false; return true; };
    while (!zero()) {
        if (e[0] & 1) r = v_mul(r, base);
        base = v_mul(base, base);
        uint64_t c = 0;
        for (int i = (int)e.size() - 1; i >= 0; i--) {
            uint64_t nc = e[i] & 1;
            e[i] = (e[i] >> 1) | (c << 63);
            c = nc;
        }
    }
    return r;
}

// Integer value of a known Val, sign-extended when it is signed.
// A value that does not fit in int64 saturates, so an out-of-range index misses.
inline int64_t v_to_i64(Val v) {
    if (v.w <= 64) {
        uint64_t m = mask(v.w);
        uint64_t u = v.v & m;
        if (v.sgn && v.w < 64 && ((u >> (v.w - 1)) & 1)) u |= ~m;
        return (int64_t)u;
    }
    bool neg = v.sgn && v.w > 0 && bitAt(v, v.w - 1) == 1;
    for (int i = 1; i < limbCount(v.w); i++) {
        uint64_t m = limbMask(v.w, i);
        uint64_t got = limbV(v, i) & m;
        if (got != (neg ? m : 0)) return neg ? INT64_MIN : INT64_MAX;
    }
    if (!neg && v.v > (uint64_t)INT64_MAX) return INT64_MAX;
    return (int64_t)v.v;
}

// $random and $dist_uniform follow the algorithm that IEEE 1800-2023 Annex N
// defines, on 32-bit integers, so a seed gives the same values as other
// simulators. The seed steps as seed = 69069 * seed + 1.
inline double rtlUniform(int32_t& seed, int32_t start, int32_t end) {
    if (seed == 0) seed = 259341593;
    double a = 0.0, b = 2147483647.0;
    if (start < end) { a = start; b = end; }
    seed = (int32_t)(69069u * (uint32_t)seed + 1u);
    uint32_t bits = ((uint32_t)seed >> 9) | 0x3f800000u;
    float f;
    memcpy(&f, &bits, 4);
    double c = f;
    c = c + c * 0.00000011920928955078125;
    return (b - a) * (c - 1.0) + a;
}
inline int32_t rtlDistUniform(int32_t& seed, int32_t start, int32_t end) {
    if (start >= end) return start;
    auto flr = [](double r) { return r >= 0 ? (int64_t)r : (int64_t)(r - 1); };
    int64_t i;
    if (end != INT32_MAX) {
        int64_t e1 = (int64_t)end + 1;
        i = flr(rtlUniform(seed, start, (int32_t)e1));
        if (i < start) i = start;
        if (i >= e1) i = e1 - 1;
    } else if (start != INT32_MIN) {
        int64_t s1 = (int64_t)start - 1;
        i = flr(rtlUniform(seed, (int32_t)s1, end) + 1.0);
        if (i <= s1) i = s1 + 1;
        if (i > end) i = end;
    } else {
        double r = (rtlUniform(seed, start, end) + 2147483648.0) / 4294967295.0;
        r = r * 4294967296.0 - 2147483648.0;
        i = flr(r);
    }
    return (int32_t)i;
}
inline int32_t& globalRandomSeed() { static int32_t s = 0; return s; }
// The other Annex N distributions, in the same 32-bit arithmetic.
inline double rtlNormal(int32_t& seed, int32_t mean, int32_t dev) {
    double v1 = 0, v2 = 0, s = 1.0;
    while (s >= 1.0 || s == 0.0) {
        v1 = rtlUniform(seed, -1, 1);
        v2 = rtlUniform(seed, -1, 1);
        s = v1 * v1 + v2 * v2;
    }
    s = v1 * std::sqrt(-2.0 * std::log(s) / s);
    return s * (double)dev + (double)mean;
}
inline double rtlExponential(int32_t& seed, int32_t mean) {
    double n = rtlUniform(seed, 0, 1);
    if (n != 0) n = -std::log(n) * mean;
    return n;
}
inline int32_t rtlPoisson(int32_t& seed, int32_t mean) {
    int32_t n = 0;
    double p = std::exp(-(double)mean), q = rtlUniform(seed, 0, 1);
    while (p < q) {
        n++;
        q = rtlUniform(seed, 0, 1) * q;
    }
    return n;
}
inline double rtlChiSquare(int32_t& seed, int32_t df) {
    double x = 0.0;
    if (df % 2) { x = rtlNormal(seed, 0, 1); x = x * x; }
    for (int32_t k = 2; k <= df; k += 2) x = x + 2 * rtlExponential(seed, 1);
    return x;
}
inline double rtlT(int32_t& seed, int32_t df) {
    double chi2 = rtlChiSquare(seed, df);
    double root = std::sqrt(chi2 / (double)df);
    return rtlNormal(seed, 0, 1) / root;
}
inline double rtlErlang(int32_t& seed, int32_t k, int32_t mean) {
    double x = 1.0;
    for (int32_t i = 1; i <= k; i++) x = x * rtlUniform(seed, 0, 1);
    return -(double)mean * std::log(x) / (double)k;
}
// Round half away from zero, as the rtl_dist_* wrappers do.
inline int32_t rtlRound(double r) { return r >= 0 ? (int32_t)(r + 0.5) : -(int32_t)(-r + 0.5); }
inline void rtlWarn(const char* what) { std::cerr << "WARNING: " << what << "\n"; }
// $urandom: the generator is implementation-defined (18.13). minisim uses
// one 64-bit xorshift* stream, seeded by -seed (default 1), so a run repeats.
// Random stability (18.14.2): every process (thread) has its own generator.
// g_threadRng is the running process's; with none running, the global one.
inline uint64_t& globalRandomState() { static uint64_t s = 0x9E3779B97F4A7C15ull; return s; }
inline uint64_t* g_threadRng = nullptr;
inline uint64_t& urandomState() { return g_threadRng ? *g_threadRng : globalRandomState(); }
inline uint32_t urandomNext(uint64_t& s) {
    s ^= s >> 12; s ^= s << 25; s ^= s >> 27;
    return (uint32_t)((s * 0x2545F4914F6CDD1Dull) >> 32);
}
// Random stability (18.14.3): every object has its own generator, seeded
// from the $urandom stream when the object is made; its randomize() and
// srandom() use that one.
inline std::unordered_map<int, uint64_t>& objRng() { static std::unordered_map<int, uint64_t> m; return m; }
inline uint64_t seedState(uint64_t seed) {
    uint64_t s = (seed + 1) * 0x9E3779B97F4A7C15ull;
    return s ? s : 1;
}
// Runtime plusargs (21.6): every +arg on the command line, without the +.
inline std::vector<std::string>& plusArgs() { static std::vector<std::string> v; return v; }
inline const std::string* findPlusArg(const std::string& prefix) {
    for (const auto& p : plusArgs())
        if (p.compare(0, prefix.size(), prefix) == 0) return &p;
    return nullptr;
}
// Open files for $fopen (21.3.1): 32-bit descriptors and multichannel bits.
struct FileTab {
    std::vector<FILE*> fds{nullptr, nullptr, nullptr};   // fd 0x80000000 + i
    std::vector<FILE*> mcd = std::vector<FILE*>(31, nullptr);   // channel bit i (bit 0 is stdout)
};
inline FileTab& files() { static FileTab t; return t; }
inline FILE* fdFile(uint32_t fd) {
    if (!(fd & 0x80000000u)) return nullptr;
    uint32_t i = fd & 0x7fffffffu;
    if (i == 0) return stdin;
    if (i == 1) return stdout;
    if (i == 2) return stderr;
    return i < files().fds.size() ? files().fds[i] : nullptr;
}
inline void fileWrite(uint32_t fd, const std::string& t) {
    if (fd & 0x80000000u) {
        uint32_t i = fd & 0x7fffffffu;
        if (i == 1) { std::cout << t; return; }
        if (i == 2) { std::cout.flush(); std::cerr << t; return; }
        if (FILE* f = fdFile(fd)) fwrite(t.data(), 1, t.size(), f);
        return;
    }
    if (fd & 1) std::cout << t;
    for (int b = 1; b < 31; b++)
        if ((fd >> b) & 1 && files().mcd[b]) fwrite(t.data(), 1, t.size(), files().mcd[b]);
}
inline std::string& scanText() { static std::string s; return s; }
inline std::string& freadBuf() { static std::string s; return s; }
// $fclose cancels the $fstrobe / $fmonitor output to the closed descriptor (21.3.1).
inline void (*g_fcloseHook)(uint32_t fd) = nullptr;
// The first n bytes of `b` (zero past its end) as an unsigned big-endian value of w bits.
inline Val bytesValue(const std::string& b, size_t n, int w) {
    int bw = (int)n * 8;
    Val v = make(0, 0, std::max(bw, 1), 0, false);
    if (bw > 64) v = maskWidth(v, bw);
    for (size_t k = 0; k < n; k++) {
        unsigned char c = k < b.size() ? (unsigned char)b[k] : 0;
        for (int j = 0; j < 8; j++) setBit(v, bw - 8 * (int)(k + 1) + j, (c >> j) & 1);
    }
    return v_resize(v, w, false);
}
inline std::vector<Val>& scanOut() { static std::vector<Val> v; return v; }
// $fscanf / $sscanf (21.3.4) from a character source: next() gives a char or
// EOF, back() returns the last one. The values read go to scanOut(); returns
// the number of conversions, or -1 if the input ended before the first.
template <typename Next, typename Back>
inline int scanFormat(const std::string& fmt, Next next, Back back) {
    scanOut().clear();
    int n = 0;
    bool any = false, eof = false;
    auto skipWs = [&] {
        int c;
        while ((c = next()) != EOF && isspace(c)) {}
        if (c == EOF) eof = true; else back(c);
    };
    for (size_t i = 0; i < fmt.size(); i++) {
        char f = fmt[i];
        if (isspace((unsigned char)f)) { skipWs(); continue; }
        if (f != '%' || i + 1 >= fmt.size()) {
            int c = next();
            if (c != (unsigned char)f) { if (c == EOF) eof = true; else back(c); break; }
            continue;
        }
        i++;
        if (fmt[i] == '%') {
            skipWs();
            int c = next();
            if (c != '%') { if (c != EOF) back(c); break; }
            continue;
        }
        bool skip = false;
        if (fmt[i] == '*') { skip = true; i++; }
        int width = 0;
        while (i < fmt.size() && isdigit((unsigned char)fmt[i])) width = width * 10 + (fmt[i++] - '0');
        if (i >= fmt.size()) break;
        char cv = (char)tolower((unsigned char)fmt[i]);
        if (cv == 'm') { if (!skip) { scanOut().push_back(mkstr("")); n++; } continue; }
        if (cv == '\x01' || cv == '\x02') {   // %u / %z: `width` bits in whole 32-bit words, LSB word first, 2- or 4-value (21.3.4.3)
            bool four = cv == '\x02';
            int bits = width > 0 ? width : 32;
            int words = (bits + 31) / 32;
            std::vector<uint32_t> raw;
            bool full = true;
            for (int wd = 0; wd < words * (four ? 2 : 1) && full; wd++) {
                uint32_t u = 0;
                for (int b = 0; b < 4; b++) {
                    int c = next();
                    if (c == EOF) { full = false; break; }
                    u |= (uint32_t)(unsigned char)c << (8 * b);
                }
                raw.push_back(u);
            }
            if (!full) { if (!any) eof = true; break; }
            any = true;
            if (skip) continue;
            Val v = v_resize(make(0, 0, 32, 0), words * 32, false);
            for (int wd = 0; wd < words; wd++) {
                uint32_t a = four ? raw[(size_t)wd * 2] : raw[(size_t)wd], bv = four ? raw[(size_t)wd * 2 + 1] : 0;
                Val part = make(a & ~bv, bv, 32, ~a & bv);   // vecval: b=1 is x (a=1) or z (a=0)
                v = v_insert(v, part, wd * 32 + 31, wd * 32);
            }
            if (bits < words * 32) v = v_resize(v, bits, false);
            scanOut().push_back(v);
            n++;
            continue;
        }
        int tUnit = 0, tPrec = 0;   // %t: the calling module's time unit and precision, written after it by the lowering
        if (cv == '\x03') {
            if (i + 2 >= fmt.size()) break;
            tUnit = fmt[i + 1] - 64;
            tPrec = fmt[i + 2] - 64;
            i += 2;
        }
        if (cv != 'c') skipWs();
        if (eof) break;
        std::string tok;
        int lim = width > 0 ? width : (cv == 'c' ? 1 : 1 << 30);
        auto ok = [&](int c) {
            switch (cv) {
                case 'c': return true;
                case 's': return !isspace(c);
                case 'd': case 'u': case 't': return isdigit(c) || ((c == '-' || c == '+') && tok.empty()) || c == '_' ||
                                           strchr("xXzZ?", c) != nullptr;
                case 'h': case 'x': return isxdigit(c) || c == '_' || strchr("xXzZ?", c) != nullptr;
                case 'o': return (c >= '0' && c <= '7') || c == '_' || strchr("xXzZ?", c) != nullptr;
                case 'b': return c == '0' || c == '1' || c == '_' || strchr("xXzZ?", c) != nullptr;
                case 'f': case 'e': case 'g': case '\x03': return isdigit(c) || strchr("+-.eE", c) != nullptr;
                default: return false;
            }
        };
        int c;
        while ((int)tok.size() < lim && (c = next()) != EOF) {
            if (!ok(c)) { back(c); break; }
            tok += (char)c;
        }
        if (tok.empty()) { if (!any && c == EOF) eof = true; break; }
        // A number needs a digit (or x / z): "_" or a lone sign is a matching failure.
        if (cv != 's' && cv != 'c' && tok.find_first_not_of("_+-") == std::string::npos) break;
        any = true;
        if (skip) continue;
        Val v;
        if (cv == 's') v = mkstr(tok);
        else if (cv == 'c') v = make((unsigned char)tok[0], 0, 8, 0);
        else if (cv == 'f' || cv == 'e' || cv == 'g') v = mkreal(atof(tok.c_str()));
        else if (cv == '\x03') {   // %t (21.3.4.3): a number in $timeformat units, rounded to its
                                    // precision, then in the module's units, rounded to its precision
            const TimeFmt& tf = timeFmt();
            auto roundTo = [](double d, int digits) {
                double p = std::pow(10.0, digits);
                double x = d * p;
                return std::round(x + (x < 0 ? -1 : 1) * std::fabs(x) * 1e-12) / p;
            };
            double d = roundTo(atof(tok.c_str()), std::max(0, tf.prec));
            d *= std::pow(10.0, tf.units - tUnit);
            v = mkreal(roundTo(d, tUnit - tPrec));
        }
        else {
            int bits = cv == 'h' || cv == 'x' ? 4 : cv == 'o' ? 3 : cv == 'b' ? 1 : 0;
            uint64_t val = 0, x = 0, z = 0;
            bool neg = false;
            size_t k = 0;
            if (!bits && (tok[0] == '-' || tok[0] == '+')) { neg = tok[0] == '-'; k = 1; }
            bool unk = false;
            for (; k < tok.size(); k++) {
                char d = (char)tolower((unsigned char)tok[k]);
                if (d == '_') continue;
                if (!bits) {
                    if (d == 'x' || d == 'z' || d == '?') { unk = true; continue; }
                    val = val * 10 + (d - '0');
                    continue;
                }
                uint64_t m = (1ull << bits) - 1;
                val <<= bits; x <<= bits; z <<= bits;
                if (d == 'x') x |= m;
                else if (d == 'z' || d == '?') { x |= m; z |= m; }
                else val |= (uint64_t)(isdigit((unsigned char)d) ? d - '0' : d - 'a' + 10);
            }
            if (neg) val = ~val + 1;
            v = unk ? allx(64) : make(val, x, 64, z);
            // More digits than 64 bits hold (a 128-bit %h): build the value
            // digit by digit at its full width.
            size_t nd = 0;
            for (size_t q = (!bits && (tok[0] == '-' || tok[0] == '+')) ? 1 : 0; q < tok.size(); q++) nd += tok[q] != '_';
            if (bits && nd * bits > 64) {
                int W = (int)(nd * bits);
                Val acc = v_resize(make(0, 0, 64, 0), W, false);
                int pos = 0;
                for (size_t q = tok.size(); q-- > 0;) {
                    char d = (char)tolower((unsigned char)tok[q]);
                    if (d == '_') continue;
                    uint64_t m = (1ull << bits) - 1;
                    Val part = d == 'x' ? make(0, m, bits, 0)
                             : (d == 'z' || d == '?') ? make(0, m, bits, m)
                             : make((uint64_t)(isdigit((unsigned char)d) ? d - '0' : d - 'a' + 10), 0, bits, 0);
                    acc = v_insert(acc, part, pos + bits - 1, pos);
                    pos += bits;
                }
                v = acc;
            } else if (!bits && !unk && nd > 18) {
                int W = (int)(nd * 3.33) + 2;
                Val acc = v_resize(make(0, 0, 64, 0), W, false), ten = v_resize(make(10, 0, 64, 0), W, false);
                for (size_t q = neg || tok[0] == '+' ? 1 : 0; q < tok.size(); q++)
                    if (tok[q] != '_') acc = v_add(v_mul(acc, ten), v_resize(make((uint64_t)(tok[q] - '0'), 0, 64, 0), W, false));
                if (neg) acc = v_sub(v_resize(make(0, 0, 64, 0), W, false), acc);
                v = acc;
            }
            v.sgn = !bits;
        }
        scanOut().push_back(v);
        n++;
    }
    return (n == 0 && eof) ? -1 : n;
}
inline int eventNew();   // below FrameLayout
inline Val v_sysfn(int id, int ctl, const std::vector<Val>& a) {
    auto u64 = [](const Val& v) { return v.v & ~v.x & mask(std::min(64, v.w)); };
    auto i32 = [&](const Val& v) { return (int32_t)(uint32_t)u64(v); };
    auto sint = [](int64_t x) { Val r = make((uint64_t)(uint32_t)x, 0, 32, 0); r.sgn = true; return r; };
    switch (id) {
        case SF_XPROP_EDGE: {
            bool def = false, amb = false;
            for (const Val& x : a) {
                int c = g_edgeClass ? g_edgeClass((int)(x.v >> 2), (x.v >> 1) & 1, x.v & 1) : 0;
                def |= c == 1;
                amb |= c == 2;
            }
            return mk(!def && amb, 1);
        }
        case SF_CLOG2: {
            if (anyX(a[0])) return xfill(32, true);
            // the ceiling of log2, for a value up to its full width
            int top = -1, ones = 0;
            for (int b = 0; b < a[0].w; b++) if (bitAt(a[0], b) == 1) { top = b; ones++; }
            return sint(top < 0 ? 0 : ones == 1 ? top : top + 1);
        }
        case SF_COUNTBITS: {
            int n = 0;
            for (int b = 0; b < a[0].w; b++) if (ctl & (1 << bitAt(a[0], b))) n++;
            return sint(n);
        }
        case SF_RANDOM: return sint(rtlDistUniform(globalRandomSeed(), INT32_MIN, INT32_MAX));
        case SF_RANDOM_SEED:
        case SF_DIST_UNIFORM: {
            int32_t seed = i32(a[0]);
            int32_t r = id == SF_RANDOM_SEED ? rtlDistUniform(seed, INT32_MIN, INT32_MAX)
                                             : rtlDistUniform(seed, i32(a[1]), i32(a[2]));
            return make(((uint64_t)(uint32_t)seed << 32) | (uint32_t)r, 0, 64, 0);
        }
        case SF_DIST_NORMAL: case SF_DIST_EXPONENTIAL: case SF_DIST_POISSON:
        case SF_DIST_CHI_SQUARE: case SF_DIST_T: case SF_DIST_ERLANG: {
            int32_t seed = i32(a[0]), r = 0;
            int32_t p1 = a.size() > 1 ? i32(a[1]) : 0, p2 = a.size() > 2 ? i32(a[2]) : 0;
            switch (id) {
                case SF_DIST_NORMAL: r = rtlRound(rtlNormal(seed, p1, p2)); break;
                case SF_DIST_EXPONENTIAL:
                    if (p1 > 0) r = rtlRound(rtlExponential(seed, p1));
                    else rtlWarn("Exponential distribution must have a positive mean");
                    break;
                case SF_DIST_POISSON:
                    if (p1 > 0) r = rtlPoisson(seed, p1);
                    else rtlWarn("Poisson distribution must have a positive mean");
                    break;
                case SF_DIST_CHI_SQUARE:
                    if (p1 > 0) r = rtlRound(rtlChiSquare(seed, p1));
                    else rtlWarn("Chi_square distribution must have positive degree of freedom");
                    break;
                case SF_DIST_T:
                    if (p1 > 0) r = rtlRound(rtlT(seed, p1));
                    else rtlWarn("t distribution must have positive degree of freedom");
                    break;
                default:
                    if (p1 > 0) r = rtlRound(rtlErlang(seed, p1, p2));
                    else rtlWarn("k-stage erlangian distribution must have positive k");
                    break;
            }
            return make(((uint64_t)(uint32_t)seed << 32) | (uint32_t)r, 0, 64, 0);
        }
        case SF_QUEUE: {   // 20.15: stochastic queues
            struct QEntry { int32_t job, inform; uint64_t at; };
            struct Q { int type = 1; int64_t max = 0; std::deque<QEntry> e; uint64_t arrivals = 0, firstAt = 0, lastAt = 0;
                       size_t maxLen = 0; uint64_t removed = 0, waitSum = 0, minWait = 0; };
            static std::map<int32_t, Q> qs;
            static std::mutex mu;
            static thread_local int32_t lastJob = 0, lastInform = 0, lastExam = 0;
            static thread_local bool lastExamX = false;   // the statistic has no value yet: x
            if (ctl == 3) return sint(lastJob);
            if (ctl == 4) return sint(lastInform);
            if (ctl == 7) return lastExamX ? make(0, 0xffffffffull, 32, 0, true) : sint(lastExam);
            std::lock_guard<std::mutex> lk(mu);
            int32_t qid = i32(a[0]);
            if (ctl == 0) {
                int32_t type = i32(a[1]), max = i32(a[2]);
                if (type != 1 && type != 2) return sint(4);
                if (max <= 0) return sint(5);
                if (qs.count(qid)) return sint(6);
                Q q; q.type = type; q.max = max;
                qs[qid] = q;
                return sint(0);
            }
            auto it = qs.find(qid);
            if (it == qs.end()) return ctl == 5 ? make(2, 0, 64, 0) : sint(2);
            Q& q = it->second;
            switch (ctl) {
                case 1:
                    if ((int64_t)q.e.size() >= q.max) return sint(1);
                    q.e.push_back({i32(a[1]), i32(a[2]), g_simTime});
                    if (!q.arrivals) q.firstAt = g_simTime;
                    q.arrivals++; q.lastAt = g_simTime;
                    q.maxLen = std::max(q.maxLen, q.e.size());
                    return sint(0);
                case 2: {
                    if (q.e.empty()) return sint(3);
                    QEntry en = q.type == 1 ? q.e.front() : q.e.back();
                    if (q.type == 1) q.e.pop_front(); else q.e.pop_back();
                    uint64_t w = g_simTime - en.at;
                    q.minWait = q.removed ? std::min(q.minWait, w) : w;
                    q.removed++; q.waitSum += w;
                    lastJob = en.job; lastInform = en.inform;
                    return sint(0);
                }
                case 5: return make(((uint64_t)((int64_t)q.e.size() >= q.max ? 1 : 0) << 32), 0, 64, 0);
                case 6: {
                    uint64_t tpu = a.size() > 2 && u64(a[2]) ? u64(a[2]) : 1;
                    // A statistic with nothing to measure yet (no second
                    // arrival, no job removed, an empty queue) is x. The
                    // average wait counts the jobs still waiting, up to now.
                    // Times are in the caller's time unit, truncated.
                    uint64_t v = 0;
                    lastExamX = false;
                    switch (i32(a[1])) {
                        case 1: lastExam = (int32_t)q.e.size(); return sint(0);
                        case 2: lastExamX = q.arrivals < 2; if (!lastExamX) v = (q.lastAt - q.firstAt) / (q.arrivals - 1); break;
                        case 3: lastExam = (int32_t)q.maxLen; return sint(0);
                        case 4: lastExamX = !q.removed; v = q.minWait; break;
                        case 5: lastExamX = q.e.empty(); for (auto& en : q.e) v = std::max(v, g_simTime - en.at); break;
                        case 6: {
                            uint64_t sum = q.waitSum, n = q.removed + q.e.size();
                            for (auto& en : q.e) sum += g_simTime - en.at;
                            lastExamX = !n;
                            if (n) v = sum / n;
                            break;
                        }
                        default: lastExam = 0; return sint(0);
                    }
                    lastExam = (int32_t)(v / tpu);
                    return sint(0);
                }
            }
            return sint(0);
        }
        case SF_TR: return trrec::op(ctl, a);
        case SF_SYSTEM: {   // 20.17: run the command in a shell; the result is its exit status
            Val c = a.empty() ? mkstr("") : a[0];
            c.str = true;
            std::cout.flush();
            fflush(stdout);
            int st = std::system(v_str(c).c_str());
            if (a.empty()) return sint(st != 0);   // $system() with no command: is a shell there
            return sint(st == -1 ? -1 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
        }
        case SF_URANDOM: return make(urandomNext(urandomState()), 0, 32, 0);
        case SF_OBJ_SRANDOM:
            objRng()[(int)u64(a[0])] = seedState(u64(a[1]));
            return make(0, 0, 32, 0);
        case SF_OBJ_GETSTATE: {
            char b[32];
            snprintf(b, sizeof b, "MS%016llx", (unsigned long long)objRng()[(int)u64(a[0])]);
            return mkstr(b);
        }
        case SF_OBJ_SETSTATE: {
            const std::string& t = v_str(a[1]);
            if (t.size() == 18 && t[0] == 'M' && t[1] == 'S') objRng()[(int)u64(a[0])] = std::stoull(t.substr(2), nullptr, 16);
            return make(0, 0, 32, 0);
        }
        case SF_URANDOM_SEED: {
            uint64_t s = (u64(a[0]) + 1) * 0x9E3779B97F4A7C15ull;
            if (!s) s = 1;
            urandomState() = s;
            return make(urandomNext(urandomState()), 0, 32, 0);
        }
        case SF_URANDOM_RANGE: {
            uint32_t hi = (uint32_t)u64(a[0]), lo = a.size() > 1 ? (uint32_t)u64(a[1]) : 0;
            if (hi < lo) std::swap(hi, lo);
            uint64_t span = (uint64_t)hi - lo + 1;
            uint32_t r = urandomNext(urandomState());
            return make(lo + (uint32_t)(r % span), 0, 32, 0);
        }
        case SF_PLUS_TEST: {
            Val p = a[0]; p.str = true;
            return make(findPlusArg(v_str(p)) ? 1 : 0, 0, 32, 0, true);
        }
        case SF_FOPEN: {
            Val nm = a[0]; nm.str = true;
            std::string name = v_str(nm), mode = "w";
            if (ctl) { Val m = a[1]; m.str = true; mode = v_str(m); }
            for (char& ch : mode) if (ch == 'b') ch = 'b';
            FILE* f = fopen(name.c_str(), mode.c_str());
            if (!f) return make(0, 0, 32, 0, true);
            if (ctl) {   // a file descriptor
                auto& fds = files().fds;
                size_t i = 3;
                while (i < fds.size() && fds[i]) i++;
                if (i == fds.size()) fds.push_back(nullptr);
                fds[i] = f;
                return make(0x80000000u | (uint32_t)i, 0, 32, 0, true);
            }
            for (int b = 1; b < 31; b++)   // a multichannel descriptor
                if (!files().mcd[b]) { files().mcd[b] = f; return make(1u << b, 0, 32, 0, true); }
            fclose(f);
            return make(0, 0, 32, 0, true);
        }
        case SF_FCLOSE: {
            uint32_t fd = (uint32_t)u64(a[0]);
            if (g_fcloseHook) g_fcloseHook(fd);
            if (fd & 0x80000000u) {
                uint32_t i = fd & 0x7fffffffu;
                if (i >= 3 && i < files().fds.size() && files().fds[i]) { fclose(files().fds[i]); files().fds[i] = nullptr; }
            } else {
                for (int b = 1; b < 31; b++)
                    if ((fd >> b) & 1 && files().mcd[b]) { fclose(files().mcd[b]); files().mcd[b] = nullptr; }
            }
            return make(0, 0, 1, 0);
        }
        case SF_FREAD: {
            FILE* f = fdFile((uint32_t)u64(a[0]));
            size_t n = (size_t)u64(a[1]);
            std::string& b = freadBuf();
            b.assign(n, '\0');
            size_t got = f && n ? fread(b.data(), 1, n, f) : 0;
            b.resize(got);
            return sint((int64_t)got);
        }
        case SF_FREAD_GET: return bytesValue(freadBuf(), (size_t)(ctl + 7) / 8, ctl);
        case SF_FWRITE: {
            Val t = a[1]; t.str = true;
            fileWrite((uint32_t)u64(a[0]), v_str(t) + (ctl ? "\n" : ""));
            return make(0, 0, 1, 0);
        }
        case SF_FFLUSH: {
            std::cout.flush();
            if (a.empty()) { fflush(nullptr); return make(0, 0, 1, 0); }
            uint32_t fd = (uint32_t)u64(a[0]);
            if (FILE* f = fdFile(fd)) fflush(f);
            else for (int b = 1; b < 31; b++) if ((fd >> b) & 1 && files().mcd[b]) fflush(files().mcd[b]);
            return make(0, 0, 1, 0);
        }
        case SF_FGETC: {
            FILE* f = fdFile((uint32_t)u64(a[0]));
            int c = f ? fgetc(f) : EOF;
            return sint(c == EOF ? -1 : c);
        }
        case SF_UNGETC: {
            FILE* f = fdFile((uint32_t)u64(a[1]));
            int c = f ? ungetc((int)(u64(a[0]) & 0xff), f) : EOF;
            return sint(c == EOF ? -1 : 0);
        }
        case SF_FERROR: {
            uint32_t fd = (uint32_t)u64(a[0]);
            // a multichannel descriptor (bits 30:0, bit 31 clear) or an open file
            bool ok = (!(fd & 0x80000000u) && fd != 0) || fdFile(fd) != nullptr;
            return sint(ok ? 0 : EBADF);
        }
        case SF_FEOF: {
            FILE* f = fdFile((uint32_t)u64(a[0]));
            if (!f) return sint(1);
            int c = fgetc(f);
            if (c == EOF) return sint(1);
            ungetc(c, f);
            return sint(0);
        }
        case SF_FGETS: {
            FILE* f = fdFile((uint32_t)u64(a[0]));
            scanText().clear();
            int c;
            while (f && (c = fgetc(f)) != EOF) {
                scanText() += (char)c;
                if (c == '\n') break;
            }
            return sint((int)scanText().size());
        }
        case SF_SCAN: {
            Val fm = a[1]; fm.str = true;
            std::string fmt = v_str(fm);
            if (ctl) {
                FILE* f = fdFile((uint32_t)u64(a[0]));
                if (!f) return sint(-1);
                return sint(scanFormat(fmt, [&] { return fgetc(f); }, [&](int c) { ungetc(c, f); }));
            }
            Val sv = a[0]; sv.str = true;
            std::string src = v_str(sv);
            size_t p = 0;
            return sint(scanFormat(fmt, [&] { return p < src.size() ? (int)(unsigned char)src[p++] : (p++, EOF); },
                                   [&](int) { p--; }));
        }
        case SF_SCAN_GET: {
            size_t k = (size_t)u64(a[0]);
            return k < scanOut().size() ? scanOut()[k] : xfill(64, false);
        }
        case SF_SCAN_TEXT: return mkstr(scanText());
        case SF_FTELL: {
            FILE* f = fdFile((uint32_t)u64(a[0]));
            return sint(f ? (int)ftell(f) : -1);
        }
        case SF_FSEEK: {
            FILE* f = fdFile((uint32_t)u64(a[0]));
            int wh = a.size() > 2 ? (int)u64(a[2]) : 0;
            int64_t off = a.size() > 1 ? (int64_t)(int32_t)(uint32_t)u64(a[1]) : 0;
            int r = f ? fseek(f, off, wh == 1 ? SEEK_CUR : wh == 2 ? SEEK_END : SEEK_SET) : -1;
            return sint(r == 0 ? 0 : -1);
        }
        case SF_SR2BITS: { float f = (float)v_real(a[0]); uint32_t b; memcpy(&b, &f, 4); return make(b, 0, 32, 0); }
        case SF_CG: return g_cgHook ? g_cgHook(ctl, a) : mkreal(0);
        case SF_ANNEXD: return g_annexHook ? g_annexHook(ctl, a) : sint(0);
        case SF_COVAPI: return g_covApiHook ? g_covApiHook(ctl, a) : make(0, 0, 32, 0, true);
        case SF_UPF: return g_upfHook ? g_upfHook(ctl, a) : make(0, 0, 1, 0);
        case SF_SDF: {
            std::vector<std::string> args;
            for (const Val& x : a) { Val t = x; t.str = true; args.push_back(v_str(t)); }
            if (g_sdfHook) g_sdfHook(args);
            return sint(0);
        }
        case SF_VALUE_WIDTH: return mk((uint64_t)a[0].w, 32);
        case SF_TO_2STATE: return v_to_2state(a[0]);
        case SF_BITS2SR: { uint32_t b = (uint32_t)u64(a[0]); float f; memcpy(&f, &b, 4); return mkreal(f); }
        case SF_TIMEFORMAT: {
            TimeFmt& t = timeFmt();
            auto i64 = [&](const Val& v) { return v_to_i64(v); };
            if (a.empty()) { t.units = t.tickExp; t.prec = 0; t.suffix.clear(); t.width = 20; }
            if (a.size() > 0) t.units = (int)i64(a[0]);
            if (a.size() > 1) t.prec = (int)i64(a[1]);
            if (a.size() > 2) { Val s = a[2]; s.str = true; t.suffix = v_str(s); }
            if (a.size() > 3) t.width = (int)i64(a[3]);
            return make(0, 0, 1, 0);
        }
        case SF_EVENT_NEW: return make((uint64_t)eventNew() + 1, 0, 64);   // an event element of a container, made on first use
        case SF_PLUS_FMT: {   // "name=%5h": the text before %, or the letter (lowercase, x as h; 0 if none)
            Val p = a[0]; p.str = true;
            std::string f = v_str(p);
            size_t pc = f.find('%');
            if (ctl == 0) return mkstr(pc == std::string::npos ? f : f.substr(0, pc));
            if (pc == std::string::npos) return make(0, 0, 32, 0, true);
            size_t q = pc + 1;
            while (q < f.size() && isdigit((unsigned char)f[q])) q++;
            int c = q < f.size() ? tolower((unsigned char)f[q]) : 0;
            if (c == 'x') c = 'h';
            return make((uint64_t)c, 0, 32, 0, true);
        }
        case SF_PLUS_VALUE: {   // the caller has checked that a match exists
            Val p = a[0]; p.str = true;
            const std::string& pre = v_str(p);
            const std::string* m = findPlusArg(pre);
            std::string t = m ? m->substr(pre.size()) : "";
            if (ctl == 's') return mkstr(t);
            if (ctl == 'f' || ctl == 'e' || ctl == 'g') { Val r = make(0, 0, 64, 0); double d = atof(t.c_str()); memcpy(&r.v, &d, 8); r.real = true; return r; }
            // A number: read as $sscanf would, at any width (21.6, 21.3.4.3).
            size_t pos = 0;
            int got = scanFormat(std::string("%") + (char)(ctl == 'x' ? 'h' : ctl),
                                 [&]() -> int { return pos < t.size() ? (unsigned char)t[pos++] : EOF; },
                                 [&](int) { if (pos) pos--; });
            if (got <= 0 || scanOut().empty()) { Val r = make(0, 0, 64, 0); r.sgn = ctl == 'd'; return r; }
            return scanOut()[0];
        }
    }
    return xfill(32, false);
}

// ---- frames: automatic variables (6.21, 13.3.2) and class objects (8) ----
// A static variable is a signal with a fixed id. An automatic variable lives
// in a frame: a block of signals allocated when its subroutine is called (or
// its fork branch starts) and freed when the last user is done with it. Code
// refers to a frame slot with a relative id, resolved by R() at run time:
//   kRel | mode << 26 | offset
// mode 0..7: the frame `mode` levels up from the running one (a fork branch
//            reaches its parent's locals at depth 1),
// mode 8:    a property of `this` (the running method's object),
// mode 9:    a slot of the frame that the last call returned from (the
//            caller copies a function result and output arguments from it),
// mode 10:   indirect: signal `offset` holds the signal id,
// mode 11+d: indirect: slot `offset` of the frame d levels up (d < 5) holds
//            the signal id. Op::Addr makes such an id for a property reached
//            through a handle (h.q, h.a[i]); a `ref` argument (13.5.2)
//            holds its actual's id. The slot holds id + 1, so 0 is null.
// An object is a block of signals too; a handle holds its first signal id
// (0 is null). Every relative id stays inside its mode as long as the
// offset is below 2^26, so arr->base + k still resolves correctly.
constexpr int kRel = 1 << 30;
constexpr int kRelOffBits = 26;
constexpr int kRelThis = 8, kRelRet = 9, kRelIndSig = 10, kRelIndFrame = 11;   // kRelIndFrame + depth, up to 15
inline int relSig(int mode, int off) { return kRel | (mode << kRelOffBits) | off; }
inline bool isRel(int s) { return s >= kRel; }
inline int relMode(int s) { return (s >> kRelOffBits) & 15; }
inline int relOff(int s) { return s & ((1 << kRelOffBits) - 1); }
// Slot shape of a frame: widths, initial values, containers. Shared by every
// frame of one subroutine; freed frames go back to `pool` and are reused.
struct FrameLayout {
    std::vector<int> w;              // width of each slot
    std::vector<Val> init;           // its value when the frame is allocated
    std::vector<std::pair<int, DynObj>> dyn;   // container slots and their empty shape
    std::vector<int> noCopy;         // slots a shallow copy leaves at their initial value
    // gc: a class layout's slots that can hold a class handle (a handle,
    // an unpacked struct with one, a container of them). gcTyped: set for class
    // layouts; the collector then reads only these slots of an object.
    std::vector<char> gcRef;
    bool gcTyped = false;
    void gcMark(size_t from, size_t to) { if (gcRef.size() < to) gcRef.resize(to, 0); for (size_t k = from; k < to; k++) gcRef[k] = 1; }
    std::string name;                // for messages
    mutable std::vector<int> pool;   // first signal of each free frame
    int add(int width, Val v) { w.push_back(width); init.push_back(v); return (int)w.size() - 1; }
};
// The kernel allocates frame signals (Sim::sig is not visible here).
inline int (*g_allocSigs)(const FrameLayout&) = nullptr;
inline void (*g_initSigs)(const FrameLayout&, int base) = nullptr;
inline void (*g_nullAccess)() = nullptr;
// A new event's two signals (count, trigger time), not triggered: the first one's id.
inline int eventNew() {
    static FrameLayout lay = [] { FrameLayout x; x.add(32, make(0, 0, 32)); x.add(64, make(0, 0, 64)); x.name = "event"; return x; }();
    int id = g_allocSigs(lay);
    if (g_initSigs) g_initSigs(lay, id);
    return id;
}
inline Val (*g_getSig)(int) = nullptr;

// Containers of containers (7.5, 7.10): an element holds the id of a
// container of its own, which is a signal too (its change count).
inline const FrameLayout& dynElemLay() {
    static FrameLayout l = [] { FrameLayout x; x.add(64, make(0, 0, 64)); return x; }();
    return l;
}
// A new element of d: an empty container when d holds containers.
// Element containers of an associative array made by a read of a missing key:
// not in the array until a write to them (dynAttach).
struct DynPending { int outer; Val key; };
inline std::unordered_map<int, DynPending>& dynPending() { static std::unordered_map<int, DynPending> m; return m; }
inline std::map<std::pair<int, DynKey>, int>& dynPendingAt() { static std::map<std::pair<int, DynKey>, int> m; return m; }
inline void dynAttach(int sig) {
    if (dynPending().empty()) return;
    auto it = dynPending().find(sig);
    if (it == dynPending().end()) return;
    DynPending p = it->second;
    dynPending().erase(it);
    DynObj& d = dynStore()[p.outer];
    DynKey k = d.key(p.key);
    dynPendingAt().erase(std::make_pair(p.outer, k));
    d.map.emplace(k, make((uint64_t)sig, 0, 64));
}
inline Val dynNewElem(const DynObj& d) {
    if (!d.elem) return d.dflt;
    int id = g_allocSigs(dynElemLay());
    if (g_initSigs) g_initSigs(dynElemLay(), id);
    DynObj o = *d.elem;
    o.vec.clear();
    o.map.clear();
    dynStore()[id] = std::move(o);
    return make((uint64_t)id, 0, 64);
}
// A copy of element v of d: a new container with copies of its elements.
inline Val dynCopyElem(const DynObj& d, const Val& v) {
    if (!d.elem) return v;
    Val n = dynNewElem(d);
    if (v.x || !v.v) return n;
    DynObj s = dynStore()[(int)v.v];   // a copy: making elements may add to the store
    DynObj& t = dynStore()[(int)n.v];
    for (const Val& e : s.vec) t.vec.push_back(dynCopyElem(s, e));
    for (const auto& [k, e] : s.map) t.map[k] = dynCopyElem(s, e);
    return n;
}
// d = s: the elements of s (none from an associative array into a list),
// within d's bound, each copied.
inline void dynAssign(DynObj& d, const DynObj& s0) {
    DynObj s = s0;   // s0 may be d itself, or move as elements are made
    if (d.kind == 2) {
        d.map.clear();
        for (const auto& [k, e] : s.map) d.map[k] = dynCopyElem(s, e);
        return;
    }
    d.vec.clear();
    if (s.kind == 2) return;
    for (const Val& e : s.vec) {
        if (d.bound >= 0 && (int64_t)d.vec.size() > d.bound) break;
        d.vec.push_back(dynCopyElem(s, e));
    }
}
inline bool (*g_isA)(int obj, int cls) = nullptr;   // is object obj of class cls or one derived from it
// > 0 while an Op::Addr computes an address: reading through a null handle
// there gives null (the access that uses the address reports it, if it runs).
inline int g_nullOk = 0;
inline int g_nullSig = 0;   // a signal that always holds 0, read in place of a null object's slot
// Set at exit: processes still waiting are destroyed after the lowered
// design (and its frame layouts) is gone, so their frames are not recycled.
inline bool g_framesDead = false;
struct Frame;
inline Frame& frameList();
// gc.inc: live frames are kept in a list for their `this`.
inline bool g_gcFrames = true;
// gc.inc: the bit offsets (mod 64) at which a class handle can sit inside a
// value wider than 64 bits (an unpacked struct member). Bit r: offset r.
inline uint64_t g_gcResMask = 1;
struct Frame {
    int base = 0;                    // first signal of this frame's slots
    int self = 0;                    // `this` (a handle), 0 outside methods
    const FrameLayout* lay = nullptr;
    std::shared_ptr<Frame> up;       // the lexically enclosing frame (fork branches)
    Frame* gcPrev = nullptr;
    Frame* gcNext = nullptr;
    Frame() {
        if (g_gcFrames) { Frame& h = frameList(); gcPrev = &h; gcNext = h.gcNext; if (gcNext) gcNext->gcPrev = this; h.gcNext = this; }
    }
    struct Sentinel {};
    explicit Frame(Sentinel) {}
    Frame(const Frame&) = delete;
    ~Frame() {
        if (gcPrev) { gcPrev->gcNext = gcNext; if (gcNext) gcNext->gcPrev = gcPrev; }
        if (lay && !lay->w.empty() && !g_framesDead) {
            lay->pool.push_back(base);
            if (g_gcFrames) gcPooledLayouts().insert(lay);   // gc: a pooled frame's slots are stale, not roots
        }
    }
    static std::unordered_set<const FrameLayout*>& gcPooledLayouts() {   // never destroyed, as frameList
        static auto* s = new std::unordered_set<const FrameLayout*>;
        return *s;
    }
};
inline Frame& frameList() { static Frame* h = new Frame(Frame::Sentinel{}); return *h; }   // never destroyed: frames may outlive statics at exit
inline void (*g_gcStep)() = nullptr;   // msim: reclaim class objects between time slots (gc.inc)
inline void (*g_snapStep)() = nullptr;   // failure snapshots between time slots (minisim.cpp snap::)
using FrameP = std::shared_ptr<Frame>;
inline FrameP newFrame(const FrameLayout* lay, FrameP up, int self) {
    auto f = std::make_shared<Frame>();
    f->lay = lay;
    f->up = std::move(up);
    f->self = self;
    if (lay && !lay->w.empty()) {
        if (!lay->pool.empty()) { f->base = lay->pool.back(); lay->pool.pop_back(); }
        else f->base = g_allocSigs(*lay);
        g_initSigs(*lay, f->base);
    }
    return f;
}
// The running process's frame and the frame its last call returned from.
// Only the kernel's main thread runs processes, so these are plain globals;
// exec() sets them before every instruction.
inline Frame* g_fr = nullptr;
inline Frame* g_ret = nullptr;
[[noreturn]] inline void relFail(const char* what) {
    fprintf(stderr, "internal error: %s\n", what);
    abort();
}
inline int relSlow(int s) {
    int m = relMode(s), off = relOff(s);
    if (m == kRelThis) {
        if (!g_fr || !g_fr->self) { if (g_nullAccess) g_nullAccess(); relFail("this outside a method"); }
        return g_fr->self + off;
    }
    if (m == kRelRet) {
        if (!g_ret) relFail("no returned frame");
        return g_ret->base + off;
    }
    if (m >= kRelIndSig) {
        int at = off;
        if (m >= kRelIndFrame) {
            Frame* f = g_fr;
            for (int d = 0; d < m - kRelIndFrame && f; d++) f = f->up.get();
            if (!f) relFail("indirect id outside a frame");
            at = f->base + off;
        }
        Val a = g_getSig(at);   // the signal id + 1; 0 is a null handle
        if (a.x || !a.v) {
            if (g_nullOk) return g_nullSig;
            if (g_nullAccess) g_nullAccess();
            relFail("null object access");
        }
        return (int)a.v - 1;
    }
    Frame* f = g_fr;
    for (int d = 0; d < m && f; d++) f = f->up.get();
    if (!f) relFail("automatic variable outside its frame");
    return f->base + off;
}
// The signal id a (possibly relative) id names right now.
inline int R(int s) { return s < kRel ? s : relSlow(s); }
// Every signal `e` reads, resolved now (a wait on automatic variables).
inline void collectAddrs(const std::shared_ptr<struct Expr>& e, std::vector<int>& out);

// Virtual interfaces (25.9): vifTab()[k][m] is the signal id of member m
// of interface instance k (k = 0: null), or -1.
inline std::vector<std::vector<int>>& vifTab() { static std::vector<std::vector<int>> t; return t; }
inline Val eval(const E& e, const Reader& rd) {
    auto k = [&](int i) { return eval(e->kids[i], rd); };
    switch (e->op) {
        case Op::Const: return e->k;
        case Op::Ref: {
            if (e->at) {   // h.x
                Val h = eval(e->at, rd);
                if (h.x || !h.v) {
                    if (g_nullOk) return make(0, 0, 64);
                    if (g_nullAccess) g_nullAccess();
                    relFail("null object access");
                }
                Val v = rd((int)h.v + e->sig);
                v.sgn = e->sgn;
                return v;
            }
            Val v = rd(R(e->sig));
            v.sgn = e->sgn;
            return v;
        }
        case Op::This: return make(g_fr ? (uint64_t)g_fr->self : 0, 0, 64);
        case Op::IsA: {
            Val h = k(0);
            if (h.x || !h.v) return mk(1, 1);
            return mk(g_isA ? g_isA((int)h.v, e->hi) : 0, 1);
        }
        case Op::AddrOf: return make((uint64_t)R(e->sig) + 1, 0, 64);
        case Op::VifSig: {
            Val h = k(0);
            const auto& tab = vifTab();
            if (h.x || !h.v || h.v >= tab.size() || (size_t)e->hi >= tab[h.v].size() || tab[h.v][(size_t)e->hi] < 0)
                return make(0, 0, 64);
            return make((uint64_t)tab[h.v][(size_t)e->hi] + 1, 0, 64);
        }
        case Op::Addr: {
            g_nullOk++;
            Val h = k(0);
            g_nullOk--;
            return make(h.x || !h.v ? 0 : h.v + (uint64_t)e->sig + 1, 0, 64);
        }
        case Op::Not: return v_not(k(0));
        case Op::And: return v_and(k(0), k(1));
        case Op::Or: return v_or(k(0), k(1));
        case Op::Xor: return v_xor(k(0), k(1));
        case Op::Add: return v_add(k(0), k(1));
        case Op::Sub: return v_sub(k(0), k(1));
        case Op::Mul: return v_mul(k(0), k(1));
        case Op::Div: return v_div(k(0), k(1));
        case Op::Mod: return v_mod(k(0), k(1));
        case Op::Eq: return v_eq(k(0), k(1));
        case Op::Ne: return v_ne(k(0), k(1));
        case Op::CaseEq: return v_case_eq(k(0), k(1));
        case Op::CaseZEq: return v_casez_eq(k(0), k(1));
        case Op::CaseXEq: return v_casex_eq(k(0), k(1));
        case Op::Lt: return v_lt(k(0), k(1));
        case Op::WildEq: return v_wild_eq(k(0), k(1));
        case Op::FAdd: return mkreal(v_real(k(0)) + v_real(k(1)));
        case Op::FSub: return mkreal(v_real(k(0)) - v_real(k(1)));
        case Op::FMul: return mkreal(v_real(k(0)) * v_real(k(1)));
        case Op::FDiv: return mkreal(v_real(k(0)) / v_real(k(1)));
        case Op::FPow: return mkreal(std::pow(v_real(k(0)), v_real(k(1))));
        case Op::FNeg: return mkreal(-v_real(k(0)));
        case Op::FCmp: {
            double a = v_real(k(0)), b = v_real(k(1));
            bool r = false;
            switch (e->hi) {
                case 0: r = a < b; break;  case 1: r = a <= b; break;
                case 2: r = a > b; break;  case 3: r = a >= b; break;
                case 4: r = a == b; break; default: r = a != b; break;
            }
            return mk(r);
        }
        case Op::IToR: return mkreal(v_real(k(0)));
        case Op::RToI: return v_rtoi(k(0), e->hi, e->sgn, e->lo);
        case Op::AsReal: { Val v = k(0); Val r = mkreal(0); r.v = v.v & ~v.x; return r; }
        case Op::FMath: return mkreal(mathFn(e->hi, v_real(k(0)), e->kids.size() > 1 ? v_real(k(1)) : 0));
        case Op::RealTime: return mkreal((double)g_simTime / (double)(e->k.v ? e->k.v : 1));
        case Op::AsStr: { Val v = k(0); Val r = make(v.v, v.x, 64); r.str = true; return r; }
        case Op::IntToStr: { Val v = k(0); return v.str ? v : mkstr(bytesToStr(v)); }
        case Op::StrToInt: {
            const std::string& s = v_str(k(0));
            if (e->hi > 64) {   // a string into a wide vector: the last character in the low byte (5.9, 21.3.3)
                Val r = make(0, 0, e->hi);
                int nl = limbCount(e->hi);
                std::vector<uint64_t> limbs((size_t)nl, 0);
                size_t n = s.size();
                for (size_t j = 0; j < n && (int)(j * 8) < e->hi; j++)
                    limbs[j / 8] |= (uint64_t)(unsigned char)s[n - 1 - j] << (8 * (j % 8));
                for (int i = 0; i < nl; i++) setLimb(r, i, limbs[(size_t)i], 0, 0);
                return r;
            }
            uint64_t v = 0;
            for (size_t i = 0; i < s.size(); i++) v = (v << 8) | (unsigned char)s[i];
            return make(v, 0, e->hi);
        }
        case Op::StrCat: {
            std::string s;
            for (size_t i = 0; i < e->kids.size(); i++) { Val v = k((int)i); s += v.str ? v_str(v) : bytesToStr(v); }
            return mkstr(s);
        }
        case Op::StrRep: {
            std::string one = v_str(k(0)), s;
            int64_t n = e->hi;
            if (e->kids.size() > 1) { Val c = k(1); n = c.x ? 0 : v_to_i64(c); }   // a count known at run time
            for (int64_t i = 0; i < n; i++) s += one;
            return mkstr(s);
        }
        case Op::StrCmp: {
            int c = v_str(k(0)).compare(v_str(k(1)));
            bool r = false;
            switch (e->hi) {
                case 0: r = c < 0; break;  case 1: r = c <= 0; break;
                case 2: r = c > 0; break;  case 3: r = c >= 0; break;
                case 4: r = c == 0; break; default: r = c != 0; break;
            }
            return mk(r);
        }
        case Op::StrMethod: {
            std::string s = v_str(k(0));
            auto ival = [&](int i) { return v_to_i64(k(i)); };
            auto num = [](int64_t v, int w) { Val r = make((uint64_t)v, 0, w); r.sgn = true; return r; };
            auto parse = [&](int base) {
                int64_t v = 0;
                size_t i = 0;
                bool neg = false;
                if (base == 10 && i < s.size() && (s[i] == '-' || s[i] == '+')) neg = s[i++] == '-';
                for (; i < s.size(); i++) {
                    char c = (char)std::tolower((unsigned char)s[i]);
                    if (c == '_') continue;
                    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99;
                    if (d >= base) break;
                    v = v * base + d;
                }
                return num(neg ? -v : v, 32);
            };
            auto radix = [&](int base) {
                Val v = k(1);
                uint64_t u = v.v & ~v.x;
                if (base == 10) return std::to_string(v.sgn ? v_to_i64(v) : (int64_t)u);
                if (!u) return std::string("0");
                std::string r;
                while (u) { r += "0123456789abcdef"[u % base]; u /= base; }
                return std::string(r.rbegin(), r.rend());
            };
            switch (e->hi) {
                case S_LEN: return num((int64_t)s.size(), 32);
                case S_GETC: { int64_t i = ival(1); return make(i >= 0 && i < (int64_t)s.size() ? (unsigned char)s[i] : 0, 0, 8); }
                case S_TOUPPER: for (auto& c : s) c = (char)std::toupper((unsigned char)c); return mkstr(s);
                case S_TOLOWER: for (auto& c : s) c = (char)std::tolower((unsigned char)c); return mkstr(s);
                case S_COMPARE: { int c = s.compare(v_str(k(1))); return num(c < 0 ? -1 : c > 0, 32); }
                case S_ICOMPARE: {
                    std::string a = s, b = v_str(k(1));
                    for (auto& c : a) c = (char)std::tolower((unsigned char)c);
                    for (auto& c : b) c = (char)std::tolower((unsigned char)c);
                    int c = a.compare(b);
                    return num(c < 0 ? -1 : c > 0, 32);
                }
                case S_SUBSTR: {   // s.substr(i, j): chars i..j, or "" when out of range
                    int64_t i = ival(1), j = ival(2);
                    if (i < 0 || j >= (int64_t)s.size() || i > j) return mkstr("");
                    return mkstr(s.substr((size_t)i, (size_t)(j - i + 1)));
                }
                case S_ATOI: return parse(10);
                case S_ATOHEX: return parse(16);
                case S_ATOOCT: return parse(8);
                case S_ATOBIN: return parse(2);
                case S_ATOREAL: return mkreal(atorealOf(s));
                case S_PUTC: {   // a new string; the statement writes it back
                    int64_t i = ival(1);
                    Val c = k(2);
                    if (i >= 0 && i < (int64_t)s.size() && (c.v & 0xff)) s[i] = (char)(c.v & 0xff);
                    return mkstr(s);
                }
                case S_ITOA: return mkstr(radix(10));
                case S_HEXTOA: return mkstr(radix(16));
                case S_OCTTOA: return mkstr(radix(8));
                case S_BINTOA: return mkstr(radix(2));
                case S_REALTOA: { char b[64]; snprintf(b, sizeof b, "%g", v_real(k(1))); return mkstr(b); }
            }
            return mkstr(s);
        }
        case Op::DynGet: return dynStore()[R(e->sig)].get(k(0));
        case Op::DynEq: {
            const DynObj& a = dynStore()[R(e->sig)];
            const DynObj& b = dynStore()[R(e->hi)];
            if (a.size() != b.size()) return mk(0, 1);
            bool unk = false;
            auto one = [&](const Val& x, const Val& y) {
                if (x.str || y.str) return v_str(x) == v_str(y);
                Val r = e->lo ? v_case_eq(x, y) : v_eq(x, y);
                if (r.x) { unk = true; return true; }
                return (r.v & 1) != 0;
            };
            if (a.kind == 2 && b.kind == 2) {
                for (auto ia = a.map.begin(), ib = b.map.begin(); ia != a.map.end(); ++ia, ++ib)
                    if (ia->first.i != ib->first.i || ia->first.s != ib->first.s || !one(ia->second, ib->second)) return mk(0, 1);
            } else if (a.kind != 2 && b.kind != 2) {
                for (size_t k = 0; k < a.vec.size(); k++) if (!one(a.vec[k], b.vec[k])) return mk(0, 1);
            } else return mk(0, 1);
            return unk ? allx(1) : mk(1, 1);
        }
        case Op::DynStrJoin: {
            auto& d = dynStore()[R(e->sig)];
            std::string r;
            if (d.kind == 2) for (auto& [key, v] : d.map) { Val t = v; t.str = true; r += v_str(t); }
            else for (auto& v : d.vec) { Val t = v; t.str = true; r += v_str(t); }
            return mkstr(r);
        }
        case Op::ArrAddr: {
            std::vector<int64_t> idx;
            for (size_t n = 0; n < e->kids.size(); n++) {
                Val v = k(n);
                if (v.x) return make(0, 0, 64);
                idx.push_back(v_to_i64(v));
            }
            int64_t off = e->arr->offset(idx);
            return make(off < 0 ? 0 : (uint64_t)(R(e->arr->base) + off + 1), 0, 64);
        }
        case Op::DynElemRef: {
            const int c = R(e->sig);
            Val key = k(0);
            DynObj& d = dynStore()[c];
            if (!d.elem) relFail("element of a container that holds no containers");
            if (d.kind == 2) {
                if (key.x && !d.strKey) return make((uint64_t)dynNewElem(d).v + 1, 0, 64);
                auto it = d.map.find(d.key(key));
                if (it != d.map.end()) return make(it->second.v + 1, 0, 64);
                // Missing: a new empty container that joins d only when written
                // (dynAttach), so reading aa[k].size() does not add aa[k] (7.8.6).
                auto at = std::make_pair(c, d.key(key));
                if (auto p = dynPendingAt().find(at); p != dynPendingAt().end()) return make((uint64_t)p->second + 1, 0, 64);
                int id = (int)dynNewElem(d).v;
                dynPendingAt()[at] = id;
                dynPending()[id] = {c, key};
                return make((uint64_t)id + 1, 0, 64);
            }
            int64_t i = key.x ? -1 : v_to_i64(key);
            // Out of range: an empty container of its own (writes to it are lost).
            if (i < 0 || i >= (int64_t)d.vec.size()) return make((uint64_t)dynNewElem(d).v + 1, 0, 64);
            Val& el = d.vec[(size_t)i];
            if (el.x || !el.v) el = dynNewElem(d);
            return make(el.v + 1, 0, 64);
        }
        case Op::DynById: return k(0);
        case Op::StructClone: {
            Val v = k(0);
            for (const auto& [off, shape] : *e->conts) {
                Val id = v_slice(v, off + 63, off);
                if (id.x || !id.v) continue;
                DynObj parent;
                parent.elem = std::make_shared<DynObj>(shape);
                v = v_insert(v, dynCopyElem(parent, make(id.v, 0, 64)), off + 63, off);
            }
            return v;
        }
        case Op::DynAlloc: {
            DynObj parent;
            parent.elem = std::make_shared<DynObj>((*e->conts)[0].second);
            return dynNewElem(parent);
        }
        case Op::Future: return k(0);
        case Op::DynSize: { Val r = make(dynStore()[R(e->sig)].size(), 0, 32); r.sgn = true; return r; }
        case Op::DynExists: {
            auto& d = dynStore()[R(e->sig)];
            Val key = k(0);
            if (d.kind != 2) { int64_t i = v_to_i64(key); return mk(!key.x && i >= 0 && i < (int64_t)d.vec.size()); }
            return mk(d.map.count(d.key(key)) > 0);
        }
        case Op::DynHas: {
            auto& d = dynStore()[R(e->sig)];
            Val x = k(0);
            bool unk = false;
            for (auto& el : d.vec) {
                int w = std::max(x.w, el.w);
                Val r = v_wild_eq(v_resize(x, w, x.sgn && el.sgn), v_resize(el, w, x.sgn && el.sgn));
                if (r.x) unk = true;
                else if (r.v & 1) return mk(1);
            }
            return unk ? allx(1) : mk(0);
        }
        case Op::DynBits: {
            auto& d = dynStore()[R(e->sig)];
            std::vector<Val> parts;
            int ew = d.dflt.w;
            if (d.kind == 2) for (auto& [key, v] : d.map) parts.push_back(v_resize(v, ew, false));
            else for (auto& v : d.vec) parts.push_back(v_resize(v, ew, false));
            if (parts.empty()) { Val z = make(0, 0, 1, 0); z.w = 0; return z; }
            return v_concat(parts);
        }
        case Op::StreamPack: {
            std::vector<Val> parts;
            for (auto& kid : e->kids) { Val v = eval(kid, rd); if (v.w > 0) parts.push_back(v); }
            int W = 0;
            for (auto& p : parts) W += p.w;
            Val v = W > 0 ? v_concat(parts) : make(0, 0, 1, 0);
            if (W > 0 && e->lo > 0 && e->lo < W) {
                std::vector<Val> sl;
                for (int lo = 0; lo < W; lo += e->lo) sl.push_back(v_slice(v, std::min(lo + e->lo, W) - 1, lo));
                v = v_concat(sl);
            }
            if (e->hi < 0) return v;
            if (W == 0) return make(0, 0, e->hi, 0);
            if (e->hi > W) return v_concat({v, make(0, 0, e->hi - W, 0)});
            if (e->hi < W) return v_slice(v, W - 1, W - e->hi);
            return v;
        }
        case Op::DynReduce: {
            auto& d = dynStore()[R(e->sig)];
            int w = e->k.w;
            Val acc = make(e->hi == 1 ? 1 : e->hi == 2 ? ~0ULL : 0, 0, w);
            auto one = [&](const Val& x) {
                Val v = v_resize(x, w, x.sgn);
                switch (e->hi) {
                    case 0: acc = v_add(acc, v); break;
                    case 1: acc = v_mul(acc, v); break;
                    case 2: acc = v_and(acc, v); break;
                    case 3: acc = v_or(acc, v); break;
                    default: acc = v_xor(acc, v); break;
                }
            };
            if (d.kind == 2) for (auto& [key, v] : d.map) one(v);
            else for (auto& v : d.vec) one(v);
            acc.sgn = e->k.sgn;
            return acc;
        }
        case Op::SFormat: return mkstr(g_sformat ? g_sformat(e->fmt, std::vector<E>(e->kids.begin(), e->kids.end()), rd) : "");
        case Op::Le: return v_le(k(0), k(1));
        case Op::Gt: return v_gt(k(0), k(1));
        case Op::Ge: return v_ge(k(0), k(1));
        case Op::Shl: return v_shl(k(0), k(1));
        case Op::Shr: return v_shr(k(0), k(1));
        case Op::Asr: return v_asr(k(0), k(1));
        case Op::Resize: {
            Val v = k(0);
            Val r = v_resize(v, e->hi, e->lo && e->hi > v.w);
            r.sgn = e->sgn;
            r.real = false;   // the bits of a real are an integer now ($realtobits)
            return r;
        }
        case Op::LogNot: return v_lnot(k(0));
        case Op::LogAnd: {   // the right operand is not evaluated when the left is false (11.4.7)
            Val a = k(0);
            if (truth(a) == 0) return mk(0);
            return v_land(a, k(1));
        }
        case Op::LogOr: {
            Val a = k(0);
            if (truth(a) == 1) return mk(1);
            return v_lor(a, k(1));
        }
        case Op::CondCov: {   // every term is evaluated: the lowerer wraps only terms without side effects
            if (e->lo & 2) {   // ...or, marked lazy, the terms in order until one decides
                int deciding = e->lo & 1;
                bool unknown = false;
                for (size_t i = 0; i < e->kids.size(); i++) {
                    int t = truth(k((int)i));
                    if (t == 2) unknown = true;
                    else if (t == deciding) return from_truth(condCovLazyEnd((size_t)e->hi, deciding, unknown, true, i));
                }
                return from_truth(condCovLazyEnd((size_t)e->hi, deciding, unknown, false, 0));
            }
            int ts[64];
            size_t n = e->kids.size();
            for (size_t i = 0; i < n; i++) ts[i] = truth(k((int)i));
            if (e->lo & 4) return from_truth(condCovHitFull((size_t)e->hi, e->lo & 1, ts, n));
            return from_truth(condCovHit((size_t)e->hi, e->lo & 1, ts, n));
        }
        case Op::RedAnd: return v_red_and(k(0));
        case Op::RedOr: return v_red_or(k(0));
        case Op::RedXor: return v_red_xor(k(0));
        case Op::Slice: return v_slice(k(0), e->hi, e->lo);
        case Op::Index: return v_index(k(0), k(1));
        case Op::Concat: {
            // Up to 64 bits (the usual case) the result is built in place, the
            // way v_concat does it: no vector and no allocation.
            size_t n = e->kids.size();
            Val r{0, 0, 0};
            for (size_t i = 0; i < n; i++) {
                Val p = k((int)i);
                if (r.w + p.w > 64) {
                    std::vector<Val> parts;
                    parts.reserve(n - i + 1);
                    if (r.w > 0) parts.push_back(std::move(r));
                    parts.push_back(std::move(p));
                    for (i++; i < n; i++) parts.push_back(k((int)i));
                    return v_concat(parts);
                }
                uint64_t rv = p.w >= 64 ? 0 : r.v << p.w, rx = p.w >= 64 ? 0 : r.x << p.w, rz = p.w >= 64 ? 0 : r.z << p.w;
                r = make(rv | p.v, rx | p.x, r.w + p.w, rz | p.z);
            }
            return r;
        }
        case Op::Mux: {   // only the selected operand is evaluated (11.4.11); an unknown condition merges both
            Val c = k(0);
            int t = truth(c);
            if (t == 1) return k(1);
            if (t == 0) return k(2);
            return v_mux(c, k(1), k(2));
        }
        case Op::Pow: return v_pow(k(0), k(1));
        case Op::Time: {   // k.v ticks per time unit of the calling module
            uint64_t d = e->k.v ? e->k.v : 1;
            return make((g_simTime + d / 2) / d, 0, 64, 0);
        }
        case Op::SysFn: {
            if (e->hi == SF_ASSOC_BOUND) {
                auto& d = dynStore()[e->sig];
                if (d.map.empty()) return xfill(32, true);
                const DynKey& key = e->lo ? std::prev(d.map.end())->first : d.map.begin()->first;
                Val kv = d.keyVal(key);
                Val r = make((uint64_t)(uint32_t)v_to_i64(kv), 0, 32, 0);
                r.sgn = true;
                return r;
            }
            if (e->hi == SF_XPROP_EDGE) {   // once per clocked activation: no argument vector
                bool def = false, amb = false;
                for (const E& kid : e->kids) {
                    uint64_t x = kid->k.v;
                    int c = g_edgeClass ? g_edgeClass((int)(x >> 2), (x >> 1) & 1, x & 1) : 0;
                    def |= c == 1;
                    amb |= c == 2;
                }
                return mk(!def && amb, 1);
            }
            std::vector<Val> a;
            for (size_t i = 0; i < e->kids.size(); i++) a.push_back(k((int)i));
            return v_sysfn(e->hi, e->lo, a);
        }
        case Op::DynSlice: {
            Val a = k(0), i = k(1);
            if (shiftUnknown(i)) return allx(e->hi);
            int64_t s = v_to_i64(i);
            return v_dynslice(a, dynPartStart(s, e->hi, e->lo), e->hi);
        }
        case Op::ArrRead: {
            // An index with x/z bits, or one outside the bounds, reads the
            // element type's default: X for 4-state, 0 for 2-state (7.4.6).
            const ArrShape& a = *e->arr;
            Val bad = a.twoState || g_oobZero ? make(0, 0, a.elemW, 0, a.sgn) : xfill(a.elemW, a.sgn);
            std::vector<int64_t> idx;
            for (size_t i = 0; i < e->kids.size(); i++) {
                Val v = k((int)i);
                if (shiftUnknown(v)) return bad;
                idx.push_back(v_to_i64(v));
            }
            int64_t off = a.offset(idx);
            if (off < 0) return bad;
            Val r = rd(R(a.base) + (int)off);
            r.sgn = a.sgn;
            return r;
        }
    }
    return allx(1);
}

inline void collectAddrs(const E& e, std::vector<int>& out) {
    if (!e) return;
    if (e->op == Op::Ref && e->at) {   // h.x: the slot of the object h names now
        Val h = eval(e->at, [](int s) { return g_getSig(s); });
        if (!h.x && h.v) out.push_back((int)h.v + e->sig);
        collectAddrs(e->at, out);
        return;
    }
    if (e->op == Op::Ref) out.push_back(R(e->sig));
    if (e->op == Op::ArrRead)
        for (int i = 0; i < e->arr->count; i++) out.push_back(R(e->arr->base) + i);
    if (e->op == Op::DynGet || e->op == Op::DynSize || e->op == Op::DynExists || e->op == Op::DynReduce || e->op == Op::DynBits || e->op == Op::DynHas || e->op == Op::DynElemRef) out.push_back(R(e->sig));
    for (auto& k : e->kids) collectAddrs(k, out);
}
// A copy of `e` with every relative id resolved now: a $strobe / $monitor
// argument is read later, when the frame it names may be gone or another
// process may be running.
inline E bindRel(const E& e) {
    if (!e) return e;
    bool rel = isRel(e->sig) && !e->at && (e->op == Op::Ref || e->op == Op::DynGet || e->op == Op::DynElemRef || e->op == Op::DynSize ||
                                            e->op == Op::DynExists || e->op == Op::DynReduce || e->op == Op::DynBits || e->op == Op::DynHas);
    if (e->op == Op::This) return konst(make(g_fr ? (uint64_t)g_fr->self : 0, 0, 64));
    bool arel = e->op == Op::ArrRead && e->arr && isRel(e->arr->base);
    std::vector<E> kids;
    bool kch = false;
    for (auto& k : e->kids) { kids.push_back(bindRel(k)); kch |= kids.back() != k; }
    E at = bindRel(e->at);
    if (!rel && !arel && !kch && at == e->at) return e;
    auto c = std::make_shared<Expr>(*e);
    c->kids = std::move(kids);
    c->at = at;
    if (rel) c->sig = R(e->sig);
    if (arel) { auto a = std::make_shared<ArrShape>(*e->arr); a->base = R(a->base); c->arr = a; }
    return c;
}
