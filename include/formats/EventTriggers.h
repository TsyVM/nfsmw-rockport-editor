#pragma once
#include "Common.h"
#include "core/ChunkReader.h"
#include <array>
#include <vector>
#include <string>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// Gameplay trigger data from the master track file (e.g. TRACKS/L2RA.BUN).
//
// Recon notes (verified against retail PC v1.3 L2RA.BUN, June 2026):
//
//  * 0x0003414A (inside container 0x80034147) — TRIGGER REGIONS.
//    Variable-length records; the layout below parses the whole retail chunk
//    with zero slack bytes and every record's embedded size field matches:
//      +0   u32 type          observed 3..14
//      +4   f32 centreX, centreY
//      +12  f32 dirX, dirY    unit heading (cos/sin)
//      +20  f32 radius
//      +24  u32 flagA, flagB  (types 3..5 carry flagA == 1)
//      +32  f32 bboxMin.xy, bboxMax.xy
//      +48  u8  extra[16]     type-specific payload (zero for most types,
//                             small node/link indices for type >= 6)
//      +64  u16 vertexCount
//      +66  u16 recordSize    == 68 + vertexCount * 8  (self-validating)
//      +68  f32 outline[vertexCount][2]   closed 2D polygon
//    Regions are 2D — MW gameplay logic is top-down; no Z is stored.
//
//  * 0x00034146 — POSITION MARKERS. 4 pad bytes (0x11111111), then 48-byte
//    records:
//      +0  u32 11   +4 u32 11
//      +8  u32 hash (0x8E55C895 on L2RA)   +12 u32 index
//      +16 f32 x, y, z
//      +28 u32 zero   +32 u32 paramA   +36 u32 paramB   +40 u32 0   +44 u32 0
//
//  * 0x8003B810 — EVENT SEQUENCE PACK, holding one 0x0003B811 child per
//    sequence. Each child is a 'CARP'-tagged script blob: a 0x118-byte
//    header (16-byte directory entries) followed by N * 0x100 script
//    records. We preserve the payload byte-exact and surface the sequence
//    name hash ('Ni' directory entry) plus embedded ASCII strings (event
//    names like IMPACT_1 / EXPLOSION, sfx/particle names) for display.
//    These scripts drive destructible-object behaviour (pursuit breakers).
//
//  * 0x0003B800 — NOT triggers. It is a 'CARP' attribute blob holding the
//    GPS/AI road network ('RNnd' 32-byte nodes, 'RNsg' 22-byte segments,
//    cost grids). Preserved raw; see ChunkID::WorldMapData.
// ─────────────────────────────────────────────────────────────────────────────

// ── Trigger regions (0x0003414A) ──────────────────────────────────────────────
struct TriggerRegion {
    uint32_t  type  = 0;          ///< observed 3..14 on retail data
    glm::vec2 center{ 0.0f };
    glm::vec2 dir{ 1.0f, 0.0f };  ///< unit heading
    float     radius = 0.0f;
    uint32_t  flagA = 0, flagB = 0;
    glm::vec2 bbMin{ 0.0f }, bbMax{ 0.0f };
    std::array<uint8_t, 16> extra{};   ///< type-specific, preserved verbatim
    std::vector<glm::vec2>  outline;   ///< closed 2D polygon
    uint64_t  fileOffset = 0;          ///< abs offset of this record (0 = new)
    bool      deleted    = false;      ///< editor structural state
};

struct TriggerRegionPack {
    std::vector<TriggerRegion> regions;
    uint64_t fileOffset    = 0;   ///< abs offset of the 0x0003414A payload
    int      parseWarnings = 0;
    /// Added/deleted regions pending a structural master-file save.
    bool     structureDirty = false;

    size_t LiveCount() const {
        size_t n = 0;
        for (const auto& r : regions) if (!r.deleted) ++n;
        return n;
    }
};

class TriggerRegionParser {
public:
    /// Strict parse of a 0x0003414A payload. Fails (rather than guessing)
    /// if a record's embedded size field disagrees with the layout.
    static Result<TriggerRegionPack> Parse(std::span<const uint8_t> payload,
                                           uint64_t absOffset);
};

// ── Position markers (0x00034146) ─────────────────────────────────────────────
struct PositionMarker {
    uint32_t  hash   = 0;
    uint32_t  index  = 0;
    glm::vec3 pos{ 0.0f };
    uint32_t  paramA = 0;   ///< +36, meaning not yet mapped
    uint32_t  paramB = 0;   ///< +40, meaning not yet mapped
    uint64_t  fileOffset = 0;
};

class PositionMarkerParser {
public:
    static Result<std::vector<PositionMarker>> Parse(std::span<const uint8_t> payload,
                                                     uint64_t absOffset,
                                                     int* warnings = nullptr);
};

// ── Event sequences (0x8003B810 / 0x0003B811) ─────────────────────────────────
struct EventSequence {
    uint32_t nameHash = 0;             ///< 'Ni' directory entry value
    std::vector<std::string> strings;  ///< embedded ASCII (events, sfx, ...)
    std::vector<uint8_t> raw;          ///< byte-exact 0x0003B811 payload
    uint64_t fileOffset = 0;
};

class EventSequenceParser {
public:
    /// Conservative parse of one 0x0003B811 payload: preserves bytes,
    /// extracts the name hash and display strings.
    static Result<EventSequence> Parse(std::span<const uint8_t> payload,
                                       uint64_t absOffset);
};

/// Structural descriptor for a region type, derived from measuring the
/// retail records (sizes, shapes, counts, payloads). These are data-driven
/// descriptions, not yet confirmed game semantics — confirming what fires
/// each type requires in-game probing, which is the next recon milestone.
/// Identification status: counts cross-referenced against the gameplay
/// vault (GLOBAL/gameplay.bin: zone_carlot_1..3, zone_customshop_1..8,
/// zone_safehouse_1..5) and the in-game manual ("hiding spots appear as
/// blue circles", "pursuit breakers appear as triangles"). Entries marked
/// '?' are evidence-ranked candidates pending the in-game probe pass.
inline const char* TriggerRegionTypeDesc(uint32_t type) {
    switch (type) {
        case 3:  return "Oriented area, large";    // r~120m, big polygons
        case 4:  return "Oriented area, medium";
        case 5:  return "Oriented area, small";
        case 6:  return "Road-linked zone";        // carries road-net node links
        case 7:  return "Shop zone?";              // exactly 8 = custom shops
        case 8:  return "Pursuit breaker?";        // 34 road strips (~35 in-game)
        case 9:  return "District, km-scale";      // 11 huge zones
        case 10: return "Small spot";
        case 11: return "District B, km-scale";    // 8 huge zones
        case 12: return "Hiding spot?";            // 22 small zones (~20 in-game)
        case 13: return "Car lot / POI zone?";     // exactly 3 = car lots
        case 14: return "POI zone B?";             // exactly 3
        default: return "Unknown layout";
    }
}

inline std::string TriggerRegionTypeName(uint32_t type) {
    return "T" + std::to_string(type) + " " + TriggerRegionTypeDesc(type);
}

/// Display colour for a region type — shared by the viewport fences and the
/// Gameplay panel legend so they always match.
inline const uint8_t* TriggerRegionTypeColor(uint32_t type) {
    static const uint8_t kPalette[12][3] = {
        { 80, 220, 120 }, { 80, 170, 240 }, { 240, 170, 60 }, { 230, 90, 90 },
        { 190, 110, 240 }, { 90, 230, 220 }, { 240, 230, 90 }, { 240, 120, 200 },
        { 130, 240, 80 }, { 110, 130, 245 }, { 245, 140, 110 }, { 160, 200, 200 },
    };
    return kPalette[type % 12];
}

} // namespace nfsmw
