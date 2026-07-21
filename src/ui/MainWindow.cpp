#include "ui/MainWindow.h"
#include "ui/Theme.h"
#include "editor/Exporter.h"
#include "editor/ProjectFile.h"
#include <fstream>
#include "core/Logger.h"
#include "core/FxAttributes.h"
#include "core/AttribSchema.h"
#include <cctype>
#include <cmath>

#include <GLFW/glfw3.h>
#include <vangui.h>
#include <vangui_notify.h>
#include <vangui_loading.h>
#include <vangui_shortcuts.h>
#include <vangui_command_palette.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <limits>
#include <vector>

namespace nfsmw {

MainWindow::MainWindow() : undo_(scene_) {}

// --- Init -----------------------------------------------------------------------
Result<void> MainWindow::Init(int width, int height) {
    if (auto r = viewport_.Init(width, height,
                                "Rockport Editor"); !r)
        return r;

    float sx = 1.0f, sy = 1.0f;
    glfwGetWindowContentScale(viewport_.Window(), &sx, &sy);
    Theme::Init(sx);
    VanGui::SetNotificationsPos(VanGui::VanNotifyPos_BottomRight);

    viewport_.SetTextureManager(&textures_);
    gizmo_.Init();
    overlay_.Init();
    CreateFallbackBox();

    WireCallbacks();
    RegisterShortcutsAndCommands();

    // Offer to reopen the last-used install (if it still exists).
    config_ = AppConfig::Load();
    std::error_code ec;
    if (!config_.LastInstallDir().empty() &&
        std::filesystem::is_directory(config_.LastInstallDir(), ec)) {
        reopenDir_        = config_.LastInstallDir();
        showReopenPrompt_ = true;
    }

    ctx_.Status("Ready - File > Open Game Directory to begin");
    return Result<void>::Ok();
}

void MainWindow::CreateFallbackBox() {
    SolidObject cube;
    cube.name = "__fallback_box";
    SolidMesh mesh;
    const float h = 0.5f;
    const glm::vec3 corners[8] = {
        {-h,-h,-h},{ h,-h,-h},{ h, h,-h},{-h, h,-h},
        {-h,-h, h},{ h,-h, h},{ h, h, h},{-h, h, h},
    };
    for (const auto& c : corners) {
        SolidMeshVertex v{};
        v.pos[0]=c.x; v.pos[1]=c.y; v.pos[2]=c.z;
        glm::vec3 n = glm::normalize(c);
        v.normal[0]=n.x; v.normal[1]=n.y; v.normal[2]=n.z;
        v.color[0]=200; v.color[1]=120; v.color[2]=40; v.color[3]=255;
        mesh.vertices.push_back(v);
    }
    const uint16_t idx[36] = { 0,2,1, 0,3,2, 4,5,6, 4,6,7,
                               0,1,5, 0,5,4, 2,3,7, 2,7,6,
                               1,2,6, 1,6,5, 3,0,4, 3,4,7 };
    mesh.indices.assign(idx, idx + 36);
    cube.meshes.push_back(std::move(mesh));
    cube.bbox.min = { -h, -h, -h };
    cube.bbox.max = {  h,  h,  h };
    fallbackBoxGeom_ = viewport_.Renderer().UploadGeometry(cube);
}

// --- Wiring ----------------------------------------------------------------------
void MainWindow::WireCallbacks() {
    ctx_.scene      = &scene_;
    ctx_.undo       = &undo_;
    ctx_.selection  = &selection_;
    ctx_.gizmo      = &gizmo_;
    ctx_.viewport   = &viewport_;
    ctx_.textures   = &textures_;
    ctx_.fileDialog = &fileDialog_;

    // Monster-GUI panel toggles reachable from the Window menu.
    ctx_.showConsole   = &showConsole_;
    ctx_.showStats     = &showStats_;
    ctx_.showOverlays  = &showOverlays_;
    ctx_.showBookmarks = &showBookmarks_;
    ctx_.showHistory   = &showHistory_;
    ctx_.showAbout     = &showAbout_;
    ctx_.uiScale       = &uiScale_;

    scene_.OnEntityAdded = [this](SceneEntity& e) { HandleEntityAdded(e); };

    scene_.OnEntityTransformChanged = [this](SceneEntity& e) {
        viewport_.Renderer().UpdateInstanceTransform(e.id, RenderTransformFor(e));
    };
    scene_.OnEntityVisibilityChanged = [this](SceneEntity& e) {
        viewport_.Renderer().SetInstanceVisible(e.id, e.visible);
    };
    scene_.OnEntityRemoved = [this](ObjectID id) {
        viewport_.Renderer().RemoveInstance(id);
        renderAdjust_.erase(id);
        selection_.Deselect(id);
    };

    selection_.OnChanged = [this]() {
        viewport_.Renderer().ClearSelection();
        for (ObjectID id : selection_.All())
            viewport_.Renderer().SetInstanceSelected(id, true);
        auto* e = scene_.Find(selection_.Primary());
        if (e && !IsReadOnlyKind(e->kind))
            gizmo_.SetTarget(e->transform, true);
        else
            gizmo_.SetTarget(glm::mat4(1.0f), false);
    };

    viewport_.OnKeyPress = [this](int key, int action, int mods) {
        HandleKey(key, action, mods);
    };

    viewport_.OnRenderOverlay = [this](const glm::mat4& view, const glm::mat4& proj) {
        // Debug overlays first (depth-tested against the world), gizmo last
        // (depth off, always on top).
        overlay_.Render(scene_, view, proj, viewport_.Camera().EyePos());
        gizmo_.Render(view, proj, viewport_.Camera().radius);
    };

    // --- Actions ----------------------------------------------------------------
    ctx_.openGameDir = [this](const std::filesystem::path& p) { OpenGameDir(p); };
    ctx_.unloadSection = [this](uint32_t num) {
        auto r = scene_.UnloadSection(num);
        overlay_.MarkDirty();
        if (r) {
            // Release exclusive geometry (GeometryObjects) directly.
            auto exIt = exclusiveGeomHandles_.find(num);
            if (exIt != exclusiveGeomHandles_.end()) {
                for (uint64_t h : exIt->second)
                    viewport_.Renderer().DeleteGeometry(h);
                exclusiveGeomHandles_.erase(exIt);
            }
            // Decrement ref counts for shared scenery models; delete only
            // when no other loaded section still references the geometry.
            // Walk geomRefCounts_: decrement ref counts for shared scenery
            // models and delete GPU geometry whose count hits zero.
            std::vector<uint64_t> toDelete;
            for (auto it = geomRefCounts_.begin(); it != geomRefCounts_.end(); ) {
                if (it->second <= 1) {
                    toDelete.push_back(it->first);
                    it = geomRefCounts_.erase(it);
                } else {
                    --it->second;
                    ++it;
                }
            }
            // Remove stale entries from geomByHash_ and delete GPU geometry.
            for (uint64_t h : toDelete) {
                for (auto bit = geomByHash_.begin(); bit != geomByHash_.end(); ) {
                    if (bit->second == h) bit = geomByHash_.erase(bit);
                    else ++bit;
                }
                viewport_.Renderer().DeleteGeometry(h);
            }
        }
        ctx_.Status(r ? "Unloaded section " + std::to_string(num)
                      : "Cannot unload: " + r.error);
    };
    ctx_.saveChanges = [this]() {
        ctx_.validationIssues = ValidationSystem::Validate(scene_);
        // Only errors on entities we are about to write (dirty ones) block the
        // save; pre-existing oddities in untouched game data are reported only.
        bool blocked = false;
        for (const auto& issue : ctx_.validationIssues) {
            if (issue.severity != IssueSeverity::Error) continue;
            const auto* ent = issue.entity != kInvalidID ? scene_.Find(issue.entity)
                                                         : nullptr;
            if (ent && ent->dirty) { blocked = true; break; }
        }
        if (blocked) {
            ctx_.showValidation = true;
            ctx_.Status("Save blocked: fix validation errors on edited objects first");
            (void)VanGui::NotifyWarning("Save blocked — fix validation errors first");
            return;
        }
        auto r = Exporter::SaveInPlace(scene_);
        if (r) {
            std::string msg = "Saved: " + std::to_string(r.value.instancesPatched) +
                              " moved, " + std::to_string(r.value.objectsPatched) +
                              " objects";
            if (r.value.regionsPatched)
                msg += ", " + std::to_string(r.value.regionsPatched) + " zones";
            if (r.value.sectionsRebuilt)
                msg += ", " + std::to_string(r.value.sectionsRebuilt) +
                       " sections rebuilt" +
                       (r.value.streamRewritten ? " (stream rewritten)" : "");
            ctx_.Status(msg);
            (void)VanGui::NotifySuccess("%s", msg.c_str());
        } else {
            ctx_.Status("Save failed: " + r.error);
            (void)VanGui::NotifyError("Save failed: %s", r.error.c_str());
        }
    };
    ctx_.saveEmitters = [this]() {
        auto& ev = scene_.Emitters();
        if (!ev.Dirty()) { ctx_.Status("No emitter changes to save"); return; }
        const auto path = scene_.AttributesPath();
        if (path.empty()) { ctx_.Status("attributes.bin path unknown"); return; }
        auto r = ev.SaveInPlace(path);
        const std::string emMsg = r ? "Saved emitters to attributes.bin (.bak created)"
                                    : "Emitter save failed: " + r.error;
        ctx_.Status(emMsg);
        if (r) (void)VanGui::NotifySuccess("%s", emMsg.c_str());
        else   (void)VanGui::NotifyError("%s", emMsg.c_str());
    };
    ctx_.saveAttribs = [this]() {
        auto& av = scene_.AttribData();
        if (!av.Dirty()) { ctx_.Status("No attribute changes to save"); return; }
        const auto path = scene_.AttributesPath();
        if (path.empty()) { ctx_.Status("attributes.bin path unknown"); return; }
        auto r = av.SaveInPlace(path);
        const std::string msg = r ? "Saved attributes to attributes.bin (.bak created)"
                                  : "Attribute save failed: " + r.error;
        ctx_.Status(msg);
        if (r) (void)VanGui::NotifySuccess("%s", msg.c_str());
        else   (void)VanGui::NotifyError("%s", msg.c_str());
    };
    ctx_.frameEmitter = [this](const std::string& name) {
        // Correlate an emitter definition (e.g. "emenv_smokestack") to a placed
        // AFX_*_EMITTER object by its keyword, then select + frame the nearest.
        auto up = [](std::string s) {
            for (auto& c : s) c = (char)std::toupper((unsigned char)c); return s;
        };
        std::string core = name;                       // strip the em*_ prefix
        if (auto u = core.find('_'); u != std::string::npos) core = core.substr(u + 1);
        std::string token = core;                      // first keyword token
        if (auto u = token.find('_'); u != std::string::npos) token = token.substr(0, u);
        const std::string T  = up(token);
        const std::string T4 = T.substr(0, std::min<size_t>(4, T.size()));

        const glm::vec3 camT = viewport_.Camera().target;
        ObjectID best = kInvalidID; float bestD = 1e30f;
        scene_.ForEach([&](SceneEntity& e) {
            if (!IsEmitterName(e.name)) return;
            const std::string EN = up(e.name);
            const bool hit = (T.size() >= 3 && EN.find(T) != std::string::npos) ||
                             (T4.size() >= 4 && EN.find(T4) != std::string::npos);
            if (!hit) return;
            const float d = glm::length(e.Position() - camT);
            if (d < bestD) { bestD = d; best = e.id; }
        });
        if (best != kInvalidID) {
            selection_.Select(best);
            if (auto* e = scene_.Find(best)) {
                viewport_.Camera().FrameAABB(e->WorldBounds());
                ctx_.Status("Framed emitter placement: " + e->name);
            }
        } else {
            ctx_.Status("No world placement found for " + name);
        }
    };
    ctx_.exportOBJ = [this](const std::filesystem::path& p, uint32_t section) {
        auto r = Exporter::ExportOBJ(scene_, p, section);
        const std::string objMsg = r ? "OBJ exported to " + p.filename().string()
                                     : "Export failed: " + r.error;
        ctx_.Status(objMsg);
        if (r) (void)VanGui::NotifySuccess("%s", objMsg.c_str());
        else   (void)VanGui::NotifyError("%s", objMsg.c_str());
    };
    ctx_.saveProject = [this](const std::filesystem::path& p) {
        auto r = ProjectFile::Save(scene_, p);
        ctx_.Status(r ? "Project saved" : "Project save failed: " + r.error);
        if (r) (void)VanGui::NotifySuccess("Project saved");
        else   (void)VanGui::NotifyError("Project save failed: %s", r.error.c_str());
    };
    ctx_.loadProject = [this](const std::filesystem::path& p) {
        auto r = ProjectFile::Load(scene_, p);
        if (r) {
            for (auto& [num, sec] : scene_.Database().LoadedSections())
                UploadSectionTextures(num);
            RefreshUnresolvedInstances();
            viewport_.Camera().FrameAll(scene_.WorldBounds());
        }
        ctx_.Status(r ? "Project loaded" : "Project load failed: " + r.error);
        if (r) (void)VanGui::NotifySuccess("Project loaded");
        else   (void)VanGui::NotifyError("Project load failed: %s", r.error.c_str());
    };
    ctx_.frameEntity = [this](ObjectID id) {
        if (auto* e = scene_.Find(id))
            viewport_.Camera().FrameAABB(e->WorldBounds());
    };
    ctx_.runValidation = [this]() {
        ctx_.validationIssues = ValidationSystem::Validate(scene_);
        ctx_.Status(std::to_string(ctx_.validationIssues.size()) + " validation findings");
    };
    ctx_.deleteSelection    = [this]() { DeleteSelection(); };
    ctx_.duplicateSelection = [this]() { DuplicateSelection(); };
    ctx_.togglePlay         = [this]() { TogglePlay(); ctx_.isPlaying = playing_; };
    ctx_.streetView = [this]() {
        // Drop to the road under the current view target, at the game's
        // chase-camera height, looking slightly down the street.
        auto& cam = viewport_.Camera();
        glm::vec3 t = cam.target;
        glm::vec3 hit;
        if (viewport_.Renderer().RaycastNearest(
                glm::vec3(t.x, t.y, t.z + 400.0f), glm::vec3(0, 0, -1), hit))
            t = hit;
        cam.target = t + glm::vec3(0.0f, 0.0f, 2.2f);
        cam.radius = 9.0f;
        cam.pitch  = 9.0f;
        ctx_.Status("Street view - hold RMB + WASD to drive around, "
                    "scroll to adjust, Frame All to zoom back out");
    };
    ctx_.thumbnailFor = [this](uint32_t hash) -> uint32_t {
        // Resolve (or lazily upload) the model's GPU geometry, then let the
        // thumbnail cache render it within its per-frame budget.
        uint64_t geom = 0;
        AABB bounds;
        if (auto it = geomByHash_.find(hash); it != geomByHash_.end())
            geom = it->second;
        const SolidObject* model = scene_.FindGeometryByHash(hash);
        if (model) bounds = model->bbox;
        if (!geom && model && !model->meshes.empty()) {
            geom = viewport_.Renderer().UploadGeometry(*model);
            if (geom) geomByHash_[hash] = geom;
        }
        if (!geom) return 0;
        // Invalid bounds are fine: the cache falls back to a unit box.
        return thumbnails_.Get(hash, geom, bounds, viewport_.Renderer(),
                               viewport_.PhongShader(), &textures_);
    };

    ctx_.placeModel = [this](uint32_t hash, const std::string& name) {
        // Drop the new instance at the camera target (where you're looking),
        // snapped to the ground under that point when there is one. The
        // camera itself does NOT move — jumping the view on every placement
        // made it impossible to place a series of props.
        glm::vec3 pos = viewport_.Camera().target;
        glm::vec3 hit;
        if (viewport_.Renderer().RaycastNearest(
                glm::vec3(pos.x, pos.y, pos.z + 200.0f), glm::vec3(0, 0, -1), hit))
            pos = hit;
        auto r = scene_.PlaceInstance(hash, name, pos);
        if (!r) { ctx_.Status("Place failed: " + r.error); return; }
        if (auto* e = scene_.Find(r.value)) {
            undo_.Push(std::make_unique<AddInstanceCommand>(
                e->id, e->sectionNumber, e->containerIndex, e->elementIndex,
                e->name), /*execute=*/true);   // first Do() is a no-op
            selection_.Select(e->id);
            ctx_.Status("Placed " + name + " - move it with the gizmo, Ctrl+S to save");
        }
    };
}

void MainWindow::DeleteSelection() {
    auto ids = selection_.All();   // copy: deletion mutates the selection
    size_t deleted = 0, refused = 0;
    for (ObjectID id : ids) {
        auto* e = scene_.Find(id);
        if (!e) continue;
        if (e->kind == EntityKind::TriggerRegion) {
            // Structural zone delete (master file rebuild on save) — pushed
            // through the undo stack so a mis-click is recoverable.
            undo_.Push(std::make_unique<DeleteRegionCommand>(
                e->id, e->elementIndex, e->name));   // executes the delete
            ++deleted;
            continue;
        }
        if (e->kind == EntityKind::GeometryObject) {
            // World-mesh deletion is gated (same toggle as world-mesh moves):
            // removing terrain/buildings rewrites the shared solids and can
            // leave holes or missing collision, so it is opt-in.
            if (!ctx_.allowWorldMeshEdits) { ++refused; continue; }
            undo_.Push(std::make_unique<DeleteGeometryCommand>(
                e->id, e->sectionNumber, e->containerIndex, e->elementIndex,
                e->name));   // executes the delete
            ++deleted;
            continue;
        }
        if (e->kind != EntityKind::SceneryInstance) { ++refused; continue; }
        auto cmd = std::make_unique<DeleteInstanceCommand>(
            e->id, e->sectionNumber, e->containerIndex, e->elementIndex, e->name);
        undo_.Push(std::move(cmd));   // executes the delete
        ++deleted;
    }
    if (deleted)
        ctx_.Status(std::to_string(deleted) + " object(s) deleted - Ctrl+S to save");
    else if (refused)
        ctx_.Status("World-mesh geometry is protected - enable View > "
                    "Allow world-mesh edits to delete terrain/buildings");
}

void MainWindow::DuplicateSelection() {
    // Duplicate EVERY selected scenery instance, then select the copies so a
    // follow-up drag moves the new group as one.
    const auto ids = selection_.All();   // copy: we mutate the selection
    std::vector<ObjectID> copies;
    size_t refused = 0;
    for (ObjectID src : ids) {
        auto r = scene_.DuplicateInstance(src);
        if (!r) { ++refused; continue; }
        if (auto* e = scene_.Find(r.value)) {
            undo_.Push(std::make_unique<AddInstanceCommand>(
                e->id, e->sectionNumber, e->containerIndex, e->elementIndex,
                e->name), /*execute=*/true);
            copies.push_back(e->id);
        }
    }
    if (copies.empty()) {
        ctx_.Status(refused ? "Nothing duplicable in the selection "
                              "(only scenery instances can be duplicated)"
                            : "Nothing selected");
        return;
    }
    selection_.Clear();
    for (ObjectID id : copies) selection_.Select(id, /*additive=*/true);
    ctx_.Status(std::to_string(copies.size()) +
                " duplicated - drag the copies into place with the gizmo");
}

// --- Open + auto-load ---------------------------------------------------------------

// Validate a directory as an install, then show the track picker (or report a
// clear reason why it isn't a Most Wanted folder).
void MainWindow::OpenGameDir(const std::filesystem::path& dir) {
    auto r = GameInstall::Open(dir);
    if (!r) {
        ctx_.Status(r.error);
        return;
    }
    install_ = std::move(r.value);

    // Remember it for next launch.
    config_.SetLastInstallDir(install_->Root());
    config_.Save();

    for (const auto& w : install_->Warnings())
        LOG_WARN("GameInstall: {}", w);

    showReopenPrompt_ = false;
    showTrackPicker_  = true;
    ctx_.Status("Opened " + install_->Root().filename().string() + " - " +
                std::to_string(install_->Tracks().size()) + " track(s); pick one to load");
}

// Load one track from the currently-open install (all sibling files resolved by
// GameInstall - stream, GLOBAL packs, vaults, sidecars).
void MainWindow::OpenTrack(const std::string& trackName) {
    if (!install_) return;
    ResetForLoad();

    auto r = scene_.LoadTrack(*install_, trackName);
    if (!r) {
        ctx_.loadTotal = ctx_.loadDone = 0;
        ctx_.Status("Open failed: " + r.error);
        return;
    }
    BringUpLoadedTrack(trackName);
}

// Legacy direct-file open (install root guessed from the path).
void MainWindow::OpenMaster(const std::filesystem::path& path) {
    ResetForLoad();

    auto r = scene_.LoadMaster(path);
    if (!r) {
        ctx_.loadTotal = ctx_.loadDone = 0;
        ctx_.Status("Open failed: " + r.error);
        return;
    }
    BringUpLoadedTrack(path.stem().string());
}

// Clear all GPU/scene/editor state before loading a (different) track.
void MainWindow::ResetForLoad() {
    if (playing_) StopPlay();
    carGeom_ = copGeom_ = 0;   // geometry handles are invalidated by Clear()
    viewport_.Renderer().Clear();
    textures_.Clear();
    thumbnails_.Clear();
    geomByHash_.clear();
    geomRefCounts_.clear();
    exclusiveGeomHandles_.clear();
    renderAdjust_.clear();
    selection_.Clear();
    undo_.Clear();
    pendingSections_.clear();
    CreateFallbackBox();
}

// After the master parses: load + upload shared textures/vaults and queue every
// section for incremental streaming.
void MainWindow::BringUpLoadedTrack(const std::string& label) {
    // Shared city textures live in GLOBAL/GLOBALA.BUN + GLOBALB.BUN - load
    // and upload them first so section geometry resolves its texture hashes.
    scene_.Database().LoadGlobalTexturePacks();
    scene_.Database().LoadGameplayVaults();   // attributes.bin + gameplay.bin
    scene_.BuildEmitters();                   // FX emitter definitions
    scene_.BuildAttribVault();               // general attribute vault records
    size_t globalTex = 0;
    for (auto& tpk : scene_.Database().GlobalTexturePacks()) {
        textures_.UploadBlock(tpk);
        for (auto& tex : tpk.textures)
            if (tex.glHandle) { tex.data.clear(); tex.data.shrink_to_fit(); }
        globalTex += tpk.textures.size();
    }
    if (globalTex)
        LOG_INFO("Uploaded {} global textures", globalTex);

    // Queue every non-empty section, in table order (the big shared resource
    // sections come first, so scenery meshes resolve as the rest stream in).
    for (const auto& e : scene_.Database().Table().entries)
        if (e.size > 0)
            pendingSections_.push_back(e.number);

    ctx_.loadTotal = pendingSections_.size();
    ctx_.loadDone  = 0;
    ctx_.Status("Loading " + label + "...");
}

void MainWindow::ProcessSectionQueue() {
    if (pendingSections_.empty()) return;

    // Time-boxed incremental loading keeps the UI alive (~20 fps while loading).
    const double t0 = glfwGetTime();
    bool framedFirst = ctx_.loadDone > 0;

    while (!pendingSections_.empty() && (glfwGetTime() - t0) < 0.045) {
        uint32_t num = pendingSections_.front();
        pendingSections_.pop_front();

        auto r = scene_.LoadSection(num);
        if (r) {
            UploadSectionTextures(num);
            overlay_.MarkDirty();   // new side-data to visualise
        } else {
            LOG_WARN("Auto-load: section {} failed: {}", num, r.error);
        }
        ++ctx_.loadDone;

        if (!framedFirst && scene_.GetStats().entities > 0) {
            viewport_.Camera().FrameAll(scene_.WorldBounds());
            framedFirst = true;
        }
    }

    if (pendingSections_.empty()) {
        RefreshUnresolvedInstances();
        // Now that every section's geometry + scenery is present, hide the
        // direct-geometry copies of models that scenery also places (the
        // duplicate-objects fix; reversible via the Layers panel).
        scene_.ReconcileSceneryDuplicates();
        // B1: log post-load texture resolution stats so unresolved cross-
        // section texture hashes are visible in the debug log.
        viewport_.Renderer().LogTextureResolution(textures_);
        // C2: pre-warm thumbnails for the most-instanced models.
        ScheduleThumbnailPrewarm();
        viewport_.Camera().FrameAll(scene_.WorldBounds());
        auto stats = scene_.GetStats();
        ctx_.Status("Map loaded: " + std::to_string(stats.entities) + " objects, " +
                    std::to_string(stats.triangles) + " triangles");
    }
}

void MainWindow::RefreshUnresolvedInstances() {
    // Scenery placed before its mesh section streamed in got a fallback box;
    // retry the lookup now that more geometry is available.
    std::vector<ObjectID> retry;
    retry.reserve(renderAdjust_.size());
    for (const auto& [id, adjust] : renderAdjust_) retry.push_back(id);

    size_t fixed = 0;
    for (ObjectID id : retry) {
        auto* e = scene_.Find(id);
        if (!e) continue;
        glm::mat4 adjust;
        uint64_t geom = GeometryHandleFor(*e, adjust);
        if (geom == 0 || geom == fallbackBoxGeom_) continue;

        viewport_.Renderer().RemoveInstance(id);
        renderAdjust_.erase(id);
        if (adjust != glm::mat4(1.0f)) renderAdjust_[id] = adjust;
        e->renderHandle = geom;

        // Recover proper local bounds from the resolved model.
        if (const SolidObject* model = scene_.FindGeometryByHash(e->hash))
            if (model->bbox.Valid()) e->localBounds = model->bbox;

        viewport_.Renderer().AddInstance(id, geom, RenderTransformFor(*e));
        viewport_.Renderer().SetInstanceVisible(id, e->visible);
        ++fixed;
    }
    if (fixed)
        LOG_INFO("Resolved {} scenery instances to real meshes", fixed);
}

// --- Entity -> GPU -------------------------------------------------------------------
uint64_t MainWindow::GeometryHandleFor(const SceneEntity& e, glm::mat4& adjustOut) {
    adjustOut = glm::mat4(1.0f);

    const SolidObject* model = nullptr;
    if (e.kind == EntityKind::GeometryObject) {
        auto secIt = scene_.Database().LoadedSections().find(e.sectionNumber);
        if (secIt != scene_.Database().LoadedSections().end() &&
            e.containerIndex < secIt->second.solidLists.size()) {
            auto& sl = secIt->second.solidLists[e.containerIndex];
            if (e.elementIndex < sl.objects.size())
                model = &sl.objects[e.elementIndex];
        }
    } else if (e.hash) {
        model = scene_.FindGeometryByHash(e.hash);
    }

    if (model && !model->meshes.empty()) {
        const uint32_t key = model->nameHash;
        auto it = geomByHash_.find(key);
        if (it != geomByHash_.end()) {
            // Shared geometry already uploaded — increment its ref count so
            // it isn't deleted when whichever section first uploaded it unloads.
            ++geomRefCounts_[it->second];
            return it->second;
        }
        uint64_t handle = viewport_.Renderer().UploadGeometry(*model);
        if (handle) {
            geomByHash_[key] = handle;
            if (e.kind == EntityKind::GeometryObject) {
                // GeometryObjects are section-exclusive world meshes — no
                // other section can reference them, so track directly.
                exclusiveGeomHandles_[e.sectionNumber].push_back(handle);
            } else {
                // Scenery model shared via hash cache — start ref count at 1.
                geomRefCounts_[handle] = 1;
            }
            return handle;
        }
    }

    // Fallback: unit box scaled to the entity's local bounds.
    if (e.localBounds.Valid()) {
        glm::vec3 size = glm::max(e.localBounds.max - e.localBounds.min,
                                  glm::vec3(0.25f));
        adjustOut = glm::translate(glm::mat4(1.0f), e.localBounds.Center()) *
                    glm::scale(glm::mat4(1.0f), size);
    }
    return fallbackBoxGeom_;
}

glm::mat4 MainWindow::RenderTransformFor(const SceneEntity& e) const {
    auto it = renderAdjust_.find(e.id);
    if (it != renderAdjust_.end())
        return e.transform * it->second;
    return e.transform;
}

// ── PLAY mode: living-world preview ─────────────────────────────────────────
namespace {
bool IsSwayableName(const std::string& name) {
    std::string u; u.reserve(name.size());
    for (char c : name) u.push_back((char)std::toupper((unsigned char)c));
    return u.rfind("XT_", 0) == 0 ||           // tree/foliage class
           u.find("TREE")  != std::string::npos || u.find("BUSH")   != std::string::npos ||
           u.find("FOLIAGE")!= std::string::npos || u.find("LEAF")  != std::string::npos ||
           u.find("HEDGE") != std::string::npos || u.find("PALM")   != std::string::npos ||
           u.find("FERN")  != std::string::npos || u.find("SHRUB")  != std::string::npos ||
           u.find("PLANT") != std::string::npos || u.find("BRANCH") != std::string::npos;
}
} // namespace

uint64_t MainWindow::CreateCarGeom(float r, float g, float bl) {
    SolidObject car;
    car.name = "__play_car";
    SolidMesh mesh;
    const float hx = 2.3f, hy = 0.95f, hz = 0.65f;   // ~4.6 x 1.9 x 1.3 m
    const glm::vec3 corners[8] = {
        {-hx,-hy,-hz},{ hx,-hy,-hz},{ hx, hy,-hz},{-hx, hy,-hz},
        {-hx,-hy, hz},{ hx,-hy, hz},{ hx, hy, hz},{-hx, hy, hz},
    };
    for (const auto& c : corners) {
        SolidMeshVertex v{};
        v.pos[0]=c.x; v.pos[1]=c.y; v.pos[2]=c.z;
        glm::vec3 nrm = glm::normalize(c);
        v.normal[0]=nrm.x; v.normal[1]=nrm.y; v.normal[2]=nrm.z;
        v.color[0]=(uint8_t)(r*255); v.color[1]=(uint8_t)(g*255);
        v.color[2]=(uint8_t)(bl*255); v.color[3]=255;
        mesh.vertices.push_back(v);
    }
    const uint16_t idx[36] = { 0,2,1, 0,3,2, 4,5,6, 4,6,7, 0,1,5, 0,5,4,
                               2,3,7, 2,7,6, 1,2,6, 1,6,5, 3,0,4, 3,4,7 };
    mesh.indices.assign(idx, idx + 36);
    car.meshes.push_back(std::move(mesh));
    car.bbox.min = { -hx,-hy,-hz }; car.bbox.max = { hx,hy,hz };
    return viewport_.Renderer().UploadGeometry(car);
}

void MainWindow::BuildCarRoutes() {
    playCars_.clear();
    const auto& trough = scene_.Database().Trough();
    if (trough.segments.empty()) return;

    if (!carGeom_) carGeom_ = CreateCarGeom(0.55f, 0.57f, 0.62f);  // neutral traffic
    if (!copGeom_) copGeom_ = CreateCarGeom(0.05f, 0.05f, 0.07f);  // dark cop car

    // Ground height from the position-marker grid (cheap nearest lookup), NOT
    // per-point raycasts - those are O(all 99k instances) each and would freeze
    // the app for a map this size (the "PLAY crashes" report).
    const auto& markers = scene_.Database().Markers();
    constexpr float kCell = 64.0f;
    auto cellOf = [](float x, float y) {
        return std::pair<int,int>{ (int)std::floor(x/kCell), (int)std::floor(y/kCell) };
    };
    auto key = [](int cx, int cy) -> uint64_t {
        return (uint64_t)(uint32_t)cx << 32 | (uint32_t)cy;
    };
    std::unordered_map<uint64_t, std::vector<size_t>> grid;
    grid.reserve(markers.size());
    for (size_t i = 0; i < markers.size(); ++i) {
        auto [cx, cy] = cellOf(markers[i].pos.x, markers[i].pos.y);
        grid[key(cx, cy)].push_back(i);
    }
    auto roadZ = [&](float x, float y, float fallback) -> float {
        float best = fallback, bestD = 1e30f;
        auto [pcx, pcy] = cellOf(x, y);
        for (int ring = 0; ring < 8; ++ring) {
            bool any = false;
            for (int dx = -ring; dx <= ring; ++dx)
                for (int dy = -ring; dy <= ring; ++dy) {
                    if (std::max(std::abs(dx), std::abs(dy)) != ring) continue;
                    auto it = grid.find(key(pcx+dx, pcy+dy));
                    if (it == grid.end()) continue;
                    any = true;
                    for (size_t idx : it->second) {
                        const auto& m = markers[idx];
                        const float d = (m.pos.x-x)*(m.pos.x-x) + (m.pos.y-y)*(m.pos.y-y);
                        if (d < bestD) { bestD = d; best = m.pos.z; }
                    }
                }
            if (any && ring > 0) break;
        }
        return best;
    };

    // Use the longer road corridors as drivable routes; sample ~8 m apart.
    int routeBudget = 40;
    ObjectID nextCarId = (ObjectID)1 << 60;   // high ids so they don't clash
    int carN = 0;
    for (const auto& seg : trough.segments) {
        if (routeBudget <= 0) break;
        if (seg.points.size() < 4) continue;
        // length
        float len = 0.0f;
        for (size_t i = 1; i < seg.points.size(); ++i)
            len += glm::length(seg.points[i] - seg.points[i - 1]);
        if (len < 60.0f) continue;
        --routeBudget;

        std::vector<glm::vec3> route;
        float lastZ = 0.0f;
        route.reserve(seg.points.size());
        for (size_t i = 0; i < seg.points.size(); ++i) {
            const glm::vec2 p = seg.points[i];
            lastZ = roadZ(p.x, p.y, lastZ);
            route.push_back({ p.x, p.y, lastZ + 0.65f });  // sit on road
        }
        float routeLen = 0.0f;
        for (size_t i = 1; i < route.size(); ++i)
            routeLen += glm::length(route[i] - route[i - 1]);
        if (routeLen < 40.0f) continue;

        // 1-2 cars per route, spread out; ~1 in 5 is a cop car.
        const int cars = 1 + (carN % 2);
        for (int k = 0; k < cars; ++k) {
            PlayCar pc;
            pc.id       = nextCarId++;
            pc.route    = route;
            pc.routeLen = routeLen;
            pc.dist     = routeLen * (float)k / (float)cars;
            pc.speed    = 8.0f + (float)((carN * 7 + k * 13) % 9);  // 8..16 m/s
            pc.cop      = (carN % 5 == 0 && k == 0);
            viewport_.Renderer().AddInstance(pc.id, pc.cop ? copGeom_ : carGeom_,
                                             glm::translate(glm::mat4(1.0f), route[0]));
            playCars_.push_back(std::move(pc));
            ++carN;
        }
    }
    LOG_INFO("PLAY: {} cars on {} road routes", playCars_.size(), 40 - routeBudget);
}

void MainWindow::StartPlay() {
    swayList_.clear();
    scene_.ForEach([&](SceneEntity& e) {
        if (e.visible && IsSwayableName(e.name) && swayList_.size() < 6000)
            swayList_.push_back(e.id);
    });
    BuildCarRoutes();
    playing_ = true;
    ctx_.isPlaying = true;
    playClock_ = 0.0;
    lastFrameTime_ = glfwGetTime();
    ctx_.Status("PLAY: world is live - foliage swaying, " +
                std::to_string(playCars_.size()) + " cars driving. Press PLAY again to stop.");
}

void MainWindow::StopPlay() {
    playing_ = false;
    ctx_.isPlaying = false;
    // Restore foliage to their authored transforms.
    for (ObjectID id : swayList_)
        if (auto* e = scene_.Find(id))
            viewport_.Renderer().UpdateInstanceTransform(id, RenderTransformFor(*e));
    swayList_.clear();
    for (auto& c : playCars_) viewport_.Renderer().RemoveInstance(c.id);
    playCars_.clear();
    ctx_.Status("Stopped. World restored to edit view.");
}

void MainWindow::TogglePlay() {
    if (playing_) StopPlay(); else StartPlay();
}

void MainWindow::UpdatePlay(double /*unused*/) {
    if (!playing_) return;
    const double now = glfwGetTime();
    float dt = (float)(now - lastFrameTime_);
    lastFrameTime_ = now;
    if (dt > 0.1f) dt = 0.1f;          // clamp after stalls
    playClock_ += dt;
    const float t = (float)playClock_;

    // Foliage wind sway: bend about the trunk base with a per-tree phase.
    for (ObjectID id : swayList_) {
        auto* e = scene_.Find(id);
        if (!e) continue;
        const AABB wb = e->WorldBounds();
        const glm::vec3 base(0.5f * (wb.min.x + wb.max.x),
                             0.5f * (wb.min.y + wb.max.y), wb.min.z);
        const float phase = (float)((id * 2654435761u) & 0xFFFF) * 0.001f;
        const float ang = 0.045f * std::sin(t * 1.6f + phase) +
                          0.015f * std::sin(t * 3.1f + phase * 1.7f);
        glm::mat4 m(1.0f);
        m = glm::translate(m, base);
        m = glm::rotate(m, ang, glm::vec3(0.8f, 0.2f, 0.0f));
        m = glm::translate(m, -base);
        viewport_.Renderer().UpdateInstanceTransform(id, m * RenderTransformFor(*e));
    }

    // Traffic + cop cars gliding along the road corridors.
    for (auto& c : playCars_) {
        if (c.route.size() < 2) continue;
        c.dist += c.speed * dt;
        while (c.dist >= c.routeLen) c.dist -= c.routeLen;   // loop
        // Walk the polyline to the current distance.
        float acc = 0.0f; glm::vec3 pos = c.route[0], dir(1, 0, 0);
        for (size_t i = 1; i < c.route.size(); ++i) {
            const float seg = glm::length(c.route[i] - c.route[i - 1]);
            if (acc + seg >= c.dist) {
                const float f = seg > 1e-4f ? (c.dist - acc) / seg : 0.0f;
                pos = glm::mix(c.route[i - 1], c.route[i], f);
                dir = glm::normalize(c.route[i] - c.route[i - 1]);
                break;
            }
            acc += seg;
        }
        const float yaw = std::atan2(dir.y, dir.x);
        glm::mat4 m = glm::translate(glm::mat4(1.0f), pos);
        m = glm::rotate(m, yaw, glm::vec3(0, 0, 1));
        viewport_.Renderer().UpdateInstanceTransform(c.id, m);
    }
}

void MainWindow::HandleEntityAdded(SceneEntity& e) {
    // Trigger regions get a generated glow-fence mesh; markers use the
    // bounds-fitted fallback box. Neither resolves against game geometry.
    if (e.kind == EntityKind::TriggerRegion) {
        uint64_t geom = UploadTriggerRegionGeometry(e);
        if (!geom) return;
        e.renderHandle = geom;
        // Trigger region glow-fence meshes are unique per entity and not in
        // geomByHash_, so they are tracked as exclusive handles under section 0
        // (master file). They are cleaned up when the master is closed (Clear).
        exclusiveGeomHandles_[e.sectionNumber].push_back(geom);
        viewport_.Renderer().AddInstance(e.id, geom, e.transform);
        viewport_.Renderer().SetInstanceVisible(e.id, e.visible);
        return;
    }
    if (e.kind == EntityKind::RoadBoundary) {
        uint64_t geom = UploadTroughSegmentGeometry(e);
        if (!geom) return;
        e.renderHandle = geom;
        exclusiveGeomHandles_[e.sectionNumber].push_back(geom);
        viewport_.Renderer().AddInstance(e.id, geom, e.transform);
        viewport_.Renderer().SetInstanceVisible(e.id, e.visible);
        return;
    }
    if (e.kind == EntityKind::RoadNetEdge) {
        uint64_t geom = UploadRoadNetEdgeGeometry(e);
        if (!geom) return;
        e.renderHandle = geom;
        exclusiveGeomHandles_[e.sectionNumber].push_back(geom);
        viewport_.Renderer().AddInstance(e.id, geom, e.transform);
        viewport_.Renderer().SetInstanceVisible(e.id, e.visible);
        return;
    }
    if (e.kind == EntityKind::PositionMarker) {
        glm::vec3 size = e.localBounds.Valid()
                             ? glm::max(e.localBounds.max - e.localBounds.min,
                                        glm::vec3(0.25f))
                             : glm::vec3(2.0f);
        glm::mat4 adjust = glm::translate(glm::mat4(1.0f), e.localBounds.Center()) *
                           glm::scale(glm::mat4(1.0f), size);
        renderAdjust_[e.id] = adjust;
        e.renderHandle = fallbackBoxGeom_;
        viewport_.Renderer().AddInstance(e.id, fallbackBoxGeom_,
                                         RenderTransformFor(e));
        viewport_.Renderer().SetInstanceVisible(e.id, e.visible);
        return;
    }

    glm::mat4 adjust;
    uint64_t geom = GeometryHandleFor(e, adjust);
    if (!geom) return;
    if (adjust != glm::mat4(1.0f))
        renderAdjust_[e.id] = adjust;
    e.renderHandle = geom;
    viewport_.Renderer().AddInstance(e.id, geom, RenderTransformFor(e));
    // Entities can arrive pre-hidden (event-only props such as chevron
    // race barriers - matches the in-game free-roam look).
    if (!e.visible)
        viewport_.Renderer().SetInstanceVisible(e.id, false);
    // Panorama / far-LOD stand-ins draw only when the camera is far from
    // the area they depict, like the game's streamer swap.
    if (IsPanoramaLODName(e.name))
        viewport_.Renderer().SetInstanceFarLOD(e.id, true);

    // Hide sky shells by default (SKYDOME, SKY_SPECULAR, ...) - they wrap
    // the whole world and wash out the view. Everything else world-sized is
    // real content: TRN_OCEAN_* is the bay water and PAN_* the distant
    // island/mountain panoramas, and they must render (verified against
    // retail data - hiding by size alone removed the ocean).
    AABB wb = e.WorldBounds();
    const bool worldSized = wb.Valid() && glm::length(wb.max - wb.min) > 4000.0f;
    if (worldSized && e.name.find("SKY") != std::string::npos) {
        e.visible = false;
        viewport_.Renderer().SetInstanceVisible(e.id, false);
    }

    // Reflection proxies (RFL_*) and baked drop-shadow decals (SHADOW_*) are
    // auxiliary geometry the game never draws in the main view. They show up
    // here as the rotated duplicate overlaps and the dark "black globs", so
    // hide them by default to match the in-game look.
    if (IsProxyGeometryName(e.name)) {
        e.visible = false;
        viewport_.Renderer().SetInstanceVisible(e.id, false);
    }
}

uint64_t MainWindow::UploadTriggerRegionGeometry(const SceneEntity& e) {
    const auto& regions = scene_.Database().TriggerRegions().regions;
    if (e.elementIndex >= regions.size()) return 0;
    const TriggerRegion& r = regions[e.elementIndex];

    // Colour by region type (12 observed types -> distinct hues).
    const uint8_t* c = TriggerRegionTypeColor(r.type);

    // Fence: the region outline extruded over the entity's vertical band,
    // in entity-local space (the transform translates to centre/ground).
    const float z0 = e.localBounds.Valid() ? e.localBounds.min.z : -6.0f;
    const float z1 = e.localBounds.Valid() ? e.localBounds.max.z : 26.0f;

    std::vector<glm::vec2> pts;
    pts.reserve(r.outline.size());
    for (const auto& v : r.outline) pts.push_back(v - r.center);
    if (pts.size() < 2) {
        // Degenerate outline: visualise the radius as a square fence.
        const float rad = std::max(r.radius, 2.0f);
        pts = { {-rad,-rad}, { rad,-rad}, { rad, rad}, {-rad, rad} };
    }

    SolidObject obj;
    obj.name = "__trigger_region_" + std::to_string(e.elementIndex);
    SolidMesh mesh;
    mesh.blendOverride = 2;   // additive glow: never occludes the world

    const float kAlphaTop = 0.05f, kAlphaBottom = 0.30f;
    for (size_t i = 0; i < pts.size(); ++i) {
        const glm::vec2& a = pts[i];
        const glm::vec2& b = pts[(i + 1) % pts.size()];
        const glm::vec2 edge = b - a;
        const glm::vec2 n2 = glm::length(edge) > 1e-6f
            ? glm::normalize(glm::vec2(-edge.y, edge.x)) : glm::vec2(0, 1);

        const uint16_t base = (uint16_t)mesh.vertices.size();
        auto push = [&](const glm::vec2& p, float z, float alpha) {
            SolidMeshVertex v{};
            v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = z;
            v.normal[0] = n2.x; v.normal[1] = n2.y; v.normal[2] = 0.0f;
            v.color[0] = c[0]; v.color[1] = c[1]; v.color[2] = c[2];
            v.color[3] = (uint8_t)(alpha * 255.0f);
            mesh.vertices.push_back(v);
        };
        push(a, z0, kAlphaBottom);
        push(b, z0, kAlphaBottom);
        push(b, z1, kAlphaTop);
        push(a, z1, kAlphaTop);
        // Two triangles, both windings (visible from inside and outside).
        const uint16_t quad[12] = {
            base, (uint16_t)(base + 1), (uint16_t)(base + 2),
            base, (uint16_t)(base + 2), (uint16_t)(base + 3),
            base, (uint16_t)(base + 2), (uint16_t)(base + 1),
            base, (uint16_t)(base + 3), (uint16_t)(base + 2),
        };
        mesh.indices.insert(mesh.indices.end(), quad, quad + 12);
        if (mesh.vertices.size() > 60000) break;   // u16 index safety
    }

    obj.bbox = e.localBounds;
    obj.meshes.push_back(std::move(mesh));
    return viewport_.Renderer().UploadGeometry(obj);
}

uint64_t MainWindow::UploadTroughSegmentGeometry(const SceneEntity& e) {
    const auto& segs = scene_.Database().Trough().segments;
    if (e.elementIndex >= segs.size()) return 0;
    const TroughSegment& s = segs[e.elementIndex];
    if (s.points.size() < 2) return 0;

    // Anchor the mesh in entity-local space (transform translates to the
    // segment's bbox centre at ground height).
    const glm::vec2 center = (s.bboxMin + s.bboxMax) * 0.5f;

    // Boundary walls render as a cyan additive ribbon: an open polyline (no
    // wrap from last to first) extruded over a short vertical band so it reads
    // as the road's invisible collision wall without occluding the world.
    const uint8_t col[3] = { 60, 200, 255 };
    const float z0 = e.localBounds.Valid() ? e.localBounds.min.z : -2.0f;
    const float z1 = e.localBounds.Valid() ? e.localBounds.max.z : 10.0f;
    const float kAlphaTop = 0.04f, kAlphaBottom = 0.34f;

    SolidObject obj;
    obj.name = "__road_boundary_" + std::to_string(e.elementIndex);
    SolidMesh mesh;
    mesh.blendOverride = 2;   // additive glow

    for (size_t i = 0; i + 1 < s.points.size(); ++i) {
        const glm::vec2 a = s.points[i]     - center;
        const glm::vec2 b = s.points[i + 1] - center;
        const glm::vec2 edge = b - a;
        const glm::vec2 n2 = glm::length(edge) > 1e-6f
            ? glm::normalize(glm::vec2(-edge.y, edge.x)) : glm::vec2(0, 1);

        const uint16_t base = (uint16_t)mesh.vertices.size();
        auto push = [&](const glm::vec2& p, float z, float alpha) {
            SolidMeshVertex v{};
            v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = z;
            v.normal[0] = n2.x; v.normal[1] = n2.y; v.normal[2] = 0.0f;
            v.color[0] = col[0]; v.color[1] = col[1]; v.color[2] = col[2];
            v.color[3] = (uint8_t)(alpha * 255.0f);
            mesh.vertices.push_back(v);
        };
        push(a, z0, kAlphaBottom);
        push(b, z0, kAlphaBottom);
        push(b, z1, kAlphaTop);
        push(a, z1, kAlphaTop);
        // Two triangles, both windings (visible from either side).
        const uint16_t quad[12] = {
            base, (uint16_t)(base + 1), (uint16_t)(base + 2),
            base, (uint16_t)(base + 2), (uint16_t)(base + 3),
            base, (uint16_t)(base + 2), (uint16_t)(base + 1),
            base, (uint16_t)(base + 3), (uint16_t)(base + 2),
        };
        mesh.indices.insert(mesh.indices.end(), quad, quad + 12);
        if (mesh.vertices.size() > 60000) break;   // u16 index safety
    }
    if (mesh.indices.empty()) return 0;

    obj.bbox = e.localBounds;
    obj.meshes.push_back(std::move(mesh));
    return viewport_.Renderer().UploadGeometry(obj);
}

uint64_t MainWindow::UploadRoadNetEdgeGeometry(const SceneEntity& e) {
    const auto& net  = scene_.Database().RoadNetwork();
    if (e.elementIndex >= net.segments.size()) return 0;
    const RoadSegment& seg = net.segments[e.elementIndex];
    if (seg.nodeA >= net.nodes.size() || seg.nodeB >= net.nodes.size()) return 0;

    const RoadNode& nA = net.nodes[seg.nodeA];
    const RoadNode& nB = net.nodes[seg.nodeB];

    // Anchor in entity-local space (entity transform places the midpoint at
    // ground level; vertices are relative to that centre).
    const glm::vec2 center(
        (nA.x + nB.x) * 0.5f,
        (nA.y + nB.y) * 0.5f);
    const glm::vec2 a(nA.x - center.x, nA.y - center.y);
    const glm::vec2 b(nB.x - center.x, nB.y - center.y);

    // Yellow additive ribbon — same pattern as TroughBoundary but thinner
    // and yellow so it contrasts with the cyan boundary overlay.
    const uint8_t col[3] = { 255, 210, 40 };
    constexpr float z0 = -0.5f, z1 = 2.0f;
    constexpr float kAlpha = 0.45f;

    const glm::vec2 edge = b - a;
    const glm::vec2 n2 = glm::length(edge) > 1e-6f
        ? glm::normalize(glm::vec2(-edge.y, edge.x)) : glm::vec2(0, 1);

    SolidObject obj;
    obj.name = "__road_net_edge_" + std::to_string(e.elementIndex);
    SolidMesh mesh;
    mesh.blendOverride = 2; // additive glow

    auto push = [&](const glm::vec2& p, float z) {
        SolidMeshVertex v{};
        v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = z;
        v.normal[0] = n2.x; v.normal[1] = n2.y; v.normal[2] = 0.0f;
        v.color[0] = col[0]; v.color[1] = col[1]; v.color[2] = col[2];
        v.color[3] = (uint8_t)(kAlpha * 255.0f);
        mesh.vertices.push_back(v);
    };
    push(a, z0); push(b, z0); push(b, z1); push(a, z1);
    const uint16_t quad[12] = { 0,1,2, 0,2,3, 0,2,1, 0,3,2 };
    mesh.indices.insert(mesh.indices.end(), quad, quad + 12);

    obj.bbox = e.localBounds;
    obj.meshes.push_back(std::move(mesh));
    return viewport_.Renderer().UploadGeometry(obj);
}

void MainWindow::ScheduleThumbnailPrewarm() {
    // Count how many SceneryInstances reference each model hash; sort descending
    // and queue the top 64 for pre-generation over the next ~22 frames.
    constexpr size_t kPrewarmN = 64;
    std::unordered_map<uint32_t, size_t> freq;
    scene_.ForEach([&](const SceneEntity& e) {
        if (e.kind == EntityKind::SceneryInstance && e.hash)
            ++freq[e.hash];
    });
    std::vector<std::pair<size_t, uint32_t>> ranked;
    ranked.reserve(freq.size());
    for (const auto& [h, n] : freq) ranked.push_back({ n, h });
    std::sort(ranked.rbegin(), ranked.rend());  // descending by count

    prewarmQueue_.clear();
    const size_t limit = std::min(ranked.size(), kPrewarmN);
    for (size_t i = 0; i < limit; ++i)
        prewarmQueue_.push_back(ranked[i].second);
    LOG_INFO("ThumbnailPrewarm: {} model hashes queued", prewarmQueue_.size());
}

void MainWindow::UploadSectionTextures(uint32_t sectionNumber) {
    auto it = scene_.Database().LoadedSections().find(sectionNumber);
    if (it == scene_.Database().LoadedSections().end()) return;
    for (auto& tpk : it->second.texturePacks) {
        textures_.UploadBlock(tpk);
        // Free the CPU copy once on the GPU - the exporter never rewrites
        // texture data, and this keeps full-map RAM usage reasonable.
        for (auto& tex : tpk.textures)
            if (tex.glHandle) { tex.data.clear(); tex.data.shrink_to_fit(); }
    }
}

// --- Input -----------------------------------------------------------------------
const SolidObject* MainWindow::ResolveModel(const SceneEntity& e) const {
    if (e.kind == EntityKind::GeometryObject) {
        auto it = scene_.Database().LoadedSections().find(e.sectionNumber);
        if (it != scene_.Database().LoadedSections().end() &&
            e.containerIndex < it->second.solidLists.size()) {
            const auto& sl = it->second.solidLists[e.containerIndex];
            if (e.elementIndex < sl.objects.size()) return &sl.objects[e.elementIndex];
        }
        return nullptr;
    }
    if (e.kind == EntityKind::SceneryInstance && e.hash)
        return scene_.FindGeometryByHash(e.hash);
    return nullptr;
}

// Nearest ray-triangle hit against a model, in the object's local space (the
// ray is inverse-transformed once, so t comes out world-comparable). Tests both
// face windings — tunnels/roads must be pickable from any side.
static bool RayMeshNearest(const glm::vec3& ro, const glm::vec3& rd,
                           const SolidObject& model, const glm::mat4& xf, float& tOut) {
    const glm::mat4 inv = glm::inverse(xf);
    const glm::vec3 lo  = glm::vec3(inv * glm::vec4(ro, 1.0f));
    const glm::vec3 ld  = glm::vec3(inv * glm::vec4(rd, 0.0f));   // not normalized
    float best = std::numeric_limits<float>::max();
    bool  hit  = false;
    for (const auto& m : model.meshes) {
        const auto& V = m.vertices;
        const auto& I = m.indices;
        const size_t vn = V.size();
        for (size_t i = 0; i + 2 < I.size(); i += 3) {
            const uint16_t ia = I[i], ib = I[i + 1], ic = I[i + 2];
            if (ia >= vn || ib >= vn || ic >= vn) continue;
            const glm::vec3 v0(V[ia].pos[0], V[ia].pos[1], V[ia].pos[2]);
            const glm::vec3 v1(V[ib].pos[0], V[ib].pos[1], V[ib].pos[2]);
            const glm::vec3 v2(V[ic].pos[0], V[ic].pos[1], V[ic].pos[2]);
            const glm::vec3 e1 = v1 - v0, e2 = v2 - v0;
            const glm::vec3 p  = glm::cross(ld, e2);
            const float det = glm::dot(e1, p);
            if (std::abs(det) < 1e-8f) continue;          // parallel
            const float invDet = 1.0f / det;
            const glm::vec3 tv = lo - v0;
            const float u = glm::dot(tv, p) * invDet;
            if (u < 0.0f || u > 1.0f) continue;
            const glm::vec3 q = glm::cross(tv, e1);
            const float v = glm::dot(ld, q) * invDet;
            if (v < 0.0f || u + v > 1.0f) continue;
            const float t = glm::dot(e2, q) * invDet;
            if (t > 1e-4f && t < best) { best = t; hit = true; }
        }
    }
    if (hit) tOut = best;
    return hit;
}

ObjectID MainWindow::PickEntityPrecise(const glm::vec3& ro, const glm::vec3& rd) {
    std::vector<ObjectID> cands;
    viewport_.Renderer().PickCandidates(ro, rd, cands);

    float    bestTriT = std::numeric_limits<float>::max(), bestAabbT = bestTriT;
    ObjectID bestTri  = kInvalidID, bestAabb = kInvalidID;

    for (ObjectID id : cands) {
        const auto* e = scene_.Find(id);
        if (!e) continue;

        // Track nearest-AABB as a fallback for entities with no real mesh
        // (markers, unresolved scenery shown as boxes).
        if (const auto* inst = viewport_.Renderer().FindInstance(id)) {
            float at;
            if (RayAABB(ro, rd, inst->worldBounds.min, inst->worldBounds.max, at) &&
                at < bestAabbT) { bestAabbT = at; bestAabb = id; }
        }

        const SolidObject* model = ResolveModel(*e);
        if (model && !model->meshes.empty()) {
            float t;
            if (RayMeshNearest(ro, rd, *model, RenderTransformFor(*e), t) && t < bestTriT) {
                bestTriT = t; bestTri = id;
            }
        }
    }
    return bestTri != kInvalidID ? bestTri : bestAabb;
}

void MainWindow::HandlePicking() {
    VanGuiIO& io = VanGui::GetIO();
    if (io.WantCaptureMouse || gizmo_.IsDragging()) return;

    if (VanGui::IsMouseReleased(VanGuiMouseButton_Left)) {
        const VanVec2 delta = VanGui::GetMouseDragDelta(VanGuiMouseButton_Left);
        const bool wasDrag = (delta.x * delta.x + delta.y * delta.y) > 16.0f;
        if (!wasDrag && !io.KeyAlt) {
            glm::vec3 ro, rd;
            viewport_.MouseRay(ro, rd);
            ObjectID hit = PickEntityPrecise(ro, rd);
            if (hit != kInvalidID) {
                if (io.KeyCtrl) selection_.Toggle(hit);
                else            selection_.Select(hit);
            } else if (!io.KeyCtrl) {
                selection_.Clear();
            }
        }
    }
}

void MainWindow::HandleContextMenu() {
    VanGuiIO& io = VanGui::GetIO();

    // Open on a right-CLICK in the 3D view: released without dragging (a held
    // RMB is the fly-camera), not over UI, not mid-gizmo.
    if (!io.WantCaptureMouse && !gizmo_.IsDragging() &&
        VanGui::IsMouseReleased(VanGuiMouseButton_Right)) {
        const VanVec2 d = VanGui::GetMouseDragDelta(VanGuiMouseButton_Right);
        if (d.x * d.x + d.y * d.y <= 16.0f) {
            glm::vec3 ro, rd;
            viewport_.MouseRay(ro, rd);
            const ObjectID hit = PickEntityPrecise(ro, rd);
            if (hit != kInvalidID && !selection_.IsSelected(hit))
                selection_.Select(hit);
            VanGui::OpenPopup("##viewportctx");
        }
    }

    if (!VanGui::BeginPopup("##viewportctx")) return;

    const bool hasSel = !selection_.Empty();
    const auto* e = hasSel ? scene_.Find(selection_.Primary()) : nullptr;
    if (e) {
        VanGui::TextDisabled("%s", e->name.c_str());
        VanGui::Separator();
    }

    const auto mode = gizmo_.GetMode();
    if (VanGui::MenuItem("Move",   "W", mode == TransformGizmo::Mode::Translate))
        gizmo_.SetMode(TransformGizmo::Mode::Translate);
    if (VanGui::MenuItem("Rotate", "E", mode == TransformGizmo::Mode::Rotate))
        gizmo_.SetMode(TransformGizmo::Mode::Rotate);
    if (VanGui::MenuItem("Scale",  "R", mode == TransformGizmo::Mode::Scale))
        gizmo_.SetMode(TransformGizmo::Mode::Scale);
    bool snap = gizmo_.SnapEnabled();
    if (VanGui::MenuItem("Snap", "X", &snap)) gizmo_.SetSnap(snap);
    VanGui::Separator();

    if (VanGui::MenuItem("Duplicate", "Ctrl+D", false, hasSel))
        { if (ctx_.duplicateSelection) ctx_.duplicateSelection(); }
    if (VanGui::MenuItem("Delete", "Del", false, hasSel))
        DeleteSelection();
    VanGui::Separator();

    if (VanGui::MenuItem("Frame Selection", "F", false, hasSel))
        ctx_.frameEntity(selection_.Primary());
    if (VanGui::MenuItem("Undo", "Ctrl+Z", false, undo_.CanUndo())) undo_.Undo();
    if (VanGui::MenuItem("Redo", "Ctrl+Y", false, undo_.CanRedo())) undo_.Redo();
    VanGui::Separator();
    if (VanGui::MenuItem("Deselect", "Esc", false, hasSel))
        selection_.Clear();

    VanGui::EndPopup();
}

void MainWindow::DrawViewportToolbar() {
    const VanGuiViewport* vp = VanGui::GetMainViewport();
    const float menuH = VanGui::GetFrameHeight();

    constexpr VanGuiWindowFlags flags =
        VanGuiWindowFlags_NoDecoration | VanGuiWindowFlags_NoMove |
        VanGuiWindowFlags_NoSavedSettings | VanGuiWindowFlags_AlwaysAutoResize |
        VanGuiWindowFlags_NoFocusOnAppearing | VanGuiWindowFlags_NoDocking;
    VanGui::SetNextWindowPos(
        VanVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + menuH + 8.0f),
        VanGuiCond_Always, VanVec2(0.5f, 0.0f));
    VanGui::SetNextWindowBgAlpha(0.72f);
    if (!VanGui::Begin("##vptoolbar", nullptr, flags)) { VanGui::End(); return; }

    const auto mode = gizmo_.GetMode();
    auto modeBtn = [&](const char* label, TransformGizmo::Mode m, const char* tip) {
        const bool active = (mode == m);
        if (active)
            VanGui::PushStyleColor(VanGuiCol_Button,
                                   VanGui::GetStyleColorVec4(VanGuiCol_ButtonActive));
        if (VanGui::SmallButton(label)) gizmo_.SetMode(m);
        if (active) VanGui::PopStyleColor();
        if (VanGui::IsItemHovered()) VanGui::SetTooltip("%s", tip);
        VanGui::SameLine();
    };
    modeBtn("Move",   TransformGizmo::Mode::Translate, "Translate (W)");
    modeBtn("Rotate", TransformGizmo::Mode::Rotate,    "Rotate (E)");
    modeBtn("Scale",  TransformGizmo::Mode::Scale,     "Scale (R)");

    bool snap = gizmo_.SnapEnabled();
    if (VanGui::Checkbox("Snap", &snap)) gizmo_.SetSnap(snap);
    if (VanGui::IsItemHovered()) VanGui::SetTooltip("Grid snapping (X)");
    VanGui::SameLine();
    VanGui::TextDisabled("|");
    VanGui::SameLine();

    auto actionBtn = [&](const char* label, bool enabled, const char* tip,
                         auto&& fn) {
        VanGui::BeginDisabled(!enabled);
        if (VanGui::SmallButton(label)) fn();
        VanGui::EndDisabled();
        if (VanGui::IsItemHovered()) VanGui::SetTooltip("%s", tip);
        VanGui::SameLine();
    };
    actionBtn("Undo", undo_.CanUndo(), "Undo (Ctrl+Z)", [&] { undo_.Undo(); });
    actionBtn("Redo", undo_.CanRedo(), "Redo (Ctrl+Y)", [&] { undo_.Redo(); });
    VanGui::TextDisabled("|");
    VanGui::SameLine();

    const bool hasSel = !selection_.Empty();
    actionBtn("Duplicate", hasSel, "Duplicate selection (Ctrl+D)",
              [&] { if (ctx_.duplicateSelection) ctx_.duplicateSelection(); });
    actionBtn("Delete", hasSel, "Delete selection (Del)",
              [&] { DeleteSelection(); });
    actionBtn("Frame", hasSel, "Frame selection (F)",
              [&] { ctx_.frameEntity(selection_.Primary()); });
    VanGui::NewLine();
    VanGui::End();
}

void MainWindow::HandleGizmo() {
    if (selection_.Empty()) {
        gizmo_.SetTarget(glm::mat4(1.0f), false);
        viewport_.SetInputBlocked(false);
        return;
    }

    auto* e = scene_.Find(selection_.Primary());
    if (!e) return;

    // Trigger / marker entities are read-only in this milestone: no gizmo.
    if (IsReadOnlyKind(e->kind)) {
        gizmo_.SetTarget(glm::mat4(1.0f), false);
        viewport_.SetInputBlocked(false);
        return;
    }

    // World-mesh gate: transforming raw geometry rewrites shared solids and
    // the game's visibility data does not follow. Off by default (View menu).
    if (e->kind == EntityKind::GeometryObject && !ctx_.allowWorldMeshEdits) {
        gizmo_.SetTarget(glm::mat4(1.0f), false);
        viewport_.SetInputBlocked(false);
        ctx_.Status("World-mesh edits are disabled (View > Allow world-mesh "
                    "edits)");
        return;
    }

    if (!gizmo_.IsDragging())
        gizmo_.SetTarget(e->transform, true);

    VanGuiIO& io = VanGui::GetIO();
    const bool mouseDown = !io.WantCaptureMouse &&
                           VanGui::IsMouseDown(VanGuiMouseButton_Left) && !io.KeyAlt;

    glm::vec3 ro, rd;
    viewport_.MouseRay(ro, rd);
    const float camDist = viewport_.Camera().radius;

    // Which selected entities does the gizmo drive? Everything editable —
    // the whole point of a multi-selection.
    auto movable = [&](const SceneEntity* o) {
        if (!o || IsReadOnlyKind(o->kind)) return false;
        if (o->kind == EntityKind::GeometryObject && !ctx_.allowWorldMeshEdits)
            return false;
        return true;
    };

    glm::mat4 next;
    bool changed = false;
    const bool consumed = gizmo_.Update(ro, rd, mouseDown, camDist, next, changed);
    viewport_.SetInputBlocked(consumed || gizmo_.IsDragging());

    // Capture before-states for the whole group at drag start (undo).
    if (gizmo_.IsDragging() && !wasGizmoDragging_) {
        groupDragBefore_.clear();
        for (ObjectID oid : selection_.All()) {
            const auto* o = scene_.Find(oid);
            if (movable(o)) groupDragBefore_.push_back({ oid, o->transform });
        }
    }
    wasGizmoDragging_ = gizmo_.IsDragging();

    if (changed) {
        // World-space delta of the primary this frame, applied to the rest of
        // the selection so a group drag moves the group.
        const glm::mat4 delta = next * glm::inverse(e->transform);
        scene_.ApplyTransform(e->id, next);
        for (ObjectID oid : selection_.All()) {
            if (oid == e->id) continue;
            auto* o = scene_.Find(oid);
            if (!movable(o)) continue;
            scene_.ApplyTransform(oid, delta * o->transform);
        }
    }

    glm::mat4 before, after;
    if (gizmo_.ConsumeDragResult(before, after)) {
        std::vector<TransformCommand::Entry> entries;
        entries.reserve(groupDragBefore_.size());
        for (const auto& [oid, beforeT] : groupDragBefore_) {
            const auto* o = scene_.Find(oid);
            if (o) entries.push_back({ oid, beforeT, o->transform });
        }
        if (entries.empty())
            entries.push_back({ e->id, before, after });
        const std::string label = entries.size() > 1
            ? "Gizmo " + std::to_string(entries.size()) + " objects"
            : "Gizmo " + e->name;
        undo_.Push(std::make_unique<TransformCommand>(label, std::move(entries)),
                   /*execute=*/false);
        groupDragBefore_.clear();
    }
}

void MainWindow::HandleKey(int key, int action, int mods) {
    if (action != GLFW_PRESS) return;
    const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0;

    // While fly-navigating (RMB held), WASD/QE belong to the camera - do not
    // let W/E/R/X/F flip gizmo modes mid-flight.
    if (!ctrl && glfwGetMouseButton(viewport_.Window(), GLFW_MOUSE_BUTTON_RIGHT)
                     == GLFW_PRESS)
        return;

    switch (key) {
        case GLFW_KEY_W: if (!ctrl) gizmo_.SetMode(TransformGizmo::Mode::Translate); break;
        case GLFW_KEY_E: if (!ctrl) gizmo_.SetMode(TransformGizmo::Mode::Rotate); break;
        case GLFW_KEY_R: if (!ctrl) gizmo_.SetMode(TransformGizmo::Mode::Scale); break;
        case GLFW_KEY_X: if (!ctrl) gizmo_.SetSnap(!gizmo_.SnapEnabled()); break;
        case GLFW_KEY_F:
            if (!selection_.Empty()) ctx_.frameEntity(selection_.Primary());
            break;
        case GLFW_KEY_G:
            if (!ctrl && ctx_.streetView) ctx_.streetView();
            break;
        case GLFW_KEY_ESCAPE:
            selection_.Clear();
            break;
        case GLFW_KEY_DELETE:
            DeleteSelection();
            break;
        case GLFW_KEY_D: if (ctrl) DuplicateSelection(); break;
        case GLFW_KEY_Z: if (ctrl) undo_.Undo(); break;
        case GLFW_KEY_Y: if (ctrl) undo_.Redo(); break;
        case GLFW_KEY_S: if (ctrl) ctx_.saveChanges(); break;
        case GLFW_KEY_O:
            if (ctrl) {
                fileDialog_.PickFolder("Select your Need for Speed: Most Wanted folder",
                                       [this](const std::filesystem::path& p) { OpenGameDir(p); });
            }
            break;
        case GLFW_KEY_F4: viewport_.Settings().wireframe   = !viewport_.Settings().wireframe; break;
        case GLFW_KEY_F5: viewport_.Settings().showGrid    = !viewport_.Settings().showGrid; break;
        case GLFW_KEY_F6: viewport_.Settings().showTextures= !viewport_.Settings().showTextures; break;
        default: break;
    }
}

// --- Layout -----------------------------------------------------------------------
// Real editor workspace: every panel is its own dockable window — movable,
// resizable, closable (Window menu) and dockable to another window or a screen
// edge (VanGui docking is enabled in Viewport::Init). On first run they open in
// a clean edge layout (Outliner + Properties left, a tabbed Tools window and the
// Gameplay window on the right); the 3D viewport fills the gap between them and
// the arrangement persists across sessions. "Reset Layout" snaps everything back.
void MainWindow::DrawSidebar() {
    const VanGuiViewport* vp = VanGui::GetMainViewport();
    const float menuH   = VanGui::GetFrameHeight();
    const float statusH = ctx_.showStatusBar ? VanGui::GetFrameHeight() * 1.2f : 0.0f;
    const float top     = vp->Pos.y + menuH;
    const float h       = vp->Size.y - menuH - statusH;
    const float leftW   = 320.0f;
    const float rightW  = 360.0f;
    sidebarWidth_ = leftW;   // kept for the loading overlay's centring

    // Default arrangement. On "Reset Layout" we force it (Always) and undock any
    // floating panels; otherwise it only seeds the very first run (FirstUseEver).
    const bool reset = ctx_.requestResetLayout;
    ctx_.requestResetLayout = false;
    if (reset)
        ctx_.showOutliner = ctx_.showProperties = ctx_.showTools = ctx_.showGameplay = true;
    const VanGuiCond cond = reset ? VanGuiCond_Always : VanGuiCond_FirstUseEver;

    auto place = [&](const VanVec2& pos, const VanVec2& size) {
        if (reset) VanGui::SetNextWindowDockID(0, VanGuiCond_Always);  // undock
        VanGui::SetNextWindowPos(pos, cond);
        VanGui::SetNextWindowSize(size, cond);
    };

    // ── Left column: Outliner (top) + Properties (bottom) ────────────────────
    if (ctx_.showOutliner) {
        place(VanVec2(vp->Pos.x, top), VanVec2(leftW, h * 0.52f));
        if (VanGui::Begin("Outliner", &ctx_.showOutliner))
            outliner_.DrawContents(ctx_, VanGui::GetContentRegionAvail().y);
        VanGui::End();
    }
    if (ctx_.showProperties) {
        place(VanVec2(vp->Pos.x, top + h * 0.52f), VanVec2(leftW, h * 0.48f));
        if (VanGui::Begin("Properties", &ctx_.showProperties))
            properties_.DrawContents(ctx_);
        VanGui::End();
    }

    // ── Right column: Tools (tabbed browsers) + Gameplay ─────────────────────
    if (ctx_.showTools) {
        place(VanVec2(vp->Pos.x + vp->Size.x - rightW, top), VanVec2(rightW, h * 0.62f));
        if (VanGui::Begin("Tools", &ctx_.showTools)) {
            if (VanGui::BeginTabBar("##toolstabs",
                    VanGuiTabBarFlags_FittingPolicyScroll | VanGuiTabBarFlags_Reorderable)) {
                if (VanGui::BeginTabItem("Assets")) {
                    assetLibrary_.DrawContents(ctx_, VanGui::GetContentRegionAvail().y);
                    VanGui::EndTabItem();
                }
                if (VanGui::BeginTabItem("Textures")) {
                    textureBrowser_.DrawContents(ctx_, VanGui::GetContentRegionAvail().y);
                    VanGui::EndTabItem();
                }
                if (VanGui::BeginTabItem("Effects")) {
                    emitterPanel_.DrawContents(ctx_, VanGui::GetContentRegionAvail().y);
                    VanGui::EndTabItem();
                }
                if (VanGui::BeginTabItem("Attributes")) {
                    vaultPanel_.DrawContents(ctx_, VanGui::GetContentRegionAvail().y);
                    VanGui::EndTabItem();
                }
                if (VanGui::BeginTabItem("Layers")) {
                    bool showDup = scene_.ShowLibraryDuplicates();
                    if (VanGui::Checkbox("Show library duplicates", &showDup))
                        scene_.SetShowLibraryDuplicates(showDup);
                    VanGui::SameLine();
                    VanGui::TextDisabled("(%zu hidden)", scene_.LibraryDuplicateCount());
                    if (VanGui::IsItemHovered())
                        VanGui::SetTooltip(
                            "Models defined as direct geometry that scenery also\n"
                            "places by hash render twice. Those direct copies are\n"
                            "hidden by default so each model renders once.");
                    VanGui::EndTabItem();
                }
                if (VanGui::BeginTabItem("View")) {
                    viewportPanel_.DrawContents(ctx_);
                    VanGui::EndTabItem();
                }
                VanGui::EndTabBar();
            }
        }
        VanGui::End();
    }

    if (ctx_.showGameplay) {
        place(VanVec2(vp->Pos.x + vp->Size.x - rightW, top + h * 0.62f),
              VanVec2(rightW, h * 0.38f));
        if (VanGui::Begin("Gameplay", &ctx_.showGameplay))
            gameplay_.DrawContents(ctx_);
        VanGui::End();
    }
}

void MainWindow::DrawTriggerLegend() {
    // Collect the visible trigger region types (and marker visibility).
    const auto* ids = scene_.SectionEntities(0);
    if (!ids || ids->empty()) return;
    const auto& regions = scene_.Database().TriggerRegions().regions;

    std::map<uint32_t, size_t> visibleTypes;
    bool markersOn = false;
    for (ObjectID id : *ids) {
        const auto* e = scene_.Find(id);
        if (!e || !e->visible) continue;
        if (e->kind == EntityKind::TriggerRegion &&
            e->elementIndex < regions.size())
            ++visibleTypes[regions[e->elementIndex].type];
        else if (e->kind == EntityKind::PositionMarker)
            markersOn = true;
    }
    if (visibleTypes.empty() && !markersOn) return;

    const VanGuiViewport* vp = VanGui::GetMainViewport();
    VanGui::SetNextWindowPos(VanVec2(vp->Pos.x + vp->Size.x - 14.0f,
                                   vp->Pos.y + VanGui::GetFrameHeight() + 14.0f),
                            VanGuiCond_Always, VanVec2(1.0f, 0.0f));
    VanGui::SetNextWindowBgAlpha(0.85f);
    constexpr VanGuiWindowFlags flags =
        VanGuiWindowFlags_NoDecoration | VanGuiWindowFlags_NoMove |
        VanGuiWindowFlags_NoSavedSettings | VanGuiWindowFlags_AlwaysAutoResize |
        VanGuiWindowFlags_NoFocusOnAppearing;
    if (VanGui::Begin("##triggerlegend", nullptr, flags)) {
        VanGui::TextDisabled("Trigger overlays");
        VanGui::Separator();
        for (auto& [t, n] : visibleTypes) {
            const uint8_t* c = TriggerRegionTypeColor(t);
            (void)VanGui::ColorButton(("##lg" + std::to_string(t)).c_str(),
                               VanVec4(c[0] / 255.0f, c[1] / 255.0f,
                                      c[2] / 255.0f, 1.0f),
                               VanGuiColorEditFlags_NoTooltip |
                               VanGuiColorEditFlags_NoPicker, VanVec2(13, 13));
            VanGui::SameLine();
            VanGui::Text("T%u %s", t, TriggerRegionTypeDesc(t));
            VanGui::SameLine();
            VanGui::TextDisabled("(%zu)", n);
        }
        if (markersOn) {
            (void)VanGui::ColorButton("##lgm", VanVec4(0.78f, 0.47f, 0.16f, 1.0f),
                               VanGuiColorEditFlags_NoTooltip |
                               VanGuiColorEditFlags_NoPicker, VanVec2(13, 13));
            VanGui::SameLine();
            VanGui::Text("Markers");
        }
        VanGui::TextDisabled("type meanings: being verified\nin-game (Gameplay panel)");
    }
    VanGui::End();
}

void MainWindow::DrawLoadingOverlay() {
    if (pendingSections_.empty()) return;

    const VanGuiViewport* vp = VanGui::GetMainViewport();
    const float w = 380.0f;
    VanGui::SetNextWindowPos(VanVec2(vp->Pos.x + (vp->Size.x + sidebarWidth_) * 0.5f,
                                   vp->Pos.y + vp->Size.y * 0.5f),
                            VanGuiCond_Always, VanVec2(0.5f, 0.5f));
    VanGui::SetNextWindowSize(VanVec2(w, 0));
    VanGui::SetNextWindowBgAlpha(0.92f);
    constexpr VanGuiWindowFlags flags =
        VanGuiWindowFlags_NoDecoration | VanGuiWindowFlags_NoMove |
        VanGuiWindowFlags_NoSavedSettings | VanGuiWindowFlags_NoInputs;
    if (VanGui::Begin("##loading", nullptr, flags)) {
        VanGui::Spinner("##sp", 10.0f, 2.5f);
        VanGui::SameLine(0.0f, 8.0f);
        VanGui::Text("Loading Rockport...");
        const float frac = ctx_.loadTotal
            ? (float)ctx_.loadDone / (float)ctx_.loadTotal : 0.0f;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%zu / %zu sections",
                      ctx_.loadDone, ctx_.loadTotal);
        VanGui::ProgressBar(frac, VanVec2(-1, 0), buf);
        auto stats = scene_.GetStats();
        VanGui::TextDisabled("%zu objects | %zu triangles so far",
                            stats.entities, stats.triangles);
    }
    VanGui::End();
}

// Track picker: shown after an install is opened. Lists every track found in
// TRACKS/ (always shown, even for a single track) and surfaces any install
// warnings so the user knows up front if something required is missing.
void MainWindow::DrawTrackPicker() {
    if (showTrackPicker_) {
        VanGui::OpenPopup("Select Track##picker");
        showTrackPicker_ = false;
    }
    VanGui::SetNextWindowSize(VanVec2(460, 0), VanGuiCond_Appearing);
    bool open = true;
    if (!VanGui::BeginPopupModal("Select Track##picker", &open,
                                VanGuiWindowFlags_NoSavedSettings))
        return;

    if (install_) {
        VanGui::TextDisabled("%s", install_->Root().string().c_str());
        VanGui::Separator();
        VanGui::TextWrapped("Choose a track to load:");
        VanGui::Spacing();

        for (const auto& t : install_->Tracks()) {
            std::string label = t.name;
            if (!t.hasStream) label += "  (no stream - geometry will be missing)";
            if (VanGui::Selectable(label.c_str())) {
                std::string name = t.name;
                VanGui::CloseCurrentPopup();
                VanGui::EndPopup();
                OpenTrack(name);
                return;
            }
        }

        if (!install_->Warnings().empty()) {
            VanGui::Separator();
            VanGui::TextColored(VanVec4(1.0f, 0.8f, 0.3f, 1.0f), "Warnings:");
            for (const auto& w : install_->Warnings())
                VanGui::BulletText("%s", w.c_str());
        }
    }

    VanGui::Separator();
    if (VanGui::Button("Cancel", VanVec2(80, 0)))
        VanGui::CloseCurrentPopup();
    VanGui::EndPopup();
}

// Startup prompt offering to reopen the last-used install directory.
void MainWindow::DrawReopenPrompt() {
    if (showReopenPrompt_) {
        VanGui::OpenPopup("Reopen install##reopen");
        showReopenPrompt_ = false;
    }
    VanGui::SetNextWindowSize(VanVec2(480, 0), VanGuiCond_Appearing);
    bool open = true;
    if (!VanGui::BeginPopupModal("Reopen install##reopen", &open,
                                VanGuiWindowFlags_NoSavedSettings))
        return;

    VanGui::TextWrapped("Reopen your last Most Wanted install?");
    VanGui::Spacing();
    VanGui::TextDisabled("%s", reopenDir_.string().c_str());
    VanGui::Spacing();
    VanGui::Separator();

    if (VanGui::Button("Reopen", VanVec2(110, 0))) {
        std::filesystem::path dir = reopenDir_;
        VanGui::CloseCurrentPopup();
        VanGui::EndPopup();
        OpenGameDir(dir);
        return;
    }
    VanGui::SameLine();
    if (VanGui::Button("Choose another...", VanVec2(150, 0))) {
        VanGui::CloseCurrentPopup();
        VanGui::EndPopup();
        fileDialog_.PickFolder("Select your Need for Speed: Most Wanted folder",
                               [this](const std::filesystem::path& p) { OpenGameDir(p); });
        return;
    }
    VanGui::SameLine();
    if (VanGui::Button("Cancel", VanVec2(80, 0)))
        VanGui::CloseCurrentPopup();
    VanGui::EndPopup();
}

void MainWindow::DrawValidationWindow() {
    if (!ctx_.showValidation) return;
    VanGui::SetNextWindowSize(VanVec2(520, 320), VanGuiCond_FirstUseEver);
    if (VanGui::Begin("Validation", &ctx_.showValidation)) {
        if (VanGui::Button("Run again")) ctx_.runValidation();
        VanGui::SameLine();
        VanGui::TextDisabled("%zu findings", ctx_.validationIssues.size());
        VanGui::Separator();
        for (const auto& issue : ctx_.validationIssues) {
            VanVec4 col = issue.severity == IssueSeverity::Error
                ? VanVec4(1, 0.35f, 0.35f, 1)
                : issue.severity == IssueSeverity::Warning
                    ? VanVec4(1, 0.8f, 0.3f, 1)
                    : VanVec4(0.6f, 0.6f, 0.65f, 1);
            VanGui::TextColored(col, "[%s]", IssueSeverityName(issue.severity));
            VanGui::SameLine();
            if (issue.entity != kInvalidID) {
                VanGui::PushID((int)issue.entity);
                if (VanGui::Selectable(issue.message.c_str())) {
                    selection_.Select(issue.entity);
                    ctx_.frameEntity(issue.entity);
                }
                VanGui::PopID();
            } else {
                VanGui::TextWrapped("%s", issue.message.c_str());
            }
        }
        if (ctx_.validationIssues.empty())
            VanGui::TextDisabled("No issues found.");
    }
    VanGui::End();
}

// --- Command palette + keyboard shortcuts (VanGUI registries) -----------------
// Every action is a captureless thunk receiving `this` via the shortcut
// user-data pointer, mirrored into the Ctrl+K command palette. This is the
// ActionRegistry the audit asked for, using VanGUI's own machinery.
void MainWindow::RegisterShortcutsAndCommands() {
    auto self = [](void* ud) -> MainWindow* { return static_cast<MainWindow*>(ud); };

    struct Cmd { const char* name; const char* keywords; VanGuiKeyChord chord;
                 void (*fn)(MainWindow*); };
    static const Cmd cmds[] = {
        { "File: Open Game Directory\xe2\x80\xa6", "open load install directory",
          VanGuiMod_Ctrl | VanGuiKey_O,
          [](MainWindow* w){ w->fileDialog_.PickFolder(
              "Select your Need for Speed: Most Wanted folder",
              [w](const std::filesystem::path& p){ w->OpenGameDir(p); }); } },
        { "File: Save Changes to BUN", "save write export bun",
          VanGuiMod_Ctrl | VanGuiKey_S,
          [](MainWindow* w){ if (w->ctx_.saveChanges) w->ctx_.saveChanges(); } },
        { "Edit: Undo", "undo revert", VanGuiMod_Ctrl | VanGuiKey_Z,
          [](MainWindow* w){ w->undo_.Undo(); } },
        { "Edit: Redo", "redo", VanGuiMod_Ctrl | VanGuiKey_Y,
          [](MainWindow* w){ w->undo_.Redo(); } },
        { "Edit: Duplicate selection", "duplicate copy", VanGuiMod_Ctrl | VanGuiKey_D,
          [](MainWindow* w){ w->DuplicateSelection(); } },
        { "View: Frame selection", "frame focus", 0,
          [](MainWindow* w){ if (!w->selection_.Empty())
              w->ctx_.frameEntity(w->selection_.Primary()); } },
        { "View: Frame all", "frame all fit", 0,
          [](MainWindow* w){ w->viewport_.Camera().FrameAll(w->scene_.WorldBounds()); } },
        { "Window: Console", "console log output", 0,
          [](MainWindow* w){ w->showConsole_ = !w->showConsole_; } },
        { "Window: Statistics", "stats fps frame", 0,
          [](MainWindow* w){ w->showStats_ = !w->showStats_; } },
        { "Window: Overlays", "overlay collision road debug", 0,
          [](MainWindow* w){ w->showOverlays_ = !w->showOverlays_; } },
        { "Window: Camera bookmarks", "bookmark camera view", 0,
          [](MainWindow* w){ w->showBookmarks_ = !w->showBookmarks_; } },
        { "Window: History", "undo history stack", 0,
          [](MainWindow* w){ w->showHistory_ = !w->showHistory_; } },
        { "Tools: Validate scene", "validate check errors", 0,
          [](MainWindow* w){ w->ctx_.runValidation(); w->ctx_.showValidation = true; } },
        { "View: Reset layout", "reset layout panels", 0,
          [](MainWindow* w){ w->ctx_.requestResetLayout = true; } },
    };

    // Store the callback + this pointer in a stable per-command trampoline.
    struct Bound { void (*fn)(MainWindow*); MainWindow* self; };
    static std::vector<Bound> bounds;
    bounds.clear();
    bounds.reserve(sizeof(cmds) / sizeof(cmds[0]) + 1);
    auto thunk = [](void* ud) {
        auto* b = static_cast<Bound*>(ud);
        b->fn(b->self);
    };
    for (const auto& c : cmds) {
        bounds.push_back({ c.fn, this });
        Bound* b = &bounds.back();
        if (c.chord)
            VanGui::RegisterShortcut(c.chord, c.name, thunk, b);
        VanGui::RegisterCommand({ c.name, c.keywords, thunk, b });
    }
    // Palette opener (Ctrl+K is built in; also bind Ctrl+Shift+P).
    static MainWindow* palSelf = this;
    (void)self; (void)palSelf;
    VanGui::RegisterShortcut(VanGuiMod_Ctrl | VanGuiMod_Shift | VanGuiKey_P,
                             "Command palette\xe2\x80\xa6",
                             [](void*){ VanGui::OpenCommandPalette(); }, nullptr);
}

// --- Autosave & crash restore -------------------------------------------------------
namespace {
std::filesystem::path AutosaveDir() {
    return AppConfig::ConfigPath().parent_path() / "autosave";
}
std::filesystem::path SessionMarkerPath() {
    return AutosaveDir() / "session.lock";
}
} // namespace

void MainWindow::MaybeAutosave() {
    constexpr double kIntervalSec = 240.0;
    const double now = glfwGetTime();
    if (autosaveLast_ == 0.0) autosaveLast_ = now;   // arm on first frame
    if (now - autosaveLast_ < kIntervalSec) return;
    if (ctx_.IsLoading() || gizmo_.IsDragging()) return;
    if (!scene_.Database().Loaded()) { autosaveLast_ = now; return; }
    if (scene_.DirtyCount() == 0 && scene_.StructureDirtyCount() == 0) {
        autosaveLast_ = now;
        return;
    }

    std::error_code ec;
    std::filesystem::create_directories(AutosaveDir(), ec);
    const auto slotPath = AutosaveDir() /
        ("slot" + std::to_string(autosaveSlot_) + ".nfsproj");
    if (auto r = ProjectFile::Save(scene_, slotPath); r) {
        std::ofstream marker(SessionMarkerPath(), std::ios::trunc);
        marker << slotPath.string();
        autosaveSlot_ = (autosaveSlot_ + 1) % 3;
        ctx_.Status("Autosaved session (" + slotPath.filename().string() + ")");
        LOG_INFO("Autosave: {}", slotPath.string());
    } else {
        LOG_WARN("Autosave failed: {}", r.error);
    }
    autosaveLast_ = now;
}

void MainWindow::DrawRestorePrompt() {
    // One-time startup check for an unclean-exit marker.
    if (!restoreChecked_) {
        restoreChecked_ = true;
        std::error_code ec;
        if (std::filesystem::exists(SessionMarkerPath(), ec)) {
            std::ifstream marker(SessionMarkerPath());
            std::string p;
            std::getline(marker, p);
            if (!p.empty() && std::filesystem::exists(p, ec)) {
                restorePath_ = p;
                restoreOpen_ = true;
            } else {
                std::filesystem::remove(SessionMarkerPath(), ec);
            }
        }
    }
    if (!restoreOpen_) return;

    const VanGuiViewport* vp = VanGui::GetMainViewport();
    VanGui::SetNextWindowPos(VanVec2(vp->Pos.x + vp->Size.x * 0.5f,
                                     vp->Pos.y + vp->Size.y * 0.35f),
                             VanGuiCond_Appearing, VanVec2(0.5f, 0.5f));
    if (VanGui::Begin("Restore session?##restore", &restoreOpen_,
                      VanGuiWindowFlags_AlwaysAutoResize |
                      VanGuiWindowFlags_NoCollapse |
                      VanGuiWindowFlags_NoSavedSettings)) {
        VanGui::TextWrapped(
            "The last session did not exit cleanly. An autosaved copy of the "
            "unsaved edits was found:\n%s", restorePath_.string().c_str());
        VanGui::Spacing();
        if (VanGui::Button("Restore session", VanVec2(160, 0))) {
            auto r = ProjectFile::Load(scene_, restorePath_);
            if (r) (void)VanGui::NotifySuccess("Session restored");
            else   (void)VanGui::NotifyError("Restore failed: %s",
                                             r.error.c_str());
            std::error_code ec;
            std::filesystem::remove(SessionMarkerPath(), ec);
            restoreOpen_ = false;
        }
        VanGui::SameLine();
        if (VanGui::Button("Discard", VanVec2(120, 0))) {
            std::error_code ec;
            std::filesystem::remove(SessionMarkerPath(), ec);
            restoreOpen_ = false;
        }
    }
    VanGui::End();
}

// --- Main loop ----------------------------------------------------------------------
void MainWindow::Run() {
    while (viewport_.IsOpen() && !ctx_.requestExit) {
        viewport_.BeginFrame();
        thumbnails_.BeginFrame();
        // C2: drain prewarm queue at the same rate as the thumbnail budget.
        for (int _pi = 0; !prewarmQueue_.empty() && _pi < 3; ++_pi) {
            ctx_.thumbnailFor(prewarmQueue_.front());
            prewarmQueue_.pop_front();
        }

        menuBar_.Draw(ctx_);
        DrawSidebar();
        DrawViewportToolbar();
        if (ctx_.showStatusBar) statusBar_.Draw(ctx_);
        DrawValidationWindow();
        DrawTriggerLegend();
        DrawLoadingOverlay();
        DrawTrackPicker();
        DrawReopenPrompt();

        // Monster-GUI panels (togglable from the Window menu / palette).
        if (showConsole_)   console_.Draw(&showConsole_);
        if (showStats_)     stats_.Draw(&showStats_, ctx_);
        if (showOverlays_)  overlayPanel_.Draw(&showOverlays_, overlay_);
        if (showBookmarks_) bookmarks_.Draw(&showBookmarks_, ctx_);
        if (showHistory_)   history_.Draw(&showHistory_, ctx_);

        fileDialog_.Draw();
        VanGui::RenderNotifications();
        VanGui::RenderCommandPalette();   // Ctrl+K fuzzy command finder
        VanGui::DispatchShortcuts();      // declarative chord registry

        HandleGizmo();
        HandlePicking();
        HandleContextMenu();
        MaybeAutosave();
        DrawRestorePrompt();

        UpdatePlay(0.0);
        ProcessSectionQueue();

        viewport_.EndFrame();
    }

    // Clean exit: the crash marker must not survive, or the next launch
    // offers a stale restore.
    {
        std::error_code ec;
        std::filesystem::remove(SessionMarkerPath(), ec);
    }
}

} // namespace nfsmw
