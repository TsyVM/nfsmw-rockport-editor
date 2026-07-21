#pragma once
#include "Common.h"
#include "core/ChunkReader.h"
#include <filesystem>
#include <vector>

namespace nfsmw {

/// Represents a loaded .BIN or .BUN file (raw uncompressed chunk data).
class BINFile {
public:
    BINFile() = default;

    /// Load from disk. Returns error string if failed.
    Result<void> Load(const std::filesystem::path& path);

    /// Load a byte range [offset, offset+size) from a file on disk.
    Result<void> LoadSlice(const std::filesystem::path& path, uint64_t offset, uint64_t size);

    /// Load from an already-decompressed byte buffer.
    void LoadFromBuffer(std::vector<uint8_t> buffer) { data_ = std::move(buffer); }

    /// Access the raw buffer.
    std::span<const uint8_t> Data() const { return data_; }
    std::vector<uint8_t>&    MutableData() { return data_; }

    /// Is the buffer non-empty?
    bool Valid() const { return !data_.empty(); }

    /// File path (if loaded from disk).
    const std::filesystem::path& Path() const { return path_; }

    /// Size in bytes.
    size_t Size() const { return data_.size(); }

private:
    std::vector<uint8_t>   data_;
    std::filesystem::path  path_;
};

} // namespace nfsmw
