#include "krdtl/game/profile.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>

namespace krdtl::game {

namespace {

std::string ToLower(std::string value) {
    for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

bool ParseU64(const std::string& text, uint64_t& out) {
    std::string value = text;
    int base = 10;
    if (value.size() > 2 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) {
        base = 16;
        value = value.substr(2);
    }
    if (value.empty()) return false;
    try {
        size_t used = 0;
        unsigned long long parsed = std::stoull(value, &used, base);
        if (used != value.size()) return false;
        out = static_cast<uint64_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

bool IsSafeModuleName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\0') return false;
        if (static_cast<unsigned char>(c) < 0x20) return false;
    }
    return true;
}

} // namespace

bool GameProfile::IsValidTitleId(const std::string& title_id) {
    if (title_id.size() != 16) return false;
    for (char c : title_id) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

std::string GameProfile::NormalizeTitleId(const std::string& title_id) {
    return ToLower(title_id);
}

GameProfile GameProfile::DefaultKrtdl() {
    GameProfile profile;
    profile.title_id = "01006b601380e000";
    profile.title_name = "Kirby's Return to Dream Land Deluxe";
    profile.platform = GamePlatform::Switch1;
    profile.region = "ALL";
    profile.graphics = GraphicsBackend::MaxwellNvn;
    profile.entry_point = 0x15729FFED30ULL;
    profile.modules = {"main", "rtld", "sdk", "subsdk0"};
    return profile;
}

std::string GameProfile::PlatformName() const {
    return platform == GamePlatform::Switch2 ? "switch2" : "switch1";
}

std::string GameProfile::GraphicsName() const {
    switch (graphics) {
        case GraphicsBackend::MaxwellNvn: return "maxwell";
        case GraphicsBackend::AmpereNvn2: return "ampere";
        default: return "auto";
    }
}

bool GameProfile::Validate(std::string* error) const {
    if (!IsValidTitleId(title_id)) {
        if (error) *error = "title_id must be 16 hex characters";
        return false;
    }
    if (entry_point == 0) {
        if (error) *error = "\"entry_point\" must be set to a non-zero address";
        return false;
    }
    if (modules.empty()) {
        if (error) *error = "modules must list at least \"main\"";
        return false;
    }
    bool has_main = false;
    std::set<std::string> seen;
    for (const auto& module : modules) {
        if (!IsSafeModuleName(module)) {
            if (error) *error = "invalid module name: " + module;
            return false;
        }
        if (!seen.insert(module).second) {
            if (error) *error = "duplicate module name: " + module;
            return false;
        }
        if (module == "main") has_main = true;
    }
    if (!has_main) {
        if (error) *error = "modules must include \"main\"";
        return false;
    }
    return true;
}

bool GameProfile::FromJsonText(const std::string& json_text, GameProfile& out,
                               std::string* error) {
    nlohmann::json json;
    try {
        json = nlohmann::json::parse(json_text);
    } catch (const std::exception& e) {
        if (error) *error = std::string("invalid profile JSON: ") + e.what();
        return false;
    }
    if (!json.is_object()) {
        if (error) *error = "profile must be a JSON object";
        return false;
    }

    GameProfile profile;
    try {
        if (!json.contains("title_id") || !json["title_id"].is_string()) {
            if (error) *error = "profile is missing string field \"title_id\"";
            return false;
        }
        profile.title_id = NormalizeTitleId(json["title_id"].get<std::string>());

        if (json.contains("title_name")) {
            if (!json["title_name"].is_string()) {
                if (error) *error = "\"title_name\" must be a string";
                return false;
            }
            profile.title_name = json["title_name"].get<std::string>();
        }

        if (json.contains("platform")) {
            if (!json["platform"].is_string()) {
                if (error) *error = "\"platform\" must be a string";
                return false;
            }
            const std::string platform = ToLower(json["platform"].get<std::string>());
            if (platform == "switch1") profile.platform = GamePlatform::Switch1;
            else if (platform == "switch2") profile.platform = GamePlatform::Switch2;
            else {
                if (error) *error = "\"platform\" must be \"switch1\" or \"switch2\"";
                return false;
            }
        }

        if (json.contains("region")) {
            if (!json["region"].is_string()) {
                if (error) *error = "\"region\" must be a string";
                return false;
            }
            profile.region = json["region"].get<std::string>();
        }

        if (json.contains("graphics")) {
            if (!json["graphics"].is_string()) {
                if (error) *error = "\"graphics\" must be a string";
                return false;
            }
            const std::string graphics = ToLower(json["graphics"].get<std::string>());
            if (graphics == "auto") profile.graphics = GraphicsBackend::Auto;
            else if (graphics == "maxwell" || graphics == "nvn") profile.graphics = GraphicsBackend::MaxwellNvn;
            else if (graphics == "ampere" || graphics == "nvn2") profile.graphics = GraphicsBackend::AmpereNvn2;
            else {
                if (error) *error = "\"graphics\" must be \"auto\", \"maxwell\" or \"ampere\"";
                return false;
            }
        }

        if (json.contains("entry_point")) {
            if (json["entry_point"].is_string()) {
                if (!ParseU64(json["entry_point"].get<std::string>(), profile.entry_point)) {
                    if (error) *error = "\"entry_point\" is not a valid number";
                    return false;
                }
            } else if (json["entry_point"].is_number_unsigned()) {
                profile.entry_point = json["entry_point"].get<uint64_t>();
            } else {
                if (error) *error = "\"entry_point\" must be a hex string or unsigned number";
                return false;
            }
        }

        if (json.contains("modules")) {
            if (!json["modules"].is_array()) {
                if (error) *error = "\"modules\" must be an array of strings";
                return false;
            }
            profile.modules.clear();
            for (const auto& item : json["modules"]) {
                if (!item.is_string()) {
                    if (error) *error = "\"modules\" must contain only strings";
                    return false;
                }
                profile.modules.push_back(item.get<std::string>());
            }
        } else {
            profile.modules = {"main"};
        }

        if (json.contains("patches")) {
            if (!json["patches"].is_object()) {
                if (error) *error = "\"patches\" must be an object of strings";
                return false;
            }
            for (auto it = json["patches"].begin(); it != json["patches"].end(); ++it) {
                if (!it.value().is_string()) {
                    if (error) *error = "\"patches\" values must be strings";
                    return false;
                }
                profile.patches[it.key()] = it.value().get<std::string>();
            }
        }
    } catch (const std::exception& e) {
        if (error) *error = std::string("invalid profile: ") + e.what();
        return false;
    }

    if (!profile.Validate(error)) return false;
    out = std::move(profile);
    return true;
}

bool GameProfile::LoadFromFile(const std::string& path, GameProfile& out,
                               std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open profile: " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return FromJsonText(buffer.str(), out, error);
}

} // namespace krdtl::game
