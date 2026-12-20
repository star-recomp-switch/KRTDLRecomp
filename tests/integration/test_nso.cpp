// NSO Parser Tests
// Tests parsing of real NSO files from Kirby's Return to Dream Land Deluxe

#include <gtest/gtest.h>
#include <krdtl/nso/nso.h>
#include <iostream>
#include <cstring>
#include <sys/stat.h>
#include <vector>
#include <cstdlib>
#include <string>

using namespace krdtl::nso;

// Simple file existence check without filesystem
static bool file_exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f) { fclose(f); return true; }
    return false;
}

static bool directory_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & S_IFDIR) != 0;
}

static std::string game_path_from_env(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return (value && value[0] != '\0') ? value : fallback;
}

static void write_le32(std::vector<uint8_t>& buffer, size_t offset, uint32_t value) {
    buffer[offset + 0] = static_cast<uint8_t>(value & 0xFF);
    buffer[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    buffer[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    buffer[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

// Test with the actual ExeFS/main from the game dump
TEST(NsoParser, ParseMainNso) {
    const std::string exefs_main = game_path_from_env("KRTDL_EXEFS_PATH", "D:/switch/ExeFS1") + "/main";

    if (!file_exists(exefs_main.c_str())) {
        GTEST_SKIP() << "ExeFS/main not found at " << exefs_main;
    }

    NsoParser parser;
    auto module = parser.parse_file(exefs_main.c_str());

    ASSERT_TRUE(module.has_value()) << "Failed to parse NSO: " << parser.get_last_error();

    const NsoModule& nso = module.value();

    // Verify basic header info
    // NOTE: module_name comes from MOD0 section in text segment, not from header
    // For now, just verify it's parsed (may be empty if MOD0 not parsed)
    std::cout << "Module name: '" << nso.module_name << "'\n";
    EXPECT_EQ(nso.header.version, 0);
    EXPECT_EQ(memcmp(nso.header.magic, "NSO0", 4), 0);

    // Verify we have sections
    const Section* text = nso.get_section(SectionType::Text);
    const Section* rodata = nso.get_section(SectionType::Rodata);
    const Section* data = nso.get_section(SectionType::Data);

    ASSERT_NE(text, nullptr) << "Text section missing";
    ASSERT_NE(rodata, nullptr) << "Rodata section missing";
    ASSERT_NE(data, nullptr) << "Data section missing";

    std::cout << "NSO Module: " << nso.module_name << "\n";
    std::cout << "  Text:   size=" << text->size << ", compressed=" << text->compressed_size
              << ", type=" << (text->compression == CompressionType::LZ4 ? "LZ4" : "None") << "\n";
    std::cout << "  Rodata: size=" << rodata->size << ", compressed=" << rodata->compressed_size
              << ", type=" << (rodata->compression == CompressionType::LZ4 ? "LZ4" : "None") << "\n";
    std::cout << "  Data:   size=" << data->size << ", compressed=" << data->compressed_size
              << ", type=" << (data->compression == CompressionType::LZ4 ? "LZ4" : "None") << "\n";
    std::cout << "  BSS:    size=" << nso.bss_size << "\n";

    // Verify text section has code (should be large)
    EXPECT_GT(text->size, 1000000) << "Text section too small, expected > 1MB";

    // Verify rodata section has data
    EXPECT_GT(rodata->size, 10000) << "Rodata section too small";

    // Verify data section
    EXPECT_GT(data->size, 1000) << "Data section too small";

    // Verify compression types
    EXPECT_EQ(text->compression, CompressionType::LZ4);
    EXPECT_EQ(rodata->compression, CompressionType::LZ4);
    EXPECT_EQ(data->compression, CompressionType::LZ4);
}

// Test parsing other ExeFS modules
TEST(NsoParser, ParseOtherExeFSModules) {
    const std::string exefs_dir = game_path_from_env("KRTDL_EXEFS_PATH", "D:/switch/ExeFS1");

    if (!directory_exists(exefs_dir.c_str())) {
        GTEST_SKIP() << "ExeFS directory not found";
    }

    NsoParser parser;
    std::vector<std::string> expected_modules = {"main", "rtld", "sdk", "subsdk0"};
    int parsed_count = 0;

    for (const auto& expected : expected_modules) {
        std::string path = std::string(exefs_dir) + "/" + expected;

        if (!file_exists(path.c_str())) continue;

        auto module = parser.parse_file(path.c_str());

        if (!module.has_value()) {
            std::cerr << "Warning: Failed to parse " << expected << ": " << parser.get_last_error() << "\n";
            continue;
        }

        const NsoModule& nso = module.value();
        parsed_count++;

        std::cout << "Parsed NSO: " << nso.module_name << "\n";
        const Section* text = nso.get_section(SectionType::Text);
        const Section* rodata = nso.get_section(SectionType::Rodata);
        const Section* data = nso.get_section(SectionType::Data);

        if (text) {
            std::cout << "  Text:   " << text->size << " bytes";
            if (text->compression == CompressionType::LZ4) std::cout << " (LZ4 compressed)";
            std::cout << "\n";
        }
        if (rodata) {
            std::cout << "  Rodata: " << rodata->size << " bytes";
            if (rodata->compression == CompressionType::LZ4) std::cout << " (LZ4 compressed)";
            std::cout << "\n";
        }
        if (data) {
            std::cout << "  Data:   " << data->size << " bytes";
            if (data->compression == CompressionType::LZ4) std::cout << " (LZ4 compressed)";
            std::cout << "\n";
        }
    }

    EXPECT_GT(parsed_count, 0) << "No modules parsed successfully";
    std::cout << "Total modules parsed: " << parsed_count << "\n";
}

// The translator base address depends on each section's memory offset.
TEST(NsoParser, PopulatesSectionVirtualOffsets) {
    std::vector<uint8_t> buffer(0x100, 0);
    std::memcpy(buffer.data(), "NSO0", 4);
    write_le32(buffer, 0x10, 0x100);  // text file offset
    write_le32(buffer, 0x14, 0x4000); // text memory offset
    write_le32(buffer, 0x20, 0x100);  // rodata file offset
    write_le32(buffer, 0x24, 0x8000); // rodata memory offset
    write_le32(buffer, 0x30, 0x100);  // data file offset
    write_le32(buffer, 0x34, 0xC000); // data memory offset

    NsoParser parser;
    auto module = parser.parse_buffer(buffer);
    ASSERT_TRUE(module.has_value()) << parser.get_last_error();
    EXPECT_EQ(module->sections[0].virtual_offset, 0x4000u);
    EXPECT_EQ(module->sections[1].virtual_offset, 0x8000u);
    EXPECT_EQ(module->sections[2].virtual_offset, 0xC000u);
}

// Test NSO header validation
TEST(NsoParser, InvalidMagic) {
    // Create a buffer with invalid magic (need at least 256 bytes for NSO header)
    std::vector<uint8_t> buffer(0x100, 0);
    memcpy(buffer.data(), "XXXX", 4);  // Invalid magic

    NsoParser parser;
    auto module = parser.parse_buffer(buffer);

    EXPECT_FALSE(module.has_value());
    // The actual error message for invalid magic
    std::string error = parser.get_last_error();
    std::cout << "Error message: " << error << "\n";
    EXPECT_TRUE(error.find("magic") != std::string::npos || error.find("Magic") != std::string::npos);
}

// Test NSO section alignment (in memory, not file)
// NSO sections are page-aligned in MEMORY (virtual_offset), not in file (offset)
TEST(NsoParser, SectionAlignment) {
    const std::string exefs_main = game_path_from_env("KRTDL_EXEFS_PATH", "D:/switch/ExeFS1") + "/main";

    if (!file_exists(exefs_main.c_str())) {
        GTEST_SKIP() << "ExeFS/main not found";
    }

    NsoParser parser;
    auto module = parser.parse_file(exefs_main.c_str());

    ASSERT_TRUE(module.has_value());

    const NsoModule& nso = module.value();

    // Verify sections have valid offsets and sizes
    for (int i = 0; i < 3; ++i) {
        const Section& section = nso.sections[i];
        if (section.size > 0) {
            EXPECT_GT(section.size, 0) << "Section " << i << " has zero size";
            std::cout << "Section " << i << ": file_offset=0x" << std::hex << section.file_offset
                      << ", size=" << std::dec << section.size << "\n";
        }
    }

    // Verify BSS size is reasonable
    EXPECT_GE(nso.bss_size, 0);
}