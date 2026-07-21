#include "editor/Scene.h"
#include "core/Logger.h"
#include "core/StringHash.h"
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <map>
#include <tuple>
#include <cmath>
#include <limits>
#include <utility>
#include <algorithm>

namespace nfsmw {

// ─── Loading ──────────────────────────────────────────────────────────────────
Result<void> Scene::LoadMaster(const std::filesystem::path& path,
                               const std::filesystem::path& gameRoot,
                               const std::filesystem::path& streamPath) {
    Clear();
    auto r = db_.LoadMaster(path, gameRoot, streamPath);
    if (!r) return r;
    BuildMasterEntities();
    return r;
}

Result<void> Scene::LoadTrack(const GameInstall& install, std::string_view trackName) {
    Clear();
    auto r = db_.LoadTrack(install, trackName);
    if (!r) return r;
    BuildMasterEntities();
    return r;
}

std::filesystem::path Scene::AttributesPath() const {
    for (const auto& vp : db_.GameplayVaults())
        if (vp.sourceFile.filename() == "attributes.bin") return vp.sourceFile;
    // Fall back to the install layout if the vault list didn't capture it.
    if (!db_.GameRoot().empty())
        return db_.GameRoot() / "GLOBAL" / "attributes.bin";
    return {};
}

void Scene::BuildEmitters() {
    emitters_ = {};
    for (const auto& vp : db_.GameplayVaults()) {
        if (vp.sourceFile.filename() != "attributes.bin") continue;
        if (auto r = EmitterVault::Parse(vp); r) emitters_ = std::move(r.value);
        else LOG_WARN("Scene: emitter decode failed: {}", r.error);
        return;
    }
}

void Scene::BuildAttribVault() {
    attrib_ = {};
    for (const auto& vp : db_.GameplayVaults()) {
        if (vp.sourceFile.filename() != "attributes.bin") continue;
        if (auto r = AttribVault::Parse(vp); r) attrib_ = std::move(r.value);
        else LOG_WARN("Scene: attrib vault decode failed: {}", r.error);
        return;
    }
}

Result<std::vector<ObjectID>> Scene::LoadSection(uint32_t sectionNumber) {
    if (db_.IsSectionLoaded(sectionNumber))
        return Result<std::vector<ObjectID>>::Ok({});

    auto r = db_.LoadSection(sectionNumber);
    if (!r) return Result<std::vector<ObjectID>>::Err(r.error);

    std::vector<ObjectID> created;
    auto& sec = db_.LoadedSections().at(sectionNumber);
    IndexSectionGeometry(sec);   // before entity build: scenery resolves via the index
    BuildEntitiesForSection(sectionNumber, sec, created);

    LOG_INFO("Scene: section {} loaded -> {} entities", sectionNumber, created.size());
    return Result<std::vector<ObjectID>>::Ok(std::move(created));
}

Result<void> Scene::UnloadSection(uint32_t sectionNumber) {
    auto it = bySection_.find(sectionNumber);
    if (it != bySection_.end()) {
        for (ObjectID id : it->second)
            if (auto* e = Find(id); e && e->dirty)
                return Result<void>::Err("Section " + std::to_string(sectionNumber) +
                                         " has unsaved changes");
        for (ObjectID id : it->second) {
            if (OnEntityRemoved) OnEntityRemoved(id);
            entities_.erase(id);
            std::erase(order_, id);
        }
        bySection_.erase(it);
    }
    db_.UnloadSection(sectionNumber);
    RebuildGeometryIndex();
    return Result<void>::Ok();
}

void Scene::Clear() {
    if (OnEntityRemoved)
        for (ObjectID id : order_) OnEntityRemoved(id);
    entities_.clear();
    order_.clear();
    bySection_.clear();
    geomIndex_.clear();
    db_ = {};
    nextId_ = 1;
}

void Scene::IndexSectionGeometry(const StreamSection& sec) {
    for (const auto& sl : sec.solidLists)
        for (const auto& obj : sl.objects)
            if (!obj.meshes.empty())
                geomIndex_.emplace(obj.nameHash, &obj);  // keep first occurrence
}

void Scene::RebuildGeometryIndex() {
    geomIndex_.clear();
    for (const auto& [num, sec] : db_.LoadedSections())
        IndexSectionGeometry(sec);
}

void Scene::BuildEntitiesForSection(uint32_t number, StreamSection& sec,
                                    std::vector<ObjectID>& out) {
    auto& list = bySection_[number];

    // Geometry objects
    for (size_t li = 0; li < sec.solidLists.size(); ++li) {
        auto& sl = sec.solidLists[li];
        for (size_t oi = 0; oi < sl.objects.size(); ++oi) {
            auto& obj = sl.objects[oi];
            SceneEntity e;
            e.id             = nextId_++;
            e.kind           = EntityKind::GeometryObject;
            e.sectionNumber  = number;
            e.containerIndex = li;
            e.elementIndex   = oi;
            e.name           = obj.name;
            e.hash           = obj.nameHash;
            e.transform      = obj.transform;
            e.originalTransform = obj.transform;
            e.localBounds    = obj.bbox;
            e.flagsA = e.origFlagsA = obj.flags;   // header +24
            obj.editorId     = e.id;

            auto [it, _] = entities_.emplace(e.id, std::move(e));
            order_.push_back(it->first);
            list.push_back(it->first);
            out.push_back(it->first);
            if (OnEntityAdded) OnEntityAdded(it->second);
        }
    }

    // Scenery instances
    for (size_t si = 0; si < sec.sceneries.size(); ++si) {
        auto& sc = sec.sceneries[si];
        for (size_t ii = 0; ii < sc.instances.size(); ++ii) {
            auto& inst = sc.instances[ii];
            SceneEntity e;
            e.id             = nextId_++;
            e.kind           = EntityKind::SceneryInstance;
            e.sectionNumber  = number;
            e.containerIndex = si;
            e.elementIndex   = ii;

            const SceneryInfo* info = sc.InfoFor(inst);
            if (info && !info->name.empty()) {
                e.name = info->name + "#" + std::to_string(ii);
                e.hash = info->modelHash[0];
                // Race barriers / cutscene props: hidden in free roam, so
                // hidden by default here too (Gameplay panel re-enables).
                if (IsEventOnlyModelName(info->name)) {
                    e.eventOnly = true;
                    e.visible   = false;
                }
            } else {
                e.name = "instance#" + std::to_string(ii);
            }

            e.transform         = inst.Transform();
            e.originalTransform = e.transform;
            e.flagsA = e.origFlagsA = inst.flagsA;   // record +24
            e.flagsB = e.origFlagsB = inst.flagsB;   // record +28

            // Local bounds: prefer the referenced model's local bbox; fall
            // back to un-transforming the world AABB from the file.
            const SolidObject* model = e.hash ? FindGeometryByHash(e.hash) : nullptr;
            if (model && model->bbox.Valid()) {
                e.localBounds = model->bbox;
            } else if (inst.bounds.Valid()) {
                e.localBounds = TransformAABB(inst.bounds, glm::inverse(e.transform));
            }
            inst.editorId = e.id;

            auto [it, _] = entities_.emplace(e.id, std::move(e));
            order_.push_back(it->first);
            list.push_back(it->first);
            out.push_back(it->first);
            if (OnEntityAdded) OnEntityAdded(it->second);
        }
    }
}

void Scene::BuildMasterEntities() {
    auto& list = bySection_[0];

    // Ground-height estimate for 2D regions: the position markers carry real
    // Z and are spread across the city, so the nearest marker's Z puts a
    // region's visualisation near the road surface.
    const auto& markers = db_.Markers();
    // Issue #7: groundZ used to do a brute-force O(n) scan over every marker
    // for every region (O(regions * markers) overall). Bucket the markers
    // into a uniform grid once, then only scan nearby cells per region.
    constexpr float kCellSize = 64.0f;
    auto cellOf = [&](const glm::vec2& p) {
        return std::pair<int, int>{ (int)std::floor(p.x / kCellSize),
                                     (int)std::floor(p.y / kCellSize) };
    };
    std::unordered_map<uint64_t, std::vector<size_t>> markerGrid;
    auto cellKey = [](int cx, int cy) -> uint64_t {
        return (uint64_t)(uint32_t)cx << 32 | (uint32_t)cy;
    };
    markerGrid.reserve(markers.size());
    for (size_t i = 0; i < markers.size(); ++i) {
        auto [cx, cy] = cellOf(glm::vec2(markers[i].pos));
        markerGrid[cellKey(cx, cy)].push_back(i);
    }

    auto groundZ = [&](const glm::vec2& p) -> float {
        float best = 0.0f, bestD = 1e30f;
        auto [pcx, pcy] = cellOf(p);
        // Expand the search ring until we find at least one marker; markers
        // are dense across the city so this almost always terminates at
        // ring 0 or 1.
        for (int ring = 0; ring < 64; ++ring) {
            bool any = false;
            for (int dx = -ring; dx <= ring; ++dx) {
                for (int dy = -ring; dy <= ring; ++dy) {
                    if (std::max(std::abs(dx), std::abs(dy)) != ring) continue;
                    auto it = markerGrid.find(cellKey(pcx + dx, pcy + dy));
                    if (it == markerGrid.end()) continue;
                    any = true;
                    for (size_t idx : it->second) {
                        const auto& m = markers[idx];
                        const float d = glm::distance(glm::vec2(m.pos), p);
                        if (d < bestD) { bestD = d; best = m.pos.z; }
                    }
                }
            }
            // One extra ring beyond the first hit to catch closer markers
            // just across a cell boundary, then stop.
            if (any && bestD < 1e30f && ring > 0) break;
            if (bestD < (float)ring * kCellSize) break;
        }
        return bestD < 1e30f ? best : 0.0f;
    };

    // Trigger regions (read-only visualisation).
    const auto& regions = db_.TriggerRegions().regions;
    for (size_t i = 0; i < regions.size(); ++i) {
        const auto& r = regions[i];
        SceneEntity e;
        e.id             = nextId_++;
        e.kind           = EntityKind::TriggerRegion;
        e.sectionNumber  = 0;
        e.containerIndex = 0;
        e.elementIndex   = i;
        e.name           = TriggerRegionTypeName(r.type) + " #" + std::to_string(i);

        const float z = groundZ(r.center);
        e.transform = glm::translate(glm::mat4(1.0f),
                                     glm::vec3(r.center.x, r.center.y, z));
        e.originalTransform = e.transform;

        // Local bounds: the region bbox relative to its centre, with a
        // vertical band so the fence is visible and pickable. Fall back to
        // the radius when the bbox is degenerate.
        glm::vec2 lo = r.bbMin - r.center, hi = r.bbMax - r.center;
        if (!(lo.x < hi.x && lo.y < hi.y)) {
            const float rad = std::max(r.radius, 2.0f);
            lo = { -rad, -rad };
            hi = {  rad,  rad };
        }
        e.localBounds.min = { lo.x, lo.y, -2.0f };
        e.localBounds.max = { hi.x, hi.y, 14.0f };
        e.visible = false;   // overlays start hidden: free roam looks in-game

        auto [it, _] = entities_.emplace(e.id, std::move(e));
        order_.push_back(it->first);
        list.push_back(it->first);
        if (OnEntityAdded) OnEntityAdded(it->second);
    }

    // Position markers (read-only visualisation).
    for (size_t i = 0; i < markers.size(); ++i) {
        const auto& m = markers[i];
        SceneEntity e;
        e.id             = nextId_++;
        e.kind           = EntityKind::PositionMarker;
        e.sectionNumber  = 0;
        e.containerIndex = 1;
        e.elementIndex   = i;
        e.name           = "Marker #" + std::to_string(m.index);
        e.hash           = m.hash;
        e.transform      = glm::translate(glm::mat4(1.0f), m.pos);
        e.originalTransform = e.transform;
        e.localBounds.min = glm::vec3(-1.5f, -1.5f, 0.0f);
        e.localBounds.max = glm::vec3( 1.5f,  1.5f, 3.0f);
        e.visible = false;   // overlays start hidden: free roam looks in-game

        auto [it, _] = entities_.emplace(e.id, std::move(e));
        order_.push_back(it->first);
        list.push_back(it->first);
        if (OnEntityAdded) OnEntityAdded(it->second);
    }

    // Road boundary / collision corridors (read-only visualisation). Each
    // segment is a top-down (X,Y) polyline; we anchor it at its bbox centre and
    // sample the nearest marker for a ground Z (same approach as triggers).
    const auto& trough = db_.Trough();
    for (size_t i = 0; i < trough.segments.size(); ++i) {
        const auto& s = trough.segments[i];
        if (s.points.size() < 2) continue;

        const glm::vec2 center = (s.bboxMin + s.bboxMax) * 0.5f;
        const float z = groundZ(center);

        SceneEntity e;
        e.id             = nextId_++;
        e.kind           = EntityKind::RoadBoundary;
        e.sectionNumber  = 0;
        e.containerIndex = 2;
        e.elementIndex   = i;
        e.name           = s.name.empty() ? ("Boundary #" + std::to_string(i)) : s.name;
        e.hash           = s.nameHash;
        e.transform      = glm::translate(glm::mat4(1.0f),
                                          glm::vec3(center.x, center.y, z));
        e.originalTransform = e.transform;

        const glm::vec2 lo = s.bboxMin - center, hi = s.bboxMax - center;
        e.localBounds.min = { lo.x, lo.y, -2.0f };
        e.localBounds.max = { hi.x, hi.y, 10.0f };
        e.visible = false;   // overlays start hidden: free roam looks in-game

        auto [it, _] = entities_.emplace(e.id, std::move(e));
        order_.push_back(it->first);
        list.push_back(it->first);
        if (OnEntityAdded) OnEntityAdded(it->second);
    }

    // AI / GPS road-graph edges (WorldMapData CARP). Each edge is a scene
    // entity purely for visibility control — no editing. Skip if the chunk
    // was not present in this master file.
    const auto& roadNet = db_.RoadNetwork();
    constexpr size_t kMaxRoadNetEntities = 8192;
    const size_t edgeCount = std::min(roadNet.segments.size(), kMaxRoadNetEntities);
    for (size_t i = 0; i < edgeCount; ++i) {
        const auto& seg = roadNet.segments[i];
        if (seg.nodeA >= roadNet.nodes.size() ||
            seg.nodeB >= roadNet.nodes.size()) continue;

        const RoadNode& nA = roadNet.nodes[seg.nodeA];
        const RoadNode& nB = roadNet.nodes[seg.nodeB];
        const glm::vec2 pa(nA.x, nA.y), pb(nB.x, nB.y);
        const glm::vec2 center = (pa + pb) * 0.5f;
        const float     z      = groundZ(center);

        SceneEntity e;
        e.id             = nextId_++;
        e.kind           = EntityKind::RoadNetEdge;
        e.sectionNumber  = 0;
        e.containerIndex = 3;
        e.elementIndex   = i;
        e.name           = "RoadEdge#" + std::to_string(i);
        e.transform      = glm::translate(glm::mat4(1.0f),
                                          glm::vec3(center.x, center.y, z));
        e.originalTransform = e.transform;

        const glm::vec2 lo = glm::min(pa, pb) - center - glm::vec2(2.f);
        const glm::vec2 hi = glm::max(pa, pb) - center + glm::vec2(2.f);
        e.localBounds.min = { lo.x, lo.y, -1.0f };
        e.localBounds.max = { hi.x, hi.y,  3.0f };
        e.visible = false;

        auto [it, _] = entities_.emplace(e.id, std::move(e));
        order_.push_back(it->first);
        list.push_back(it->first);
        if (OnEntityAdded) OnEntityAdded(it->second);
    }

    if (!regions.empty() || !markers.empty() || !trough.segments.empty() ||
        !roadNet.segments.empty())
        LOG_INFO("Scene: {} trigger regions, {} markers, {} road boundaries, "
                 "{} road-net edges from the master file",
                 regions.size(), markers.size(), trough.segments.size(),
                 edgeCount);
}

ObjectID Scene::CreateInstanceEntity(uint32_t number, size_t containerIndex,
                                     size_t elementIndex) {
    auto secIt = db_.LoadedSections().find(number);
    if (secIt == db_.LoadedSections().end()) return kInvalidID;
    auto& sec = secIt->second;
    if (containerIndex >= sec.sceneries.size()) return kInvalidID;
    auto& sc = sec.sceneries[containerIndex];
    if (elementIndex >= sc.instances.size()) return kInvalidID;
    auto& inst = sc.instances[elementIndex];

    SceneEntity e;
    e.id             = nextId_++;
    e.kind           = EntityKind::SceneryInstance;
    e.sectionNumber  = number;
    e.containerIndex = containerIndex;
    e.elementIndex   = elementIndex;

    const SceneryInfo* info = sc.InfoFor(inst);
    if (info && !info->name.empty()) {
        e.name = info->name + "#" + std::to_string(elementIndex);
        e.hash = info->modelHash[0];
    } else {
        e.name = "instance#" + std::to_string(elementIndex);
    }
    if (inst.fileOffset == 0) e.name += " (new)";

    e.transform         = inst.Transform();
    e.originalTransform = e.transform;
    e.flagsA = e.origFlagsA = inst.flagsA;
    e.flagsB = e.origFlagsB = inst.flagsB;

    const SolidObject* model = e.hash ? FindGeometryByHash(e.hash) : nullptr;
    if (model && model->bbox.Valid())
        e.localBounds = model->bbox;
    else if (inst.bounds.Valid())
        e.localBounds = TransformAABB(inst.bounds, glm::inverse(e.transform));
    inst.editorId = e.id;

    auto [it, _] = entities_.emplace(e.id, std::move(e));
    order_.push_back(it->first);
    bySection_[number].push_back(it->first);
    if (OnEntityAdded) OnEntityAdded(it->second);
    return it->first;
}

// ─── Structural editing ───────────────────────────────────────────────────────
Result<ObjectID> Scene::DuplicateInstance(ObjectID source) {
    auto* e = Find(source);
    if (!e) return Result<ObjectID>::Err("No such entity");
    if (e->kind != EntityKind::SceneryInstance)
        return Result<ObjectID>::Err(
            "Only scenery instances can be duplicated (geometry objects are "
            "unique world meshes)");

    auto secIt = db_.LoadedSections().find(e->sectionNumber);
    if (secIt == db_.LoadedSections().end())
        return Result<ObjectID>::Err("Section not loaded");
    auto& sc = secIt->second.sceneries[e->containerIndex];

    const SceneryInstance& src = sc.instances[e->elementIndex];
    SceneryInstance copy = src;
    copy.fileOffset = 0;        // not on disk yet
    copy.deleted    = false;
    copy.editorId   = kInvalidID;

    // Spawn the copy BESIDE the original (along its local +X, one footprint
    // apart) instead of exactly on top of it — an overlapping copy is
    // invisible and impossible to grab.
    glm::vec3 delta(2.0f, 0.0f, 0.0f);
    if (src.bounds.Valid()) {
        const float w = std::max(src.bounds.max.x - src.bounds.min.x, 1.0f);
        glm::vec3 axis = src.rotation[0];
        const float len = glm::length(axis);
        axis = len > 1e-4f ? axis / len : glm::vec3(1.0f, 0.0f, 0.0f);
        delta = axis * (w + 0.5f);
    }
    copy.position += delta;
    copy.bounds.min += delta;
    copy.bounds.max += delta;

    sc.instances.push_back(copy);
    sc.structureDirty = true;

    // Clone the smackable spawners tied to the original (lampposts, signs,
    // phone boxes...) so the copy is hittable in-game too.
    const size_t cloned = src.bounds.Valid()
        ? CloneSmackablesIn(secIt->second, src.bounds, delta) : 0;

    ObjectID id = CreateInstanceEntity(e->sectionNumber, e->containerIndex,
                                       sc.instances.size() - 1);
    LOG_INFO("Scene: duplicated '{}' -> instance #{} (+{} smackables)",
             e->name, sc.instances.size() - 1, cloned);
    return Result<ObjectID>::Ok(std::move(id));
}

Result<ObjectID> Scene::PlaceInstance(uint32_t modelHash, const std::string& name,
                                      const glm::vec3& position) {
    const SolidObject* model = FindGeometryByHash(modelHash);

    // Pick the loaded scenery section nearest to the placement position
    // (it must have at least one info record to use as a template).
    ScenerySection* best = nullptr;
    uint32_t bestNumber = 0;
    size_t bestContainer = 0;
    float bestDist = 1e30f;
    for (auto& [num, sec] : db_.LoadedSections()) {
        for (size_t si = 0; si < sec.sceneries.size(); ++si) {
            auto& sc = sec.sceneries[si];
            if (sc.infos.empty() || sc.instances.empty()) continue;
            // Distance from the placement point to the section's centroid.
            glm::vec3 centroid(0.0f);
            size_t n = 0;
            for (const auto& inst : sc.instances) {
                if (inst.deleted) continue;
                centroid += inst.position;
                if (++n >= 64) break;     // sample is plenty
            }
            if (!n) continue;
            centroid /= (float)n;
            float d = glm::length(centroid - position);
            if (d < bestDist) {
                bestDist = d; best = &sc; bestNumber = num; bestContainer = si;
            }
        }
    }
    if (!best)
        return Result<ObjectID>::Err("No loaded scenery section can host the instance");

    int infoIdx = best->FindOrAddInfo(modelHash, name);
    if (infoIdx < 0)
        return Result<ObjectID>::Err("Section has no scenery info template");

    SceneryInstance inst;
    inst.infoIndex = (uint16_t)infoIdx;
    inst.position  = position;
    inst.rotation  = glm::mat3(1.0f);
    if (model && model->bbox.Valid()) {
        inst.bounds.min = model->bbox.min + position;
        inst.bounds.max = model->bbox.max + position;
    } else {
        inst.bounds.min = position - glm::vec3(1.0f);
        inst.bounds.max = position + glm::vec3(1.0f);
    }
    // Copy flags from a sibling so unknown bits stay plausible.
    for (const auto& sib : best->instances)
        if (!sib.deleted) { inst.flagsA = sib.flagsA; inst.flagsB = sib.flagsB; break; }

    best->instances.push_back(inst);
    best->structureDirty = true;

    ObjectID id = CreateInstanceEntity(bestNumber, bestContainer,
                                       best->instances.size() - 1);
    LOG_INFO("Scene: placed '{}' in section {} at ({:.1f}, {:.1f}, {:.1f})",
             name, bestNumber, position.x, position.y, position.z);
    return Result<ObjectID>::Ok(std::move(id));
}

Result<ObjectID> Scene::PlaceInstanceExact(uint32_t sectionNumber,
                                           size_t containerIndex,
                                           uint32_t modelHash,
                                           const std::string& name,
                                           const glm::mat4& transform,
                                           uint32_t flagsA, uint32_t flagsB) {
    auto secIt = db_.LoadedSections().find(sectionNumber);
    if (secIt == db_.LoadedSections().end())
        return Result<ObjectID>::Err("Section " + std::to_string(sectionNumber) +
                                     " not loaded");
    if (containerIndex >= secIt->second.sceneries.size())
        return Result<ObjectID>::Err("Bad scenery container index");
    auto& sc = secIt->second.sceneries[containerIndex];

    int infoIdx = sc.FindOrAddInfo(modelHash, name);
    if (infoIdx < 0)
        return Result<ObjectID>::Err("Section has no scenery info template");

    SceneryInstance inst;
    inst.infoIndex = (uint16_t)infoIdx;
    inst.SetTransform(transform);
    inst.flagsA = flagsA;
    inst.flagsB = flagsB;
    const SolidObject* model = FindGeometryByHash(modelHash);
    if (model && model->bbox.Valid())
        inst.bounds = TransformAABB(model->bbox, transform);
    else {
        const glm::vec3 p(transform[3]);
        inst.bounds.min = p - glm::vec3(1.0f);
        inst.bounds.max = p + glm::vec3(1.0f);
    }

    sc.instances.push_back(inst);
    sc.structureDirty = true;
    ObjectID id = CreateInstanceEntity(sectionNumber, containerIndex,
                                       sc.instances.size() - 1);
    return Result<ObjectID>::Ok(std::move(id));
}

Result<void> Scene::DeleteGeometryObject(ObjectID id) {
    auto* e = Find(id);
    if (!e) return Result<void>::Err("No such entity");
    if (e->kind != EntityKind::GeometryObject)
        return Result<void>::Err("Not a world-mesh geometry object");
    auto secIt = db_.LoadedSections().find(e->sectionNumber);
    if (secIt == db_.LoadedSections().end())
        return Result<void>::Err("Section not loaded");
    if (e->containerIndex >= secIt->second.solidLists.size())
        return Result<void>::Err("Bad solid-list index");
    auto& sl = secIt->second.solidLists[e->containerIndex];
    if (e->elementIndex >= sl.objects.size())
        return Result<void>::Err("Bad object index");

    sl.objects[e->elementIndex].deleted  = true;
    sl.objects[e->elementIndex].editorId = kInvalidID;
    sl.structureDirty = true;

    if (OnEntityRemoved) OnEntityRemoved(id);
    std::erase(order_, id);
    std::erase(bySection_[e->sectionNumber], id);
    entities_.erase(id);
    LOG_INFO("Scene: deleted world-mesh object (section {}, list {}, #{})",
             e->sectionNumber, e->containerIndex, e->elementIndex);
    return Result<void>::Ok();
}

Result<ObjectID> Scene::RestoreGeometryObject(uint32_t sectionNumber,
                                              size_t containerIndex,
                                              size_t elementIndex) {
    auto secIt = db_.LoadedSections().find(sectionNumber);
    if (secIt == db_.LoadedSections().end())
        return Result<ObjectID>::Err("Section not loaded");
    if (containerIndex >= secIt->second.solidLists.size())
        return Result<ObjectID>::Err("Bad solid-list index");
    auto& sl = secIt->second.solidLists[containerIndex];
    if (elementIndex >= sl.objects.size())
        return Result<ObjectID>::Err("Object no longer exists (saved?)");
    if (!sl.objects[elementIndex].deleted)
        return Result<ObjectID>::Err("Object is not deleted");

    sl.objects[elementIndex].deleted = false;
    // Recompute list dirtiness: still dirty if any other object is deleted.
    sl.structureDirty = false;
    for (const auto& ob : sl.objects) if (ob.deleted) { sl.structureDirty = true; break; }

    std::vector<ObjectID> made;
    // Rebuild just this object's entity (mirror BuildEntitiesForSection).
    auto& obj = sl.objects[elementIndex];
    SceneEntity ent;
    ent.id             = nextId_++;
    ent.kind           = EntityKind::GeometryObject;
    ent.sectionNumber  = sectionNumber;
    ent.containerIndex = containerIndex;
    ent.elementIndex   = elementIndex;
    ent.name           = obj.name;
    ent.hash           = obj.nameHash;
    ent.transform      = obj.transform;
    ent.originalTransform = obj.transform;
    ent.localBounds    = obj.bbox;
    ent.flagsA = ent.origFlagsA = obj.flags;
    obj.editorId = ent.id;
    auto [it, _] = entities_.emplace(ent.id, std::move(ent));
    order_.push_back(it->first);
    bySection_[sectionNumber].push_back(it->first);
    if (OnEntityAdded) OnEntityAdded(it->second);
    return Result<ObjectID>::Ok(ObjectID(it->first));
}

Result<void> Scene::DeleteInstance(ObjectID id) {
    auto* e = Find(id);
    if (!e) return Result<void>::Err("No such entity");
    if (e->kind != EntityKind::SceneryInstance)
        return Result<void>::Err(
            "Only scenery instances can be deleted (geometry objects are "
            "part of the world mesh)");

    auto secIt = db_.LoadedSections().find(e->sectionNumber);
    if (secIt == db_.LoadedSections().end())
        return Result<void>::Err("Section not loaded");
    auto& sc = secIt->second.sceneries[e->containerIndex];
    auto& inst = sc.instances[e->elementIndex];

    inst.deleted = true;
    inst.editorId = kInvalidID;
    sc.structureDirty = true;

    // Take the object's collision along: deactivate smackable spawners inside
    // its footprint so the game doesn't keep an invisible hittable ghost.
    if (inst.bounds.Valid()) {
        const size_t n = DeactivateSmackablesIn(secIt->second, inst.bounds);
        if (n) LOG_INFO("Scene: removed {} smackable spawner(s) with '{}'",
                        n, e->name);
    }

    if (OnEntityRemoved) OnEntityRemoved(id);
    // Issue #11 note: std::erase on vector is O(n). Acceptable for infrequent
    // single deletes; for batch unloads prefer the UnloadSection path which
    // erases the whole bySection_ bucket at once. See audit issue #11 for a
    // list-based O(1) alternative if single-delete performance becomes a concern.
    std::erase(order_, id);
    std::erase(bySection_[e->sectionNumber], id);
    entities_.erase(id);
    return Result<void>::Ok();
}

// ─── Gameplay zone structural editing ─────────────────────────────────────────
Result<ObjectID> Scene::AddRegion(uint32_t type, const glm::vec2& position) {
    auto& pack = db_.MutableTriggerRegions();

    TriggerRegion r;
    r.type   = type;
    r.center = position;
    r.dir    = { 1.0f, 0.0f };
    // Copy flags/extra from a sibling of the same type so unknown fields
    // stay plausible for the game.
    for (const auto& sib : pack.regions)
        if (!sib.deleted && sib.type == type) {
            r.flagA  = sib.flagA;
            r.flagB  = sib.flagB;
            r.extra  = sib.extra;
            r.radius = std::max(sib.radius, 20.0f);
            break;
        }
    if (r.radius <= 0.0f) r.radius = 30.0f;
    const float half = 20.0f;
    r.bbMin = position - glm::vec2(half);
    r.bbMax = position + glm::vec2(half);
    r.outline = { position + glm::vec2(-half, -half),
                  position + glm::vec2( half, -half),
                  position + glm::vec2( half,  half),
                  position + glm::vec2(-half,  half) };
    r.fileOffset = 0;   // not on disk yet
    pack.regions.push_back(std::move(r));
    pack.structureDirty = true;

    // Build the entity (same shape as BuildMasterEntities).
    const size_t idx = pack.regions.size() - 1;
    SceneEntity e;
    e.id             = nextId_++;
    e.kind           = EntityKind::TriggerRegion;
    e.sectionNumber  = 0;
    e.containerIndex = 0;
    e.elementIndex   = idx;
    e.name           = TriggerRegionTypeName(type) + " #" + std::to_string(idx) +
                       " (new)";
    float z = 0.0f;
    {
        float bestD = 1e30f;
        for (const auto& m : db_.Markers()) {
            const float d = glm::distance(glm::vec2(m.pos), position);
            if (d < bestD) { bestD = d; z = m.pos.z; }
        }
    }
    e.transform = glm::translate(glm::mat4(1.0f),
                                 glm::vec3(position.x, position.y, z));
    e.originalTransform = e.transform;
    e.localBounds.min = { -half, -half, -2.0f };
    e.localBounds.max = {  half,  half, 14.0f };
    e.dirty = true;   // new zones always need a save
    ++dirtyCount_;    // issue #31: maintain incremental counter

    auto [it, _] = entities_.emplace(e.id, std::move(e));
    order_.push_back(it->first);
    bySection_[0].push_back(it->first);
    if (OnEntityAdded) OnEntityAdded(it->second);
    LOG_INFO("Scene: added zone type {} at ({:.1f}, {:.1f})", type,
             position.x, position.y);
    return Result<ObjectID>::Ok(ObjectID(it->first));
}

Result<ObjectID> Scene::AddRegionFull(const TriggerRegion& record) {
    auto& pack = db_.MutableTriggerRegions();
    TriggerRegion r = record;
    r.fileOffset = 0;
    r.deleted    = false;
    pack.regions.push_back(std::move(r));
    pack.structureDirty = true;

    const size_t idx = pack.regions.size() - 1;
    const auto& reg  = pack.regions[idx];
    SceneEntity e;
    e.id             = nextId_++;
    e.kind           = EntityKind::TriggerRegion;
    e.sectionNumber  = 0;
    e.containerIndex = 0;
    e.elementIndex   = idx;
    e.name           = TriggerRegionTypeName(reg.type) + " #" +
                       std::to_string(idx) + " (new)";
    float z = 0.0f;
    {
        float bestD = 1e30f;
        for (const auto& m : db_.Markers()) {
            const float d = glm::distance(glm::vec2(m.pos), reg.center);
            if (d < bestD) { bestD = d; z = m.pos.z; }
        }
    }
    e.transform = glm::translate(glm::mat4(1.0f),
                                 glm::vec3(reg.center.x, reg.center.y, z));
    e.originalTransform = e.transform;
    const glm::vec2 half = glm::max(glm::abs(reg.bbMax - reg.center),
                                    glm::abs(reg.center - reg.bbMin));
    e.localBounds.min = { -half.x, -half.y, -2.0f };
    e.localBounds.max = {  half.x,  half.y, 14.0f };
    e.dirty = true;
    ++dirtyCount_;

    auto [it, _] = entities_.emplace(e.id, std::move(e));
    order_.push_back(it->first);
    bySection_[0].push_back(it->first);
    if (OnEntityAdded) OnEntityAdded(it->second);
    return Result<ObjectID>::Ok(ObjectID(it->first));
}

Result<ObjectID> Scene::RestoreRegion(size_t elementIndex) {
    auto& pack = db_.MutableTriggerRegions();
    if (elementIndex >= pack.regions.size())
        return Result<ObjectID>::Err("Bad zone index");
    auto& r = pack.regions[elementIndex];
    if (!r.deleted)
        return Result<ObjectID>::Err("Zone is not deleted");
    r.deleted = false;
    pack.structureDirty = true;

    SceneEntity e;
    e.id             = nextId_++;
    e.kind           = EntityKind::TriggerRegion;
    e.sectionNumber  = 0;
    e.containerIndex = 0;
    e.elementIndex   = elementIndex;
    e.name           = TriggerRegionTypeName(r.type) + " #" +
                       std::to_string(elementIndex);
    e.transform = glm::translate(glm::mat4(1.0f),
                                 glm::vec3(r.center.x, r.center.y, 0.0f));
    e.originalTransform = e.transform;
    const glm::vec2 half = glm::max(glm::abs(r.bbMax - r.center),
                                    glm::abs(r.center - r.bbMin));
    e.localBounds.min = { -half.x, -half.y, -2.0f };
    e.localBounds.max = {  half.x,  half.y, 14.0f };
    if (r.fileOffset == 0) { e.dirty = true; ++dirtyCount_; }

    auto [it, _] = entities_.emplace(e.id, std::move(e));
    order_.push_back(it->first);
    bySection_[0].push_back(it->first);
    if (OnEntityAdded) OnEntityAdded(it->second);
    return Result<ObjectID>::Ok(ObjectID(it->first));
}

Result<void> Scene::DeleteRegion(ObjectID id) {
    auto* e = Find(id);
    if (!e || e->kind != EntityKind::TriggerRegion)
        return Result<void>::Err("Not a trigger zone");
    auto& pack = db_.MutableTriggerRegions();
    if (e->elementIndex >= pack.regions.size())
        return Result<void>::Err("Bad zone index");

    pack.regions[e->elementIndex].deleted = true;
    pack.structureDirty = true;

    if (OnEntityRemoved) OnEntityRemoved(id);
    std::erase(order_, id);
    std::erase(bySection_[0], id);
    entities_.erase(id);
    return Result<void>::Ok();
}

Result<ObjectID> Scene::RestoreInstance(uint32_t sectionNumber,
                                        size_t containerIndex, size_t elementIndex) {
    auto secIt = db_.LoadedSections().find(sectionNumber);
    if (secIt == db_.LoadedSections().end())
        return Result<ObjectID>::Err("Section not loaded");
    auto& sc = secIt->second.sceneries[containerIndex];
    if (elementIndex >= sc.instances.size())
        return Result<ObjectID>::Err("Bad instance index");

    sc.instances[elementIndex].deleted = false;
    sc.structureDirty = true;

    // Undo path: bring back the smackable spawners removed with the instance.
    const auto& inst = sc.instances[elementIndex];
    if (inst.bounds.Valid())
        ReactivateSmackablesIn(secIt->second, inst.bounds);

    ObjectID id = CreateInstanceEntity(sectionNumber, containerIndex, elementIndex);
    return id != kInvalidID ? Result<ObjectID>::Ok(std::move(id))
                            : Result<ObjectID>::Err("Entity creation failed");
}

// ─── Collision side-data maintenance ─────────────────────────────────────────
namespace {
bool PointInBox(const glm::vec3& p, const AABB& b, float margin) {
    return p.x >= b.min.x - margin && p.x <= b.max.x + margin &&
           p.y >= b.min.y - margin && p.y <= b.max.y + margin &&
           p.z >= b.min.z - margin && p.z <= b.max.z + margin;
}
constexpr float kSmackableMargin = 0.5f;   // metres of AABB slack
} // namespace

size_t Scene::DeactivateSmackablesIn(StreamSection& sec, const AABB& worldBox) {
    size_t n = 0;
    for (auto& sp : sec.smackables)
        for (auto& r : sp.records)
            if (!r.deleted && PointInBox(r.WorldPos(), worldBox, kSmackableMargin)) {
                r.deleted = true;
                sp.structureDirty = true;
                ++n;
            }
    return n;
}

size_t Scene::ReactivateSmackablesIn(StreamSection& sec, const AABB& worldBox) {
    size_t n = 0;
    for (auto& sp : sec.smackables)
        for (auto& r : sp.records)
            if (r.deleted && PointInBox(r.WorldPos(), worldBox, kSmackableMargin)) {
                r.deleted = false;
                sp.structureDirty = true;
                ++n;
            }
    return n;
}

size_t Scene::CloneSmackablesIn(StreamSection& sec, const AABB& srcBox,
                                const glm::vec3& delta) {
    size_t n = 0;
    for (auto& sp : sec.smackables) {
        // Collect first: we append to the vector we are scanning.
        std::vector<size_t> hits;
        for (size_t i = 0; i < sp.records.size(); ++i)
            if (!sp.records[i].deleted &&
                PointInBox(sp.records[i].WorldPos(), srcBox, kSmackableMargin))
                hits.push_back(i);
        // The per-section "already smashed" persistence mask holds 2048 bits.
        if (sp.records.size() + hits.size() > 2048) {
            LOG_WARN("Scene: smackable clone skipped — section record limit");
            continue;
        }
        uint32_t nextIdx = sp.MaxLocalIndex() + 1;
        for (size_t i : hits) {
            SmackableRecord copy = sp.records[i];
            copy.deleted = false;
            copy.SetWorldPos(copy.WorldPos() + delta);
            copy.SetLocalIndex(nextIdx++);
            sp.records.push_back(copy);
            sp.structureDirty = true;
            ++n;
        }
    }
    return n;
}

Scene::CollisionStats Scene::CollisionStatsFor(uint32_t sectionNumber) const {
    CollisionStats s;
    auto it = db_.LoadedSections().find(sectionNumber);
    if (it == db_.LoadedSections().end()) return s;
    for (const auto& sp : it->second.smackables)       s.smackables   += sp.LiveCount();
    for (const auto& tc : it->second.terrainCollision) s.terrainTris  += tc.LiveCount();
    for (const auto& cp : it->second.collisionPacks)   s.packArticles += cp.LiveCount();
    return s;
}

size_t Scene::StructureDirtyCount() const {
    size_t n = 0;
    // Gameplay zone adds/deletes (master file).
    for (const auto& r : db_.TriggerRegions().regions) {
        if (r.deleted) ++n;
        else if (r.fileOffset == 0) ++n;
    }
    for (const auto& [num, sec] : db_.LoadedSections()) {
        for (const auto& sc : sec.sceneries) {
            for (const auto& inst : sc.instances) {
                if (inst.deleted) ++n;
                else if (inst.fileOffset == 0) ++n;
            }
        }
        for (const auto& tpk : sec.texturePacks)
            n += tpk.ReplacedCount();
        // Collision side-data kept in sync with scenery edits.
        for (const auto& sp : sec.smackables)
            if (sp.structureDirty) ++n;
        for (const auto& tc : sec.terrainCollision)
            if (tc.structureDirty) ++n;
        for (const auto& cp : sec.collisionPacks)
            if (cp.structureDirty) ++n;
        for (const auto& sl : sec.solidLists)
            for (const auto& obj : sl.objects)
                if (obj.deleted) ++n;
    }
    for (const auto& tpk : db_.GlobalTexturePacks())
        n += tpk.ReplacedCount();
    return n;
}

// ─── Access ───────────────────────────────────────────────────────────────────
SceneEntity* Scene::Find(ObjectID id) {
    auto it = entities_.find(id);
    return it != entities_.end() ? &it->second : nullptr;
}
const SceneEntity* Scene::Find(ObjectID id) const {
    auto it = entities_.find(id);
    return it != entities_.end() ? &it->second : nullptr;
}

const SolidObject* Scene::FindGeometryByHash(uint32_t hash) const {
    auto it = geomIndex_.find(hash);
    return it != geomIndex_.end() ? it->second : nullptr;
}

// ─── Editing ──────────────────────────────────────────────────────────────────
void Scene::ApplyTransform(ObjectID id, const glm::mat4& m) {
    auto* e = Find(id);
    if (!e) return;
    if (IsReadOnlyKind(e->kind)) return;   // markers: visualise only

    if (e->kind == EntityKind::TriggerRegion) {
        // Translate-only: the record stores no rotation/scale. Centre, bbox
        // and the polygon outline shift together so the zone keeps its shape.
        glm::mat4 t(1.0f);
        t[3] = glm::vec4(glm::vec3(m[3]), 1.0f);
        e->transform = t;
        UpdateDirty(*e);   // maintains dirtyCount_ (issue #31)

        auto& pack = db_.MutableTriggerRegions();
        if (e->elementIndex < pack.regions.size()) {
            auto& r = pack.regions[e->elementIndex];
            const glm::vec2 delta = glm::vec2(t[3].x, t[3].y) - r.center;
            if (delta.x != 0.0f || delta.y != 0.0f) {
                r.center += delta;
                r.bbMin  += delta;
                r.bbMax  += delta;
                for (auto& v : r.outline) v += delta;
            }
        }
        if (OnEntityTransformChanged) OnEntityTransformChanged(*e);
        return;
    }
    e->transform = m;
    UpdateDirty(*e);   // maintains dirtyCount_ (issue #31)
    WriteThrough(*e);
    if (OnEntityTransformChanged) OnEntityTransformChanged(*e);
}

void Scene::SetFlags(ObjectID id, uint32_t a, uint32_t b) {
    auto* e = Find(id);
    if (!e) return;
    if (e->kind != EntityKind::GeometryObject &&
        e->kind != EntityKind::SceneryInstance) return;   // no editable flags
    e->flagsA = a;
    e->flagsB = (e->kind == EntityKind::SceneryInstance) ? b : 0;
    WriteThroughFlags(*e);
    UpdateDirty(*e);
}

void Scene::UpdateDirty(SceneEntity& e) {
    const bool nowDirty = (e.transform != e.originalTransform) ||
                          (e.flagsA != e.origFlagsA) ||
                          (e.flagsB != e.origFlagsB);
    if (nowDirty && !e.dirty)      ++dirtyCount_;
    else if (!nowDirty && e.dirty) --dirtyCount_;
    e.dirty = nowDirty;
}

void Scene::WriteThroughFlags(SceneEntity& e) {
    auto secIt = db_.LoadedSections().find(e.sectionNumber);
    if (secIt == db_.LoadedSections().end()) return;
    auto& sec = secIt->second;

    if (e.kind == EntityKind::GeometryObject) {
        if (e.containerIndex < sec.solidLists.size()) {
            auto& sl = sec.solidLists[e.containerIndex];
            if (e.elementIndex < sl.objects.size())
                sl.objects[e.elementIndex].flags = e.flagsA;
        }
    } else if (e.kind == EntityKind::SceneryInstance) {
        if (e.containerIndex < sec.sceneries.size()) {
            auto& sc = sec.sceneries[e.containerIndex];
            if (e.elementIndex < sc.instances.size()) {
                sc.instances[e.elementIndex].flagsA = e.flagsA;
                sc.instances[e.elementIndex].flagsB = e.flagsB;
            }
        }
    }
}

void Scene::WriteThrough(SceneEntity& e) {
    auto secIt = db_.LoadedSections().find(e.sectionNumber);
    if (secIt == db_.LoadedSections().end()) return;
    auto& sec = secIt->second;

    if (e.kind == EntityKind::GeometryObject) {
        if (e.containerIndex < sec.solidLists.size()) {
            auto& sl = sec.solidLists[e.containerIndex];
            if (e.elementIndex < sl.objects.size())
                sl.objects[e.elementIndex].transform = e.transform;
        }
    } else {
        if (e.containerIndex < sec.sceneries.size()) {
            auto& sc = sec.sceneries[e.containerIndex];
            if (e.elementIndex < sc.instances.size()) {
                auto& inst = sc.instances[e.elementIndex];
                inst.SetTransform(e.transform);
                if (e.localBounds.Valid())
                    inst.bounds = e.WorldBounds();
            }
        }
    }
}

void Scene::SetVisible(ObjectID id, bool visible) {
    auto* e = Find(id);
    if (!e || e->visible == visible) return;
    e->visible = visible;
    if (OnEntityVisibilityChanged) OnEntityVisibilityChanged(*e);
}

void Scene::ReconcileSceneryDuplicates() {
    // Position-based dedup. A model rendered more than once at the SAME world
    // spot is a true duplicate (two overlapping section tiles, or a geometry
    // copy coincident with a scenery instance) — keep one, hide the rest.
    //
    // Crucially, OFFSET placements are distinct real objects and are KEPT: an
    // earlier version hid every geometry object whose model was placed by
    // scenery anywhere, which wrongly removed standalone world geometry (e.g.
    // tunnels and other structures) and left holes. Only exact co-location is
    // a duplicate.
    // Cell-bucketed positions with a true distance test. The previous exact
    // cell-key match missed coincident copies that happened to straddle a
    // 0.5 m grid boundary (llround puts 0.24 and 0.26 in different cells), so
    // some overlapping duplicates stayed visible. Now each placement checks
    // the 27 neighbouring cells for a same-model position within tolerance.
    constexpr float kCell = 0.5f;
    constexpr float kTol  = 0.35f;                       // true-distance dup radius
    auto q = [&](float f) { return (int64_t)std::llround(f / kCell); };
    struct CellKey {
        uint32_t hash; int64_t x, y, z;
        bool operator<(const CellKey& o) const {
            return std::tie(hash, x, y, z) < std::tie(o.hash, o.x, o.y, o.z);
        }
    };
    std::map<CellKey, std::vector<glm::vec3>> seen;

    // Pass order matters only for which copy is kept; iterate creation order so
    // the first-loaded placement of a spot wins deterministically.
    libraryDupCount_ = 0;
    for (ObjectID id : order_) {
        auto* e = Find(id);
        if (!e) continue;
        const bool pickable = (e->kind == EntityKind::GeometryObject ||
                               e->kind == EntityKind::SceneryInstance);
        if (!pickable || !e->hash) {
            if (e->libraryDup) { e->libraryDup = false; SetVisible(id, true); }
            continue;
        }
        const glm::vec3 p = e->Position();
        const CellKey home{ e->hash, q(p.x), q(p.y), q(p.z) };
        bool dup = false;
        for (int dx = -1; dx <= 1 && !dup; ++dx)
            for (int dy = -1; dy <= 1 && !dup; ++dy)
                for (int dz = -1; dz <= 1 && !dup; ++dz) {
                    auto it = seen.find({ home.hash, home.x + dx,
                                          home.y + dy, home.z + dz });
                    if (it == seen.end()) continue;
                    for (const glm::vec3& s : it->second)
                        if (glm::length(s - p) < kTol) { dup = true; break; }
                }
        if (!dup) seen[home].push_back(p);
        if (dup) ++libraryDupCount_;

        if (dup) {
            e->libraryDup = true;
            if (e->visible != showLibraryDup_) SetVisible(id, showLibraryDup_);
        } else if (e->libraryDup) {               // no longer a duplicate
            e->libraryDup = false;
            SetVisible(id, true);
        }
    }
    LOG_INFO("Layers: {} exact-duplicate placements {} "
             "(same model + same position; offset copies kept)",
             libraryDupCount_, showLibraryDup_ ? "shown" : "hidden");
}

std::pair<size_t, float> Scene::SceneryPlacementStats(uint32_t hash,
                                                      const glm::vec3& pos) const {
    size_t count = 0;
    float  nearest = std::numeric_limits<float>::max();
    if (!hash) return { 0, nearest };
    for (const auto& [id, e] : entities_) {
        if (e.kind != EntityKind::SceneryInstance || e.hash != hash) continue;
        ++count;
        const float d = glm::length(e.Position() - pos);
        if (d < nearest) nearest = d;
    }
    return { count, nearest };
}

void Scene::SetShowLibraryDuplicates(bool show) {
    if (showLibraryDup_ == show) return;
    showLibraryDup_ = show;
    for (ObjectID id : order_) {
        auto* e = Find(id);
        if (e && e->libraryDup) SetVisible(id, show);
    }
}

void Scene::MarkSaved() {
    for (auto& [id, e] : entities_) {
        if (e.dirty) {
            e.originalTransform = e.transform;
            e.origFlagsA = e.flagsA;
            e.origFlagsB = e.flagsB;
            e.dirty = false;
        }
    }
    dirtyCount_ = 0;
}

AABB Scene::WorldBounds() const {
    // Ignore entities with implausible bounds so one bad record cannot fling
    // the camera into the void when framing the world.
    constexpr float kSane = 50000.0f;
    AABB box;
    for (const auto& [id, e] : entities_) {
        AABB wb = e.WorldBounds();
        if (!wb.Valid()) continue;
        if (std::abs(wb.min.x) > kSane || std::abs(wb.max.x) > kSane ||
            std::abs(wb.min.y) > kSane || std::abs(wb.max.y) > kSane ||
            std::abs(wb.min.z) > kSane || std::abs(wb.max.z) > kSane) continue;
        box.Expand(wb);
    }
    return box;
}

Scene::Stats Scene::GetStats() const {
    Stats s;
    s.sectionsLoaded = db_.LoadedSections().size();
    s.entities       = entities_.size();
    for (const auto& [id, e] : entities_) {
        if      (e.kind == EntityKind::GeometryObject)  ++s.geometryObjects;
        else if (e.kind == EntityKind::SceneryInstance) ++s.sceneryInstances;
        else                                            ++s.triggerEntities;
    }
    for (const auto& [num, sec] : db_.LoadedSections()) {
        s.parseWarnings += sec.parseWarnings;
        s.textures += sec.TotalTextures();
        for (const auto& sl : sec.solidLists)
            s.triangles += sl.TotalTriCount();
    }
    return s;
}

} // namespace nfsmw
