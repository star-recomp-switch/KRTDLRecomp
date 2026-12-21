// KRTDLRecomp Generator - Header
// Uses std::string instead of std::filesystem to avoid mingw64 linking issues

#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <utility>
#include <unordered_map>
#include <chrono>
#include <sstream>
#include <fstream>

#include "krdtl/game/game_loader.h"
#include "krdtl/game/profile.h"

namespace krdtl::gen {

struct GeneratorOptions {
    std::string exefs_path;
    std::string romfs_path;
    std::string keys_path;
    std::string output_dir;
    std::string game_path;     // optional directory, NSP or XCI package
    std::string profile_path;  // optional game profile JSON
    std::string extract_dir;   // optional work directory for unpacked packages
    bool verbose = false;
};

struct ShaderInfo {
    std::vector<uint32_t> spirv;
    std::vector<uint32_t> reflection_data; // placeholder for reflection data
};

struct NsoModule {
    std::string name;
    std::string path;
    bool is_main = false;
    // Track all translated functions for registration
    std::vector<std::pair<uint64_t, std::string>> functions; // {guest_address, function_name}
    // Shader data
    std::unordered_map<uint64_t, std::vector<uint32_t>> shaders; // shader_id -> SPIR-V
    // Guest memory placement
    uint64_t load_base = 0;
    uint64_t image_size = 0;
    // Metadata for provenance
    size_t text_size = 0;
    size_t rodata_size = 0;
    size_t data_size = 0;
};

class Generator {
public:
    explicit Generator(const GeneratorOptions& options);
    ~Generator() = default;

    bool Run();

private:
    bool LoadProfile();
    bool ResolveGameSource();
    bool ParseKeys();
    bool ExtractNsoModules();
    bool AssignModuleLoadBases();
    bool LoadKflModules();
    bool CollectReferencedExports();
    bool ProcessModule(const NsoModule& module);
    bool TranslateShaders();
    bool TranslateNvnCommands();

    // Helper to recursively find .bfsha files
    static void FindBfshaFilesRecursive(const std::string& dir, std::vector<std::string>& out_files);
    bool WriteOutput();
    bool WriteShaders();
    bool WriteProvenance();
    bool WriteRegistrationHeader();
    bool WriteMainEntryPoint();

    std::string GetCurrentTimestamp();
    size_t GetTotalShaderCount() const;

    // Helper to split large C code into multiple files for faster compilation
    static size_t SplitAndWriteCCode(const std::string& c_code, const std::string& module_name,
                                      const std::string& output_dir, size_t max_lines_per_file = 5000);

    GeneratorOptions options_;
    game::GameProfile profile_;
    game::LoadedGame loaded_game_;
    std::vector<NsoModule> modules_;
    // Module-relative addresses of exported functions referenced by
    // relocations in other modules (must become callable function entries).
    std::unordered_map<std::string, std::vector<uint64_t>> referenced_exports_;
    bool keys_parsed_ = false;

    // Key storage
    std::string keys_content_;
    std::unordered_map<std::string, std::string> keys_;

    // Shader and pipeline cache data
    std::vector<uint32_t> pipeline_cache_data_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> shader_spirv_cache_;
};

} // namespace krdtl::gen