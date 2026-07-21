#pragma once
#include "ui/EditorContext.h"

namespace nfsmw {

/// Tool strip drawn at the top of the sidebar: gizmo mode, snapping,
/// render toggles, framing, stats.
class ViewportPanel {
public:
    void DrawContents(EditorContext& ctx);

private:
    float snapMove_   = 1.0f;
    float snapRotDeg_ = 15.0f;
};

} // namespace nfsmw
