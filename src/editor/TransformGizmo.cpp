#include "editor/TransformGizmo.h"
#include "core/Logger.h"

#include <glad/glad.h>
#include <cmath>

namespace nfsmw {

namespace {

static const char* kVert = R"GLSL(
#version 330 core
layout(location=0) in vec3 aPos;
layout(location=1) in vec4 aColor;
uniform mat4 uView;
uniform mat4 uProj;
out vec4 vColor;
void main() {
    vColor = aColor;
    gl_Position = uProj * uView * vec4(aPos, 1.0);
}
)GLSL";

static const char* kFrag = R"GLSL(
#version 330 core
in vec4 vColor;
out vec4 FragColor;
void main() { FragColor = vColor; }
)GLSL";

/// Closest parameters of two lines o1+t1*d1 / o2+t2*d2.
void ClosestLineLine(const glm::vec3& o1, const glm::vec3& d1,
                     const glm::vec3& o2, const glm::vec3& d2,
                     float& t1, float& t2) {
    const glm::vec3 r = o1 - o2;
    const float a = glm::dot(d1, d1), b = glm::dot(d1, d2), c = glm::dot(d2, d2);
    const float d = glm::dot(d1, r),  e = glm::dot(d2, r);
    const float denom = a * c - b * b;
    if (std::abs(denom) < 1e-8f) { t1 = 0; t2 = e / c; return; }
    t1 = (b * e - c * d) / denom;
    t2 = (a * e - b * d) / denom;
}

glm::vec4 AxisColor(TransformGizmo::Axis a, bool hot) {
    if (hot) return { 1.0f, 0.9f, 0.1f, 1.0f };
    switch (a) {
        case TransformGizmo::Axis::X: return { 0.95f, 0.25f, 0.25f, 1.0f };
        case TransformGizmo::Axis::Y: return { 0.30f, 0.85f, 0.30f, 1.0f };
        case TransformGizmo::Axis::Z: return { 0.30f, 0.45f, 0.95f, 1.0f };
        default:                      return { 1, 1, 1, 1 };
    }
}

} // namespace

// ─── Setup ────────────────────────────────────────────────────────────────────
void TransformGizmo::Init() {
    // Issue #25 fix: pre-reserve for worst-case rotate mode (288 verts) plus
    // a small margin to eliminate all reallocs during Render.
    lines_.reserve(300);
    if (initialised_) return;
    if (auto r = shader_.Build(kVert, kFrag); !r) {
        LOG_ERROR("Gizmo shader: {}", r.error);
        return;
    }
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(LineVert),
                          (void*)offsetof(LineVert, pos));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(LineVert),
                          (void*)offsetof(LineVert, color));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
    initialised_ = true;
}

// ─── Geometry helpers ────────────────────────────────────────────────────────
glm::vec3 TransformGizmo::AxisDir(Axis a) {
    switch (a) {
        case Axis::X: return { 1, 0, 0 };
        case Axis::Y: return { 0, 1, 0 };
        case Axis::Z: return { 0, 0, 1 };
        default:      return { 0, 0, 0 };
    }
}

TransformGizmo::Axis TransformGizmo::PickAxis(const glm::vec3& ro, const glm::vec3& rd,
                                              float scale) const {
    const glm::vec3 center = glm::vec3(target_[3]);
    const float pickRadius = scale * 0.12f;

    Axis  best = Axis::None;
    float bestDist = pickRadius;

    for (Axis a : { Axis::X, Axis::Y, Axis::Z }) {
        const glm::vec3 dir = AxisDir(a);

        if (mode_ == Mode::Rotate) {
            // Pick on the axis circle: intersect ray with the circle plane,
            // measure distance to the ring.
            const float denom = glm::dot(rd, dir);
            if (std::abs(denom) < 1e-6f) continue;
            const float t = glm::dot(center - ro, dir) / denom;
            if (t < 0) continue;
            const glm::vec3 hit = ro + rd * t;
            const float ringDist = std::abs(glm::length(hit - center) - scale);
            if (ringDist < bestDist) { bestDist = ringDist; best = a; }
        } else {
            // Pick on the axis segment [0.1, 1.1] * scale.
            float tAxis, tRay;
            ClosestLineLine(center, dir, ro, rd, tAxis, tRay);
            if (tRay < 0) continue;
            if (tAxis < scale * 0.1f || tAxis > scale * 1.15f) continue;
            const glm::vec3 pAxis = center + dir * tAxis;
            const glm::vec3 pRay  = ro + rd * tRay;
            const float d = glm::length(pAxis - pRay);
            if (d < bestDist) { bestDist = d; best = a; }
        }
    }
    return best;
}

float TransformGizmo::AxisParam(const glm::vec3& ro, const glm::vec3& rd, Axis axis) const {
    float tAxis, tRay;
    ClosestLineLine(dragOrigin_, AxisDir(axis), ro, rd, tAxis, tRay);
    return tAxis;
}

bool TransformGizmo::RotationAngle(const glm::vec3& ro, const glm::vec3& rd, Axis axis,
                                   float& angleOut) const {
    const glm::vec3 n = AxisDir(axis);
    const float denom = glm::dot(rd, n);
    if (std::abs(denom) < 1e-6f) return false;
    const float t = glm::dot(dragOrigin_ - ro, n) / denom;
    if (t < 0) return false;
    const glm::vec3 hit = ro + rd * t - dragOrigin_;

    // Build a 2D basis in the rotation plane.
    const glm::vec3 u = (axis == Axis::X) ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
    const glm::vec3 e1 = glm::normalize(glm::cross(n, u));
    const glm::vec3 e2 = glm::normalize(glm::cross(n, e1));
    angleOut = std::atan2(glm::dot(hit, e2), glm::dot(hit, e1));
    return true;
}

// ─── Interaction ──────────────────────────────────────────────────────────────
bool TransformGizmo::Update(const glm::vec3& rayOrigin, const glm::vec3& rayDir,
                            bool mouseDown, float camDistance,
                            glm::mat4& outTransform, bool& outChanged) {
    outChanged = false;
    if (!active_) { dragging_ = false; hotAxis_ = Axis::None; return false; }

    const float scale = camDistance * 0.18f;

    if (!dragging_) {
        hotAxis_ = PickAxis(rayOrigin, rayDir, scale);

        if (mouseDown && hotAxis_ != Axis::None) {
            dragging_   = true;
            dragAxis_   = hotAxis_;
            dragStart_  = target_;
            dragOrigin_ = glm::vec3(target_[3]);
            if (mode_ == Mode::Rotate) {
                float ang = 0;
                if (!RotationAngle(rayOrigin, rayDir, dragAxis_, ang)) {
                    dragging_ = false;
                    return hotAxis_ != Axis::None;
                }
                dragParam0_ = ang;
            } else {
                dragParam0_ = AxisParam(rayOrigin, rayDir, dragAxis_);
            }
        }
        return hotAxis_ != Axis::None && mouseDown;
    }

    // ── Dragging ──
    if (!mouseDown) {
        // Release: finish the drag.
        dragging_  = false;
        if (target_ != dragStart_) {
            dragResult_ = target_;
            hasResult_  = true;
        }
        return false;
    }

    glm::mat4 next = dragStart_;
    const glm::vec3 dir = AxisDir(dragAxis_);

    switch (mode_) {
        case Mode::Translate: {
            float t = AxisParam(rayOrigin, rayDir, dragAxis_);
            float delta = t - dragParam0_;
            if (snap_ && snapMove_ > 0)
                delta = std::round(delta / snapMove_) * snapMove_;
            next[3] = glm::vec4(glm::vec3(dragStart_[3]) + dir * delta, 1.0f);
            break;
        }
        case Mode::Rotate: {
            float ang = 0;
            if (!RotationAngle(rayOrigin, rayDir, dragAxis_, ang)) break;
            float delta = ang - dragParam0_;
            if (snap_ && snapRotDeg_ > 0) {
                const float step = glm::radians(snapRotDeg_);
                delta = std::round(delta / step) * step;
            }
            const glm::mat4 R = glm::rotate(glm::mat4(1.0f), delta, dir);
            // Rotate around the pivot, keep translation.
            glm::mat4 rs = R * glm::mat4(glm::mat3(dragStart_));
            next = rs;
            next[3] = dragStart_[3];
            break;
        }
        case Mode::Scale: {
            float t = AxisParam(rayOrigin, rayDir, dragAxis_);
            if (std::abs(dragParam0_) < 1e-5f) break;
            float factor = t / dragParam0_;
            factor = glm::clamp(factor, 0.01f, 100.0f);
            if (snap_) factor = std::round(factor * 10.0f) / 10.0f;
            // Uniform scale around the pivot.
            glm::mat4 s = dragStart_;
            for (int c = 0; c < 3; ++c) s[c] *= factor;
            next = s;
            next[3] = dragStart_[3];
            break;
        }
    }

    if (next != target_) {
        target_      = next;
        outTransform = next;
        outChanged   = true;
    }
    return true;
}

bool TransformGizmo::ConsumeDragResult(glm::mat4& before, glm::mat4& after) {
    if (!hasResult_) return false;
    before = dragStart_;
    after  = dragResult_;
    hasResult_ = false;
    return true;
}

// ─── Rendering ────────────────────────────────────────────────────────────────
void TransformGizmo::PushLine(const glm::vec3& a, const glm::vec3& b, const glm::vec4& c) {
    lines_.push_back({ a, c });
    lines_.push_back({ b, c });
}

void TransformGizmo::PushCircle(const glm::vec3& center, Axis axis, float radius,
                                const glm::vec4& c) {
    const glm::vec3 n = AxisDir(axis);
    // Issue #26 note: u is a non-parallel reference vector used to build the
    // rotation-plane basis via cross products. The resulting handedness varies
    // between axes; see RotationAngle for details.
    const glm::vec3 u = (axis == Axis::X) ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
    const glm::vec3 e1 = glm::normalize(glm::cross(n, u));
    const glm::vec3 e2 = glm::normalize(glm::cross(n, e1));
    constexpr int kSegs = 48;
    glm::vec3 prev = center + e1 * radius;
    for (int i = 1; i <= kSegs; ++i) {
        const float a = (float)i / kSegs * glm::two_pi<float>();
        const glm::vec3 p = center + (e1 * std::cos(a) + e2 * std::sin(a)) * radius;
        PushLine(prev, p, c);
        prev = p;
    }
}

void TransformGizmo::Render(const glm::mat4& view, const glm::mat4& proj, float camDistance) {
    if (!active_ || !initialised_) return;

    const glm::vec3 center = glm::vec3(target_[3]);
    const float scale = camDistance * 0.18f;
    lines_.clear();

    const Axis hot = dragging_ ? dragAxis_ : hotAxis_;

    if (mode_ == Mode::Rotate) {
        for (Axis a : { Axis::X, Axis::Y, Axis::Z })
            PushCircle(center, a, scale, AxisColor(a, a == hot));
    } else {
        for (Axis a : { Axis::X, Axis::Y, Axis::Z }) {
            const glm::vec3 dir = AxisDir(a);
            const glm::vec4 col = AxisColor(a, a == hot);
            PushLine(center, center + dir * scale, col);
            // Arrow head / box tip
            const glm::vec3 tip = center + dir * scale;
            const glm::vec3 u = (a == Axis::X) ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
            const glm::vec3 e1 = glm::normalize(glm::cross(dir, u)) * scale * 0.05f;
            const glm::vec3 e2 = glm::normalize(glm::cross(dir, e1)) * scale * 0.05f;
            const glm::vec3 back = tip - dir * scale * 0.12f;
            if (mode_ == Mode::Translate) {
                PushLine(tip, back + e1, col);
                PushLine(tip, back - e1, col);
                PushLine(tip, back + e2, col);
                PushLine(tip, back - e2, col);
            } else { // Scale: box tip
                PushLine(tip + e1 + e2, tip + e1 - e2, col);
                PushLine(tip + e1 - e2, tip - e1 - e2, col);
                PushLine(tip - e1 - e2, tip - e1 + e2, col);
                PushLine(tip - e1 + e2, tip + e1 + e2, col);
            }
        }
    }

    Flush(view, proj);
}

void TransformGizmo::Flush(const glm::mat4& view, const glm::mat4& proj) {
    if (lines_.empty()) return;
    shader_.Bind();
    shader_.SetMat4("uView", view);
    shader_.SetMat4("uProj", proj);

    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 (GLsizeiptr)(lines_.size() * sizeof(LineVert)),
                 lines_.data(), GL_DYNAMIC_DRAW);

    glDisable(GL_DEPTH_TEST);
    glLineWidth(2.0f);
    glDrawArrays(GL_LINES, 0, (GLsizei)lines_.size());
    glLineWidth(1.0f);
    glEnable(GL_DEPTH_TEST);
    glBindVertexArray(0);
}

} // namespace nfsmw
