// Nintendo Content Archive (NCA) reader.
// Supports plaintext and AES-XTS encrypted headers (with the user's header_key),
// key-area and ticket title keys, and AES-CTR / plaintext sections.

#pragma once

#include "krdtl/game/keys.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace krdtl::game {

enum class NcaContentType : uint8_t {
    Program = 0,
    Meta = 1,
    Control = 2,
    Manual = 3,
    Data = 4,
    PublicData = 5,
};

struct NcaFsEntry {
    uint32_t start_block = 0; // in 0x200-byte blocks
    uint32_t end_block = 0;
};

struct NcaFsHeader {
    uint16_t version = 0;
    uint8_t fs_type = 0;         // 0 = RomFS, 1 = PartitionFS (ExeFS)
    uint8_t hash_type = 0;       // 0 = auto, 1 = none, 2 = HierarchicalSha256, 3 = HierarchicalIntegrity
    uint8_t encryption_type = 0; // 0 = auto, 1 = none, 2 = AesXts, 3 = AesCtr
    uint8_t metadata_hash_type = 0;
    uint64_t hash_layer_offset[2] = {0, 0};
    uint64_t hash_layer_size[2] = {0, 0};
    std::array<uint8_t, 8> section_ctr{};
    bool has_ivfc = false;
    uint64_t ivfc_data_offset = 0;
    uint64_t ivfc_data_size = 0;
};

struct NcaSection {
    uint32_t index = 0;
    uint64_t offset = 0; // offset inside the NCA
    uint64_t size = 0;
    NcaFsHeader fs;

    bool Present() const { return size > 0; }
};

struct NcaHeader {
    std::string magic; // "NCA3" etc.
    uint8_t distribution_type = 0;
    uint8_t content_type = 0;
    uint8_t key_generation_old = 0;
    uint8_t key_area_key_index = 0; // 0 = application, 1 = ocean, 2 = system
    uint64_t content_size = 0;
    uint64_t program_id = 0;
    uint32_t content_index = 0;
    uint32_t sdk_addon_version = 0;
    uint8_t key_generation = 0;
    uint8_t signature_key_generation = 0;
    std::array<uint8_t, 16> rights_id{};
    std::array<NcaFsEntry, 4> fs_entries{};
    std::array<NcaFsHeader, 4> fs_headers{};
    std::array<uint8_t, 64> key_area{};
};

// Returns the key generation index used for key_area_key_* and titlekek_* names.
uint8_t NcaKeyGenerationIndex(const NcaHeader& header);

class NcaFile {
public:
    bool Open(const std::string& path, uint64_t offset, uint64_t size,
              const KeySet* keys, std::string* error = nullptr);

    bool IsOpen() const { return open_; }
    const NcaHeader& Header() const { return header_; }
    const std::array<NcaSection, 4>& Sections() const { return sections_; }

    // True when the NCA stores a ticket rights id instead of using the key area.
    bool UsesRightsId() const;
    // True when at least one section needs a content key.
    bool HasEncryptedSections() const;
    // Provides the 16-byte title key (from a matching user ticket).
    void SetContentKey(const std::vector<uint8_t>& key);
    bool HasContentKey() const { return content_key_.size() == 16; }
    // Name of the key that is missing from the key set, if any.
    const std::string& MissingKeyName() const { return missing_key_name_; }

    int FindSectionByFsType(uint8_t fs_type) const;

    // Decrypt and read a range from a section (section_offset is relative to the section).
    bool ReadSection(uint32_t section_index, uint64_t section_offset, uint64_t length,
                     const KeySet& keys, std::vector<uint8_t>& out,
                     std::string* error = nullptr);

    // Decrypt and unpack the ExeFS section (PartitionFS / PFS0) into out_dir.
    bool ExtractExefs(const KeySet& keys, const std::string& out_dir,
                      std::string* error = nullptr);
    // Decrypt and unpack the RomFS section into out_dir.
    bool ExtractRomfs(const KeySet& keys, const std::string& out_dir,
                      std::string* error = nullptr);

private:
    bool ResolveContentKey(const KeySet& keys, std::string* error);
    bool ReadRaw(uint64_t rel_offset, uint64_t size, std::vector<uint8_t>& out,
                 std::string* error) const;

    std::string path_;
    uint64_t base_offset_ = 0;
    uint64_t size_ = 0;
    bool open_ = false;
    bool header_encrypted_ = false;
    NcaHeader header_;
    std::array<NcaSection, 4> sections_{};
    std::vector<uint8_t> content_key_;
    std::string missing_key_name_;
};

} // namespace krdtl::game
