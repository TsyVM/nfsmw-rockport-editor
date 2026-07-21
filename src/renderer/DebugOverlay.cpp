#include "renderer/DebugOverlay.h"
#include "editor/Scene.h"
#include "core/Logger.h"

#include <glad/glad.h>

namespace nfsmw {

namespace {

const char* kVert = R"GLSL(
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

const char* kFrag = R"GLSL(
#version 330 core
in vec4 vColor;
out vec4 FragColor;
void main() { FragColor = vColor; }
)GLSL";

// Layer colours (RGBA, premultiplied-friendly alpha).
constexpr glm::vec4 kColTerrain  { 0.30f, 0.85f, 0.45f, 0.55f };
constexpr glm::vec4 kColSmack    { 1.00f, 0.55f, 0.15f, 0.90f };
constexpr glm::vec4 kColSmackDir { 1.00f, 0.85f, 0.35f, 0.90f };
constexpr glm::vec4 kColEmitter  { 0.45f, 0.65f, 1.00f, 0.90f };
constexpr glm::vec4 kColRoadNode { 0.95f, 0.30f, 0.85f, 0.85f };
constexpr glm::vec4 kColRoadSeg  { 0.65f, 0.35f, 0.95f, 0.70f };
constexpr glm::vec4 kColSection  { 0.55f, 0.75f, 0.95f, 0.40f };
constexpr glm::vec4 kColObjAABB  { 1.00f, 0.90f, 0.25f, 0.80f };
constexpr glm::vec4 kColCullBox  { 0.20f, 0.90f, 0.90f, 0.45f };

} // namespace

void DebugOverlay::Init() {
    lines_.reserve(4096);
    if (initialised_) return;
    if (auto r = shader_.Build(kVert, kFrag); !r) {
        LOG_ERROR("DebugOverlay shader: {}", r.error);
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
                          (void*)offsetof(LineVert, col));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
    initialised_ = true;
}

void DebugOverlay::Shutdown() {
    if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    initialised_ = false;
}

void DebugOverlay::PushLine(const glm::vec3& a, const glm::vec3& b,
                            const glm::vec4& c) {
    lines_.push_back({ a, c });
    lines_.push_back({ b, c });
}

void DebugOverlay::PushBox(const glm::vec3& lo, const glm::vec3& hi,
                           const glm::vec4& c) {
    const glm::vec3 v[8] = {
        { lo.x, lo.y, lo.z }, { hi.x, lo.y, lo.z },
        { hi.x, hi.y, lo.z }, { lo.x, hi.y, lo.z },
        { lo.x, lo.y, hi.z }, { hi.x, lo.y, hi.z },
        { hi.x, hi.y, hi.z }, { lo.x, hi.y, hi.z },
    };
    static const int e[12][2] = {
        {0,1},{1,2},{2,3},{3,0}, {4,5},{5,6},{6,7},{7,4},
        {0,4},{1,5},{2,6},{3,7}
    };
    for (auto& pr : e) PushLine(v[pr[0]], v[pr[1]], c);
}

void DebugOverlay::PushCross(const glm::vec3& p, float r, const glm::vec4& c) {
    PushLine(p - glm::vec3(r, 0, 0), p + glm::vec3(r, 0, 0), c);
    PushLine(p - glm::vec3(0, r, 0), p + glm::vec3(0, r, 0), c);
    PushLine(p - glm::vec3(0, 0, r), p + glm::vec3(0, 0, r), c);
}

void DebugOverlay::Build(const Scene& scene) {
    lines_.clear();
    labels_.clear();
    const auto& db = scene.Database();

    for (const auto& [num, sec] : db.LoadedSections()) {
        AABB secBox;

        // ── Terrain collision mesh (0x00034159) ──────────────────────────────
        if (flags_.terrainCollision) {
            for (const auto& mesh : sec.terrainCollision) {
                for (const auto& t : mesh.tris) {
                    if (t.deleted) continue;
                    const glm::vec3 a = t.WorldVert(0);
                    const glm::vec3 b = t.WorldVert(1);
                    const glm::vec3 c = t.WorldVert(2);
                    PushLine(a, b, kColTerrain);
                    PushLine(b, c, kColTerrain);
                    PushLine(c, a, kColTerrain);
                }
            }
        }

        // ── Smackable spawners (0x00034027): dot + facing tick ────────────────
        if (flags_.smackables) {
            for (const auto& sp : sec.smackables) {
                for (const auto& r : sp.records) {
                    if (r.deleted) continue;
                    const glm::vec3 p = r.WorldPos();
                    PushCross(p, 0.6f, kColSmack);
                    // Facing: rotate the stored dir into world like the pos.
                    const glm::vec3 d = SmackableStoredToWorld(r.StoredDir());
                    PushLine(p, p + d * 2.0f, kColSmackDir);
                }
            }
        }

        // ── FX-emitter placements (0x0003BC00) ────────────────────────────────
        if (flags_.emitters) {
            for (const auto& ep : sec.emitterPlacements)
                for (const auto& r : ep.records) {
                    if (r.deleted) continue;
                    PushCross(r.Position(), 1.2f, kColEmitter);
                }
        }

        // ── Cull-tree visibility buckets (0x00034105) ────────────────────────
        if (flags_.cullBuckets) {
            for (const auto& sc : sec.sceneries)
                for (const auto& pc : sc.preserved) {
                    if (pc.id != ChunkID::SceneryTreeNodes) continue;
                    const size_t n = pc.data.size() / kCullNodeSize;
                    for (size_t i = 0; i < n; ++i) {
                        const uint8_t* r = pc.data.data() + i * kCullNodeSize;
                        glm::vec3 lo, hi;
                        std::memcpy(&lo, r, 12);
                        std::memcpy(&hi, r + 12, 12);
                        PushBox(lo, hi, kColCullBox);
                    }
                }
        }

        // ── Section bounds (union of instance AABBs) ─────────────────────────
        if (flags_.sectionBounds || flags_.objectBounds) {
            for (const auto& sc : sec.sceneries)
                for (const auto& inst : sc.instances) {
                    if (inst.deleted || !inst.bounds.Valid()) continue;
                    secBox.Expand(inst.bounds);
                    if (flags_.objectBounds)
                        PushBox(inst.bounds.min, inst.bounds.max, kColObjAABB);
                }
        }
        if (flags_.sectionBounds && secBox.Valid()) {
            PushBox(secBox.min, secBox.max, kColSection);
            labels_.push_back({ glm::vec3(secBox.Center().x, secBox.Center().y,
                                          secBox.max.z + 5.0f),
                                std::to_string(num) });
        }
    }

    // ── CARP road network (0x0003B800, master file) ──────────────────────────
    if (flags_.roadNetwork) {
        const auto& net = db.RoadNetwork();
        for (const auto& s : net.segments) {
            if (s.nodeA >= net.nodes.size() || s.nodeB >= net.nodes.size())
                continue;
            const auto& a = net.nodes[s.nodeA];
            const auto& b = net.nodes[s.nodeB];
            PushLine({ a.x, a.y, a.z }, { b.x, b.y, b.z }, kColRoadSeg);
        }
        for (const auto& n : net.nodes)
            PushCross({ n.x, n.y, n.z }, 1.5f, kColRoadNode);
    }
}

void DebugOverlay::Render(const Scene& scene, const glm::mat4& view,
                          const glm::mat4& proj, const glm::vec3&) {
    if (!initialised_) return;
    const bool anyOn = flags_.terrainCollision || flags_.smackables ||
                       flags_.emitters || flags_.roadNetwork ||
                       flags_.sectionBounds || flags_.objectBounds ||
                       flags_.cullBuckets;
    if (!anyOn) { lines_.clear(); labels_.clear(); return; }

    const size_t nsec = scene.Database().LoadedSections().size();
    const bool flagsChanged =
        std::memcmp(&flags_, &builtFlags_, sizeof(Flags)) != 0;
    if (dirty_ || flagsChanged || nsec != sigSections_) {
        Build(scene);
        sigSections_ = nsec;
        builtFlags_  = flags_;
        dirty_ = false;
    }
    Flush(view, proj);
}

void DebugOverlay::Flush(const glm::mat4& view, const glm::mat4& proj) {
    if (lines_.empty()) return;
    shader_.Bind();
    shader_.SetMat4("uView", view);
    shader_.SetMat4("uProj", proj);

    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER,
                 (GLsizeiptr)(lines_.size() * sizeof(LineVert)),
                 lines_.data(), GL_DYNAMIC_DRAW);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    // Depth test ON but no write: overlays occlude correctly against the world
    // yet never fight the gizmo, which draws after with depth off.
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDrawArrays(GL_LINES, 0, (GLsizei)lines_.size());
    glDepthMask(GL_TRUE);
    glBindVertexArray(0);
}

} // namespace nfsmw
