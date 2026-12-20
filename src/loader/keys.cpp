#include "krdtl/game/keys.h"

#include "loader_util.h"

#include <cctype>
#include <cstring>

namespace krdtl::game {

namespace {

std::string Trim(const std::string& value) {
    size_t begin = 0;
    while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
    size_t end = value.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return value.substr(begin, end - begin);
}

} // namespace

std::string KeySet::NormalizeName(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return out;
}

std::optional<std::vector<uint8_t>> KeySet::ParseHex(const std::string& hex) {
    if (hex.empty() || (hex.size() % 2) != 0) return std::nullopt;
    std::vector<uint8_t> out(hex.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int hi = nibble(hex[i * 2]);
        int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return out;
}

bool KeySet::LoadFromFile(const std::string& path, std::string* error) {
    std::vector<uint8_t> data;
    if (!detail::ReadWholeFile(path, data, 32u * 1024u * 1024u)) {
        if (error) *error = "cannot read key file: " + path;
        return false;
    }
    std::string text(data.begin(), data.end());
    return LoadFromText(text, error);
}

bool KeySet::LoadFromText(const std::string& text, std::string* error) {
    keys_.clear();
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find('\n', pos);
        std::string line = text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? text.size() + 1 : end + 1;

        line = Trim(line);
        if (line.empty() || line[0] == '#') continue;

        size_t equals = line.find('=');
        if (equals == std::string::npos) continue;

        std::string name = NormalizeName(Trim(line.substr(0, equals)));
        std::string value = Trim(line.substr(equals + 1));
        if (name.empty() || value.empty()) continue;

        auto parsed = ParseHex(value);
        if (!parsed || parsed->empty()) continue;
        keys_[name] = std::move(*parsed);
    }

    if (keys_.empty()) {
        if (error) *error = "key file has no valid hex entries";
        return false;
    }
    return true;
}

bool KeySet::Has(const std::string& name) const {
    return keys_.find(NormalizeName(name)) != keys_.end();
}

std::optional<std::vector<uint8_t>> KeySet::Get(const std::string& name) const {
    auto it = keys_.find(NormalizeName(name));
    if (it == keys_.end()) return std::nullopt;
    return it->second;
}

std::optional<std::string> KeySet::GetHex(const std::string& name) const {
    auto value = Get(name);
    if (!value) return std::nullopt;
    static const char* digits = "0123456789abcdef";
    std::string hex;
    hex.reserve(value->size() * 2);
    for (uint8_t byte : *value) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 0xF]);
    }
    return hex;
}

} // namespace krdtl::game
