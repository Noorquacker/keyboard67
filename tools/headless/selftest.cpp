// NB_SELFTEST=1: runs the arithmetic replacements in bridge/overrides.cpp against the guest
// library's own soft-float routines, both in the JIT, on edge cases and random operands.
#include <bit>
#include <cinttypes>
#include <cstdio>
#include <random>
#include <string_view>
#include <vector>

#include "nb.h"

using namespace nb;

namespace {

enum Kind { F, D, I, L, FLAGS };  // float, double, 32-bit, 64-bit, condition flags (Z and C)
struct Case {
    const char* symbol;
    Kind arg, ret;
    int nargs;
};
const Case kCases[] = {
    {"__aeabi_fadd", F, F, 2},     {"__aeabi_fsub", F, F, 2},     {"__aeabi_fmul", F, F, 2},
    {"__aeabi_fdiv", F, F, 2},     {"__aeabi_dadd", D, D, 2},     {"__aeabi_dsub", D, D, 2},
    {"__aeabi_dmul", D, D, 2},     {"__aeabi_ddiv", D, D, 2},     {"__aeabi_i2f", I, F, 1},
    {"__aeabi_ui2f", I, F, 1},     {"__aeabi_i2d", I, D, 1},      {"__aeabi_ui2d", I, D, 1},
    {"__aeabi_f2iz", F, I, 1},     {"__aeabi_f2uiz", F, I, 1},    {"__aeabi_d2iz", D, I, 1},
    {"__aeabi_d2uiz", D, I, 1},    {"__aeabi_f2d", F, D, 1},      {"__aeabi_d2f", D, F, 1},
    {"__aeabi_l2f", L, F, 1},      {"__aeabi_ul2f", L, F, 1},     {"__aeabi_l2d", L, D, 1},
    {"__aeabi_ul2d", L, D, 1},     {"__aeabi_fcmpeq", F, I, 2},   {"__aeabi_fcmplt", F, I, 2},
    {"__aeabi_fcmple", F, I, 2},   {"__aeabi_fcmpge", F, I, 2},   {"__aeabi_fcmpgt", F, I, 2},
    {"__aeabi_fcmpun", F, I, 2},   {"__aeabi_dcmpeq", D, I, 2},   {"__aeabi_dcmplt", D, I, 2},
    {"__aeabi_dcmple", D, I, 2},   {"__aeabi_dcmpge", D, I, 2},   {"__aeabi_dcmpgt", D, I, 2},
    {"__aeabi_dcmpun", D, I, 2},   {"__aeabi_cfcmple", F, FLAGS, 2}, {"__aeabi_cfrcmple", F, FLAGS, 2},
    {"__aeabi_cdcmple", D, FLAGS, 2}, {"__aeabi_cdrcmple", D, FLAGS, 2},
};

bool wide(Kind k) { return k == D || k == L; }

// push {r4, lr}; ldr ip, fn; blx ip; mrs r0, cpsr; pop {r4, pc}; fn: .word
gaddr flags_wrapper(gaddr fn) {
    const u32 code[] = {0xe92d4010, 0xe59fc008, 0xe12fff3c, 0xe10f0000, 0xe8bd8010, fn};
    gaddr a = misc_alloc(sizeof code, 8);
    for (u32 i = 0; i < 6; ++i) wr<u32>(a + i * 4, code[i]);
    return a;
}

u64 normalize(Kind k, u64 v) {
    if (k == F) return (v & 0x7fffffff) > 0x7f800000 ? 0x7fc00000 : u32(v);
    if (k == D) return (v & ~(1ull << 63)) > 0x7ff0000000000000ull ? 0x7ff8000000000000ull : v;
    if (k == FLAGS) return v & 0x60000000;
    return k == I ? u32(v) : v;
}

std::vector<u64> operands(Kind k, std::mt19937_64& rng) {
    std::vector<u64> v;
    auto both = [&](u64 x, int sign_bit) {
        v.push_back(x);
        v.push_back(x | (1ull << sign_bit));
    };
    if (k == F) {
        for (u32 x : {0u, 1u, 2u, 0x7fffffu, 0x800000u, 0x800001u, 0xffffffu, 0x3f000000u, 0x3effffffu, 0x3f7fffffu,
                      0x3f800000u, 0x3f800001u, 0x3fc00000u, 0x40000000u, 0x4b000000u, 0x4b800000u, 0x4effffffu,
                      0x4f000000u, 0x4f7fffffu, 0x4f800000u, 0x7e800000u, 0x7f7fffffu, 0x7f800000u, 0x7fc00000u,
                      0x7f800001u, 0x33800000u, 0x34000000u, 0x00400000u})
            both(x, 31);
        for (int i = 0; i < 60; ++i) v.push_back(u32(rng()));
        for (int i = 0; i < 40; ++i) v.push_back(0x3f000000u + u32(rng() % 0x02000000u));  // close exponents
    } else if (k == D) {
        for (u64 x : {0ull, 1ull, 0xfffffffffffffull, 0x10000000000000ull, 0x10000000000001ull, 0x3fe0000000000000ull,
                      0x3fefffffffffffffull, 0x3ff0000000000000ull, 0x3ff0000000000001ull, 0x3ff8000000000000ull,
                      0x41dfffffffc00000ull, 0x41dfffffffe00000ull, 0x41e0000000000000ull, 0x41efffffffe00000ull,
                      0x41f0000000000000ull, 0x7fefffffffffffffull, 0x7ff0000000000000ull, 0x7ff8000000000000ull,
                      // d2f: ties, the overflow threshold, and results in and below the denormal range
                      0x3ff0000010000000ull, 0x3ff0000030000000ull, 0x3ff0000010000001ull, 0x47efffffe0000000ull,
                      0x47efffffefffffffull, 0x47effffff0000000ull, 0x3810000000000000ull, 0x380fffffe0000000ull,
                      0x36a0000000000000ull, 0x3690000000000000ull, 0x3690000000000001ull, 0x3680000000000000ull})
            both(x, 63);
        for (int i = 0; i < 60; ++i) v.push_back(rng());
        for (int i = 0; i < 40; ++i) v.push_back(0x3f00000000000000ull + rng() % 0x0200000000000000ull);
        for (int i = 0; i < 40; ++i) v.push_back(0x3680000000000000ull + rng() % 0x0200000000000000ull);
    } else {
        const int bits = k == I ? 32 : 64;
        v.push_back(0);
        for (int i = 0; i < bits; ++i)
            for (s64 d : {-1, 0, 1}) {
                v.push_back((1ull << i) + u64(d));
                v.push_back(0 - ((1ull << i) + u64(d)));
            }
        for (int i = 24; i < bits - 1; ++i) v.push_back((1ull << i) | (1ull << (i - 24)));  // rounding ties
        for (int i = 0; i < 200; ++i) v.push_back(rng() >> (rng() % bits));
        if (k == I)
            for (u64& x : v) x = u32(x);
    }
    return v;
}

int fails = 0, fixed = 0;

// The original add/sub routines round some sums wrongly (under qemu-arm too): denormal floats, and the
// last bit of some doubles. There the replacement has to match the host's IEEE arithmetic instead.
bool is_ieee_sum(std::string_view what, u64 a, u64 b, u64 got) {
    if (what == "__aeabi_fadd" || what == "__aeabi_fsub") {
        const float x = std::bit_cast<float>(u32(a)), y = std::bit_cast<float>(u32(b));
        return std::bit_cast<u32>(what == "__aeabi_fadd" ? x + y : x - y) == got;
    }
    if (what == "__aeabi_dadd" || what == "__aeabi_dsub") {
        const double x = std::bit_cast<double>(a), y = std::bit_cast<double>(b);
        return std::bit_cast<u64>(what == "__aeabi_dadd" ? x + y : x - y) == got;
    }
    return false;
}

void compare(const char* what, u64 a, u64 b, u64 want, u64 got) {
    if (want == got) return;
    if (is_ieee_sum(what, a, b, got)) {
        ++fixed;
        return;
    }
    if (++fails <= 40)
        printf("selftest: %s(%#" PRIx64 ", %#" PRIx64 "): original %#" PRIx64 ", replacement %#" PRIx64 "\n", what, a, b, want, got);
}

}  // namespace

int selftest() {
    std::mt19937_64 rng(67);
    size_t total = 0;
    for (const Case& c : kCases) {
        gaddr original = guest_sym(c.symbol), replacement = bind_override(c.symbol);
        if (!original || !replacement) {
            printf("selftest: %s is not %s\n", c.symbol, original ? "overridden" : "exported");
            ++fails;
            continue;
        }
        if (c.ret == FLAGS) {
            original = flags_wrapper(original);
            replacement = flags_wrapper(replacement);
        }
        const std::vector<u64> ops = operands(c.arg, rng);
        auto arg = [&](u64 v) { return wide(c.arg) ? ga64(v) : ga(u32(v)); };
        for (u64 a : ops) {
            for (u64 b : c.nargs == 2 ? ops : std::vector<u64>{0}) {
                const GArg args[2] = {arg(a), arg(b)};
                const u64 want = call_guest(original, args, size_t(c.nargs)), got = call_guest(replacement, args, size_t(c.nargs));
                compare(c.symbol, a, b, normalize(c.ret, want), normalize(c.ret, got));
                ++total;
            }
        }
    }
    // Division helpers: (n, d, &remainder)
    const gaddr rem = gmalloc(8);
    for (const char* symbol : {"__gnu_uldivmod_helper", "__gnu_ldivmod_helper"}) {
        const std::vector<u64> ops = operands(L, rng);
        for (u64 n : ops) {
            for (u64 d : ops) {
                if (!d) continue;
                u64 q[2], r[2];
                for (int i = 0; i < 2; ++i) {
                    q[i] = call_guest(i ? bind_override(symbol) : guest_sym(symbol), {ga64(n), ga64(d), ga(rem)});
                    r[i] = rd<u64>(rem);
                }
                compare(symbol, n, d, q[0], q[1]);
                compare(symbol, n, d, r[0], r[1]);
                ++total;
            }
        }
    }
    printf("selftest: %zu comparisons, %d mismatches (and %d sums the original rounds wrongly)\n", total, fails, fixed);
    return fails ? 1 : 0;
}
