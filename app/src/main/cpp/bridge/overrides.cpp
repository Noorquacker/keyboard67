// Replacements for functions *inside* the guest library that do far more work per frame than their
// result is worth. The loader binds every reference to these exported symbols to the replacement,
// the same way it binds imports (calls between the library's own functions go through its PLT);
// guest_sym() still returns the original. tools/headless checks the arithmetic ones against the
// originals (NB_SELFTEST=1).
#include <ctime>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include "nb.h"

namespace nb {
namespace {

// JNI::initenv(JNIEnv*, const char* entry_point), run by every Java -> native call.
//
// After the first call the original flushes its map of Java classes each time, because the jclass
// values in it are local references that die with the call. The next upcall then re-parses the
// text of Reflector.analyzeClass() to rebuild it: every frame, and every touch. The bridge hands
// out classes as permanent handles (jni_FindClass), so the map stays valid and only the "which
// thread is in native code" bookkeeping is left to do.
void x_initenv(Ctx& c) {
    static const gaddr original = guest_sym("_ZN3JNI7initenvEP7_JNIEnvPKc");
    static const gaddr g_env = guest_sym("_ZN3JNI3envE");
    static const gaddr g_thread = guest_sym("_ZN3JNI13mainthread_idE");
    static const gaddr g_entry = guest_sym("_ZN3JNI15lastthreadpointE");
    const u32 env = c.a32(), entry = c.a32();
    if (!g_env || !g_thread || !g_entry || rd<u32>(g_env) == 0) {
        call_guest(original, {ga(env), ga(entry)});
        return;
    }
    wr<u32>(g_env, env);
    wr<u32>(g_thread, c.thread().tid);
    wr<u32>(g_entry, entry);
}

// Shing::getUsedMemory(long& rss_bytes, long& vsize_bytes), called by the engine's built-in profiler
// at the start and end of every scope (~45 times per frame). The original parses /proc/self/stat
// with an ifstream. Its 32-bit vsize also overflows in a 64-bit process, which leaves rss unset.
void x_getUsedMemory(Ctx& c) {
    static std::mutex mu;
    static timespec taken{};
    static s32 rss = 0, vsize = 0;
    const u32 out_rss = c.a32(), out_vsize = c.a32();
    std::lock_guard lk(mu);
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!taken.tv_sec || (now.tv_sec - taken.tv_sec) * 1000 + (now.tv_nsec - taken.tv_nsec) / 1000000 > 250) {
        taken = now;
        int fd = open(headless_path("/proc/self/stat"), O_RDONLY | O_CLOEXEC);
        char buf[1024];
        ssize_t n = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
        if (fd >= 0) close(fd);
        if (n > 0) {
            buf[n] = 0;
            // Fields after "pid (comm)"; comm may itself contain spaces and parentheses.
            const char* p = strrchr(buf, ')');
            unsigned long long vs = 0, pages = 0;
            if (p && sscanf(p + 1, " %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu",
                            &vs, &pages) == 2) {
                auto clamp = [](unsigned long long v) { return v > INT32_MAX ? INT32_MAX : s32(v); };
                vsize = clamp(vs);
#ifdef NB_HEADLESS
                rss = clamp(pages * 4096);  // the substitute file is the same on every host
#else
                rss = clamp(pages * g_host_page);
#endif
            }
        }
    }
    wr<s32>(out_rss, rss);
    wr<s32>(out_vsize, vsize);
}

// ---------------------------------------------------------------- 64-bit integer helpers

u64 x_uldivmod_helper(u64 n, u64 d, u64* rem) {  // the caller has dealt with d == 0
    *rem = n % d;
    return n / d;
}
s64 x_ldivmod_helper(s64 n, s64 d, s64* rem) {
    if (d == -1) {  // INT64_MIN / -1 wraps
        *rem = 0;
        return s64(0 - u64(n));
    }
    *rem = n % d;
    return n / d;
}
float x_l2f(s64 v) { return float(v); }
float x_ul2f(u64 v) { return float(v); }
double x_l2d(s64 v) { return double(v); }
double x_ul2d(u64 v) { return double(v); }

struct Override {
    const char* symbol;
    Handler fn;
};
constexpr Override kOverrides[] = {
    {"_ZN3JNI7initenvEP7_JNIEnvPKc", x_initenv},
    {"_ZN5Shing13getUsedMemoryERlS0_", x_getUsedMemory},
    {"__gnu_uldivmod_helper", auto_thunk<x_uldivmod_helper>},
    {"__gnu_ldivmod_helper", auto_thunk<x_ldivmod_helper>},
    {"__aeabi_l2f", auto_thunk<x_l2f>},
    {"__aeabi_ul2f", auto_thunk<x_ul2f>},
    {"__aeabi_l2d", auto_thunk<x_l2d>},
    {"__aeabi_ul2d", auto_thunk<x_ul2d>},
};

// ---------------------------------------------------------------- floating point
//
// The library was built for ARM cores without an FPU: every float operation is a call to an integer
// routine of ~40 instructions, which was over 40% of a frame. The emulated CPU does have VFP, and
// the RTABI fixes what these helpers take and return, so use it; the JIT turns each of them into the
// host's FP instruction. Results are bit-identical, except for which NaN is returned and where the
// library's own add/sub round wrongly (libgcc bugs: denormal float sums, and the last bit of some
// double sums); those are now correct.
// (vcmp sets N: less, Z: equal, C: not less, V: unordered.)
struct GuestCode {
    const char* symbol;
    u32 code[8];  // ends with bx lr
};
constexpr u32 kBxLr = 0xe12fff1e;
constexpr GuestCode kGuestCode[] = {
    {"__aeabi_fadd", {0xee000a10, 0xee001a90, 0xee300a20, 0xee100a10, 0xe12fff1e}},                            // vmov s0, r0; vmov s1, r1; vadd.f32 s0, s0, s1; vmov r0, s0
    {"__aeabi_fsub", {0xee000a10, 0xee001a90, 0xee300a60, 0xee100a10, 0xe12fff1e}},                            // vmov s0, r0; vmov s1, r1; vsub.f32 s0, s0, s1; vmov r0, s0
    {"__aeabi_fmul", {0xee000a10, 0xee001a90, 0xee200a20, 0xee100a10, 0xe12fff1e}},                            // vmov s0, r0; vmov s1, r1; vmul.f32 s0, s0, s1; vmov r0, s0
    {"__aeabi_fdiv", {0xee000a10, 0xee001a90, 0xee800a20, 0xee100a10, 0xe12fff1e}},                            // vmov s0, r0; vmov s1, r1; vdiv.f32 s0, s0, s1; vmov r0, s0
    {"__aeabi_dadd", {0xec410b10, 0xec432b11, 0xee300b01, 0xec510b10, 0xe12fff1e}},                            // vmov d0, r0, r1; vmov d1, r2, r3; vadd.f64 d0, d0, d1; vmov r0, r1, d0
    {"__aeabi_dsub", {0xec410b10, 0xec432b11, 0xee300b41, 0xec510b10, 0xe12fff1e}},                            // vmov d0, r0, r1; vmov d1, r2, r3; vsub.f64 d0, d0, d1; vmov r0, r1, d0
    {"__aeabi_dmul", {0xec410b10, 0xec432b11, 0xee200b01, 0xec510b10, 0xe12fff1e}},                            // vmov d0, r0, r1; vmov d1, r2, r3; vmul.f64 d0, d0, d1; vmov r0, r1, d0
    {"__aeabi_ddiv", {0xec410b10, 0xec432b11, 0xee800b01, 0xec510b10, 0xe12fff1e}},                            // vmov d0, r0, r1; vmov d1, r2, r3; vdiv.f64 d0, d0, d1; vmov r0, r1, d0
    {"__aeabi_i2f", {0xee000a10, 0xeeb80ac0, 0xee100a10, 0xe12fff1e}},                                         // vmov s0, r0; vcvt.f32.s32 s0, s0; vmov r0, s0
    {"__aeabi_ui2f", {0xee000a10, 0xeeb80a40, 0xee100a10, 0xe12fff1e}},                                        // vmov s0, r0; vcvt.f32.u32 s0, s0; vmov r0, s0
    {"__aeabi_i2d", {0xee000a10, 0xeeb80bc0, 0xec510b10, 0xe12fff1e}},                                         // vmov s0, r0; vcvt.f64.s32 d0, s0; vmov r0, r1, d0
    {"__aeabi_ui2d", {0xee000a10, 0xeeb80b40, 0xec510b10, 0xe12fff1e}},                                        // vmov s0, r0; vcvt.f64.u32 d0, s0; vmov r0, r1, d0
    {"__aeabi_f2iz", {0xee000a10, 0xeebd0ac0, 0xee100a10, 0xe12fff1e}},                                        // vmov s0, r0; vcvt.s32.f32 s0, s0; vmov r0, s0
    {"__aeabi_f2uiz", {0xee000a10, 0xeebc0ac0, 0xee100a10, 0xe12fff1e}},                                       // vmov s0, r0; vcvt.u32.f32 s0, s0; vmov r0, s0
    {"__aeabi_d2iz", {0xec410b10, 0xeebd0bc0, 0xee100a10, 0xe12fff1e}},                                        // vmov d0, r0, r1; vcvt.s32.f64 s0, d0; vmov r0, s0
    {"__aeabi_d2uiz", {0xec410b10, 0xeebc0bc0, 0xee100a10, 0xe12fff1e}},                                       // vmov d0, r0, r1; vcvt.u32.f64 s0, d0; vmov r0, s0
    {"__aeabi_f2d", {0xee000a10, 0xeeb70ac0, 0xec510b10, 0xe12fff1e}},                                         // vmov s0, r0; vcvt.f64.f32 d0, s0; vmov r0, r1, d0
    {"__aeabi_d2f", {0xec410b10, 0xeeb70bc0, 0xee100a10, 0xe12fff1e}},                                         // vmov d0, r0, r1; vcvt.f32.f64 s0, d0; vmov r0, s0
    {"__aeabi_fcmpeq", {0xee000a10, 0xee001a90, 0xeeb40a60, 0xeef10a10, 0xe7e00f50, 0xe12fff1e}},              // vmov s0, r0; vmov s1, r1; vcmp.f32 s0, s1; vmrs r0, fpscr; ubfx r0, r0, #30, #1
    {"__aeabi_fcmplt", {0xee000a10, 0xee001a90, 0xeeb40a60, 0xeef10a10, 0xe1a00fa0, 0xe12fff1e}},              // vmov s0, r0; vmov s1, r1; vcmp.f32 s0, s1; vmrs r0, fpscr; lsr r0, r0, #31
    {"__aeabi_fcmple", {0xee000a10, 0xee001a90, 0xeeb40a60, 0xeef10a10, 0xe1800080, 0xe1a00fa0, 0xe12fff1e}},  // vmov s0, r0; vmov s1, r1; vcmp.f32 s0, s1; vmrs r0, fpscr; orr r0, r0, r0, lsl #1; lsr r0, r0, #31
    {"__aeabi_fcmpge", {0xee000a10, 0xee001a90, 0xeef40a40, 0xeef10a10, 0xe1800080, 0xe1a00fa0, 0xe12fff1e}},  // vmov s0, r0; vmov s1, r1; vcmp.f32 s1, s0; vmrs r0, fpscr; orr r0, r0, r0, lsl #1; lsr r0, r0, #31
    {"__aeabi_fcmpgt", {0xee000a10, 0xee001a90, 0xeef40a40, 0xeef10a10, 0xe1a00fa0, 0xe12fff1e}},              // vmov s0, r0; vmov s1, r1; vcmp.f32 s1, s0; vmrs r0, fpscr; lsr r0, r0, #31
    {"__aeabi_fcmpun", {0xee000a10, 0xee001a90, 0xeeb40a60, 0xeef10a10, 0xe7e00e50, 0xe12fff1e}},              // vmov s0, r0; vmov s1, r1; vcmp.f32 s0, s1; vmrs r0, fpscr; ubfx r0, r0, #28, #1
    {"__aeabi_cfcmple", {0xee000a10, 0xee001a90, 0xeeb40a60, 0xeef1fa10, 0xe12fff1e}},                         // vmov s0, r0; vmov s1, r1; vcmp.f32 s0, s1; vmrs APSR_nzcv, fpscr
    {"__aeabi_cfrcmple", {0xee000a10, 0xee001a90, 0xeef40a40, 0xeef1fa10, 0xe12fff1e}},                        // vmov s0, r0; vmov s1, r1; vcmp.f32 s1, s0; vmrs APSR_nzcv, fpscr
    {"__aeabi_dcmpeq", {0xec410b10, 0xec432b11, 0xeeb40b41, 0xeef10a10, 0xe7e00f50, 0xe12fff1e}},              // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d0, d1; vmrs r0, fpscr; ubfx r0, r0, #30, #1
    {"__aeabi_dcmplt", {0xec410b10, 0xec432b11, 0xeeb40b41, 0xeef10a10, 0xe1a00fa0, 0xe12fff1e}},              // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d0, d1; vmrs r0, fpscr; lsr r0, r0, #31
    {"__aeabi_dcmple", {0xec410b10, 0xec432b11, 0xeeb40b41, 0xeef10a10, 0xe1800080, 0xe1a00fa0, 0xe12fff1e}},  // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d0, d1; vmrs r0, fpscr; orr r0, r0, r0, lsl #1; lsr r0, r0, #31
    {"__aeabi_dcmpge", {0xec410b10, 0xec432b11, 0xeeb41b40, 0xeef10a10, 0xe1800080, 0xe1a00fa0, 0xe12fff1e}},  // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d1, d0; vmrs r0, fpscr; orr r0, r0, r0, lsl #1; lsr r0, r0, #31
    {"__aeabi_dcmpgt", {0xec410b10, 0xec432b11, 0xeeb41b40, 0xeef10a10, 0xe1a00fa0, 0xe12fff1e}},              // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d1, d0; vmrs r0, fpscr; lsr r0, r0, #31
    {"__aeabi_dcmpun", {0xec410b10, 0xec432b11, 0xeeb40b41, 0xeef10a10, 0xe7e00e50, 0xe12fff1e}},              // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d0, d1; vmrs r0, fpscr; ubfx r0, r0, #28, #1
    {"__aeabi_cdcmple", {0xec410b10, 0xec432b11, 0xeeb40b41, 0xeef1fa10, 0xe12fff1e}},                         // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d0, d1; vmrs APSR_nzcv, fpscr
    {"__aeabi_cdrcmple", {0xec410b10, 0xec432b11, 0xeeb41b40, 0xeef1fa10, 0xe12fff1e}},                        // vmov d0, r0, r1; vmov d1, r2, r3; vcmp.f64 d1, d0; vmrs APSR_nzcv, fpscr
};

}  // namespace

gaddr bind_override(const char* symbol) {
    static const auto table = [] {
        std::unordered_map<std::string_view, gaddr> t = emoji_hooks();
        for (const Override& o : kOverrides) t[o.symbol] = make_stub(o.symbol, o.fn);
        for (const GuestCode& g : kGuestCode) {
            const u32 n = u32(std::find(g.code, std::end(g.code), kBxLr) - g.code) + 1;
            gaddr a = misc_alloc(n * 4, 8);
            for (u32 i = 0; i < n; ++i) wr<u32>(a + i * 4, g.code[i]);
            t[g.symbol] = a;
        }
        return t;
    }();
    auto it = table.find(symbol);
    return it == table.end() ? 0 : it->second;
}

}  // namespace nb
