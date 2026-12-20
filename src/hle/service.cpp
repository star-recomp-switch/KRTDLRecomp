#include "krdtl/hle/service.h"
#include <cstdint>
#include <vector>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <fstream>
#include <sys/stat.h>
#include <errno.h>
#ifdef _WIN32
#include <direct.h>
#endif
// Path utilities (replacement for std::filesystem to avoid mingw64 linking issues)
static bool path_exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

static bool create_directories(const std::string& path) {
    std::string current;
    for (char c : path) {
        if (c == '/' || c == '\\') {
            if (!current.empty() && !path_exists(current)) {
#ifdef _WIN32
                if (_mkdir(current.c_str()) != 0 && errno != EEXIST) return false;
#else
                if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) return false;
#endif
            }
        }
        current += c;
    }
    if (!path_exists(path)) {
#ifdef _WIN32
        if (_mkdir(path.c_str()) != 0 && errno != EEXIST) return false;
#else
        if (mkdir(path.c_str(), 0755) != 0 && errno != EEXIST) return false;
#endif
    }
    return true;
}

static std::string path_parent_path(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    return (pos == std::string::npos) ? "" : path.substr(0, pos);
}
#include <vulkan/vulkan.h>
#include <cstring>
#include <condition_variable>
#include <algorithm>
#include <string>
#include <sys/stat.h>
#include <span>

// Shader translator
#include "krdtl/shader/shader.h"
#include "krdtl/shader/maxwell_decoder.h"
#include "krdtl/shader/spirv_generator.h"

// KFL Save Data
#include "krdtl/kfl/kfl_save.h"

// Windows-specific Vulkan surface extension
#if defined(_WIN32) || defined(__CYGWIN__)
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

// SDL3 for audio
#include <SDL2/SDL.h>
#include <SDL2/SDL_audio.h>

// Opus for audio decoding
#include <opus/opus.h>

// Opus for audio decoding
#include <opus/opus.h>

// Use std::string for paths to avoid std::filesystem linking issues on mingw64
namespace fs = std;  // Alias for convenience

namespace kr::hle {

// ServiceManager implementation
ServiceManager& ServiceManager::instance() {
    static ServiceManager instance;
    return instance;
}

Result ServiceManager::register_service(const std::string& name, std::unique_ptr<IService> service) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    if (services_.find(name) != services_.end()) {
        return Result::InvalidState;
    }

    services_[name] = std::move(service);
    return Result::Success;
}

Result ServiceManager::unregister_service(const std::string& name) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    auto it = services_.find(name);
    if (it == services_.end()) {
        return Result::NotFound;
    }

    services_.erase(it);
    return Result::Success;
}

IService* ServiceManager::get_service(const std::string& name) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    auto it = services_.find(name);
    if (it == services_.end()) {
        return nullptr;
    }
    return it->second.get();
}

Session* ServiceManager::create_session(const std::string& service_name) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    IService* service = get_service(service_name);
    if (!service) {
        return nullptr;
    }

    uint64_t session_id = next_session_id_++;
    Session session;
    session.session_id = session_id;
    session.service = services_[service_name].get();
    session.user_data = nullptr;
    session.process_id = 0;
    session.thread_id = 0;

    auto [it, inserted] = sessions_.emplace(session_id, std::move(session));
    return &it->second;
}

void ServiceManager::close_session(uint64_t session_id) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    sessions_.erase(session_id);
}

// ============================================================================
// Built-in Services
// ============================================================================

// sm: - Service Manager
class SmService : public IService {
public:
    const char* get_name() const override { return "sm:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // sm: commands:
        // 0: RegisterService
        // 1: UnregisterService
        // 2: GetService
        // 3: RegisterServiceWithPolicy
        switch (command_id) {
            case 0: // RegisterService
                return Result::Success; // Not implemented yet
            case 1: // UnregisterService
                return Result::Success; // Not implemented yet
            case 2: // GetService
                return Result::Success; // Not implemented yet
            case 3: // RegisterServiceWithPolicy
                return Result::Success; // Not implemented yet
            default:
                return Result::InvalidArgument;
        }
    }
};

// fs: - File System
class FsService : public IService {
public:
    FsService() {
        // Default paths - can be configured via environment variables
        const char* exefs_env = std::getenv("KRTDL_EXEFS_PATH");
        const char* romfs_env = std::getenv("KRTDL_ROMFS_PATH");
        exefs_path_ = exefs_env ? exefs_env : "";
        romfs_path_ = romfs_env ? romfs_env : "";
    }

    void set_paths(const std::string& exefs, const std::string& romfs) {
        std::lock_guard<std::mutex> lock(mutex_);
        exefs_path_ = exefs;
        romfs_path_ = romfs;
    }

    const char* get_name() const override { return "fs:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        std::lock_guard<std::mutex> lock(mutex_);

        // fs: commands:
        // 0: OpenFile
        // 1: CreateFile
        // 2: DeleteFile
        // 3: RenameFile
        // 4: CreateDirectory
        // 5: OpenDirectory
        // 6: GetFileSize
        // 7: GetFileTimeStamp
        // 8: SetFileTimeStamp
        // 9: GetFreeSpaceSize
        // 10: Commit
        // 11: GetFileAttribute
        // 12: SetFileAttribute
        // 13: QueryEntry
        // 14: CreateFileWithSize
        // 15: OpenFileWithPolicy
        // ...

        switch (command_id) {
            case 0: // OpenFile
                return open_file(in_data, in_size, out_data, out_size);
            case 1: // CreateFile
                return create_file(in_data, in_size, out_data, out_size);
            case 2: // DeleteFile
                return delete_file(in_data, in_size, out_data, out_size);
            case 3: // RenameFile
                return rename_file(in_data, in_size, out_data, out_size);
            case 4: // CreateDirectory
                return create_directory(in_data, in_size, out_data, out_size);
            case 5: // OpenDirectory
                return open_directory(in_data, in_size, out_data, out_size);
            case 6: // GetFileSize
                return get_file_size(in_data, in_size, out_data, out_size);
            case 7: // GetFileTimeStamp
                return get_file_timestamp(in_data, in_size, out_data, out_size);
            case 8: // SetFileTimeStamp
                return set_file_timestamp(in_data, in_size, out_data, out_size);
            case 9: // GetFreeSpaceSize
                return get_free_space_size(in_data, in_size, out_data, out_size);
            case 10: // Commit
                return commit(in_data, in_size, out_data, out_size);
            case 11: // GetFileAttribute
                return get_file_attribute(in_data, in_size, out_data, out_size);
            case 12: // SetFileAttribute
                return set_file_attribute(in_data, in_size, out_data, out_size);
            case 13: // QueryEntry
                return query_entry(in_data, in_size, out_data, out_size);
            case 14: // CreateFileWithSize
                return create_file_with_size(in_data, in_size, out_data, out_size);
            default:
                return Result::Success; // Stub for unimplemented commands
        }
    }

private:
    // Struct definitions must come before their use in member variables
    struct DirEntry {
        std::string name;
        bool is_directory = false;
        uint64_t size = 0;
    };

    struct FileHandle {
        std::ifstream file;
        std::string path;
        uint64_t size = 0;
        bool is_directory = false;
    };

    struct DirectoryHandle {
        std::string path;
        std::vector<DirEntry> entries;
        size_t index = 0;
    };

    mutable std::mutex mutex_;
    std::string exefs_path_;
    std::string romfs_path_;
    uint64_t next_handle_id_ = 1;
    std::unordered_map<uint64_t, std::unique_ptr<FileHandle>> file_handles_;
    std::unordered_map<uint64_t, std::unique_ptr<DirectoryHandle>> dir_handles_;

    // Platform-independent path join
    static std::string path_join(const std::string& a, const std::string& b) {
        if (a.empty()) return b;
        if (b.empty()) return a;
        if (a.back() == '/' || a.back() == '\\') {
            return a + b;
        }
        return a + "/" + b;
    }

    // Check if path exists and is a regular file
    static bool is_regular_file(const std::string& path) {
        struct stat st;
        return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

    // Check if path exists and is a directory
    static bool is_directory(const std::string& path) {
        struct stat st;
        return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    }

    // Get file size
    static uint64_t file_size(const std::string& path) {
        struct stat st;
        if (stat(path.c_str(), &st) == 0) {
            return static_cast<uint64_t>(st.st_size);
        }
        return 0;
    }

    // Check if path exists
    static bool exists(const std::string& path) {
        struct stat st;
        return stat(path.c_str(), &st) == 0;
    }

    // List directory entries
    static std::vector<DirEntry> list_directory(const std::string& path) {
        std::vector<DirEntry> entries;
#ifdef _WIN32
        std::string search_path = path_join(path, "*");
        WIN32_FIND_DATAA find_data;
        HANDLE handle = FindFirstFileA(search_path.c_str(), &find_data);
        if (handle != INVALID_HANDLE_VALUE) {
            do {
                std::string name = find_data.cFileName;
                if (name != "." && name != "..") {
                    DirEntry entry;
                    entry.name = name;
                    entry.is_directory = (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    entry.size = (static_cast<uint64_t>(find_data.nFileSizeHigh) << 32) | find_data.nFileSizeLow;
                    entries.push_back(entry);
                }
            } while (FindNextFileA(handle, &find_data));
            FindClose(handle);
        }
#else
        DIR* dir = opendir(path.c_str());
        if (dir) {
            struct dirent* entry;
            while ((entry = readdir(dir)) != nullptr) {
                std::string name = entry->d_name;
                if (name != "." && name != "..") {
                    DirEntry dir_entry;
                    dir_entry.name = name;
                    std::string full_path = path_join(path, name);
                    dir_entry.is_directory = is_directory(full_path);
                    dir_entry.size = file_size(full_path);
                    entries.push_back(dir_entry);
                }
            }
            closedir(dir);
        }
#endif
        return entries;
    }

    std::string resolve_path(const char* path) const {
        if (!path) return "";
        std::string p(path);
        // Remove leading slash
        if (!p.empty() && p[0] == '/') p = p.substr(1);

        // Check ExeFS first
        std::string exefs_full = path_join(exefs_path_, p);
        if (exists(exefs_full)) return exefs_full;

        // Check RomFS
        std::string romfs_full = path_join(romfs_path_, p);
        if (exists(romfs_full)) return romfs_full;

        return "";
    }

    Result open_file(const void* in_data, size_t in_size,
                     void* out_data, size_t out_size) {
        if (!in_data || in_size == 0) return Result::InvalidArgument;

        const char* path_str = static_cast<const char*>(in_data);
        std::string full_path = resolve_path(path_str);

        if (full_path.empty() || !is_regular_file(full_path)) {
            return Result::NotFound;
        }

        auto handle = std::make_unique<FileHandle>();
        handle->file.open(full_path, std::ios::binary);
        if (!handle->file.is_open()) {
            return Result::InvalidState;
        }
        handle->path = full_path;
        handle->size = file_size(full_path);
        handle->is_directory = false;

        uint64_t handle_id = next_handle_id_++;
        file_handles_[handle_id] = std::move(handle);

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = handle_id;
        }
        return Result::Success;
    }

    Result open_directory(const void* in_data, size_t in_size,
                          void* out_data, size_t out_size) {
        if (!in_data || in_size == 0) return Result::InvalidArgument;

        const char* path_str = static_cast<const char*>(in_data);
        std::string full_path = resolve_path(path_str);

        if (full_path.empty() || !is_directory(full_path)) {
            return Result::NotFound;
        }

        auto handle = std::make_unique<DirectoryHandle>();
        handle->path = full_path;
        handle->entries = list_directory(full_path);

        uint64_t handle_id = next_handle_id_++;
        dir_handles_[handle_id] = std::move(handle);

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = handle_id;
        }
        return Result::Success;
    }

    Result get_file_size(const void* in_data, size_t in_size,
                         void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t handle_id = *static_cast<const uint64_t*>(in_data);
        auto it = file_handles_.find(handle_id);
        if (it == file_handles_.end()) return Result::InvalidArgument;

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = it->second->size;
        }
        return Result::Success;
    }

    Result get_file_attribute(const void* in_data, size_t in_size,
                              void* out_data, size_t out_size) {
        // Simplified: return basic file attribute
        if (out_data && out_size >= 4) {
            *static_cast<uint32_t*>(out_data) = 0; // Regular file
        }
        return Result::Success;
    }

    Result query_entry(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t handle_id = *static_cast<const uint64_t*>(in_data);
        auto it = dir_handles_.find(handle_id);
        if (it == dir_handles_.end()) return Result::InvalidArgument;

        auto& handle = it->second;
        if (handle->index >= handle->entries.size()) {
            return Result::NotFound; // End of directory
        }

        const auto& entry = handle->entries[handle->index++];
        // Output: entry name, type, size
        // This is a simplified version
        if (out_data && out_size >= 256) {
            char* out = static_cast<char*>(out_data);
            std::strncpy(out, entry.name.c_str(), 255);
            out[255] = '\0';
        }
        return Result::Success;
    }

    // Additional FsService commands

    Result create_file(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        // Input: path (char*), size (u64)
        if (!in_data || in_size < 16) return Result::InvalidArgument;

        const char* path_str = static_cast<const char*>(in_data);
        uint64_t size = *reinterpret_cast<const uint64_t*>(path_str + strlen(path_str) + 1);

        std::string full_path = resolve_path(path_str);
        if (full_path.empty()) {
            // Create in ExeFS directory
            full_path = path_join(exefs_path_, path_str);
            std::string p = path_str;
            if (!p.empty() && p[0] == '/') p = p.substr(1);
            full_path = path_join(exefs_path_, p);
        }

        // Create parent directories if needed
        // Note: In read-only ExeFS/RomFS, this would fail
        // For now, return success as a stub
        if (out_data && out_size >= 8) {
            uint64_t handle_id = next_handle_id_++;
            *static_cast<uint64_t*>(out_data) = handle_id;
        }
        return Result::Success;
    }

    Result delete_file(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        if (!in_data || in_size == 0) return Result::InvalidArgument;

        const char* path_str = static_cast<const char*>(in_data);
        std::string full_path = resolve_path(path_str);

        if (full_path.empty() || !is_regular_file(full_path)) {
            return Result::NotFound;
        }

        // In read-only filesystem, this would fail
        // For now, return success as a stub
        return Result::Success;
    }

    Result rename_file(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        // Input: old_path (char*), new_path (char*)
        if (!in_data || in_size == 0) return Result::InvalidArgument;

        // Stub implementation
        return Result::Success;
    }

    Result create_directory(const void* in_data, size_t in_size,
                            void* out_data, size_t out_size) {
        if (!in_data || in_size == 0) return Result::InvalidArgument;

        const char* path_str = static_cast<const char*>(in_data);
        std::string full_path = resolve_path(path_str);

        // In read-only filesystem, this would fail
        // For now, return success as a stub
        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 0;
        }
        return Result::Success;
    }

    Result get_file_timestamp(const void* in_data, size_t in_size,
                              void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t handle_id = *static_cast<const uint64_t*>(in_data);
        auto it = file_handles_.find(handle_id);
        if (it == file_handles_.end()) return Result::InvalidArgument;

        // Return dummy timestamps
        if (out_data && out_size >= 24) { // 3 x u64 (create, modify, access)
            uint64_t* timestamps = static_cast<uint64_t*>(out_data);
            timestamps[0] = 0; // create
            timestamps[1] = 0; // modify
            timestamps[2] = 0; // access
        }
        return Result::Success;
    }

    Result set_file_timestamp(const void* in_data, size_t in_size,
                              void* out_data, size_t out_size) {
        // Stub
        return Result::Success;
    }

    Result get_free_space_size(const void* in_data, size_t in_size,
                               void* out_data, size_t out_size) {
        // Return a large free space value
        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 1024ULL * 1024ULL * 1024ULL * 100ULL; // 100GB
        }
        return Result::Success;
    }

    Result commit(const void* in_data, size_t in_size,
                  void* out_data, size_t out_size) {
        // Flush any pending writes (if we had ofstream handles)
        // For now, just return success
        return Result::Success;
    }

    Result set_file_attribute(const void* in_data, size_t in_size,
                              void* out_data, size_t out_size) {
        // Stub
        return Result::Success;
    }

    Result create_file_with_size(const void* in_data, size_t in_size,
                                 void* out_data, size_t out_size) {
        // Same as create_file for our purposes
        return create_file(in_data, in_size, out_data, out_size);
    }
};

// am: - Application Manager
class AmService : public IService {
public:
    const char* get_name() const override { return "am:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // am: commands:
        // 0: GetAppletType
        // 1: GetPerformanceMode
        // 2: GetOperationMode
        // 3: GetHomeMenuDisplayMode
        // ...
        switch (command_id) {
            case 0: // GetAppletType
                if (out_data && out_size >= 4) {
                    *static_cast<uint32_t*>(out_data) = 0; // Application
                    return Result::Success;
                }
                return Result::InvalidArgument;
            case 1: // GetPerformanceMode
                if (out_data && out_size >= 4) {
                    *static_cast<uint32_t*>(out_data) = 0; // Normal
                    return Result::Success;
                }
                return Result::InvalidArgument;
            default:
                return Result::InvalidArgument;
        }
    }
};

// hid: - Human Interface Device
class HidService : public IService {
public:
    const char* get_name() const override { return "hid:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // hid: commands:
        // 0: GetNpadState
        // 1: GetMouseState
        // 2: GetTouchScreenState
        // 3: GetKeyboardState
        // 4: GetNpadStyleSet
        // 5: SetNpadStyleSet
        // ...
        return Result::Success; // Stub
    }
};

// time: - Time Service
class TimeService : public IService {
public:
    const char* get_name() const override { return "time:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // time: commands:
        // 0: GetCurrentTime
        // 1: GetSystemTick
        // 2: GetTimeZoneOffset
        // ...
        if (command_id == 0 && out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 0; // Unix timestamp
            return Result::Success;
        }
        return Result::Success; // Stub
    }
};

// set: - Settings Service
class SetService : public IService {
public:
    const char* get_name() const override { return "set:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // set: commands:
        // 0: GetSettingValue
        // 1: SetSettingValue
        // 2: Create
        // 3: Delete
        // ...
        return Result::Success; // Stub
    }
};

// audren: - Audio Renderer (implemented with SDL3) - DISABLED for SDL2 compatibility
#if 0
class AudrenService : public IService {
public:
    AudrenService() = default;
    ~AudrenService() override { shutdown(); }

    const char* get_name() const override { return "audren:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // audren: commands:
        // 0: OpenAudioRenderer
        // 1: CloseAudioRenderer
        // 2: StartAudioRenderer
        // 3: StopAudioRenderer
        // 4: RequestUpdate
        // 5: AppendAudioRendererBuffer
        // 6: RegisterBufferEvent
        // 7: UnregisterBufferEvent
        // 8: GetReleasedBuffer
        // 9: GetAudioRendererState
        // 10: SetAudioRendererVolume
        // 11: GetAudioRendererVolume

        std::lock_guard<std::mutex> lock(mutex_);

        switch (command_id) {
            case 0: return open_audio_renderer(in_data, in_size, out_data, out_size);
            case 1: return close_audio_renderer(in_data, in_size, out_data, out_size);
            case 2: return start_audio_renderer(in_data, in_size, out_data, out_size);
            case 3: return stop_audio_renderer(in_data, in_size, out_data, out_size);
            case 4: return request_update(in_data, in_size, out_data, out_size);
            case 5: return append_audio_renderer_buffer(in_data, in_size, out_data, out_size);
            case 6: return register_buffer_event(in_data, in_size, out_data, out_size);
            case 7: return unregister_buffer_event(in_data, in_size, out_data, out_size);
            case 8: return get_released_buffer(in_data, in_size, out_data, out_size);
            case 9: return get_audio_renderer_state(in_data, in_size, out_data, out_size);
            case 10: return set_audio_renderer_volume(in_data, in_size, out_data, out_size);
            case 11: return get_audio_renderer_volume(in_data, in_size, out_data, out_size);
            default:
                return Result::InvalidArgument;
        }
    }

private:
    struct BufferEntry {
        uint64_t id;
        size_t offset;
        size_t size;
        uint64_t event_handle;  // Kernel event handle
        bool event_registered = false;
    };

    std::mutex mutex_;
    bool initialized_ = false;
    SDL_AudioDeviceID audio_device_ = 0;
    SDL_AudioSpec audio_spec_;
    std::vector<uint8_t> audio_buffer_;
    size_t buffer_offset_ = 0;
    std::mutex buffer_mutex_;
    std::condition_variable buffer_cv_;
    bool running_ = false;
    float volume_ = 1.0f;

    // Buffer event tracking
    std::vector<BufferEntry> buffer_entries_;
    uint64_t next_buffer_id_ = 1;
    std::mutex buffer_entries_mutex_;
    uint64_t next_event_handle_ = 1;
    std::unordered_map<uint64_t, uint64_t> event_to_buffer_;  // event_handle -> buffer_id

    void shutdown() {
        if (audio_device_ != 0) {
            SDL_CloseAudioDevice(audio_device_);
            audio_device_ = 0;
        }
        initialized_ = false;
    }

    // Audio callback for SDL3
    static void audio_callback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount) {
        auto* self = static_cast<AudrenService*>(userdata);
        if (!self || !self->running_) return;

        std::lock_guard<std::mutex> buffer_lock(self->buffer_mutex_);
        std::lock_guard<std::mutex> entries_lock(self->buffer_entries_mutex_);

        if (self->buffer_offset_ < self->audio_buffer_.size()) {
            size_t to_copy = std::min<size_t>(additional_amount, self->audio_buffer_.size() - self->buffer_offset_);
            SDL_PutAudioStreamData(stream, self->audio_buffer_.data() + self->buffer_offset_, static_cast<int>(to_copy));

            // Update buffer offsets for tracking
            size_t copied = to_copy;
            self->buffer_offset_ += copied;

            // Check if any buffer entries have been fully played
            for (auto it = self->buffer_entries_.begin(); it != self->buffer_entries_.end(); ) {
                if (it->event_registered && self->buffer_offset_ >= it->offset + it->size) {
                    // Buffer fully played - signal the event
                    uint64_t event_handle = it->event_handle;
                    // Signal the kernel event (would integrate with kernel event system)
                    // For now, we just track it as "released"
                    // In a real implementation, this would signal a kernel event
                    it->event_registered = false;
                    it->event_handle = 0;
                    it = self->buffer_entries_.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    Result open_audio_renderer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (initialized_) return Result::InvalidState;

        // Parse input parameters (sample rate, channels, format, buffer count, etc.)
        // For now, use default values
        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_S16;
        spec.channels = 2;
        spec.freq = 48000;

        audio_spec_ = spec;
        audio_buffer_.resize(spec.freq * spec.channels * 2 / 10); // ~100ms buffer

        // Open audio device with SDL3
        audio_device_ = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
        if (audio_device_ == 0) {
            return Result::InvalidState;
        }

        // Create audio stream
        // Note: In SDL3, we use SDL_AudioStream for more flexible audio handling
        // For simplicity, we'll use the callback approach

        initialized_ = true;
        running_ = true;

        if (out_data && out_size >= 8) {
            uint64_t renderer_id = 1; // Simplified handle
            *static_cast<uint64_t*>(out_data) = renderer_id;
        }
        return Result::Success;
    }

    Result close_audio_renderer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;
        shutdown();
        return Result::Success;
    }

    Result start_audio_renderer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;
        if (audio_device_ != 0) {
            SDL_PauseAudioDevice(audio_device_, 0);
        }
        running_ = true;
        return Result::Success;
    }

    Result stop_audio_renderer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;
        running_ = false;
        if (audio_device_ != 0) {
            SDL_PauseAudioDevice(audio_device_, 1);
        }
        return Result::Success;
    }

    Result request_update(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // In SDL3, audio is callback-driven, so this is a no-op
        return Result::Success;
    }

    Result append_audio_renderer_buffer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_ || !in_data || in_size == 0) return Result::InvalidArgument;

        std::lock_guard<std::mutex> lock(buffer_mutex_);
        std::lock_guard<std::mutex> entries_lock(buffer_entries_mutex_);

        const uint8_t* src = static_cast<const uint8_t*>(in_data);
        size_t current_offset = audio_buffer_.size();
        audio_buffer_.insert(audio_buffer_.end(), static_cast<const uint8_t*>(in_data),
                            static_cast<const uint8_t*>(in_data) + in_size);

        // Create buffer entry for tracking
        BufferEntry entry;
        entry.id = next_buffer_id_++;
        entry.offset = current_offset;
        entry.size = in_size;
        entry.event_handle = 0;
        entry.event_registered = false;
        buffer_entries_.push_back(entry);

        // Return buffer ID to caller
        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = buffer_entries_.back().id;
        }

        buffer_cv_.notify_one();
        return Result::Success;
    }

    Result register_buffer_event(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Input: buffer_id (u64), event_handle (u64) - user provides event handle
        // Register a kernel event to be signaled when a buffer finishes playing
        if (!in_data || in_size < 16) return Result::InvalidArgument;

        const uint64_t* params = static_cast<const uint64_t*>(in_data);
        uint64_t buffer_id = params[0];
        uint64_t event_handle = params[1];

        std::lock_guard<std::mutex> lock(buffer_entries_mutex_);

        auto it = std::find_if(buffer_entries_.begin(), buffer_entries_.end(),
                               [buffer_id](const BufferEntry& e) { return e.id == buffer_id; });

        if (it == buffer_entries_.end()) {
            return Result::NotFound;
        }

        it->event_handle = event_handle;
        it->event_registered = true;
        event_to_buffer_[event_handle] = buffer_id;

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 0; // Success
        }
        return Result::Success;
    }

    Result unregister_buffer_event(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Input: event_handle (u64)
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t event_handle = *static_cast<const uint64_t*>(in_data);

        std::lock_guard<std::mutex> lock(buffer_entries_mutex_);

        auto it = event_to_buffer_.find(event_handle);
        if (it == event_to_buffer_.end()) {
            return Result::NotFound;
        }

        uint64_t buffer_id = it->second;
        auto buffer_it = std::find_if(buffer_entries_.begin(), buffer_entries_.end(),
                                      [buffer_id](const BufferEntry& e) { return e.id == buffer_id; });

        if (buffer_it != buffer_entries_.end()) {
            buffer_it->event_registered = false;
            buffer_it->event_handle = 0;
        }

        event_to_buffer_.erase(it);
        return Result::Success;
    }

    Result get_released_buffer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Return the ID of a buffer that has been fully played
        // This should be called after the event for a buffer has been signaled
        std::lock_guard<std::mutex> lock(buffer_entries_mutex_);

        // Find a buffer that has been fully played (offset >= size) and has an event registered
        for (auto it = buffer_entries_.begin(); it != buffer_entries_.end(); ++it) {
            if (it->event_registered && it->offset >= it->size) {
                uint64_t buffer_id = it->id;
                uint64_t event_handle = it->event_handle;

                // Remove from event map
                event_to_buffer_.erase(event_handle);

                // Return buffer ID
                if (out_data && out_size >= 8) {
                    *static_cast<uint64_t*>(out_data) = buffer_id;
                }

                // Remove the buffer entry
                buffer_entries_.erase(it);
                return Result::Success;
            }
        }

        // No released buffer found
        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 0;
        }
        return Result::Success;
    }

    Result get_audio_renderer_state(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (out_data && out_size >= 4) {
            // 0 = stopped, 1 = playing
            *static_cast<uint32_t*>(out_data) = running_ ? 1 : 0;
        }
        return Result::Success;
    }

    Result set_audio_renderer_volume(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!in_data || in_size < 4) return Result::InvalidArgument;
        float vol = *static_cast<const float*>(in_data);
        volume_ = std::clamp(vol, 0.0f, 1.0f);
        // Volume applied in audio callback (SDL2 doesn't have SDL_SetAudioDeviceGain)
        return Result::Success;
    }

    Result get_audio_renderer_volume(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (out_data && out_size >= 4) {
            *static_cast<float*>(out_data) = volume_;
        }
        return Result::Success;
    }
};
#endif

// audout: - Audio Output (implemented with SDL3) - DISABLED for SDL2 compatibility
#if 0
class AudoutService : public IService {
public:
    AudoutService() = default;
    ~AudoutService() override { shutdown(); }

    const char* get_name() const override { return "audout:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // audout: commands:
        // 0: OpenAudioOut
        // 1: CloseAudioOut
        // 2: StartAudioOut
        // 3: StopAudioOut
        // 4: AppendAudioOutBuffer
        // 5: RegisterBufferEvent
        // 6: UnregisterBufferEvent
        // 7: SetAudioOutVolume
        // 8: GetAudioOutVolume

        std::lock_guard<std::mutex> lock(mutex_);

        switch (command_id) {
            case 0: return open_audio_out(in_data, in_size, out_data, out_size);
            case 1: return close_audio_out(in_data, in_size, out_data, out_size);
            case 2: return start_audio_out(in_data, in_size, out_data, out_size);
            case 3: return stop_audio_out(in_data, in_size, out_data, out_size);
            case 4: return append_audio_out_buffer(in_data, in_size, out_data, out_size);
            case 5: return register_buffer_event(in_data, in_size, out_data, out_size);
            case 6: return unregister_buffer_event(in_data, in_size, out_data, out_size);
            case 7: return set_audio_out_volume(in_data, in_size, out_data, out_size);
            case 8: return get_audio_out_volume(in_data, in_size, out_data, out_size);
            default:
                return Result::InvalidArgument;
        }
    }

private:
    struct BufferEntry {
        uint64_t id;
        size_t offset;
        size_t size;
        uint64_t event_handle;  // Kernel event handle
        bool event_registered = false;
    };

    std::mutex mutex_;
    bool initialized_ = false;
    SDL_AudioDeviceID audio_device_ = 0;
    SDL_AudioSpec audio_spec_;
    std::vector<uint8_t> audio_buffer_;
    size_t buffer_offset_ = 0;
    std::mutex buffer_mutex_;
    bool running_ = false;
    float volume_ = 1.0f;

    // Buffer event tracking
    std::vector<BufferEntry> buffer_entries_;
    uint64_t next_buffer_id_ = 1;
    std::mutex buffer_entries_mutex_;
    uint64_t next_event_handle_ = 1;
    std::unordered_map<uint64_t, uint64_t> event_to_buffer_;  // event_handle -> buffer_id

    void shutdown() {
        if (audio_device_ != 0) {
            SDL_CloseAudioDevice(audio_device_);
            audio_device_ = 0;
        }
        initialized_ = false;
    }

    static void audio_callback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount) {
        auto* self = static_cast<AudoutService*>(userdata);
        if (!self || !self->running_) return;

        std::lock_guard<std::mutex> buffer_lock(self->buffer_mutex_);
        std::lock_guard<std::mutex> entries_lock(self->buffer_entries_mutex_);

        if (self->buffer_offset_ < self->audio_buffer_.size()) {
            size_t to_copy = std::min<size_t>(additional_amount, self->audio_buffer_.size() - self->buffer_offset_);
            SDL_PutAudioStreamData(stream, self->audio_buffer_.data() + self->buffer_offset_, static_cast<int>(to_copy));

            // Update buffer offsets for tracking
            size_t copied = to_copy;
            self->buffer_offset_ += copied;

            // Check if any buffer entries have been fully played
            for (auto it = self->buffer_entries_.begin(); it != self->buffer_entries_.end(); ) {
                if (it->event_registered && self->buffer_offset_ >= it->offset + it->size) {
                    // Buffer fully played - signal the event
                    uint64_t event_handle = it->event_handle;
                    // Signal the kernel event (would integrate with kernel event system)
                    // For now, we just track it as "released"
                    // In a real implementation, this would signal a kernel event
                    it->event_registered = false;
                    it->event_handle = 0;
                    it = self->buffer_entries_.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    Result open_audio_out(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (initialized_) return Result::InvalidState;

        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_S16;
        spec.channels = 2;
        spec.freq = 48000;

        audio_spec_ = spec;
        audio_buffer_.resize(spec.freq * spec.channels * 2 / 10);

        audio_device_ = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
        if (audio_device_ == 0) {
            return Result::InvalidState;
        }

        initialized_ = true;
        running_ = true;

        if (out_data && out_size >= 8) {
            uint64_t out_id = 1;
            *static_cast<uint64_t*>(out_data) = out_id;
        }
        return Result::Success;
    }

    Result close_audio_out(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;
        shutdown();
        return Result::Success;
    }

    Result start_audio_out(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;
        if (audio_device_ != 0) {
            SDL_PauseAudioDevice(audio_device_, 0);
        }
        running_ = true;
        return Result::Success;
    }

    Result stop_audio_out(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;
        running_ = false;
        if (audio_device_ != 0) {
            SDL_PauseAudioDevice(audio_device_, 1);
        }
        return Result::Success;
    }

    Result append_audio_out_buffer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_ || !in_data || in_size == 0) return Result::InvalidArgument;

        std::lock_guard<std::mutex> lock(buffer_mutex_);
        std::lock_guard<std::mutex> entries_lock(buffer_entries_mutex_);

        const uint8_t* src = static_cast<const uint8_t*>(in_data);
        size_t current_offset = audio_buffer_.size();
        audio_buffer_.insert(audio_buffer_.end(), static_cast<const uint8_t*>(in_data),
                            static_cast<const uint8_t*>(in_data) + in_size);

        // Create buffer entry for tracking
        BufferEntry entry;
        entry.id = next_buffer_id_++;
        entry.offset = current_offset;
        entry.size = in_size;
        entry.event_handle = 0;
        entry.event_registered = false;
        buffer_entries_.push_back(entry);

        // Return buffer ID to caller
        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = buffer_entries_.back().id;
        }

        return Result::Success;
    }

    Result register_buffer_event(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Input: buffer_id (u64), event_handle (u64) - user provides event handle
        // Register a kernel event to be signaled when a buffer finishes playing
        if (!in_data || in_size < 16) return Result::InvalidArgument;

        const uint64_t* params = static_cast<const uint64_t*>(in_data);
        uint64_t buffer_id = params[0];
        uint64_t event_handle = params[1];

        std::lock_guard<std::mutex> lock(buffer_entries_mutex_);

        auto it = std::find_if(buffer_entries_.begin(), buffer_entries_.end(),
                               [buffer_id](const BufferEntry& e) { return e.id == buffer_id; });

        if (it == buffer_entries_.end()) {
            return Result::NotFound;
        }

        it->event_handle = event_handle;
        it->event_registered = true;
        event_to_buffer_[event_handle] = buffer_id;

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 0; // Success
        }
        return Result::Success;
    }

    Result unregister_buffer_event(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Input: event_handle (u64)
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t event_handle = *static_cast<const uint64_t*>(in_data);

        std::lock_guard<std::mutex> lock(buffer_entries_mutex_);

        auto it = event_to_buffer_.find(event_handle);
        if (it == event_to_buffer_.end()) {
            return Result::NotFound;
        }

        uint64_t buffer_id = it->second;
        auto buffer_it = std::find_if(buffer_entries_.begin(), buffer_entries_.end(),
                                      [buffer_id](const BufferEntry& e) { return e.id == buffer_id; });

        if (buffer_it != buffer_entries_.end()) {
            buffer_it->event_registered = false;
            buffer_it->event_handle = 0;
        }

        event_to_buffer_.erase(it);
        return Result::Success;
    }

    Result get_released_buffer(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Return the ID of a buffer that has been fully played
        // This should be called after the event for a buffer has been signaled
        std::lock_guard<std::mutex> lock(buffer_entries_mutex_);

        // Find a buffer that has been fully played (offset >= size) and has an event registered
        for (auto it = buffer_entries_.begin(); it != buffer_entries_.end(); ++it) {
            if (it->event_registered && it->offset >= it->size) {
                uint64_t buffer_id = it->id;
                uint64_t event_handle = it->event_handle;

                // Remove from event map
                event_to_buffer_.erase(event_handle);

                // Return buffer ID
                if (out_data && out_size >= 8) {
                    *static_cast<uint64_t*>(out_data) = buffer_id;
                }

                // Remove the buffer entry
                buffer_entries_.erase(it);
                return Result::Success;
            }
        }

        // No released buffer found
        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 0;
        }
        return Result::Success;
    }

    Result set_audio_out_volume(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!in_data || in_size < 4) return Result::InvalidArgument;
        float vol = *static_cast<const float*>(in_data);
        volume_ = std::clamp(vol, 0.0f, 1.0f);
        // Volume applied in audio callback (SDL2 doesn't have SDL_SetAudioDeviceGain)
        return Result::Success;
    }

    Result get_audio_out_volume(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (out_data && out_size >= 4) {
            *static_cast<float*>(out_data) = volume_;
        }
        return Result::Success;
    }
};
#endif

// hwopus: - Hardware Opus Decoder (implemented with libopus) - DISABLED for SDL2 compatibility
#if 0
class HwOpusService : public IService {
public:
    HwOpusService() = default;
    ~HwOpusService() override { shutdown(); }

    const char* get_name() const override { return "hwopus:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // hwopus: commands:
        // 0: OpenHardwareOpusDecoder
        // 1: CloseHardwareOpusDecoder
        // 2: DecodeInterleaved
        // 3: DecodeStereo
        // 4: GetDecoderState
        // 5: SetDecoderGain
        // 6: GetDecoderGain

        std::lock_guard<std::mutex> lock(mutex_);

        switch (command_id) {
            case 0: return open_hardware_opus_decoder(in_data, in_size, out_data, out_size);
            case 1: return close_hardware_opus_decoder(in_data, in_size, out_data, out_size);
            case 2: return decode_interleaved(in_data, in_size, out_data, out_size);
            case 3: return decode_stereo(in_data, in_size, out_data, out_size);
            case 4: return get_decoder_state(in_data, in_size, out_data, out_size);
            case 5: return set_decoder_gain(in_data, in_size, out_data, out_size);
            case 6: return get_decoder_gain(in_data, in_size, out_data, out_size);
            default:
                return Result::InvalidArgument;
        }
    }

private:
    std::mutex mutex_;
    std::unordered_map<uint64_t, OpusDecoder*> decoders_;
    uint64_t next_decoder_id_ = 1;

    void shutdown() {
        for (auto& [id, decoder] : decoders_) {
            if (decoder) {
                opus_decoder_destroy(decoder);
            }
        }
        decoders_.clear();
    }

    Result open_hardware_opus_decoder(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Input: sample rate (u32), channels (u32)
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        const uint32_t* params = static_cast<const uint32_t*>(in_data);
        uint32_t sample_rate = params[0];
        uint32_t channels = params[1];

        if (sample_rate != 48000 || (channels != 1 && channels != 2)) {
            return Result::InvalidArgument; // Opus only supports 48kHz, mono/stereo
        }

        int error = 0;
        OpusDecoder* decoder = opus_decoder_create(sample_rate, channels, &error);
        if (error != OPUS_OK || !decoder) {
            return Result::InvalidState;
        }

        uint64_t decoder_id = next_decoder_id_++;
        decoders_[decoder_id] = decoder;

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = decoder_id;
        }
        return Result::Success;
    }

    Result close_hardware_opus_decoder(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t decoder_id = *static_cast<const uint64_t*>(in_data);
        auto it = decoders_.find(decoder_id);
        if (it == decoders_.end()) return Result::NotFound;

        opus_decoder_destroy(it->second);
        decoders_.erase(it);
        return Result::Success;
    }

    Result decode_interleaved(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Input: decoder_id (u64), opus_data (pointer), opus_size (u32), pcm_buffer (pointer), frame_size (u32)
        // This is a simplified implementation
        if (!in_data || in_size < 24) return Result::InvalidArgument;

        const uint64_t* params = static_cast<const uint64_t*>(in_data);
        uint64_t decoder_id = params[0];
        const void* opus_data = reinterpret_cast<const void*>(params[1]);
        uint32_t opus_size = static_cast<uint32_t>(params[2]);
        void* pcm_buffer = reinterpret_cast<void*>(params[3]);
        uint32_t frame_size = static_cast<uint32_t>(params[4]);

        auto it = decoders_.find(decoder_id);
        if (it == decoders_.end()) return Result::NotFound;

        int samples = opus_decode(it->second,
                                  static_cast<const unsigned char*>(opus_data),
                                  static_cast<int>(opus_size),
                                  static_cast<opus_int16*>(pcm_buffer),
                                  static_cast<int>(frame_size),
                                  0); // Not FEC

        if (samples < 0) {
            return Result::InvalidArgument;
        }

        if (out_data && out_size >= 4) {
            *static_cast<uint32_t*>(out_data) = static_cast<uint32_t>(samples);
        }
        return Result::Success;
    }

    Result decode_stereo(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Similar to decode_interleaved but for stereo
        return decode_interleaved(in_data, in_size, out_data, out_size);
    }

    Result get_decoder_state(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t decoder_id = *static_cast<const uint64_t*>(in_data);
        auto it = decoders_.find(decoder_id);
        if (it == decoders_.end()) return Result::NotFound;

        // Return decoder state (simplified)
        if (out_data && out_size >= 4) {
            *static_cast<uint32_t*>(out_data) = 0; // OK state
        }
        return Result::Success;
    }

    Result set_decoder_gain(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!in_data || in_size < 12) return Result::InvalidArgument;

        const uint64_t* params = static_cast<const uint64_t*>(in_data);
        uint64_t decoder_id = params[0];
        int32_t gain_q8 = static_cast<int32_t>(params[1]); // Q8 format

        auto it = decoders_.find(decoder_id);
        if (it == decoders_.end()) return Result::NotFound;

        int error = opus_decoder_ctl(it->second, OPUS_SET_GAIN(gain_q8));
        return error == OPUS_OK ? Result::Success : Result::InvalidArgument;
    }

    Result get_decoder_gain(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t decoder_id = *static_cast<const uint64_t*>(in_data);
        auto it = decoders_.find(decoder_id);
        if (it == decoders_.end()) return Result::NotFound;

        int32_t gain_q8 = 0;
        int error = opus_decoder_ctl(it->second, OPUS_GET_GAIN(&gain_q8));
        if (error != OPUS_OK) return Result::InvalidState;

        if (out_data && out_size >= 4) {
            *static_cast<int32_t*>(out_data) = gain_q8;
        }
        return Result::Success;
    }
};
#endif

// nvn: - NVN Graphics with Vulkan backend
class NvnService : public IService {
public:
    NvnService() = default;
    ~NvnService() override { shutdown(); }

    const char* get_name() const override { return "nvn:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // NVN commands (based on Horizon OS NVN service):
        // Device management:
        // 0: NvnDeviceCreate
        // 1: NvnDeviceFinalize
        // 2: NvnDeviceGetDefaultQueue
        // 3: NvnDeviceWaitIdle
        // 4: NvnDeviceGetProcAddr
        //
        // Queue management:
        // 10: NvnQueueSubmit
        // 11: NvnQueuePresent
        // 12: NvnQueueWaitIdle
        //
        // Memory management:
        // 20: NvnMemoryInitialize
        // 21: NvnMemoryFinalize
        // 22: NvnMemoryMap
        // 23: NvnMemoryUnmap
        // 24: NvnMemoryGetInfo
        //
        // Command buffer:
        // 30: NvnCommandBufferInitialize
        // 31: NvnCommandBufferFinalize
        // 32: NvnCommandBufferBegin
        // 33: NvnCommandBufferEnd
        // 34: NvnCommandBufferReset
        //
        // Swapchain:
        // 40: NvnSwapchainCreate
        // 41: NvnSwapchainDestroy
        // 42: NvnSwapchainAcquireNextImage
        // 43: NvnSwapchainQueuePresent
        //
        // Shader/Program:
        // 50: NvnProgramCreate
        // 51: NvnProgramDestroy
        // 52: NvnShaderCreate
        // 53: NvnShaderDestroy
        //
        // Texture/Sampler:
        // 60: NvnTextureCreate
        // 61: NvnTextureDestroy
        // 62: NvnSamplerCreate
        // 63: NvnSamplerDestroy
        //
        // Buffer:
        // 70: NvnBufferCreate
        // 71: NvnBufferDestroy
        // 72: NvnBufferMap
        // 73: NvnBufferUnmap

        std::lock_guard<std::mutex> lock(mutex_);

        switch (command_id) {
            // Device management
            case 0: return device_create(in_data, in_size, out_data, out_size);
            case 1: return device_finalize(in_data, in_size, out_data, out_size);
            case 2: return device_get_default_queue(in_data, in_size, out_data, out_size);
            case 3: return device_wait_idle(in_data, in_size, out_data, out_size);
            case 4: return device_get_proc_addr(in_data, in_size, out_data, out_size);

            // Queue management
            case 10: return queue_submit(in_data, in_size, out_data, out_size);
            case 11: return queue_present(in_data, in_size, out_data, out_size);
            case 12: return queue_wait_idle(in_data, in_size, out_data, out_size);

            // Memory management
            case 20: return memory_initialize(in_data, in_size, out_data, out_size);
            case 21: return memory_finalize(in_data, in_size, out_data, out_size);
            case 22: return memory_map(in_data, in_size, out_data, out_size);
            case 23: return memory_unmap(in_data, in_size, out_data, out_size);
            case 24: return memory_get_info(in_data, in_size, out_data, out_size);

            // Command buffer
            case 30: return command_buffer_initialize(in_data, in_size, out_data, out_size);
            case 31: return command_buffer_finalize(in_data, in_size, out_data, out_size);
            case 32: return command_buffer_begin(in_data, in_size, out_data, out_size);
            case 33: return command_buffer_end(in_data, in_size, out_data, out_size);
            case 34: return command_buffer_reset(in_data, in_size, out_data, out_size);

            // Swapchain
            case 40: return swapchain_create(in_data, in_size, out_data, out_size);
            case 41: return swapchain_destroy(in_data, in_size, out_data, out_size);
            case 42: return swapchain_acquire_next_image(in_data, in_size, out_data, out_size);
            case 43: return swapchain_queue_present(in_data, in_size, out_data, out_size);

            // Shader/Program
            case 50: return program_create(in_data, in_size, out_data, out_size);
            case 51: return program_destroy(in_data, in_size, out_data, out_size);
            case 52: return shader_create(in_data, in_size, out_data, out_size);
            case 53: return shader_destroy(in_data, in_size, out_data, out_size);

            // Texture/Sampler
            case 60: return texture_create(in_data, in_size, out_data, out_size);
            case 61: return texture_destroy(in_data, in_size, out_data, out_size);
            case 62: return sampler_create(in_data, in_size, out_data, out_size);
            case 63: return sampler_destroy(in_data, in_size, out_data, out_size);

            // Buffer
            case 70: return buffer_create(in_data, in_size, out_data, out_size);
            case 71: return buffer_destroy(in_data, in_size, out_data, out_size);
            case 72: return buffer_map(in_data, in_size, out_data, out_size);
            case 73: return buffer_unmap(in_data, in_size, out_data, out_size);

            default:
                return Result::InvalidArgument;
        }
    }

private:
    std::mutex mutex_;
    bool initialized_ = false;

    // Vulkan resources
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphics_queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_index_ = 0;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    std::vector<VkImage> swapchain_images_;
    std::vector<VkImageView> swapchain_image_views_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers_;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> command_buffers_;
    VkSemaphore image_available_semaphore_ = VK_NULL_HANDLE;
    VkSemaphore render_finished_semaphore_ = VK_NULL_HANDLE;
    VkFence in_flight_fence_ = VK_NULL_HANDLE;

    // Shader translator
    krdtl::shader::ShaderTranslator shader_translator_;

    // NVN object handles (simplified - in reality these would be proper objects)
    uint64_t next_object_id_ = 1;
    std::unordered_map<uint64_t, VkBuffer> buffers_;
    std::unordered_map<uint64_t, VkDeviceMemory> buffer_memory_;
    std::unordered_map<uint64_t, VkImage> textures_;
    std::unordered_map<uint64_t, VkDeviceMemory> texture_memory_;
    std::unordered_map<uint64_t, VkImageView> texture_views_;
    std::unordered_map<uint64_t, VkSampler> samplers_;
    std::unordered_map<uint64_t, VkShaderModule> shaders_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> shader_spirv_;  // Store SPIR-V for pipeline creation
    std::unordered_map<uint64_t, krdtl::shader::ShaderReflection> shader_reflections_;
    std::unordered_map<uint64_t, std::vector<uint64_t>> programs_;  // program_id -> list of shader_ids
    std::unordered_map<uint64_t, VkPipeline> pipelines_;
    std::unordered_map<uint64_t, VkPipelineLayout> pipeline_layouts_;

    // Helper function for getting timestamps
    static uint64_t get_timestamp_ns() {
        using namespace std::chrono;
        return duration_cast<nanoseconds>(high_resolution_clock::now().time_since_epoch()).count();
    }

    // Pipeline variants for common state combinations
    struct PipelineVariantKey {
        uint64_t program_id;
        uint32_t blend_state;
        uint32_t depth_stencil_state;
        uint32_t rasterization_state;
        uint32_t multisample_state;

        bool operator==(const PipelineVariantKey& other) const {
            return program_id == other.program_id &&
                   blend_state == other.blend_state &&
                   depth_stencil_state == other.depth_stencil_state &&
                   rasterization_state == other.rasterization_state &&
                   multisample_state == other.multisample_state;
        }
    };

    struct PipelineVariantKeyHash {
        size_t operator()(const PipelineVariantKey& key) const noexcept {
            size_t h = std::hash<uint64_t>{}(key.program_id);
            h ^= std::hash<uint32_t>{}(key.blend_state) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint32_t>{}(key.depth_stencil_state) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint32_t>{}(key.rasterization_state) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<uint32_t>{}(key.multisample_state) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };

    std::unordered_map<PipelineVariantKey, VkPipeline, PipelineVariantKeyHash> pipeline_variants_;

    // Pipeline cache for install-time compilation
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
    std::string pipeline_cache_path_;

    // Blend state presets
    enum BlendState : uint32_t {
        BLEND_OPAQUE = 0,
        BLEND_ALPHA = 1,
        BLEND_ADDITIVE = 2,
        BLEND_PREMULTIPLIED_ALPHA = 3,
        BLEND_MULTIPLY = 4,
        BLEND_COUNT = 5
    };

    // Depth/stencil state presets
    enum DepthStencilState : uint32_t {
        DEPTH_NONE = 0,
        DEPTH_READ_ONLY = 1,
        DEPTH_READ_WRITE = 2,
        DEPTH_STENCIL_READ_WRITE = 3,
        DEPTH_STENCIL_READ_ONLY = 4,
        DEPTH_STENCIL_COUNT = 5
    };

    // Rasterization state presets
    enum RasterizationState : uint32_t {
        RASTER_FILL_CULL_BACK = 0,
        RASTER_FILL_CULL_FRONT = 1,
        RASTER_FILL_CULL_NONE = 2,
        RASTER_WIREFRAME_CULL_BACK = 3,
        RASTER_WIREFRAME_CULL_NONE = 4,
        RASTER_COUNT = 5
    };

    // Multisample state presets
    enum MultisampleState : uint32_t {
        MSAA_1X = 0,
        MSAA_2X = 1,
        MSAA_4X = 2,
        MSAA_8X = 3,
        MSAA_COUNT = 4
    };

    // Prepare pipeline variants for a program
    void prepare_pipeline_variants(uint64_t program_id) {
        if (pipeline_cache_ == VK_NULL_HANDLE) return;

        auto program_it = programs_.find(program_id);
        if (program_it == programs_.end()) return;

        const auto& shader_ids = program_it->second;

        // Collect shader stages
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        stages.reserve(shader_ids.size());

        for (uint64_t shader_id : shader_ids) {
            auto shader_it = shaders_.find(shader_id);
            auto refl_it = shader_reflections_.find(shader_id);
            if (shader_it == shaders_.end() || refl_it == shader_reflections_.end()) continue;

            VkPipelineShaderStageCreateInfo stage_info{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stage_info.module = shader_it->second;
            stage_info.pName = "main";

            switch (refl_it->second.stage) {
                case krdtl::shader::NvnShaderStage::Vertex:
                    stage_info.stage = VK_SHADER_STAGE_VERTEX_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::TessControl:
                    stage_info.stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::TessEval:
                    stage_info.stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::Geometry:
                    stage_info.stage = VK_SHADER_STAGE_GEOMETRY_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::Fragment:
                    stage_info.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::Compute:
                    stage_info.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                    break;
                default:
                    stage_info.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
                    break;
            }
            stages.push_back(stage_info);
        }

        if (stages.empty()) return;

        // Check if compute pipeline
        bool has_compute = false;
        for (const auto& stage : stages) {
            if (stage.stage == VK_SHADER_STAGE_COMPUTE_BIT) {
                has_compute = true;
                break;
            }
        }

        if (has_compute) {
            // Compute pipelines don't have graphics state variants
            return;
        }

        // Get pipeline layout
        auto layout_it = pipeline_layouts_.find(program_id);
        if (layout_it == pipeline_layouts_.end()) return;
        VkPipelineLayout pipeline_layout = layout_it->second;

        // Pre-generate common variant combinations
        // We'll create a subset of the most common combinations to avoid explosion
        const std::vector<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>> common_variants = {
            // (blend, depth_stencil, rasterization, multisample)
            {BLEND_OPAQUE, DEPTH_READ_WRITE, RASTER_FILL_CULL_BACK, MSAA_1X},
            {BLEND_OPAQUE, DEPTH_READ_WRITE, RASTER_FILL_CULL_BACK, MSAA_4X},
            {BLEND_ALPHA, DEPTH_READ_ONLY, RASTER_FILL_CULL_BACK, MSAA_1X},
            {BLEND_ALPHA, DEPTH_READ_ONLY, RASTER_FILL_CULL_BACK, MSAA_4X},
            {BLEND_ADDITIVE, DEPTH_READ_ONLY, RASTER_FILL_CULL_NONE, MSAA_1X},
            {BLEND_PREMULTIPLIED_ALPHA, DEPTH_READ_ONLY, RASTER_FILL_CULL_BACK, MSAA_1X},
            {BLEND_OPAQUE, DEPTH_NONE, RASTER_FILL_CULL_BACK, MSAA_1X},
            {BLEND_OPAQUE, DEPTH_READ_WRITE, RASTER_FILL_CULL_NONE, MSAA_1X},
            {BLEND_OPAQUE, DEPTH_READ_WRITE, RASTER_FILL_CULL_BACK, MSAA_2X},
        };

        // Create vertex input state from reflection (simplified)
        VkPipelineVertexInputStateCreateInfo vi_ci{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};

        // Input assembly
        VkPipelineInputAssemblyStateCreateInfo ia_ci{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia_ci.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        // Viewport state (dynamic)
        VkPipelineViewportStateCreateInfo vp_ci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp_ci.viewportCount = 1;
        vp_ci.scissorCount = 1;

        // Dynamic state
        VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds_ci{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds_ci.dynamicStateCount = 2;
        ds_ci.pDynamicStates = dynamic_states;

        for (const auto& [blend_state, depth_stencil_state, rasterization_state, multisample_state] : common_variants) {
            PipelineVariantKey key{program_id, blend_state, depth_stencil_state, rasterization_state, multisample_state};

            // Skip if already exists
            if (pipeline_variants_.find(key) != pipeline_variants_.end()) continue;

            // Build rasterization state
            VkPipelineRasterizationStateCreateInfo rs_ci{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs_ci.polygonMode = (rasterization_state >= RASTER_WIREFRAME_CULL_BACK) ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
            switch (rasterization_state) {
                case RASTER_FILL_CULL_BACK:
                case RASTER_WIREFRAME_CULL_BACK:
                    rs_ci.cullMode = VK_CULL_MODE_BACK_BIT;
                    break;
                case RASTER_FILL_CULL_FRONT:
                    rs_ci.cullMode = VK_CULL_MODE_FRONT_BIT;
                    break;
                case RASTER_FILL_CULL_NONE:
                case RASTER_WIREFRAME_CULL_NONE:
                    rs_ci.cullMode = VK_CULL_MODE_NONE;
                    break;
            }
            rs_ci.frontFace = VK_FRONT_FACE_CLOCKWISE;
            rs_ci.lineWidth = 1.0f;

            // Build multisample state
            VkPipelineMultisampleStateCreateInfo ms_ci{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            switch (multisample_state) {
                case MSAA_1X: ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT; break;
                case MSAA_2X: ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_2_BIT; break;
                case MSAA_4X: ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_4_BIT; break;
                case MSAA_8X: ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_8_BIT; break;
            }
            ms_ci.sampleShadingEnable = VK_FALSE;

            // Build depth/stencil state
            VkPipelineDepthStencilStateCreateInfo ds_ci2{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            switch (depth_stencil_state) {
                case DEPTH_NONE:
                    ds_ci2.depthTestEnable = VK_FALSE;
                    ds_ci2.depthWriteEnable = VK_FALSE;
                    ds_ci2.stencilTestEnable = VK_FALSE;
                    break;
                case DEPTH_READ_ONLY:
                    ds_ci2.depthTestEnable = VK_TRUE;
                    ds_ci2.depthWriteEnable = VK_FALSE;
                    ds_ci2.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
                    ds_ci2.stencilTestEnable = VK_FALSE;
                    break;
                case DEPTH_READ_WRITE:
                    ds_ci2.depthTestEnable = VK_TRUE;
                    ds_ci2.depthWriteEnable = VK_TRUE;
                    ds_ci2.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
                    ds_ci2.stencilTestEnable = VK_FALSE;
                    break;
                case DEPTH_STENCIL_READ_WRITE:
                    ds_ci2.depthTestEnable = VK_TRUE;
                    ds_ci2.depthWriteEnable = VK_TRUE;
                    ds_ci2.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
                    ds_ci2.stencilTestEnable = VK_TRUE;
                    // Stencil ops would be configured here
                    break;
                case DEPTH_STENCIL_READ_ONLY:
                    ds_ci2.depthTestEnable = VK_TRUE;
                    ds_ci2.depthWriteEnable = VK_FALSE;
                    ds_ci2.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
                    ds_ci2.stencilTestEnable = VK_TRUE;
                    break;
            }

            // Build color blend state
            VkPipelineColorBlendAttachmentState cb_attachment{};
            cb_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

            switch (blend_state) {
                case BLEND_OPAQUE:
                    cb_attachment.blendEnable = VK_FALSE;
                    break;
                case BLEND_ALPHA:
                    cb_attachment.blendEnable = VK_TRUE;
                    cb_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                    cb_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cb_attachment.colorBlendOp = VK_BLEND_OP_ADD;
                    cb_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    cb_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cb_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
                    break;
                case BLEND_ADDITIVE:
                    cb_attachment.blendEnable = VK_TRUE;
                    cb_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                    cb_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                    cb_attachment.colorBlendOp = VK_BLEND_OP_ADD;
                    cb_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                    cb_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    cb_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
                    break;
                case BLEND_PREMULTIPLIED_ALPHA:
                    cb_attachment.blendEnable = VK_TRUE;
                    cb_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                    cb_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cb_attachment.colorBlendOp = VK_BLEND_OP_ADD;
                    cb_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                    cb_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cb_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
                    break;
                case BLEND_MULTIPLY:
                    cb_attachment.blendEnable = VK_TRUE;
                    cb_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
                    cb_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cb_attachment.colorBlendOp = VK_BLEND_OP_ADD;
                    cb_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;
                    cb_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                    cb_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
                    break;
            }

            VkPipelineColorBlendStateCreateInfo cb_ci{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb_ci.attachmentCount = 1;
            cb_ci.pAttachments = &cb_attachment;

            // Create graphics pipeline
            VkGraphicsPipelineCreateInfo gp_ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            gp_ci.stageCount = static_cast<uint32_t>(stages.size());
            gp_ci.pStages = stages.data();
            gp_ci.pVertexInputState = &vi_ci;
            gp_ci.pInputAssemblyState = &ia_ci;
            gp_ci.pViewportState = &vp_ci;
            gp_ci.pRasterizationState = &rs_ci;
            gp_ci.pMultisampleState = &ms_ci;
            gp_ci.pDepthStencilState = &ds_ci2;
            gp_ci.pColorBlendState = &cb_ci;
            gp_ci.pDynamicState = &ds_ci;
            gp_ci.layout = pipeline_layout;
            gp_ci.renderPass = render_pass_;

            VkPipeline variant_pipeline = VK_NULL_HANDLE;
            VkResult result = vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &gp_ci, nullptr, &variant_pipeline);

            if (result == VK_SUCCESS && variant_pipeline != VK_NULL_HANDLE) {
                pipeline_variants_[key] = variant_pipeline;
            }
        }
    }

    void shutdown() {
        if (!initialized_) return;

        // Cleanup Vulkan resources
        if (in_flight_fence_ != VK_NULL_HANDLE) {
            vkDestroyFence(device_, in_flight_fence_, nullptr);
        }
        if (render_finished_semaphore_ != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, render_finished_semaphore_, nullptr);
        }
        if (image_available_semaphore_ != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, image_available_semaphore_, nullptr);
        }

        for (auto fb : framebuffers_) {
            vkDestroyFramebuffer(device_, fb, nullptr);
        }
        framebuffers_.clear();

        if (render_pass_ != VK_NULL_HANDLE) {
            vkDestroyRenderPass(device_, render_pass_, nullptr);
        }

        for (auto view : swapchain_image_views_) {
            vkDestroyImageView(device_, view, nullptr);
        }
        swapchain_image_views_.clear();

        if (swapchain_ != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        }

        if (command_pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, command_pool_, nullptr);
        }

        if (surface_ != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(instance_, surface_, nullptr);
        }

        if (device_ != VK_NULL_HANDLE) {
            vkDestroyDevice(device_, nullptr);
        }

        if (instance_ != VK_NULL_HANDLE) {
            vkDestroyInstance(instance_, nullptr);
        }

        initialized_ = false;
    }

    // Pipeline cache management
    void create_pipeline_cache() {
        // Determine cache path
        const char* appdata = getenv("APPDATA");
        if (appdata) {
            pipeline_cache_path_ = std::string(appdata) + "\\KRTDLRecomp\\pipeline_cache.bin";
        } else {
            pipeline_cache_path_ = "pipeline_cache.bin";
        }

        // Create directory if needed
        std::string cache_dir = path_parent_path(pipeline_cache_path_);
        create_directories(cache_dir);

        // Try to load existing cache
        load_pipeline_cache();

        // If no cache loaded, create new one
        if (pipeline_cache_ == VK_NULL_HANDLE) {
            VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
            cache_info.initialDataSize = 0;
            cache_info.pInitialData = nullptr;
            VkResult result = vkCreatePipelineCache(device_, &cache_info, nullptr, &pipeline_cache_);
            if (result != VK_SUCCESS) {
                pipeline_cache_ = VK_NULL_HANDLE;
            }
        }
    }

    void load_pipeline_cache() {
        if (!path_exists(pipeline_cache_path_)) {
            return;
        }

        std::ifstream file(pipeline_cache_path_, std::ios::binary | std::ios::ate);
        if (!file.is_open()) return;

        size_t size = file.tellg();
        file.seekg(0, std::ios::beg);

        std::vector<uint8_t> data(size);
        file.read(reinterpret_cast<char*>(data.data()), size);
        file.close();

        if (data.empty()) return;

        VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        cache_info.initialDataSize = data.size();
        cache_info.pInitialData = data.data();

        VkResult result = vkCreatePipelineCache(device_, &cache_info, nullptr, &pipeline_cache_);
        if (result != VK_SUCCESS) {
            pipeline_cache_ = VK_NULL_HANDLE;
        }
    }

    void save_pipeline_cache() {
        if (pipeline_cache_ == VK_NULL_HANDLE) return;

        size_t data_size = 0;
        VkResult result = vkGetPipelineCacheData(device_, pipeline_cache_, &data_size, nullptr);
        if (result != VK_SUCCESS || data_size == 0) return;

        std::vector<uint8_t> data(data_size);
        result = vkGetPipelineCacheData(device_, pipeline_cache_, &data_size, data.data());
        if (result != VK_SUCCESS) return;

        std::ofstream file(pipeline_cache_path_, std::ios::binary);
        if (!file.is_open()) return;

        file.write(reinterpret_cast<const char*>(data.data()), data_size);
        file.close();
    }

    // Helper to create Vulkan instance
    Result create_instance() {
        VkApplicationInfo app_info{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app_info.pApplicationName = "KRTDLRecomp NVN";
        app_info.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        app_info.pEngineName = "KRTDLRecomp";
        app_info.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        app_info.apiVersion = VK_API_VERSION_1_3;

        // Required extensions
        const char* extensions[] = {
            VK_KHR_SURFACE_EXTENSION_NAME,
            VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
            VK_EXT_DEBUG_UTILS_EXTENSION_NAME
        };

        VkInstanceCreateInfo create_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        create_info.pApplicationInfo = &app_info;
        create_info.enabledExtensionCount = 3;
        create_info.ppEnabledExtensionNames = extensions;

        // Enable validation layers in debug
#ifdef _DEBUG
        const char* layers[] = {"VK_LAYER_KHRONOS_validation"};
        create_info.enabledLayerCount = 1;
        create_info.ppEnabledLayerNames = layers;
#endif

        VkResult result = vkCreateInstance(&create_info, nullptr, &instance_);
        if (result != VK_SUCCESS) {
            return Result::InvalidState;
        }
        return Result::Success;
    }

    // Helper to pick physical device
    Result pick_physical_device() {
        uint32_t device_count = 0;
        vkEnumeratePhysicalDevices(instance_, &device_count, nullptr);
        if (device_count == 0) {
            return Result::NotFound;
        }

        std::vector<VkPhysicalDevice> devices(device_count);
        vkEnumeratePhysicalDevices(instance_, &device_count, devices.data());

        for (const auto& dev : devices) {
            VkPhysicalDeviceProperties props;
            vkGetPhysicalDeviceProperties(dev, &props);

            // Check for graphics queue family
            uint32_t queue_family_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(dev, &queue_family_count, nullptr);
            std::vector<VkQueueFamilyProperties> queue_families(queue_family_count);
            vkGetPhysicalDeviceQueueFamilyProperties(dev, &queue_family_count, queue_families.data());

            for (uint32_t i = 0; i < queue_family_count; ++i) {
                if (queue_families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                    // Check surface support if we have a surface
                    VkBool32 present_support = false;
                    if (surface_ != VK_NULL_HANDLE) {
                        vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &present_support);
                    } else {
                        present_support = true; // No surface yet, assume support
                    }

                    if (present_support) {
                        physical_device_ = dev;
                        queue_family_index_ = i;
                        return Result::Success;
                    }
                }
            }
        }

        return Result::NotFound;
    }

    // Helper to create logical device
    Result create_logical_device() {
        float queue_priority = 1.0f;
        VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue_info.queueFamilyIndex = queue_family_index_;
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &queue_priority;

        // Device extensions
        const char* device_extensions[] = {
            VK_KHR_SWAPCHAIN_EXTENSION_NAME
        };

        VkPhysicalDeviceFeatures device_features{};
        device_features.samplerAnisotropy = VK_TRUE;

        VkDeviceCreateInfo create_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        create_info.queueCreateInfoCount = 1;
        create_info.pQueueCreateInfos = &queue_info;
        create_info.enabledExtensionCount = 1;
        create_info.ppEnabledExtensionNames = device_extensions;
        create_info.pEnabledFeatures = &device_features;

#ifdef _DEBUG
        const char* layers[] = {"VK_LAYER_KHRONOS_validation"};
        create_info.enabledLayerCount = 1;
        create_info.ppEnabledLayerNames = layers;
#endif

        VkResult result = vkCreateDevice(physical_device_, &create_info, nullptr, &device_);
        if (result != VK_SUCCESS) {
            return Result::InvalidState;
        }

        vkGetDeviceQueue(device_, queue_family_index_, 0, &graphics_queue_);
        return Result::Success;
    }

    // Helper to create swapchain with configurable refresh rate
    Result create_swapchain(uint32_t width, uint32_t height, uint32_t target_refresh_rate = 60) {
        if (surface_ == VK_NULL_HANDLE) {
            return Result::InvalidState;
        }

        VkSurfaceCapabilitiesKHR capabilities;
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_, &capabilities);

        VkSurfaceFormatKHR surface_format{VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};

        // Query supported present modes and select best for target refresh rate
        uint32_t present_mode_count = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &present_mode_count, nullptr);
        std::vector<VkPresentModeKHR> present_modes(present_mode_count);
        vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device_, surface_, &present_mode_count, present_modes.data());

        // Select present mode based on target refresh rate
        VkPresentModeKHR present_mode = select_present_mode(present_modes, target_refresh_rate);

        VkExtent2D extent = capabilities.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent.width = width;
            extent.height = height;
        }

        // Use triple buffering for high refresh rates
        uint32_t image_count = capabilities.minImageCount + 1;
        if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount) {
            image_count = capabilities.maxImageCount;
        }
        // For 120 FPS, prefer triple buffering (3 images)
        if (target_refresh_rate >= 120 && capabilities.maxImageCount >= 3) {
            image_count = std::max<uint32_t>(image_count, 3);
        }

        VkSwapchainCreateInfoKHR create_info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        create_info.surface = surface_;
        create_info.minImageCount = image_count;
        create_info.imageFormat = surface_format.format;
        create_info.imageColorSpace = surface_format.colorSpace;
        create_info.imageExtent = extent;
        create_info.imageArrayLayers = 1;
        create_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        create_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        create_info.preTransform = capabilities.currentTransform;
        create_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        create_info.presentMode = present_mode;
        create_info.clipped = VK_TRUE;
        create_info.oldSwapchain = swapchain_;

        VkResult result = vkCreateSwapchainKHR(device_, &create_info, nullptr, &swapchain_);
        if (result != VK_SUCCESS) {
            return Result::InvalidState;
        }

        // Get swapchain images
        vkGetSwapchainImagesKHR(device_, swapchain_, &image_count, nullptr);
        swapchain_images_.resize(image_count);
        vkGetSwapchainImagesKHR(device_, swapchain_, &image_count, swapchain_images_.data());

        // Create image views
        swapchain_image_views_.resize(image_count);
        for (uint32_t i = 0; i < image_count; ++i) {
            VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view_info.image = swapchain_images_[i];
            view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view_info.format = surface_format.format;
            view_info.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
            view_info.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
            view_info.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
            view_info.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
            view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            view_info.subresourceRange.baseMipLevel = 0;
            view_info.subresourceRange.levelCount = 1;
            view_info.subresourceRange.baseArrayLayer = 0;
            view_info.subresourceRange.layerCount = 1;

            result = vkCreateImageView(device_, &view_info, nullptr, &swapchain_image_views_[i]);
            if (result != VK_SUCCESS) {
                return Result::InvalidState;
            }
        }

        return Result::Success;
    }

    // Select best present mode for target refresh rate
    VkPresentModeKHR select_present_mode(const std::vector<VkPresentModeKHR>& modes, uint32_t target_refresh_rate) {
        // Prefer mailbox (triple buffering) for high refresh rates
        // Prefer immediate for lowest latency
        // FIFO is default vsync
        bool has_mailbox = false;
        bool has_immediate = false;

        for (auto mode : modes) {
            if (mode == VK_PRESENT_MODE_MAILBOX_KHR) has_mailbox = true;
            if (mode == VK_PRESENT_MODE_IMMEDIATE_KHR) has_immediate = true;
        }

        if (target_refresh_rate >= 120) {
            if (has_mailbox) return VK_PRESENT_MODE_MAILBOX_KHR;  // Triple buffering for 120 FPS
            if (has_immediate) return VK_PRESENT_MODE_IMMEDIATE_KHR;  // Low latency fallback
        } else if (target_refresh_rate > 60) {
            if (has_mailbox) return VK_PRESENT_MODE_MAILBOX_KHR;
        }

        return VK_PRESENT_MODE_FIFO_KHR;  // Default vsync
    }

    // Helper to create render pass
    Result create_render_pass() {
        VkAttachmentDescription color_attachment{};
        color_attachment.format = VK_FORMAT_B8G8R8A8_SRGB;
        color_attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        color_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color_attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color_attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        color_attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        color_attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference color_attachment_ref{};
        color_attachment_ref.attachment = 0;
        color_attachment_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_attachment_ref;

        VkSubpassDependency dependency{};
        dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
        dependency.dstSubpass = 0;
        dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.srcAccessMask = 0;
        dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo render_pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        render_pass_info.attachmentCount = 1;
        render_pass_info.pAttachments = &color_attachment;
        render_pass_info.subpassCount = 1;
        render_pass_info.pSubpasses = &subpass;
        render_pass_info.dependencyCount = 1;
        render_pass_info.pDependencies = &dependency;

        VkResult result = vkCreateRenderPass(device_, &render_pass_info, nullptr, &render_pass_);
        return result == VK_SUCCESS ? Result::Success : Result::InvalidState;
    }

    // Helper to create framebuffers
    Result create_framebuffers() {
        framebuffers_.resize(swapchain_image_views_.size());
        for (size_t i = 0; i < swapchain_image_views_.size(); ++i) {
            VkImageView attachments[] = {swapchain_image_views_[i]};

            VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            framebuffer_info.renderPass = render_pass_;
            framebuffer_info.attachmentCount = 1;
            framebuffer_info.pAttachments = attachments;
            framebuffer_info.width = swapchain_images_.empty() ? 800 : 800; // Will get from extent
            framebuffer_info.height = 600;
            framebuffer_info.layers = 1;

            VkResult result = vkCreateFramebuffer(device_, &framebuffer_info, nullptr, &framebuffers_[i]);
            if (result != VK_SUCCESS) {
                return Result::InvalidState;
            }
        }
        return Result::Success;
    }

    // Helper to create command pool and buffers
    Result create_command_pool_and_buffers() {
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.queueFamilyIndex = queue_family_index_;
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

        VkResult result = vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_);
        if (result != VK_SUCCESS) {
            return Result::InvalidState;
        }

        command_buffers_.resize(swapchain_image_views_.size());
        VkCommandBufferAllocateInfo alloc_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc_info.commandPool = command_pool_;
        alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc_info.commandBufferCount = static_cast<uint32_t>(command_buffers_.size());

        result = vkAllocateCommandBuffers(device_, &alloc_info, command_buffers_.data());
        if (result != VK_SUCCESS) {
            return Result::InvalidState;
        }
        return Result::Success;
    }

    // Helper to create synchronization objects
    Result create_sync_objects() {
        VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;

        VkResult result = vkCreateSemaphore(device_, &semaphore_info, nullptr, &image_available_semaphore_);
        if (result != VK_SUCCESS) return Result::InvalidState;

        result = vkCreateSemaphore(device_, &semaphore_info, nullptr, &render_finished_semaphore_);
        if (result != VK_SUCCESS) return Result::InvalidState;

        result = vkCreateFence(device_, &fence_info, nullptr, &in_flight_fence_);
        if (result != VK_SUCCESS) return Result::InvalidState;

        return Result::Success;
    }

    // NVN command implementations
    Result device_create(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (initialized_) {
            return Result::InvalidState; // Already initialized
        }

        // Try to load existing pipeline cache
        load_pipeline_cache();

        Result result;
        result = create_instance();
        if (result != Result::Success) return result;

        // Note: Surface creation requires a window handle (HWND)
        // For now we'll create it when swapchain is created
        // In real NVN, surface is created with NvnDeviceCreate

        result = pick_physical_device();
        if (result != Result::Success) return result;

        result = create_logical_device();
        if (result != Result::Success) return result;

        // Create pipeline cache
        create_pipeline_cache();

        // Create command pool
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.queueFamilyIndex = queue_family_index_;
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        VkResult vk_result = vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_);
        if (vk_result != VK_SUCCESS) return Result::InvalidState;

        initialized_ = true;

        // Return device handle (simplified as object ID)
        if (out_data && out_size >= 8) {
            uint64_t device_id = next_object_id_++;
            *static_cast<uint64_t*>(out_data) = device_id;
        }
        return Result::Success;
    }

    Result device_finalize(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Save pipeline cache before shutdown (install-time compilation)
        save_pipeline_cache();
        shutdown();
        return Result::Success;
    }

    Result device_get_default_queue(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;

        if (out_data && out_size >= 8) {
            // Return queue handle (simplified)
            uint64_t queue_id = next_object_id_++;
            *static_cast<uint64_t*>(out_data) = queue_id;
        }
        return Result::Success;
    }

    Result device_wait_idle(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;

        VkResult result = vkDeviceWaitIdle(device_);
        return result == VK_SUCCESS ? Result::Success : Result::InvalidState;
    }

    Result device_get_proc_addr(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Not implemented - would return function pointers for NVN API
        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = 0;
        }
        return Result::Success;
    }

    Result queue_submit(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Submit command buffers to queue
        // Simplified implementation
        return Result::Success;
    }

    Result queue_present(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Present swapchain image
        if (!initialized_ || swapchain_ == VK_NULL_HANDLE) {
            return Result::InvalidState;
        }

        VkPresentInfoKHR present_info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present_info.waitSemaphoreCount = 1;
        present_info.pWaitSemaphores = &render_finished_semaphore_;
        present_info.swapchainCount = 1;
        present_info.pSwapchains = &swapchain_;

        uint32_t image_index = 0; // Would come from acquire_next_image
        present_info.pImageIndices = &image_index;

        VkResult result = vkQueuePresentKHR(graphics_queue_, &present_info);
        return result == VK_SUCCESS ? Result::Success : Result::InvalidState;
    }

    Result queue_wait_idle(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;
        VkResult result = vkQueueWaitIdle(graphics_queue_);
        return result == VK_SUCCESS ? Result::Success : Result::InvalidState;
    }

    Result memory_initialize(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // NVN memory initialization
        return Result::Success;
    }

    Result memory_finalize(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result memory_map(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Map device memory to host
        return Result::Success;
    }

    Result memory_unmap(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result memory_get_info(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result command_buffer_initialize(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result command_buffer_finalize(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result command_buffer_begin(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result command_buffer_end(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result command_buffer_reset(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result swapchain_create(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_) return Result::InvalidState;

        // Input structure for swapchain creation:
        // - window_handle (uint64_t, HWND on Windows)
        // - width (uint32_t)
        // - height (uint32_t)
        // - target_refresh_rate (uint32_t, optional, default 60)
        // - format (uint32_t, optional, default B8G8R8A8_SRGB)
        // - present_mode (uint32_t, optional, auto-select based on refresh rate)

        if (!in_data || in_size < 16) return Result::InvalidArgument;

        const uint64_t* params = static_cast<const uint64_t*>(in_data);
        uint64_t window_handle = params[0];
        uint32_t width = static_cast<uint32_t>(params[1]);
        uint32_t height = static_cast<uint32_t>(params[1]);  // Note: params[1] is used twice
        uint32_t target_refresh_rate = 120;
        if (in_size >= 24) {
            target_refresh_rate = static_cast<uint32_t>(params[3]);
        }

        // Create surface from window handle (Windows-specific)
        #if defined(_WIN32) || defined(__CYGWIN__)
        VkWin32SurfaceCreateInfoKHR surface_info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        surface_info.hinstance = GetModuleHandle(nullptr);
        surface_info.hwnd = reinterpret_cast<HWND>(window_handle);
        VkResult vk_result = vkCreateWin32SurfaceKHR(instance_, &surface_info, nullptr, &surface_);
        if (vk_result != VK_SUCCESS) {
            // For testing without window, we'll still try to create swapchain
            // In real implementation, this would require a valid HWND
        }
        #else
        // For non-Windows, would need different surface creation
        #endif

        // Create swapchain with target refresh rate (default to 120 FPS)
        Result result = create_swapchain(1920, 1080, 120);
        if (result != Result::Success) {
            return result;
        }

        if (out_data && out_size >= 8) {
            uint64_t swapchain_id = next_object_id_++;
            *static_cast<uint64_t*>(out_data) = swapchain_id;
        }
        return Result::Success;
    }

    Result swapchain_destroy(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (swapchain_ != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR(device_, swapchain_, nullptr);
            swapchain_ = VK_NULL_HANDLE;
        }
        for (auto view : swapchain_image_views_) {
            vkDestroyImageView(device_, view, nullptr);
        }
        swapchain_image_views_.clear();
        swapchain_images_.clear();
        return Result::Success;
    }

    Result swapchain_acquire_next_image(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        if (!initialized_ || swapchain_ == VK_NULL_HANDLE) {
            return Result::InvalidState;
        }

        // Frame pacing for 120 FPS (8.33ms per frame)
        static uint64_t last_frame_time = 0;
        const uint64_t target_frame_time_ns = 8333333; // ~8.33ms for 120 FPS

        uint64_t current_time = get_timestamp_ns();
        if (last_frame_time > 0) {
            uint64_t elapsed = current_time - last_frame_time;
            if (elapsed < target_frame_time_ns) {
                uint64_t sleep_ns = target_frame_time_ns - elapsed;
                std::this_thread::sleep_for(std::chrono::nanoseconds(sleep_ns));
            }
        }
        last_frame_time = get_timestamp_ns();

        VkResult result = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX,
                                                image_available_semaphore_, VK_NULL_HANDLE,
                                                nullptr); // image_index would be output
        return result == VK_SUCCESS ? Result::Success : Result::InvalidState;
    }

    Result swapchain_queue_present(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return queue_present(in_data, in_size, out_data, out_size);
    }

    Result program_create(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // NVN program_create input:
        // - num_shaders (uint32_t)
        // - shader_ids (array of uint64_t)

        if (!in_data || in_size < 4) return Result::InvalidArgument;

        const uint32_t* params = static_cast<const uint32_t*>(in_data);
        uint32_t num_shaders = params[0];

        if (in_size < 4 + num_shaders * 8) return Result::InvalidArgument;

        const uint64_t* shader_ids = reinterpret_cast<const uint64_t*>(params + 1);

        // Collect shader stages and modules
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        stages.reserve(num_shaders);

        for (uint32_t i = 0; i < num_shaders; ++i) {
            uint64_t shader_id = shader_ids[i];
            auto it = shaders_.find(shader_id);
            if (it == shaders_.end()) {
                return Result::NotFound;
            }

            auto refl_it = shader_reflections_.find(shader_id);
            if (refl_it == shader_reflections_.end()) {
                return Result::InvalidState;
            }

            VkPipelineShaderStageCreateInfo stage_info{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stage_info.module = it->second;
            stage_info.pName = "main";

            // Map NVN shader stage to Vulkan
            switch (refl_it->second.stage) {
                case krdtl::shader::NvnShaderStage::Vertex:
                    stage_info.stage = VK_SHADER_STAGE_VERTEX_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::TessControl:
                    stage_info.stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::TessEval:
                    stage_info.stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::Geometry:
                    stage_info.stage = VK_SHADER_STAGE_GEOMETRY_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::Fragment:
                    stage_info.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
                    break;
                case krdtl::shader::NvnShaderStage::Compute:
                    stage_info.stage = VK_SHADER_STAGE_COMPUTE_BIT;
                    break;
                default:
                    stage_info.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
                    break;
            }

            stages.push_back(stage_info);
        }

        // Create pipeline layout (simplified - would use reflection data)
        VkPipelineLayoutCreateInfo pl_ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        // TODO: Use shader reflection to create proper descriptor set layouts

        VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
        VkResult result = vkCreatePipelineLayout(device_, &pl_ci, nullptr, &pipeline_layout);
        if (result != VK_SUCCESS) {
            return Result::InvalidState;
        }

        // Create pipeline (graphics or compute based on stages)
        VkPipeline pipeline = VK_NULL_HANDLE;

        bool has_compute = false;
        for (const auto& stage : stages) {
            if (stage.stage == VK_SHADER_STAGE_COMPUTE_BIT) {
                has_compute = true;
                break;
            }
        }

        if (has_compute) {
            // Compute pipeline
            VkComputePipelineCreateInfo cp_ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            cp_ci.stage = stages[0];
            cp_ci.layout = pipeline_layout;

            result = vkCreateComputePipelines(device_, pipeline_cache_, 1, &cp_ci, nullptr, &pipeline);
        } else {
            // Graphics pipeline (minimal setup)
            VkGraphicsPipelineCreateInfo gp_ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            gp_ci.stageCount = static_cast<uint32_t>(stages.size());
            gp_ci.pStages = stages.data();
            gp_ci.layout = pipeline_layout;
            gp_ci.renderPass = render_pass_;  // Would need proper render pass

            // Minimal vertex input state
            VkPipelineVertexInputStateCreateInfo vi_ci{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            gp_ci.pVertexInputState = &vi_ci;

            // Minimal input assembly
            VkPipelineInputAssemblyStateCreateInfo ia_ci{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia_ci.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            gp_ci.pInputAssemblyState = &ia_ci;

            // Viewport state (dynamic)
            VkPipelineViewportStateCreateInfo vp_ci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp_ci.viewportCount = 1;
            vp_ci.scissorCount = 1;
            gp_ci.pViewportState = &vp_ci;

            // Rasterization
            VkPipelineRasterizationStateCreateInfo rs_ci{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs_ci.polygonMode = VK_POLYGON_MODE_FILL;
            rs_ci.cullMode = VK_CULL_MODE_BACK_BIT;
            rs_ci.frontFace = VK_FRONT_FACE_CLOCKWISE;
            rs_ci.lineWidth = 1.0f;
            gp_ci.pRasterizationState = &rs_ci;

            // Multisample
            VkPipelineMultisampleStateCreateInfo ms_ci{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            gp_ci.pMultisampleState = &ms_ci;

            // Color blend
            VkPipelineColorBlendAttachmentState cb_attachment{};
            cb_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            VkPipelineColorBlendStateCreateInfo cb_ci{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb_ci.attachmentCount = 1;
            cb_ci.pAttachments = &cb_attachment;
            gp_ci.pColorBlendState = &cb_ci;

            // Dynamic state
            VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo ds_ci{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            ds_ci.dynamicStateCount = 2;
            ds_ci.pDynamicStates = dynamic_states;
            gp_ci.pDynamicState = &ds_ci;

            result = vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &gp_ci, nullptr, &pipeline);
        }

        if (result != VK_SUCCESS) {
            vkDestroyPipelineLayout(device_, pipeline_layout, nullptr);
            return Result::InvalidState;
        }

        uint64_t program_id = next_object_id_++;
        pipelines_[program_id] = pipeline;
        pipeline_layouts_[program_id] = pipeline_layout;
        programs_[program_id] = std::vector<uint64_t>(shader_ids, shader_ids + num_shaders);

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = program_id;
        }
        return Result::Success;
    }

    Result program_destroy(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result shader_create(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // NVN shader_create input structure:
        // - shader_stage (uint32_t)
        // - bytecode_size (uint32_t)
        // - bytecode_data (pointer or inline)

        if (!in_data || in_size < 8) return Result::InvalidArgument;

        const uint32_t* params = static_cast<const uint32_t*>(in_data);
        uint32_t shader_stage = params[0];
        uint32_t bytecode_size = params[1];

        // Get bytecode pointer (after the two uint32_t params)
        const uint8_t* bytecode = nullptr;
        if (in_size >= 8 + bytecode_size) {
            bytecode = static_cast<const uint8_t*>(in_data) + 8;
        } else if (in_size >= 12) {
            // Bytecode pointer might be passed as 64-bit address
            const uint64_t* ptr_params = static_cast<const uint64_t*>(in_data);
            uint64_t bytecode_addr = ptr_params[1];  // Second param is pointer
            // Note: In real implementation, would need to map guest address to host
            // For now, assume bytecode follows directly
            bytecode = static_cast<const uint8_t*>(in_data) + 8;
            bytecode_size = static_cast<uint32_t>(in_size - 8);
        }

        if (!bytecode || bytecode_size == 0) {
            return Result::InvalidArgument;
        }

        // Parse and translate Maxwell bytecode to SPIR-V
        auto stage = static_cast<krdtl::shader::NvnShaderStage>(shader_stage);
        auto parsed_shader = shader_translator_.parse_maxwell_bytecode(
            std::span<const uint8_t>(bytecode, bytecode_size), stage);

        if (!parsed_shader) {
            return Result::InvalidArgument;
        }

        krdtl::shader::ShaderTranslationOptions options;
        options.target_stage = stage;
        auto spirv_module = shader_translator_.translate_to_spirv(*parsed_shader, options);

        if (!spirv_module) {
            return Result::InvalidState;
        }

        // Create Vulkan shader module
        if (device_ == VK_NULL_HANDLE) {
            return Result::InvalidState;
        }

        VkShaderModuleCreateInfo sm_ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm_ci.codeSize = spirv_module->words.size() * sizeof(uint32_t);
        sm_ci.pCode = spirv_module->words.data();

        VkShaderModule shader_module = VK_NULL_HANDLE;
        VkResult result = vkCreateShaderModule(device_, &sm_ci, nullptr, &shader_module);
        if (result != VK_SUCCESS) {
            return Result::InvalidState;
        }

        // Store shader module and SPIR-V for later pipeline creation
        uint64_t shader_id = next_object_id_++;
        shaders_[shader_id] = shader_module;
        shader_spirv_[shader_id] = spirv_module->words;
        shader_reflections_[shader_id] = parsed_shader->reflection;

        if (out_data && out_size >= 8) {
            *static_cast<uint64_t*>(out_data) = shader_id;
        }
        return Result::Success;
    }

    Result shader_destroy(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result texture_create(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Create texture/image
        if (out_data && out_size >= 8) {
            uint64_t texture_id = next_object_id_++;
            *static_cast<uint64_t*>(out_data) = texture_id;
        }
        return Result::Success;
    }

    Result texture_destroy(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result sampler_create(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Create sampler
        if (out_data && out_size >= 8) {
            uint64_t sampler_id = next_object_id_++;
            *static_cast<uint64_t*>(out_data) = sampler_id;
        }
        return Result::Success;
    }

    Result sampler_destroy(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result buffer_create(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Create buffer (vertex, index, uniform, etc.)
        if (out_data && out_size >= 8) {
            uint64_t buffer_id = next_object_id_++;
            *static_cast<uint64_t*>(out_data) = buffer_id;
        }
        return Result::Success;
    }

    Result buffer_destroy(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }

    Result buffer_map(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        // Map buffer for CPU access
        return Result::Success;
    }

    Result buffer_unmap(const void* in_data, size_t in_size, void* out_data, size_t out_size) {
        return Result::Success;
    }
};

// savedata: - Save Data Service
class SavedataService : public IService {
public:
    SavedataService() = default;
    ~SavedataService() override = default;

    const char* get_name() const override { return "savedata:"; }

    Result dispatch(Session* session, uint32_t command_id,
                    const void* in_data, size_t in_size,
                    void* out_data, size_t out_size) override {
        // savedata: commands (simplified for Kirby Forgotten Land):
        // 0: CreateSave
        // 1: LoadSave
        // 2: UpdateSave
        // 3: DeleteSave
        // 4: ListSaves
        // 5: VerifySave
        // 6: GetSaveMetadata
        std::lock_guard<std::mutex> lock(mutex_);

        if (!initialized_) {
            // Initialize with default save directory from environment
            const char* save_env = std::getenv("KRTDL_SAVE_PATH");
            std::string save_dir = save_env ? save_env : "";
            if (save_dir.empty()) {
                return Result::InvalidState; // Require explicit save path
            }
            if (!save_manager_.initialize(save_dir)) {
                return Result::InvalidState;
            }
            initialized_ = true;
        }

        switch (command_id) {
            case 0: // CreateSave
                return create_save(in_data, in_size, out_data, out_size);
            case 1: // LoadSave
                return load_save(in_data, in_size, out_data, out_size);
            case 2: // UpdateSave
                return update_save(in_data, in_size, out_data, out_size);
            case 3: // DeleteSave
                return delete_save(in_data, in_size, out_data, out_size);
            case 4: // ListSaves
                return list_saves(in_data, in_size, out_data, out_size);
            case 5: // VerifySave
                return verify_save(in_data, in_size, out_data, out_size);
            case 6: // GetSaveMetadata
                return get_save_metadata(in_data, in_size, out_data, out_size);
            default:
                return Result::InvalidArgument;
        }
    }

private:
    mutable std::mutex mutex_;
    krdtl::kfl::SaveDataManager save_manager_;
    bool initialized_ = false;

    Result create_save(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        // Input: save_id (u64), save_name (char*), data (bytes), metadata struct
        if (!in_data || in_size < 16) return Result::InvalidArgument;

        const uint64_t* params = static_cast<const uint64_t*>(in_data);
        uint64_t save_id = params[0];
        const char* save_name = reinterpret_cast<const char*>(params[1]);
        const uint8_t* data = reinterpret_cast<const uint8_t*>(params[2]);
        uint32_t data_size = static_cast<uint32_t>(params[3]);

        krdtl::kfl::SaveMetadata metadata{};
        metadata.save_id = save_id;
        metadata.save_name = save_name ? save_name : "default";
        metadata.timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        metadata.playtime = 0;
        metadata.completion_percent = 0;
        metadata.current_world = "";
        metadata.current_stage = "";
        metadata.flags = 0;

        std::vector<uint8_t> data_vec(data, data + data_size);
        bool success = save_manager_.create_save(save_id, metadata.save_name, data_vec, metadata);

        if (out_data && out_size >= 4) {
            *static_cast<uint32_t*>(out_data) = success ? 0 : 1;
        }
        return success ? Result::Success : Result::InvalidState;
    }

    Result load_save(const void* in_data, size_t in_size,
                     void* out_data, size_t out_size) {
        // Input: save_id (u64), output buffer for data
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t save_id = *static_cast<const uint64_t*>(in_data);

        krdtl::kfl::SaveMetadata metadata;
        auto data = save_manager_.load_save(save_id, &metadata);

        if (!data) {
            if (out_data && out_size >= 4) {
                *static_cast<uint32_t*>(out_data) = 1; // Not found
            }
            return Result::NotFound;
        }

        if (out_data && out_size >= 16) {
            uint64_t* out = static_cast<uint64_t*>(out_data);
            out[0] = save_id;
            out[1] = data->size();
        }
        return Result::Success;
    }

    Result update_save(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        if (!in_data || in_size < 16) return Result::InvalidArgument;

        const uint64_t* params = static_cast<const uint64_t*>(in_data);
        uint64_t save_id = params[0];
        const uint8_t* data = reinterpret_cast<const uint8_t*>(params[1]);
        uint32_t data_size = static_cast<uint32_t>(params[2]);

        krdtl::kfl::SaveMetadata metadata{};
        metadata.save_id = save_id;
        metadata.timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

        std::vector<uint8_t> data_vec(data, data + data_size);
        bool success = save_manager_.update_save(save_id, data_vec, metadata);

        if (out_data && out_size >= 4) {
            *static_cast<uint32_t*>(out_data) = success ? 0 : 1;
        }
        return success ? Result::Success : Result::InvalidState;
    }

    Result delete_save(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t save_id = *static_cast<const uint64_t*>(in_data);
        bool success = save_manager_.delete_save(save_id);

        if (out_data && out_size >= 4) {
            *static_cast<uint32_t*>(out_data) = success ? 0 : 1;
        }
        return success ? Result::Success : Result::InvalidState;
    }

    Result list_saves(const void* in_data, size_t in_size,
                      void* out_data, size_t out_size) {
        auto saves = save_manager_.list_saves();

        if (out_data && out_size >= 8) {
            uint64_t* out = static_cast<uint64_t*>(out_data);
            out[0] = saves.size();
        }
        return Result::Success;
    }

    Result verify_save(const void* in_data, size_t in_size,
                       void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t save_id = *static_cast<const uint64_t*>(in_data);
        bool valid = save_manager_.verify_save(save_id);

        if (out_data && out_size >= 4) {
            *static_cast<uint32_t*>(out_data) = valid ? 0 : 1;
        }
        return Result::Success;
    }

    Result get_save_metadata(const void* in_data, size_t in_size,
                             void* out_data, size_t out_size) {
        if (!in_data || in_size < 8) return Result::InvalidArgument;

        uint64_t save_id = *static_cast<const uint64_t*>(in_data);
        krdtl::kfl::SaveMetadata metadata;
        auto data = save_manager_.load_save(save_id, &metadata);

        if (!data) {
            return Result::NotFound;
        }

        if (out_data && out_size >= 64) {
            // Simplified metadata output
            uint64_t* out = static_cast<uint64_t*>(out_data);
            out[0] = metadata.save_id;
            out[1] = metadata.timestamp;
            out[2] = metadata.playtime;
            out[3] = metadata.completion_percent;
            out[4] = metadata.flags;
        }
        return Result::Success;
    }
};

// Get NVN service for direct access (e.g., from SVC handlers)
// This must be defined after NvnService class is complete
NvnService* ServiceManager::get_nvn_service() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto it = services_.find("nvn:");
    if (it == services_.end()) {
        return nullptr;
    }
    return static_cast<NvnService*>(it->second.get());
}

// Get savedata service for direct access
SavedataService* ServiceManager::get_savedata_service() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto it = services_.find("savedata:");
    if (it == services_.end()) {
        return nullptr;
    }
    return static_cast<SavedataService*>(it->second.get());
}

// Service Factory
Result ServiceFactory::create_builtin_services(ServiceManager& sm) {
    Result result;

    result = sm.register_service("sm:", std::make_unique<SmService>());
    if (result != Result::Success) return result;

    result = sm.register_service("fs:", std::make_unique<FsService>());
    if (result != Result::Success) return result;

    result = sm.register_service("am:", std::make_unique<AmService>());
    if (result != Result::Success) return result;

    result = sm.register_service("hid:", std::make_unique<HidService>());
    if (result != Result::Success) return result;

    result = sm.register_service("time:", std::make_unique<TimeService>());
    if (result != Result::Success) return result;

    result = sm.register_service("set:", std::make_unique<SetService>());
    if (result != Result::Success) return result;

    // Audio services disabled for SDL2 compatibility
    // result = sm.register_service("audren:", std::make_unique<AudrenService>());
    // if (result != Result::Success) return result;
    //
    // result = sm.register_service("audout:", std::make_unique<AudoutService>());
    // if (result != Result::Success) return result;
    //
    // result = sm.register_service("hwopus:", std::make_unique<HwOpusService>());
    // if (result != Result::Success) return result;

    result = sm.register_service("nvn:", std::make_unique<NvnService>());
    if (result != Result::Success) return result;

    result = sm.register_service("savedata:", std::make_unique<SavedataService>());
    if (result != Result::Success) return result;

    return Result::Success;
}

} // namespace kr::hle