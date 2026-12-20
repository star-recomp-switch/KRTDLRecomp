// Read-only NSP (PFS0) and XCI (HFS0) container readers.
// Game files are supplied by the user; this code only reads them.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace krdtl::game {

struct PartitionEntry {
    std::string name;
    uint64_t offset = 0; // relative to the partition's file-data start
    uint64_t size = 0;
    uint32_t hash_size = 0;
};

// Handles both PFS0 (NSP packages) and HFS0 (XCI partitions).
class PartitionFs {
public:
    bool Open(const std::string& path, uint64_t offset = 0, uint64_t limit = 0,
              std::string* error = nullptr);
    bool OpenMemory(std::vector<uint8_t> data, size_t offset = 0, std::string* error = nullptr);

    bool IsOpen() const { return open_; }
    bool IsHfs0() const { return hfs0_; }
    uint64_t BaseOffset() const { return base_offset_; }
    uint64_t DataOffset() const { return data_offset_; }
    uint64_t Size() const { return total_size_; }

    const std::vector<PartitionEntry>& Entries() const { return entries_; }
    const PartitionEntry* Find(const std::string& name) const;

    bool ReadFile(const PartitionEntry& entry, uint64_t rel_offset, uint64_t size,
                  std::vector<uint8_t>& out, std::string* error = nullptr) const;
    bool ReadFile(const std::string& name, std::vector<uint8_t>& out,
                  std::string* error = nullptr) const;
    bool ExtractFile(const PartitionEntry& entry, const std::string& out_path,
                     std::string* error = nullptr) const;
    bool ExtractAll(const std::string& out_dir, std::string* error = nullptr) const;

    static bool IsSafeFileName(const std::string& name);

private:
    bool ParseHeader(const uint8_t* header, std::string* error);

    std::string path_;
    bool open_ = false;
    bool hfs0_ = false;
    bool in_memory_ = false;
    uint64_t base_offset_ = 0;
    uint64_t data_offset_ = 0;
    uint64_t total_size_ = 0;
    std::vector<uint8_t> memory_;
    std::vector<PartitionEntry> entries_;
};

// Reads the card header of an XCI file and opens its root partition.
class XciImage {
public:
    bool Open(const std::string& path, std::string* error = nullptr);
    bool IsOpen() const { return open_; }
    uint64_t RootOffset() const { return root_offset_; }
    uint64_t RootSize() const { return root_size_; }
    const PartitionFs& Root() const { return root_; }
    std::optional<PartitionFs> OpenPartition(const std::string& name,
                                             std::string* error = nullptr) const;
    std::optional<PartitionFs> OpenSecurePartition(std::string* error = nullptr) const;

private:
    std::string path_;
    bool open_ = false;
    uint64_t root_offset_ = 0;
    uint64_t root_size_ = 0;
    PartitionFs root_;
};

} // namespace krdtl::game
