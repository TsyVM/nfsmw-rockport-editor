#pragma once
#include "ui/EditorContext.h"

namespace nfsmw {

/// Inspector for the primary-selected entity: transform editing with undo,
/// plus format details. Drawn inside the sidebar.
class PropertiesPanel {
public:
    void DrawContents(EditorContext& ctx);

private:
    glm::mat4 editBefore_{ 1.0f };
    bool      editing_ = false;

    // Cache for the "also placed by scenery" placement-triage readout. The
    // query is O(entities), so recompute only when the selection changes.
    ObjectID dupStatId_      = kInvalidID;
    size_t   dupStatCount_   = 0;
    float    dupStatNearest_ = 0.0f;

    void DrawTransform(EditorContext& ctx, SceneEntity& e);
    void DrawDetails(EditorContext& ctx, const SceneEntity& e);
    /// Editable flag inspector (hex + per-bit checkboxes). `which` selects the
    /// scenery field (0 = flagsA, 1 = flagsB); geometry uses field 0 only.
    void DrawFlagField(EditorContext& ctx, const SceneEntity& e,
                       const char* label, int which);
};

} // namespace nfsmw
