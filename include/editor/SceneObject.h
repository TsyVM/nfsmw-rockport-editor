#pragma once
#include "Common.h"
#include <cctype>
#include <string>

namespace nfsmw {

/// What kind of world entity an editor object refers to.
enum class EntityKind : uint8_t {
    GeometryObject,   ///< a SolidObject inside a 0x80134000 container
    SceneryInstance,  ///< a placed prop inside a 0x80034100 section
    TriggerRegion,    ///< a 2D gameplay trigger region (0x0003414A, master file)
    PositionMarker,   ///< a point marker (0x00034146, master file)
    RoadBoundary,     ///< a road boundary / collision corridor (TroughBoundary.bin)
    RoadNetEdge,      ///< an AI/GPS road-graph edge (WorldMapData 0x0003B800, read-only)
};

inline const char* EntityKindName(EntityKind k) {
    switch (k) {
        case EntityKind::GeometryObject:  return "Geometry";
        case EntityKind::SceneryInstance: return "Scenery";
        case EntityKind::TriggerRegion:   return "Trigger";
        case EntityKind::PositionMarker:  return "Marker";
        case EntityKind::RoadBoundary:    return "Boundary";
        case EntityKind::RoadNetEdge:     return "RoadEdge";
    }
    return "?";
}

/// Markers stay read-only (their record semantics are not yet mapped).
/// Trigger regions are MOVABLE: translate-only edits write through to the
/// master-file record (centre + bbox + outline shift together, byte-exact
/// in-place patch on save).
inline bool IsReadOnlyKind(EntityKind k) {
    return k == EntityKind::PositionMarker ||
           k == EntityKind::RoadBoundary  ||
           k == EntityKind::RoadNetEdge;
}

/// Far-distance panorama / LOD stand-in meshes (PAN_*, *_LOD*). The game
/// only shows these for areas that are far away (the detailed sections are
/// unloaded there); up close they look like huge dark sheets. The renderer
/// swaps them by camera distance, like the game's streamer does.
inline bool IsPanoramaLODName(const std::string& name) {
    std::string u;
    u.reserve(name.size());
    for (char c : name) u.push_back((char)std::toupper((unsigned char)c));
    return u.rfind("PAN_", 0) == 0 || u.find("_LOD") != std::string::npos;
}

/// Auxiliary proxy geometry the game does NOT draw in the main view:
///  - RFL_*    reflection proxies (a second copy of a bridge/wall used only for
///             water/environment reflections) - these render as the duplicate,
///             slightly-rotated overlaps on top of the real scenery object.
///  - SHADOW_* baked drop-shadow decals - render as opaque dark "black globs".
/// Hidden by default so the editor view matches what the game actually draws.
inline bool IsProxyGeometryName(const std::string& name) {
    std::string u;
    u.reserve(name.size());
    for (char c : name) u.push_back((char)std::toupper((unsigned char)c));
    return u.rfind("RFL_", 0) == 0 || u.rfind("SHADOW", 0) == 0;
}

/// Event-only props: race barriers (chevron walls) and cutscene (NIS)
/// props that the game spawns only during events. Hidden by default so
/// free-roam in the editor matches free-roam in the game; toggleable in
/// the Gameplay panel.
inline bool IsEventOnlyModelName(const std::string& name) {
    std::string u;
    u.reserve(name.size());
    for (char c : name) u.push_back((char)std::toupper((unsigned char)c));
    return u.find("CHEVRON") != std::string::npos ||
           u.find("TRACKBARRIER") != std::string::npos ||   // XO_TrackBarrier*
           u.rfind("NIS_", 0) == 0 ||
           u.find("_NIS_") != std::string::npos ||
           u.find("XO_NIS") != std::string::npos;
}

/// One selectable / editable entity. The entity does not own the underlying
/// format data — (sectionNumber, containerIndex, elementIndex) locate it
/// inside the TrackDatabase, and Scene keeps both sides in sync.
struct SceneEntity {
    ObjectID    id   = kInvalidID;
    EntityKind  kind = EntityKind::GeometryObject;

    uint32_t    sectionNumber  = 0;  ///< owning stream section
    size_t      containerIndex = 0;  ///< solidLists[] / sceneries[] index
    size_t      elementIndex   = 0;  ///< objects[] / instances[] index

    std::string name;
    uint32_t    hash = 0;

    glm::mat4   transform{ 1.0f };          ///< current (game coords, Z-up)
    glm::mat4   originalTransform{ 1.0f };  ///< as loaded from disk
    AABB        localBounds;                ///< model-space bounds

    /// Editable object flags. Geometry: flagsA = SolidObject.flags (header
    /// +24), flagsB unused. Scenery: flagsA/flagsB = instance flags (+24/+28).
    /// Semantics (animation / sway / wind / ...) are not yet mapped — exposed
    /// raw for discovery. orig* track the on-disk values for dirty/undo.
    uint32_t    flagsA = 0, flagsB = 0;
    uint32_t    origFlagsA = 0, origFlagsB = 0;

    bool        dirty   = false;
    bool        visible = true;
    /// Race/cutscene-only prop (see IsEventOnlyModelName) — hidden by
    /// default to match the in-game free-roam look.
    bool        eventOnly = false;
    /// Direct-geometry (X-layer) copy of a model that scenery (Z-layer) also
    /// places by hash. Hidden by default so the model renders once — via its
    /// instances — instead of twice (the "duplicate objects offset in X/Y"
    /// report). Reversible via Scene::SetShowLibraryDuplicates.
    bool        libraryDup = false;

    /// Opaque handle assigned by the render layer (GPU instance id).
    uint64_t    renderHandle = 0;

    AABB WorldBounds() const { return TransformAABB(localBounds, transform); }

    // ── Transform decomposition helpers (UI editing) ─────────────────────────
    glm::vec3 Position() const { return glm::vec3(transform[3]); }

    glm::vec3 Scale() const {
        return { glm::length(glm::vec3(transform[0])),
                 glm::length(glm::vec3(transform[1])),
                 glm::length(glm::vec3(transform[2])) };
    }

    /// Euler angles (degrees, XYZ order) of the rotation part.
    glm::vec3 EulerDegrees() const {
        glm::vec3 s = Scale();
        glm::mat3 r(transform);
        for (int i = 0; i < 3; ++i)
            if (s[i] > 1e-6f) r[i] /= s[i];
        float sy = -r[0][2];
        sy = glm::clamp(sy, -1.0f, 1.0f);
        float ry = std::asin(sy);
        float rx, rz;
        if (std::abs(sy) < 0.99999f) {
            rx = std::atan2(r[1][2], r[2][2]);
            rz = std::atan2(r[0][1], r[0][0]);
        } else {
            rx = std::atan2(-r[2][1], r[1][1]);
            rz = 0.0f;
        }
        return glm::degrees(glm::vec3(rx, ry, rz));
    }

    /// Rebuild the transform from position / euler (degrees) / scale.
    static glm::mat4 Compose(const glm::vec3& pos, const glm::vec3& eulerDeg,
                             const glm::vec3& scale) {
        glm::vec3 e = glm::radians(eulerDeg);
        glm::mat4 m = glm::eulerAngleZ(e.z) * glm::eulerAngleY(e.y) * glm::eulerAngleX(e.x);
        m[0] *= scale.x;
        m[1] *= scale.y;
        m[2] *= scale.z;
        m[3] = glm::vec4(pos, 1.0f);
        return m;
    }
};

} // namespace nfsmw
