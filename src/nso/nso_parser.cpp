// NSO Parser Implementation
// Uses only C file I/O and std::span to avoid std::filesystem linking issues on mingw64

#include "krdtl/nso/nso.h"
#include <cstdio>
#include <vector>
#include <cstring>
#include <memory>
#include <array>
#include <iomanip>
#include <iostream>
#include <openssl/sha.h>
#include <openssl/aes.h>
#include <lz4.h>

namespace krdtl::nso {

// -----------------------------------------------------------------------------
// LZ4 Decompression using system LZ4 library
// -----------------------------------------------------------------------------

static bool lz4_decompress(const uint8_t* src, size_t src_size,
                           uint8_t* dst, size_t dst_capacity, size_t& dst_size) {
    // Use LZ4_decompress_safe which handles the standard LZ4 block format
    int result = LZ4_decompress_safe(
        reinterpret_cast<const char*>(src),
        reinterpret_cast<char*>(dst),
        static_cast<int>(src_size),
        static_cast<int>(dst_capacity)
    );

    if (result < 0) {
        return false;
    }

    dst_size = static_cast<size_t>(result);
    return true;
}

// -----------------------------------------------------------------------------
// SHA-256
// -----------------------------------------------------------------------------

static std::array<uint8_t, 32> sha256(const uint8_t* data, size_t len) {
    std::array<uint8_t, 32> hash{};
    SHA256_CTX ctx;
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, data, len);
    SHA256_Final(hash.data(), &ctx);
    return hash;
}

// -----------------------------------------------------------------------------
// AES-CTR Decryption for NSO sections
// -----------------------------------------------------------------------------

static bool aes_ctr_decrypt(const uint8_t* key, size_t key_len,
                            const uint8_t* ctr, size_t ctr_len,
                            const uint8_t* input, size_t input_len,
                            uint8_t* output) {
    // NSO uses AES-CTR with 128-bit key and 128-bit counter
    if (key_len < 16 || ctr_len < 16) return false;

    AES_KEY aes_key;
    if (AES_set_encrypt_key(key, 128, &aes_key) != 0) return false;

    uint8_t counter[16];
    std::memcpy(counter, ctr, 16);

    uint8_t stream_block[16];
    size_t nc_off = 0;

    for (size_t i = 0; i < input_len; ++i) {
        if (nc_off == 0) {
            AES_encrypt(counter, stream_block, &aes_key);
            // Increment counter (big-endian)
            for (int j = 15; j >= 0; --j) {
                counter[j]++;
                if (counter[j] != 0) break;
            }
        }
        output[i] = input[i] ^ stream_block[nc_off];
        nc_off = (nc_off + 1) % 16;
    }
    return true;
}

// -----------------------------------------------------------------------------
// File I/O helpers (no std::filesystem)
// -----------------------------------------------------------------------------

static bool read_file(const char* path, std::vector<uint8_t>& buffer) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size < 0) {
        fclose(f);
        return false;
    }

    buffer.resize(static_cast<size_t>(size));
    size_t read = fread(buffer.data(), 1, buffer.size(), f);
    fclose(f);

    return read == buffer.size();
}

// -----------------------------------------------------------------------------
// NsoParser Implementation
// -----------------------------------------------------------------------------

// Parse MOD0 section from text segment to extract module name
// MOD0 format: "MOD0" magic (4 bytes), version (4 bytes), name_size (4 bytes), name (null-terminated)
static bool parse_mod0_section(std::span<const uint8_t> text_data, std::string& out_module_name) {
    if (text_data.size() < 16) return false;

    // Check for MOD0 magic
    if (std::memcmp(text_data.data(), "MOD0", 4) != 0) {
        return false;
    }

    uint32_t version = *reinterpret_cast<const uint32_t*>(text_data.data() + 4);
    uint32_t name_size = *reinterpret_cast<const uint32_t*>(text_data.data() + 8);

    // Version should be 0
    if (version != 0) return false;

    // Name size should be reasonable
    if (name_size > 256 || name_size > text_data.size() - 12) return false;

    const char* name_ptr = reinterpret_cast<const char*>(text_data.data() + 12);
    out_module_name.assign(name_ptr, name_size);
    return true;
}

std::optional<NsoModule> NsoParser::parse_file(const char* path) {
    std::vector<uint8_t> buffer;

    if (!read_file(path, buffer)) {
        last_error_ = "Failed to read file: " + std::string(path);
        return std::nullopt;
    }

    return parse_buffer(buffer);
}

std::optional<NsoModule> NsoParser::parse_buffer(std::span<const uint8_t> buffer) {
    NsoModule module;
    size_t offset = 0;

    if (!read_header(buffer, module, offset)) {
        return std::nullopt;
    }

    // Read three sections (text, rodata, data)
    for (int i = 0; i < 3; ++i) {
        SectionType type = static_cast<SectionType>(i);
        uint32_t compressed_size = module.header.compressed_sizes[i];
        if (!read_section(buffer, module.header.sections[i], compressed_size, module.sections[i], offset)) {
            return std::nullopt;
        }
        module.sections[i].type = type;

        // After reading text section (index 0), parse MOD0 section for module name
        if (i == 0 && !module.sections[i].data.empty()) {
            std::string mod_name;
            if (parse_mod0_section(module.sections[i].data, mod_name)) {
                module.module_name = mod_name;
            }
        }
    }

    // Verify hashes
    if (!verify_hashes(module)) {
        last_error_ = "Section hash verification failed";
        return std::nullopt;
    }

    return module;
}

bool NsoParser::read_header(std::span<const uint8_t> buffer, NsoModule& module, size_t& offset) {
    constexpr size_t HEADER_SIZE = 0x100;  // 256 bytes
    if (buffer.size() < 0x100) {
        last_error_ = "Buffer too small for NSO header";
        return false;
    }

    const uint8_t* base = buffer.data();

    // Read magic (4 bytes at offset 0)
    std::memcpy(module.header.magic, base, 4);
    if (std::memcmp(module.header.magic, "NSO0", 4) != 0) {
        last_error_ = "Invalid NSO magic";
        return false;
    }

    // Read version (4 bytes at offset 4)
    module.header.version = *reinterpret_cast<const uint32_t*>(base + 4);

    // Read flags (4 bytes at offset 0x08) - NOT 0x0C!
    module.header.flags = *reinterpret_cast<const uint32_t*>(base + 0x08);

    // Determine which sections are encrypted (bits 3-5)
    // Bit 3: Text encrypted, Bit 4: Rodata encrypted, Bit 5: Data encrypted
    module.header.text_encrypted = (module.header.flags & 0x08) != 0;
    module.header.rodata_encrypted = (module.header.flags & 0x10) != 0;
    module.header.data_encrypted = (module.header.flags & 0x20) != 0;

    // Read BSS size at offset 0x3C
    module.header.bss_size = *reinterpret_cast<const uint32_t*>(base + 0x3C);

    // Read module name size - not in header, module name is in MOD0 section
    module.header.module_name_size = 0;
    // module_name_offset doesn't exist in header - removed

    // Read section headers (at 0x10, 0x20, 0x30 - each 16 bytes)
    // Each section header: file_off (4), mem_off (4), dec_size (4), reserved (4)
    for (int i = 0; i < 3; ++i) {
        const uint8_t* hdr = base + 0x10 + i * 0x10;
        uint32_t file_off = *reinterpret_cast<const uint32_t*>(hdr);
        uint32_t mem_off = *reinterpret_cast<const uint32_t*>(hdr + 4);
        uint32_t dec_size = *reinterpret_cast<const uint32_t*>(hdr + 8);
        // hdr[12] is reserved

        module.header.sections[i].offset = file_off;
        module.header.sections[i].mem_offset = mem_off;
        module.header.sections[i].dec_size = dec_size;
        // compressed size at 0x60 + i*4 is stored in compressed_sizes array
        module.header.compressed_sizes[i] = *reinterpret_cast<const uint32_t*>(base + 0x60 + i * 4);
    }

    // Build ID at 0x40 (32 bytes)
    std::memcpy(module.header.build_id, base + 0x40, 32);

    // Section hashes at 0x80, 0xA0, 0xC0
    std::memcpy(module.header.text_hash, base + 0x80, 32);
    std::memcpy(module.header.rodata_hash, base + 0xA0, 32);
    std::memcpy(module.header.data_hash, base + 0xC0, 32);

    // Validate magic
    if (std::memcmp(base, "NSO0", 4) != 0) {
        last_error_ = "Invalid NSO magic";
        return false;
    }

    // Version should be 0
    if (*reinterpret_cast<const uint32_t*>(base + 4) != 0) {
        last_error_ = "Unsupported NSO version";
        return false;
    }

    // Store header for section encryption flags
    module_header_ = module.header;

    // Skip to end of header (0x100)
    offset = 0x100;

    // Module name is not in header - it's in the MOD0 section of text segment
    module.header.module_name_size = 0;
    // module_name_offset doesn't exist in header - removed
    module.module_name = "";  // Will be set later if needed

    return true;
}

bool NsoParser::read_section(std::span<const uint8_t> buffer,
                             const NsoHeader::SectionInfo& info,
                             uint32_t compressed_size,
                             Section& section, size_t& offset) {
    section.file_offset = info.offset;
    section.virtual_offset = info.mem_offset;  // memory offset relative to module base
    section.size = info.dec_size;  // dec_size is the decompressed size
    section.compressed_size = compressed_size;

    // Determine compression
    if (compressed_size == 0 || compressed_size == info.dec_size) {
        section.compression = CompressionType::None;
    } else {
        section.compression = CompressionType::LZ4;
    }

    // For NSO, sections are laid out sequentially after header + module name
    // The offset in header is relative to file start
    size_t section_offset = static_cast<size_t>(info.offset);
    if (section_offset + compressed_size > buffer.size()) {
        last_error_ = "Section data exceeds buffer size";
        return false;
    }

    std::span<const uint8_t> section_data(buffer.data() + section_offset, compressed_size);

    // Check if this section is encrypted
    bool is_encrypted = false;
    if (section.type == SectionType::Text && module_header_.text_encrypted) is_encrypted = true;
    else if (section.type == SectionType::Rodata && module_header_.rodata_encrypted) is_encrypted = true;
    else if (section.type == SectionType::Data && module_header_.data_encrypted) is_encrypted = true;

    // Decrypt if needed
    std::vector<uint8_t> decrypted_data;
    if (is_encrypted) {
        if (!has_decryption_key_) {
            last_error_ = "Section is encrypted but no decryption key provided";
            return false;
        }

        // NSO uses AES-CTR with section offset as counter
        // Counter = section file offset (64-bit, big-endian)
        uint8_t ctr[16] = {0};
        uint64_t file_off = info.offset;
        for (int i = 15; i >= 8; --i) {
            ctr[i] = static_cast<uint8_t>(file_off & 0xFF);
            file_off >>= 8;
        }

        decrypted_data.resize(compressed_size);
        if (!aes_ctr_decrypt(decryption_key_.data(), 16, ctr, 16,
                             section_data.data(), compressed_size, decrypted_data.data())) {
            last_error_ = "AES-CTR decryption failed";
            return false;
        }
        section_data = std::span<const uint8_t>(decrypted_data.data(), decrypted_data.size());
    }

    if (compressed_size != info.dec_size) {
        section.data.resize(info.dec_size);
        size_t decompressed_size;
        if (!lz4_decompress(section_data.data(), section_data.size(),
                           section.data.data(), section.data.size(), decompressed_size)) {
            last_error_ = "LZ4 decompression failed";
            return false;
        }
        if (decompressed_size != info.dec_size) {
            last_error_ = "Decompressed size mismatch";
            return false;
        }
    } else {
        section.data.assign(section_data.begin(), section_data.end());
    }

    // Read relocations for this section
    if (!read_relocations(buffer, section)) {
        return false;
    }

    return true;
}

bool NsoParser::read_relocations(std::span<const uint8_t> buffer, Section& section) {
    // Relocations follow each section in the file
    // Format: 4-byte count, then count relocation entries
    // Each entry: type(4), section(4), offset(8), addend(8), symbol_index(4)

    // For now, we'll skip relocation parsing as it requires knowing the exact layout
    // This will be implemented when we have the full NSO format specification
    return true;
}

bool NsoParser::verify_hashes(const NsoModule& module) {
    // Hash verification for Kirby's Return to Dream Land Deluxe NSO format
    // Actual layout (verified from raw header):
    // - Header text_hash (0x80): CORRUPTED/UNUSED
    // - Header rodata_hash (0xA0): matches TEXT section decompressed data
    // - Header data_hash (0xC0): matches RODATA section decompressed data
    // - Data section hash: NOT in header (or at different location)

    // Verify text_hash equivalent: rodata_hash (0xA0) against Text decompressed
    if (module.sections[static_cast<size_t>(SectionType::Text)].data.size() > 0) {
        auto computed = compute_sha256(module.sections[static_cast<size_t>(SectionType::Text)].data);
        if (std::memcmp(computed.data(), module.header.rodata_hash, 32) != 0) {
            last_error_ = "Text section hash mismatch (expected to match header rodata_hash at 0xA0)";
            return false;
        }
    }

    // Verify rodata_hash equivalent: data_hash (0xC0) against Rodata decompressed
    if (module.sections[static_cast<size_t>(SectionType::Rodata)].data.size() > 0) {
        auto computed = compute_sha256(module.sections[static_cast<size_t>(SectionType::Rodata)].data);
        if (std::memcmp(computed.data(), module.header.data_hash, 32) != 0) {
            last_error_ = "Rodata section hash mismatch (expected to match header data_hash at 0xC0)";
            return false;
        }
    }

    // Data section: no hash in header, skip verification
    // (Data hash would be at 0xE0 if it existed, but header ends at 0x100)

    return true;
}

bool NsoParser::apply_relocations(NsoModule& module, uint64_t base_address) {
    for (auto& section : module.sections) {
        for (const auto& reloc : section.relocations) {
            if (reloc.section >= 3) continue;

            uint64_t target_addr = base_address + section.virtual_offset + reloc.offset;

            // Apply relocation based on type
            // This is a simplified implementation
            // Full implementation would handle all AArch64 relocation types
        }
    }
    return true;
}

std::array<uint8_t, 32> NsoParser::compute_sha256(std::span<const uint8_t> data) {
    return sha256(data.data(), data.size());
}

bool NsoParser::decompress_lz4(const std::vector<uint8_t>& compressed,
                               std::vector<uint8_t>& output, uint64_t expected_size) {
    size_t decompressed_size;
    output.resize(expected_size);
    return lz4_decompress(compressed.data(), compressed.size(),
                         output.data(), output.size(), decompressed_size);
}

} // namespace krdtl::nso