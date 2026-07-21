#pragma once
#include "ui/EditorContext.h"
#include <array>
#include <vector>

namespace nfsmw {

/// Settings + browser for the gameplay data parsed from the master file:
/// trigger regions (per-type show/hide with colour legend), position
/// markers, and the pursuit-breaker event sequence scripts.
class GameplayPanel {
public:
    void DrawContents(EditorContext& ctx);

private:
    static constexpr uint32_t kMaxType = 32;

    // Overlays start hidden and event props stay hidden, so the default
    // viewport matches in-game free roam.
    bool showRegions_    = false;
    bool showMarkers_    = false;
    bool showBoundaries_ = false;
    bool showRoadNet_    = false;
    bool showEventProps_ = false;
    std::array<bool, kMaxType> showType_{};   ///< per region type
    bool initialised_ = false;

    // Issue #22: reusable scratch buffer for per-group entity lists, avoiding
    // a fresh std::vector heap allocation for every location group, every frame.
    std::vector<SceneEntity*> groupEntsCache_;

    /// Push the current toggles into entity visibility.
    void Apply(EditorContext& ctx);
};

} // namespace nfsmw
