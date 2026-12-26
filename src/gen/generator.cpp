// KRTDLRecomp Generator - Core Generation Logic
// Implements the pipeline: ExeFS/RomFS -> NSO -> IR -> C -> native

#include "generator.h"
#include <fstream>
#include <iostream>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <dirent.h>
#include <sys/stat.h>
#include <sstream>
#include <vector>
#include <algorithm>

#include "switchrecomp/runtime/nso.h"
#include "krdtl/nso/nso.h"
#include "krdtl/game/nso_entry.h"
#include "krdtl/shader/shader.h"
#include "krdtl/nvn/command_translator.h"
#include "krdtl/nvn/resource_manager.h"
#include "krdtl/kfl/kfl_nso.h"
#include "switchrecomp/translator/translator.h"
#include "switchrecomp/codegen/codegen.h"
#include "switchrecomp/ir/ir.h"
#include <vulkan/vulkan.h>

namespace krdtl::gen {

namespace {

std::string EscapeToml(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) out += ' ';
                else out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

std::string ModuleFunctionName(const std::string& module_name, uint64_t guest_addr) {
    char addr_hex[32];
    std::snprintf(addr_hex, sizeof(addr_hex), "%llx",
                  static_cast<unsigned long long>(guest_addr));
    std::string name = "fn_";
    if (!module_name.empty()) {
        name += module_name;
        name.push_back('_');
    }
    name += addr_hex;
    return name;
}

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// Read only the NSO0 header to compute the memory image extent without
// decompressing the sections. Layout matches NsoParser and the SwitchRecomp
// NSO loader: section headers at 0x10, BSS size at 0x3C.
bool ReadNsoImageSize(const std::string& path, uint64_t& image_size,
                      std::string& error) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        error = "failed to open NSO: " + path;
        return false;
    }
    uint8_t header[0x100];
    const size_t got = std::fread(header, 1, sizeof(header), f);
    std::fclose(f);
    if (got != sizeof(header)) {
        error = "NSO header is too small: " + path;
        return false;
    }
    if (std::memcmp(header, "NSO0", 4) != 0) {
        error = "invalid NSO magic: " + path;
        return false;
    }
    if (ReadLe32(header + 4) != 0) {
        error = "unsupported NSO version: " + path;
        return false;
    }

    uint64_t end = 0;
    uint64_t data_end = 0;
    for (int i = 0; i < 3; ++i) {
        const uint8_t* info = header + 0x10 + i * 0x10;
        const uint64_t mem_offset = ReadLe32(info + 4);
        const uint64_t dec_size = ReadLe32(info + 8);
        if (dec_size > UINT64_MAX - mem_offset) {
            error = "NSO section extent overflow: " + path;
            return false;
        }
        const uint64_t seg_end = mem_offset + dec_size;
        end = std::max(end, seg_end);
        if (i == 2) data_end = seg_end;
    }
    const uint64_t bss_size = ReadLe32(header + 0x3C);
    if (bss_size > UINT64_MAX - data_end) {
        error = "NSO BSS extent overflow: " + path;
        return false;
    }
    end = std::max(end, data_end + bss_size);
    if (end == 0) {
        error = "NSO has an empty memory image: " + path;
        return false;
    }
    image_size = end;
    return true;
}

} // namespace

Generator::Generator(const GeneratorOptions& options)
    : options_(options) {}

// Split C code into multiple files to avoid huge single files
// Returns the number of files written
size_t Generator::SplitAndWriteCCode(const std::string& c_code, const std::string& module_name,
                                      const std::string& output_dir, size_t max_lines_per_file) {
    // Split the C code by lines
    std::vector<std::string> lines;
    std::string line;
    std::istringstream iss(c_code);
    while (std::getline(iss, line)) {
        lines.push_back(line + "\n");
    }

    if (lines.empty()) return 0;

    // Check if the code has a preamble (includes, structs, etc.) before first function
    // Find the first function definition
    size_t first_function_line = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].find("void ") == 0 || lines[i].find("static void ") == 0) {
            first_function_line = i;
            break;
        }
    }

    // If no functions found, write as single file
    if (first_function_line == 0 && lines.size() <= 100) {
        std::string file_path = module_name + ".c";
        std::ofstream out(output_dir + "/" + file_path);
        out << c_code;
        return 1;
    }

    // Extract preamble (everything before first function)
    std::string preamble;
    for (size_t i = 0; i < first_function_line; ++i) {
        preamble += lines[i];
    }

    // Collect function lines
    std::vector<std::pair<size_t, size_t>> function_ranges;  // {start, end}
    size_t i = first_function_line;
    while (i < lines.size()) {
        // Find end of function (next function or end of file)
        size_t j = i + 1;
        int brace_count = 0;
        bool in_function = false;
        while (j < lines.size()) {
            const std::string& line = lines[j];
            for (char c : line) {
                if (c == '{') brace_count++;
                else if (c == '}') brace_count--;
            }
            if (brace_count == 0 && in_function) break;
            if (brace_count > 0) in_function = true;
            ++j;
        }
        function_ranges.emplace_back(i, j);
        i = j;
    }

    // Write files with max_lines_per_file functions each
    size_t file_count = 0;
    size_t current_file = 0;
    std::ofstream out;

    auto open_new_file = [&](size_t file_idx) {
        if (out.is_open()) out.close();
        std::string file_name = std::to_string(current_file) + "_" + module_name + ".c";
        out.open(output_dir + "/" + std::to_string(current_file) + "_" + module_name + ".c");
        // Write common preamble
        out << "#include \"" << module_name << ".h\"\n\n";
        current_file++;
    };

    open_new_file(0);

    for (const auto& range : function_ranges) {
        // Check if adding this function would exceed max lines
        size_t func_lines = range.second - range.first;
        if (file_count + func_lines > max_lines_per_file && out.tellp() > 0) {
            out.close();
            open_new_file(current_file);
            file_count = 0;
        }

        for (size_t i = range.first; i < range.second; ++i) {
            out << lines[i];
        }
        file_count += func_lines;
    }

    if (out.is_open()) out.close();

    return current_file;
}

bool Generator::Run() {
    std::cout << "[Generator] Starting generation pipeline...\n";

    // Step 0: Load the game profile and resolve game files
    if (!LoadProfile()) {
        std::cerr << "[Generator] Failed to load game profile\n";
        return false;
    }
    if (!ResolveGameSource()) {
        std::cerr << "[Generator] Failed to resolve game files\n";
        return false;
    }

    // Step 1: Validate and parse prod.keys
    if (!ParseKeys()) {
        std::cerr << "[Generator] Failed to parse prod.keys\n";
        return false;
    }

    // Step 2: Extract and parse NSO modules using KFL module loader
    if (!ExtractNsoModules()) {
        std::cerr << "[Generator] Failed to extract NSO modules\n";
        return false;
    }

    // Step 3 (Milestone 8): Load KFL-specific modules from ExeFS
    if (!LoadKflModules()) {
        std::cerr << "[Generator] Failed to load KFL modules\n";
        return false;
    }

    if (!CollectReferencedExports()) {
        std::cerr << "[Generator] Failed to collect referenced exports\n";
        return false;
    }

    // Step 3: Process each NSO module
    for (const auto& module : modules_) {
        if (!ProcessModule(module)) {
            std::cerr << "[Generator] Failed to process module: " << module.name << "\n";
            return false;
        }
    }

    // Step 4: Translate shaders
    if (!TranslateShaders()) {
        std::cerr << "[Generator] Failed to translate shaders\n";
        return false;
    }

    // Step 5: Translate NVN command buffers (Milestone 6)
    if (!TranslateNvnCommands()) {
        std::cerr << "[Generator] Failed to translate NVN commands\n";
        return false;
    }

    // Step 6: Write registration header
    if (!WriteRegistrationHeader()) {
        std::cerr << "[Generator] Failed to write registration header\n";
        return false;
    }

    // Step 7: Write output
    if (!WriteOutput()) {
        std::cerr << "[Generator] Failed to write output\n";
        return false;
    }

    std::cout << "[Generator] Generation complete!\n";
    return true;
}

bool Generator::LoadProfile() {
    if (!options_.profile_path.empty()) {
        std::string error;
        if (!game::GameProfile::LoadFromFile(options_.profile_path, profile_, &error)) {
            std::cerr << "[Generator] Profile error: " << error << "\n";
            return false;
        }
        std::cout << "[Generator] Loaded profile: " << profile_.title_id << " (" << profile_.title_name
                  << ", " << profile_.PlatformName() << ", " << profile_.GraphicsName() << ")\n";
    } else {
        profile_ = game::GameProfile::DefaultKrtdl();
        std::cout << "[Generator] Using built-in KRTDL profile\n";
    }
    return true;
}

bool Generator::ResolveGameSource() {
    game::KeySet key_set;
    if (!options_.keys_path.empty()) {
        std::string error;
        if (!key_set.LoadFromFile(options_.keys_path, &error)) {
            std::cerr << "[Generator] Failed to load keys: " << error << "\n";
            return false;
        }
    }

    game::GameLoader loader(options_.keys_path.empty() ? nullptr : &key_set);
    game::LoadedGame loaded;
    std::string error;
    if (!options_.game_path.empty()) {
        std::string work_dir = options_.extract_dir.empty()
            ? (options_.output_dir + "/extracted") : options_.extract_dir;
        if (!loader.Load(options_.game_path, profile_, work_dir, loaded, &error)) {
            std::cerr << "[Generator] Game loader error: " << error << "\n";
            return false;
        }
        options_.exefs_path = loaded.exefs_dir;
        options_.romfs_path = loaded.romfs_dir;
    } else {
        if (!loader.LoadFromDirectories(options_.exefs_path, options_.romfs_path, profile_, loaded, &error)) {
            std::cerr << "[Generator] Game files error: " << error << "\n";
            return false;
        }
    }

    loaded_game_ = loaded;
    profile_ = loaded.profile;
    if (loaded.detected_title_id != 0) profile_.title_id = loaded.detected_title_id_hex;
    std::cout << "[Generator] Game: " << profile_.title_id << " (" << profile_.title_name << ")\n";
    std::cout << "[Generator] ExeFS: " << options_.exefs_path << "\n";
    std::cout << "[Generator] RomFS: " << (options_.romfs_path.empty() ? "(none)" : options_.romfs_path) << "\n";
    for (const auto& module : loaded.missing_modules) {
        std::cout << "[Generator] Note: module not present in ExeFS: " << module << "\n";
    }
    return true;
}

bool Generator::ParseKeys() {
    if (options_.keys_path.empty()) {
        std::cout << "[Generator] No keys path given; continuing without prod.keys\n";
        keys_parsed_ = true;
        return true;
    }
    std::cout << "[Generator] Parsing prod.keys from " << options_.keys_path << "\n";

    FILE* f = fopen(options_.keys_path.c_str(), "rb");
    if (!f) {
        std::cerr << "[Generator] Failed to open prod.keys\n";
        return false;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size < 0) {
        fclose(f);
        return false;
    }

    std::vector<uint8_t> buffer(static_cast<size_t>(size));
    size_t read = fread(buffer.data(), 1, buffer.size(), f);
    fclose(f);

    if (read != buffer.size()) {
        std::cerr << "[Generator] Failed to read prod.keys\n";
        return false;
    }

    // prod.keys is a text file with lines like:
    // key_name = hex_value
    // We'll parse it as a simple key-value store
    std::string content(buffer.begin(), buffer.end());

    // Store the raw content for provenance
    keys_content_ = content;

    // Parse key-value pairs
    size_t pos = 0;
    while (pos < content.size()) {
        // Skip whitespace
        while (pos < content.size() && isspace(content[pos])) pos++;

        if (pos >= content.size()) break;

        // Check for comment
        if (content[pos] == '#') {
            // Skip to end of line
            while (pos < content.size() && content[pos] != '\n') pos++;
            continue;
        }

        // Find key
        size_t key_start = pos;
        while (pos < content.size() && !isspace(content[pos]) && content[pos] != '=') pos++;
        if (pos >= content.size()) break;

        std::string key = content.substr(key_start, pos - key_start);

        // Skip whitespace
        while (pos < content.size() && isspace(content[pos])) pos++;
        if (pos >= content.size() || content[pos] != '=') continue;

        pos++; // skip '='

        // Skip whitespace
        while (pos < content.size() && isspace(content[pos])) pos++;
        if (pos >= content.size()) break;

        // Find value (until newline)
        size_t val_start = pos;
        while (pos < content.size() && content[pos] != '\n' && content[pos] != '\r') pos++;
        std::string value = content.substr(val_start, pos - val_start);

        // Trim trailing whitespace from value
        while (!value.empty() && isspace(value.back())) value.pop_back();

        // Store in map (key names are case-insensitive, as in prod.keys)
        if (!key.empty()) {
            for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            keys_[key] = value;
        }
    }

    std::cout << "[Generator] Parsed " << keys_.size() << " keys from prod.keys\n";

    // Verify required keys exist
    const std::vector<std::string> required_keys = {
        "master_key_00",
        "master_key_01",
        "master_key_02",
        "master_key_03",
        "master_key_04",
        "master_key_05",
        "master_key_06",
        "master_key_07",
        "master_key_08",
        "master_key_09",
        "master_key_0a",
        "master_key_0b",
        "master_key_0c",
        "master_key_0d",
        "master_key_0e",
        "master_key_0f",
        "titlekek_source",
        "header_key_source",
        "key_area_key_application_00"
    };

    for (const auto& req : required_keys) {
        if (keys_.find(req) == keys_.end()) {
            std::cerr << "[Generator] Warning: Required key not found: " << req << "\n";
        }
    }

    keys_parsed_ = true;
    return true;
}

bool Generator::ExtractNsoModules() {
    std::cout << "[Generator] Extracting NSO modules from ExeFS\n";

    // Use the module list from the game profile
    bool has_main = false;
    for (const auto& name : profile_.modules) {
        std::string full_path = options_.exefs_path + "/" + name;
        FILE* f = fopen(full_path.c_str(), "rb");
        if (f) {
            fclose(f);
            NsoModule module;
            module.name = name;
            module.path = full_path;
            module.is_main = (name == "main");
            if (module.is_main) has_main = true;
            modules_.push_back(std::move(module));
            std::cout << "[Generator] Found NSO module: " << name << "\n";
        }
    }

    if (modules_.empty() || !has_main) {
        std::cerr << "[Generator] No main NSO module found in ExeFS (check profile modules)\n";
        return false;
    }

    if (!AssignModuleLoadBases()) {
        return false;
    }

    if (profile_.entry_point == 0) {
        const NsoModule* main_module = nullptr;
        for (const auto& module : modules_) {
            if (module.is_main) {
                main_module = &module;
                break;
            }
        }
        std::string entry_error;
        uint64_t detected = 0;
        if (!main_module ||
            !game::DetectNsoEntryPointFromFile(main_module->path, detected, &entry_error)) {
            std::cerr << "[Generator] Failed to detect main entry point: "
                      << (main_module ? entry_error : std::string("main module not found"))
                      << " (set \"entry_point\" in the profile to override)\n";
            return false;
        }
        profile_.entry_point = detected;
        std::cout << "[Generator] Detected main entry point: 0x" << std::hex << detected
                  << std::dec << "\n";
    } else {
        std::cout << "[Generator] Using profile entry point: 0x" << std::hex << profile_.entry_point
                  << std::dec << "\n";
    }

    return true;
}

bool Generator::AssignModuleLoadBases() {
    if (modules_.empty()) return false;

    // Keep main at the standard base and place every other module above it,
    // in profile order, at the next 2 MiB-aligned address after the previous
    // module's memory image. This matches the SwitchRecomp module layout and
    // keeps every module's function addresses distinct.
    constexpr uint64_t kModuleAlignment = 0x200000ULL;  // 2 MiB
    constexpr uint64_t kModuleAddressLimit = 1ULL << 39;

    std::vector<size_t> order;
    for (size_t i = 0; i < modules_.size(); ++i) {
        if (modules_[i].is_main) {
            order.push_back(i);
            break;
        }
    }
    if (order.empty()) {
        std::cerr << "[Generator] Cannot assign load bases: main module missing\n";
        return false;
    }
    for (size_t i = 0; i < modules_.size(); ++i) {
        if (!modules_[i].is_main) order.push_back(i);
    }

    uint64_t next_base = game::kNsoDefaultLoadBase;
    for (size_t index : order) {
        NsoModule& module = modules_[index];
        uint64_t image_size = 0;
        std::string error;
        if (!ReadNsoImageSize(module.path, image_size, error)) {
            std::cerr << "[Generator] Failed to size module " << module.name
                      << ": " << error << "\n";
            return false;
        }
        const uint64_t aligned =
            (next_base + kModuleAlignment - 1) & ~(kModuleAlignment - 1);
        if (aligned < next_base || aligned >= kModuleAddressLimit ||
            image_size > kModuleAddressLimit - aligned) {
            std::cerr << "[Generator] Module layout exceeds 2^39: "
                      << module.name << "\n";
            return false;
        }
        module.load_base = aligned;
        module.image_size = image_size;
        std::cout << "[Generator] Module " << module.name << " load base: 0x"
                  << std::hex << aligned << std::dec
                  << " (image size " << image_size << " bytes)\n";
        next_base = aligned + image_size;
    }
    return true;
}

bool Generator::LoadKflModules() {
    std::cout << "[Generator] Loading KFL modules from ExeFS (Milestone 8)\n";

    // Check if ExeFS is a directory (our test setup) or a file
    // For now, skip KFL loading if the path is a directory (our test setup)
    // The KFL loader expects a single ExeFS file, not a directory
    std::string exefs_path = options_.exefs_path;
    FILE* f = fopen(exefs_path.c_str(), "rb");
    if (f) {
        fclose(f);
        // It's a file - try KFL loading
        krdtl::kfl::KflModuleLoader kfl_loader;
        if (!kfl_loader.load_exefs(options_.exefs_path)) {
            std::cerr << "[Generator] Failed to load KFL ExeFS: " << kfl_loader.get_last_error() << "\n";
            return false;
        }

        // Get all loaded modules
        auto kfl_modules = kfl_loader.get_modules();
        if (!kfl_modules.empty()) {
            std::cout << "[Generator] Loaded " << kfl_modules.size() << " KFL modules\n";
            // TODO: Add modules to modules_ list
        }
    } else {
        // It's a directory (our test setup) - KFL modules would be individual NSO files
        std::cout << "[Generator] ExeFS is a directory, skipping KFL ExeFS parser (modules already loaded via ExtractNsoModules)\n";
    }

    return true;
}

bool Generator::CollectReferencedExports() {
    struct ExportInfo {
        std::string module;
        uint64_t value = 0;
        bool is_func = false;
    };
    std::vector<sr::runtime::NsoImage> images(modules_.size());
    for (size_t i = 0; i < modules_.size(); ++i) {
        FILE* f = std::fopen(modules_[i].path.c_str(), "rb");
        if (!f) {
            std::cerr << "[Generator] Cannot open NSO for symbol scan: "
                      << modules_[i].path << "\n";
            return false;
        }
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> bytes(size > 0 ? static_cast<size_t>(size) : 0);
        if (!bytes.empty() && std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) {
            std::fclose(f);
            return false;
        }
        std::fclose(f);
        auto parsed = sr::runtime::ParseNso(
            sr::common::span<const uint8_t>(bytes.data(), bytes.size()), modules_[i].name);
        if (!parsed) {
            std::cerr << "[Generator] Symbol scan failed for " << modules_[i].name
                      << ": " << parsed.error().message << "\n";
            return false;
        }
        images[i] = std::move(parsed.value());
    }

    referenced_exports_.clear();
    std::unordered_map<std::string, ExportInfo> exports;
    for (size_t i = 0; i < images.size(); ++i) {
        const auto& img = images[i];
        for (const auto& sym : img.symbols) {
            if (sym.shndx == 0 || sym.name.empty()) continue;
            ExportInfo info;
            info.module = modules_[i].name;
            info.value = sym.value;
            info.is_func = (sym.info & 0xf) == 2 &&
                sym.value >= img.text_mem_off &&
                sym.value < img.text_mem_off + img.text.size();
            exports[sym.name] = info;
            if (info.is_func && (sym.value % 4) == 0) {
                referenced_exports_[modules_[i].name].push_back(sym.value);
            }
        }
    }
    for (size_t m = 0; m < images.size(); ++m) {
        const auto& img = images[m];
        auto is_text_target = [&](uint64_t value) {
            return value >= img.text_mem_off &&
                   value < img.text_mem_off + img.text.size() &&
                   (value % 4) == 0 && value != 0;
        };
        std::unordered_map<uint64_t, uint64_t> relative_values;
        for (const auto& reloc : img.relocations) {
            if (reloc.type == sr::runtime::R_AARCH64_RELATIVE) {
                const uint64_t value = static_cast<uint64_t>(reloc.addend);
                relative_values[reloc.offset] = value;
                // Data/rodata pointers to code are function pointers
                // (vtables, callback tables). Add them as callable entries.
                const bool in_data = reloc.offset >= img.data_mem_off &&
                    reloc.offset < img.data_mem_off + img.data.size();
                const bool in_rodata = reloc.offset >= img.rodata_mem_off &&
                    reloc.offset < img.rodata_mem_off + img.rodata.size();
                if ((in_data || in_rodata) && is_text_target(value)) {
                    referenced_exports_[modules_[m].name].push_back(value);
                }
                continue;
            }
            if (reloc.type != sr::runtime::R_AARCH64_ABS64 &&
                reloc.type != sr::runtime::R_AARCH64_GLOB_DAT &&
                reloc.type != sr::runtime::R_AARCH64_JUMP_SLOT) {
                continue;
            }
            if (reloc.sym >= img.symbols.size()) continue;
            const auto& sym = img.symbols[reloc.sym];
            if (sym.shndx != 0) {
                if ((sym.info & 0xf) == 2 && is_text_target(sym.value)) {
                    referenced_exports_[modules_[m].name].push_back(sym.value);
                }
                continue;
            }
            if (sym.name.empty()) continue;
            auto it = exports.find(sym.name);
            if (it == exports.end() || !it->second.is_func) continue;
            referenced_exports_[it->second.module].push_back(it->second.value);
        }
        // DT_INIT / DT_FINI are called directly by the loader / rtld, so
        // they must be function entries (main DT_INIT is crt0 at text+0x30).
        if (img.dt_init != 0 && is_text_target(img.dt_init)) {
            referenced_exports_[modules_[m].name].push_back(img.dt_init);
        }
        if (img.dt_fini != 0 && is_text_target(img.dt_fini)) {
            referenced_exports_[modules_[m].name].push_back(img.dt_fini);
        }
        // Functions listed in DT_INIT_ARRAY / DT_FINI_ARRAY are called via
        // function pointers, so they need callable generated entries too.
        const std::pair<uint64_t, uint64_t> arrays[2] = {
            {img.init_array_start, img.init_array_size},
            {img.fini_array_start, img.fini_array_size},
        };
        for (const auto& [start, size] : arrays) {
            if (start == 0 || size == 0) continue;
            for (uint64_t off = 0; off + 8 <= size; off += 8) {
                auto it = relative_values.find(start + off);
                if (it == relative_values.end()) continue;
                if (is_text_target(it->second)) {
                    referenced_exports_[modules_[m].name].push_back(it->second);
                }
            }
        }
    }
    size_t total = 0;
    for (auto& [name, values] : referenced_exports_) {
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
        total += values.size();
        std::cout << "[Generator] Referenced exports in " << name << ": "
                  << values.size() << "\n";
    }
    std::cout << "[Generator] Total referenced exported functions: " << total << "\n";
    return true;
}

bool Generator::ProcessModule(const NsoModule& module) {
    std::cout << "[Generator] Processing module: " << module.name << "\n";

    // Parse NSO file
    krdtl::nso::NsoParser parser;

    // Set NSO decryption key if available (for encrypted NSOs)
    // For games without titlekey crypto (like KRTDL), use key_area_key_application_00
    auto it = keys_.find("key_area_key_application_00");
    if (it != keys_.end() && it->second.size() >= 32) {
        // Parse hex string to bytes (first 16 bytes for AES-128)
        std::array<uint8_t, 16> nso_key{};
        for (size_t i = 0; i < 16; ++i) {
            std::string byte_str = it->second.substr(i * 2, 2);
            nso_key[i] = static_cast<uint8_t>(std::stoul(byte_str, nullptr, 16));
        }
        parser.set_decryption_key(nso_key);
        std::cout << "[Generator] Set NSO decryption key from key_area_key_application_00\n";
    } else {
        std::cout << "[Generator] No NSO decryption key available (key_area_key_application_00 not found)\n";
    }

    auto nso_result = parser.parse_file(module.path.c_str());
    if (!nso_result.has_value()) {
        std::cerr << "[Generator] Failed to parse NSO: " << parser.get_last_error() << "\n";
        return false;
    }

    const auto& nso = nso_result.value();
    const auto* text_section = nso.get_section(krdtl::nso::SectionType::Text);
    if (!text_section || text_section->data.empty()) {
        std::cerr << "[Generator] No .text section found in NSO module\n";
        return false;
    }

    std::cout << "[Generator] Found .text section: " << text_section->data.size() << " bytes\n";

    const uint8_t* text_data = text_section->data.data();
    const size_t text_size = text_section->data.size();
    const uint64_t module_base = module.load_base != 0
        ? module.load_base : krdtl::nso::DEFAULT_NSO_BASE_ADDRESS;
    const uint64_t text_base = module_base + text_section->virtual_offset;
    const size_t num_words = text_size / 4u;

    // Split .text into slices at offset 0 and at every branch target or call
    // target inside .text. A slice never contains a branch target other than
    // its first word, so local branch targets are always in-slice and
    // out-of-slice branches lower to tail calls.
    std::vector<uint32_t> function_starts;
    function_starts.push_back(0);
    auto sign_extend = [](uint64_t value, int bits) -> int64_t {
        const uint64_t sign = 1ULL << (bits - 1);
        return static_cast<int64_t>((value ^ sign) - sign);
    };
    auto add_branch_target = [&](int64_t target) {
        if (target > 0 && target < static_cast<int64_t>(text_size) &&
            (target % 4) == 0) {
            function_starts.push_back(static_cast<uint32_t>(target));
        }
    };
    for (size_t i = 0; i < num_words; ++i) {
        const uint32_t word = ReadLe32(text_data + i * 4u);
        const int64_t pc = static_cast<int64_t>(i) * 4;
        if ((word & 0xFC000000u) == 0x94000000u ||
            (word & 0xFC000000u) == 0x14000000u) {  // BL / B
            const int64_t imm26 = sign_extend(word & 0x03FFFFFFu, 26);
            add_branch_target(pc + imm26 * 4);
        } else if ((word & 0xFF000010u) == 0x54000000u) {  // B.cond
            const int64_t imm19 = sign_extend((word >> 5) & 0x7FFFFu, 19);
            add_branch_target(pc + imm19 * 4);
        } else if ((word & 0x7F000000u) == 0x34000000u ||
                   (word & 0x7F000000u) == 0x35000000u) {  // CBZ / CBNZ
            const int64_t imm19 = sign_extend((word >> 5) & 0x7FFFFu, 19);
            add_branch_target(pc + imm19 * 4);
        } else if ((word & 0x7F000000u) == 0x36000000u ||
                   (word & 0x7F000000u) == 0x37000000u) {  // TBZ / TBNZ
            const int64_t imm14 = sign_extend((word >> 5) & 0x3FFFu, 14);
            add_branch_target(pc + imm14 * 4);
        }
    }
    // GCC get_pc_thunk callsites build local function pointers as a 32-bit
    // PC-relative literal in the word after `bl thunk`, where the thunk is
    // `ldr wR, [x30]; sxtw xR, wR; add xR, xR, x30`. Add the computed address
    // of each such call as a slice start so indirect calls land on a function.
    std::vector<uint32_t> pc_thunk_starts;
    for (size_t i = 0; i + 2 < num_words; ++i) {
        const uint32_t ldr = ReadLe32(text_data + i * 4u);
        if ((ldr & 0xFFFFFC00u) != 0xB9400000u ||
            ((ldr >> 5) & 0x1Fu) != 30u) {
            continue;
        }
        const uint32_t rt = ldr & 0x1Fu;
        bool has_sxtw = false;
        bool has_add = false;
        for (size_t k = i + 1; k < num_words && k <= i + 3; ++k) {
            const uint32_t wk = ReadLe32(text_data + k * 4u);
            if ((wk & 0xFFFFFC00u) == 0x93407C00u &&
                (wk & 0x1Fu) == rt && ((wk >> 5) & 0x1Fu) == rt) {
                has_sxtw = true;
            }
            if ((wk & 0xFF3FFC00u) == 0x8B1E0000u &&
                (wk & 0x1Fu) == rt && ((wk >> 5) & 0x1Fu) == rt) {
                has_add = true;
            }
        }
        if (has_sxtw && has_add) {
            pc_thunk_starts.push_back(static_cast<uint32_t>(i * 4u));
        }
    }
    if (!pc_thunk_starts.empty()) {
        for (size_t i = 0; i + 1 < num_words; ++i) {
            const uint32_t word = ReadLe32(text_data + i * 4u);
            if ((word & 0xFC000000u) != 0x94000000u) continue;
            const int64_t pc = static_cast<int64_t>(i) * 4;
            const int64_t target = pc + sign_extend(word & 0x03FFFFFFu, 26) * 4;
            if (target < 0 || (target % 4) != 0) continue;
            bool is_thunk = false;
            for (const uint32_t thunk : pc_thunk_starts) {
                if (target == static_cast<int64_t>(thunk)) {
                    is_thunk = true;
                    break;
                }
            }
            if (!is_thunk) continue;
            const int64_t ret_pc = pc + 4;
            const uint32_t literal = ReadLe32(text_data + (i + 1) * 4u);
            add_branch_target(ret_pc + sign_extend(literal, 32));
        }
    }
    // Switch jump tables: GCC emits `adr xB, table_base; ldrb/ldrh wT,
    // [xTable, xIdx]; add xB, xB, wT, lsl #2; br xB` with byte or halfword
    // offsets relative to the base. These computed targets are not direct
    // branch targets, so find the table entries and add every target as a
    // split point too.
    auto ImageByteAt = [&](uint64_t image_off, uint8_t& out) -> bool {
        const krdtl::nso::SectionType types[] = {
            krdtl::nso::SectionType::Text,
            krdtl::nso::SectionType::Rodata,
            krdtl::nso::SectionType::Data,
        };
        for (auto type : types) {
            const auto* sec = nso.get_section(type);
            if (!sec) continue;
            if (image_off >= sec->virtual_offset &&
                image_off < sec->virtual_offset + sec->data.size()) {
                out = sec->data[static_cast<size_t>(image_off - sec->virtual_offset)];
                return true;
            }
        }
        return false;
    };
    auto IsCmpImm = [](uint32_t w, uint32_t& reg, uint32_t& imm) -> bool {
        // SUBS WZR/XZR, Wn/Xn, #imm12 (CMP Wn/Xn, #imm12) with shift=0.
        if (((w >> 24) & 0x1Fu) != 0x11u) return false;
        if (((w >> 29) & 0x3u) != 0x3u) return false;
        if (((w >> 22) & 0x1u) != 0u) return false;
        if ((w & 0x1Fu) != 31u) return false;
        reg = (w >> 5) & 0x1Fu;
        imm = (w >> 10) & 0xFFFu;
        return true;
    };
    auto DecodeLogicalImm = [](uint32_t n, uint32_t immr, uint32_t imms) -> uint64_t {
        uint32_t combined = (n << 6) | ((~imms) & 0x3Fu);
        int len = 31 - __builtin_clz(combined);
        if (len < 1) return 0;
        uint32_t esize = 1u << len;
        uint32_t levels = esize - 1u;
        uint32_t s = imms & levels;
        uint32_t r = immr & levels;
        uint64_t welem = (s + 1u == 64u) ? ~0ULL : ((1ULL << (s + 1u)) - 1u);
        uint64_t rot;
        if (esize == 64u) {
            rot = r == 0 ? welem : ((welem >> r) | (welem << (64u - r)));
        } else {
            uint64_t emask = (1ULL << esize) - 1u;
            rot = r == 0 ? welem : (((welem >> r) | (welem << (esize - r))) & emask);
        }
        uint64_t result = 0;
        for (uint32_t shift = 0; shift < 64u; shift += esize) {
            result |= rot << shift;
        }
        return result;
    };
    for (size_t i = 0; i < num_words; ++i) {
        const uint32_t adr = ReadLe32(text_data + i * 4u);
        if ((adr & 0x9F000000u) != 0x10000000u) continue;  // ADR
        const uint32_t adr_rd = adr & 0x1Fu;
        const uint64_t adr_imm_raw =
            ((static_cast<uint64_t>(adr >> 5) & 0x7FFFFu) << 2) |
            ((adr >> 29) & 0x3u);
        const int64_t adr_pc = static_cast<int64_t>(i) * 4;
        const int64_t table_base = adr_pc + sign_extend(adr_imm_raw, 21);
        if (table_base <= 0 || table_base >= static_cast<int64_t>(text_size) ||
            (table_base % 4) != 0) {
            continue;
        }
        size_t ldr_idx = 0;
        for (size_t k = i + 1; k < num_words && k <= i + 5; ++k) {
            const uint32_t wk = ReadLe32(text_data + k * 4u);
            const uint32_t size = (wk >> 30) & 0x3u;
            const uint32_t v = (wk >> 26) & 0x1u;
            const uint32_t opc = (wk >> 22) & 0x3u;
            if ((wk & 0x3F200C00u) == 0x38200800u && (size == 0 || size == 1) &&
                v == 0 && opc == 1) {  // LDRB/LDRH Wt, [Xn, Xm, LSL #size]
                ldr_idx = k;
                break;
            }
        }
        if (ldr_idx == 0) continue;
        const uint32_t ldr = ReadLe32(text_data + ldr_idx * 4u);
        const uint32_t table_reg = (ldr >> 5) & 0x1Fu;
        const uint32_t index_reg = (ldr >> 16) & 0x1Fu;
        const uint32_t byte_reg = ldr & 0x1Fu;
        const uint32_t entry_size = ((ldr >> 30) & 0x3u) == 1 ? 2u : 1u;
        size_t br_idx = 0;
        uint32_t add_rd = 0;
        for (size_t k = ldr_idx + 1; k < num_words && k <= ldr_idx + 3; ++k) {
            const uint32_t wk = ReadLe32(text_data + k * 4u);
            if ((wk & 0xFF200000u) != 0x8B000000u) continue;  // ADD Xd, Xn, Xm, LSL
            const uint32_t shift = (wk >> 22) & 0x3u;
            const uint32_t imm6 = (wk >> 10) & 0x3Fu;
            const uint32_t rm = (wk >> 16) & 0x1Fu;
            const uint32_t rn = (wk >> 5) & 0x1Fu;
            if (shift != 0 || imm6 != 2 || rm != byte_reg || rn != adr_rd) {
                continue;
            }
            add_rd = wk & 0x1Fu;
            for (size_t b = k + 1; b < num_words && b <= k + 8; ++b) {
                const uint32_t wb = ReadLe32(text_data + b * 4u);
                if ((wb & 0xFFFFFC1Fu) == 0xD61F0000u &&
                    ((wb >> 5) & 0x1Fu) == add_rd) {
                    br_idx = b;
                    break;
                }
            }
            break;
        }
        if (br_idx == 0) continue;

        // Find the rodata table address loaded into table_reg before LDRB.
        // Compilers may hoist the ADRP/ADD pair far above the branch (large
        // functions), so scan a wide window back to the nearest ADRP whose
        // computed address is inside a loaded section.
        uint64_t table_image_off = 0;
        bool resolved = false;
        for (size_t q = ldr_idx; q-- > 0 && ldr_idx - q <= 4096;) {
            const uint32_t wq = ReadLe32(text_data + q * 4u);
            if ((wq & 0x9F00001Fu) != (0x90000000u | table_reg)) continue;  // ADRP Xtable
            const uint64_t immlo = (wq >> 29) & 0x3u;
            const uint64_t immhi = (wq >> 5) & 0x7FFFFu;
            const int64_t imm = sign_extend((immhi << 2) | immlo, 21);
            const uint64_t q_pc = text_base + static_cast<uint64_t>(q) * 4u;
            const uint64_t page = q_pc & ~0xFFFULL;
            const uint64_t target_page = static_cast<uint64_t>(
                static_cast<int64_t>(page) + (imm << 12));
            const uint64_t page_off = target_page - module_base;
            uint64_t addend = 0;
            for (size_t a = q + 1; a < ldr_idx && a <= q + 6; ++a) {
                const uint32_t wa = ReadLe32(text_data + a * 4u);
                if ((wa & 0xFF800000u) == 0x91000000u &&  // ADD Xd, Xn, #imm12
                    ((wa >> 5) & 0x1Fu) == table_reg &&
                    (wa & 0x1Fu) == table_reg) {
                    addend = (wa >> 10) & 0xFFFu;
                    break;
                }
            }
            const uint64_t candidate = page_off + addend;
            uint8_t probe = 0;
            if (!ImageByteAt(candidate, probe)) continue;
            table_image_off = candidate;
            resolved = true;
            break;
        }
        if (!resolved) continue;

        uint32_t table_len = 0;
        uint32_t index_mask_len = 0;
        for (size_t q = i; q-- > 0 && i - q <= 16;) {
            const uint32_t wq = ReadLe32(text_data + q * 4u);
            if ((wq & 0x7F800000u) == 0x12000000u &&  // AND Xd/Wd, Xn, #imm (opc=00)
                (wq & 0x1Fu) == index_reg) {
                const uint32_t n = (wq >> 22) & 0x1u;
                const uint32_t immr = (wq >> 16) & 0x3Fu;
                const uint32_t imms = (wq >> 10) & 0x3Fu;
                uint64_t mask = DecodeLogicalImm(n, immr, imms);
                if ((wq >> 31) == 0) mask &= 0xFFFFFFFFULL;
                if (mask > 0 && mask <= 0xFFu) {
                    index_mask_len = static_cast<uint32_t>(mask) + 1u;
                }
                break;
            }
        }
        // The switch index may be copied or masked from the compared register,
        // for example `cmp w10, #imm; and w10, w27, #0xff; and x9, x27, #0xff;
        // ldrh [x28, x9, lsl #1]`. Build the equivalence class of index_reg
        // over simple copies/extracts and find a CMP on any member.
        std::vector<std::pair<uint32_t, uint32_t>> alias_edges;
        std::vector<std::pair<size_t, std::pair<uint32_t, uint32_t>>> cmp_candidates;
        for (size_t q = i; q-- > 0 && i - q <= 64;) {
            const uint32_t wq = ReadLe32(text_data + q * 4u);
            uint32_t creg = 0, cimm = 0;
            if (IsCmpImm(wq, creg, cimm)) {
                cmp_candidates.push_back({q, {creg, cimm}});
                continue;
            }
            uint32_t dst = 0, src = 0;
            bool is_copy = false;
            if ((wq & 0xFFE0FFE0u) == 0x2A0003E0u ||
                (wq & 0xFFE0FFE0u) == 0xAA0003E0u) {  // MOV Xd/Wd, Xm/Wm (ORR with XZR/WZR)
                dst = wq & 0x1Fu;
                src = (wq >> 16) & 0x1Fu;
                is_copy = true;
            } else if ((wq & 0x7F800000u) == 0x12000000u ||  // AND Xd/Wd, Xn, #imm (opc=00)
                       (wq & 0x7F800000u) == 0x53000000u ||  // UBFM/UBFX/LSR/LSL Xd/Wd, Xn, #imm
                       (wq & 0x7F800000u) == 0x13000000u) {  // SBFM/SBFX/ASR Xd/Wd, Xn, #imm
                dst = wq & 0x1Fu;
                src = (wq >> 5) & 0x1Fu;
                is_copy = true;
            }
            if (is_copy && dst != src) alias_edges.push_back({dst, src});
        }
        std::vector<uint32_t> group{index_reg};
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& e : alias_edges) {
                auto in_group = [&](uint32_t r) {
                    for (uint32_t g : group) if (g == r) return true;
                    return false;
                };
                if (in_group(e.first) && !in_group(e.second)) {
                    group.push_back(e.second);
                    changed = true;
                } else if (in_group(e.second) && !in_group(e.first)) {
                    group.push_back(e.first);
                    changed = true;
                }
            }
        }
        // A guard bounds the table. Two common forms:
        //   (a) `cmp idx, #N; b.ls dispatch` where the branch targets the
        //       dispatch block start (the block that contains the ADR);
        //   (b) `cmp idx, #N; b.hi default` placed directly before the
        //       dispatch block (falls through into the dispatch if idx <= N).
        // The guard can sit far before the ADR (the index is normalized
        // earlier), while unrelated CMPs on the same register can be much
        // closer, so scan back further. Find the true start of the block
        // containing the ADR by walking back to the previous terminator.
        uint32_t guard_table_len = 0;
        size_t block_start_idx = i;
        while (block_start_idx > 0 && i - block_start_idx < 16) {
            const uint32_t wp = ReadLe32(text_data + (block_start_idx - 1) * 4u);
            const bool terminator =
                (wp & 0xFC000000u) == 0x14000000u ||  // B
                (wp & 0xFF000010u) == 0x54000000u ||  // B.cond
                (wp & 0x7F000000u) == 0x34000000u ||  // CBZ
                (wp & 0x7F000000u) == 0x35000000u ||  // CBNZ
                (wp & 0x7F000000u) == 0x36000000u ||  // TBZ
                (wp & 0x7F000000u) == 0x37000000u ||  // TBNZ
                (wp & 0xFFFFFC1Fu) == 0xD61F0000u ||  // BR
                (wp & 0xFFFFFC1Fu) == 0xD65F0000u;    // RET
            if (terminator) break;
            --block_start_idx;
        }
        const int64_t block_start_pc = static_cast<int64_t>(block_start_idx) * 4;
        auto CondBranchTarget = [&](size_t idx, int64_t& target) -> bool {
            const uint32_t w = ReadLe32(text_data + idx * 4u);
            const int64_t pc = static_cast<int64_t>(idx) * 4;
            int64_t imm = 0;
            if ((w & 0xFF000010u) == 0x54000000u) {  // B.cond
                imm = sign_extend((w >> 5) & 0x7FFFFu, 19);
            } else if ((w & 0x7F000000u) == 0x34000000u ||
                       (w & 0x7F000000u) == 0x35000000u) {  // CBZ / CBNZ
                imm = sign_extend((w >> 5) & 0x7FFFFu, 19);
            } else if ((w & 0x7F000000u) == 0x36000000u ||
                       (w & 0x7F000000u) == 0x37000000u) {  // TBZ / TBNZ
                imm = sign_extend((w >> 5) & 0x3FFFu, 14);
            } else {
                return false;
            }
            target = pc + imm * 4;
            return true;
        };
        for (size_t q = i; q-- > 0 && i - q <= 1024 && guard_table_len == 0;) {
            const uint32_t wq = ReadLe32(text_data + q * 4u);
            uint32_t creg = 0, cimm = 0;
            if (!IsCmpImm(wq, creg, cimm)) continue;
            bool in_group = false;
            for (uint32_t g : group) {
                if (g == creg) { in_group = true; break; }
            }
            if (!in_group) continue;
            for (size_t b = q + 1; b <= q + 4 && b < num_words; ++b) {
                int64_t target = 0;
                if (!CondBranchTarget(b, target)) continue;
                const uint32_t wb = ReadLe32(text_data + b * 4u);
                const bool is_bcond = (wb & 0xFF000010u) == 0x54000000u;
                const uint32_t cond = wb & 0xFu;
                const bool in_range_guard = target == block_start_pc;
                const bool out_of_range_guard =
                    is_bcond && b + 1 == block_start_idx &&
                    (cond == 8u || cond == 12u) && target != block_start_pc;
                if (in_range_guard || out_of_range_guard) {
                    const uint32_t candidate_len = cimm + 1;
                    if (candidate_len <= 256) guard_table_len = candidate_len;
                    break;
                }
            }
        }
        if (index_mask_len != 0 && index_mask_len <= 8) {
            table_len = index_mask_len;
        } else if (guard_table_len != 0) {
            table_len = guard_table_len;
        } else {
            for (const auto& c : cmp_candidates) {
                for (uint32_t g : group) {
                    if (c.second.first == g) {
                        const uint32_t candidate_len = c.second.second + 1;
                        if (index_mask_len != 0 && candidate_len > index_mask_len) break;
                        table_len = candidate_len;
                        break;
                    }
                }
                if (table_len != 0) break;
            }
            if (table_len == 0 && index_mask_len != 0) table_len = index_mask_len;
        }
        if (table_len == 0 || table_len > 256) table_len = 32;
        for (uint32_t e = 0; e < table_len; ++e) {
            uint8_t lo = 0, hi = 0;
            const uint64_t entry_off = table_image_off + e * entry_size;
            if (!ImageByteAt(entry_off, lo)) break;
            if (entry_size == 2 && !ImageByteAt(entry_off + 1, hi)) break;
            const uint32_t entry = static_cast<uint32_t>(lo) |
                (entry_size == 2 ? static_cast<uint32_t>(hi) << 8 : 0u);
            add_branch_target(table_base + static_cast<int64_t>(entry) * 4);
        }
    }
    // PLT stubs: adrp x16; ldr x17,[x16,#imm]; add x16,x16,#imm; br x17.
    for (size_t i = 3; i < num_words; ++i) {
        const uint32_t br17 = ReadLe32(text_data + i * 4u);
        if ((br17 & 0xFFFFFC1Fu) != 0xD61F0000u ||
            ((br17 >> 5) & 0x1Fu) != 17u) {
            continue;
        }
        const uint32_t adrp16 = ReadLe32(text_data + (i - 3) * 4u);
        if ((adrp16 & 0x9F00001Fu) != 0x90000010u) continue;
        // PLT0 starts one word earlier with stp x16, x30, [sp, #-16]!.
        // The GOT resolver slot points at PLT0, so it must be a slice start.
        const uint32_t plt0_stp = ReadLe32(text_data + (i - 4) * 4u);
        if (plt0_stp == 0xA9BF7BF0u) {
            function_starts.push_back(static_cast<uint32_t>((i - 4) * 4u));
        } else {
            function_starts.push_back(static_cast<uint32_t>((i - 3) * 4u));
        }
    }
    // Local function pointers: GCC materializes addresses of local functions
    // (for example callbacks passed to an API) as `adrp xD, page; add xD, xD,
    // #lo12`. These targets are not branch targets, so add any text address
    // computed this way as a slice start.
    for (size_t i = 0; i < num_words; ++i) {
        const uint32_t adrp = ReadLe32(text_data + i * 4u);
        if ((adrp & 0x9F000000u) != 0x90000000u) continue;  // ADRP
        const uint32_t rd = adrp & 0x1Fu;
        const uint64_t immlo = (adrp >> 29) & 0x3u;
        const uint64_t immhi = (adrp >> 5) & 0x7FFFFu;
        const int64_t page_delta = sign_extend((immhi << 2) | immlo, 21) * 4096;
        const uint64_t pc = text_base + static_cast<uint64_t>(i) * 4u;
        const int64_t target_page =
            static_cast<int64_t>(pc & ~0xFFFULL) + page_delta;
        for (size_t k = i + 1; k < num_words && k <= i + 4; ++k) {
            const uint32_t wk = ReadLe32(text_data + k * 4u);
            if ((wk & 0xFF800000u) != 0x91000000u) continue;  // ADD (imm)
            if (((wk >> 5) & 0x1Fu) != rd) continue;  // source must be the ADRP register
            const uint64_t imm12 = (wk >> 10) & 0xFFFu;
            const uint64_t shift = (wk >> 22) & 0x1u;
            const int64_t addend =
                static_cast<int64_t>(imm12 << (shift ? 12 : 0));
            add_branch_target(target_page + addend -
                              static_cast<int64_t>(text_base));
            break;
        }
    }
    // Add exported functions referenced by relocations in other modules,
    // so indirect calls through GOT/function pointers land on a function.
    auto ref_it = referenced_exports_.find(module.name);
    if (ref_it != referenced_exports_.end()) {
        const uint64_t text_vaddr = text_section->virtual_offset;
        for (const uint64_t value : ref_it->second) {
            if (value < text_vaddr || value - text_vaddr >= text_size) continue;
            const uint64_t off = value - text_vaddr;
            if ((off % 4) != 0) continue;
            function_starts.push_back(static_cast<uint32_t>(off));
        }
    }
    std::sort(function_starts.begin(), function_starts.end());
    function_starts.erase(
        std::unique(function_starts.begin(), function_starts.end()),
        function_starts.end());

    std::string output_subdir = options_.output_dir + "/" + module.name;
    std::string mkdir_cmd = "mkdir \"" + output_subdir + "\" 2>nul";
    system(mkdir_cmd.c_str());

    NsoModule& mutable_module = const_cast<NsoModule&>(module);
    mutable_module.functions.clear();
    mutable_module.text_size = text_section->data.size();
    if (const auto* rodata_section =
            nso.get_section(krdtl::nso::SectionType::Rodata)) {
        mutable_module.rodata_size = rodata_section->data.size();
    }
    if (const auto* data_section =
            nso.get_section(krdtl::nso::SectionType::Data)) {
        mutable_module.data_size = data_section->data.size();
    }

    constexpr size_t kMaxChunkBytes = 4u * 1024u * 1024u;
    size_t chunk_index = 0;
    size_t chunk_bytes = 0;
    std::ofstream chunk_out;

    auto open_chunk = [&]() -> bool {
        if (chunk_out.is_open()) chunk_out.close();
        const std::string chunk_path = output_subdir + "/" +
            std::to_string(chunk_index) + "_" + module.name + ".c";
        chunk_out.open(chunk_path.c_str(), std::ios::binary | std::ios::trunc);
        if (!chunk_out) return false;
        chunk_out << "// Auto-generated C for module " << module.name
                  << " (chunk " << chunk_index << ")\n";
        chunk_out << "#include <stdint.h>\n";
        chunk_out << "#include <math.h>\n";
        chunk_out << "#include \"krdtl/runtime.h\"\n";
        chunk_out << "#include \"" << module.name << ".h\"\n\n";
        ++chunk_index;
        chunk_bytes = 0;
        return true;
    };

    if (!open_chunk()) {
        std::cerr << "[Generator] Failed to open C output for module: "
                  << module.name << "\n";
        return false;
    }

    size_t function_count = 0;
    for (size_t i = 0; i < function_starts.size(); ++i) {
        const uint32_t start = function_starts[i];
        const uint32_t end = (i + 1 < function_starts.size())
            ? function_starts[i + 1]
            : static_cast<uint32_t>(num_words * 4u);
        if (end <= start) continue;

        const uint64_t guest_addr = text_base + start;
        sr::translator::TranslateOptions translate_opts;
        translate_opts.base_address = guest_addr;
        translate_opts.strict_decode = false;
        translate_opts.fallthrough_address =
            (i + 1 < function_starts.size()) ? text_base + function_starts[i + 1] : 0;
        (void)end;

        auto ir_module = sr::translator::Translate(
            sr::common::span<const uint8_t>(text_data + start, end - start),
            translate_opts);
        if (!ir_module) {
            std::cerr << "[Generator] IR translation failed for module "
                      << module.name << " function 0x" << std::hex
                      << guest_addr << std::dec << "\n";
            return false;
        }

        sr::codegen::CodegenOptions codegen_opts;
        codegen_opts.module_name = module.name;
        codegen_opts.emit_comments = true;
        codegen_opts.emit_preamble = false;
        codegen_opts.prefix_module_name = true;

        auto c_code = sr::codegen::GenerateC(*ir_module.value(), codegen_opts);
        sr::translator::ReleaseModuleBuilder(ir_module.value().get());
        if (!c_code) {
            std::cerr << "[Generator] C code generation failed for module "
                      << module.name << " function 0x" << std::hex
                      << guest_addr << std::dec << "\n";
            return false;
        }

        std::string function_code = c_code.value();
        function_code.push_back('\n');
        if (chunk_bytes > 0 &&
            chunk_bytes + function_code.size() > kMaxChunkBytes) {
            if (!open_chunk()) {
                std::cerr << "[Generator] Failed to open next C chunk for module: "
                          << module.name << "\n";
                return false;
            }
        }
        chunk_out << function_code;
        chunk_bytes += function_code.size();

        const std::string fn_name = ModuleFunctionName(module.name, guest_addr);
        mutable_module.functions.emplace_back(guest_addr, fn_name);
        ++function_count;
    }
    if (chunk_out.is_open()) chunk_out.close();

    std::cout << "[Generator] Split .text into " << function_count
              << " functions across " << chunk_index << " C file(s) for module: "
              << module.name << "\n";

    // Write module header
    std::string header_path = output_subdir + "/" + module.name + ".h";
    std::ofstream header_out(header_path.c_str());
    if (!header_out) {
        std::cerr << "[Generator] Failed to open module header: "
                  << header_path << "\n";
        return false;
    }
    header_out << "// Module header for " << module.name << "\n";
    header_out << "// Auto-generated by KRTDLRecomp Generator\n\n";
    header_out << "#pragma once\n\n";
    header_out << "#include \"krdtl/runtime.h\"\n\n";
    header_out << "#ifdef __cplusplus\n";
    header_out << "extern \"C\" {\n";
    header_out << "#endif\n\n";
    for (const auto& [addr, name] : module.functions) {
        header_out << "void " << name << "(GuestContext* ctx);\n";
    }
    header_out << "\n#ifdef __cplusplus\n";
    header_out << "}\n";
    header_out << "#endif\n";
    header_out.close();

    std::cout << "[Generator] Generated C code for module: " << module.name << "\n";

    return true;
}

bool Generator::TranslateShaders() {
    if (options_.romfs_path.empty()) {
        std::cout << "[Generator] No RomFS path; skipping shader translation\n";
        return true;
    }
    std::cout << "[Generator] Translating shaders from RomFS\n";

    // Look for shader files in RomFS/shader/ recursively
    std::string shader_dir = options_.romfs_path + "/shader";

    // Recursively find .bfsha files
    std::vector<std::string> shader_files;
    FindBfshaFilesRecursive(shader_dir, shader_files);

    if (shader_files.empty()) {
        std::cout << "[Generator] No shader files found in " << shader_dir << "\n";
        return true;  // Not an error, just no shaders
    }

    std::cout << "[Generator] Found " << shader_files.size() << " shader file(s)\n";

    // Initialize shader translator
    krdtl::shader::ShaderTranslator translator;

    for (size_t i = 0; i < shader_files.size(); ++i) {
        const std::string& shader_path = shader_files[i];
        std::cout << "[Generator] Processing shader: " << shader_path << "\n";

        // Read shader file
        FILE* f = fopen(shader_path.c_str(), "rb");
        if (!f) {
            std::cerr << "[Generator] Failed to open shader: " << shader_path << "\n";
            continue;
        }

        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);

        if (size < 0) {
            fclose(f);
            continue;
        }

        std::vector<uint8_t> shader_data(static_cast<size_t>(size));
        size_t read = fread(shader_data.data(), 1, shader_data.size(), f);
        fclose(f);

        if (read != shader_data.size()) {
            std::cerr << "[Generator] Failed to read shader: " << shader_path << "\n";
            continue;
        }

        // Try to parse as NVN shader container
        auto parsed = translator.parse_shader_container(shader_data);
        if (!parsed) {
            // Try parsing as raw Maxwell bytecode (assume fragment shader as default)
            std::cout << "[Generator] NVN container parse failed, trying raw Maxwell bytecode\n";
            parsed = translator.parse_maxwell_bytecode(shader_data, krdtl::shader::NvnShaderStage::Fragment);
        }

        if (!parsed) {
            std::cerr << "[Generator] Failed to parse shader: " << shader_path << " - " << translator.get_last_error() << "\n";
            continue;
        }

        // Translate to SPIR-V
        krdtl::shader::ShaderTranslationOptions trans_opts;
        trans_opts.optimize = true;
        trans_opts.validate_spirv = true;
        trans_opts.target_stage = static_cast<krdtl::shader::NvnShaderStage>(parsed->header.shader_stage);

        auto spirv = translator.translate_to_spirv(*parsed, trans_opts);
        if (!spirv) {
            std::cerr << "[Generator] SPIR-V translation failed: " << translator.get_last_error() << "\n";
            continue;
        }

        // Store SPIR-V in cache
        uint64_t shader_id = static_cast<uint64_t>(i);
        shader_spirv_cache_[shader_id] = spirv->words;

        // Also store in first module (for now, all shaders go to first module)
        if (!modules_.empty()) {
            modules_[0].shaders[shader_id] = spirv->words;
        }

        std::cout << "[Generator] Translated shader " << i << " to SPIR-V (" << spirv->words.size() << " words)\n";
    }

    // Generate simple pipeline cache (placeholder)
    if (!shader_spirv_cache_.empty()) {
        pipeline_cache_data_ = {0x01, 0x00, 0x00, 0x00};  // Version 1
        pipeline_cache_data_.insert(pipeline_cache_data_.end(),
                                   static_cast<uint32_t>(shader_spirv_cache_.size()));
    }

    return true;
}

bool Generator::TranslateNvnCommands() {
    if (options_.romfs_path.empty()) {
        std::cout << "[Generator] No RomFS path; skipping NVN command translation\n";
        return true;
    }
    std::cout << "[Generator] Translating NVN command buffers from RomFS\n";

    // Look for NVN command buffer files in RomFS/nvn/
    std::string nvn_dir = options_.romfs_path + "/nvn";
    std::string find_cmd = "dir /b \"" + nvn_dir + "\" 2>nul";
    FILE* pipe = popen(find_cmd.c_str(), "r");
    if (!pipe) {
        std::cout << "[Generator] No NVN directory found at " << nvn_dir << "\n";
        return true;  // Not an error, just no NVN commands
    }

    char buffer[1024];
    std::vector<std::string> nvn_files;
    while (fgets(buffer, sizeof(buffer), pipe)) {
        std::string line(buffer);
        line.erase(line.find_last_not_of("\r\n") + 1);
        if (!line.empty()) {
            nvn_files.push_back(nvn_dir + "/" + line);
        }
    }
    pclose(pipe);

    if (nvn_files.empty()) {
        std::cout << "[Generator] No NVN command files found in " << nvn_dir << "\n";
        return true;
    }

    std::cout << "[Generator] Found " << nvn_files.size() << " NVN command file(s)\n";

    for (size_t i = 0; i < nvn_files.size(); ++i) {
        const std::string& nvn_path = nvn_files[i];
        std::cout << "[Generator] Processing NVN commands: " << nvn_path << "\n";

        // Read NVN command file
        FILE* f = fopen(nvn_path.c_str(), "rb");
        if (!f) {
            std::cerr << "[Generator] Failed to open NVN file: " << nvn_path << "\n";
            continue;
        }

        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);

        if (size < 0) {
            fclose(f);
            continue;
        }

        std::vector<uint8_t> nvn_data(static_cast<size_t>(size));
        size_t read = fread(nvn_data.data(), 1, nvn_data.size(), f);
        fclose(f);

        if (read != nvn_data.size()) {
            std::cerr << "[Generator] Failed to read NVN file: " << nvn_path << "\n";
            continue;
        }

        // Parse NVN command buffer using the command buffer parser
        krdtl::nvn::CommandBufferParser parser;
        auto parsed = parser.parse(nvn_data);
        if (!parsed) {
            std::cerr << "[Generator] Failed to parse NVN commands: " << parser.get_last_error() << "\n";
            continue;
        }

        // Generate NVN command replay C++ file using the translator
        std::string replay_path = options_.output_dir + "/nvn_replay_" + std::to_string(i) + ".cpp";
        std::ofstream out(replay_path.c_str());
        if (!out) {
            std::cerr << "[Generator] Failed to open NVN replay output: " << replay_path << "\n";
            continue;
        }

        out << "// Auto-generated NVN command replay\n";
        out << "// Generated by KRTDLRecomp Generator\n\n";
        out << "#include <vulkan/vulkan.h>\n";
        out << "#include <vector>\n";
        out << "#include \"krdtl/nvn/command_translator.h\"\n";
        out << "#include \"krdtl/nvn/resource_manager.h\"\n\n";
        out << "void replay_nvn_commands_" << i << "(VkCommandBuffer cmd_buffer, krdtl::nvn::ResourceManager& resource_manager) {\n";
        out << "    // NVN command buffer replay for " << nvn_path << "\n";
        out << "    // Size: " << nvn_data.size() << " bytes\n";
        out << "    // Parsed " << parsed->size() << " commands\n\n";

        // Use the command buffer translator to generate Vulkan commands
        out << "    krdtl::nvn::CommandBufferTranslator translator(resource_manager.get_device(), cmd_buffer, resource_manager);\n";
        out << "    if (!translator.begin_command_buffer()) {\n";
        out << "        return;\n";
        out << "    }\n\n";

        // Generate translation for each parsed command
        for (const auto& cmd : *parsed) {
            // Map opcode to translator method
            switch (cmd.opcode) {
                case krdtl::nvn::MaxwellCmdOpcode::SET_VIEWPORT: {
                    out << "    {\n";
                    out << "        const auto* vp = reinterpret_cast<const krdtl::nvn::CmdSetViewport*>(cmd.data.data());\n";
                    out << "        VkViewport viewport{};\n";
                    out << "        viewport.x = vp->x;\n";
                    out << "        viewport.y = vp->y;\n";
                    out << "        viewport.width = vp->width;\n";
                    out << "        viewport.height = vp->height;\n";
                    out << "        viewport.minDepth = vp->min_depth;\n";
                    out << "        viewport.maxDepth = vp->max_depth;\n";
                    out << "        vkCmdSetViewport(cmd_buffer, 0, 1, &viewport);\n";
                    out << "    }\n";
                    break;
                }
                case krdtl::nvn::MaxwellCmdOpcode::SET_SCISSOR: {
                    out << "    {\n";
                    out << "        const auto* sc = reinterpret_cast<const krdtl::nvn::CmdSetScissor*>(cmd.data.data());\n";
                    out << "        VkRect2D rect{};\n";
                    out << "        rect.offset.x = sc->x;\n";
                    out << "        rect.offset.y = sc->y;\n";
                    out << "        rect.extent.width = sc->width;\n";
                    out << "        rect.extent.height = sc->height;\n";
                    out << "        vkCmdSetScissor(cmd_buffer, 0, 1, &rect);\n";
                    out << "    }\n";
                    break;
                }
                case krdtl::nvn::MaxwellCmdOpcode::DRAW_ARRAYS: {
                    out << "    {\n";
                    out << "        const auto* draw = reinterpret_cast<const krdtl::nvn::CmdDrawArrays*>(cmd.data.data());\n";
                    out << "        vkCmdDraw(cmd_buffer, draw->vertex_count, draw->instance_count, draw->first_vertex, draw->first_instance);\n";
                    out << "    }\n";
                    break;
                }
                default:
                    out << "    // Unhandled opcode: " << static_cast<uint32_t>(cmd.opcode) << "\n";
                    break;
            }
        }

        out << "\n    translator.end_command_buffer();\n";
        out << "}\n\n";
        out.close();

        std::cout << "[Generator] Generated NVN replay: " << replay_path << " (" << parsed->size() << " commands parsed)\n";
    }

    return true;
}

bool Generator::WriteRegistrationHeader() {
    std::cout << "[Generator] Writing registration header\n";

    std::string header_path = options_.output_dir + "/registration.h";
    std::ofstream out(header_path.c_str());
    if (!out) {
        std::cerr << "[Generator] Failed to open registration header: " << header_path << "\n";
        return false;
    }

    out << "// Auto-generated function registration header\n";
    out << "// Generated by KRTDLRecomp Generator\n\n";
    out << "#pragma once\n\n";
    out << "#include \"krdtl/runtime.h\"\n\n";
    out << "#ifdef __cplusplus\n";
    out << "extern \"C\" {\n";
    out << "#endif\n\n";

    for (const auto& module : modules_) {
        for (const auto& [addr, name] : module.functions) {
            out << "void " << name << "(GuestContext* ctx);\n";
        }
    }
    out << "\n#ifdef __cplusplus\n";
    out << "}\n";
    out << "#endif\n\n";

    out << "static inline void RegisterAllFunctions(void) {\n";
    for (const auto& module : modules_) {
        for (const auto& [addr, name] : module.functions) {
            out << "    sr_rt_register_function(0x" << std::hex << addr
                << std::dec << "ULL, " << name << ");\n";
        }
    }
    out << "}\n";

    out.close();
    std::cout << "[Generator] Registration header: " << header_path << "\n";
    return true;
}

bool Generator::WriteOutput() {
    std::cout << "[Generator] Writing output to " << options_.output_dir << "\n";

    // 1. Create output directory structure
    std::string mkdir_cmd = "mkdir \"" + options_.output_dir + "\" 2>nul";
    system(mkdir_cmd.c_str());

    std::string modules_dir = options_.output_dir + "/modules";
    std::string shaders_dir = options_.output_dir + "/shaders";
    system(("mkdir \"" + modules_dir + "\" 2>nul").c_str());
    system(("mkdir \"" + shaders_dir + "\" 2>nul").c_str());

    // 2. Write per-function C files (already done in ProcessModule)
    // The C files are already written in ProcessModule()

    // 3. Write module header/source (already done in ProcessModule)

    // 4. Write shader SPIR-V and pipeline cache
    if (!WriteShaders()) {
        std::cerr << "[Generator] Failed to write shaders\n";
        return false;
    }

    // 5. Write provenance.toml
    if (!WriteProvenance()) {
        std::cerr << "[Generator] Failed to write provenance.toml\n";
        return false;
    }

    std::cout << "[Generator] Output written to " << options_.output_dir << "\n";

    // Write main entry point
    if (!WriteMainEntryPoint()) {
        return false;
    }

    return true;
}

bool Generator::WriteShaders() {
    std::cout << "[Generator] Writing shader SPIR-V and pipeline cache\n";

    std::string shaders_dir = options_.output_dir + "/shaders";
    std::string mkdir_cmd = "mkdir \"" + std::string(options_.output_dir) + "/shaders\" 2>nul";
    system(mkdir_cmd.c_str());

    // Write shader SPIR-V binaries
    for (const auto& module : modules_) {
        // Check if module has shaders
        if (!module.shaders.empty()) {
            for (const auto& [shader_id, spirv] : module.shaders) {
                std::string shader_path = options_.output_dir + "/shaders/" + module.name + "_shader_" + std::to_string(shader_id) + ".spv";
                std::ofstream out(shader_path.c_str(), std::ios::binary);
                if (!out) {
                    std::cerr << "[Generator] Failed to open shader output: " << shader_path << "\n";
                    return false;
                }
                out.write(reinterpret_cast<const char*>(spirv.data()), spirv.size() * sizeof(uint32_t));
                out.close();
                std::cout << "[Generator] Wrote shader: " << shader_path << " (" << spirv.size() * 4 << " bytes)\n";
            }
        }
    }

    // Write pipeline cache
    if (!pipeline_cache_data_.empty()) {
        std::string cache_path = options_.output_dir + "/pipeline_cache.bin";
        std::ofstream out(cache_path.c_str(), std::ios::binary);
        if (!out) {
            std::cerr << "[Generator] Failed to open pipeline cache output: " << cache_path << "\n";
            return false;
        }
        out.write(reinterpret_cast<const char*>(pipeline_cache_data_.data()), pipeline_cache_data_.size());
        out.close();
        std::cout << "[Generator] Wrote pipeline cache: " << cache_path << " (" << pipeline_cache_data_.size() << " bytes)\n";
    }

    std::cout << "[Generator] Shaders written to " << shaders_dir << "\n";
    return true;
}

// Generate a main entry point C file that registers all functions and provides main()
bool Generator::WriteMainEntryPoint() {
    std::cout << "[Generator] Writing main entry point\n";

    std::string main_path = options_.output_dir + "/main.c";
    std::ofstream out(main_path.c_str());
    if (!out) {
        std::cerr << "[Generator] Failed to open main.c\n";
        return false;
    }

    out << "// KRTDLRecomp Main Entry Point\n";
    out << "// Auto-generated by KRTDLRecomp Generator\n\n";
    out << "#include <stdint.h>\n";
    out << "#include <stdio.h>\n\n";
    out << "#include \"krdtl/runtime.h\"\n";
    out << "#include \"registration.h\"\n\n";
    uint64_t main_load_base = krdtl::nso::DEFAULT_NSO_BASE_ADDRESS;
    for (const auto& module : modules_) {
        if (module.is_main && module.load_base != 0) {
            main_load_base = module.load_base;
            break;
        }
    }
    char main_base_hex[32];
    std::snprintf(main_base_hex, sizeof(main_base_hex), "0x%llXULL",
                  static_cast<unsigned long long>(main_load_base));
    out << "#define KRTDL_MAIN_LOAD_BASE " << main_base_hex << "\n";
    uint64_t rtld_entry = 0;
    for (const auto& module : modules_) {
        if (module.name == "rtld" && module.load_base != 0) {
            rtld_entry = module.load_base;
            break;
        }
    }
    char rtld_hex[32];
    std::snprintf(rtld_hex, sizeof(rtld_hex), "0x%llXULL",
                  static_cast<unsigned long long>(rtld_entry));
    out << "#define KRTDL_RTLD_ENTRY " << rtld_hex << "\n";
    out << "#define KRTDL_GUEST_STACK_BASE 0x7F00000000ULL\n";
    out << "#define KRTDL_GUEST_STACK_SIZE (1024u * 1024u)\n\n";
    out << "static unsigned char g_guest_stack[KRTDL_GUEST_STACK_SIZE];\n\n";

    out << "static const SrNsoModuleSpec g_nso_modules[] = {\n";
    for (const auto& module : modules_) {
        char base_hex[32];
        std::snprintf(base_hex, sizeof(base_hex), "0x%llxULL",
                      static_cast<unsigned long long>(module.load_base));
        out << "    { \"" << module.name << "\", " << base_hex << " },\n";
    }
    out << "};\n";
    out << "#define KRTDL_NSO_MODULE_COUNT (sizeof(g_nso_modules) / sizeof(g_nso_modules[0]))\n\n";

    out << "int main(int argc, char** argv) {\n";
    out << "    const char* game_path = argc > 1 ? argv[1] : \"ExeFS\";\n";
    out << "    RegisterAllFunctions();\n\n";
    out << "    uint64_t entry = 0;\n";
    out << "    if (!sr_rt_map_nso_modules(game_path, g_nso_modules, KRTDL_NSO_MODULE_COUNT, &entry)) {\n";
    out << "        fprintf(stderr, \"KRTDLRecomp: failed to map NSO modules from '%s'\\n\", game_path);\n";
    out << "        fprintf(stderr, \"Usage: %s <ExeFS-dir-or-main-NSO>\\n\", argv[0]);\n";
    out << "        return 1;\n";
    out << "    }\n";
    out << "    if (!sr_guest_memory_map(KRTDL_GUEST_STACK_BASE, g_guest_stack, KRTDL_GUEST_STACK_SIZE, 1)) {\n";
    out << "        fprintf(stderr, \"KRTDLRecomp: failed to map guest stack\\n\");\n";
    out << "        sr_guest_memory_clear();\n";
    out << "        return 1;\n";
    out << "    }\n\n";
    out << "    GuestContext ctx;\n";
    out << "    sr_cpu_init(&ctx);\n";
    out << "    ctx.sp = KRTDL_GUEST_STACK_BASE + KRTDL_GUEST_STACK_SIZE;\n";
    out << "    ctx.pc = entry;\n\n";
    out << "    fprintf(stderr, \"KRTDLRecomp: mapped main at 0x%llx, entry 0x%llx\\n\",\n";
    out << "            (unsigned long long)KRTDL_MAIN_LOAD_BASE,\n";
    out << "            (unsigned long long)entry);\n";
    out << "    fflush(stderr);\n\n";
    out << "    // Start rtld with X0=0 and the main thread handle in X1. rtld maps\n";
    out << "    // modules, resolves symbols, and calls sdk nn::init::Start, which\n";
    out << "    // runs nninitStartup, module init arrays, and nnMain.\n";
    out << "    if (KRTDL_RTLD_ENTRY != 0) {\n";
    out << "        ctx.x[0] = 0;\n";
    out << "        ctx.x[1] = 1;\n";
    out << "        fprintf(stderr, \"KRTDLRecomp: starting rtld at 0x%llx\\n\",\n";
    out << "                (unsigned long long)KRTDL_RTLD_ENTRY);\n";
    out << "        fflush(stderr);\n";
    out << "        sr_cpu_execute(&ctx, 0, KRTDL_RTLD_ENTRY);\n";
    out << "        fprintf(stderr, \"KRTDLRecomp: rtld returned (pc 0x%llx)\\n\",\n";
    out << "                (unsigned long long)ctx.pc);\n";
    out << "        fflush(stderr);\n";
    out << "    }\n";
    out << "    // Fallback: call the real main entry (DT_INIT, not the MOD0 header).\n";
    out << "    ctx.sp = KRTDL_GUEST_STACK_BASE + KRTDL_GUEST_STACK_SIZE;\n";
    out << "    ctx.x[0] = 0;\n";
    out << "    ctx.x[1] = 1;\n";
    out << "    fprintf(stderr, \"KRTDLRecomp: calling main entry at 0x%llx\\n\",\n";
    out << "            (unsigned long long)entry);\n";
    out << "    fflush(stderr);\n";
    out << "    sr_cpu_execute(&ctx, 0, entry);\n";
    out << "    fprintf(stderr, \"KRTDLRecomp: main entry returned\\n\");\n";
    out << "    sr_guest_memory_clear();\n";
    out << "    return 0;\n";
    out << "}\n";

    out.close();
    std::cout << "[Generator] Wrote main entry point: " << options_.output_dir + "/main.c" << "\n";
    return true;
}

bool Generator::WriteProvenance() {
    std::cout << "[Generator] Writing provenance.toml\n";

    std::string provenance_path = options_.output_dir + "/provenance.toml";
    std::ofstream out(provenance_path.c_str());
    if (!out) {
        std::cerr << "[Generator] Failed to open provenance.toml\n";
        return false;
    }

    out << "# KRTDLRecomp Provenance Information\n";
    out << "# Generated on: " << GetCurrentTimestamp() << "\n\n";

    out << "[build]\n";
    out << "generator_version = \"0.1.0\"\n";
    out << "switchrecomp_version = \"0.1.0\"\n";
    out << "build_timestamp = \"" << GetCurrentTimestamp() << "\"\n\n";

    out << "[game]\n";
    out << "title_id = \"" << profile_.title_id << "\"\n";
    out << "title_name = \"" << EscapeToml(profile_.title_name) << "\"\n";
    out << "platform = \"" << profile_.PlatformName() << "\"\n";
    out << "graphics = \"" << profile_.GraphicsName() << "\"\n";
    out << "region = \"" << EscapeToml(profile_.region) << "\"\n";
    out << "entry_point = \"0x" << std::hex << profile_.entry_point << std::dec << "\"\n\n";

    out << "[source]\n";
    out << "exefs_path = \"" << EscapeToml(options_.exefs_path) << "\"\n";
    out << "romfs_path = \"" << EscapeToml(options_.romfs_path) << "\"\n";
    out << "keys_path = \"" << EscapeToml(options_.keys_path) << "\"\n\n";

    out << "[modules]\n";
    for (const auto& module : modules_) {
        out << "[[modules]]\n";
        out << "name = \"" << EscapeToml(module.name) << "\"\n";
        out << "path = \"" << EscapeToml(module.path) << "\"\n";
        out << "is_main = " << (module.is_main ? "true" : "false") << "\n";
        out << "load_base = \"0x" << std::hex << module.load_base << std::dec << "\"\n";
        out << "image_size = " << module.image_size << "\n";
        out << "text_size = " << module.text_size << "\n";
        out << "rodata_size = " << module.rodata_size << "\n";
        out << "data_size = " << module.data_size << "\n";
        out << "function_count = " << module.functions.size() << "\n";
        out << "\n";
    }

    out << "[shaders]\n";
    out << "count = " << GetTotalShaderCount() << "\n";
    out << "pipeline_cache_size = " << pipeline_cache_data_.size() << "\n\n";

    out << "[legal]\n";
    out << "disclaimer = \"This file is generated for educational/research purposes. No Nintendo copyrighted code is included.\"\n";
    out << "user_must_own_game = true\n";

    out.close();
    std::cout << "[Generator] Provenance written to " << provenance_path << "\n";
    return true;
}

std::string Generator::GetCurrentTimestamp() {
    auto now = std::chrono::system_clock::now();
    auto in_time_t = std::chrono::system_clock::to_time_t(now);
    std::stringstream ss;
    std::tm tm_buf;
    std::tm* tm = std::localtime(&in_time_t);
    if (tm) {
        tm_buf = *tm;
        tm = &tm_buf;
    }
    char buffer[64];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", tm);
    return std::string(buffer);
}

size_t Generator::GetTotalShaderCount() const {
    size_t count = 0;
    for (const auto& module : modules_) {
        count += module.shaders.size();
    }
    return count;
}

void Generator::FindBfshaFilesRecursive(const std::string& dir, std::vector<std::string>& out_files) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;

    struct dirent* entry;
    while ((entry = readdir(d)) != nullptr) {
        // Skip . and ..
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;

        std::string full_path = dir + "/" + entry->d_name;

        // Check if it's a directory
        struct stat st;
        if (stat(full_path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            // Recurse into subdirectory
            FindBfshaFilesRecursive(full_path, out_files);
        } else {
            // Check if it's a .bfsha file
            std::string filename = entry->d_name;
            if (filename.size() >= 6 && filename.substr(filename.size() - 6) == ".bfsha") {
                out_files.push_back(full_path);
            }
        }
    }
    closedir(d);
}

} // namespace krdtl::gen