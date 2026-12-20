#include "krdtl/game/nso_entry.h"

#include <cstdio>
#include <cstring>

namespace krdtl::game {

namespace {

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace

bool DetectNsoEntryPoint(const std::vector<uint8_t>& header, uint64_t& entry_point,
                         std::string* error) {
    if (header.size() < 0x20) {
        if (error) *error = "NSO header is truncated";
        return false;
    }
    if (std::memcmp(header.data(), "NSO0", 4) != 0) {
        if (error) *error = "file is not an NSO0 module";
        return false;
    }

    // NSO0 header: each segment has {file offset, memory offset, size} at
    // 0x10 (text), 0x20 (rodata) and 0x30 (data).
    const uint32_t text_memory_offset = ReadLe32(header.data() + 0x14);
    const uint32_t text_size = ReadLe32(header.data() + 0x18);
    if (text_size == 0) {
        if (error) *error = "NSO module has an empty .text segment";
        return false;
    }

    entry_point = kNsoDefaultLoadBase + static_cast<uint64_t>(text_memory_offset);
    return true;
}

bool DetectNsoEntryPointFromFile(const std::string& path, uint64_t& entry_point,
                                 std::string* error) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    uint8_t header[0x100] = {};
    const size_t read = std::fread(header, 1, sizeof(header), file);
    std::fclose(file);
    if (read < 0x20) {
        if (error) *error = "NSO header is truncated in " + path;
        return false;
    }
    std::vector<uint8_t> bytes(header, header + read);
    return DetectNsoEntryPoint(bytes, entry_point, error);
}

} // namespace krdtl::game
