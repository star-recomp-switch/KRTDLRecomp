// Generic game-file loader: resolves ExeFS, RomFS and NPDM from a directory,
// NSP (PFS0) or XCI (HFS0) package using the user's own files and keys.

#pragma once

#include "krdtl/game/keys.h"
#include "krdtl/game/profile.h"

#include <cstdint>
#include <string>
#include <vector>

namespace krdtl::game {

enum class GameSourceKind {
    Directory,
    Nsp,
    Xci,
    Unknown,
};

struct LoadedGame {
    GameProfile profile;
    std::string source_path;
    std::string work_dir;
    std::string exefs_dir;
    std::string romfs_dir; // empty when no RomFS is available
    std::string npdm_path;
    uint64_t detected_title_id = 0;
    std::string detected_title_id_hex;
    std::vector<std::string> module_files;    // resolved paths in profile order
    std::vector<std::string> missing_modules; // listed in profile but not present
    bool from_package = false;
};

class GameLoader {
public:
    // keys may be null when loading a plaintext directory.
    explicit GameLoader(const KeySet* keys) : keys_(keys) {}

    static GameSourceKind DetectSourceKind(const std::string& path);

    // Load from a directory or an NSP/XCI package. work_dir is used to unpack
    // packages and may be empty for directories.
    bool Load(const std::string& source, const GameProfile& profile,
              const std::string& work_dir, LoadedGame& out,
              std::string* error = nullptr);

    // Use already extracted ExeFS and RomFS directories.
    bool LoadFromDirectories(const std::string& exefs_dir, const std::string& romfs_dir,
                             const GameProfile& profile, LoadedGame& out,
                             std::string* error = nullptr);

private:
    bool LoadDirectory(const std::string& source, const GameProfile& profile,
                       const std::string& work_dir, LoadedGame& out,
                       std::string* error);
    bool LoadPackage(const std::string& source, GameSourceKind kind,
                     const GameProfile& profile, const std::string& work_dir,
                     LoadedGame& out, std::string* error);
    bool FinishFromExefs(const std::string& source, const std::string& exefs_dir,
                         const std::string& romfs_dir, const GameProfile& profile,
                         bool from_package, const std::string& work_dir,
                         LoadedGame& out, std::string* error);

    const KeySet* keys_ = nullptr;
};

} // namespace krdtl::game
