// Key set loader for user-supplied prod.keys files.
// Keys are read from the user's own dump and never bundled with the project.

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace krdtl::game {

class KeySet {
public:
    // Parse a prod.keys file ("name = hex" lines). Key names are case-insensitive.
    bool LoadFromFile(const std::string& path, std::string* error = nullptr);
    bool LoadFromText(const std::string& text, std::string* error = nullptr);

    bool Has(const std::string& name) const;
    std::optional<std::vector<uint8_t>> Get(const std::string& name) const;
    std::optional<std::string> GetHex(const std::string& name) const;
    size_t Size() const { return keys_.size(); }

    static std::optional<std::vector<uint8_t>> ParseHex(const std::string& hex);
    static std::string NormalizeName(const std::string& name);

private:
    std::map<std::string, std::vector<uint8_t>> keys_;
};

} // namespace krdtl::game
