#include "krdtl/game/container.h"

#include "loader_util.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>

namespace krdtl::game {

namespace {

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadLe64(const uint8_t* p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | p[i];
    return value;
}

bool CopyFileRange(const std::string& path, uint64_t offset, uint64_t size,
                   const std::string& out_path, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot create " + out_path;
        return false;
    }
    in.seekg(static_cast<std::streamoff>(offset));
    std::vector<char> buffer(64 * 1024);
    uint64_t remaining = size;
    while (remaining > 0 && in) {
        size_t chunk = static_cast<size_t>(std::min<uint64_t>(remaining, buffer.size()));
        in.read(buffer.data(), static_cast<std::streamsize>(chunk));
        if (in.gcount() != static_cast<std::streamsize>(chunk)) {
            if (error) *error = "short read from " + path;
            return false;
        }
        out.write(buffer.data(), static_cast<std::streamsize>(chunk));
        remaining -= chunk;
    }
    if (!out) {
        if (error) *error = "write failed for " + out_path;
        return false;
    }
    return true;
}

} // namespace

bool PartitionFs::IsSafeFileName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\0') return false;
        if (static_cast<unsigned char>(c) < 0x20) return false;
    }
    return true;
}

bool PartitionFs::ParseHeader(const uint8_t* header, std::string* error) {
    const bool is_hfs0 = std::memcmp(header, "HFS0", 4) == 0;
    const bool is_pfs0 = std::memcmp(header, "PFS0", 4) == 0;
    if (!is_hfs0 && !is_pfs0) {
        if (error) *error = "not a PFS0 or HFS0 container";
        return false;
    }

    const uint64_t count = ReadLe32(header + 4);
    const uint64_t string_table_size = ReadLe32(header + 8);
    const uint64_t entry_size = is_hfs0 ? 0x40 : 0x18;

    if (count > 100000 || string_table_size > 16u * 1024u * 1024u) {
        if (error) *error = "container header is out of range";
        return false;
    }
    if (count * entry_size + string_table_size > total_size_ - 0x10) {
        if (error) *error = "container table is larger than the container";
        return false;
    }

    const uint64_t table_size = 0x10 + count * entry_size + string_table_size;
    std::vector<uint8_t> table(static_cast<size_t>(table_size));
    if (in_memory_) {
        std::memcpy(table.data(), memory_.data() + base_offset_, table.size());
    } else {
        std::ifstream in(path_, std::ios::binary);
        if (!in) {
            if (error) *error = "cannot open " + path_;
            return false;
        }
        in.seekg(static_cast<std::streamoff>(base_offset_));
        in.read(reinterpret_cast<char*>(table.data()), static_cast<std::streamsize>(table.size()));
        if (in.gcount() != static_cast<std::streamsize>(table.size())) {
            if (error) *error = "short read of container header";
            return false;
        }
    }

    const uint64_t strings_start = 0x10 + count * entry_size;
    const uint64_t data_size = total_size_ - table_size;
    entries_.clear();
    entries_.reserve(static_cast<size_t>(count));

    for (uint64_t i = 0; i < count; ++i) {
        const uint8_t* entry = table.data() + 0x10 + i * entry_size;
        PartitionEntry parsed;
        parsed.offset = ReadLe64(entry);
        parsed.size = ReadLe64(entry + 8);
        uint32_t name_offset = ReadLe32(entry + 16);
        parsed.hash_size = is_hfs0 ? ReadLe32(entry + 20) : 0;

        if (name_offset >= string_table_size) {
            if (error) *error = "container entry has an invalid name offset";
            return false;
        }
        const char* name_start = reinterpret_cast<const char*>(table.data() + strings_start + name_offset);
        const char* name_end = static_cast<const char*>(
            std::memchr(name_start, '\0', static_cast<size_t>(string_table_size - name_offset)));
        if (!name_end) {
            if (error) *error = "container entry name is not terminated";
            return false;
        }
        parsed.name.assign(name_start, name_end);

        if (parsed.offset > data_size || parsed.size > data_size - parsed.offset) {
            if (error) *error = "container entry is out of range";
            return false;
        }
        entries_.push_back(std::move(parsed));
    }

    hfs0_ = is_hfs0;
    data_offset_ = base_offset_ + table_size;
    return true;
}

bool PartitionFs::Open(const std::string& path, uint64_t offset, uint64_t limit,
                       std::string* error) {
    *this = PartitionFs();
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    const uint64_t file_size = static_cast<uint64_t>(in.tellg());
    if (offset > file_size || file_size - offset < 0x10) {
        if (error) *error = "container offset is out of range";
        return false;
    }
    const uint64_t available = file_size - offset;
    total_size_ = (limit == 0 || limit > available) ? available : limit;

    std::array<uint8_t, 0x10> header{};
    in.seekg(static_cast<std::streamoff>(offset));
    in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (in.gcount() != static_cast<std::streamsize>(header.size())) {
        if (error) *error = "short read of container header";
        return false;
    }

    path_ = path;
    base_offset_ = offset;
    in_memory_ = false;
    memory_.clear();
    if (!ParseHeader(header.data(), error)) return false;
    open_ = true;
    return true;
}

bool PartitionFs::OpenMemory(std::vector<uint8_t> data, size_t offset, std::string* error) {
    *this = PartitionFs();
    if (offset > data.size() || data.size() - offset < 0x10) {
        if (error) *error = "container buffer is too small";
        return false;
    }
    memory_ = std::move(data);
    base_offset_ = offset;
    in_memory_ = true;
    total_size_ = memory_.size() - offset;
    if (!ParseHeader(memory_.data() + offset, error)) return false;
    open_ = true;
    return true;
}

const PartitionEntry* PartitionFs::Find(const std::string& name) const {
    for (const auto& entry : entries_) {
        if (entry.name == name) return &entry;
    }
    return nullptr;
}

bool PartitionFs::ReadFile(const PartitionEntry& entry, uint64_t rel_offset, uint64_t size,
                           std::vector<uint8_t>& out, std::string* error) const {
    if (!open_) {
        if (error) *error = "container is not open";
        return false;
    }
    if (rel_offset > entry.size || size > entry.size - rel_offset) {
        if (error) *error = "read is outside entry " + entry.name;
        return false;
    }
    out.resize(static_cast<size_t>(size));
    if (size == 0) return true;

    const uint64_t absolute = data_offset_ + entry.offset + rel_offset;
    if (in_memory_) {
        if (absolute > memory_.size() || size > memory_.size() - absolute) {
            if (error) *error = "read is outside the container";
            return false;
        }
        std::memcpy(out.data(), memory_.data() + absolute, out.size());
        return true;
    }

    std::ifstream in(path_, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + path_;
        return false;
    }
    in.seekg(static_cast<std::streamoff>(absolute));
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    if (in.gcount() != static_cast<std::streamsize>(out.size())) {
        if (error) *error = "short read from " + path_;
        return false;
    }
    return true;
}

bool PartitionFs::ReadFile(const std::string& name, std::vector<uint8_t>& out,
                           std::string* error) const {
    const PartitionEntry* entry = Find(name);
    if (!entry) {
        if (error) *error = "container has no entry named " + name;
        return false;
    }
    return ReadFile(*entry, 0, entry->size, out, error);
}

bool PartitionFs::ExtractFile(const PartitionEntry& entry, const std::string& out_path,
                              std::string* error) const {
    if (!IsSafeFileName(entry.name)) {
        if (error) *error = "refusing to extract unsafe file name: " + entry.name;
        return false;
    }
    const size_t slash = out_path.find_last_of("/\\");
    if (slash != std::string::npos) {
        detail::EnsureDirectory(out_path.substr(0, slash));
    }

    if (in_memory_) {
        std::vector<uint8_t> data;
        if (!ReadFile(entry, 0, entry.size, data, error)) return false;
        if (!detail::WriteWholeFile(out_path, data)) {
            if (error) *error = "cannot write " + out_path;
            return false;
        }
        return true;
    }

    return CopyFileRange(path_, data_offset_ + entry.offset, entry.size, out_path, error);
}

bool PartitionFs::ExtractAll(const std::string& out_dir, std::string* error) const {
    if (!detail::EnsureDirectory(out_dir)) {
        if (error) *error = "cannot create directory " + out_dir;
        return false;
    }
    for (const auto& entry : entries_) {
        if (!IsSafeFileName(entry.name)) {
            if (error) *error = "container contains an unsafe file name: " + entry.name;
            return false;
        }
        if (!ExtractFile(entry, detail::JoinPath(out_dir, entry.name), error)) return false;
    }
    return true;
}

bool XciImage::Open(const std::string& path, std::string* error) {
    *this = XciImage();
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    const uint64_t file_size = static_cast<uint64_t>(in.tellg());
    if (file_size < 0x200) {
        if (error) *error = "file is too small to be an XCI image";
        return false;
    }
    std::array<uint8_t, 0x200> header{};
    in.seekg(0);
    in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (in.gcount() != static_cast<std::streamsize>(header.size()) ||
        std::memcmp(header.data() + 0x100, "HEAD", 4) != 0) {
        if (error) *error = "not an XCI image (missing HEAD magic)";
        return false;
    }

    root_offset_ = ReadLe64(header.data() + 0x130);
    root_size_ = ReadLe64(header.data() + 0x138);
    if (root_offset_ == 0 || root_offset_ >= file_size) {
        if (error) *error = "XCI root partition offset is out of range";
        return false;
    }
    if (root_size_ == 0 || root_size_ > file_size - root_offset_) {
        root_size_ = file_size - root_offset_;
    }
    if (!root_.Open(path, root_offset_, root_size_, error)) return false;

    path_ = path;
    open_ = true;
    return true;
}

std::optional<PartitionFs> XciImage::OpenPartition(const std::string& name,
                                                   std::string* error) const {
    if (!open_) {
        if (error) *error = "XCI image is not open";
        return std::nullopt;
    }
    const PartitionEntry* entry = root_.Find(name);
    if (!entry) {
        if (error) *error = "XCI has no partition named " + name;
        return std::nullopt;
    }
    PartitionFs partition;
    if (!partition.Open(path_, root_.DataOffset() + entry->offset, entry->size, error)) {
        return std::nullopt;
    }
    return partition;
}

std::optional<PartitionFs> XciImage::OpenSecurePartition(std::string* error) const {
    return OpenPartition("secure", error);
}

} // namespace krdtl::game
