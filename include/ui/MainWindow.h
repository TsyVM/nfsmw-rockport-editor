#pragma once
#include "Common.h"
#include "renderer/ThumbnailCache.h"
#include "ui/EditorContext.h"
#include "ui/MenuBar.h"
#include "ui/OutlinerPanel.h"
#include "ui/PropertiesPanel.h"
#include "ui/ViewportPanel.h"
#include "ui/AssetLibraryPanel.h"
#include "ui/EmitterPanel.h"
#include "ui/VaultPanel.h"
#include "ui/GameplayPanel.h"
#include "ui/TextureBrowserPanel.h"
#include "ui/StatusBar.h"
#include "ui/ToolPanels.h"
#include "ui/FileDialog.h"
#include "renderer/DebugOverlay.h"
#include "core/GameInstall.h"
#include "core/AppConfig.h"
#include <deque>
#include <filesystem>
#include <optional>

namespace nfsmw {

/// Application shell: owns all subsystems, wires callbacks, runs the loop.
/// Layout: menu bar on top, fixed sidebar on the left (tools / world tree /
/// properties), 3D scene filling the rest, status bar at the bottom.
class MainWindow {
public:
    MainWindow();

    Result<void> Init(int width = 1600, int height = 900);

    /// Open a Most Wanted install directory: validate it, then present the
    /// track picker. The primary entry point (menu, Ctrl+O, CLI arg).
    void OpenGameDir(const std::filesystem::path& dir);

    /// Open a master file directly (legacy path: derives the install root by
    /// guessing). Kept for direct-file / scripting use.
    void OpenMaster(const std::filesystem::path& path);

    /// Blocks until the window closes.
    void Run();

private:
    // Subsystems (construction order matters: scene before undo).
    Viewport         viewport_;
    TextureManager   textures_;
    Scene            scene_;
    UndoStack        undo_;
    SelectionManager selection_;
    TransformGizmo   gizmo_;

    // UI
    EditorContext    ctx_;
    MenuBar          menuBar_;
    OutlinerPanel    outliner_;
    PropertiesPanel  properties_;
    ViewportPanel    viewportPanel_;
    AssetLibraryPanel assetLibrary_;
    GameplayPanel    gameplay_;
    EmitterPanel     emitterPanel_;
    VaultPanel       vaultPanel_;
    TextureBrowserPanel textureBrowser_;
    StatusBar        statusBar_;
    FileDialog       fileDialog_;

    // Monster-GUI additions: 3D debug overlays + diagnostic/utility panels.
    DebugOverlay     overlay_;
    ConsolePanel     console_;
    StatsPanel       stats_;
    BookmarkPanel    bookmarks_;
    UndoHistoryPanel history_;
    OverlayPanel     overlayPanel_;
    bool showConsole_   = false;
    bool showStats_     = false;
    bool showBookmarks_ = false;
    bool showHistory_   = false;
    bool showOverlays_  = false;
    bool showAbout_     = false;
    float uiScale_      = 1.0f;   ///< live UI scale (View > UI Scale)
    void RegisterShortcutsAndCommands();

    float            sidebarWidth_ = 380.0f;
    float            leftPanelW_  = 350.0f;   ///< user-resizable (drag inner edge)
    float            rightPanelW_ = 340.0f;

    // --- Install / track selection ---------------------------------------------
    std::optional<GameInstall> install_;        ///< currently opened install
    AppConfig                  config_;          ///< persisted last-install dir
    bool                       showTrackPicker_ = false;
    bool                       showReopenPrompt_ = false;
    std::filesystem::path      reopenDir_;        ///< candidate from last session
    // Group-drag capture (multi-select gizmo undo).
    bool wasGizmoDragging_ = false;
    std::vector<std::pair<ObjectID, glm::mat4>> groupDragBefore_;
    // Autosave / crash-restore state.
    double autosaveLast_  = 0.0;
    int    autosaveSlot_  = 0;
    bool   restoreChecked_ = false;
    bool   restoreOpen_    = false;
    std::filesystem::path restorePath_;

    void OpenTrack(const std::string& trackName); ///< load one track from install_
    void ResetForLoad();                          ///< clear GPU/scene state pre-load
    void BringUpLoadedTrack(const std::string& label); ///< globals + queue sections
    void DrawTrackPicker();
    void DrawReopenPrompt();

    // Auto-load queue
    std::deque<uint32_t> pendingSections_;
    std::deque<uint32_t> prewarmQueue_;  ///< model hashes to pre-render thumbnails

    // Render-side bookkeeping
    std::unordered_map<uint32_t, uint64_t> geomByHash_;    ///< model hash -> GPU handle
    std::unordered_map<ObjectID, glm::mat4> renderAdjust_; ///< box-fallback fit matrices
    uint64_t fallbackBoxGeom_ = 0;
    ThumbnailCache thumbnails_;                            ///< asset previews

    /// Reference counts for shared GPU geometry handles (issue #1).
    /// A handle is only deleted when its refcount drops to zero, preventing
    /// premature deletion of geometry shared across multiple sections.
    std::unordered_map<uint64_t, uint32_t> geomRefCounts_;

    /// Geometry handles that are exclusive to one section (GeometryObjects
    /// and trigger-region glow fences). These are 1:1 with their section and
    /// can be deleted directly on unload without reference counting.
    std::unordered_map<uint32_t, std::vector<uint64_t>> exclusiveGeomHandles_;

    /// Precise pick: broad-phase by AABB, then ray-triangle against the real
    /// mesh so the nearest *surface* wins (a building, not the road slab under
    /// it). Falls back to nearest-AABB for box-only entities (markers, etc.).
    ObjectID PickEntityPrecise(const glm::vec3& ro, const glm::vec3& rd);
    /// Resolve an entity's CPU mesh (SolidObject) for ray-triangle picking,
    /// mirroring GeometryHandleFor's resolution. nullptr if it has no real mesh.
    const SolidObject* ResolveModel(const SceneEntity& e) const;

    void WireCallbacks();
    void CreateFallbackBox();
    void HandleEntityAdded(SceneEntity& e);
    void HandlePicking();
    void HandleGizmo();
    void HandleKey(int key, int action, int mods);
    /// Right-click (no drag) in the viewport: select what's under the cursor
    /// and open an actions popup.
    void HandleContextMenu();
    /// Always-visible tool strip overlaid on the 3D viewport.
    void DrawViewportToolbar();
    /// Rotating autosave of the session delta (crash safety). No-op while
    /// clean, loading, or mid-drag.
    void MaybeAutosave();
    /// Startup prompt offering to restore the last autosaved session after
    /// an unclean exit.
    void DrawRestorePrompt();
    void DeleteSelection();
    void DuplicateSelection();

    void DrawSidebar();
    void DrawValidationWindow();
    void DrawLoadingOverlay();
    /// Colour legend shown in the viewport while trigger overlays are on.
    void DrawTriggerLegend();

    void ProcessSectionQueue();
    void RefreshUnresolvedInstances();

    // ── PLAY mode: "living world" preview ────────────────────────────────────
    // A non-destructive simulation overlay: while playing, foliage sways in the
    // wind, FX emitters pulse, and traffic + cop cars drive the decoded road
    // corridors (TroughBoundary). Nothing is written to the scene/files - all
    // motion is applied via the renderer's per-instance transforms and removed
    // when play stops.
    struct PlayCar {
        ObjectID                id = 0;       ///< render instance id
        std::vector<glm::vec3>  route;        ///< precomputed waypoints (world)
        float                   dist = 0.0f;  ///< distance travelled along route
        float                   routeLen = 0.0f;
        float                   speed = 12.0f;
        bool                    cop = false;
    };
    bool                  playing_ = false;
    double                playClock_ = 0.0;
    double                lastFrameTime_ = 0.0;
    std::vector<ObjectID> swayList_;          ///< foliage entities animated while playing
    std::vector<PlayCar>  playCars_;
    uint64_t              carGeom_ = 0;        ///< traffic car proxy geometry
    uint64_t              copGeom_ = 0;        ///< cop car proxy geometry

    void TogglePlay();
    void StartPlay();
    void StopPlay();
    void UpdatePlay(double dt);
    void BuildCarRoutes();                     ///< sample trough corridors -> car routes
    uint64_t CreateCarGeom(float r, float g, float b);

    uint64_t GeometryHandleFor(const SceneEntity& e, glm::mat4& adjustOut);
    void UploadSectionTextures(uint32_t sectionNumber);
    glm::mat4 RenderTransformFor(const SceneEntity& e) const;

    /// Build + upload the glow-fence visualisation mesh for a trigger region.
    uint64_t UploadTriggerRegionGeometry(const SceneEntity& e);

    /// Build + upload the wall-ribbon visualisation mesh for a road boundary
    /// (TroughBoundary segment): the open (X,Y) polyline extruded vertically.
    uint64_t UploadTroughSegmentGeometry(const SceneEntity& e);

    /// Build + upload a thin yellow edge line for a WorldMapData road-graph
    /// segment (AI/GPS network). Read-only; no editing.
    uint64_t UploadRoadNetEdgeGeometry(const SceneEntity& e);

    /// After batch load: queue the top-N most-instanced model hashes for
    /// thumbnail pre-generation so the Asset Library shows previews immediately.
    void ScheduleThumbnailPrewarm();
};

} // namespace nfsmw
