// Small file-system helpers shared by the loader (no std::filesystem).

#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

namespace krdtl::game::detail {

inline bool FileExists(const std::string& path) {
#ifdef _WIN32
    // Use the 64-bit stat on Windows: plain stat() fails for files over 2 GiB.
    struct _stat64 st;
    return _stat64(path.c_str(), &st) == 0 && (st.st_mode & _S_IFREG) != 0;
#else
    struct stat st;
    return stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFREG) != 0;
#endif
}

inline bool DirectoryExists(const std::string& path) {
#ifdef _WIN32
    struct _stat64 st;
    return _stat64(path.c_str(), &st) == 0 && (st.st_mode & _S_IFDIR) != 0;
#else
    struct stat st;
    return stat(path.c_str(), &st) == 0 && (st.st_mode & S_IFDIR) != 0;
#endif
}

inline std::string JoinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == '/' || a.back() == '\\') return a + b;
    return a + "/" + b;
}

inline bool EnsureDirectory(const std::string& path) {
    if (path.empty()) return false;
    if (DirectoryExists(path)) return true;

    std::string current;
    size_t i = 0;
    if (path.size() >= 2 && path[1] == ':') {
        current = path.substr(0, 2);
        i = 2;
    }
    if (i < path.size() && (path[i] == '/' || path[i] == '\\')) {
        current += '/';
        ++i;
    }

    while (i < path.size()) {
        size_t next = path.find_first_of("/\\", i);
        std::string part = path.substr(i, next == std::string::npos ? std::string::npos : next - i);
        if (!part.empty()) {
            if (!current.empty() && current.back() != '/' && current.back() != '\\') current += '/';
            current += part;
            if (!DirectoryExists(current)) {
#ifdef _WIN32
                if (_mkdir(current.c_str()) != 0 && !DirectoryExists(current)) return false;
#else
                if (mkdir(current.c_str(), 0755) != 0 && !DirectoryExists(current)) return false;
#endif
            }
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return DirectoryExists(path);
}

inline bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& out,
                          size_t max_size = 256u * 1024u * 1024u) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long size = ftell(f);
    if (size < 0 || static_cast<size_t>(size) > max_size) { fclose(f); return false; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
    out.resize(static_cast<size_t>(size));
    size_t read = out.empty() ? 0 : fread(out.data(), 1, out.size(), f);
    fclose(f);
    return read == out.size();
}

inline bool WriteWholeFile(const std::string& path, const std::vector<uint8_t>& data) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    size_t written = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    return written == data.size();
}

} // namespace krdtl::game::detail
