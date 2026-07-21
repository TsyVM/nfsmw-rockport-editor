#pragma once
#include "Common.h"
#include <vector>
#include <string>
#include <span>
#include <array>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// TroughBoundary — road boundary / collision corridor data.
//
// File: TRACKS/<track>/TroughBoundary.bin. A flat sequence of self-contained
// segment records (no outer file header). Each record describes one named
// stretch of road ("TRN_CP_IL_Road_A_01" = Terrain / Checkpoint / location /
// Road A / segment 01) by its drivable-corridor boundary: a top-down 2D
// polyline (X,Y in the Z-up world, same convention as trigger regions — no Z
// is stored) plus a 2D AABB. This is the data the AI driving corridor and the
// physical "invisible wall" collision use to keep cars on the road, and what a
// map editor draws/edits to reshape a road's boundary.
//
// Verified against retail PC v1.3 TRACKS/L2RA/TroughBoundary.bin (349 segments).
// Record layout (little-endian):
//   +0x00 u32  magic = 0x00034190 (ChunkID::TroughBoundarySegment)
//   +0x04 u32  payloadSize (= 116 + pointCount*8)
//   +0x08 u32  zero ; +0x0C u32 zero
//   +0x10 char name[80]                 (null-padded)
//   +0x60 u8   flags[8]                 (e.g. 01 00 00 00 01 00 01 00; TBD)
//   +0x68 f32  bboxMinX, bboxMinY, bboxMaxX, bboxMaxY
//   +0x78 u32  pointCount
//   +0x7C f32  points[pointCount][2]    (X,Y boundary polyline)
//   -> next record begins at (+0x08 + payloadSize)
// ─────────────────────────────────────────────────────────────────────────────

struct TroughSegment {
    std::string             name;            ///< e.g. "TRN_CP_IL_Road_A_01"
    uint32_t                nameHash = 0;     ///< JoaatHash(name)
    std::array<uint8_t, 8>  flags{};          ///< +0x60 flag block (semantics TBD)
    glm::vec2               bboxMin{ 0.0f };  ///< top-down XY
    glm::vec2               bboxMax{ 0.0f };
    std::vector<glm::vec2>  points;           ///< (X,Y) boundary polyline
    uint64_t                fileOffset = 0;   ///< abs offset of the record magic
    uint32_t                payloadSize = 0;  ///< value at +0x04 (for in-place edits)

    bool visible = true;                      ///< editor state
};

struct TroughBoundary {
    std::vector<TroughSegment> segments;
    AABB                       worldBounds;   ///< union of all bboxes (Z forced 0)
    uint32_t                   skippedRecords = 0; ///< records with an unexpected magic
};

class TroughBoundaryParser {
public:
    /// Parse an in-memory TroughBoundary.bin buffer.
    static Result<TroughBoundary> Parse(std::span<const uint8_t> data);

    /// Load and parse TroughBoundary.bin from disk.
    static Result<TroughBoundary> Load(const std::string& path);
};

} // namespace nfsmw
