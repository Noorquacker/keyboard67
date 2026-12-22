#include <cxxabi.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <unordered_map>

#include "cpu.h"
#include "nb.h"

#ifndef PT_ARM_EXIDX
#define PT_ARM_EXIDX 0x70000001
#endif
#ifndef PT_GNU_RELRO
#define PT_GNU_RELRO 0x6474e552
#endif
#ifndef R_ARM_ABS32
#define R_ARM_ABS32 2
#define R_ARM_GLOB_DAT 21
#define R_ARM_JUMP_SLOT 22
#define R_ARM_RELATIVE 23
#endif

// The original 32-bit library, embedded by guest_image.S.
extern "C" const unsigned char nb_guest_image[];
extern "C" const unsigned char nb_guest_image_end[];

namespace nb {

namespace {

struct Loaded {
    gaddr base = 0;
    u32 image_size = 0;
    gaddr code_lo = 0, code_hi = 0;  // executable PT_LOAD
    // Ranges the JIT may read at compile time. Empty until relocation is finished.
    gaddr const_lo[2] = {}, const_hi[2] = {};
    u32 image_id = 0;                // hash of the build-id note
    gaddr exidx = 0;
    u32 exidx_count = 0;
    gaddr symtab = 0, strtab = 0, hash = 0;
    u32 nsyms = 0;
} L;

const Elf32_Sym* sym(u32 i) { return hp<Elf32_Sym>(L.symtab + i * u32(sizeof(Elf32_Sym))); }

// The guest functions sorted by address: (address, guest name pointer). Only crash dumps and thread
// start-up messages need it, so it is built on first use.
const std::vector<std::pair<gaddr, gaddr>>& functions() {
    static const auto funcs = [] {
        std::vector<std::pair<gaddr, gaddr>> v;
        for (u32 i = 1; i < L.nsyms; ++i) {
            const Elf32_Sym* s = sym(i);
            int bind = ELF32_ST_BIND(s->st_info);
            if (s->st_shndx == SHN_UNDEF || ELF32_ST_TYPE(s->st_info) != STT_FUNC) continue;
            if (bind == STB_GLOBAL || bind == STB_WEAK) v.push_back({(L.base + s->st_value) & ~1u, L.strtab + s->st_name});
        }
        std::sort(v.begin(), v.end());
        return v;
    }();
    return funcs;
}

// Maps the whole host pages of [src, src + size), part of the embedded image, at dst straight from
// the file this library was loaded from (the .so, or the APK holding it), so that they stay clean,
// evictable page cache instead of a second, dirty copy. Returns the number of bytes mapped.
u32 map_from_own_file(gaddr dst, const u8* src, u32 size) {
    size &= ~(g_host_page - 1);
    if (!size || (dst & (g_host_page - 1))) return 0;
    FILE* maps = fopen("/proc/self/maps", "re");
    if (!maps) return 0;
    char line[4096], path[4096];
    u32 mapped = 0;
    while (fgets(line, sizeof line, maps)) {
        unsigned long long lo, hi, off;
        if (sscanf(line, "%llx-%llx %*s %llx %*s %*s %4095[^\n]", &lo, &hi, &off, path) != 4) continue;
        const auto s = reinterpret_cast<uintptr_t>(src);
        if (s < lo || s >= hi) continue;
        off += s - lo;
        if (path[0] != '/' || s + size > hi || (off & (g_host_page - 1))) break;
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) break;
        // The path could have been replaced since (app update): make sure it still is this image.
        u8 head[64];
        if (pread(fd, head, sizeof head, off_t(off)) == ssize_t(sizeof head) && memcmp(head, src, sizeof head) == 0 &&
            mmap(h(dst), size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, off_t(off)) != MAP_FAILED)
            mapped = size;
        close(fd);
        break;
    }
    fclose(maps);
    return mapped;
}

std::unordered_map<std::string, gaddr> g_stub_cache;

void missing_import(Ctx& c) {
    c.cpu.dump("missing import");
    fatal("guest called unimplemented import '%s'", c.name);
}

gaddr resolve_import(const char* name) {
    if (gaddr d = find_data(name)) return d;
    auto it = g_stub_cache.find(name);
    if (it != g_stub_cache.end()) return it->second;
    Handler fn = find_handler(name);
    if (!fn) {
        NB_LOGW("import '%s' has no implementation; calls will abort", name);
        fn = missing_import;
    }
    gaddr stub = make_stub(strdup(name), fn);
    g_stub_cache[name] = stub;
    return stub;
}

u32 arm_imm(u32 w) {  // ARM data-processing modified immediate
    u32 rot = ((w >> 8) & 15) * 2, imm = w & 0xff;
    return rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
}

// Every call into an exported function goes through the PLT ("ldr pc, [ip, #n]!"), an indirect
// branch that dynarmic's arm64 backend can only resolve through a C++ hash lookup. Once the GOT
// is relocated the targets are fixed, so rewrite each entry into a direct "b target" that the
// JIT can link block-to-block.
void patch_plt(const u8* img, size_t size, gaddr base) {
    auto* eh = reinterpret_cast<const Elf32_Ehdr*>(img);
    if (!eh->e_shoff || eh->e_shoff + size_t(eh->e_shnum) * sizeof(Elf32_Shdr) > size) return;
    auto* sh = reinterpret_cast<const Elf32_Shdr*>(img + eh->e_shoff);
    const char* names = reinterpret_cast<const char*>(img + sh[eh->e_shstrndx].sh_offset);
    for (int i = 0; i < eh->e_shnum; ++i) {
        if (strcmp(names + sh[i].sh_name, ".plt") != 0) continue;
        gaddr start = base + sh[i].sh_addr, end = start + sh[i].sh_size;
        u32 patched = 0, skipped = 0;
        for (gaddr a = start; a + 12 <= end; a += 4) {
            u32 w0 = rd<u32>(a), w1 = rd<u32>(a + 4), w2 = rd<u32>(a + 8);
            // add ip, pc, #i0 ; add ip, ip, #i1 ; ldr pc, [ip, #i2]!
            if ((w0 & 0xfffff000) != 0xe28fc000 || (w1 & 0xfffff000) != 0xe28cc000 || (w2 & 0xfffff000) != 0xe5bcf000)
                continue;
            gaddr got = a + 8 + arm_imm(w0) + arm_imm(w1) + (w2 & 0xfff);
            gaddr target = rd<u32>(got);
            s64 off = (s64(target) - s64(a + 8)) / 4;
            if ((target & 3) || off < -(1 << 23) || off >= (1 << 23)) {
                ++skipped;
                continue;
            }
            wr<u32>(a, 0xea000000u | (u32(off) & 0xffffff));
            ++patched;
            a += 8;
        }
        NB_LOGI("PLT: %u entries turned into direct branches (%u left indirect)", patched, skipped);
    }
}

void load_image(const u8* img, size_t size, gaddr base) {
    auto* eh = reinterpret_cast<const Elf32_Ehdr*>(img);
    if (size < sizeof(Elf32_Ehdr) || memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[EI_CLASS] != ELFCLASS32 ||
        eh->e_machine != EM_ARM)
        fatal("embedded guest image is not a 32-bit ARM ELF");
    auto* ph = reinterpret_cast<const Elf32_Phdr*>(img + eh->e_phoff);

    u32 max_va = 0;
    const Elf32_Phdr* dyn = nullptr;
    const Elf32_Phdr* relro = nullptr;
    for (int i = 0; i < eh->e_phnum; ++i) {
        if (ph[i].p_type == PT_LOAD) max_va = std::max(max_va, ph[i].p_vaddr + ph[i].p_memsz);
        if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X)) {
            L.code_lo = base + ph[i].p_vaddr;
            L.code_hi = base + ph[i].p_vaddr + ph[i].p_memsz;
        }
        if (ph[i].p_type == PT_NOTE && ph[i].p_offset + ph[i].p_filesz <= size) {
            u32 hsh = 2166136261u;
            for (u32 k = 0; k < ph[i].p_filesz; ++k) hsh = (hsh ^ img[ph[i].p_offset + k]) * 16777619u;
            L.image_id = hsh ^ u32(size);
        }
        if (ph[i].p_type == PT_DYNAMIC) dyn = &ph[i];
        if (ph[i].p_type == PT_GNU_RELRO) relro = &ph[i];
        if (ph[i].p_type == PT_ARM_EXIDX) {
            L.exidx = base + ph[i].p_vaddr;
            L.exidx_count = ph[i].p_memsz / 8;
        }
    }
    L.base = base;
    L.image_size = page_round_up(max_va);
    mem_protect(base, L.image_size, PROT_READ | PROT_WRITE);
    for (int i = 0; i < eh->e_phnum; ++i) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_offset + ph[i].p_filesz > size) fatal("truncated guest image");
        u32 done = ph[i].p_flags & PF_W ? 0 : map_from_own_file(base + ph[i].p_vaddr, img + ph[i].p_offset, ph[i].p_filesz);
        if (done) NB_LOGI("guest text: %u KB mapped from the library file", done >> 10);
        memcpy(h(base + ph[i].p_vaddr + done), img + ph[i].p_offset + done, ph[i].p_filesz - done);
    }
    if (!dyn) fatal("guest image has no PT_DYNAMIC");

    gaddr rel = 0, jmprel = 0, init_array = 0, init_fn = 0;
    u32 relsz = 0, pltrelsz = 0, init_array_sz = 0;
    for (gaddr d = base + dyn->p_vaddr;; d += 8) {
        s32 tag = rd<s32>(d);
        u32 val = rd<u32>(d + 4);
        if (tag == DT_NULL) break;
        switch (tag) {
        case DT_SYMTAB: L.symtab = base + val; break;
        case DT_STRTAB: L.strtab = base + val; break;
        case DT_HASH:
            L.hash = base + val;
            L.nsyms = rd<u32>(L.hash + 4);
            break;
        case DT_REL: rel = base + val; break;
        case DT_RELSZ: relsz = val; break;
        case DT_JMPREL: jmprel = base + val; break;
        case DT_PLTRELSZ: pltrelsz = val; break;
        case DT_INIT_ARRAY: init_array = base + val; break;
        case DT_INIT_ARRAYSZ: init_array_sz = val; break;
        case DT_INIT: init_fn = base + val; break;
        case DT_NEEDED: break;
        default: break;
        }
    }

    std::vector<gaddr> resolved(L.nsyms, ~0u);
    auto sym_addr = [&](u32 i) -> gaddr {
        if (resolved[i] != ~0u) return resolved[i];
        const Elf32_Sym* s = sym(i);
        const char* name = hs(L.strtab + s->st_name);
        gaddr a = s->st_shndx != SHN_UNDEF ? base + s->st_value : resolve_import(name);
        if (s->st_shndx != SHN_UNDEF && ELF32_ST_TYPE(s->st_info) == STT_FUNC) {
            if (gaddr replacement = bind_override(name)) a = replacement;
        }
        if (s->st_shndx != SHN_UNDEF && ELF32_ST_TYPE(s->st_info) == STT_GNU_IFUNC) {
            // The symbol's value is a resolver returning the real implementation (here: the
            // __atomic_* helpers behind libstdc++'s string refcounts). Binding the resolver itself
            // made every atomic op return a function pointer, so no string was ever freed.
            gaddr impl = gaddr(call_guest(a, {}));
            NB_LOGI("ifunc %s resolved to %#x", name, impl);
            a = impl;
        }
        return resolved[i] = a;
    };

    auto apply = [&](gaddr table, u32 bytes) {
        for (gaddr r = table; r < table + bytes; r += 8) {
            gaddr where = base + rd<u32>(r);
            u32 info = rd<u32>(r + 4);
            u32 type = ELF32_R_TYPE(info), si = ELF32_R_SYM(info);
            switch (type) {
            case R_ARM_RELATIVE: wr<u32>(where, rd<u32>(where) + base); break;
            case R_ARM_ABS32: wr<u32>(where, rd<u32>(where) + sym_addr(si)); break;
            case R_ARM_GLOB_DAT:
            case R_ARM_JUMP_SLOT: wr<u32>(where, sym_addr(si)); break;
            case 0: break;
            default: fatal("unsupported relocation type %u", type);
            }
        }
    };
    apply(rel, relsz);
    apply(jmprel, pltrelsz);
    patch_plt(img, size, base);
    // From here on neither the text segment nor the RELRO part of the data segment changes (a
    // native linker would mprotect them read-only), so the JIT can fold literals, vtable and GOT
    // loads, and link calls that go through them directly.
    L.const_lo[0] = L.code_lo;
    L.const_hi[0] = L.code_hi;
    if (relro) {
        L.const_lo[1] = base + relro->p_vaddr;
        L.const_hi[1] = L.const_lo[1] + relro->p_memsz;
    }
    NB_LOGI("guest library loaded at %#x (%u bytes, %u symbols, %zu stubs)", base, L.image_size, L.nsyms,
            g_stub_cache.size());

    if (init_fn) call_guest(init_fn, {});
    for (u32 i = 0; i < init_array_sz / 4; ++i) {
        gaddr f = rd<u32>(init_array + i * 4);
        if (f && f != ~0u) call_guest(f, {});
    }
    NB_LOGI("guest static constructors done (%u)", init_array_sz / 4);
}

}  // namespace

u32 guest_image_id() { return L.image_id; }
bool guest_is_code(gaddr pc) { return pc >= L.code_lo && pc < L.code_hi; }
bool guest_is_constant(gaddr a) {
    for (int i = 0; i < 2; ++i)
        if (a >= L.const_lo[i] && u64(a) + 8 <= L.const_hi[i]) return true;
    return false;
}

gaddr guest_sym(const char* name) {
    if (!L.hash) return 0;
    u32 hsh = 0;  // SysV ELF hash
    for (const char* p = name; *p; ++p) {
        hsh = (hsh << 4) + u8(*p);
        const u32 top = hsh & 0xf0000000;
        hsh = (hsh ^ (top >> 24)) & ~top;
    }
    const u32 nbucket = rd<u32>(L.hash);
    const gaddr bucket = L.hash + 8, chain = bucket + nbucket * 4;
    for (u32 i = rd<u32>(bucket + hsh % nbucket * 4); i; i = rd<u32>(chain + i * 4)) {
        const Elf32_Sym* s = sym(i);
        if (s->st_shndx != SHN_UNDEF && strcmp(hs(L.strtab + s->st_name), name) == 0) return L.base + s->st_value;
    }
    return 0;
}

void guest_exidx(gaddr* start, u32* count) {
    *start = L.exidx;
    *count = L.exidx_count;
}

std::string symbolize(gaddr pc) {
    char buf[512];
    if (pc < L.base || pc >= L.base + L.image_size || !L.symtab) {
        snprintf(buf, sizeof buf, "%#x", pc);
        return buf;
    }
    const auto& funcs = functions();
    auto it = std::upper_bound(funcs.begin(), funcs.end(), std::make_pair(pc, ~0u));
    if (it == funcs.begin()) {
        snprintf(buf, sizeof buf, "%#x (lib+%#x)", pc, pc - L.base);
        return buf;
    }
    --it;
    const char* mangled = hs(it->second);
    int st = 0;
    char* dem = abi::__cxa_demangle(mangled, nullptr, nullptr, &st);
    snprintf(buf, sizeof buf, "%#x (lib+%#x) %s+%#x", pc, pc - L.base, dem ? dem : mangled, pc - it->first);
    free(dem);
    return buf;
}

void runtime_init() {
    static std::once_flag once;
    std::call_once(once, [] {
        mem_init();
        cpu_init();
        register_libc();
        register_stdio();
        register_pthread();
        register_gles();
        register_android();
        register_jni();
        load_image(nb_guest_image, size_t(nb_guest_image_end - nb_guest_image), layout::kLibBase);
    });
}

}  // namespace nb
