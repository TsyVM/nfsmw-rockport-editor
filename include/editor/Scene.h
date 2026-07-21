#pragma once
#include "Common.h"
#include "editor/SceneObject.h"
#include "formats/StreamBundle.h"
#include "core/EmitterVault.h"
#include "core/AttribSchema.h"
#include <filesystem>
#include <map>
#include <unordered_map>
#include <functional>

namespace nfsmw {

/// The editable world: a TrackDatabase plus editor entities layered on top.
/// Scene is renderer-agnostic — the UI layer subscribes to callbacks to keep
/// GPU state in sync.
class Scene {
public:
    // ── Loading ──────────────────────────────────────────────────────────────
    /// Open a master track file (e.g. TRACKS/L2RA.BUN). `gameRoot`/`streamPath`
    /// are forwarded to TrackDatabase for shared-file resolution (empty = guess).
    Result<void> LoadMaster(const std::filesystem::path& path,
                            const std::filesystem::path& gameRoot   = {},
                            const std::filesystem::path& streamPath = {});

    /// Preferred entry point: load a track from a validated game install.
    Result<void> LoadTrack(const GameInstall& install, std::string_view trackName);

    /// Load one streaming section and create entities for its contents.
    /// Returns the ids of the newly created entities.
    Result<std::vector<ObjectID>> LoadSection(uint32_t sectionNumber);

    /// Remove a section's entities (refuses if it has unsaved edits).
    Result<void> UnloadSection(uint32_t sectionNumber);

    void Clear();

    // ── Access ───────────────────────────────────────────────────────────────
    TrackDatabase&       Database()       { return db_; }
    const TrackDatabase& Database() const { return db_; }

    // ── FX emitter definitions (attributes.bin) ──────────────────────────────
    /// Decode the emitter definitions from the loaded gameplay vaults. Call
    /// after Database().LoadGameplayVaults(); safe when attributes.bin is absent.
    void BuildEmitters();
    EmitterVault&        Emitters()       { return emitters_; }
    const EmitterVault&  Emitters() const { return emitters_; }

    void BuildAttribVault();
    AttribVault&         AttribData()       { return attrib_; }
    const AttribVault&   AttribData() const { return attrib_; }

    /// Resolved path of attributes.bin (for saving emitter / attrib edits).
    std::filesystem::path AttributesPath() const;

    SceneEntity*       Find(ObjectID id);
    const SceneEntity* Find(ObjectID id) const;

    /// All entities (stable references; iteration order = creation order).
    const std::vector<ObjectID>& EntityOrder() const { return order_; }
    template<typename Fn> void ForEach(Fn&& fn) {
        for (ObjectID id : order_)
            if (auto* e = Find(id)) fn(*e);
    }

    /// Look up loaded geometry by name hash (across all loaded sections).
    /// O(1) via an index maintained on section load/unload.
    const SolidObject* FindGeometryByHash(uint32_t hash) const;

    /// Entity ids belonging to one section (nullptr if none).
    const std::vector<ObjectID>* SectionEntities(uint32_t sectionNumber) const {
        auto it = bySection_.find(sectionNumber);
        return it != bySection_.end() ? &it->second : nullptr;
    }

    // ── Editing ──────────────────────────────────────────────────────────────
    /// Set an entity's transform; writes through to the underlying format
    /// data so the exporter always sees current values.
    void ApplyTransform(ObjectID id, const glm::mat4& m);

    /// Set editable object flags and write them through to the format data.
    /// Geometry objects use `a` (= SolidObject.flags); scenery instances use
    /// `a`/`b` (= flagsA/flagsB). Marks the entity dirty so the next save
    /// persists them. No-op for kinds without editable flags.
    void SetFlags(ObjectID id, uint32_t a, uint32_t b);

    void SetVisible(ObjectID id, bool visible);

    // ── Layer composition (NFSMW X=geometry / Y=textures / Z=scenery) ─────────
    /// Flag every direct-geometry object whose model is also placed by scenery
    /// as a "library duplicate" and hide it (it would otherwise render twice —
    /// once at its definition transform, once per instance). Call after a batch
    /// of sections finishes loading. Reversible via SetShowLibraryDuplicates.
    void ReconcileSceneryDuplicates();
    /// Show/hide the direct-geometry copies of scenery-placed models.
    void SetShowLibraryDuplicates(bool show);
    bool ShowLibraryDuplicates() const { return showLibraryDup_; }
    /// Number of geometry objects currently flagged as library duplicates.
    size_t LibraryDuplicateCount() const { return libraryDupCount_; }

    /// Triage helper for "is this object a misplaced duplicate?": counts how
    /// many scenery instances place model `hash`, and the distance to the
    /// nearest one from `pos` (FLT_MAX if none). A lone geometry copy far from
    /// many instances is likely a definition phantom; near one, a true overlap.
    std::pair<size_t, float> SceneryPlacementStats(uint32_t hash,
                                                   const glm::vec3& pos) const;

    // ── Structural editing (scenery instances only) ──────────────────────────
    /// Duplicate a scenery instance in its own section. Returns the new id.
    Result<ObjectID> DuplicateInstance(ObjectID source);

    /// Place a new instance of `modelHash` at `position` (identity rotation).
    /// The instance goes into the nearest loaded scenery section that can
    /// host it. Returns the new entity id.
    Result<ObjectID> PlaceInstance(uint32_t modelHash, const std::string& name,
                                   const glm::vec3& position);

    /// Deterministic placement used by project replay: create an instance in
    /// exactly `sectionNumber`/`containerIndex` with the full transform and
    /// flags recorded in the project file. No camera/nearest-section logic.
    Result<ObjectID> PlaceInstanceExact(uint32_t sectionNumber,
                                        size_t containerIndex,
                                        uint32_t modelHash,
                                        const std::string& name,
                                        const glm::mat4& transform,
                                        uint32_t flagsA, uint32_t flagsB);

    /// Mark a scenery instance deleted (undoable via RestoreInstance).
    Result<void> DeleteInstance(ObjectID id);

    /// Delete a world-mesh geometry object (solid). Removes it from its
    /// section's SolidList on save. Undoable BEFORE saving (RestoreGeometry);
    /// after a save it is committed (restore from the .bak backup).
    Result<void> DeleteGeometryObject(ObjectID id);
    /// Undo a geometry deletion while it is still pending (pre-save).
    Result<ObjectID> RestoreGeometryObject(uint32_t sectionNumber,
                                           size_t containerIndex,
                                           size_t elementIndex);

    // ── Gameplay zone structural editing (master file) ───────────────────────
    /// Add a new trigger zone of `type` at `position` (square outline,
    /// template fields copied from a sibling of the same type).
    Result<ObjectID> AddRegion(uint32_t type, const glm::vec2& position);
    /// Add a zone from a fully specified record (project replay / redo).
    Result<ObjectID> AddRegionFull(const TriggerRegion& record);
    /// Mark a trigger zone deleted (removed from the master file on save).
    Result<void> DeleteRegion(ObjectID id);
    /// Undo a zone deletion: clear the deleted flag on region slot
    /// `elementIndex` and re-create its entity.
    Result<ObjectID> RestoreRegion(size_t elementIndex);

    /// Undo a deletion / re-create the entity for an instance slot.
    Result<ObjectID> RestoreInstance(uint32_t sectionNumber,
                                     size_t containerIndex, size_t elementIndex);

    // ── Collision side-data (kept in sync with scenery edits) ────────────────
    /// Per-section collision stats for the UI.
    struct CollisionStats {
        size_t smackables   = 0;   ///< live 0x00034027 spawner records
        size_t terrainTris  = 0;   ///< live 0x00034159 triangles
        size_t packArticles = 0;   ///< live 0x0003B801 collision articles
    };
    CollisionStats CollisionStatsFor(uint32_t sectionNumber) const;

    /// Number of pending structural edits (adds + deletes).
    size_t StructureDirtyCount() const;

    /// Number of entities with unsaved transform/visibility changes.
    /// O(1): maintained incrementally by ApplyTransform, MarkSaved, etc.
    size_t DirtyCount() const { return dirtyCount_; }
    bool   HasUnsavedChanges() const { return dirtyCount_ > 0; }
    /// Mark everything clean (called after a successful save).
    void   MarkSaved();

    AABB   WorldBounds() const;

    // ── Stats ────────────────────────────────────────────────────────────────
    struct Stats {
        size_t sectionsLoaded = 0;
        size_t entities       = 0;
        size_t geometryObjects= 0;
        size_t sceneryInstances=0;
        size_t triggerEntities= 0;  ///< trigger regions + markers
        size_t triangles      = 0;
        size_t textures       = 0;
        int    parseWarnings  = 0;
    };
    Stats GetStats() const;

    // ── Callbacks (UI / renderer subscription) ───────────────────────────────
    std::function<void(SceneEntity&)> OnEntityAdded;
    std::function<void(SceneEntity&)> OnEntityTransformChanged;
    std::function<void(SceneEntity&)> OnEntityVisibilityChanged;
    std::function<void(ObjectID)>     OnEntityRemoved;

private:
    TrackDatabase db_;
    EmitterVault  emitters_;
    AttribVault   attrib_;
    std::unordered_map<ObjectID, SceneEntity> entities_;
    std::unordered_map<uint32_t, const SolidObject*> geomIndex_; ///< nameHash -> object
    std::vector<ObjectID> order_;
    std::unordered_map<uint32_t, std::vector<ObjectID>> bySection_;
    ObjectID nextId_ = 1;

    /// Layer composition state (see ReconcileSceneryDuplicates).
    bool   showLibraryDup_  = false;
    size_t libraryDupCount_ = 0;

    /// Incremental count of entities where dirty==true.
    /// Maintained by ApplyTransform and MarkSaved so DirtyCount() is O(1)
    /// rather than O(n) — StatusBar and MenuBar call it every frame (issue #31).
    size_t dirtyCount_ = 0;

    void BuildEntitiesForSection(uint32_t number, StreamSection& sec,
                                 std::vector<ObjectID>& out);
    /// Deactivate smackable spawners inside `worldBox` (delete path). Returns
    /// the number of records flagged.
    size_t DeactivateSmackablesIn(StreamSection& sec, const AABB& worldBox);
    /// Re-activate previously deleted smackable spawners inside `worldBox`
    /// (undo path). Returns the number of records restored.
    size_t ReactivateSmackablesIn(StreamSection& sec, const AABB& worldBox);
    /// Clone live smackable spawners from `srcBox`, translated by `delta`
    /// (duplicate path). Returns the number of records added.
    size_t CloneSmackablesIn(StreamSection& sec, const AABB& srcBox,
                             const glm::vec3& delta);
    /// Entities for master-file gameplay data (trigger regions, markers).
    /// They use sectionNumber 0 (the master file is not a stream section).
    void BuildMasterEntities();
    ObjectID CreateInstanceEntity(uint32_t number, size_t containerIndex,
                                  size_t elementIndex);
    void IndexSectionGeometry(const StreamSection& sec);
    void RebuildGeometryIndex();
    void WriteThrough(SceneEntity& e);
    void WriteThroughFlags(SceneEntity& e);
    /// Recompute e.dirty from transform + flags vs their on-disk originals,
    /// keeping dirtyCount_ in sync.
    void UpdateDirty(SceneEntity& e);
};

} // namespace nfsmw
