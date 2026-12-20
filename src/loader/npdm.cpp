#include "krdtl/game/npdm.h"

#include <cstring>

namespace krdtl::game {

namespace {

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadLe64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | p[i];
    return value;
}

} // namespace

bool ParseNpdm(const std::vector<uint8_t>& data, NpdmInfo& out, std::string* error) {
    out = NpdmInfo();
    if (data.size() < 0x80 || std::memcmp(data.data(), "META", 4) != 0) {
        if (error) *error = "not an NPDM file (missing META magic)";
        return false;
    }

    const uint8_t flags0 = data[0x0C];
    out.is_64bit = (flags0 & 1) != 0;
    out.version = ReadLe32(data.data() + 0x18);
    out.main_thread_stack_size = ReadLe32(data.data() + 0x1C);
    std::memcpy(out.name.data(), data.data() + 0x20, 16);

    const uint32_t aci_offset = ReadLe32(data.data() + 0x70);
    const uint32_t aci_size = ReadLe32(data.data() + 0x74);
    const uint32_t acid_offset = ReadLe32(data.data() + 0x78);
    const uint32_t acid_size = ReadLe32(data.data() + 0x7C);

    if (aci_size < 0x18 || aci_offset > data.size() || aci_size > data.size() - aci_offset ||
        std::memcmp(data.data() + aci_offset, "ACI0", 4) != 0) {
        if (error) *error = "NPDM has an invalid ACI0 section";
        return false;
    }
    out.program_id = ReadLe64(data.data() + aci_offset + 0x10);

    if (acid_offset != 0 && acid_size >= 0x20 && acid_offset <= data.size() &&
        acid_size <= data.size() - acid_offset) {
        // ACID has a signature and public key before the "ACID" magic:
        // 0x200 bytes on Switch 1, 0x300 bytes on Switch 2.
        for (size_t magic_off : {size_t{0x200}, size_t{0x300}}) {
            if (magic_off + 0x20 <= acid_size &&
                std::memcmp(data.data() + acid_offset + magic_off, "ACID", 4) == 0) {
                const uint8_t* acid = data.data() + acid_offset + magic_off;
                out.program_id_min = ReadLe64(acid + 0x10);
                out.program_id_max = ReadLe64(acid + 0x18);
                break;
            }
        }
    }

    out.valid = true;
    return true;
}

} // namespace krdtl::game
