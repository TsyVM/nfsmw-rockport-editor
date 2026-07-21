#pragma once
#include "Common.h"
#include "core/ChunkReader.h"
#include <vector>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// Traffic / pursuit path data (0x80034150 TrackPathManager in the master file).
//
// Like EventTriggers, the record layout is not fully mapped; the chunk is
// preserved byte-exact and node positions are extracted best-effort for
// read-only visualisation.
// ─────────────────────────────────────────────────────────────────────────────

struct PathNode {
    glm::vec3 position{ 0.0f };
    uint64_t  fileOffset = 0;
};

struct TrafficPath {
    std::vector<uint8_t>  raw;        ///< byte-exact payload
    std::vector<PathNode> nodes;      ///< best-effort node positions
    uint64_t              fileOffset = 0;

    // Editor state
    bool visible = true;
};

class TrafficPathParser {
public:
    static Result<TrafficPath> Parse(std::span<const uint8_t> payload,
                                     uint64_t absOffset,
                                     const AABB& worldBounds);
};

} // namespace nfsmw
