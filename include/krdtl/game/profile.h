// Per-game profile: keeps the engine generic and describes each game in data.

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace krdtl::game {

enum class GamePlatform {
    Switch1,
    Switch2,
};

enum class GraphicsBackend {
    Auto,
    MaxwellNvn,
    AmpereNvn2,
};

struct GameProfile {
    std::string title_id; // 16 hex characters, stored lowercase
    std::string title_name;
    GamePlatform platform = GamePlatform::Switch1;
    std::string region = "ALL";
    GraphicsBackend graphics = GraphicsBackend::Auto;
    uint64_t entry_point = 0; // optional main entry point override; 0 = auto-detect
    std::vector<std::string> modules; // ExeFS modules to translate, must include "main"
    std::map<std::string, std::string> patches; // reserved per-game settings

    // Built-in profile for Kirby's Return to Dream Land Deluxe.
    static GameProfile DefaultKrtdl();

    static bool LoadFromFile(const std::string& path, GameProfile& out,
                             std::string* error = nullptr);
    static bool FromJsonText(const std::string& json_text, GameProfile& out,
                             std::string* error = nullptr);

    bool Validate(std::string* error = nullptr) const;

    std::string PlatformName() const;
    std::string GraphicsName() const;

    static bool IsValidTitleId(const std::string& title_id);
    static std::string NormalizeTitleId(const std::string& title_id);
};

} // namespace krdtl::game
