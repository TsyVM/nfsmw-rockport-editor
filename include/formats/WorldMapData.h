#pragma once
// formats/WorldMapData.h — read-only parser for the 0x0003B800 CARP road graph.
//
// The WorldMapData chunk holds the AI / GPS road network. Structure inside the
// raw blob: named sections preceded by a 4-byte tag, a u32 record count, then
// count * stride bytes of records.
//
//   'RNnd'  32-byte nodes:  +0 f32 x, y, z (world position)
//   'RNsg'  22-byte segs:   +0 u16 nodeA, +2 u16 nodeB  (endpoints)
//
// The chunk is preserved raw (round-trip safe) and exposed read-only as a
// simple node + segment list for overlay rendering.
//
#include "Common.h"
#include <vector>
#include <cstdint>

namespace nfsmw {

struct RoadNode {
    float x = 0.f, y = 0.f, z = 0.f;
};

struct RoadSegment {
    uint16_t nodeA = 0;
    uint16_t nodeB = 0;
};

struct WorldRoadNetwork {
    std::vector<RoadNode>    nodes;
    std::vector<RoadSegment> segments;
    bool empty() const { return nodes.empty() && segments.empty(); }
};

class WorldMapDataParser {
public:
    /// Scan the raw 0x0003B800 payload for 'RNnd' and 'RNsg' sections.
    /// Preserves raw bytes; does not modify the source data.
    /// Returns an empty network on format mismatch (never returns an error).
    static WorldRoadNetwork Parse(std::span<const uint8_t> payload);
};

} // namespace nfsmw
