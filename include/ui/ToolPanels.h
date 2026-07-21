#pragma once
#include "Common.h"
#include "renderer/DebugOverlay.h"
#include <string>
#include <vector>

namespace nfsmw {

struct EditorContext;
class UndoStack;
struct OrbitCamera;

// ─────────────────────────────────────────────────────────────────────────────
/// Console: live view of the in-memory log ring (LogRing) with level filter,
/// substring search, autoscroll and copy/clear. This is the first-class
/// diagnostics surface the audit called for (no more hunting mapeditor.log).
class ConsolePanel {
public:
    void Draw(bool* open);
private:
    int   level_ = 1;                 ///< 0=trace..5=critical index into kLevels
    char  filter_[128] = {};
    bool  autoScroll_ = true;
    uint64_t lastSerial_ = 0;
};

// ─────────────────────────────────────────────────────────────────────────────
/// Frame + world statistics: FPS/frame-ms history, draw + triangle counts,
/// loaded sections, entity/instance/texture totals, and live collision-data
/// counts (smackables / terrain tris / emitter placements / road nodes) —
/// the decoded side-data made visible.
class StatsPanel {
public:
    void Draw(bool* open, EditorContext& ctx);
private:
    static constexpr int kHist = 120;
    float frameMs_[kHist] = {};
    int   head_ = 0;
    double lastTime_ = 0.0;
};

// ─────────────────────────────────────────────────────────────────────────────
/// Camera bookmarks: name + full OrbitCamera state, saved/restored/deleted.
/// In-memory for the session (persisting them belongs with project v2).
class BookmarkPanel {
public:
    void Draw(bool* open, EditorContext& ctx);
private:
    struct Bookmark {
        std::string name;
        glm::vec3   target{ 0.0f };
        float yaw = 0, pitch = 0, radius = 0;
    };
    std::vector<Bookmark> marks_;
    char nameBuf_[64] = {};
};

// ─────────────────────────────────────────────────────────────────────────────
/// Undo history browser: the command stack as a jump-list (click to step the
/// stack to that point). Backed entirely by the public UndoStack API.
class UndoHistoryPanel {
public:
    void Draw(bool* open, EditorContext& ctx);
};

// ─────────────────────────────────────────────────────────────────────────────
/// Overlay control panel: per-layer checkboxes for the DebugOverlay plus a
/// colour legend. Drives the 3D overlay drawn in the viewport.
class OverlayPanel {
public:
    void Draw(bool* open, DebugOverlay& overlay);
};

} // namespace nfsmw
