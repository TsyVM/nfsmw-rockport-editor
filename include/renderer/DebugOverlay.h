#pragma once
#include "Common.h"
#include "renderer/ShaderProgram.h"

namespace nfsmw {

class Scene;

/// Immediate-mode 3D debug drawer for the decoded world side-data: collision
/// meshes, smackable spawners, FX-emitter placements, the CARP road network,
/// section bounds and object AABBs. One dynamic line VBO + one point VBO,
/// filled per frame from the Scene and flushed with a tiny flat shader —
/// the same pattern the TransformGizmo uses, so it shares its render slot
/// (Viewport::OnRenderOverlay, depth-test off for constant on-top visibility).
class DebugOverlay {
public:
    /// What to draw. Cheap to toggle; each layer is rebuilt only when the
    /// content signature changes (see MarkDirty).
    struct Flags {
        bool terrainCollision = false; ///< 0x00034159 ground triangles (wire)
        bool smackables       = false; ///< 0x00034027 spawners (pos + facing)
        bool emitters         = false; ///< 0x0003BC00 FX placements (crosses)
        bool roadNetwork      = false; ///< 0x0003B800 CARP nodes/segments
        bool sectionBounds    = false; ///< per-section AABB + number label pos
        bool objectBounds     = false; ///< selected/all scenery instance AABBs
        bool cullBuckets      = false; ///< 0x00034105 visibility bucket boxes
    };

    void Init();      ///< create GL resources (live context required)
    void Shutdown();

    Flags& Toggles() { return flags_; }
    const Flags& Toggles() const { return flags_; }

    /// Rebuild the geometry from the scene if anything relevant changed, then
    /// draw. `selectionCount`/`selPrimary` drive the object-AABB layer.
    void Render(const Scene& scene, const glm::mat4& view, const glm::mat4& proj,
                const glm::vec3& camPos);

    /// Force a rebuild next frame (call when sections load/unload or an edit
    /// lands — the overlay caches its vertex soup between frames).
    void MarkDirty() { dirty_ = true; }

    /// Text anchors the panel layer can project to screen (section numbers).
    struct Label { glm::vec3 world; std::string text; };
    const std::vector<Label>& Labels() const { return labels_; }

private:
    struct LineVert { glm::vec3 pos; glm::vec4 col; };

    void Build(const Scene& scene);
    void PushLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& c);
    void PushBox(const glm::vec3& lo, const glm::vec3& hi, const glm::vec4& c);
    void PushCross(const glm::vec3& p, float r, const glm::vec4& c);
    void Flush(const glm::mat4& view, const glm::mat4& proj);

    Flags flags_{};
    bool  dirty_ = true;
    size_t sigSections_ = 0;   ///< loaded-section count when last built
    Flags  builtFlags_{};      ///< flags the current buffer was built with

    std::vector<LineVert> lines_;
    std::vector<Label>    labels_;

    uint32_t vao_ = 0, vbo_ = 0;
    ShaderProgram shader_;
    bool initialised_ = false;
};

} // namespace nfsmw
