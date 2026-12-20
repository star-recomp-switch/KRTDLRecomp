#include "krdtl/game/game_loader.h"

#include "crypto.h"
#include "krdtl/game/container.h"
#include "krdtl/game/nca.h"
#include "krdtl/game/npdm.h"
#include "loader_util.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>

namespace krdtl::game {

namespace {

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

std::string ToLower(std::string value) {
    for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

bool EndsWithIgnoreCase(const std::string& value, const std::string& suffix) {
    if (value.size() < suffix.size()) return false;
    return ToLower(value.substr(value.size() - suffix.size())) == ToLower(suffix);
}

std::string HexBytes(const uint8_t* data, size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0xF]);
    }
    return out;
}

std::string TitleIdHex(uint64_t title_id) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(title_id));
    return buffer;
}

bool ParseTitleId(const std::string& hex, uint64_t& out) {
    if (hex.size() != 16) return false;
    uint64_t value = 0;
    for (char c : hex) {
        int digit = -1;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        if (digit < 0) return false;
        value = (value << 4) | static_cast<uint64_t>(digit);
    }
    out = value;
    return true;
}

struct TicketInfo {
    std::array<uint8_t, 16> rights_id{};
    std::array<uint8_t, 16> encrypted_title_key{};
    uint8_t title_key_type = 0;
};

bool ParseTicket(const std::vector<uint8_t>& data, TicketInfo& out) {
    if (data.size() < 0x40) return false;
    const uint32_t sig_type = ReadLe32(data.data());
    size_t data_offset = 0;
    switch (sig_type) {
        case 0x010000:
        case 0x010003: data_offset = 0x240; break;
        case 0x010001:
        case 0x010004: data_offset = 0x140; break;
        case 0x010002:
        case 0x010005: data_offset = 0x80; break;
        case 0x010006: data_offset = 0x40; break;
        default: return false;
    }
    if (data.size() < data_offset + 0x2C0) return false;
    const uint8_t* ticket = data.data() + data_offset;
    out.title_key_type = ticket[0x141];
    std::memcpy(out.encrypted_title_key.data(), ticket + 0x40, 16);
    std::memcpy(out.rights_id.data(), ticket + 0x160, 16);
    return true;
}

} // namespace

GameSourceKind GameLoader::DetectSourceKind(const std::string& path) {
    if (detail::DirectoryExists(path)) return GameSourceKind::Directory;
    if (!detail::FileExists(path)) return GameSourceKind::Unknown;

    std::ifstream in(path, std::ios::binary);
    if (!in) return GameSourceKind::Unknown;
    char magic[4] = {};
    in.read(magic, 4);
    if (in.gcount() == 4 && std::memcmp(magic, "PFS0", 4) == 0) return GameSourceKind::Nsp;
    in.clear();
    in.seekg(0x100);
    in.read(magic, 4);
    if (in.gcount() == 4 && std::memcmp(magic, "HEAD", 4) == 0) return GameSourceKind::Xci;
    return GameSourceKind::Unknown;
}

bool GameLoader::FinishFromExefs(const std::string& source, const std::string& exefs_dir,
                                 const std::string& romfs_dir, const GameProfile& profile,
                                 bool from_package, const std::string& work_dir,
                                 LoadedGame& out, std::string* error) {
    if (!detail::DirectoryExists(exefs_dir)) {
        if (error) *error = "ExeFS directory not found: " + exefs_dir;
        return false;
    }

    LoadedGame loaded;
    loaded.profile = profile;
    loaded.source_path = source;
    loaded.work_dir = work_dir;
    loaded.exefs_dir = exefs_dir;
    loaded.from_package = from_package;

    for (const auto& module : profile.modules) {
        const std::string path = detail::JoinPath(exefs_dir, module);
        if (detail::FileExists(path)) {
            loaded.module_files.push_back(path);
        } else {
            loaded.missing_modules.push_back(module);
        }
    }
    bool has_main = false;
    for (const auto& path : loaded.module_files) {
        const size_t slash = path.find_last_of("/\\");
        const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
        if (name == "main") has_main = true;
    }
    if (!has_main) {
        if (error) *error = "main module not found in ExeFS directory " + exefs_dir;
        return false;
    }

    const std::string npdm_path = detail::JoinPath(exefs_dir, "main.npdm");
    if (detail::FileExists(npdm_path)) {
        loaded.npdm_path = npdm_path;
        std::vector<uint8_t> npdm_data;
        if (!detail::ReadWholeFile(npdm_path, npdm_data, 16u * 1024u * 1024u)) {
            if (error) *error = "cannot read " + npdm_path;
            return false;
        }
        NpdmInfo npdm;
        std::string npdm_error;
        if (!ParseNpdm(npdm_data, npdm, &npdm_error)) {
            if (error) *error = "invalid main.npdm: " + npdm_error;
            return false;
        }
        loaded.detected_title_id = npdm.program_id;
        loaded.detected_title_id_hex = TitleIdHex(npdm.program_id);
        if (!profile.title_id.empty() && loaded.detected_title_id_hex != profile.title_id) {
            if (error) {
                *error = "profile title_id " + profile.title_id +
                         " does not match game title_id " + loaded.detected_title_id_hex +
                         " from main.npdm";
            }
            return false;
        }
    }

    if (!romfs_dir.empty()) {
        if (!detail::DirectoryExists(romfs_dir)) {
            if (error) *error = "RomFS directory not found: " + romfs_dir;
            return false;
        }
        loaded.romfs_dir = romfs_dir;
    }

    out = std::move(loaded);
    return true;
}

bool GameLoader::LoadFromDirectories(const std::string& exefs_dir, const std::string& romfs_dir,
                                     const GameProfile& profile, LoadedGame& out,
                                     std::string* error) {
    if (!profile.Validate(error)) return false;
    if (!detail::DirectoryExists(exefs_dir)) {
        if (error) *error = "ExeFS directory not found: " + exefs_dir;
        return false;
    }
    if (!romfs_dir.empty() && !detail::DirectoryExists(romfs_dir)) {
        if (error) *error = "RomFS directory not found: " + romfs_dir;
        return false;
    }
    return FinishFromExefs(exefs_dir, exefs_dir, romfs_dir, profile, false, "", out, error);
}

bool GameLoader::LoadDirectory(const std::string& source, const GameProfile& profile,
                               const std::string& work_dir, LoadedGame& out,
                               std::string* error) {
    std::string exefs_dir;
    for (const char* name : {"ExeFS", "exefs"}) {
        const std::string candidate = detail::JoinPath(source, name);
        if (detail::DirectoryExists(candidate)) {
            exefs_dir = candidate;
            break;
        }
    }
    if (exefs_dir.empty() && detail::FileExists(detail::JoinPath(source, "main"))) {
        exefs_dir = source;
    }
    if (exefs_dir.empty()) {
        if (error) *error = "no ExeFS directory found in " + source + " (expected ExeFS/ or main)";
        return false;
    }

    std::string romfs_dir;
    for (const char* name : {"RomFS", "romfs"}) {
        const std::string candidate = detail::JoinPath(source, name);
        if (detail::DirectoryExists(candidate)) {
            romfs_dir = candidate;
            break;
        }
    }
    return FinishFromExefs(source, exefs_dir, romfs_dir, profile, false, work_dir, out, error);
}

bool GameLoader::LoadPackage(const std::string& source, GameSourceKind kind,
                             const GameProfile& profile, const std::string& work_dir,
                             LoadedGame& out, std::string* error) {
    PartitionFs container;
    if (kind == GameSourceKind::Nsp) {
        if (!container.Open(source, 0, 0, error)) return false;
    } else {
        XciImage xci;
        if (!xci.Open(source, error)) return false;
        auto secure = xci.OpenSecurePartition(error);
        if (!secure) return false;
        container = std::move(*secure);
    }

    std::map<std::array<uint8_t, 16>, TicketInfo> tickets;
    for (const auto& entry : container.Entries()) {
        if (!EndsWithIgnoreCase(entry.name, ".tik") || entry.size > 0x10000) continue;
        std::vector<uint8_t> data;
        if (!container.ReadFile(entry, 0, entry.size, data, nullptr)) continue;
        TicketInfo ticket;
        if (ParseTicket(data, ticket)) tickets[ticket.rights_id] = ticket;
    }

    struct ProgramCandidate {
        NcaFile nca;
        std::string name;
    };
    std::vector<ProgramCandidate> programs;
    std::string last_nca_error;
    int skipped_ncas = 0;

    for (const auto& entry : container.Entries()) {
        if (!EndsWithIgnoreCase(entry.name, ".nca") || entry.size < 0xC00) continue;
        NcaFile nca;
        std::string nca_error;
        if (!nca.Open(source, container.DataOffset() + entry.offset, entry.size,
                      keys_, &nca_error)) {
            ++skipped_ncas;
            last_nca_error = nca_error;
            continue;
        }
        if (nca.Header().content_type == static_cast<uint8_t>(NcaContentType::Program)) {
            programs.push_back({std::move(nca), entry.name});
        }
    }

    if (programs.empty()) {
        if (skipped_ncas > 0) {
            if (error) {
                *error = "no readable Program NCA in package (last error: " + last_nca_error + ")";
            }
        } else if (error) {
            *error = "package contains no Program NCA";
        }
        return false;
    }

    uint64_t wanted_title_id = 0;
    const bool has_wanted = ParseTitleId(profile.title_id, wanted_title_id);
    ProgramCandidate* selected = nullptr;
    if (has_wanted) {
        for (auto& candidate : programs) {
            if (candidate.nca.Header().program_id != wanted_title_id) continue;
            if (!selected || candidate.nca.Header().content_size > selected->nca.Header().content_size) {
                selected = &candidate;
            }
        }
        if (!selected) {
            std::string found;
            for (const auto& candidate : programs) {
                if (!found.empty()) found += ", ";
                found += TitleIdHex(candidate.nca.Header().program_id);
            }
            if (error) {
                *error = "profile title_id " + profile.title_id +
                         " not found in package (found: " + found + ")";
            }
            return false;
        }
    } else {
        for (auto& candidate : programs) {
            if (!selected || candidate.nca.Header().content_size > selected->nca.Header().content_size) {
                selected = &candidate;
            }
        }
    }

    NcaFile& nca = selected->nca;
    const NcaHeader& header = nca.Header();
    if (nca.UsesRightsId() && nca.HasEncryptedSections()) {
        auto ticket_it = tickets.find(header.rights_id);
        if (ticket_it == tickets.end()) {
            if (error) {
                *error = "NCA " + selected->name + " needs ticket " +
                         HexBytes(header.rights_id.data(), header.rights_id.size()) +
                         ", which is not in the package";
            }
            return false;
        }
        if (ticket_it->second.title_key_type != 0) {
            if (error) {
                *error = "ticket " + HexBytes(header.rights_id.data(), header.rights_id.size()) +
                         " is personalized; only common tickets are supported";
            }
            return false;
        }
        if (!keys_) {
            if (error) *error = "keys are required to decrypt the ticket title key";
            return false;
        }
        char key_name[32];
        std::snprintf(key_name, sizeof(key_name), "titlekek_%02x", NcaKeyGenerationIndex(header));
        auto kek = keys_->Get(key_name);
        if (!kek || kek->size() != 16) {
            if (error) *error = std::string("missing key ") + key_name + " in key set";
            return false;
        }
        std::vector<uint8_t> title_key(16);
        if (!detail::Aes128EcbCrypt(kek->data(), ticket_it->second.encrypted_title_key.data(),
                                    title_key.data(), 16, false)) {
            if (error) *error = "failed to decrypt ticket title key";
            return false;
        }
        nca.SetContentKey(title_key);
    }

    if (work_dir.empty()) {
        if (error) *error = "a work directory is required to unpack a package";
        return false;
    }
    if (!detail::EnsureDirectory(work_dir)) {
        if (error) *error = "cannot create work directory " + work_dir;
        return false;
    }

    const std::string exefs_dir = detail::JoinPath(work_dir, "exefs");
    const std::string romfs_dir = detail::JoinPath(work_dir, "romfs");
    static const KeySet empty_keys;
    const KeySet& keys = keys_ ? *keys_ : empty_keys;

    std::string extract_error;
    if (!nca.ExtractExefs(keys, exefs_dir, &extract_error)) {
        if (error) *error = "failed to extract ExeFS: " + extract_error;
        return false;
    }

    bool has_romfs = false;
    if (nca.FindSectionByFsType(0) >= 0) {
        if (!nca.ExtractRomfs(keys, romfs_dir, &extract_error)) {
            if (error) *error = "failed to extract RomFS: " + extract_error;
            return false;
        }
        has_romfs = true;
    }

    if (!FinishFromExefs(source, exefs_dir, has_romfs ? romfs_dir : "", profile,
                         true, work_dir, out, error)) {
        return false;
    }
    return true;
}

bool GameLoader::Load(const std::string& source, const GameProfile& profile,
                      const std::string& work_dir, LoadedGame& out,
                      std::string* error) {
    if (!profile.Validate(error)) return false;
    const GameSourceKind kind = DetectSourceKind(source);
    switch (kind) {
        case GameSourceKind::Directory:
            return LoadDirectory(source, profile, work_dir, out, error);
        case GameSourceKind::Nsp:
        case GameSourceKind::Xci:
            return LoadPackage(source, kind, profile, work_dir, out, error);
        default:
            if (error) {
                *error = "unrecognized game source (expected a directory, NSP or XCI): " + source;
            }
            return false;
    }
}

} // namespace krdtl::game
