// Focused runtime tests: guest memory mapping and generated-function dispatch.
// Synthetic NSO fixtures are built in memory; no game files are used.

#include <gtest/gtest.h>

#include "krdtl/runtime.h"

#include <openssl/sha.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint64_t kModuleABase = 0x7100000000ULL;
constexpr uint64_t kModuleBBase = 0x7100200000ULL;  // 2 MiB above module A
constexpr uint64_t kReaderBase = 0x7100400000ULL;
constexpr uint64_t kGuestDataAddress = 0x7200000000ULL;

int g_calls_a = 0;
int g_calls_b = 0;
int g_calls_reader = 0;

void HandlerA(GuestContext* ctx) {
    ++g_calls_a;
    ctx->x[0] = 0x1111;
}

void HandlerB(GuestContext* ctx) {
    ++g_calls_b;
    ctx->x[0] = 0x2222;
}

void ReaderHandler(GuestContext* ctx) {
    ++g_calls_reader;
    const uint64_t* value = static_cast<const uint64_t*>(
        kr::sr_rt_guest_to_host(ctx, ctx->x[0], sizeof(uint64_t), 0));
    if (value != nullptr) ctx->x[1] = *value;
}

void CallerHandler(GuestContext* ctx) {
    kr::sr_rt_call(ctx, kReaderBase);
    ctx->x[2] = 0x3333;
}

void WriteLe32(Bytes& buffer, size_t offset, uint32_t value) {
    buffer[offset + 0] = static_cast<uint8_t>(value & 0xFF);
    buffer[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    buffer[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    buffer[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

std::string TestDir() {
    return "krdtl_runtime_test_tmp";
}

void RemoveTestFixture() {
    const std::string dir = TestDir();
    std::remove((dir + "/main").c_str());
#ifdef _WIN32
    _rmdir(dir.c_str());
#else
    rmdir(dir.c_str());
#endif
}

bool CreateTestDir() {
    RemoveTestFixture();
#ifdef _WIN32
    return _mkdir(TestDir().c_str()) == 0;
#else
    return mkdir(TestDir().c_str(), 0755) == 0;
#endif
}

bool WriteBytes(const std::string& path, const Bytes& data) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const size_t written = std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return written == data.size();
}

// Minimal uncompressed NSO0 with text, rodata, data and BSS. NsoParser expects
// the text hash at 0xA0 and the rodata hash at 0xC0.
Bytes BuildSyntheticNso(const Bytes& text, const Bytes& rodata,
                        const Bytes& data, uint32_t bss_size) {
    constexpr uint32_t kTextMemOffset = 0x0000;
    constexpr uint32_t kRodataMemOffset = 0x1000;
    constexpr uint32_t kDataMemOffset = 0x2000;
    const uint32_t text_file_offset = 0x100;
    const uint32_t rodata_file_offset =
        text_file_offset + static_cast<uint32_t>(text.size());
    const uint32_t data_file_offset =
        rodata_file_offset + static_cast<uint32_t>(rodata.size());

    Bytes out(data_file_offset + data.size(), 0);
    std::memcpy(out.data(), "NSO0", 4);
    WriteLe32(out, 0x3C, bss_size);

    const struct {
        uint32_t file_offset;
        uint32_t mem_offset;
        uint32_t size;
    } sections[3] = {
        {text_file_offset, kTextMemOffset, static_cast<uint32_t>(text.size())},
        {rodata_file_offset, kRodataMemOffset, static_cast<uint32_t>(rodata.size())},
        {data_file_offset, kDataMemOffset, static_cast<uint32_t>(data.size())},
    };
    for (int i = 0; i < 3; ++i) {
        const size_t hdr = 0x10 + static_cast<size_t>(i) * 0x10;
        WriteLe32(out, hdr + 0, sections[i].file_offset);
        WriteLe32(out, hdr + 4, sections[i].mem_offset);
        WriteLe32(out, hdr + 8, sections[i].size);
        WriteLe32(out, 0x60 + static_cast<size_t>(i) * 4, sections[i].size);
    }

    SHA256(text.data(), text.size(), out.data() + 0xA0);
    SHA256(rodata.data(), rodata.size(), out.data() + 0xC0);
    std::memcpy(out.data() + text_file_offset, text.data(), text.size());
    std::memcpy(out.data() + rodata_file_offset, rodata.data(), rodata.size());
    std::memcpy(out.data() + data_file_offset, data.data(), data.size());
    return out;
}

class RuntimeTest : public ::testing::Test {
protected:
    void SetUp() override {
        g_calls_a = 0;
        g_calls_b = 0;
        g_calls_reader = 0;
        sr_guest_memory_clear();
    }
    void TearDown() override {
        sr_guest_memory_clear();
        RemoveTestFixture();
    }
};

} // namespace

TEST_F(RuntimeTest, GuestMappingReadsWritesAndBounds) {
    uint8_t buffer[16] = {0};
    for (size_t i = 0; i < sizeof(buffer); ++i) {
        buffer[i] = static_cast<uint8_t>(i + 1);
    }
    constexpr uint64_t kGuestBase = 0x1000300000ULL;
    ASSERT_TRUE(sr_guest_memory_map(kGuestBase, buffer, sizeof(buffer), 1));

    uint8_t* host = static_cast<uint8_t*>(
        kr::sr_rt_guest_to_host(nullptr, kGuestBase, sizeof(buffer), 0));
    ASSERT_EQ(host, buffer);
    EXPECT_EQ(host[0], 1);
    EXPECT_EQ(host[15], 16);

    uint8_t* writable = static_cast<uint8_t*>(
        kr::sr_rt_guest_to_host(nullptr, kGuestBase + 8, 4, 1));
    ASSERT_EQ(writable, buffer + 8);
    writable[0] = 0xAA;
    EXPECT_EQ(buffer[8], 0xAA);

    // Last valid byte works; one past the end and size wrap do not.
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase + 15, 1, 0), buffer + 15);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase + 16, 1, 0), nullptr);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase, 17, 0), nullptr);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase - 1, 1, 0), nullptr);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase + 8, 9, 0), nullptr);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, UINT64_MAX - 1, 8, 0), nullptr);
}

TEST_F(RuntimeTest, GuestMappingReadOnlyRejectsWrites) {
    uint8_t buffer[4] = {0x01, 0x02, 0x03, 0x04};
    constexpr uint64_t kGuestBase = 0x1000400000ULL;
    ASSERT_TRUE(sr_guest_memory_map(kGuestBase, buffer, sizeof(buffer), 0));

    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase, sizeof(buffer), 0), buffer);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase, sizeof(buffer), 1), nullptr);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase + 3, 1, 0), buffer + 3);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kGuestBase + 3, 1, 1), nullptr);
}

TEST_F(RuntimeTest, GuestMappingRejectsInvalidAndClears) {
    uint8_t buffer[8] = {0};
    EXPECT_FALSE(sr_guest_memory_map(0x1000500000ULL, nullptr, 8, 1));
    EXPECT_FALSE(sr_guest_memory_map(0x1000500000ULL, buffer, 0, 1));
    EXPECT_FALSE(sr_guest_memory_map(UINT64_MAX - 3, buffer, 8, 1));

    ASSERT_TRUE(sr_guest_memory_map(0x1000500000ULL, buffer, sizeof(buffer), 1));
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, 0x1000500000ULL, 1, 0), buffer);
    sr_guest_memory_clear();
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, 0x1000500000ULL, 1, 0), nullptr);
}

TEST_F(RuntimeTest, NsoFileMapsSegmentsAndBssAtLoadBase) {
    ASSERT_TRUE(CreateTestDir());
    const Bytes text = {0x1f, 0x20, 0x03, 0xd5, 0xc0, 0x03, 0x5f, 0xd6};
    const Bytes rodata = {0xde, 0xad, 0xbe, 0xef};
    const Bytes data = {0x11, 0x22, 0x33, 0x44};
    constexpr uint32_t kBssSize = 0x20;
    const Bytes nso = BuildSyntheticNso(text, rodata, data, kBssSize);
    const std::string main_path = TestDir() + "/main";
    ASSERT_TRUE(WriteBytes(main_path, nso));

    // Passing the ExeFS directory resolves "<dir>/main".
    uint64_t entry = 0;
    constexpr uint64_t kLoadBase = 0x7100000000ULL;
    ASSERT_TRUE(sr_rt_map_nso_file(TestDir().c_str(), kLoadBase, &entry));
    EXPECT_EQ(entry, kLoadBase);  // synthetic text memory offset is 0

    const uint8_t* text_host = static_cast<const uint8_t*>(
        kr::sr_rt_guest_to_host(nullptr, entry, text.size(), 0));
    ASSERT_NE(text_host, nullptr);
    EXPECT_EQ(std::memcmp(text_host, text.data(), text.size()), 0);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, entry, text.size(), 1), nullptr);

    const uint8_t* rodata_host = static_cast<const uint8_t*>(
        kr::sr_rt_guest_to_host(nullptr, kLoadBase + 0x1000, rodata.size(), 0));
    ASSERT_NE(rodata_host, nullptr);
    EXPECT_EQ(std::memcmp(rodata_host, rodata.data(), rodata.size()), 0);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kLoadBase + 0x1000, rodata.size(), 1),
              nullptr);

    uint8_t* data_host = static_cast<uint8_t*>(
        kr::sr_rt_guest_to_host(nullptr, kLoadBase + 0x2000, data.size(), 1));
    ASSERT_NE(data_host, nullptr);
    EXPECT_EQ(std::memcmp(data_host, data.data(), data.size()), 0);
    data_host[0] = 0x99;

    uint8_t* bss_host = static_cast<uint8_t*>(
        kr::sr_rt_guest_to_host(nullptr, kLoadBase + 0x2000 + data.size(),
                            kBssSize, 1));
    ASSERT_NE(bss_host, nullptr);
    for (uint32_t i = 0; i < kBssSize; ++i) {
        EXPECT_EQ(bss_host[i], 0);
    }
    bss_host[kBssSize - 1] = 0x77;
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kLoadBase + 0x2000 + data.size() + kBssSize,
                                  1, 0),
              nullptr);

    // A second module uses a different load base and gets separate memory.
    constexpr uint64_t kSecondBase = 0x7100800000ULL;
    uint64_t second_entry = 0;
    ASSERT_TRUE(sr_rt_map_nso_file(main_path.c_str(), kSecondBase, &second_entry));
    EXPECT_EQ(second_entry, kSecondBase);
    EXPECT_NE(second_entry, entry);
    uint8_t* second_data = static_cast<uint8_t*>(
        kr::sr_rt_guest_to_host(nullptr, kSecondBase + 0x2000, data.size(), 1));
    ASSERT_NE(second_data, nullptr);
    ASSERT_NE(second_data, data_host);
    EXPECT_EQ(second_data[0], data[0]);
    second_data[0] = 0x55;
    EXPECT_EQ(data_host[0], 0x99);

    EXPECT_FALSE(sr_rt_map_nso_file(TestDir().c_str(), kLoadBase, nullptr));

    sr_guest_memory_clear();
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, entry, 4, 0), nullptr);
    EXPECT_EQ(kr::sr_rt_guest_to_host(nullptr, kSecondBase, 4, 0), nullptr);
}

TEST_F(RuntimeTest, DispatchCallsRegisteredAddressesWithoutCollision) {
    sr_rt_register_function(kModuleABase, HandlerA);
    sr_rt_register_function(kModuleBBase, HandlerB);

    GuestContext ctx{};
    kr::sr_cpu_init(&ctx);
    kr::sr_rt_call(&ctx, kModuleABase);
    EXPECT_EQ(g_calls_a, 1);
    EXPECT_EQ(g_calls_b, 0);
    EXPECT_EQ(ctx.x[0], 0x1111u);
    EXPECT_EQ(ctx.pc, kModuleABase);

    kr::sr_rt_call(&ctx, kModuleBBase);
    EXPECT_EQ(g_calls_a, 1);
    EXPECT_EQ(g_calls_b, 1);
    EXPECT_EQ(ctx.x[0], 0x2222u);
    EXPECT_EQ(ctx.pc, kModuleBBase);
}

TEST_F(RuntimeTest, DispatchUnregisteredTargetRecordsState) {
    sr_rt_register_function(kModuleABase, HandlerA);

    GuestContext ctx{};
    kr::sr_cpu_init(&ctx);
    ctx.pc = 0x1000;
    constexpr uint64_t kMissing = 0x7100DEAD00ULL;
    kr::sr_rt_call(&ctx, kMissing);
    EXPECT_EQ(g_calls_a, 0);
    EXPECT_EQ(ctx.pc, kMissing);
    EXPECT_EQ(ctx.x[30], 0x1004u);
}

TEST_F(RuntimeTest, DispatchCpuExecuteUsesRegistry) {
    sr_rt_register_function(kModuleABase, HandlerA);
    sr_rt_register_function(0x7100500000ULL, nullptr);

    GuestContext ctx{};
    EXPECT_EQ(kr::sr_cpu_execute(&ctx, nullptr, kModuleABase), 0u);
    EXPECT_EQ(g_calls_a, 1);
    EXPECT_EQ(ctx.pc, kModuleABase);

    constexpr uint64_t kMissing = 0x7100BEEF00ULL;
    EXPECT_EQ(kr::sr_cpu_execute(&ctx, nullptr, kMissing), 1u);
    EXPECT_EQ(ctx.pc, kMissing);
    EXPECT_EQ(kr::sr_cpu_execute(&ctx, nullptr, 0x7100500000ULL), 1u);
}

TEST_F(RuntimeTest, DispatchNestedCallReadsGuestMemory) {
    uint64_t guest_value = 0x1122334455667788ULL;
    ASSERT_TRUE(sr_guest_memory_map(kGuestDataAddress, &guest_value,
                                    sizeof(guest_value), 0));
    sr_rt_register_function(kModuleABase, CallerHandler);
    sr_rt_register_function(kReaderBase, ReaderHandler);

    GuestContext ctx{};
    kr::sr_cpu_init(&ctx);
    ctx.x[0] = kGuestDataAddress;
    ASSERT_EQ(kr::sr_cpu_execute(&ctx, nullptr, kModuleABase), 0u);
    EXPECT_EQ(g_calls_reader, 1);
    EXPECT_EQ(ctx.x[1], guest_value);
    EXPECT_EQ(ctx.x[2], 0x3333u);
}
