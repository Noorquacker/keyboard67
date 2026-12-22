// Headless, deterministic run of the guest keyboard engine: fake JNI, recording GL, fake clock.
// Prints a hash of the GL command stream per frame so different JIT backends can be compared.
//   ninheadless <assets-dir> <home-dir> [frames]
#include <jni.h>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <malloc.h>

extern "C" {
int64_t nb_fake_time_us = 1700000000LL * 1000000;
JNIEnv* fake_jni_env(const char* home, std::string* ops);
JavaVM* fake_jni_vm();
jclass fake_jni_class(const char* name);
jstring fake_jni_string(const char* s);
uint64_t fakegl_take_hash(uint64_t* calls, uint64_t* draws);
void fakegl_trace(FILE* f);
void fakegl_quiet(bool q);
unsigned nb_guest_heap_used_kb();
void heap_report_c();

jint JNI_OnLoad(JavaVM*, void*);
void Java_com_jormy_nin_NINLib_init(JNIEnv*, jclass, jint, jint, jint, jint);
void Java_com_jormy_nin_NINLib_step(JNIEnv*, jclass);
jboolean Java_com_jormy_nin_NINLib_frameChanged(JNIEnv*, jclass);
jlong Java_com_jormy_nin_NINLib_syncTiming(JNIEnv*, jclass, jlong);
void Java_com_jormy_nin_NINLib_onTouchEvent(JNIEnv*, jclass, jint, jint, jfloat, jfloat, jfloat, jfloat, jlong);
void Java_com_jormy_nin_NINLib_onChangeAppOrTextbox(JNIEnv*, jclass, jstring, jstring, jstring);
void Java_com_jormy_nin_NINLib_onTextSelection(JNIEnv*, jclass, jstring, jstring, jstring, jstring);
jint Java_com_jormy_nin_NINLib_getUnicodeBackIndex(JNIEnv*, jclass, jstring, jint);
jlong Java_com_jormy_nin_NINLib_processSoftKeyboardCursorMovementLeft(JNIEnv*, jclass, jstring);
}

int selftest();

static JNIEnv* env;
static jclass cls;
static int frame_no = 0;
int g_frame_no_for_trace = 0;

static int64_t now_ms() { return nb_fake_time_us / 1000; }

static double real_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
static bool g_bench = false;
static double g_step_ms = 0, g_touch_ms = 0;
static int g_steps = 0, g_touches = 0;

static void bench_report(const char* what) {
    static double last = real_ms();
    double t = real_ms();
    long rss = 0, anon = 0;
    if (FILE* f = fopen("/proc/self/status", "r")) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            sscanf(line, "VmRSS: %ld", &rss);
            sscanf(line, "RssAnon: %ld", &anon);
        }
        fclose(f);
    }
    fprintf(stderr, "bench %-10s %8.1f ms", what, t - last);
    if (g_steps) fprintf(stderr, "  step %.3f ms x%d", g_step_ms / g_steps, g_steps);
    if (g_touches) fprintf(stderr, "  touch %.3f ms x%d", g_touch_ms / g_touches, g_touches);
    fprintf(stderr, "  rss %ld MB (anon %ld MB)\n", rss >> 10, anon >> 10);
    g_step_ms = g_touch_ms = 0;
    g_steps = g_touches = 0;
    last = real_ms();
}

static void frame() {
    static int trace_frame = getenv("FAKEGL_TRACE_FRAME") ? atoi(getenv("FAKEGL_TRACE_FRAME")) : -1;
    if (frame_no == trace_frame) fakegl_trace(stderr);
    g_frame_no_for_trace = frame_no;
    double t0 = real_ms();
    Java_com_jormy_nin_NINLib_step(env, cls);
    g_step_ms += real_ms() - t0;
    ++g_steps;
    fakegl_trace(nullptr);
    nb_fake_time_us += 16667;
    uint64_t calls, draws;
    uint64_t hsh = fakegl_take_hash(&calls, &draws);
    bool changed = Java_com_jormy_nin_NINLib_frameChanged(env, cls);
    if (g_bench) return;
    printf("frame %4d  gl=%016" PRIx64 "  calls=%" PRIu64 " draws=%" PRIu64 " changed=%d\n", frame_no++, hsh, calls, draws,
           changed);
}

static void touch(int action, float x, float y) {
    double t0 = real_ms();
    Java_com_jormy_nin_NINLib_onTouchEvent(env, cls, 0, action, x, y, 1.f, 0.1f, now_ms());
    g_touch_ms += real_ms() - t0;
    ++g_touches;
}

static void tap(float x, float y) {
    touch(0, x, y);
    for (int i = 0; i < 3; ++i) frame();
    touch(2, x, y);
    for (int i = 0; i < 6; ++i) frame();
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <assets-dir> <home-dir> [frames]\n", argv[0]);
        return 2;
    }
    setenv("NIN_ASSETS", argv[1], 1);
    int extra = argc > 3 ? atoi(argv[3]) : 60;
    // NB_BENCH=<n>: time each phase and n rounds of typing instead of printing frame hashes.
    int bench_rounds = getenv("NB_BENCH") ? atoi(getenv("NB_BENCH")) : 0;
    g_bench = bench_rounds > 0;
    fakegl_quiet(g_bench);
    if (g_bench) bench_report("start");
    std::string ops;
    env = fake_jni_env(argv[2], &ops);
    cls = fake_jni_class("com/jormy/nin/NINLib");
    setvbuf(stdout, nullptr, _IOLBF, 0);

    JNI_OnLoad(fake_jni_vm(), nullptr);
    if (g_bench) bench_report("load");
    if (getenv("NB_SELFTEST")) return selftest();
    printf("host heap after load: %.1f MB\n", mallinfo().uordblks / 1048576.0);
    Java_com_jormy_nin_NINLib_syncTiming(env, cls, now_ms());
    Java_com_jormy_nin_NINLib_init(env, cls, 1080, 760, 1080, 2340);
    if (g_bench) bench_report("init");
    uint64_t c, d;
    printf("init  gl=%016" PRIx64 "\n", fakegl_take_hash(&c, &d));
    printf("host heap after init: %.1f MB\n", mallinfo().uordblks / 1048576.0);
    Java_com_jormy_nin_NINLib_onChangeAppOrTextbox(env, cls, fake_jni_string("com.example.notes"),
                                                   fake_jni_string("body"), fake_jni_string("text"));
    Java_com_jormy_nin_NINLib_onTextSelection(env, cls, fake_jni_string("Hello "), fake_jni_string(""),
                                              fake_jni_string(""), fake_jni_string(""));
    for (int i = 0; i < 30; ++i) frame();
    if (g_bench) bench_report("first 30");
    const char* rows[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
    const float geom[3][3] = {{0.050f, 0.0985f, 0.50f}, {0.089f, 0.0995f, 0.64f}, {0.198f, 0.0995f, 0.785f}};
    for (const char* word : {"howdy", "hello"}) {
        for (const char* p = word; *p; ++p)
            for (int r = 0; r < 3; ++r)
                for (int i = 0; rows[r][i]; ++i)
                    if (rows[r][i] == *p) tap((geom[r][0] + i * geom[r][1]) * 1080, geom[r][2] * 760);
    }
    for (int i = 0; i < extra; ++i) frame();
    if (g_bench) {
        bench_report("typing");
        for (int r = 0; r < bench_rounds; ++r) {
            for (const char* p = "helloworld"; *p; ++p)
                for (int rr = 0; rr < 3; ++rr)
                    if (const char* k = strchr(rows[rr], *p))
                        tap((geom[rr][0] + (k - rows[rr]) * geom[rr][1]) * 1080, geom[rr][2] * 760);
            bench_report(r + 1 < bench_rounds ? "round" : "last");
        }
        return 0;
    }
    // Leak check: keep typing and report guest heap growth.
    int rounds = getenv("NB_LEAK_ROUNDS") ? atoi(getenv("NB_LEAK_ROUNDS")) : 0;
    for (int r = 0; r < rounds; ++r) {
        for (const char* p = "helloworld"; *p; ++p)
            for (int rr = 0; rr < 3; ++rr)
                for (int i = 0; rows[rr][i]; ++i)
                    if (rows[rr][i] == *p) tap((geom[rr][0] + i * geom[rr][1]) * 1080, geom[rr][2] * 760);
        if (r % 10 == 9) {
            printf("leak round %d guest heap %u KB\n", r + 1, nb_guest_heap_used_kb());
            fprintf(stderr, "REPORT round %d\n", r + 1);
            heap_report_c();
        }
    }
    printf("backIndex=%d cursorLeft=%" PRId64 "\n",
           Java_com_jormy_nin_NINLib_getUnicodeBackIndex(env, cls, fake_jni_string("hello"), 3),
           int64_t(Java_com_jormy_nin_NINLib_processSoftKeyboardCursorMovementLeft(env, cls,
                                                                                  fake_jni_string("hello world"))));
    printf("host heap in use: %.1f MB\n", mallinfo().uordblks / 1048576.0);
    heap_report_c();
    printf("ops:\n%s", ops.c_str());
    return 0;
}
