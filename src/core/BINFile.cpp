#include "core/BINFile.h"
#include "core/Logger.h"
#include <fstream>

namespace nfsmw {

Result<void> BINFile::Load(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f)
        return Result<void>::Err("Cannot open file: " + path.string());

    const std::streamsize size = f.tellg();
    if (size <= 0)
        return Result<void>::Err("File is empty: " + path.string());

    f.seekg(0, std::ios::beg);
    data_.resize(static_cast<size_t>(size));

    if (!f.read(reinterpret_cast<char*>(data_.data()), size))
        return Result<void>::Err("Read error: " + path.string());

    path_ = path;
    LOG_INFO("BINFile: loaded {} ({} bytes)", path.filename().string(), data_.size());
    return Result<void>::Ok();
}

Result<void> BINFile::LoadSlice(const std::filesystem::path& path, uint64_t offset, uint64_t size) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f)
        return Result<void>::Err("Cannot open file: " + path.string());

    const uint64_t fileSize = static_cast<uint64_t>(f.tellg());
    if (offset + size > fileSize)
        return Result<void>::Err("Slice out of range: " + path.string() +
                                 " offset=" + std::to_string(offset) +
                                 " size=" + std::to_string(size) +
                                 " fileSize=" + std::to_string(fileSize));

    f.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    data_.resize(static_cast<size_t>(size));

    if (!f.read(reinterpret_cast<char*>(data_.data()), static_cast<std::streamsize>(size)))
        return Result<void>::Err("Read error: " + path.string());

    path_ = path;
    LOG_DEBUG("BINFile: loaded slice of {} (offset={}, {} bytes)",
              path.filename().string(), offset, data_.size());
    return Result<void>::Ok();
}

} // namespace nfsmw
