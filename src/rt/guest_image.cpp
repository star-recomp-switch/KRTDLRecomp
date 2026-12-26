// Guest memory mappings and NSO image loader for the KRTDL runtime.

#include "krdtl/runtime.h"
#include "krdtl/nso/nso.h"
#include "switchrecomp/runtime/nso.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace {

struct GuestMapping {
    uint64_t guest_base;
    uint64_t size;
    void* host;
    bool writable;
    bool owned;
};

struct ModuleImageRegion {
    uint64_t base;
    uint64_t size;
    uint32_t type;
    uint32_t perm;
};

std::mutex g_mapping_mutex;
std::vector<GuestMapping> g_mappings;
std::vector<ModuleImageRegion> g_module_regions;
std::vector<void*> g_owned_blocks;
std::string g_romfs_dir;

constexpr uint64_t kModuleAddressLimit = 1ULL << 39;

bool IsRegularFile(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool IsDirectory(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool AddMapping(uint64_t guest_base, void* host, uint64_t size,
                bool writable, bool owned) {
    if (!host || size == 0) return false;
    if (guest_base > UINT64_MAX - size) return false;
    std::lock_guard<std::mutex> lock(g_mapping_mutex);
    g_mappings.push_back(GuestMapping{guest_base, size, host, writable, owned});
    return true;
}

std::string ResolveNsoPath(const char* path) {
    if (!path || path[0] == '\0') return {};
    const std::string base(path);
    const std::string candidates[] = {
        base,
        base + "/main",
        base + "/ExeFS/main",
        base + "/exefs/main",
    };
    for (const std::string& candidate : candidates) {
        struct stat st {};
        if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            return candidate;
        }
    }
    return {};
}

} // namespace

namespace kr {

void* sr_rt_guest_to_host(SrCpuState* cpu, u64 addr, u64 size, int write) {
    (void)cpu;
    std::lock_guard<std::mutex> lock(g_mapping_mutex);
    for (auto it = g_mappings.rbegin(); it != g_mappings.rend(); ++it) {
        if (addr < it->guest_base) continue;
        const u64 offset = addr - it->guest_base;
        if (offset > it->size || size > it->size - offset) continue;
        if (write != 0 && !it->writable) return nullptr;
        return static_cast<uint8_t*>(it->host) + offset;
    }
    return nullptr;
}

// Query guest memory for svcQueryMemory. Returns false for addresses outside
// the 39-bit process address space (the caller reports InvalidAddress).
bool sr_rt_query_memory(u64 addr, u64* out_base, u64* out_size,
                        u32* out_type, u32* out_perm) {
    constexpr u64 kProcessAddressLimit = 0x8000000000ULL;
    if (!out_base || !out_size || !out_type || !out_perm) return false;
    if (addr > kProcessAddressLimit) return false;
    if (addr == kProcessAddressLimit) {
        // rtld's memory scan advances to the address-space limit and expects
        // one final zero-size unmapped region so that next <= current and it
        // can stop cleanly.
        *out_base = addr;
        *out_size = 0;
        *out_type = 0;
        *out_perm = 0;
        return true;
    }
    std::lock_guard<std::mutex> lock(g_mapping_mutex);

    // rtld scans memory for MOD0 module headers. Expose each mapped NSO as a
    // Static R-X region (type 3 CodeStatic, perm R|X = 5).
    for (const ModuleImageRegion& region : g_module_regions) {
        if (addr >= region.base && addr - region.base < region.size) {
            *out_base = region.base;
            *out_size = region.size;
            *out_type = region.type;
            *out_perm = region.perm;
            return true;
        }
    }

    // Non-module mappings (stack, TLS, heap).
    for (auto it = g_mappings.rbegin(); it != g_mappings.rend(); ++it) {
        if (addr < it->guest_base) continue;
        const u64 offset = addr - it->guest_base;
        if (offset >= it->size) continue;
        const u64 base = it->guest_base & ~0xFFFULL;
        const u64 end = (it->guest_base + it->size + 0xFFFULL) & ~0xFFFULL;
        *out_base = base;
        *out_size = end - base;
        *out_type = 2;  // Normal
        *out_perm = it->writable ? 3u : 1u;
        return true;
    }

    // Free (unmapped) gap up to the next known region.
    const u64 page = addr & ~0xFFFULL;
    u64 next = kProcessAddressLimit;
    for (const ModuleImageRegion& region : g_module_regions) {
        if (region.base > page && region.base < next) next = region.base;
    }
    for (const GuestMapping& mapping : g_mappings) {
        const u64 base = mapping.guest_base & ~0xFFFULL;
        if (base > page && base < next) next = base;
    }
    if (next <= page) return false;
    *out_base = page;
    *out_size = next - page;
    *out_type = 0;  // Unmapped
    *out_perm = 0;
    return true;
}

} // namespace kr

extern "C" {

KRTDL_API bool sr_guest_memory_map(uint64_t guest_base, void* host,
                                   uint64_t size, int writable) {
    if (guest_base > UINT64_MAX - size) return false;
    return AddMapping(guest_base, host, size, writable != 0, false);
}

KRTDL_API void sr_guest_memory_clear(void) {
    std::lock_guard<std::mutex> lock(g_mapping_mutex);
    for (GuestMapping& mapping : g_mappings) {
        if (mapping.owned) {
            std::free(mapping.host);
        }
    }
    for (void* block : g_owned_blocks) {
        std::free(block);
    }
    g_mappings.clear();
    g_module_regions.clear();
    g_owned_blocks.clear();
}

KRTDL_API void* sr_rt_guest_to_host(GuestContext* ctx, uint64_t addr,
                                    uint64_t size, int write) {
    return kr::sr_rt_guest_to_host(
        reinterpret_cast<kr::SrCpuState*>(ctx), addr, size, write);
}

KRTDL_API uint64_t sr_rt_load(GuestContext* ctx, uint64_t addr,
                              uint32_t size, int sign_extend) {
    if (size == 0 || size > 8) return 0;
    void* p = kr::sr_rt_guest_to_host(
        reinterpret_cast<kr::SrCpuState*>(ctx), addr, size, 0);
    if (!p) {
        std::fprintf(stderr,
                     "KRTDLRecomp: unmapped load at 0x%llx (size %u, pc=0x%llx, lr=0x%llx, sp=0x%llx)\n",
                     static_cast<unsigned long long>(addr), size,
                     static_cast<unsigned long long>(ctx ? ctx->pc : 0),
                     static_cast<unsigned long long>(ctx ? ctx->x[30] : 0),
                     static_cast<unsigned long long>(ctx ? ctx->sp : 0));
        return 0;
    }
    uint64_t value = 0;
    std::memcpy(&value, p, size);
    if (sign_extend && size < 8) {
        const uint32_t bits = size * 8;
        const uint64_t sign = 1ULL << (bits - 1);
        if (value & sign) {
            value |= ~((1ULL << bits) - 1);
        }
    }
    return value;
}

KRTDL_API void sr_rt_store(GuestContext* ctx, uint64_t addr,
                           uint64_t value, uint32_t size) {
    if (size == 0 || size > 8) return;
    void* p = kr::sr_rt_guest_to_host(
        reinterpret_cast<kr::SrCpuState*>(ctx), addr, size, 1);
    if (!p) {
        std::fprintf(stderr,
                     "KRTDLRecomp: unmapped store at 0x%llx (size %u, pc=0x%llx, lr=0x%llx, sp=0x%llx)\n",
                     static_cast<unsigned long long>(addr), size,
                     static_cast<unsigned long long>(ctx ? ctx->pc : 0),
                     static_cast<unsigned long long>(ctx ? ctx->x[30] : 0),
                     static_cast<unsigned long long>(ctx ? ctx->sp : 0));
        return;
    }
    std::memcpy(p, &value, size);
}

KRTDL_API float sr_rt_load_f32(GuestContext* ctx, uint64_t addr) {
    uint32_t bits = static_cast<uint32_t>(::sr_rt_load(ctx, addr, 4, 0));
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

KRTDL_API double sr_rt_load_f64(GuestContext* ctx, uint64_t addr) {
    uint64_t bits = ::sr_rt_load(ctx, addr, 8, 0);
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

KRTDL_API void sr_rt_store_f32(GuestContext* ctx, uint64_t addr,
                               float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    ::sr_rt_store(ctx, addr, bits, 4);
}

KRTDL_API void sr_rt_store_f64(GuestContext* ctx, uint64_t addr,
                               double value) {
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    ::sr_rt_store(ctx, addr, bits, 8);
}

KRTDL_API uint64_t sr_rt_ror(uint64_t value, uint32_t amount,
                             uint32_t width) {
    if (width == 0) width = 64;
    const uint32_t mask = width >= 64 ? 63u : 31u;
    uint32_t n = amount & mask;
    if (width >= 64) {
        return n == 0 ? value : (value >> n) | (value << (64 - n));
    }
    const uint64_t m = (1ULL << width) - 1ULL;
    value &= m;
    return n == 0 ? value : ((value >> n) | (value << (width - n))) & m;
}

KRTDL_API bool sr_rt_map_nso_file(const char* path, uint64_t load_base,
                                  uint64_t* entry_out) {
    if (!entry_out) return false;
    const std::string resolved = ResolveNsoPath(path);
    if (resolved.empty()) {
        std::fprintf(stderr, "KRTDLRecomp: NSO file not found: %s\n",
                     path ? path : "(null)");
        return false;
    }

    krdtl::nso::NsoParser parser;
    auto parsed = parser.parse_file(resolved.c_str());
    if (!parsed.has_value()) {
        std::fprintf(stderr, "KRTDLRecomp: failed to parse NSO %s: %s\n",
                     resolved.c_str(), parser.get_last_error().c_str());
        return false;
    }
    const krdtl::nso::NsoModule& nso = parsed.value();

    const krdtl::nso::Section* text =
        nso.get_section(krdtl::nso::SectionType::Text);
    if (!text || text->data.empty()) {
        std::fprintf(stderr, "KRTDLRecomp: NSO %s has no .text section\n",
                     resolved.c_str());
        return false;
    }

    // Build all mappings locally first so a failure does not leave a partial
    // module mapped in guest memory.
    std::vector<GuestMapping> pending;
    auto map_section = [&](const krdtl::nso::Section& section,
                           bool writable) -> bool {
        if (section.data.empty()) return true;
        if (section.virtual_offset > UINT64_MAX - load_base) return false;
        void* host = std::malloc(section.data.size());
        if (!host) return false;
        std::memcpy(host, section.data.data(), section.data.size());
        pending.push_back(GuestMapping{
            load_base + section.virtual_offset, section.data.size(), host,
            writable, true});
        return true;
    };

    if (!map_section(*text, false)) {
        for (const GuestMapping& mapping : pending) std::free(mapping.host);
        return false;
    }

    const krdtl::nso::Section* rodata =
        nso.get_section(krdtl::nso::SectionType::Rodata);
    if (rodata && !map_section(*rodata, false)) {
        for (const GuestMapping& mapping : pending) std::free(mapping.host);
        return false;
    }

    const krdtl::nso::Section* data =
        nso.get_section(krdtl::nso::SectionType::Data);
    if (data && !map_section(*data, true)) {
        for (const GuestMapping& mapping : pending) std::free(mapping.host);
        return false;
    }

    const uint64_t bss_size = nso.header.bss_size;
    if (bss_size > 0 && data) {
        const uint64_t bss_offset = data->virtual_offset + data->data.size();
        if (bss_offset < data->virtual_offset ||
            bss_offset > UINT64_MAX - load_base) {
            for (const GuestMapping& mapping : pending) std::free(mapping.host);
            return false;
        }
        void* host = std::calloc(1, static_cast<size_t>(bss_size));
        if (!host) {
            for (const GuestMapping& mapping : pending) std::free(mapping.host);
            return false;
        }
        pending.push_back(GuestMapping{
            load_base + bss_offset, bss_size, host, true, true});
    }

    if (text->virtual_offset > UINT64_MAX - load_base) {
        for (const GuestMapping& mapping : pending) std::free(mapping.host);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_mapping_mutex);
        for (const GuestMapping& mapping : pending) {
            g_mappings.push_back(mapping);
        }
    }

    *entry_out = load_base + text->virtual_offset;
    return true;
}

KRTDL_API const char* sr_rt_romfs_path(void) {
    return g_romfs_dir.c_str();
}

KRTDL_API bool sr_rt_map_nso_modules(const char* game_path,
                                     const SrNsoModuleSpec* modules,
                                     size_t count, uint64_t* main_entry_out) {
    if (!game_path || !modules || count == 0 || !main_entry_out) return false;

    std::string game_base(game_path);
    std::string module_dir = game_base;
    std::string main_file;
    if (IsRegularFile(game_base)) {
        main_file = game_base;
        const size_t slash = game_base.find_last_of("/\\");
        module_dir = slash == std::string::npos ? "." : game_base.substr(0, slash);
    } else if (!IsDirectory(game_base)) {
        std::fprintf(stderr, "KRTDLRecomp: game path not found: %s\n", game_path);
        return false;
    }

    {
        const char* romfs_env = std::getenv("KRTDL_ROMFS_PATH");
        if (romfs_env && romfs_env[0] != '\0') {
            g_romfs_dir = romfs_env;
        } else {
            std::string clean_dir = module_dir;
            while (!clean_dir.empty() &&
                   (clean_dir.back() == '/' || clean_dir.back() == '\\')) {
                clean_dir.pop_back();
            }
            const size_t slash = clean_dir.find_last_of("/\\");
            const std::string parent = slash == std::string::npos
                ? std::string(".")
                : clean_dir.substr(0, slash);
            const std::string candidates[] = {
                parent + "/RomFS",
                parent + "/romfs",
                clean_dir + "/RomFS",
                clean_dir + "/romfs",
            };
            for (const std::string& candidate : candidates) {
                if (IsDirectory(candidate)) {
                    g_romfs_dir = candidate;
                    break;
                }
            }
        }
    }

    auto resolve_module = [&](const char* name) -> std::string {
        if (!name || name[0] == '\0') return {};
        const std::string module_name(name);
        if (module_name == "main" && !main_file.empty()) {
            return main_file;
        }
        const std::string candidates[] = {
            module_dir + "/" + module_name,
            module_dir + "/ExeFS/" + module_name,
            module_dir + "/exefs/" + module_name,
        };
        for (const std::string& candidate : candidates) {
            if (IsRegularFile(candidate)) return candidate;
        }
        return {};
    };

    auto read_file = [](const std::string& path, std::vector<uint8_t>& out) -> bool {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        if (std::fseek(f, 0, SEEK_END) != 0) {
            std::fclose(f);
            return false;
        }
        const long size = std::ftell(f);
        if (size < 0 || std::fseek(f, 0, SEEK_SET) != 0) {
            std::fclose(f);
            return false;
        }
        out.resize(static_cast<size_t>(size));
        const size_t read = out.empty()
            ? 0
            : std::fread(out.data(), 1, out.size(), f);
        std::fclose(f);
        return read == out.size();
    };

    struct LoadedModule {
        std::string name;
        uint64_t base = 0;
        uint64_t image_size = 0;
        sr::runtime::NsoImage image_info;
        uint8_t* host = nullptr;
    };

    std::vector<LoadedModule> loaded;
    loaded.reserve(count);

    auto cleanup = [&]() {
        for (LoadedModule& module : loaded) {
            std::free(module.host);
        }
    };

    uint64_t main_entry = 0;
    bool found_main = false;
    for (size_t i = 0; i < count; ++i) {
        const SrNsoModuleSpec& spec = modules[i];
        if (!spec.name || spec.name[0] == '\0') {
            std::fprintf(stderr, "KRTDLRecomp: module %zu has no name\n", i);
            cleanup();
            return false;
        }
        const std::string path = resolve_module(spec.name);
        if (path.empty()) {
            std::fprintf(stderr, "KRTDLRecomp: NSO module not found: %s\n", spec.name);
            cleanup();
            return false;
        }

        std::vector<uint8_t> bytes;
        if (!read_file(path, bytes)) {
            std::fprintf(stderr, "KRTDLRecomp: failed to read NSO: %s\n", path.c_str());
            cleanup();
            return false;
        }
        auto parsed = sr::runtime::ParseNso(
            sr::common::span<const sr::common::u8>(bytes.data(), bytes.size()),
            spec.name);
        if (!parsed) {
            std::fprintf(stderr, "KRTDLRecomp: failed to parse NSO %s: %s\n",
                         path.c_str(), parsed.error().message.c_str());
            cleanup();
            return false;
        }

        LoadedModule module;
        module.name = spec.name;
        module.base = spec.load_base;
        module.image_info = std::move(parsed.value());
        const sr::runtime::NsoImage& info = module.image_info;

        uint64_t end = info.data_mem_off + info.data.size() + info.bss_size;
        end = std::max(end, info.text_mem_off + info.text.size());
        end = std::max(end, info.rodata_mem_off + info.rodata.size());
        if (end > UINT64_MAX - 0xFFF) {
            std::fprintf(stderr, "KRTDLRecomp: NSO image too large: %s\n", path.c_str());
            cleanup();
            return false;
        }
        module.image_size = (end + 0xFFF) & ~0xFFFULL;
        if (module.base >= kModuleAddressLimit ||
            module.image_size > kModuleAddressLimit - module.base) {
            std::fprintf(stderr, "KRTDLRecomp: module %s exceeds the 2^39 address limit\n",
                         spec.name);
            cleanup();
            return false;
        }
        if (module.image_size == 0) {
            std::fprintf(stderr, "KRTDLRecomp: NSO module is empty: %s\n", spec.name);
            cleanup();
            return false;
        }

        module.host = static_cast<uint8_t*>(std::calloc(1, module.image_size));
        if (!module.host) {
            cleanup();
            return false;
        }
        auto contains = [&](uint64_t offset, uint64_t size) {
            return offset <= module.image_size && size <= module.image_size - offset;
        };
        if (!contains(info.text_mem_off, info.text.size()) ||
            !contains(info.rodata_mem_off, info.rodata.size()) ||
            !contains(info.data_mem_off, info.data.size())) {
            std::fprintf(stderr, "KRTDLRecomp: NSO segment out of image bounds: %s\n",
                         spec.name);
            std::free(module.host);
            module.host = nullptr;
            cleanup();
            return false;
        }
        if (!info.text.empty()) {
            std::memcpy(module.host + info.text_mem_off, info.text.data(),
                        info.text.size());
        }
        if (!info.rodata.empty()) {
            std::memcpy(module.host + info.rodata_mem_off, info.rodata.data(),
                        info.rodata.size());
        }
        if (!info.data.empty()) {
            std::memcpy(module.host + info.data_mem_off, info.data.data(),
                        info.data.size());
        }

        if (spec.name[0] == 'm' && std::strcmp(spec.name, "main") == 0) {
            const uint64_t entry_off = info.dt_init != 0 ? info.dt_init
                                                         : info.text_mem_off;
            main_entry = spec.load_base + entry_off;
            found_main = true;
        }
        loaded.push_back(std::move(module));
    }

    if (!found_main) {
        std::fprintf(stderr, "KRTDLRecomp: module list has no main module\n");
        cleanup();
        return false;
    }

    // Global export table: symbol name -> absolute guest address.
    std::map<std::string, uint64_t> exports;
    for (const LoadedModule& module : loaded) {
        for (const sr::runtime::NsoSymbol& sym : module.image_info.symbols) {
            if (sym.shndx != 0 && !sym.name.empty()) {
                exports[sym.name] = module.base + sym.value;
            }
        }
    }

    size_t total_relocs = 0;
    size_t skipped_relocs = 0;
    for (LoadedModule& module : loaded) {
        const sr::runtime::NsoImage& info = module.image_info;
        for (const sr::runtime::NsoRelocation& reloc : info.relocations) {
            if (reloc.offset > module.image_size ||
                module.image_size - reloc.offset < 8) {
                std::fprintf(stderr, "KRTDLRecomp: relocation out of bounds in %s\n",
                             module.name.c_str());
                cleanup();
                return false;
            }
            uint64_t value = 0;
            bool apply = true;
            switch (reloc.type) {
                case sr::runtime::R_AARCH64_RELATIVE:
                    value = module.base + static_cast<uint64_t>(reloc.addend);
                    break;
                case sr::runtime::R_AARCH64_JUMP_SLOT:
                    // Guest rtld expects the raw PLT0-relative value in each
                    // JUMP_SLOT entry. It adds the module base itself and
                    // installs the lazy resolver in the module's PLTGOT.
                    apply = false;
                    break;
                case sr::runtime::R_AARCH64_ABS64:
                case sr::runtime::R_AARCH64_GLOB_DAT: {
                    const sr::runtime::NsoSymbol* sym = nullptr;
                    if (reloc.sym < info.symbols.size()) {
                        sym = &info.symbols[reloc.sym];
                    }
                    uint64_t sym_addr = 0;
                    bool resolved = false;
                    if (sym != nullptr) {
                        if (sym->shndx != 0) {
                            sym_addr = module.base + sym->value;
                            resolved = true;
                        } else {
                            auto it = exports.find(sym->name);
                            if (it != exports.end()) {
                                sym_addr = it->second;
                                resolved = true;
                            } else if (sym->name.rfind("__", 0) == 0) {
                                // Linker-provided boundary/alignment symbols.
                                sym_addr = module.base;
                                resolved = true;
                            } else {
                                // Optional/weak import not present in this title.
                                std::fprintf(stderr,
                                             "KRTDLRecomp: warning: unresolved symbol '%s' in %s\n",
                                             sym->name.c_str(), module.name.c_str());
                                sym_addr = 0;
                                resolved = true;
                            }
                        }
                    }
                    if (!resolved) {
                        std::fprintf(stderr,
                                     "KRTDLRecomp: unresolved symbol '%s' in %s\n",
                                     sym ? sym->name.c_str() : "(bad index)",
                                     module.name.c_str());
                        cleanup();
                        return false;
                    }
                    value = sym_addr + (reloc.type == sr::runtime::R_AARCH64_ABS64
                                            ? static_cast<uint64_t>(reloc.addend)
                                            : 0);
                    break;
                }
                default:
                    apply = false;
                    ++skipped_relocs;
                    break;
            }
            if (!apply) continue;
            std::memcpy(module.host + reloc.offset, &value, sizeof(value));
            ++total_relocs;
        }
        std::printf("KRTDLRecomp: module %s mapped at 0x%llx (%llu bytes, %zu relocations)\n",
                    module.name.c_str(),
                    static_cast<unsigned long long>(module.base),
                    static_cast<unsigned long long>(module.image_size),
                    info.relocations.size());
    }
    if (skipped_relocs != 0) {
        std::fprintf(stderr,
                     "KRTDLRecomp: warning: skipped %zu relocation(s) of unsupported type\n",
                     skipped_relocs);
    }
    (void)total_relocs;

    {
        std::lock_guard<std::mutex> lock(g_mapping_mutex);
        for (LoadedModule& module : loaded) {
            const sr::runtime::NsoImage& info = module.image_info;
            auto add = [&](uint64_t offset, uint64_t size, bool writable) {
                if (size == 0) return;
                g_mappings.push_back(GuestMapping{
                    module.base + offset, size, module.host + offset, writable, false});
            };
            add(info.text_mem_off, info.text.size(), false);
            add(info.rodata_mem_off, info.rodata.size(), false);
            add(info.data_mem_off, info.data.size() + info.bss_size, true);
            auto add_region = [&](uint64_t off, uint64_t size, uint32_t type, uint32_t perm) {
                if (size == 0) return;
                if (off + size < off) return;
                const uint64_t start = off & ~0xFFFULL;
                const uint64_t end = (off + size + 0xFFFULL) & ~0xFFFULL;
                if (end <= start || start >= module.image_size) return;
                const uint64_t clipped_end = end < module.image_size ? end : module.image_size;
                g_module_regions.push_back(ModuleImageRegion{
                    module.base + start, clipped_end - start, type, perm});
            };
            // Module text/rodata are CodeStatic (3); data/bss are CodeMutable (4).
            // rtld scans for module headers using type 3 + perm 5.
            add_region(info.text_mem_off, info.text.size(), 3u, 5u);
            add_region(info.rodata_mem_off, info.rodata.size(), 3u, 1u);
            add_region(info.data_mem_off, info.data.size() + info.bss_size, 4u, 3u);
            g_owned_blocks.push_back(module.host);
            module.host = nullptr;
        }
    }

    *main_entry_out = main_entry;
    return true;
}

} // extern "C"
