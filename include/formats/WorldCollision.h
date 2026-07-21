#pragma once
#include "Common.h"
#include "core/ChunkReader.h"
#include <array>
#include <span>
#include <string>
#include <vector>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// World collision / physics side-data of a stream section.
//
// Decoded against retail STREAML2RA.BUN + the retail speed.exe loaders
// (chunk handlers registered via the 0x45D600 dispatcher):
//
//  0x00034027  SMACKABLE SPAWNERS  (loader 0x6829D0, processor 0x6828D0)
//      0x11 padding to a 16-byte boundary, then a 16-byte header:
//        +0x00 u32 versionA (0x0B)      +0x04 u32 versionB (0x0B)
//        +0x08 s16 sectionId            +0x0A s16 firstLocalIndex
//        +0x0C s16 recordCount          +0x0E u8 runtimeFlag, u8 zero
//      then recordCount x 64-byte records:
//        +0x00 u32 zero
//        +0x04 f32[3] direction   (stored frame, unit length)
//        +0x10 f32[3] position    (stored frame)
//        +0x1C f32 one
//        +0x20 u32 assetHash  +0x24 u32 assetHash (repeated)
//        +0x28 u32 paramHash  (vault smackable parameter key)
//        +0x2C u16 globalId   +0x2E u16 zero
//        +0x30 u32 localIndex (sequential within the section)
//        +0x34 u32 zero  +0x38 f32 scale/size  +0x3C u32 zero
//      Stored frame -> world:  world = ( s.z, -s.x, s.y )
//      (verified statistically: positions land inside their section's
//       scenery neighbourhood under this mapping).
//      The game keeps a per-section 2048-bit "already smashed" mask indexed
//      by record order, so record count must stay <= 2048.
//
//  0x00034159  TERRAIN COLLISION MESH  (loader 0x74B3A0, query 0x74B180)
//      0x11 padding to a 16-byte boundary, then a 24-byte header:
//        +0x00 u32 versionA (0x0B)   +0x04 u32 versionB (0x0B)
//        +0x08 u32 sectionId         +0x0C u32 triangleCount
//        +0x10 u64 runtime (zero on disk; the loader stores list links here)
//      then triangleCount x 18-byte quantized triangles:
//        { s16 x[3], s16 y[3], s16 z[3] }   world = xy/4.0, z/16.0
//      then 2 trailing pad bytes. The game queries ground height by 2D
//      point-in-triangle over this soup (constants 4.0 / 0.25 / 0.0625 at
//      0x890E98 / 0x8910F0 / 0x8B493C in retail speed.exe v1.3).
//
//  0x0003B801  WCOLLISION PACK  (loader 0x64AD80 -> manager at 0x9B3890)
//      0x11 padding to a 16-byte boundary, then:
//        +0x00 u32 innerTotal   (bytes after this 16-byte inner header)
//        +0x04 u32 sectionId    +0x08 u64 zero
//      then a 'CARP' article container:
//        0x28-byte CARP header ('PRAC', 0x2A, 0, 1, 'itrA', 0x12,
//                               articleRowCount, 1, 'emaN', 0x0402)
//        16-byte TOC rows: { u32 flags, u32 cumulativeEndOffset,
//                            u16 index, char tag[2] ("ca"/"ci"),
//                            u32 sizeCode }
//        terminator row:    { u32 caCount, u32 dataRegionSize, 0xAA x8 }
//        0xAA fill, the section name string, 0xAA fill,
//        article data region (offsets are cumulative ENDS, so article i
//        spans [end[i-1], end[i]) ), 0xAA tail fill.
//      'ca' = collision article (local-space geometry), 'ci' = collision
//      instance list. Zero-size articles occur in retail data, which makes
//      SIZE-NEUTRAL deletion possible: drop an article's bytes from the data
//      region, keep its TOC row as an empty span, and grow the tail fill so
//      the chunk's total size never changes (nothing downstream shifts).
// ─────────────────────────────────────────────────────────────────────────────

namespace ChunkIDExt {
    constexpr uint32_t SmackableSpawners = 0x00034027;
    constexpr uint32_t TerrainCollision  = 0x00034159;
    constexpr uint32_t WCollisionPack    = 0x0003B801;
    constexpr uint32_t EmitterPlacements = 0x0003BC00; ///< hash + 4x4 world transform records (identified, not parsed)
}

/// Convert between the smackable stored frame and world coordinates.
inline glm::vec3 SmackableStoredToWorld(const glm::vec3& s) {
    return { s.z, -s.x, s.y };
}
inline glm::vec3 SmackableWorldToStored(const glm::vec3& w) {
    return { -w.y, w.z, w.x };
}

// ── Smackable spawners (0x00034027) ──────────────────────────────────────────

struct SmackableRecord {
    std::array<uint8_t, 64> raw{};
    bool deleted = false;          ///< editor state (skipped on rebuild)

    glm::vec3 StoredDir() const;
    glm::vec3 StoredPos() const;
    glm::vec3 WorldPos()  const { return SmackableStoredToWorld(StoredPos()); }
    void      SetWorldPos(const glm::vec3& w);
    void      SetStoredDir(const glm::vec3& d);

    uint32_t AssetHash()  const;
    uint32_t ParamHash()  const;
    uint16_t GlobalId()   const;
    uint32_t LocalIndex() const;
    void     SetLocalIndex(uint32_t idx);
};

struct SmackablePack {
    std::array<uint8_t, 16> headerRaw{};   ///< 16B aligned header (count patched on build)
    std::vector<SmackableRecord> records;
    /// Number of records that exist in the on-disk chunk (set at parse,
    /// refreshed after a successful save). records[diskCount..] are
    /// editor-added clones pending a save — the project file serializes the
    /// session delta from exactly this split.
    size_t   diskCount = 0;
    uint64_t fileOffset = 0;               ///< abs offset of the 8-byte chunk header
    bool structureDirty = false;

    size_t LiveCount() const {
        size_t n = 0;
        for (const auto& r : records) if (!r.deleted) ++n;
        return n;
    }
    /// Highest localIndex among live records (or the header base - 1 when
    /// empty) — used to hand fresh indices to cloned records.
    uint32_t MaxLocalIndex() const {
        int16_t base = 0;
        std::memcpy(&base, headerRaw.data() + 0x0A, 2);
        uint32_t maxIdx = base > 0 ? (uint32_t)base - 1 : 0;
        for (const auto& r : records)
            if (!r.deleted) maxIdx = r.LocalIndex() > maxIdx ? r.LocalIndex() : maxIdx;
        return maxIdx;
    }
};

class SmackablePackParser {
public:
    /// Parse a 0x00034027 payload. `absPayloadOffset` = absolute file offset
    /// of the payload (used only for diagnostics).
    static Result<SmackablePack> Parse(std::span<const uint8_t> payload,
                                       uint64_t absPayloadOffset = 0);

    /// Build the complete chunk (header + 0x11 padding + records).
    /// `chunkStartOffset` is the section-relative offset the 8-byte chunk
    /// header will be written at (sections are 2048-aligned in the stream, so
    /// section-relative alignment equals absolute alignment). The 0x11 padding
    /// is computed so the 16-byte header lands on a 16-byte boundary, exactly
    /// like the retail loader expects ((ptr + 0x17) & ~0xF).
    static std::vector<uint8_t> Build(const SmackablePack& pack,
                                      uint64_t chunkStartOffset);
};

// ── Terrain collision mesh (0x00034159) ──────────────────────────────────────

struct TerrainTri {
    std::array<int16_t, 3> x{}, y{}, z{};   ///< quantized (x,y: /4, z: /16)
    bool deleted = false;

    glm::vec3 WorldVert(int i) const {
        return { x[(size_t)i] / 4.0f, y[(size_t)i] / 4.0f, z[(size_t)i] / 16.0f };
    }
};

struct TerrainCollision {
    std::array<uint8_t, 24> headerRaw{};   ///< aligned header (count patched on build)
    std::vector<TerrainTri> tris;
    std::vector<uint8_t>    tailRaw;       ///< trailing bytes (usually 2 pad bytes)
    uint64_t fileOffset = 0;
    bool structureDirty = false;

    size_t LiveCount() const {
        size_t n = 0;
        for (const auto& t : tris) if (!t.deleted) ++n;
        return n;
    }
};

class TerrainCollisionParser {
public:
    static Result<TerrainCollision> Parse(std::span<const uint8_t> payload,
                                          uint64_t absPayloadOffset = 0);
    static std::vector<uint8_t> Build(const TerrainCollision& mesh,
                                      uint64_t chunkStartOffset);
};

// ── World FX-emitter placements (0x0003BC00) ─────────────────────────────────
// 0x11 pad to 16, 16-byte header { u32 0, u32 5, u32 count, u32 sectionId },
// then count x 80-byte records:
//   +0x00 u32 emitterHash (attributes.bin emitter key)  +0x04 u32 0
//   +0x08 u32 sectionId                                 +0x0C u32 0
//   +0x10 f32[16] row-major 4x4 world transform (identity rotation observed;
//         position in row 3, w = 1)
// Verified across the 290 retail sections carrying the chunk; positions land
// inside their section's neighbourhood.
struct EmitterPlacement {
    std::array<uint8_t, 80> raw{};
    bool deleted = false;

    uint32_t  EmitterHash() const;
    glm::vec3 Position() const;
    void      SetPosition(const glm::vec3& p);
};

struct EmitterPlacementPack {
    std::array<uint8_t, 16> headerRaw{};
    std::vector<EmitterPlacement> records;
    /// 21 of the 290 retail packs carry an undecoded trailer block after the
    /// placement records (extra orientation/param data by the look of it) —
    /// preserved verbatim; record deletion is refused while it is present.
    std::vector<uint8_t> tailRaw;
    uint64_t fileOffset = 0;
    bool structureDirty = false;

    size_t LiveCount() const {
        size_t n = 0;
        for (const auto& r : records) if (!r.deleted) ++n;
        return n;
    }
};

class EmitterPlacementParser {
public:
    static Result<EmitterPlacementPack> Parse(std::span<const uint8_t> payload,
                                              uint64_t absPayloadOffset = 0);
    static std::vector<uint8_t> Build(const EmitterPlacementPack& pack,
                                      uint64_t chunkStartOffset);
};

// ── WCollisionPack (0x0003B801) ───────────────────────────────────────────────

struct CollisionArticle {
    char     tag[3] = { 0, 0, 0 };   ///< "ca" or "ci"
    uint16_t index  = 0;             ///< per-tag index from the TOC row
    uint32_t flags  = 0;             ///< TOC word 0 (0 on the first row, 1 after)
    uint32_t sizeCode = 0;           ///< TOC word 3 (meaning not yet decoded)
    std::vector<uint8_t> data;       ///< byte-exact payload slice
    bool deleted = false;            ///< editor state (emptied on rebuild)
};

struct CollisionPack {
    uint32_t sectionId = 0;
    std::array<uint8_t, 0x28> carpHeaderRaw{};
    /// Terminator TOC row, preserved verbatim: { u32 caCount, u32 runtimeSize
    /// hint, 0xAA fill }. The second word is NOT a byte count inside the
    /// chunk (retail sections disagree with any in-file interpretation), so
    /// it is never recomputed.
    std::array<uint8_t, 16> terminatorRaw{};
    /// Raw bytes between the terminator row and the article data region
    /// (0xAA fill + section-name string + 0xAA fill). Kept verbatim so the
    /// rebuild is byte-exact when nothing was deleted.
    std::vector<uint8_t> midRaw;
    std::string name;                  ///< decoded from midRaw (diagnostics)
    std::vector<CollisionArticle> articles;
    /// Everything after the last article to the end of the payload — an
    /// undecoded footer/index plus fill, preserved verbatim. Because it may
    /// reference article offsets, article deletion stays disabled in the
    /// editor until it is decoded; the format layer still supports it.
    std::vector<uint8_t> tailRaw;
    uint32_t totalChunkPayloadSize = 0; ///< original payload size (kept constant)
    uint32_t leadPad = 0;               ///< original 0x11 pad byte count
    uint64_t fileOffset = 0;            ///< abs offset of the 8-byte chunk header
    bool structureDirty = false;

    size_t LiveCount() const {
        size_t n = 0;
        for (const auto& a : articles) if (!a.deleted) ++n;
        return n;
    }
};

class CollisionPackParser {
public:
    static Result<CollisionPack> Parse(std::span<const uint8_t> payload,
                                       uint64_t absPayloadOffset = 0);

    /// Rebuild the chunk payload SIZE-NEUTRALLY: deleted articles become
    /// zero-size spans, surviving article bytes are packed, and the 0xAA tail
    /// grows to keep the payload size identical to the original. Returns the
    /// full chunk (8-byte header + payload) ready to overwrite the original
    /// bytes in place.
    static std::vector<uint8_t> Build(const CollisionPack& pack);
};

} // namespace nfsmw
