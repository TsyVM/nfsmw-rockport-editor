#pragma once
#include "Common.h"
#include "editor/Scene.h"
#include "editor/UndoStack.h"
#include "editor/SelectionManager.h"
#include "editor/TransformGizmo.h"
#include "editor/ValidationSystem.h"
#include "renderer/Viewport.h"
#include "renderer/TextureManager.h"
#include <functional>
#include <filesystem>

namespace nfsmw {

class FileDialog;

/// Shared state + actions passed to every UI panel. Owned by MainWindow.
struct EditorContext {
    Scene*            scene     = nullptr;
    UndoStack*        undo      = nullptr;
    SelectionManager* selection = nullptr;
    TransformGizmo*   gizmo     = nullptr;
    Viewport*         viewport  = nullptr;
    TextureManager*   textures  = nullptr;
    FileDialog*       fileDialog= nullptr;

    // --- Actions (implemented by MainWindow) ---------------------------------
    std::function<void(const std::filesystem::path&)> openGameDir;
    std::function<void(uint32_t)>                     unloadSection;
    std::function<void()>                             saveChanges;
    std::function<void(const std::filesystem::path&, uint32_t)> exportOBJ;
    std::function<void(const std::filesystem::path&)> saveProject;
    std::function<void(const std::filesystem::path&)> loadProject;
    std::function<void(ObjectID)>                     frameEntity;
    std::function<void()>                             runValidation;
    /// Place a new instance of a model at the camera target (Asset Library).
    std::function<void(uint32_t hash, const std::string& name)> placeModel;
    /// GL texture handle of a small preview image for a model (0 = not
    /// rendered yet; generated lazily with a per-frame budget).
    std::function<uint32_t(uint32_t hash)> thumbnailFor;
    std::function<void()> deleteSelection;
    std::function<void()> duplicateSelection;
    /// Save edited FX emitter definitions back into attributes.bin (.bak made).
    std::function<void()> saveEmitters;
    /// Save edited attribute vault records back into attributes.bin (.bak made).
    std::function<void()> saveAttribs;
    /// Select + frame the camera on the placed AFX_*_EMITTER in the world that
    /// matches the given emitter-definition name (best-effort by keyword).
    std::function<void(const std::string& emitterName)> frameEmitter;
    /// Drop the camera to street level under the current view target -
    /// in-game driving perspective (G).
    std::function<void()> streetView;
    /// Toggle the living-world PLAY preview (foliage sway + driving traffic).
    std::function<void()> togglePlay;
    bool isPlaying = false;

    // --- UI state -------------------------------------------------------------
    bool showStatusBar   = true;
    /// Transforming raw world-mesh (geometry) objects rewrites the shared
    /// solids and desyncs cull/PVS data — gated off by default (View menu).
    bool allowWorldMeshEdits = false;
    bool showValidation  = false;
    bool requestExit     = false;

    // Dockable panel visibility (toggled from the Window menu). Panels are real
    // windows now — movable, resizable, closable and dockable to each other.
    bool showOutliner    = true;
    bool showProperties  = true;
    bool showTools       = true;   ///< Assets / Textures / Effects / Attributes / Layers / View
    bool showGameplay    = true;
    bool requestResetLayout = false; ///< snap panels back to the default arrangement

    // Monster-GUI panels (driven from the Window menu; owned by MainWindow).
    bool* showConsole    = nullptr;
    bool* showStats      = nullptr;
    bool* showOverlays   = nullptr;
    bool* showBookmarks  = nullptr;
    bool* showHistory    = nullptr;
    bool* showAbout      = nullptr;
    float* uiScale       = nullptr;   ///< View > UI Scale slider target

    // Map auto-load progress (sections).
    size_t loadTotal = 0;
    size_t loadDone  = 0;
    bool   IsLoading() const { return loadDone < loadTotal; }

    std::vector<ValidationIssue> validationIssues;
    std::string statusMessage = "Ready";

    void Status(std::string msg) { statusMessage = std::move(msg); }
};

} // namespace nfsmw
