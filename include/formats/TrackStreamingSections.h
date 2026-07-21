#pragma once
#include "Common.h"
#include "core/ChunkReader.h"
#include <vector>
#include <string>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// Master track file section table (chunk 0x00034110 in e.g. TRACKS/L2RA.BUN).
// 92 bytes per entry, verified against retail data:
//   +0  char name[8]        e.g. "X0", "Z0", "Y6"
//   +8  u32 sectionNumber   e.g. 2400, 2600, 2500
//   +12 u32 unknown0
//   +16 u32 unknown1 (1)
//   +20 u32 streamOffset    byte offset into STREAM<track>.BUN
//   +24 u32 size0           (sizes 0/1/2 are identical on retail PC data)
//   +28 u32 size1
//   +32 u32 size2
//   +36 u32 unknown2
//   +40 .. preserved raw
// ─────────────────────────────────────────────────────────────────────────────

struct StreamingSectionEntry {
    std::string name;            ///< short label from the table
    uint32_t    number   = 0;    ///< section number (e.g. 2600)
    uint32_t    offset   = 0;    ///< byte offset into the stream BUN
    uint32_t    size     = 0;    ///< byte size of the section blob
    uint64_t    entryFileOffset = 0; ///< offset of this 92B entry in the master file
    std::array<uint8_t, 92> raw{};   ///< full record (round-trip)
};

constexpr size_t kStreamingEntrySize = 92;

struct StreamingSectionTable {
    std::vector<StreamingSectionEntry> entries;
    uint64_t  chunkPayloadOffset = 0;  ///< abs offset of the 0x00034110 payload

    const StreamingSectionEntry* FindByNumber(uint32_t number) const {
        for (const auto& e : entries)
            if (e.number == number) return &e;
        return nullptr;
    }
};

class StreamingSectionTableParser {
public:
    static Result<StreamingSectionTable> Parse(std::span<const uint8_t> payload,
                                               uint64_t absOffset = 0);
};

} // namespace nfsmw
