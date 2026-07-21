#pragma once
#include "ui/EditorContext.h"
#include <string>

namespace nfsmw {

/// World tree: every loaded section with its geometry / scenery entities.
/// Drawn inside the sidebar (no own window).
class OutlinerPanel {
public:
    void DrawContents(EditorContext& ctx, float height);

private:
    char entityFilter_[64] = {};
};

} // namespace nfsmw
