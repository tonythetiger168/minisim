// test_fpu.cpp - mvplat's F/D arithmetic (src/vp/fpu.hpp): the fast path that
// skips the host fenv calls must give the same result bits and flags as the
// rounding-mode-and-flags path, for every operation, rounding mode and kind
// of operand (zeros, subnormals, values near the overflow and underflow
// thresholds, infinities, quiet and signalling NaNs).
#include "vp/fpu.hpp"
#include <cassert>
#include <cstdio>
#include <random>

using namespace vp::fpu;

template <class T> static typename Fmt<T>::U pick(std::mt19937_64& g);
template <> uint32_t pick<float>(std::mt19937_64& g) {
    static const uint32_t s[] = {0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0x7f800001u, 1,
                                 0x00800000u, 0x007fffffu, 0x3f800000u, 0x7f7fffffu, 0x0c800000u, 0x1f800000u};
    switch (g() % 6) {
        case 0: return s[g() % 13];
        case 1: return ((uint32_t)g() & 0x80ffffffu) | ((uint32_t)(g() % 30) + 100) << 23;  // near 1
        case 2: return ((uint32_t)g() & 0x807fffffu) | (uint32_t)(g() % 60) << 23;           // tiny
        case 3: return ((uint32_t)g() & 0x807fffffu) | (uint32_t)(g() % 30 + 225) << 23;     // huge
        case 4: return 0x3f800000u | (uint32_t)(g() & 0xff);                                 // few bits
        default: return (uint32_t)g();
    }
}
template <> uint64_t pick<double>(std::mt19937_64& g) {
    static const uint64_t s[] = {0, 1ull << 63, 0x7ffull << 52, 0xfffull << 52, QNAN64, 0x7ff0000000000001ull, 1,
                                 1ull << 52, (1ull << 52) - 1, 0x3ffull << 52, 0x7fefffffffffffffull,
                                 0x0710000000000000ull, 0x0800000000000000ull};
    switch (g() % 6) {
        case 0: return s[g() % 13];
        case 1: return (g() & 0x800fffffffffffffull) | ((g() % 60) + 990) << 52;
        case 2: return (g() & 0x800fffffffffffffull) | (g() % 240) << 52;
        case 3: return (g() & 0x800fffffffffffffull) | (g() % 60 + 1990) << 52;
        case 4: return (0x3ffull << 52) | (g() & 0xff);
        default: return g();
    }
}

// The reference: the operation under Env, as arith did before the fast path.
template <class T>
static typename Fmt<T>::U slow(Op op, typename Fmt<T>::U ua, typename Fmt<T>::U ub, typename Fmt<T>::U uc,
                               unsigned rm, uint32_t& fl) {
    using F = Fmt<T>;
    volatile T a = F::val(ua), b = F::val(ub), c = F::val(uc), r;
    {
        Env env(rm);
        switch (op) {
            case Op::Add: r = a + b; break;
            case Op::Sub: r = a - b; break;
            case Op::Mul: r = a * b; break;
            case Op::Div: r = a / b; break;
            case Op::Sqrt: r = std::sqrt((T)a); break;
            case Op::Madd: r = std::fma((T)a, (T)b, (T)c); break;
            case Op::Msub: r = std::fma((T)a, (T)b, -(T)c); break;
            case Op::Nmsub: r = std::fma(-(T)a, (T)b, (T)c); break;
            case Op::Nmadd: r = std::fma(-(T)a, (T)b, -(T)c); break;
        }
        fl |= Env::flags();
    }
    if (op >= Op::Madd) {
        T x = a, y = b;
        if ((std::isinf(x) && y == 0) || (x == 0 && std::isinf(y))) fl |= NV;
        if (F::snan(ua) || F::snan(ub) || F::snan(uc)) fl |= NV;
    }
    T v = r;
    return std::isnan(v) ? F::qnan : F::bits(v);
}

template <class T> static int run(long n, uint64_t seed) {
    using U = typename Fmt<T>::U;
    std::mt19937_64 g(seed);
    int bad = 0;
    for (long i = 0; i < n; i++) {
        U a = pick<T>(g), b = pick<T>(g), c = pick<T>(g);
        if (g() % 4 == 0) b = Fmt<T>::bits(Fmt<T>::val(a) * (T)1.5);  // close operands (cancellation)
        for (int o = 0; o <= (int)Op::Nmadd; o++) {
            const unsigned rm = g() % 8 == 0 ? g() % 5 : RNE;
            const uint32_t have = g() % 2 ? NX : 0;  // flags accrued before (the fused fast path needs NX)
            uint32_t f1 = 0, f2 = 0;
            const U r1 = arith<T>((Op)o, a, b, c, rm, f1, have), r2 = slow<T>((Op)o, a, b, c, rm, f2);
            // NX may be left out only when it was already accrued.
            if (r1 != r2 || (f1 | (have & NX)) != (f2 | (have & NX))) {
                if (bad++ < 10)
                    std::printf("%s op %d rm %u: %llx %llx %llx -> %llx/%x, reference %llx/%x\n",
                                sizeof(T) == 4 ? "float" : "double", o, rm, (unsigned long long)a,
                                (unsigned long long)b, (unsigned long long)c, (unsigned long long)r1, f1,
                                (unsigned long long)r2, f2);
            }
        }
    }
    return bad;
}

int main() {
    assert(!noHardfloat());
    int bad = run<float>(1000000, 1) + run<double>(1000000, 2);
    std::printf("fpu fast path: %d mismatches\n", bad);
    return bad != 0;
}
