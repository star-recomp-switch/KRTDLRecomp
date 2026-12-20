// HLE Service Manager Tests

#include <gtest/gtest.h>
#include <krdtl/hle/service.h>
#include <krdtl/runtime.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <thread>

using namespace kr::hle;
using namespace kr;

namespace {

constexpr const char* kDefaultExefsPath = "D:/switch/ExeFS1";
constexpr const char* kDefaultRomfsPath = "D:/switch/RomFS";

std::string GetEnvOr(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return (value && value[0] != '\0') ? value : fallback;
}

std::string GetExefsPath() { return GetEnvOr("KRTDL_EXEFS_PATH", kDefaultExefsPath); }
std::string GetRomfsPath() { return GetEnvOr("KRTDL_ROMFS_PATH", kDefaultRomfsPath); }

void SetGamePaths() {
    const std::string exefs = GetExefsPath();
    const std::string romfs = GetRomfsPath();
#ifdef _WIN32
    _putenv_s("KRTDL_EXEFS_PATH", exefs.c_str());
    _putenv_s("KRTDL_ROMFS_PATH", romfs.c_str());
#else
    setenv("KRTDL_EXEFS_PATH", exefs.c_str(), 1);
    setenv("KRTDL_ROMFS_PATH", romfs.c_str(), 1);
#endif
}

void ResetBuiltinServices() {
    ServiceManager& sm = ServiceManager::instance();
    for (const char* name : {"sm:", "fs:", "am:", "hid:", "time:", "set:", "nvn:", "savedata:"}) {
        sm.unregister_service(name);
    }
}

bool CreateBuiltinServices() {
    ResetBuiltinServices();
    ServiceManager& sm = ServiceManager::instance();
    return ServiceFactory::create_builtin_services(sm) == Result::Success;
}

uint64_t HostFileSize(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return 0;
    std::streampos pos = file.tellg();
    return pos > 0 ? static_cast<uint64_t>(pos) : 0;
}

bool HostDirectoryExists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFDIR) != 0;
}

} // namespace

TEST(HleServiceManager, CreateAndGetServices) {
    ASSERT_TRUE(CreateBuiltinServices());
    ServiceManager& sm = ServiceManager::instance();

    // Test getting services (core services that are always available)
    IService* sm_service = sm.get_service("sm:");
    EXPECT_NE(sm_service, nullptr);
    EXPECT_STREQ(sm_service->get_name(), "sm:");

    IService* fs_service = sm.get_service("fs:");
    EXPECT_NE(fs_service, nullptr);
    EXPECT_STREQ(fs_service->get_name(), "fs:");

    IService* am_service = sm.get_service("am:");
    EXPECT_NE(am_service, nullptr);
    EXPECT_STREQ(am_service->get_name(), "am:");

    IService* hid_service = sm.get_service("hid:");
    EXPECT_NE(hid_service, nullptr);
    EXPECT_STREQ(hid_service->get_name(), "hid:");

    IService* time_service = sm.get_service("time:");
    EXPECT_NE(time_service, nullptr);
    EXPECT_STREQ(time_service->get_name(), "time:");

    IService* set_service = sm.get_service("set:");
    EXPECT_NE(set_service, nullptr);
    EXPECT_STREQ(set_service->get_name(), "set:");

    // Audio services (audren:, audout:, hwopus:) are disabled for SDL2 compatibility
    IService* audren_service = sm.get_service("audren:");
    EXPECT_EQ(audren_service, nullptr);
    IService* audout_service = sm.get_service("audout:");
    EXPECT_EQ(audout_service, nullptr);
    IService* hwopus_service = sm.get_service("hwopus:");
    EXPECT_EQ(hwopus_service, nullptr);

    IService* nvn_service = sm.get_service("nvn:");
    EXPECT_NE(nvn_service, nullptr);
    EXPECT_STREQ(nvn_service->get_name(), "nvn:");

    // Test getting non-existent service
    IService* missing = sm.get_service("missing:");
    EXPECT_EQ(missing, nullptr);
}

TEST(HleServiceManager, SessionCreation) {
    ASSERT_TRUE(CreateBuiltinServices());
    ServiceManager& sm = ServiceManager::instance();

    // Create session for sm:
    Session* session = sm.create_session("sm:");
    EXPECT_NE(session, nullptr);
    EXPECT_STREQ(session->service->get_name(), "sm:");

    // Create session for fs:
    Session* fs_session = sm.create_session("fs:");
    EXPECT_NE(fs_session, nullptr);
    EXPECT_STREQ(fs_session->service->get_name(), "fs:");

    // Test invalid service
    Session* invalid = sm.create_session("invalid:");
    EXPECT_EQ(invalid, nullptr);

    // Close sessions
    sm.close_session(session->session_id);
    sm.close_session(sm.create_session("fs:")->session_id);
}

TEST(HleServiceManager, ServiceDispatch) {
    ASSERT_TRUE(CreateBuiltinServices());
    ServiceManager& sm = ServiceManager::instance();

    // Test am: GetAppletType
    IService* am = sm.get_service("am:");
    EXPECT_NE(am, nullptr);

    uint32_t applet_type = 0xFFFFFFFF;
    Result dispatch_result = am->dispatch(nullptr, 0, nullptr, 0, &applet_type, sizeof(applet_type));
    EXPECT_EQ(dispatch_result, Result::Success);
    EXPECT_EQ(applet_type, 0u); // Application type

    // GetPerformanceMode
    uint32_t perf_mode = 0xFFFFFFFF;
    dispatch_result = am->dispatch(nullptr, 1, nullptr, 0, &perf_mode, sizeof(perf_mode));
    EXPECT_EQ(dispatch_result, Result::Success);
    EXPECT_EQ(perf_mode, 0u);

    // Test time: GetCurrentTime
    IService* time_svc = sm.get_service("time:");
    EXPECT_NE(time_svc, nullptr);

    uint64_t time_result = 0;
    dispatch_result = time_svc->dispatch(nullptr, 0, nullptr, 0, &time_result, sizeof(time_result));
    EXPECT_EQ(dispatch_result, Result::Success);
    EXPECT_EQ(time_result, 0ull);
}

TEST(HleServiceManager, SessionLifecycle) {
    ASSERT_TRUE(CreateBuiltinServices());
    ServiceManager& sm = ServiceManager::instance();

    Session* s1 = sm.create_session("sm:");
    Session* s2 = sm.create_session("fs:");
    Session* s3 = sm.create_session("am:");

    EXPECT_NE(s1, nullptr);
    EXPECT_NE(s2, nullptr);
    EXPECT_NE(s3, nullptr);
    EXPECT_NE(s1->session_id, s2->session_id);
    EXPECT_NE(s2->session_id, s3->session_id);

    // Close sessions
    sm.close_session(s1->session_id);
    sm.close_session(s2->session_id);
    sm.close_session(s3->session_id);
}

TEST(HleFileSystem, OpenFile) {
    SetGamePaths();
    const std::string exefs_main = GetExefsPath() + "/main";
    if (HostFileSize(exefs_main) == 0) {
        GTEST_SKIP() << "ExeFS/main not found at " << exefs_main;
    }
    ASSERT_TRUE(CreateBuiltinServices());
    ServiceManager& sm = ServiceManager::instance();

    IService* fs = sm.get_service("fs:");
    EXPECT_NE(fs, nullptr);

    // Try to open a file from ExeFS
    const char* path = "main";
    uint64_t handle = 0;
    Result result = fs->dispatch(nullptr, 0, path, strlen(path) + 1, &handle, sizeof(handle));
    EXPECT_EQ(result, Result::Success);
    EXPECT_NE(handle, 0);

    // Try to get file size
    uint64_t size = 0;
    result = fs->dispatch(nullptr, 6, &handle, sizeof(handle), &size, sizeof(size));
    EXPECT_EQ(result, Result::Success);

    const uint64_t expected_size = HostFileSize(exefs_main);
    ASSERT_GT(expected_size, 0ull) << "cannot read " << exefs_main;
    EXPECT_EQ(size, expected_size);
}

TEST(HleFileSystem, OpenDirectory) {
    SetGamePaths();
    const std::string exefs_dir = GetExefsPath();
    if (!HostDirectoryExists(exefs_dir)) {
        GTEST_SKIP() << "ExeFS directory not found at " << exefs_dir;
    }
    ASSERT_TRUE(CreateBuiltinServices());
    ServiceManager& sm = ServiceManager::instance();

    IService* fs = sm.get_service("fs:");
    EXPECT_NE(fs, nullptr);

    // Try to open ExeFS directory
    const char* path = "";
    uint64_t handle = 0;
    Result result = fs->dispatch(nullptr, 5, path, strlen(path) + 1, &handle, sizeof(handle));
    EXPECT_EQ(result, Result::Success);
    EXPECT_NE(handle, 0);
}

// ============================================================================
// Threading SVC Tests
// ============================================================================

TEST(HleThreading, CreateThreadAndWait) {
    // Test CreateThread (SVC 0x0A) and WaitSynchronization (SVC 0x0B)
    SrCpuState cpu;
    sr_cpu_init(&cpu);

    // Set up CreateThread arguments
    // x0 = entry point (we'll use a dummy function)
    // x1 = arg
    // x2 = stack base
    // x3 = stack size
    // x4 = priority
    // x5 = core id
    cpu.x[0] = 0x1000; // dummy entry point
    cpu.x[1] = 0x1234; // arg
    cpu.x[2] = 0x100000; // stack base
    cpu.x[3] = 0x10000; // stack size (64KB)
    cpu.x[4] = 0; // priority
    cpu.x[5] = -1; // core id (any)

    // Call CreateThread via dispatch
    bool handled = sr_rt_dispatch_thread_svc(&cpu, 0x0A);
    EXPECT_TRUE(handled);

    // Check that we got a thread handle back
    uint64_t thread_handle = cpu.x[0];
    EXPECT_NE(thread_handle, 0ull);
    EXPECT_EQ(cpu.x[1], 0ull); // Success

    // Call WaitSynchronization on the thread
    cpu.x[0] = thread_handle;
    handled = sr_rt_dispatch_thread_svc(&cpu, 0x0B);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull); // Success
}

TEST(HleThreading, StartThread) {
    // Test StartThread (SVC 0x22)
    SrCpuState cpu;
    sr_cpu_init(&cpu);

    // Create a thread first
    cpu.x[0] = 0x1000;
    cpu.x[1] = 0x1234;
    cpu.x[2] = 0x100000;
    cpu.x[3] = 0x10000;
    cpu.x[4] = 0;
    cpu.x[5] = -1;

    bool handled = sr_rt_dispatch_thread_svc(&cpu, 0x0A);
    EXPECT_TRUE(handled);
    uint64_t thread_handle = cpu.x[0];

    // Call StartThread
    cpu.x[0] = thread_handle;
    handled = sr_rt_dispatch_thread_svc(&cpu, 0x22);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull); // Success
}

TEST(HleThreading, SleepThread) {
    // Test SleepThread (SVC 0x24)
    SrCpuState cpu;
    sr_cpu_init(&cpu);

    // Sleep for a short duration
    cpu.x[0] = 1000000; // 1ms in nanoseconds

    bool handled = sr_rt_dispatch_thread_svc(&cpu, 0x24);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull); // Success
}

TEST(HleThreading, GetResult) {
    // Test GetResult (SVC 0x0C)
    SrCpuState cpu;
    sr_cpu_init(&cpu);

    bool handled = sr_rt_dispatch_thread_svc(&cpu, 0x0C);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull); // Returns 0 in simplified impl
}

TEST(HleThreading, EventSynchronization) {
    // Test CreateEvent, SignalEvent, WaitEvent
    SrCpuState cpu;
    sr_cpu_init(&cpu);

    // Create event
    cpu.x[1] = 0; // initial state = non-signaled
    cpu.x[2] = 1; // auto-reset
    bool handled = sr_rt_dispatch_thread_svc(&cpu, 0x42);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull);
    uint64_t event_id = cpu.x[1];
    EXPECT_NE(event_id, 0ull);

    // Signal event
    cpu.x[0] = event_id;
    handled = sr_rt_dispatch_thread_svc(&cpu, 0x40);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull);

    // Wait for event
    cpu.x[0] = event_id;
    cpu.x[1] = 1000000000; // 1 second timeout
    handled = sr_rt_dispatch_thread_svc(&cpu, 0x41);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull);
}

TEST(HleThreading, CloseHandle) {
    // Test CloseHandle
    SrCpuState cpu;
    sr_cpu_init(&cpu);

    // Create a thread
    cpu.x[0] = 0x1000;
    cpu.x[1] = 0x1234;
    cpu.x[2] = 0x100000;
    cpu.x[3] = 0x10000;
    cpu.x[4] = 0;
    cpu.x[5] = -1;

    bool handled = sr_rt_dispatch_thread_svc(&cpu, 0x0A);
    EXPECT_TRUE(handled);
    uint64_t thread_handle = cpu.x[0];

    // Close the handle
    cpu.x[0] = thread_handle;
    handled = sr_rt_dispatch_thread_svc(&cpu, 0x43);
    EXPECT_TRUE(handled);
    EXPECT_EQ(cpu.x[0], 0ull); // Success

    // Try to close again - should fail
    cpu.x[0] = thread_handle;
    handled = sr_rt_dispatch_thread_svc(&cpu, 0x43);
    EXPECT_TRUE(handled);
    EXPECT_NE(cpu.x[0], 0ull); // Not found
}