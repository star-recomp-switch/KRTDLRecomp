#include "krdtl/game/nca.h"

#include "crypto.h"
#include "krdtl/game/container.h"
#include "loader_util.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>

namespace krdtl::game {

namespace {

uint16_t ReadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadLe64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | p[i];
    return value;
}

bool IsNcaMagic(const uint8_t* p) {
    return p[0] == 'N' && p[1] == 'C' && p[2] == 'A' && p[3] >= '0' && p[3] <= '3';
}

const char* KeyAreaKindName(uint8_t index) {
    switch (index) {
        case 0: return "application";
        case 1: return "ocean";
        case 2: return "system";
        default: return nullptr;
    }
}

} // namespace

uint8_t NcaKeyGenerationIndex(const NcaHeader& header) {
    uint8_t generation = std::max(header.key_generation_old, header.key_generation);
    return generation > 0 ? static_cast<uint8_t>(generation - 1) : 0;
}

bool NcaFile::Open(const std::string& path, uint64_t offset, uint64_t size,
                   const KeySet* keys, std::string* error) {
    *this = NcaFile();
    if (size < 0xC00) {
        if (error) *error = "file is too small to be an NCA";
        return false;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    in.seekg(static_cast<std::streamoff>(offset));
    std::vector<uint8_t> raw(0xC00);
    in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
    if (in.gcount() != static_cast<std::streamsize>(raw.size())) {
        if (error) *error = "short read of NCA header";
        return false;
    }

    header_encrypted_ = !IsNcaMagic(raw.data() + 0x200);
    if (header_encrypted_) {
        if (!keys) {
            if (error) *error = "NCA header is encrypted and no key set was provided";
            return false;
        }
        auto header_key = keys->Get("header_key");
        if (!header_key || header_key->size() != 32) {
            if (error) *error = "missing 32-byte header_key in key set";
            return false;
        }
        if (!detail::XtsDecryptNintendo(header_key->data(), raw.data(), raw.size()) ||
            !IsNcaMagic(raw.data() + 0x200)) {
            if (error) *error = "failed to decrypt NCA header (wrong header_key?)";
            return false;
        }
    }

    header_.magic.assign(reinterpret_cast<const char*>(raw.data() + 0x200), 4);
    header_.distribution_type = raw[0x204];
    header_.content_type = raw[0x205];
    header_.key_generation_old = raw[0x206];
    header_.key_area_key_index = raw[0x207];
    header_.content_size = ReadLe64(raw.data() + 0x208);
    header_.program_id = ReadLe64(raw.data() + 0x210);
    header_.content_index = ReadLe32(raw.data() + 0x218);
    header_.sdk_addon_version = ReadLe32(raw.data() + 0x21C);
    header_.key_generation = raw[0x220];
    header_.signature_key_generation = raw[0x221];
    std::memcpy(header_.rights_id.data(), raw.data() + 0x230, 16);
    std::memcpy(header_.key_area.data(), raw.data() + 0x300, 64);

    for (int i = 0; i < 4; ++i) {
        header_.fs_entries[i].start_block = ReadLe32(raw.data() + 0x240 + i * 0x10);
        header_.fs_entries[i].end_block = ReadLe32(raw.data() + 0x240 + i * 0x10 + 4);

        const uint8_t* h = raw.data() + 0x400 + i * 0x200;
        NcaFsHeader fs;
        fs.version = ReadLe16(h);
        fs.fs_type = h[2];
        fs.hash_type = h[3];
        fs.encryption_type = h[4];
        fs.metadata_hash_type = h[5];
        fs.hash_layer_offset[0] = ReadLe64(h + 0x30);
        fs.hash_layer_size[0] = ReadLe64(h + 0x38);
        fs.hash_layer_offset[1] = ReadLe64(h + 0x40);
        fs.hash_layer_size[1] = ReadLe64(h + 0x48);
        std::memcpy(fs.section_ctr.data(), h + 0x140, 8);
        if (fs.fs_type == 0 && std::memcmp(h + 0x8, "IVFC", 4) == 0) {
            fs.has_ivfc = true;
            fs.ivfc_data_offset = ReadLe64(h + 0x90);
            fs.ivfc_data_size = ReadLe64(h + 0x98);
        }
        header_.fs_headers[i] = fs;

        NcaSection section;
        section.index = static_cast<uint32_t>(i);
        section.fs = fs;
        if (header_.fs_entries[i].end_block > header_.fs_entries[i].start_block) {
            section.offset = static_cast<uint64_t>(header_.fs_entries[i].start_block) * 0x200;
            section.size = static_cast<uint64_t>(header_.fs_entries[i].end_block -
                                                 header_.fs_entries[i].start_block) * 0x200;
            if (section.offset > size || section.size > size - section.offset) {
                if (error) *error = "NCA section " + std::to_string(i) + " is out of range";
                return false;
            }
        }
        sections_[i] = section;
    }

    path_ = path;
    base_offset_ = offset;
    size_ = size;
    open_ = true;

    if (!UsesRightsId() && HasEncryptedSections()) {
        std::string ignored;
        ResolveContentKey(keys ? *keys : KeySet(), &ignored);
    }
    return true;
}

bool NcaFile::UsesRightsId() const {
    for (uint8_t byte : header_.rights_id) {
        if (byte != 0) return true;
    }
    return false;
}

bool NcaFile::HasEncryptedSections() const {
    for (const auto& section : sections_) {
        if (section.Present() && section.fs.encryption_type != 1) return true;
    }
    return false;
}

void NcaFile::SetContentKey(const std::vector<uint8_t>& key) {
    if (key.size() == 16) {
        content_key_ = key;
        missing_key_name_.clear();
    }
}

int NcaFile::FindSectionByFsType(uint8_t fs_type) const {
    for (const auto& section : sections_) {
        if (section.Present() && section.fs.fs_type == fs_type) {
            return static_cast<int>(section.index);
        }
    }
    return -1;
}

bool NcaFile::ResolveContentKey(const KeySet& keys, std::string* error) {
    if (content_key_.size() == 16) return true;
    if (!HasEncryptedSections()) return true;

    if (UsesRightsId()) {
        if (error) *error = "NCA uses a ticket title key; a matching ticket is required";
        return false;
    }

    const char* kind = KeyAreaKindName(header_.key_area_key_index);
    if (!kind) {
        if (error) *error = "NCA has an unknown key area key index";
        return false;
    }

    char name[64];
    std::snprintf(name, sizeof(name), "key_area_key_%s_%02x", kind, NcaKeyGenerationIndex(header_));
    auto key = keys.Get(name);
    if (!key || key->size() != 16) {
        missing_key_name_ = name;
        if (error) *error = std::string("missing key ") + name + " in key set";
        return false;
    }

    std::vector<uint8_t> decrypted(16);
    if (!detail::Aes128EcbCrypt(key->data(), header_.key_area.data() + 32,
                                decrypted.data(), 16, false)) {
        if (error) *error = "failed to decrypt NCA key area";
        return false;
    }
    content_key_ = std::move(decrypted);
    missing_key_name_.clear();
    return true;
}

bool NcaFile::ReadRaw(uint64_t rel_offset, uint64_t size, std::vector<uint8_t>& out,
                      std::string* error) const {
    if (rel_offset > size_ || size > size_ - rel_offset) {
        if (error) *error = "read is outside the NCA";
        return false;
    }
    out.resize(static_cast<size_t>(size));
    if (size == 0) return true;

    std::ifstream in(path_, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + path_;
        return false;
    }
    in.seekg(static_cast<std::streamoff>(base_offset_ + rel_offset));
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    if (in.gcount() != static_cast<std::streamsize>(out.size())) {
        if (error) *error = "short read from " + path_;
        return false;
    }
    return true;
}

bool NcaFile::ReadSection(uint32_t section_index, uint64_t section_offset, uint64_t length,
                          const KeySet& keys, std::vector<uint8_t>& out,
                          std::string* error) {
    if (!open_ || section_index >= 4) {
        if (error) *error = "NCA is not open";
        return false;
    }
    const NcaSection& section = sections_[section_index];
    if (!section.Present()) {
        if (error) *error = "NCA section " + std::to_string(section_index) + " is not present";
        return false;
    }
    if (section_offset > section.size || length > section.size - section_offset) {
        if (error) *error = "section read is out of range";
        return false;
    }
    if (!ReadRaw(section.offset + section_offset, length, out, error)) return false;
    if (length == 0) return true;

    const uint8_t encryption = section.fs.encryption_type;
    if (encryption == 1) return true; // plaintext
    if (encryption != 3) {
        if (error) {
            *error = "unsupported NCA section encryption type " +
                     std::to_string(static_cast<int>(encryption)) +
                     " (only plaintext and AES-CTR are supported)";
        }
        return false;
    }
    if (header_.magic != "NCA3") {
        if (error) *error = "only NCA3 section encryption is supported";
        return false;
    }
    if (!ResolveContentKey(keys, error)) return false;

    uint8_t iv[16] = {};
    for (int i = 0; i < 8; ++i) iv[i] = section.fs.section_ctr[7 - i];
    const uint64_t nca_position = section.offset + section_offset;
    const uint64_t block = nca_position / 16;
    const size_t skip = static_cast<size_t>(nca_position % 16);
    for (int i = 0; i < 8; ++i) {
        iv[8 + i] = static_cast<uint8_t>((block >> (56 - 8 * i)) & 0xFF);
    }

    if (!detail::Aes128CtrXor(content_key_.data(), iv, skip, out.data(), out.size())) {
        if (error) *error = "AES-CTR decryption failed";
        return false;
    }
    return true;
}

bool NcaFile::ExtractExefs(const KeySet& keys, const std::string& out_dir,
                           std::string* error) {
    bool found_partition = false;
    for (const auto& section : sections_) {
        if (!section.Present() || section.fs.fs_type != 1) continue;
        found_partition = true;

        uint64_t pfs_at = 0;
        uint64_t pfs_size = section.size;
        if (section.fs.hash_type == 2) {
            pfs_at = section.fs.hash_layer_offset[1];
            pfs_size = section.fs.hash_layer_size[1];
        }
        if (pfs_at > section.size) {
            if (error) *error = "ExeFS section offset is out of range";
            return false;
        }
        if (pfs_size == 0 || pfs_size > section.size - pfs_at) pfs_size = section.size - pfs_at;
        if (pfs_size < 0x10) {
            if (error) *error = "ExeFS section is too small";
            return false;
        }

        std::vector<uint8_t> magic;
        if (!ReadSection(section.index, pfs_at, 4, keys, magic, error)) return false;
        if (std::memcmp(magic.data(), "PFS0", 4) != 0) {
            if (error) *error = "ExeFS section does not contain a PFS0 (wrong keys or unsupported layout)";
            return false;
        }

        std::vector<uint8_t> data;
        if (!ReadSection(section.index, pfs_at, pfs_size, keys, data, error)) {
            return false;
        }
        PartitionFs pfs;
        if (!pfs.OpenMemory(std::move(data), 0, error)) return false;
        // A Program NCA can hold more than one PartitionFS section (for example
        // the logo section). Pick the one that contains the "main" module.
        if (!pfs.Find("main")) continue;
        return pfs.ExtractAll(out_dir, error);
    }

    if (error) {
        *error = found_partition
            ? "ExeFS PartitionFS section has no main module"
            : "NCA has no ExeFS (PartitionFS) section";
    }
    return false;
}

bool NcaFile::ExtractRomfs(const KeySet& keys, const std::string& out_dir,
                           std::string* error) {
    const int index = FindSectionByFsType(0);
    if (index < 0) {
        if (error) *error = "NCA has no RomFS section";
        return false;
    }
    const NcaSection& section = sections_[index];
    if (!section.fs.has_ivfc) {
        if (error) *error = "RomFS section has no IVFC header";
        return false;
    }
    const uint64_t image_off = section.fs.ivfc_data_offset;
    const uint64_t image_size = section.fs.ivfc_data_size;
    if (image_off > section.size || image_size > section.size - image_off || image_size < 0x50) {
        if (error) *error = "RomFS image range is out of bounds";
        return false;
    }

    std::vector<uint8_t> header;
    if (!ReadSection(static_cast<uint32_t>(index), image_off, 0x50, keys, header, error)) {
        return false;
    }
    const uint64_t dir_meta_off = ReadLe64(header.data() + 0x18);
    const uint64_t dir_meta_size = ReadLe64(header.data() + 0x20);
    const uint64_t file_meta_off = ReadLe64(header.data() + 0x38);
    const uint64_t file_meta_size = ReadLe64(header.data() + 0x40);
    const uint64_t file_data_off = ReadLe64(header.data() + 0x48);

    const uint64_t max_table = 256u * 1024u * 1024u;
    if (dir_meta_size > max_table || file_meta_size > max_table ||
        dir_meta_off > image_size || dir_meta_size > image_size - dir_meta_off ||
        file_meta_off > image_size || file_meta_size > image_size - file_meta_off ||
        file_data_off > image_size) {
        if (error) *error = "RomFS tables are out of bounds";
        return false;
    }

    std::vector<uint8_t> dir_meta;
    std::vector<uint8_t> file_meta;
    if (!ReadSection(static_cast<uint32_t>(index), image_off + dir_meta_off,
                     dir_meta_size, keys, dir_meta, error)) {
        return false;
    }
    if (!ReadSection(static_cast<uint32_t>(index), image_off + file_meta_off,
                     file_meta_size, keys, file_meta, error)) {
        return false;
    }

    struct DirEntry {
        uint32_t sibling = 0xFFFFFFFF;
        uint32_t child_dir = 0xFFFFFFFF;
        uint32_t child_file = 0xFFFFFFFF;
        std::string name;
    };
    struct FileEntry {
        uint32_t sibling = 0xFFFFFFFF;
        uint64_t data_off = 0;
        uint64_t data_size = 0;
        std::string name;
    };

    auto read_dir = [&](uint32_t off, DirEntry& entry) -> bool {
        if (off > dir_meta.size() || dir_meta.size() - off < 0x18) return false;
        const uint8_t* p = dir_meta.data() + off;
        entry.sibling = ReadLe32(p + 4);
        entry.child_dir = ReadLe32(p + 8);
        entry.child_file = ReadLe32(p + 12);
        const uint32_t name_len = ReadLe32(p + 20);
        if (name_len > dir_meta.size() - off - 0x18) return false;
        entry.name.assign(reinterpret_cast<const char*>(p + 0x18), name_len);
        return true;
    };
    auto read_file = [&](uint32_t off, FileEntry& entry) -> bool {
        if (off > file_meta.size() || file_meta.size() - off < 0x20) return false;
        const uint8_t* p = file_meta.data() + off;
        entry.sibling = ReadLe32(p + 4);
        entry.data_off = ReadLe64(p + 8);
        entry.data_size = ReadLe64(p + 16);
        const uint32_t name_len = ReadLe32(p + 28);
        if (name_len > file_meta.size() - off - 0x20) return false;
        entry.name.assign(reinterpret_cast<const char*>(p + 0x20), name_len);
        return true;
    };

    if (!detail::EnsureDirectory(out_dir)) {
        if (error) *error = "cannot create directory " + out_dir;
        return false;
    }

    std::set<uint32_t> seen_dirs;
    std::set<uint32_t> seen_files;
    size_t entry_count = 0;

    std::function<bool(uint32_t, const std::string&, int)> extract_dir =
        [&](uint32_t dir_off, const std::string& dir_path, int depth) -> bool {
        if (depth > 64) {
            if (error) *error = "RomFS directory tree is too deep";
            return false;
        }
        if (!seen_dirs.insert(dir_off).second) {
            if (error) *error = "RomFS directory tree has a cycle";
            return false;
        }
        DirEntry dir;
        if (!read_dir(dir_off, dir)) {
            if (error) *error = "RomFS directory entry is out of bounds";
            return false;
        }

        uint32_t child = dir.child_dir;
        while (child != 0xFFFFFFFF) {
            if (++entry_count > 1000000) {
                if (error) *error = "RomFS has too many entries";
                return false;
            }
            DirEntry sub;
            if (!read_dir(child, sub)) {
                if (error) *error = "RomFS directory entry is out of bounds";
                return false;
            }
            if (!PartitionFs::IsSafeFileName(sub.name)) {
                if (error) *error = "RomFS contains an unsafe directory name";
                return false;
            }
            const std::string sub_path = detail::JoinPath(dir_path, sub.name);
            if (!detail::EnsureDirectory(sub_path)) {
                if (error) *error = "cannot create directory " + sub_path;
                return false;
            }
            if (!extract_dir(child, sub_path, depth + 1)) return false;
            child = sub.sibling;
        }

        uint32_t file_off = dir.child_file;
        while (file_off != 0xFFFFFFFF) {
            if (++entry_count > 1000000) {
                if (error) *error = "RomFS has too many entries";
                return false;
            }
            FileEntry file;
            if (!read_file(file_off, file)) {
                if (error) *error = "RomFS file entry is out of bounds";
                return false;
            }
            if (!PartitionFs::IsSafeFileName(file.name)) {
                if (error) *error = "RomFS contains an unsafe file name";
                return false;
            }
            if (!seen_files.insert(file_off).second) {
                if (error) *error = "RomFS file table has a cycle";
                return false;
            }
            if (file.data_off > image_size || file.data_size > image_size - file.data_off) {
                if (error) *error = "RomFS file data is out of bounds";
                return false;
            }
            const uint64_t data_pos = file_data_off + file.data_off;
            if (data_pos > image_size || file.data_size > image_size - data_pos) {
                if (error) *error = "RomFS file data is out of bounds";
                return false;
            }

            const std::string out_path = detail::JoinPath(dir_path, file.name);
            std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
            if (!out) {
                if (error) *error = "cannot create " + out_path;
                return false;
            }
            uint64_t written = 0;
            while (written < file.data_size) {
                const uint64_t chunk = std::min<uint64_t>(file.data_size - written, 1u << 20);
                std::vector<uint8_t> buffer;
                if (!ReadSection(static_cast<uint32_t>(index),
                                 image_off + data_pos + written, chunk, keys, buffer, error)) {
                    return false;
                }
                out.write(reinterpret_cast<const char*>(buffer.data()),
                          static_cast<std::streamsize>(buffer.size()));
                if (!out) {
                    if (error) *error = "write failed for " + out_path;
                    return false;
                }
                written += chunk;
            }
            file_off = file.sibling;
        }
        return true;
    };

    return extract_dir(0, out_dir, 0);
}

} // namespace krdtl::game
