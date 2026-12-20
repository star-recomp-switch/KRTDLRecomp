// Minimal NPDM (ExeFS main.npdm) parser: application metadata and program id.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace krdtl::game {

struct NpdmInfo {
    bool valid = false;
    bool is_64bit = false;
    uint32_t version = 0;
    uint32_t main_thread_stack_size = 0;
    std::array<uint8_t, 16> name{};
    uint64_t program_id = 0;
    uint64_t program_id_min = 0; // from ACID, when present
    uint64_t program_id_max = 0;
};

bool ParseNpdm(const std::vector<uint8_t>& data, NpdmInfo& out,
               std::string* error = nullptr);

} // namespace krdtl::game
