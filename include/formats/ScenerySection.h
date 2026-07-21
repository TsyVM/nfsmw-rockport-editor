#pragma once
#include "Common.h"
#include "core/ChunkReader.h"
#include <vector>
#include <string>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// Real NFSMW scenery format (verified against retail STREAML2RA.BUN):
//
//   0x80034100 ScenerySection
//     0x00034101 header: u32[3] zero, u32 sectionNumber @12, ... (60 bytes)
//     0x00034102 SceneryInfo, 72 bytes each:
//        +0  char name[24]
//        +24 u32 modelHash[3]  (solid object hashes, LOD variants)
//        +48 float radius?, remaining fields preserved raw
//     0x00034103 SceneryInstance, 64 bytes each (after 0x11 padding):
//        +0  vec3 bboxMin (world)   +12 vec3 bboxMax (world)
//        +24 u32 flagsA   +28 u32 flagsB
//        +32 vec3 position
//        +44 i16 rotation[9]  (3x3, fixed point /8192; D3D row-vector layout —
//                              read in straight memory order like the 4x4
//                              transforms, NO elementwise transpose; see C1.5)
//        +62 u16 sceneryInfoIndex
//     0x00034105 / 0x00034107 ... preserved raw for byte-exact re-export
// ─────────────────────────────────────────────────────────────────────────────

constexpr float kSceneryRotScale = 8192.0f;

/// Model definition referenced by instances.
struct SceneryInfo {
    std::string name;
    uint32_t    modelHash[3] = { 0, 0, 0 };
    std::vector<uint8_t> raw;   ///< full 72-byte record (round-trip)
};

/// A single placed prop in the world.
struct SceneryInstance {
    AABB      bounds;            ///< world-space AABB from the file
    uint32_t  flagsA = 0;
    uint32_t  flagsB = 0;
    glm::vec3 position{ 0.0f };
    glm::mat3 rotation{ 1.0f };  ///< decoded from fixed-point (may include scale)
    uint16_t  infoIndex = 0;

    /// Absolute file offset of this 64-byte record (for in-place patching).
    /// 0 = not on disk yet (added in the editor).
    uint64_t  fileOffset = 0;

    /// Editor structural state: deleted instances are skipped on rebuild.
    bool      deleted = false;

    // Editor state
    ObjectID  editorId = kInvalidID;
    bool      selected = false;
    bool      visible  = true;

    /// Compose the editor-side 4x4 transform (game coords).
    glm::mat4 Transform() const {
        glm::mat4 m(rotation);          // rotation/scale in upper 3x3
        m[3] = glm::vec4(position, 1.0f);
        return m;
    }

    /// Decompose a 4x4 back into position + fixed-point rotation.
    void SetTransform(const glm::mat4& m) {
        position = glm::vec3(m[3]);
        rotation = glm::mat3(m);
    }
};

/// Scenery visibility bucket node (0x00034105), decoded 2026-07 from all
/// 947 retail scenery sections: a FLAT list of 36-byte buckets — no child
/// pointers. Each live instance is indexed by exactly one bucket; the bucket
/// bbox bounds its members' world AABBs; 0xFFFF marks a dead slot.
struct SceneryCullNode {
    glm::vec3 bbMin{ 0.0f };
    glm::vec3 bbMax{ 0.0f };
    uint16_t  count = 0;
    uint16_t  idx[5] = { 0, 0, 0, 0, 0 };
};
constexpr size_t   kCullNodeSize     = 36;
constexpr size_t   kCullNodeCapacity = 5;
constexpr uint16_t kCullDeadSlot     = 0xFFFF;

/// One preserved (unparsed) child chunk, kept for byte-exact re-export.
struct RawChunk {
    uint32_t             id = 0;
    std::vector<uint8_t> data;
};

/// Parsed ScenerySection — all prop placements for one stream section.
struct ScenerySection {
    uint32_t                     sectionNumber = 0;
    std::vector<uint8_t>         headerRaw;    ///< full 0x00034101 payload
    std::vector<SceneryInfo>     infos;
    std::vector<SceneryInstance> instances;
    std::vector<RawChunk>        preserved;    ///< 0x34105 / 0x34107 / unknown
    int                          parseWarnings = 0;

    // ── Structural editing / rebuild support ─────────────────────────────────
    /// Child chunk ids in original file order (rebuild preserves ordering).
    std::vector<uint32_t>        childOrder;
    /// 0x11 padding length that preceded the instance array in the file.
    uint32_t                     instancePad = 0;
    /// Number of new infos appended by the editor (not yet on disk).
    bool                         structureDirty = false;
    /// Visibility buckets (0x00034105) need regeneration: set on structural
    /// instance changes implicitly (detected from fileOffset/deleted state)
    /// and explicitly by the exporter when an instance moved far enough to
    /// escape its bucket's bbox. Cleared after a successful save.
    bool                         cullTreeStale = false;

    size_t LiveCount() const {
        size_t n = 0;
        for (const auto& i : instances) if (!i.deleted) ++n;
        return n;
    }

    /// Index of an info whose primary model hash matches, or -1.
    int FindInfo(uint32_t modelHash) const {
        for (size_t i = 0; i < infos.size(); ++i)
            if (infos[i].modelHash[0] == modelHash) return (int)i;
        return -1;
    }

    /// Find or append an info for `modelHash` (template-copied from infos[0]).
    /// Returns -1 if the section has no infos to use as a template.
    int FindOrAddInfo(uint32_t modelHash, const std::string& name) {
        int idx = FindInfo(modelHash);
        if (idx >= 0) return idx;
        if (infos.empty()) return -1;
        SceneryInfo info = infos[0];        // copy unknown fields from template
        info.name = name.substr(0, 23);
        info.modelHash[0] = info.modelHash[1] = info.modelHash[2] = modelHash;
        // Patch the raw record to match.
        std::memset(info.raw.data(), 0, 24);
        std::memcpy(info.raw.data(), info.name.c_str(),
                    std::min<size_t>(info.name.size(), 23));
        std::memcpy(info.raw.data() + 24, info.modelHash, 12);
        infos.push_back(std::move(info));
        structureDirty = true;
        return (int)infos.size() - 1;
    }

    size_t Count() const { return instances.size(); }

    const SceneryInfo* InfoFor(const SceneryInstance& inst) const {
        if (inst.infoIndex < infos.size()) return &infos[inst.infoIndex];
        return nullptr;
    }
};

class ScenerySectionParser {
public:
    /// Parse a 0x80034100 payload. `absOffset` = absolute file offset of the
    /// payload start, used to record per-instance patch offsets.
    static Result<ScenerySection> Parse(std::span<const uint8_t> payload,
                                        uint64_t absOffset = 0);

    /// Encode an instance's transform back into a 64-byte record `rec`
    /// (only position, rotation and bounds fields are touched).
    static void PatchInstanceTransform(uint8_t* rec, const SceneryInstance& inst);
};

} // namespace nfsmw
