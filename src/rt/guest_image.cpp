// Guest memory mappings and NSO image loader for the KRTDL runtime.

#include "krdtl/runtime.h"
#include "krdtl/nso/nso.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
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

std::mutex g_mapping_mutex;
std::vector<GuestMapping> g_mappings;

bool AddMapping(uint64_t guest_base, void* host, uint64_t size,
                bool writable, bool owned) {
    if (!host || size == 0) return false;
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
    g_mappings.clear();
}

KRTDL_API void* sr_rt_guest_to_host(GuestContext* ctx, uint64_t addr,
                                    uint64_t size, int write) {
    return kr::sr_rt_guest_to_host(
        reinterpret_cast<kr::SrCpuState*>(ctx), addr, size, write);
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

} // extern "C"
