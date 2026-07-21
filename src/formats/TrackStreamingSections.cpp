#include "formats/TrackStreamingSections.h"
#include "core/Logger.h"
#include <cstring>

namespace nfsmw {

Result<StreamingSectionTable> StreamingSectionTableParser::Parse(
    std::span<const uint8_t> payload, uint64_t absOffset)
{
    StreamingSectionTable table;
    table.chunkPayloadOffset = absOffset;

    if (payload.size() % kStreamingEntrySize != 0) {
        LOG_WARN("StreamingSectionTable: payload size {} is not a multiple of {}",
                 payload.size(), kStreamingEntrySize);
    }

    const size_t n = payload.size() / kStreamingEntrySize;
    table.entries.reserve(n);

    for (size_t i = 0; i < n; ++i) {
        const uint8_t* e = payload.data() + i * kStreamingEntrySize;
        StreamingSectionEntry entry;

        const char* nm = reinterpret_cast<const char*>(e);
        entry.name.assign(nm, strnlen(nm, 8));
        std::memcpy(&entry.number, e + 8, 4);
        std::memcpy(&entry.offset, e + 20, 4);
        std::memcpy(&entry.size,   e + 24, 4);
        entry.entryFileOffset = absOffset + i * kStreamingEntrySize;
        std::memcpy(entry.raw.data(), e, kStreamingEntrySize);

        table.entries.push_back(std::move(entry));
    }

    LOG_INFO("StreamingSectionTable: {} sections", table.entries.size());
    return Result<StreamingSectionTable>::Ok(std::move(table));
}

} // namespace nfsmw
