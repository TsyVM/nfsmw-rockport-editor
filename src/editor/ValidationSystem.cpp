#include "editor/ValidationSystem.h"
#include <cmath>

namespace nfsmw {

namespace {

bool MatrixFinite(const glm::mat4& m) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (!std::isfinite(m[c][r])) return false;
    return true;
}

} // namespace

std::vector<ValidationIssue> ValidationSystem::Validate(const Scene& scene) {
    std::vector<ValidationIssue> issues;

    // ── Per-entity checks ────────────────────────────────────────────────────
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (!e) continue;

        if (!MatrixFinite(e->transform)) {
            issues.push_back({ IssueSeverity::Error, id,
                               "'" + e->name + "': transform contains NaN/Inf" });
            continue;
        }

        glm::vec3 pos = e->Position();
        if (std::abs(pos.x) > kWorldLimit || std::abs(pos.y) > kWorldLimit ||
            std::abs(pos.z) > kWorldLimit) {
            issues.push_back({ IssueSeverity::Error, id,
                               "'" + e->name + "': position outside world bounds" });
        }

        glm::vec3 s = e->Scale();
        for (int i = 0; i < 3; ++i) {
            if (s[i] < kMinScale || s[i] > kMaxScale) {
                issues.push_back({ IssueSeverity::Warning, id,
                                   "'" + e->name + "': extreme scale on axis " +
                                   std::to_string(i) + " (" + std::to_string(s[i]) + ")" });
                break;
            }
        }

        if (e->kind == EntityKind::SceneryInstance) {
            // Fixed-point rotation precision: values outside ±4 cannot be
            // represented in the int16 matrix (|v| * 8192 > 32767).
            glm::mat3 rot(e->transform);
            bool overflow = false;
            for (int c = 0; c < 3 && !overflow; ++c)
                for (int r = 0; r < 3; ++r)
                    if (std::abs(rot[c][r]) > 3.99f) { overflow = true; break; }
            if (overflow)
                issues.push_back({ IssueSeverity::Error, id,
                                   "'" + e->name + "': rotation/scale exceeds the "
                                   "fixed-point range of scenery instances (|m| < 4)" });
        }
    }

    // ── Cull-tree drift (MWEncyclopedia C6.2/C6.3) ───────────────────────────
    // The game's per-section visibility tree (SceneryTreeNodes, preserved raw
    // by this editor) is NOT rebuilt when an instance moves. An instance moved
    // far from where the file placed it can be culled as if it were still at
    // its original spot — visible in the editor, missing in-game. Warn when a
    // moved instance leaves its original neighbourhood.
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (!e || e->kind != EntityKind::SceneryInstance || !e->dirty) continue;
        const glm::vec3 moved = glm::vec3(e->transform[3]) -
                                glm::vec3(e->originalTransform[3]);
        const float dist = glm::length(moved);
        if (dist > kCullTreeSafeMove) {
            issues.push_back({ IssueSeverity::Warning, id,
                               "'" + e->name + "': moved " +
                               std::to_string((int)dist) + " m from its original "
                               "spot - the section's visibility tree still culls "
                               "it at the old location, so it may pop out of "
                               "view in-game (keep moves local, or expect it)" });
        }
    }

    // ── Trigger-region sanity (MWEncyclopedia C6.4) ──────────────────────────
    {
        const auto& regions = scene.Database().TriggerRegions().regions;
        for (size_t i = 0; i < regions.size(); ++i) {
            const auto& r = regions[i];
            if (r.deleted) continue;
            // Types the retail engine demonstrably handles are 3..14 (measured
            // across the retail master). A region with any other tag is inert:
            // "a region with an unknown type tag fires nothing" (C6.4).
            if (r.type < 3 || r.type > 14)
                issues.push_back({ IssueSeverity::Warning, kInvalidID,
                                   "Zone #" + std::to_string(i) + ": type " +
                                   std::to_string(r.type) + " is outside the "
                                   "retail-observed range (3-14) - the engine "
                                   "likely ignores it" });
            // Degenerate footprint: bbox with no area never contains the car.
            if (!(r.bbMin.x < r.bbMax.x && r.bbMin.y < r.bbMax.y) &&
                r.radius <= 0.0f)
                issues.push_back({ IssueSeverity::Error, kInvalidID,
                                   "Zone #" + std::to_string(i) +
                                   ": degenerate footprint (empty bbox and no "
                                   "radius) - it can never fire" });
            // Heading should be a unit vector (cos/sin pair).
            const float len = std::sqrt(r.dir.x * r.dir.x + r.dir.y * r.dir.y);
            if (len > 0.01f && std::abs(len - 1.0f) > 0.05f)
                issues.push_back({ IssueSeverity::Warning, kInvalidID,
                                   "Zone #" + std::to_string(i) +
                                   ": heading is not unit length (" +
                                   std::to_string(len) + ")" });
        }
    }

    // ── Shop/safehouse zones need a nearby position marker ───────────────────
    // The retail engine spawns the menu/teleport point of car lots (13),
    // custom shops (7) and safehouses from a position marker paired with the
    // zone. A freshly added zone without one is exactly the half-configured
    // state that crashes or soft-locks in-game.
    {
        const auto& regions = scene.Database().TriggerRegions().regions;
        const auto& markers = scene.Database().Markers();
        for (size_t i = 0; i < regions.size(); ++i) {
            const auto& r = regions[i];
            if (r.deleted) continue;
            const bool shopLike = (r.type == 7 || r.type == 13);
            if (!shopLike) continue;
            float best = 1e30f;
            for (const auto& m : markers)
                best = std::min(best,
                                glm::distance(glm::vec2(m.pos), r.center));
            const float reach = std::max(r.radius, 60.0f);
            if (best > reach)
                issues.push_back({ IssueSeverity::Warning, kInvalidID,
                                   "Zone #" + std::to_string(i) + " (" +
                                   std::string(r.type == 13 ? "car lot"
                                                            : "custom shop") +
                                   "): no position marker within " +
                                   std::to_string((int)reach) + " m (nearest " +
                                   std::to_string((int)best) + " m) - the "
                                   "game has no spawn/menu point for it" });
        }
    }

    // ── Section-level diagnostics ────────────────────────────────────────────
    for (const auto& [num, sec] : scene.Database().LoadedSections()) {
        if (sec.parseWarnings > 0)
            issues.push_back({ IssueSeverity::Info, kInvalidID,
                               "Section " + std::to_string(num) + ": " +
                               std::to_string(sec.parseWarnings) + " parse warnings" });

        for (const auto& sc : sec.sceneries) {
            for (size_t i = 0; i < sc.instances.size(); ++i) {
                const auto& inst = sc.instances[i];
                if (!sc.infos.empty() && inst.infoIndex >= sc.infos.size())
                    issues.push_back({ IssueSeverity::Warning, inst.editorId,
                                       "Scenery instance #" + std::to_string(i) +
                                       " references missing info " +
                                       std::to_string(inst.infoIndex) });
            }
        }

        for (const auto& sl : sec.solidLists)
            for (const auto& obj : sl.objects)
                for (const auto& m : obj.meshes)
                    if (m.indexOutOfRange)
                        issues.push_back({ IssueSeverity::Warning, obj.editorId,
                                           "'" + obj.name + "': mesh indices out of range" });
    }

    return issues;
}

} // namespace nfsmw
