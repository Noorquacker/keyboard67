// Emoji, drawn by Android.
//
// The engine renders text with FreeType into white-on-transparent textures, one per string, and has
// a black-and-white emoji font from 2013. The hooks below take emoji out of that path: whole sequences
// (flags, skin tones, families) are drawn by EmojiRenderer.kt with the emoji font of the device and
// copied into the string's texture in color.
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(__ANDROID__) && !defined(NB_HEADLESS)
#define NB_ANDROID_RUNTIME 1
#include <GLES2/gl2.h>
#endif

#include "jni_bridge.h"
#include "nb.h"

namespace nb {
namespace {

struct Range {
    u32 first, last;
};
// Unicode 18 emoji-data.txt: Emoji (BMP only; everything in the emoji planes counts), Emoji_Presentation
// (BMP only) and Emoji_Modifier_Base.
constexpr Range kBmpEmoji[] = {
    {0x203c, 0x203c}, {0x2049, 0x2049}, {0x2122, 0x2122}, {0x2139, 0x2139}, {0x2194, 0x2199}, {0x21a9, 0x21aa},
    {0x231a, 0x231b}, {0x2328, 0x2328}, {0x23cf, 0x23cf}, {0x23e9, 0x23f3}, {0x23f8, 0x23fa}, {0x24c2, 0x24c2},
    {0x25aa, 0x25ab}, {0x25b6, 0x25b6}, {0x25c0, 0x25c0}, {0x25fb, 0x25fe}, {0x2600, 0x2604}, {0x260e, 0x260e},
    {0x2611, 0x2611}, {0x2614, 0x2615}, {0x2618, 0x2618}, {0x261d, 0x261d}, {0x2620, 0x2620}, {0x2622, 0x2623},
    {0x2626, 0x2626}, {0x262a, 0x262a}, {0x262e, 0x262f}, {0x2638, 0x263a}, {0x2640, 0x2640}, {0x2642, 0x2642},
    {0x2648, 0x2653}, {0x265f, 0x2660}, {0x2663, 0x2663}, {0x2665, 0x2666}, {0x2668, 0x2668}, {0x267b, 0x267b},
    {0x267e, 0x267f}, {0x2692, 0x2697}, {0x2699, 0x2699}, {0x269b, 0x269c}, {0x26a0, 0x26a1}, {0x26a7, 0x26a7},
    {0x26aa, 0x26ab}, {0x26b0, 0x26b1}, {0x26bd, 0x26be}, {0x26c4, 0x26c5}, {0x26c8, 0x26c8}, {0x26ce, 0x26cf},
    {0x26d1, 0x26d1}, {0x26d3, 0x26d4}, {0x26e9, 0x26ea}, {0x26f0, 0x26f5}, {0x26f7, 0x26fa}, {0x26fd, 0x26fd},
    {0x2702, 0x2702}, {0x2705, 0x2705}, {0x2708, 0x270d}, {0x270f, 0x270f}, {0x2712, 0x2712}, {0x2714, 0x2714},
    {0x2716, 0x2716}, {0x271d, 0x271d}, {0x2721, 0x2721}, {0x2728, 0x2728}, {0x2733, 0x2734}, {0x2744, 0x2744},
    {0x2747, 0x2747}, {0x274c, 0x274c}, {0x274e, 0x274e}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2763, 0x2764},
    {0x2795, 0x2797}, {0x27a1, 0x27a1}, {0x27b0, 0x27b0}, {0x27bf, 0x27bf}, {0x2934, 0x2935}, {0x2b05, 0x2b07},
    {0x2b1b, 0x2b1c}, {0x2b50, 0x2b50}, {0x2b55, 0x2b55}, {0x3030, 0x3030}, {0x303d, 0x303d}, {0x3297, 0x3297},
    {0x3299, 0x3299},
};
constexpr Range kBmpEmojiPresentation[] = {
    {0x231a, 0x231b}, {0x23e9, 0x23ec}, {0x23f0, 0x23f0}, {0x23f3, 0x23f3}, {0x25fd, 0x25fe}, {0x2614, 0x2615},
    {0x2648, 0x2653}, {0x267f, 0x267f}, {0x2693, 0x2693}, {0x26a1, 0x26a1}, {0x26aa, 0x26ab}, {0x26bd, 0x26be},
    {0x26c4, 0x26c5}, {0x26ce, 0x26ce}, {0x26d4, 0x26d4}, {0x26ea, 0x26ea}, {0x26f2, 0x26f3}, {0x26f5, 0x26f5},
    {0x26fa, 0x26fa}, {0x26fd, 0x26fd}, {0x2705, 0x2705}, {0x270a, 0x270b}, {0x2728, 0x2728}, {0x274c, 0x274c},
    {0x274e, 0x274e}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27b0, 0x27b0}, {0x27bf, 0x27bf},
    {0x2b1b, 0x2b1c}, {0x2b50, 0x2b50}, {0x2b55, 0x2b55},
};
constexpr Range kModifierBase[] = {
    {0x261d, 0x261d}, {0x26f9, 0x26f9}, {0x270a, 0x270d}, {0x1f385, 0x1f385}, {0x1f3c2, 0x1f3c4},
    {0x1f3c7, 0x1f3c7}, {0x1f3ca, 0x1f3cc}, {0x1f442, 0x1f443}, {0x1f446, 0x1f450}, {0x1f466, 0x1f478},
    {0x1f47c, 0x1f47c}, {0x1f481, 0x1f483}, {0x1f485, 0x1f487}, {0x1f48f, 0x1f48f}, {0x1f491, 0x1f491},
    {0x1f4aa, 0x1f4aa}, {0x1f574, 0x1f575}, {0x1f57a, 0x1f57a}, {0x1f590, 0x1f590}, {0x1f595, 0x1f596},
    {0x1f645, 0x1f647}, {0x1f64b, 0x1f64f}, {0x1f6a3, 0x1f6a3}, {0x1f6b4, 0x1f6b6}, {0x1f6c0, 0x1f6c0},
    {0x1f6cc, 0x1f6cc}, {0x1f90c, 0x1f90c}, {0x1f90f, 0x1f90f}, {0x1f918, 0x1f91f}, {0x1f926, 0x1f926},
    {0x1f930, 0x1f939}, {0x1f93c, 0x1f93e}, {0x1f977, 0x1f977}, {0x1f9b5, 0x1f9b6}, {0x1f9b8, 0x1f9b9},
    {0x1f9bb, 0x1f9bb}, {0x1f9cd, 0x1f9cf}, {0x1f9d1, 0x1f9dd}, {0x1fac3, 0x1fac5}, {0x1faf0, 0x1fafa},
};

template <size_t N>
bool in(const Range (&ranges)[N], u32 c) {
    auto it = std::upper_bound(std::begin(ranges), std::end(ranges), c, [](u32 v, const Range& r) { return v < r.first; });
    return it != std::begin(ranges) && c <= std::prev(it)->last;
}

bool is_regional(u32 c) { return c >= 0x1f1e6 && c <= 0x1f1ff; }
bool is_skin_tone(u32 c) { return c >= 0x1f3fb && c <= 0x1f3ff; }
bool is_tag(u32 c) { return c >= 0xe0020 && c <= 0xe007f; }
constexpr u32 kZwj = 0x200d, kEmojiStyle = 0xfe0f, kTextStyle = 0xfe0e, kKeycap = 0x20e3;

bool is_astral_emoji(u32 c) {
    return (c >= 0x1f300 && c <= 0x1faff) || c == 0x1f004 || c == 0x1f0cf || (c >= 0x1f170 && c <= 0x1f171) ||
           (c >= 0x1f17e && c <= 0x1f17f) || c == 0x1f18e || (c >= 0x1f191 && c <= 0x1f19a) ||
           (c >= 0x1f201 && c <= 0x1f251);
}

// Number of code points of the emoji at p, 0 if there is none. Characters that are text unless
// followed by U+FE0F only count if text_default is set.
u32 emoji_length(const u32* p, u32 n, bool text_default) {
    auto at = [&](u32 i) { return i < n ? p[i] : 0; };
    const u32 c = p[0];
    if (is_regional(c)) return is_regional(at(1)) ? 2 : 0;
    if (c < 0x80) {
        if (!((c >= '0' && c <= '9') || c == '#' || c == '*')) return 0;
        return at(1) == kKeycap ? 2 : at(1) == kEmojiStyle && at(2) == kKeycap ? 3 : 0;
    }
    if (at(1) == kTextStyle) return 0;
    if (!is_astral_emoji(c) && !in(kBmpEmojiPresentation, c) && at(1) != kEmojiStyle &&
        !(text_default && in(kBmpEmoji, c)))
        return 0;
    u32 i = 1;
    for (;;) {
        if (at(i) == kEmojiStyle) ++i;
        if (is_skin_tone(at(i))) ++i;
        while (is_tag(at(i))) ++i;
        if (at(i) == kKeycap) ++i;
        if (at(i) != kZwj || at(i + 1) < 0x2000) return i;
        i += 2;
    }
}

std::vector<u32> decode_utf8(std::string_view s) {
    std::vector<u32> out;
    for (size_t i = 0; i < s.size();) {
        const u8 b = u8(s[i]);
        const size_t len = b < 0x80 ? 1 : b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
        u32 c = len == 1 ? b : b & (0x7f >> len);
        for (size_t k = 1; k < len; ++k) c = c << 6 | (i + k < s.size() ? u8(s[i + k]) & 0x3f : 0);
        out.push_back(c);
        i += len;
    }
    return out;
}

void append_utf8(std::string& s, u32 c) {
    if (c < 0x80) {
        s += char(c);
    } else if (c < 0x800) {
        s += {char(0xc0 | c >> 6), char(0x80 | (c & 0x3f))};
    } else if (c < 0x10000) {
        s += {char(0xe0 | c >> 12), char(0x80 | (c >> 6 & 0x3f)), char(0x80 | (c & 0x3f))};
    } else {
        s += {char(0xf0 | c >> 18), char(0x80 | (c >> 12 & 0x3f)), char(0x80 | (c >> 6 & 0x3f)), char(0x80 | (c & 0x3f))};
    }
}

// libstdc++'s old std::string: a pointer to the characters, with the length 12 bytes before them.
std::string_view guest_string(gaddr s) {
    const gaddr chars = rd<u32>(s);
    return {hs(chars), rd<u32>(chars - 12)};
}

struct Glyph {
    s32 width = 0, height = 0, ascent = 0, advance = 0;
    std::vector<u32> pixels;  // RGBA; empty: the device cannot draw it
};

// ---------------------------------------------------------------- sequences as one number
//
// The engine remembers a recently used emoji as (at most) two code points. Longer sequences are given a
// number outside of Unicode instead, a hash, which unicodify() turns back into the text. Recent emoji are
// saved by the engine, so the texts are kept in a file, one per line.

class Sequences {
public:
    static constexpr u32 kFlag = 0x40000000;

    u32 id(const std::string& text) {
        const u32 key = hash(text);
        if (texts_.emplace(key, text).second && !path_.empty()) {
            if (FILE* f = fopen(path_.c_str(), "ab")) {
                fprintf(f, "%s\n", text.c_str());
                fclose(f);
            }
        }
        return key;
    }
    std::string text(u32 id) const {
        auto it = texts_.find(id);
        return it == texts_.end() ? std::string() : it->second;
    }

    static Sequences& get() {
        static Sequences s;
        return s;
    }

private:
    Sequences() {
        const std::string dir = app_files_dir();
        if (dir.empty()) return;
        path_ = dir + "/ninbridge-emoji.txt";
        if (FILE* f = fopen(path_.c_str(), "rb")) {
            char line[256];
            while (fgets(line, sizeof line, f)) {
                std::string text(line, strcspn(line, "\n"));
                texts_.emplace(hash(text), text);
            }
            fclose(f);
        }
    }
    static u32 hash(const std::string& text) {
        u32 v = 0x811c9dc5;  // FNV-1a
        for (char ch : text) v = (v ^ u8(ch)) * 0x01000193;
        return kFlag | (v & (kFlag - 1));
    }

    std::unordered_map<u32, std::string> texts_;
    std::string path_;
};

struct UsedEmoji {
    u32 first, second;
};

UsedEmoji used_emoji(const u32* chars, u32 n) {
    if (n <= 2) return {chars[0], n == 2 ? chars[1] : 0};
    std::string text;
    for (u32 i = 0; i < n; ++i) append_utf8(text, chars[i]);
    return {Sequences::get().id(text), 0};
}

// A new libstdc++ string (see guest_string) with one owner.
gaddr new_guest_string(std::string_view s) {
    const u32 n = u32(s.size());
    const gaddr rep = gmalloc(12 + n + 1);
    wr<u32>(rep, n);
    wr<u32>(rep + 4, n);
    wr<u32>(rep + 8, 0);
    std::memcpy(h(rep + 12), s.data(), n);
    wr<u8>(rep + 12 + n, 0);
    return rep + 12;
}

// ---------------------------------------------------------------- EmojiRenderer.kt

#ifdef NB_ANDROID_RUNTIME
struct Renderer {
    jclass cls = nullptr;
    jmethodID draw = nullptr, filter = nullptr;
};

const Renderer& renderer(JNIEnv* env) {
    static const Renderer r = [&] {
        Renderer v;
        if (jclass c = env->FindClass("com/nqind/keyboard67/EmojiRenderer")) {
            v.cls = static_cast<jclass>(env->NewGlobalRef(c));
            env->DeleteLocalRef(c);
            v.draw = env->GetStaticMethodID(v.cls, "draw", "([BI)[I");
            v.filter = env->GetStaticMethodID(v.cls, "filterList", "([B)[B");
        }
        if (!v.draw || !v.filter) fatal("EmojiRenderer is missing from the app");
        return v;
    }();
    return r;
}

jbyteArray to_bytes(JNIEnv* env, std::string_view s) {
    jbyteArray a = env->NewByteArray(jsize(s.size()));
    if (!a) fatal("out of memory");
    env->SetByteArrayRegion(a, 0, jsize(s.size()), reinterpret_cast<const jbyte*>(s.data()));
    return a;
}

// Logs and clears a pending Java exception.
bool failed(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe();
    env->ExceptionClear();
    return true;
}

Glyph draw_glyph(std::string_view text, s32 size) {
    JNIEnv* env = jni_env();
    const Renderer& r = renderer(env);
    Glyph g;
    jbyteArray in = to_bytes(env, text);
    auto out = static_cast<jintArray>(env->CallStaticObjectMethod(r.cls, r.draw, in, jint(size)));
    env->DeleteLocalRef(in);
    if (failed(env) || !out) return g;
    jint head[4];
    env->GetIntArrayRegion(out, 0, 4, head);
    g.width = head[0];
    g.height = head[1];
    g.ascent = head[2];
    g.advance = head[3];
    g.pixels.resize(size_t(g.width) * size_t(g.height));
    env->GetIntArrayRegion(out, 4, jsize(g.pixels.size()), reinterpret_cast<jint*>(g.pixels.data()));
    env->DeleteLocalRef(out);
    for (u32& p : g.pixels) p = (p & 0xff00ff00) | (p >> 16 & 0xff) | (p & 0xff) << 16;  // ARGB -> RGBA bytes
    return g;
}

void upload(u32 texture, s32 x, s32 y, const Glyph& g) {
    GLint bound = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, g.width, g.height, GL_RGBA, GL_UNSIGNED_BYTE, g.pixels.data());
    glBindTexture(GL_TEXTURE_2D, GLuint(bound));
}
#else
Glyph draw_glyph(std::string_view, s32) { return {}; }
void upload(u32, s32, s32, const Glyph&) {}
#endif

// ---------------------------------------------------------------- hooks
//
// A hook runs before the original function, at its entry. It either lets it run (the default), answers
// the call itself, or sends it to another function with other arguments.

constexpr int kIp = 12, kLr = 14;

template <auto F>
void hook(Ctx& c) {
    static const gaddr original = guest_sym(c.name);
    c.r[kIp] = original;
    F(c);
}
void answer(Ctx& c, u32 v) {
    c.r[0] = v;
    c.r[kIp] = c.r[kLr];
}

// The string being rendered. generateTextTexture() first calls glyphCalcDimensions() for every
// character, to size the texture, and then glyphRenderFont() for every character.
struct Text {
    enum : s32 { kNotEmoji = -1, kContinuation = -2 };
    gaddr font = 0;
    std::vector<u32> chars;
    std::vector<s32> role;  // per character: index into glyphs, or one of the above
    std::vector<Glyph> glyphs;
    size_t measured = 0;
};
thread_local Text t_text;

// Strings that consist of nothing but emoji drawn by us. They are shown in their own colors.
std::unordered_set<std::string>& color_strings() {
    static auto& s = *new std::unordered_set<std::string>;
    return s;
}

// RenderedTextTexture FreetypeFont::generateTextTexture(const std::string&, const Flag32&)
void h_generateTextTexture(Ctx& c) {
    const gaddr font = c.r[1];
    const std::string_view s = guest_string(c.r[2]);
    Text& t = t_text;
    t.font = 0;
    if (std::none_of(s.begin(), s.end(), [](char ch) { return u8(ch) >= 0xe2; })) return;
    t.chars = decode_utf8(s);
    const u32 n = u32(t.chars.size());
    // Right-to-left strings are reversed character by character before rendering.
    if (std::any_of(t.chars.begin(), t.chars.end(), [](u32 ch) { return ch >= 0x590 && ch < 0x600; })) return;
    t.role.assign(n, Text::kNotEmoji);
    t.glyphs.clear();
    bool only_emoji = true;
    for (u32 i = 0; i < n;) {
        u32 len = emoji_length(&t.chars[i], n - i, false);
        if (!len && in(kBmpEmoji, t.chars[i])) {
            // Text by default: only if the font of the string does not have it.
            static const gaddr has = guest_sym("_ZN4Roen12FreetypeFont12hasCharacterEi");
            if (!(call_guest(has, {ga(font), ga(t.chars[i])}) & 0xff)) len = emoji_length(&t.chars[i], n - i, true);
        }
        Glyph g;
        if (len) {
            std::string text;
            for (u32 k = 0; k < len; ++k) append_utf8(text, t.chars[i + k]);
            g = draw_glyph(text, rd<s32>(font + 44));
        }
        if (g.pixels.empty()) {
            only_emoji = false;
            i += std::max(len, 1u);
            continue;
        }
        t.role[i] = s32(t.glyphs.size());
        t.glyphs.push_back(std::move(g));
        for (u32 k = 1; k < len; ++k) t.role[i + k] = Text::kContinuation;
        i += len;
    }
    if (t.glyphs.empty()) return;
    if (only_emoji) color_strings().emplace(s);
    t.font = font;
    t.measured = 0;
}

// bool FreetypeFont::glyphCalcDimensions(int ch, int& pen, int& top, int& bottom, int& left,
//                                        int& right_overhang, int& previous_glyph, bool...)
// top and bottom are relative to the baseline, downwards. The function calls itself for fallback fonts.
void h_glyphCalcDimensions(Ctx& c) {
    Text& t = t_text;
    if (!t.font || c.r[0] != t.font || t.measured >= t.role.size()) return;
    const s32 role = t.role[t.measured++];
    if (role == Text::kNotEmoji) return;
    if (role == Text::kContinuation) return answer(c, 0);
    const Glyph& g = t.glyphs[size_t(role)];
    const gaddr pen = c.r[2], top = c.r[3], bottom = rd<u32>(c.nsaa), previous = rd<u32>(c.nsaa + 12);
    wr<s32>(pen, rd<s32>(pen) + g.advance);
    wr<s32>(top, std::min(rd<s32>(top), -g.ascent));
    wr<s32>(bottom, std::max(rd<s32>(bottom), g.height - g.ascent));
    wr<u32>(previous, 0);  // no kerning
    answer(c, 1);
}

// bool FreetypeFont::glyphRenderFont(RenderedTextTexture&, int index, int ch, Texture*, int& pen, int top,
//                                    int& previous_glyph, bool...)
void h_glyphRenderFont(Ctx& c) {
    Text& t = t_text;
    if (!t.font || c.r[0] != t.font || c.r[2] >= t.role.size()) return;
    const s32 role = t.role[c.r[2]];
    if (role == Text::kNotEmoji) return;
    if (role == Text::kContinuation) return answer(c, 0);
    const Glyph& g = t.glyphs[size_t(role)];
    const gaddr texture = rd<u32>(c.nsaa), pen = rd<u32>(c.nsaa + 4), previous = rd<u32>(c.nsaa + 12);
    const s32 x = rd<s32>(pen), y = -rd<s32>(c.nsaa + 8) - g.ascent;
    if (x < 0 || y < 0 || x + g.width > rd<s32>(texture + 80) || y + g.height > rd<s32>(texture + 84)) return answer(c, 0);
    upload(rd<u32>(texture + 20), x, y, g);

    // std::vector<RenderedTextCharPos>::push_back
    struct CharPos {
        s16 index, x, y, width, height, line;
    };
    const gaddr vec = c.r[1] + 40;
    gaddr begin = rd<u32>(vec), end = rd<u32>(vec + 4);
    if (end == rd<u32>(vec + 8)) {
        const u32 used = end - begin, capacity = std::max<u32>(used * 2, 8 * sizeof(CharPos));
        const gaddr grown = gmalloc(capacity);
        if (used) std::memcpy(h(grown), h(begin), used);
        gfree(begin);
        begin = grown;
        end = grown + used;
        wr<u32>(vec, begin);
        wr<u32>(vec + 8, begin + capacity);
    }
    wr<CharPos>(end, {s16(c.r[2]), s16(x), s16(y), s16(g.width), s16(g.height), 0});
    wr<u32>(vec + 4, end + u32(sizeof(CharPos)));
    wr<s32>(pen, x + g.advance);
    wr<u32>(previous, 0);
    answer(c, 1);
}

// void RoenComponent::activateColor(): the tint for what the component draws next.
void h_activateColor(Ctx& c) {
    static const gaddr text_vtable = guest_sym("_ZTV20TextDisplayComponent") + 8;
    static const gaddr shader_color = guest_sym("_Z11shaderCol4fffff");
    const gaddr self = c.r[0];
    if (rd<u32>(self) != text_vtable) return;
    const std::string_view s = guest_string(self + 292);
    // Most texts are ASCII. A keycap emoji starts like one, but its second byte does not.
    if (s.size() < 2 || (u8(s[0]) < 0x80 && u8(s[1]) < 0x80)) return;
    if (!color_strings().count(std::string(s))) return;
    const gaddr color = self + (rd<u8>(self + 81) && rd<u8>(self + 82) ? 84 : 64);
    const float alpha = rd<float>(color + 12) * rd<float>(self + 52);
    c.r[0] = c.r[1] = c.r[2] = u32(gaf(1.f).v);
    c.r[3] = u32(gaf(alpha).v);
    c.r[kIp] = shader_color;
}

// std::vector<int> EasyParser::parseEmojiCharacter(): the next emoji of the emoji browser's list. The
// original knows the sequences of iOS 10.
void h_parseEmojiCharacter(Ctx& c) {
    static const gaddr peek = guest_sym("_ZN10EasyParser8peekCharEib");
    static const gaddr get = guest_sym("_ZN10EasyParser7getCharEv");
    const gaddr result = c.r[0], parser = c.r[1];
    std::vector<u32> chars;
    while (chars.size() < 32) {
        const u32 ch = u32(call_guest(peek, {ga(parser), ga(u32(chars.size())), ga(0)}));
        const u32 last = chars.empty() ? 0 : chars.back();
        const bool more = chars.empty() || last == kZwj || ch == kZwj || ch == kEmojiStyle || ch == kKeycap ||
                          is_skin_tone(ch) || is_tag(ch) || (chars.size() == 1 && is_regional(last) && is_regional(ch));
        if (!ch || !more) break;
        chars.push_back(ch);
    }
    const u32 len = chars.empty() ? 0 : emoji_length(chars.data(), u32(chars.size()), true);
    const gaddr data = len ? gmemdup(chars.data(), len * 4) : 0;
    for (u32 i = 0; i < len; ++i) call_guest(get, {ga(parser)});
    wr<u32>(result, data);
    wr<u32>(result + 4, data + len * 4);
    wr<u32>(result + 8, data + len * 4);
    answer(c, result);
}

// bool Shing::is_ios_emoji(int)
void h_is_ios_emoji(Ctx& c) {
    if (is_astral_emoji(c.r[0]) && !is_skin_tone(c.r[0])) answer(c, 1);
}

// bool Shing::is_racialable_ios_emoji(int)
void h_is_racialable_ios_emoji(Ctx& c) { answer(c, in(kModifierBase, c.r[0])); }

// std::string Morestring::unicodify(unsigned)
void h_unicodify(Ctx& c) {
    if ((c.r[1] >> 30) != 1) return;
    wr<u32>(c.r[0], new_guest_string(Sequences::get().text(c.r[1])));
    answer(c, c.r[0]);
}

// void UsedEmoji::fromString(const std::string&)
void h_fromString(Ctx& c) {
    const std::vector<u32> chars = decode_utf8(guest_string(c.r[1]));
    if (chars.size() > 2) wr<UsedEmoji>(c.r[0], used_emoji(chars.data(), u32(chars.size()))), answer(c, 0);
}

// void EmojiTracker::trackEmoji(const std::string& text, bool): adds the emoji in text to the recent ones.
// The original takes a sequence apart into its code points.
void h_trackEmoji(Ctx& c) {
    static const gaddr add = guest_sym("_ZN5Emkey12EmojiTracker16forceAddNewEmojiEiNS_9UsedEmojiE");
    const gaddr self = c.r[0];
    const u32 window = c.r[2] ? 5 : 8;  // not again if among the last so many
    const std::string_view text = guest_string(c.r[1]);
    answer(c, 0);
    if (text.size() > 150 || std::none_of(text.begin(), text.end(), [](char ch) { return u8(ch) >= 0xe2; })) return;
    const std::vector<u32> chars = decode_utf8(text);
    const gaddr arg = gmalloc(sizeof(UsedEmoji));
    for (u32 i = 0; i < chars.size();) {
        const u32 len = emoji_length(&chars[i], u32(chars.size()) - i, true);
        if (len && !is_skin_tone(chars[i])) {
            wr<UsedEmoji>(arg, used_emoji(&chars[i], len));
            call_guest(add, {ga(self), ga(window), ga(arg)});
        }
        i += std::max(len, 1u);
    }
    gfree(arg);
}

// std::vector<UsedEmoji> EmojiTracker::getRecentEmojis(), with or without a maximum: leaves out the parts of
// sequences that were saved before trackEmoji() kept them together.
void h_getRecentEmojis(Ctx& c) {
    const gaddr result = c.r[0];
    call_guest(c.r[kIp], {ga(result), ga(c.r[1]), ga(c.r[2])});
    gaddr out = rd<u32>(result);
    const gaddr end = rd<u32>(result + 4);
    for (gaddr p = out; p != end; p += sizeof(UsedEmoji)) {
        const auto e = rd<UsedEmoji>(p);
        if (e.first == kZwj || e.first == kEmojiStyle || is_skin_tone(e.first) || is_tag(e.first) ||
            (is_regional(e.first) && !is_regional(e.second)))
            continue;
        wr(out, e);
        out += sizeof(UsedEmoji);
    }
    wr<u32>(result + 4, out);
    answer(c, result);
}

struct Hook {
    const char* symbol;
    Handler fn;
};
constexpr Hook kHooks[] = {
    {"_ZN4Roen12FreetypeFont19generateTextTextureERKSsRKN5Shing6Flag32E", hook<h_generateTextTexture>},
    {"_ZN4Roen12FreetypeFont19glyphCalcDimensionsEiRiS1_S1_S1_S1_S1_bbbb", hook<h_glyphCalcDimensions>},
    {"_ZN4Roen12FreetypeFont15glyphRenderFontER19RenderedTextTextureiiP7TextureRiiS5_bb", hook<h_glyphRenderFont>},
    {"_ZN13RoenComponent13activateColorEv", hook<h_activateColor>},
    {"_ZN10EasyParser19parseEmojiCharacterEv", hook<h_parseEmojiCharacter>},
    {"_ZN10Morestring9unicodifyEj", hook<h_unicodify>},
    {"_ZN5Emkey9UsedEmoji10fromStringERKSs", hook<h_fromString>},
    {"_ZN5Emkey12EmojiTracker10trackEmojiERKSsb", hook<h_trackEmoji>},
    {"_ZN5Emkey12EmojiTracker15getRecentEmojisEv", hook<h_getRecentEmojis>},
    {"_ZN5Emkey12EmojiTracker15getRecentEmojisEi", hook<h_getRecentEmojis>},
    {"_ZN5Shing12is_ios_emojiEi", hook<h_is_ios_emoji>},
    {"_ZN5Shing23is_racialable_ios_emojiEi", hook<h_is_racialable_ios_emoji>},
};

}  // namespace

std::unordered_map<std::string_view, gaddr> emoji_hooks() {
    std::unordered_map<std::string_view, gaddr> t;
    for (const Hook& h : kHooks) {
        const gaddr stub = make_stub(h.symbol, h.fn);
        wr<u32>(stub + 4, 0xe12fff1c);  // bx ip: go where the hook decided
        t[h.symbol] = stub;
    }
    return t;
}

bool emoji_filter_list(const char* asset, std::string& data) {
#ifdef NB_ANDROID_RUNTIME
    if (std::string_view(asset) != "bonusthings/ios10emojis.strext") return false;
    JNIEnv* env = jni_env();
    jbyteArray in = to_bytes(env, data);
    auto out = static_cast<jbyteArray>(env->CallStaticObjectMethod(renderer(env).cls, renderer(env).filter, in));
    env->DeleteLocalRef(in);
    if (failed(env) || !out) return false;
    data.resize(size_t(env->GetArrayLength(out)));
    env->GetByteArrayRegion(out, 0, jsize(data.size()), reinterpret_cast<jbyte*>(data.data()));
    env->DeleteLocalRef(out);
    return true;
#else
    (void)asset;
    (void)data;
    return false;
#endif
}

}  // namespace nb
