#pragma once
#include "Common.h"
#include "renderer/ShaderProgram.h"

namespace nfsmw {

/// Custom 3D manipulation gizmo (translate / rotate / scale) with world-axis
/// handles. Z-up world. Renders as coloured lines; hit-testing is ray-based.
class TransformGizmo {
public:
    enum class Mode : uint8_t { Translate, Rotate, Scale };
    enum class Axis : uint8_t { None, X, Y, Z };

    void Init();   ///< create GL resources (call once with a live context)

    Mode GetMode() const     { return mode_; }
    void SetMode(Mode m)     { mode_ = m; }

    void SetSnap(bool enabled, float moveStep = 1.0f, float rotStepDeg = 15.0f) {
        snap_ = enabled; snapMove_ = moveStep; snapRotDeg_ = rotStepDeg;
    }
    bool SnapEnabled() const { return snap_; }

    /// Attach to a target transform (call when selection changes; identity
    /// pivot hides the gizmo).
    void SetTarget(const glm::mat4& m, bool active) { target_ = m; active_ = active; }
    bool Active() const { return active_; }

    /// Per-frame interaction.
    /// Returns true while the gizmo owns the mouse (camera should not orbit).
    /// When the target moves, `outTransform` receives the new matrix and
    /// `outChanged` is set.
    bool Update(const glm::vec3& rayOrigin, const glm::vec3& rayDir,
                bool mouseDown, float camDistance,
                glm::mat4& outTransform, bool& outChanged);

    bool IsDragging() const { return dragging_; }

    /// True exactly once after a drag completes; yields before/after matrices
    /// for undo recording.
    bool ConsumeDragResult(glm::mat4& before, glm::mat4& after);

    /// Draw the gizmo (call after scene rendering; depth test disabled inside).
    void Render(const glm::mat4& view, const glm::mat4& proj, float camDistance);

private:
    Mode  mode_   = Mode::Translate;
    bool  active_ = false;
    bool  snap_   = false;
    float snapMove_   = 1.0f;
    float snapRotDeg_ = 15.0f;

    glm::mat4 target_{ 1.0f };

    // Drag state
    bool      dragging_   = false;
    bool      hasResult_  = false;
    Axis      hotAxis_    = Axis::None;
    Axis      dragAxis_   = Axis::None;
    glm::mat4 dragStart_{ 1.0f };
    glm::mat4 dragResult_{ 1.0f };
    float     dragParam0_ = 0.0f;   ///< initial axis parameter / angle
    glm::vec3 dragOrigin_{ 0.0f };  ///< gizmo position at drag start

    // GL resources
    uint32_t      vao_ = 0, vbo_ = 0;
    ShaderProgram shader_;
    bool          initialised_ = false;

    struct LineVert { glm::vec3 pos; glm::vec4 color; };
    std::vector<LineVert> lines_;

    static glm::vec3 AxisDir(Axis a);
    Axis  PickAxis(const glm::vec3& ro, const glm::vec3& rd, float scale) const;
    float AxisParam(const glm::vec3& ro, const glm::vec3& rd, Axis axis) const;
    bool  RotationAngle(const glm::vec3& ro, const glm::vec3& rd, Axis axis,
                        float& angleOut) const;
    void  PushLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& c);
    void  PushCircle(const glm::vec3& center, Axis axis, float radius,
                     const glm::vec4& c);
    void  Flush(const glm::mat4& view, const glm::mat4& proj);
};

} // namespace nfsmw
