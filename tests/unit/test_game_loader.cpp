// Unit tests for the generic game-file loader and per-game profiles.
// All fixtures are built in memory from synthetic data; no game files are used.

#include <gtest/gtest.h>

#include <krdtl/game/container.h>
#include <krdtl/game/game_loader.h>
#include <krdtl/game/keys.h>
#include <krdtl/game/nca.h>
#include <krdtl/game/npdm.h>
#include <krdtl/game/nso_entry.h>
#include <krdtl/game/profile.h>

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

using namespace krdtl::game;
using Bytes = std::vector<uint8_t>;

namespace {

// ---------------------------------------------------------------------------
// Small file helpers
// ---------------------------------------------------------------------------

void RemoveTree(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return;
    if ((st.st_mode & S_IFDIR) != 0) {
        DIR* dir = opendir(path.c_str());
        if (dir) {
            while (struct dirent* entry = readdir(dir)) {
                if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) continue;
                RemoveTree(path + "/" + entry->d_name);
            }
            closedir(dir);
        }
#ifdef _WIN32
        _rmdir(path.c_str());
#else
        rmdir(path.c_str());
#endif
    } else {
        std::remove(path.c_str());
    }
}

bool MakeDirs(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFDIR) != 0) return true;
    std::string current;
    size_t i = 0;
    if (path.size() >= 2 && path[1] == ':') { current = path.substr(0, 2); i = 2; }
    while (i < path.size()) {
        size_t next = path.find_first_of("/\\", i);
        std::string part = path.substr(i, next == std::string::npos ? std::string::npos : next - i);
        if (!part.empty()) {
            if (!current.empty() && current.back() != '/' && current.back() != '\\') current += '/';
            current += part;
#ifdef _WIN32
            _mkdir(current.c_str());
#else
            mkdir(current.c_str(), 0755);
#endif
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFDIR) != 0;
}

bool WriteBytes(const std::string& path, const Bytes& data) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    size_t written = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return written == data.size();
}

bool WriteText(const std::string& path, const std::string& text) {
    return WriteBytes(path, Bytes(text.begin(), text.end()));
}

bool ReadBytes(const std::string& path, Bytes& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    if (size < 0) { std::fclose(f); return false; }
    std::fseek(f, 0, SEEK_SET);
    out.resize(static_cast<size_t>(size));
    size_t read = out.empty() ? 0 : std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    return read == out.size();
}

std::string ReadText(const std::string& path) {
    Bytes data;
    if (!ReadBytes(path, data)) return {};
    return std::string(data.begin(), data.end());
}

std::string WorkPath(const std::string& name) {
    const std::string base = "krdtl_loader_test_tmp";
    RemoveTree(base + "/" + name);
    return base + "/" + name;
}

Bytes ToBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

// ---------------------------------------------------------------------------
// Byte helpers
// ---------------------------------------------------------------------------

void WriteLe16(Bytes& buffer, size_t offset, uint16_t value) {
    if (buffer.size() < offset + 2) buffer.resize(offset + 2, 0);
    buffer[offset] = static_cast<uint8_t>(value & 0xFF);
    buffer[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}

void WriteLe32(Bytes& buffer, size_t offset, uint32_t value) {
    if (buffer.size() < offset + 4) buffer.resize(offset + 4, 0);
    for (int i = 0; i < 4; ++i) buffer[offset + i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFF);
}

void WriteLe64(Bytes& buffer, size_t offset, uint64_t value) {
    if (buffer.size() < offset + 8) buffer.resize(offset + 8, 0);
    for (int i = 0; i < 8; ++i) buffer[offset + i] = static_cast<uint8_t>((value >> (8 * i)) & 0xFF);
}

// ---------------------------------------------------------------------------
// Test-side AES (independent encryption of synthetic fixtures)
// ---------------------------------------------------------------------------

Bytes EcbCrypt(const Bytes& key16, const Bytes& input, bool encrypt) {
    Bytes output(input.size());
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    bool ok = ctx != nullptr;
    if (ok) {
        ok = (encrypt ? EVP_EncryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key16.data(), nullptr)
                      : EVP_DecryptInit_ex(ctx, EVP_aes_128_ecb(), nullptr, key16.data(), nullptr)) == 1;
    }
    if (ok) ok = EVP_CIPHER_CTX_set_padding(ctx, 0) == 1;
    if (ok) {
        int out_len = 0;
        ok = (encrypt ? EVP_EncryptUpdate(ctx, output.data(), &out_len, input.data(),
                                          static_cast<int>(input.size()))
                      : EVP_DecryptUpdate(ctx, output.data(), &out_len, input.data(),
                                          static_cast<int>(input.size()))) == 1;
        ok = ok && static_cast<size_t>(out_len) == input.size();
    }
    EVP_CIPHER_CTX_free(ctx);
    return ok ? output : Bytes();
}

void MultiplyTweak(uint8_t tweak[16]) {
    uint8_t carry = static_cast<uint8_t>(tweak[15] >> 7);
    for (int i = 15; i > 0; --i) {
        tweak[i] = static_cast<uint8_t>((tweak[i] << 1) | (tweak[i - 1] >> 7));
    }
    tweak[0] = static_cast<uint8_t>(tweak[0] << 1);
    if (carry) tweak[0] ^= 0x87;
}

void XtsEncryptNintendo(const Bytes& key32, Bytes& data) {
    Bytes key1(key32.begin(), key32.begin() + 16);
    Bytes key2(key32.begin() + 16, key32.end());
    for (size_t sector = 0; sector < data.size() / 0x200; ++sector) {
        Bytes tweak(16, 0);
        uint64_t number = sector;
        for (int i = 7; i >= 0; --i) {
            tweak[8 + i] = static_cast<uint8_t>(number & 0xFF);
            number >>= 8;
        }
        tweak = EcbCrypt(key2, tweak, true);
        for (size_t off = sector * 0x200; off < (sector + 1) * 0x200; off += 16) {
            Bytes block(16);
            for (size_t i = 0; i < 16; ++i) block[i] = data[off + i] ^ tweak[i];
            block = EcbCrypt(key1, block, true);
            for (size_t i = 0; i < 16; ++i) data[off + i] = block[i] ^ tweak[i];
            MultiplyTweak(tweak.data());
        }
    }
}

void CtrXorRange(const Bytes& key16, const std::array<uint8_t, 8>& upper,
                 uint64_t nca_position, Bytes& data) {
    if (data.empty()) return;
    Bytes iv(16, 0);
    for (int i = 0; i < 8; ++i) iv[i] = upper[i];
    uint64_t block = nca_position / 16;
    for (int i = 0; i < 8; ++i) iv[8 + i] = static_cast<uint8_t>((block >> (56 - 8 * i)) & 0xFF);
    size_t skip = static_cast<size_t>(nca_position % 16);

    Bytes zeros(skip + data.size(), 0);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int out_len = 0;
    bool ok = ctx != nullptr &&
              EVP_EncryptInit_ex(ctx, EVP_aes_128_ctr(), nullptr, key16.data(), iv.data()) == 1 &&
              EVP_EncryptUpdate(ctx, zeros.data(), &out_len, zeros.data(),
                                static_cast<int>(zeros.size())) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return;
    for (size_t i = 0; i < data.size(); ++i) data[i] ^= zeros[skip + i];
}

// ---------------------------------------------------------------------------
// Synthetic fixture builders
// ---------------------------------------------------------------------------

Bytes BuildPfs0(const std::vector<std::pair<std::string, Bytes>>& files) {
    uint32_t string_table_size = 0;
    for (const auto& file : files) string_table_size += static_cast<uint32_t>(file.first.size() + 1);

    Bytes out(0x10 + files.size() * 0x18 + string_table_size, 0);
    std::memcpy(out.data(), "PFS0", 4);
    WriteLe32(out, 4, static_cast<uint32_t>(files.size()));
    WriteLe32(out, 8, string_table_size);

    size_t string_offset = 0;
    size_t data_offset = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        const size_t entry = 0x10 + i * 0x18;
        WriteLe64(out, entry, data_offset);
        WriteLe64(out, entry + 8, files[i].second.size());
        WriteLe32(out, entry + 16, static_cast<uint32_t>(string_offset));
        std::memcpy(out.data() + 0x10 + files.size() * 0x18 + string_offset,
                    files[i].first.c_str(), files[i].first.size() + 1);
        string_offset += files[i].first.size() + 1;
        data_offset += files[i].second.size();
    }
    for (const auto& file : files) {
        out.insert(out.end(), file.second.begin(), file.second.end());
    }
    return out;
}

Bytes BuildHfs0(const std::vector<std::pair<std::string, Bytes>>& files) {
    uint32_t string_table_size = 0;
    for (const auto& file : files) string_table_size += static_cast<uint32_t>(file.first.size() + 1);

    Bytes out(0x10 + files.size() * 0x40 + string_table_size, 0);
    std::memcpy(out.data(), "HFS0", 4);
    WriteLe32(out, 4, static_cast<uint32_t>(files.size()));
    WriteLe32(out, 8, string_table_size);

    size_t string_offset = 0;
    size_t data_offset = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        const size_t entry = 0x10 + i * 0x40;
        WriteLe64(out, entry, data_offset);
        WriteLe64(out, entry + 8, files[i].second.size());
        WriteLe32(out, entry + 16, static_cast<uint32_t>(string_offset));
        WriteLe32(out, entry + 20, 0x200); // hashed size
        std::memcpy(out.data() + 0x10 + files.size() * 0x40 + string_offset,
                    files[i].first.c_str(), files[i].first.size() + 1);
        string_offset += files[i].first.size() + 1;
        data_offset += files[i].second.size();
    }
    for (const auto& file : files) {
        out.insert(out.end(), file.second.begin(), file.second.end());
    }
    return out;
}

Bytes BuildXci(const Bytes& secure_partition) {
    Bytes root = BuildHfs0({{"update", Bytes()}, {"normal", Bytes()}, {"secure", secure_partition}});
    Bytes out(0x200, 0);
    std::memcpy(out.data() + 0x100, "HEAD", 4);
    WriteLe64(out, 0x130, 0x200);
    WriteLe64(out, 0x138, root.size());
    out.insert(out.end(), root.begin(), root.end());
    return out;
}

Bytes BuildNpdm(uint64_t program_id) {
    Bytes out(0x80 + 0x40, 0);
    std::memcpy(out.data(), "META", 4);
    out[0x0C] = 1; // 64-bit instructions
    WriteLe32(out, 0x18, 1);
    WriteLe32(out, 0x1C, 0x100000);
    std::memcpy(out.data() + 0x20, "Application", 11);
    WriteLe32(out, 0x70, 0x80);
    WriteLe32(out, 0x74, 0x40);
    std::memcpy(out.data() + 0x80, "ACI0", 4);
    WriteLe64(out, 0x80 + 0x10, program_id);
    return out;
}

Bytes BuildRomfs() {
    const Bytes readme = ToBytes("hello romfs");
    const Bytes info = ToBytes("INFO");

    // Directory metadata: root (0x00), "data" (0x18).
    Bytes dir_meta(0x34, 0);
    WriteLe32(dir_meta, 0, 0);           // root parent = root
    WriteLe32(dir_meta, 4, 0xFFFFFFFF);  // root sibling
    WriteLe32(dir_meta, 8, 0x18);        // root child_dir
    WriteLe32(dir_meta, 12, 0x00);       // root child_file
    WriteLe32(dir_meta, 16, 0xFFFFFFFF); // hash next
    WriteLe32(dir_meta, 20, 0);          // root name length

    WriteLe32(dir_meta, 0x18, 0);          // data parent = root
    WriteLe32(dir_meta, 0x1C, 0xFFFFFFFF); // sibling
    WriteLe32(dir_meta, 0x20, 0xFFFFFFFF); // child_dir
    WriteLe32(dir_meta, 0x24, 0x2C);       // child_file
    WriteLe32(dir_meta, 0x28, 0xFFFFFFFF); // hash next
    WriteLe32(dir_meta, 0x2C, 4);          // name length
    std::memcpy(dir_meta.data() + 0x30, "data", 4);

    // File metadata: "readme.txt" (0x00, 0x2C bytes), "info.bin" (0x2C).
    Bytes file_meta(0x2C + 0x28, 0);
    WriteLe32(file_meta, 0, 0);           // parent root
    WriteLe32(file_meta, 4, 0xFFFFFFFF);  // sibling
    WriteLe64(file_meta, 8, 0);           // data offset
    WriteLe64(file_meta, 16, readme.size());
    WriteLe32(file_meta, 24, 0xFFFFFFFF);
    WriteLe32(file_meta, 28, 10);
    std::memcpy(file_meta.data() + 0x20, "readme.txt", 10);

    WriteLe32(file_meta, 0x2C, 0x18);     // parent = "data"
    WriteLe32(file_meta, 0x30, 0xFFFFFFFF);
    WriteLe64(file_meta, 0x34, readme.size());
    WriteLe64(file_meta, 0x3C, info.size());
    WriteLe32(file_meta, 0x44, 0xFFFFFFFF);
    WriteLe32(file_meta, 0x48, 8);
    std::memcpy(file_meta.data() + 0x4C, "info.bin", 8);

    const uint64_t dir_off = 0x50;
    const uint64_t file_off = dir_off + dir_meta.size();
    const uint64_t data_off = file_off + file_meta.size();

    Bytes image(0x50, 0);
    WriteLe64(image, 0x00, 0x50);
    WriteLe64(image, 0x08, dir_off);
    WriteLe64(image, 0x10, 0);
    WriteLe64(image, 0x18, dir_off);
    WriteLe64(image, 0x20, dir_meta.size());
    WriteLe64(image, 0x28, file_off);
    WriteLe64(image, 0x30, 0);
    WriteLe64(image, 0x38, file_off);
    WriteLe64(image, 0x40, file_meta.size());
    WriteLe64(image, 0x48, data_off);
    image.insert(image.end(), dir_meta.begin(), dir_meta.end());
    image.insert(image.end(), file_meta.begin(), file_meta.end());
    image.insert(image.end(), readme.begin(), readme.end());
    image.insert(image.end(), info.begin(), info.end());
    return image;
}

struct NcaOptions {
    uint64_t program_id = 0x01006B601380E000ULL;
    uint8_t content_type = 0;
    bool encrypt_header = true;
    bool encrypt_sections = true;
    bool include_romfs = true;
    bool use_rights_id = false;
    Bytes header_key = Bytes(32, 0x11);
    Bytes key_area_key = Bytes(16, 0x22);
    Bytes content_key = Bytes(16, 0x33);
    std::array<uint8_t, 8> section_ctr = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
};

Bytes BuildNca(const NcaOptions& options) {
    const uint64_t program_id = options.program_id;
    Bytes exefs = BuildPfs0({
        {"main", ToBytes("FAKE_MAIN_NSO")},
        {"main.npdm", BuildNpdm(program_id)},
        {"rtld", ToBytes("FAKE_RTLD_NSO")},
    });

    Bytes exefs_section(0x200, 0);
    exefs_section.insert(exefs_section.end(), exefs.begin(), exefs.end());
    while (exefs_section.size() % 0x200 != 0) exefs_section.push_back(0);

    Bytes romfs_image = BuildRomfs();
    Bytes romfs_section(0x200, 0);
    romfs_section.insert(romfs_section.end(), romfs_image.begin(), romfs_image.end());
    while (romfs_section.size() % 0x200 != 0) romfs_section.push_back(0);

    const uint32_t exefs_start_block = 0xC00 / 0x200;
    const uint32_t exefs_blocks = static_cast<uint32_t>(exefs_section.size() / 0x200);
    const uint32_t exefs_end_block = exefs_start_block + exefs_blocks;
    const uint32_t romfs_start_block = exefs_end_block;
    const uint32_t romfs_blocks = static_cast<uint32_t>(romfs_section.size() / 0x200);
    const uint32_t romfs_end_block = romfs_start_block + romfs_blocks;

    std::array<uint8_t, 8> upper{};
    for (int i = 0; i < 8; ++i) upper[i] = options.section_ctr[7 - i];

    Bytes exefs_data = exefs_section;
    Bytes romfs_data = romfs_section;
    if (options.encrypt_sections) {
        CtrXorRange(options.content_key, upper, uint64_t{exefs_start_block} * 0x200, exefs_data);
        CtrXorRange(options.content_key, upper, uint64_t{romfs_start_block} * 0x200, romfs_data);
    }

    Bytes nca(0xC00, 0);
    std::memcpy(nca.data() + 0x200, "NCA3", 4);
    nca[0x204] = 0;
    nca[0x205] = options.content_type;
    nca[0x206] = 0; // key generation old
    nca[0x207] = 0; // key area key index = application
    const uint64_t total_size = 0xC00 + exefs_section.size() + (options.include_romfs ? romfs_section.size() : 0);
    WriteLe64(nca, 0x208, total_size);
    WriteLe64(nca, 0x210, program_id);
    WriteLe32(nca, 0x218, 0);
    WriteLe32(nca, 0x21C, 0x000B0000);
    nca[0x220] = 0; // key generation -> index 0

    if (options.use_rights_id) {
        for (int i = 0; i < 16; ++i) nca[0x230 + i] = static_cast<uint8_t>(0xA0 + i);
    }

    WriteLe32(nca, 0x240, exefs_start_block);
    WriteLe32(nca, 0x244, exefs_end_block);
    if (options.include_romfs) {
        WriteLe32(nca, 0x250, romfs_start_block);
        WriteLe32(nca, 0x254, romfs_end_block);
    }

    // Key area slot 2: AES-ECB encrypt of the content key with key_area_key.
    if (options.encrypt_sections && !options.use_rights_id) {
        Bytes encrypted = EcbCrypt(options.key_area_key, options.content_key, true);
        std::memcpy(nca.data() + 0x320, encrypted.data(), 16);
    }

    // ExeFS FsHeader at 0x400.
    uint8_t* exefs_fs = nca.data() + 0x400;
    WriteLe16(nca, 0x400, 2);
    exefs_fs[2] = 1; // PartitionFS
    exefs_fs[3] = 2; // HierarchicalSha256
    exefs_fs[4] = options.encrypt_sections ? 3 : 1;
    WriteLe64(nca, 0x400 + 0x30, 0);          // hash layer 0 offset
    WriteLe64(nca, 0x400 + 0x38, 0x200);      // hash layer 0 size
    WriteLe64(nca, 0x400 + 0x40, 0x200);      // PFS0 offset inside section
    WriteLe64(nca, 0x400 + 0x48, exefs.size()); // PFS0 size
    std::memcpy(nca.data() + 0x400 + 0x140, options.section_ctr.data(), 8);

    // RomFS FsHeader at 0x600.
    if (options.include_romfs) {
        uint8_t* romfs_fs = nca.data() + 0x600;
        WriteLe16(nca, 0x600, 2);
        romfs_fs[2] = 0; // RomFS
        romfs_fs[3] = 3; // HierarchicalIntegrity
        romfs_fs[4] = options.encrypt_sections ? 3 : 1;
        std::memcpy(nca.data() + 0x600 + 0x08, "IVFC", 4);
        WriteLe32(nca, 0x600 + 0x14, 6); // max layers
        WriteLe64(nca, 0x600 + 0x90, 0x200); // RomFS image offset
        WriteLe64(nca, 0x600 + 0x98, romfs_image.size());
        std::memcpy(nca.data() + 0x600 + 0x140, options.section_ctr.data(), 8);
    }

    nca.insert(nca.end(), exefs_data.begin(), exefs_data.end());
    if (options.include_romfs) nca.insert(nca.end(), romfs_data.begin(), romfs_data.end());

    if (options.encrypt_header) {
        Bytes header(nca.begin(), nca.begin() + 0xC00);
        XtsEncryptNintendo(options.header_key, header);
        std::copy(header.begin(), header.end(), nca.begin());
    }
    return nca;
}

Bytes BuildTicket(const std::array<uint8_t, 16>& rights_id, const Bytes& encrypted_title_key,
                  uint8_t title_key_type = 0) {
    Bytes out(0x140 + 0x2C0, 0);
    WriteLe32(out, 0, 0x010004); // RSA-2048 SHA-256 -> data starts at 0x140
    out[0x140 + 0x141] = title_key_type;
    std::memcpy(out.data() + 0x140 + 0x40, encrypted_title_key.data(), 16);
    std::memcpy(out.data() + 0x140 + 0x160, rights_id.data(), 16);
    return out;
}

KeySet MakeKeys() {
    KeySet keys;
    EXPECT_TRUE(keys.LoadFromText(
        "header_key = 1111111111111111111111111111111111111111111111111111111111111111\n"
        "key_area_key_application_00 = 22222222222222222222222222222222\n"
        "titlekek_00 = 44444444444444444444444444444444\n"));
    return keys;
}

// ---------------------------------------------------------------------------
// KeySet tests
// ---------------------------------------------------------------------------

TEST(KeySet, ParsesProdKeysFormat) {
    KeySet keys;
    std::string error;
    ASSERT_TRUE(keys.LoadFromText(
        "# comment line\n"
        "\n"
        "Header_Key = AABBCCDDEEFF00112233445566778899AABBCCDDEEFF00112233445566778899 \n"
        "bad_odd = ABC\n"
        "bad_chars = ZZZZ\n"
        "short = 1234\n", &error)) << error;

    EXPECT_EQ(keys.Size(), 2u);
    EXPECT_TRUE(keys.Has("header_key"));
    EXPECT_FALSE(keys.Has("missing"));
    auto header = keys.Get("HEADER_KEY");
    ASSERT_TRUE(header.has_value());
    EXPECT_EQ(header->size(), 32u);
    EXPECT_EQ((*header)[0], 0xAAu);
    EXPECT_EQ((*header)[31], 0x99u);
    auto hex = keys.GetHex("short");
    ASSERT_TRUE(hex.has_value());
    EXPECT_EQ(*hex, "1234");
}

TEST(KeySet, RejectsEmptyInput) {
    KeySet keys;
    std::string error;
    EXPECT_FALSE(keys.LoadFromText("# only comments\nnot a key\n", &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(KeySet::ParseHex("ABC").has_value());
}

// ---------------------------------------------------------------------------
// Container tests
// ---------------------------------------------------------------------------

TEST(PartitionFs, ParsesPfs0AndExtracts) {
    Bytes pfs = BuildPfs0({{"first.txt", ToBytes("hello")}, {"second.bin", ToBytes("world!")}});
    PartitionFs fs;
    std::string error;
    ASSERT_TRUE(fs.OpenMemory(pfs, 0, &error)) << error;
    EXPECT_FALSE(fs.IsHfs0());
    ASSERT_EQ(fs.Entries().size(), 2u);
    EXPECT_EQ(fs.Entries()[0].name, "first.txt");
    EXPECT_EQ(fs.Entries()[1].size, 6u);

    Bytes data;
    ASSERT_TRUE(fs.ReadFile("second.bin", data, &error)) << error;
    EXPECT_EQ(std::string(data.begin(), data.end()), "world!");

    const std::string dir = WorkPath("pfs0_extract");
    ASSERT_TRUE(fs.ExtractAll(dir, &error)) << error;
    EXPECT_EQ(ReadText(dir + "/first.txt"), "hello");
    EXPECT_EQ(ReadText(dir + "/second.bin"), "world!");
    EXPECT_FALSE(PartitionFs::IsSafeFileName("../escape"));
    EXPECT_FALSE(PartitionFs::IsSafeFileName("a/b"));
    RemoveTree("krdtl_loader_test_tmp");
}

TEST(PartitionFs, ParsesHfs0) {
    Bytes hfs = BuildHfs0({{"partition_a", ToBytes("aaa")}, {"partition_b", ToBytes("bbbb")}});
    PartitionFs fs;
    std::string error;
    ASSERT_TRUE(fs.OpenMemory(hfs, 0, &error)) << error;
    EXPECT_TRUE(fs.IsHfs0());
    ASSERT_EQ(fs.Entries().size(), 2u);
    EXPECT_EQ(fs.Entries()[0].hash_size, 0x200u);

    Bytes data;
    ASSERT_TRUE(fs.ReadFile("partition_b", data, &error)) << error;
    EXPECT_EQ(std::string(data.begin(), data.end()), "bbbb");
}

TEST(XciImage, OpensSecurePartition) {
    Bytes secure = BuildHfs0({{"program.nca", ToBytes("NCA_BYTES")}});
    const std::string path = WorkPath("test.xci");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(path, BuildXci(secure)));

    XciImage xci;
    std::string error;
    ASSERT_TRUE(xci.Open(path, &error)) << error;
    EXPECT_EQ(xci.RootOffset(), 0x200u);
    ASSERT_NE(xci.Root().Find("secure"), nullptr);
    auto partition = xci.OpenSecurePartition(&error);
    ASSERT_TRUE(partition.has_value()) << error;
    ASSERT_EQ(partition->Entries().size(), 1u);
    Bytes data;
    ASSERT_TRUE(partition->ReadFile("program.nca", data, &error)) << error;
    EXPECT_EQ(std::string(data.begin(), data.end()), "NCA_BYTES");
    RemoveTree("krdtl_loader_test_tmp");
}

// ---------------------------------------------------------------------------
// NCA tests
// ---------------------------------------------------------------------------

TEST(Nca, ParsesEncryptedHeaderAndPlaintextHeader) {
    const KeySet keys = MakeKeys();
    std::string error;

    for (bool encrypt_header : {true, false}) {
        NcaOptions options;
        options.encrypt_header = encrypt_header;
        const Bytes bytes = BuildNca(options);
        const std::string path = WorkPath(encrypt_header ? "enc.nca" : "plain.nca");
        ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
        ASSERT_TRUE(WriteBytes(path, bytes));

        NcaFile nca;
        ASSERT_TRUE(nca.Open(path, 0, bytes.size(), &keys, &error)) << error;
        EXPECT_EQ(nca.Header().magic, "NCA3");
        EXPECT_EQ(nca.Header().program_id, 0x01006B601380E000ULL);
        EXPECT_EQ(nca.Header().content_type, 0u);
        EXPECT_EQ(NcaKeyGenerationIndex(nca.Header()), 0);
        EXPECT_TRUE(nca.Sections()[0].Present());
        EXPECT_TRUE(nca.Sections()[1].Present());
        EXPECT_EQ(nca.FindSectionByFsType(1), 0);
        EXPECT_EQ(nca.FindSectionByFsType(0), 1);
    }
}

TEST(Nca, RejectsMissingOrWrongHeaderKey) {
    NcaOptions options;
    const Bytes bytes = BuildNca(options);
    const std::string path = WorkPath("enc_bad.nca");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(path, bytes));

    NcaFile nca;
    std::string error;
    EXPECT_FALSE(nca.Open(path, 0, bytes.size(), nullptr, &error));
    EXPECT_NE(error.find("encrypted"), std::string::npos);

    KeySet wrong;
    ASSERT_TRUE(wrong.LoadFromText("header_key = 9999999999999999999999999999999999999999999999999999999999999999\n"));
    EXPECT_FALSE(nca.Open(path, 0, bytes.size(), &wrong, &error));
    EXPECT_NE(error.find("decrypt"), std::string::npos);
}

TEST(Nca, ExtractsEncryptedExefsAndRomfs) {
    const KeySet keys = MakeKeys();
    NcaOptions options;
    const Bytes bytes = BuildNca(options);
    const std::string path = WorkPath("enc_full.nca");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(path, bytes));

    NcaFile nca;
    std::string error;
    ASSERT_TRUE(nca.Open(path, 0, bytes.size(), &keys, &error)) << error;
    EXPECT_TRUE(nca.HasEncryptedSections());
    EXPECT_TRUE(nca.HasContentKey());

    const std::string out = WorkPath("nca_out");
    ASSERT_TRUE(nca.ExtractExefs(keys, out + "/exefs", &error)) << error;
    EXPECT_EQ(ReadText(out + "/exefs/main"), "FAKE_MAIN_NSO");
    EXPECT_EQ(ReadText(out + "/exefs/rtld"), "FAKE_RTLD_NSO");
    Bytes npdm;
    ASSERT_TRUE(ReadBytes(out + "/exefs/main.npdm", npdm));

    ASSERT_TRUE(nca.ExtractRomfs(keys, out + "/romfs", &error)) << error;
    EXPECT_EQ(ReadText(out + "/romfs/readme.txt"), "hello romfs");
    EXPECT_EQ(ReadText(out + "/romfs/data/info.bin"), "INFO");
    RemoveTree("krdtl_loader_test_tmp");
}

TEST(Nca, ReportsMissingKeyAreaKey) {
    NcaOptions options;
    const Bytes bytes = BuildNca(options);
    const std::string path = WorkPath("enc_nokey.nca");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(path, bytes));

    KeySet keys;
    ASSERT_TRUE(keys.LoadFromText("header_key = 1111111111111111111111111111111111111111111111111111111111111111\n"));
    NcaFile nca;
    std::string error;
    ASSERT_TRUE(nca.Open(path, 0, bytes.size(), &keys, &error)) << error;
    EXPECT_FALSE(nca.HasContentKey());
    EXPECT_EQ(nca.MissingKeyName(), "key_area_key_application_00");
    EXPECT_FALSE(nca.ExtractExefs(keys, WorkPath("unused"), &error));
    EXPECT_NE(error.find("key_area_key_application_00"), std::string::npos);
    RemoveTree("krdtl_loader_test_tmp");
}

TEST(Npdm, ParsesProgramIdAndFlags) {
    const Bytes npdm = BuildNpdm(0x0400000000001000ULL);
    NpdmInfo info;
    std::string error;
    ASSERT_TRUE(ParseNpdm(npdm, info, &error)) << error;
    EXPECT_TRUE(info.valid);
    EXPECT_TRUE(info.is_64bit);
    EXPECT_EQ(info.program_id, 0x0400000000001000ULL);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(info.name.data())), "Application");
    EXPECT_FALSE(ParseNpdm(Bytes(0x80, 0), info, &error));
}

TEST(NsoEntry, DetectsEntryPointFromHeader) {
    std::vector<uint8_t> header(0x100, 0);
    std::memcpy(header.data(), "NSO0", 4);
    WriteLe32(header, 0x10, 0x100); // text file offset
    WriteLe32(header, 0x14, 0x2000); // text memory offset
    WriteLe32(header, 0x18, 0x1000); // text size

    uint64_t entry = 0;
    std::string error;
    ASSERT_TRUE(DetectNsoEntryPoint(header, entry, &error)) << error;
    EXPECT_EQ(entry, kNsoDefaultLoadBase + 0x2000ULL);

    header[0] = 'X';
    EXPECT_FALSE(DetectNsoEntryPoint(header, entry, &error));
    header[0] = 'N';
    WriteLe32(header, 0x18, 0);
    EXPECT_FALSE(DetectNsoEntryPoint(header, entry, &error));
    EXPECT_FALSE(DetectNsoEntryPoint(std::vector<uint8_t>(0x10, 0), entry, &error));

    WriteLe32(header, 0x14, 0);
    WriteLe32(header, 0x18, 0x1000);
    const std::string path = WorkPath("main");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(path, header));
    ASSERT_TRUE(DetectNsoEntryPointFromFile(path, entry, &error)) << error;
    EXPECT_EQ(entry, kNsoDefaultLoadBase);
    EXPECT_FALSE(DetectNsoEntryPointFromFile(WorkPath("missing"), entry, &error));
    RemoveTree("krdtl_loader_test_tmp");
}

// ---------------------------------------------------------------------------
// Profile tests
// ---------------------------------------------------------------------------

TEST(GameProfile, ParsesJsonFields) {
    const std::string json = R"({
        "title_id": "0400000000001000",
        "title_name": "Test Switch 2 Game",
        "platform": "switch2",
        "region": "EUR",
        "graphics": "ampere",
        "entry_point": "0x12345678",
        "modules": ["main", "rtld", "subsdk0", "subsdk1"],
        "patches": {"skip_intro": "true"}
    })";
    GameProfile profile;
    std::string error;
    ASSERT_TRUE(GameProfile::FromJsonText(json, profile, &error)) << error;
    EXPECT_EQ(profile.title_id, "0400000000001000");
    EXPECT_EQ(profile.title_name, "Test Switch 2 Game");
    EXPECT_EQ(profile.platform, GamePlatform::Switch2);
    EXPECT_EQ(profile.PlatformName(), "switch2");
    EXPECT_EQ(profile.graphics, GraphicsBackend::AmpereNvn2);
    EXPECT_EQ(profile.GraphicsName(), "ampere");
    EXPECT_EQ(profile.region, "EUR");
    EXPECT_EQ(profile.entry_point, 0x12345678ULL);
    EXPECT_EQ(profile.modules.size(), 4u);
    EXPECT_EQ(profile.patches.at("skip_intro"), "true");
}

TEST(GameProfile, RejectsInvalidProfiles) {
    GameProfile profile;
    std::string error;
    EXPECT_FALSE(GameProfile::FromJsonText("{}", profile, &error));
    EXPECT_FALSE(GameProfile::FromJsonText(
        R"({"title_id": "1234", "entry_point": "0x1000", "modules": ["main"]})", profile, &error));
    EXPECT_FALSE(GameProfile::FromJsonText(
        R"({"title_id": "01006b601380e000", "entry_point": "0x1000", "modules": ["rtld"]})",
        profile, &error));
    EXPECT_FALSE(GameProfile::FromJsonText(
        R"({"title_id": "01006b601380e000", "entry_point": "0x1000", "platform": "switch3", "modules": ["main"]})",
        profile, &error));
    EXPECT_FALSE(GameProfile::FromJsonText(
        R"({"title_id": "01006b601380e000", "entry_point": "0x1000", "modules": ["../main"]})",
        profile, &error));
}

TEST(GameProfile, EntryPointIsOptional) {
    GameProfile profile;
    std::string error;
    ASSERT_TRUE(GameProfile::FromJsonText(
        R"({"title_id": "01006b601380e000", "modules": ["main"]})", profile, &error)) << error;
    EXPECT_EQ(profile.entry_point, 0u);
}

TEST(GameProfile, DefaultKrtdlIsValid) {
    const GameProfile profile = GameProfile::DefaultKrtdl();
    std::string error;
    EXPECT_TRUE(profile.Validate(&error)) << error;
    EXPECT_EQ(profile.title_id, "01006b601380e000");
    EXPECT_EQ(profile.title_name, "Kirby's Return to Dream Land Deluxe");
    EXPECT_EQ(profile.platform, GamePlatform::Switch1);
    EXPECT_EQ(profile.graphics, GraphicsBackend::MaxwellNvn);
    EXPECT_EQ(profile.entry_point, 0u);
    ASSERT_EQ(profile.modules.size(), 4u);
    EXPECT_EQ(profile.modules[0], "main");
}

// ---------------------------------------------------------------------------
// GameLoader tests
// ---------------------------------------------------------------------------

GameProfile MakeProfile(uint64_t title_id, const std::string& title_id_hex,
                        const std::vector<std::string>& modules) {
    GameProfile profile;
    profile.title_id = title_id_hex;
    profile.title_name = "Synthetic Test Game";
    profile.platform = GamePlatform::Switch2;
    profile.graphics = GraphicsBackend::AmpereNvn2;
    profile.modules = modules;
    profile.entry_point = 0x1000;
    (void)title_id;
    return profile;
}

TEST(GameLoader, LoadsExtractedDirectory) {
    const std::string root = WorkPath("dir_game");
    ASSERT_TRUE(MakeDirs(root + "/ExeFS"));
    ASSERT_TRUE(MakeDirs(root + "/RomFS/shader"));
    const uint64_t title_id = 0x0400000000001000ULL;
    ASSERT_TRUE(WriteText(root + "/ExeFS/main", "FAKE_MAIN"));
    ASSERT_TRUE(WriteBytes(root + "/ExeFS/main.npdm", BuildNpdm(title_id)));
    ASSERT_TRUE(WriteText(root + "/ExeFS/rtld", "FAKE_RTLD"));
    ASSERT_TRUE(WriteText(root + "/RomFS/shader/test.txt", "shader"));

    const GameProfile profile = MakeProfile(title_id, "0400000000001000", {"main", "rtld", "sdk"});
    GameLoader loader(nullptr);
    LoadedGame loaded;
    std::string error;
    ASSERT_TRUE(loader.Load(root, profile, "", loaded, &error)) << error;
    EXPECT_EQ(loaded.detected_title_id, title_id);
    EXPECT_EQ(loaded.detected_title_id_hex, "0400000000001000");
    EXPECT_EQ(loaded.module_files.size(), 2u);
    ASSERT_EQ(loaded.missing_modules.size(), 1u);
    EXPECT_EQ(loaded.missing_modules[0], "sdk");
    EXPECT_NE(loaded.exefs_dir.find("ExeFS"), std::string::npos);
    EXPECT_NE(loaded.romfs_dir.find("RomFS"), std::string::npos);
    EXPECT_FALSE(loaded.from_package);

    GameProfile wrong = profile;
    wrong.title_id = "01006b601380e000";
    EXPECT_FALSE(loader.Load(root, wrong, "", loaded, &error));
    EXPECT_NE(error.find("does not match"), std::string::npos);
    RemoveTree("krdtl_loader_test_tmp");
}

TEST(GameLoader, LoadsNspPackageWithTicket) {
    const uint64_t title_id = 0x0400000000001000ULL;
    const GameProfile profile = MakeProfile(title_id, "0400000000001000", {"main", "rtld", "sdk"});

    NcaOptions options;
    options.program_id = title_id;
    options.use_rights_id = true;
    options.content_key = Bytes(16, 0x77);
    options.encrypt_header = true;
    options.encrypt_sections = true;
    const Bytes program_nca = BuildNca(options);

    NcaOptions meta_options;
    meta_options.program_id = title_id;
    meta_options.content_type = 1;
    meta_options.include_romfs = false;
    meta_options.use_rights_id = true;
    const Bytes meta_nca = BuildNca(meta_options);

    std::array<uint8_t, 16> rights_id{};
    for (int i = 0; i < 16; ++i) rights_id[i] = static_cast<uint8_t>(0xA0 + i);
    const Bytes titlekek(16, 0x44);
    const Bytes encrypted_title_key = EcbCrypt(titlekek, options.content_key, true);
    const Bytes ticket = BuildTicket(rights_id, encrypted_title_key);

    const std::string path = WorkPath("game.nsp");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(path, BuildPfs0({
        {"rights.tik", ticket},
        {"program.nca", program_nca},
        {"meta.nca", meta_nca},
        {"readme.txt", ToBytes("not an nca")},
    })));

    EXPECT_EQ(GameLoader::DetectSourceKind(path), GameSourceKind::Nsp);

    const KeySet keys = MakeKeys();
    GameLoader loader(&keys);
    LoadedGame loaded;
    std::string error;
    const std::string work = WorkPath("nsp_work");
    ASSERT_TRUE(loader.Load(path, profile, work, loaded, &error)) << error;
    EXPECT_TRUE(loaded.from_package);
    EXPECT_EQ(loaded.detected_title_id, title_id);
    EXPECT_EQ(loaded.detected_title_id_hex, "0400000000001000");
    EXPECT_EQ(ReadText(loaded.exefs_dir + "/main"), "FAKE_MAIN_NSO");
    EXPECT_EQ(ReadText(loaded.exefs_dir + "/rtld"), "FAKE_RTLD_NSO");
    EXPECT_EQ(ReadText(loaded.romfs_dir + "/readme.txt"), "hello romfs");
    EXPECT_EQ(ReadText(loaded.romfs_dir + "/data/info.bin"), "INFO");

    // Wrong profile title id must fail.
    GameProfile wrong = profile;
    wrong.title_id = "01006b601380e000";
    EXPECT_FALSE(loader.Load(path, wrong, WorkPath("nsp_wrong"), loaded, &error));
    EXPECT_NE(error.find("not found in package"), std::string::npos);

    // Missing titlekek must fail with the key name in the message.
    KeySet no_titlekek;
    ASSERT_TRUE(no_titlekek.LoadFromText(
        "header_key = 1111111111111111111111111111111111111111111111111111111111111111\n"
        "key_area_key_application_00 = 22222222222222222222222222222222\n"));
    GameLoader loader2(&no_titlekek);
    EXPECT_FALSE(loader2.Load(path, profile, WorkPath("nsp_nokey"), loaded, &error));
    EXPECT_NE(error.find("titlekek_00"), std::string::npos);
    RemoveTree("krdtl_loader_test_tmp");
}

TEST(GameLoader, LoadsXciPackageWithKeyArea) {
    const uint64_t title_id = 0x01006B601380E000ULL;
    const GameProfile profile = MakeProfile(title_id, "01006b601380e000", {"main", "rtld"});

    NcaOptions options;
    options.program_id = title_id;
    options.use_rights_id = false;
    const Bytes program_nca = BuildNca(options);

    const std::string path = WorkPath("game.xci");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(path, BuildXci(BuildHfs0({{"program.nca", program_nca}}))));

    EXPECT_EQ(GameLoader::DetectSourceKind(path), GameSourceKind::Xci);

    const KeySet keys = MakeKeys();
    GameLoader loader(&keys);
    LoadedGame loaded;
    std::string error;
    ASSERT_TRUE(loader.Load(path, profile, WorkPath("xci_work"), loaded, &error)) << error;
    EXPECT_TRUE(loaded.from_package);
    EXPECT_EQ(loaded.detected_title_id, title_id);
    EXPECT_EQ(ReadText(loaded.exefs_dir + "/main"), "FAKE_MAIN_NSO");
    EXPECT_EQ(ReadText(loaded.romfs_dir + "/readme.txt"), "hello romfs");
    RemoveTree("krdtl_loader_test_tmp");
}

TEST(GameLoader, RejectsUnknownAndMissingSources) {
    GameLoader loader(nullptr);
    GameProfile profile = GameProfile::DefaultKrtdl();
    LoadedGame loaded;
    std::string error;
    EXPECT_FALSE(loader.Load(WorkPath("does_not_exist"), profile, "", loaded, &error));
    EXPECT_NE(error.find("unrecognized"), std::string::npos);

    const std::string junk = WorkPath("junk.bin");
    ASSERT_TRUE(MakeDirs("krdtl_loader_test_tmp"));
    ASSERT_TRUE(WriteBytes(junk, ToBytes("not a game file")));
    EXPECT_FALSE(loader.Load(junk, profile, "", loaded, &error));
    RemoveTree("krdtl_loader_test_tmp");
}

} // namespace
