// JIT warm-up from a recorded block profile.
//
// Compiling guest code costs ~3x more than running it while the keyboard first appears. The
// addresses of compiled blocks are saved to the app's data directory, in the order they were first
// needed. On the next start the background preload thread compiles them in that order until the GL
// thread is ready, which then inherits the warm JIT through the guest thread pool (cpu.cpp). The list
// covers everything that was ever used, far more than it takes to show the keyboard, so the GL thread
// compiles what is left in small portions while nobody types.
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#include "cpu.h"
#include "nb.h"

namespace nb {

std::string app_files_dir() {
    if (const char* d = getenv("NB_PROFILE_DIR")) return d;
    // The package name is our process name; its private data directory is writable.
    char cmd[256] = {};
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    ssize_t n = read(fd, cmd, sizeof cmd - 1);
    close(fd);
    if (n <= 0 || !strchr(cmd, '.')) return {};
    std::string pkg(cmd);
    if (auto colon = pkg.find(':'); colon != std::string::npos) pkg.resize(colon);
    std::string dir = "/data/data/" + pkg + "/files";
    if (access(dir.c_str(), W_OK) != 0) return {};
    return dir;
}

namespace {

constexpr u32 kMagic = 0x3250424e;  // "NBP2" (NBP1 files list the blocks in random order)

std::string profile_path() {
    const std::string dir = app_files_dir();
    return dir.empty() ? dir : dir + "/ninbridge-blocks.bin";
}

double now_s() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return double(t.tv_sec) + t.tv_nsec / 1e9;
}

Cpu* main_cpu() {
    GuestThread& t = cur_thread();
    return t.cpus.empty() ? nullptr : t.cpus[0].get();
}

// The recorded blocks; those before g_next are compiled. Guarded by g_mu until the engine is wanted,
// from then on only used by the GL thread.
std::vector<u32> g_blocks;
size_t g_next = 0;
std::mutex g_mu;
std::atomic<bool> g_engine_wanted{false};
thread_local bool t_warming = false;
double g_last_touch = 0;
bool g_settled = false;  // the keyboard is visible and has stopped changing

void compile_some(Cpu& cpu, size_t n) {
    const auto from = g_blocks.begin() + ptrdiff_t(g_next);
    n = std::min(n, g_blocks.size() - g_next);
    cpu.jit->Precompile({from, from + ptrdiff_t(n)});
    g_next += n;
    if (g_next == g_blocks.size()) NB_LOGI("warmup: all %zu blocks compiled", g_blocks.size());
}

void save_profile(Cpu& cpu) {
    std::string path = profile_path();
    if (path.empty()) return;
    std::vector<u32> pcs = cpu.jit->CompiledPCs();
    if (pcs.empty()) return;
    cpu.thread->compiled_hint = pcs.size();
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return;
    u32 header[4] = {kMagic, guest_image_id(), u32(pcs.size()), 0};
    bool ok = fwrite(header, sizeof header, 1, f) == 1 && fwrite(pcs.data(), 4, pcs.size(), f) == pcs.size();
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp.c_str(), path.c_str()) == 0) {
        NB_LOGI("warmup: saved %zu compiled blocks", pcs.size());
    } else {
        unlink(tmp.c_str());
    }
}

}  // namespace

void warmup_load() {
    std::string path = profile_path();
    if (path.empty()) return;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        NB_LOGI("warmup: no block profile yet");
        return;
    }
    u32 header[4];
    std::vector<u32> pcs;
    if (fread(header, sizeof header, 1, f) == 1 && header[0] == kMagic && header[1] == guest_image_id() &&
        header[2] < (1u << 22)) {
        pcs.resize(header[2]);
        if (fread(pcs.data(), 4, pcs.size(), f) != pcs.size()) pcs.clear();
    }
    fclose(f);
    std::erase_if(pcs, [](u32 pc) { return (pc & 3) || !guest_is_code(pc); });
    // Compiled in the order they were first needed, blocks that run together sit together in the code
    // cache. (Hash table order made every frame ~18% slower through instruction cache and TLB misses.)
    g_blocks = std::move(pcs);
}

void warmup_precompile() {
    std::lock_guard lk(g_mu);
    if (g_engine_wanted || g_blocks.empty()) return;
    t_warming = true;
    if (Cpu* cpu = main_cpu()) {
        double t0 = now_s();
        while (!g_engine_wanted && g_next < g_blocks.size()) compile_some(*cpu, 2048);
        cpu->thread->compiled_hint = g_next;
        NB_LOGI("warmup: precompiled %zu of %zu blocks in %.0f ms", g_next, g_blocks.size(), (now_s() - t0) * 1e3);
    }
    release_current_guest_thread();
    t_warming = false;
}

void warmup_yield() {
    if (t_warming || g_engine_wanted) return;
    if (g_blocks.empty()) return;  // still loading the library
    g_engine_wanted = true;
    std::lock_guard lk(g_mu);
}

void warmup_note_touch() { g_last_touch = now_s(); }

void warmup_note_frame() {
    static double first = 0, last_save = 0;
    static size_t saved_count = 0;
    static double previous = 0;
    double t = now_s();
    if (first == 0) first = t;
    const bool idle = t - previous > 0.1;  // only the view's heartbeat is left
    previous = t;
    if (g_next < g_blocks.size()) {
        // The new profile would lack the blocks that are not compiled yet, so save it later.
        g_settled = g_settled || idle || t - first > 4;
        if (!g_settled || t - g_last_touch < 1) return;
        Cpu* cpu = main_cpu();
        const double end = t + (idle ? 0.03 : 0.003);
        while (cpu && g_next < g_blocks.size() && now_s() < end) compile_some(*cpu, 64);
        return;
    }
    // Save once the keyboard has settled, again after some typing, then whenever it grows a lot.
    static const double first_save = getenv("NB_WARMUP_FIRST_SAVE_S") ? atof(getenv("NB_WARMUP_FIRST_SAVE_S")) : 20;
    double since = t - first;
    bool due = (saved_count == 0 && since > first_save) || (last_save < first + 120 && since > 120) ||
               (since > 120 && t - last_save > 600);
    if (!due) return;
    Cpu* cpu = main_cpu();
    if (!cpu) return;
    size_t n = cpu->jit->CompiledPCs().size();
    last_save = t;
    if (saved_count && n < saved_count + saved_count / 20) return;
    save_profile(*cpu);
    saved_count = n;
}

}  // namespace nb
