// Entry point detection for Switch NSO modules.
// NSO files do not store an entry address; the loader starts at the .text
// segment. For the main module, the guest entry is the default NSO load base
// plus the .text memory offset from the NSO0 header.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace krdtl::game {

// Standard guest load address for the main application NSO.
constexpr uint64_t kNsoDefaultLoadBase = 0x7100000000ULL;

// Parse the NSO0 header (the first 0x20 bytes are used) and return the .text
// entry address. Returns false for non-NSO data or a missing .text segment.
bool DetectNsoEntryPoint(const std::vector<uint8_t>& header, uint64_t& entry_point,
                         std::string* error = nullptr);

// Read the NSO0 header from a file and detect its entry point.
bool DetectNsoEntryPointFromFile(const std::string& path, uint64_t& entry_point,
                                 std::string* error = nullptr);

} // namespace krdtl::game
