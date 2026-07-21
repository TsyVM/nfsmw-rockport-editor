#include "renderer/MeshRenderer.h"
#include "renderer/TextureManager.h"
#include "core/Logger.h"
#include "core/StringHash.h"

#include <glad/glad.h>
#include <glm/gtc/type_ptr.hpp>
#include <limits>
#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace nfsmw {

// Texture-binding diagnostic counters (write-only instrumentation used while
// tracing unresolved texture hashes during a render pass; mirrors the CLI
// `renderdiag` accounting). File-local; reset/inspect via a debugger.
namespace {
uint32_t g_dbgTexHit       = 0;   // meshes bound to a resolved GL texture
uint32_t g_dbgTexMiss      = 0;   // meshes whose textureHash had no GL handle
uint32_t g_dbgNoHash       = 0;   // meshes carrying no textureHash at all
int      g_dbgMissN        = 0;   // count of sampled miss hashes (capped at 8)
uint32_t g_dbgMissSample[8] = {}; // first few unresolved texture hashes
} // namespace

// ─── GPUMesh ──────────────────────────────────────────────────────────────────
void GPUMesh::Delete() {
    if (ebo) { glDeleteBuffers(1, &ebo); ebo = 0; }
    if (vbo) { glDeleteBuffers(1, &vbo); vbo = 0; }
    if (vao) { glDeleteVertexArrays(1, &vao); vao = 0; }
    uploaded = false;
}

// ─── MeshRenderer ─────────────────────────────────────────────────────────────
MeshRenderer::~MeshRenderer() {
    Clear();
}

// static
GPUMesh MeshRenderer::UploadMesh(const SolidMesh& mesh) {
    GPUMesh gm;
    gm.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
    gm.indexCount  = static_cast<uint32_t>(mesh.indices.size());
    gm.textureHash = mesh.textureHash;
    // Classify how the game draws this mesh:
    //  - SHD_* and road/terrain SURFACE textures (TRN/TRNS/TER/RD/RO/...) are
    //    opaque lit surfaces (blendMode 1). Their alpha channel holds baked
    //    occlusion, NOT transparency, so they MUST skip the cutout alpha-test -
    //    otherwise their low alpha (often <0.5) discards the whole surface and
    //    the sky shows through (the "grey roads/terrain" bug).
    //  - glow/neon/chevron textures are additive: black pixels add nothing.
    //  - everything else (blendMode 0) keeps the cutout alpha-test for foliage.
    auto upper = [](std::string s) {
        for (auto& ch : s) ch = (char)std::toupper((unsigned char)ch);
        return s;
    };
    std::string texName;
    if (const auto* name = HashResolver::Instance().TryResolve(mesh.textureHash))
        texName = upper(*name);
    const std::string matName = upper(mesh.materialName);
    auto anyContains = [&](const char* s) {
        return texName.find(s) != std::string::npos ||
               matName.find(s) != std::string::npos;
    };
    auto startsWith = [&](const char* p) { return texName.rfind(p, 0) == 0; };
    // Road/terrain/ground surface texture-name conventions (NFSMW retail).
    const bool opaqueSurface =
        startsWith("SHD_") || startsWith("TRN")  || startsWith("TRNS") ||
        startsWith("TER")  || startsWith("RD_")  || startsWith("RDP")  ||
        startsWith("RO_")  || startsWith("ROAD") || startsWith("GND")  ||
        startsWith("GROUND");
    // Water surfaces (ponds, rivers, waterbreaks, animated water). Checked
    // BEFORE opaqueSurface: the "TRN" rule above would otherwise catch
    // TRNS_POND / TRNS_WATERBREAK and render water as a depth-writing opaque
    // plane — the dark "shadow blob" that hides the road/terrain beneath it.
    // Water is drawn translucent in the transparent pass instead (mode 3), so
    // the bed shows through and it reads as water. "_RIVER" (not "RIVER")
    // avoids matching car textures like DRIVER_COP.
    const bool isWater =
        anyContains("WATER") || anyContains("POND")  || anyContains("LAKE") ||
        anyContains("CANAL") || anyContains("_RIVER") || startsWith("RIVER");
    // Shadow overlays: the SHD_ / SHADOW baked lightmaps the game multiplies
    // onto the ground (they render as dark blobs in the editor's opaque view).
    // "Hide Shadow Textures" hides ALL of them — checked in BOTH the resolved
    // texture name and the material name, and with no exclusions, so SHD_*ROAD*
    // overlays are covered too (the earlier ROAD exclusion left many visible).
    gm.isShadow = anyContains("SHD_") || anyContains("SHADOW");
    // Glass / windows / reflective panes. GLASSREFLECT alone is 3135 meshes
    // (134k tris) - the curtain walls on nearly every commercial building -
    // plus hundreds of *WINDOW*/*GLASS*/GLSY_ materials. Their texture alpha is
    // transparency/reflection data, NOT a cutout coverage mask, so the default
    // mode-0 alpha-test (discard a<0.5) threw the entire curtain wall away and
    // buildings rendered as see-through shells - only the opaque brick/concrete/
    // storefront survived (the "building does not fully load" report). Draw them
    // as opaque surfaces (mode 1, alpha forced to 1): faithful to the game, where
    // these panes read as near-opaque reflective glass, and there is no modelled
    // interior behind them to see into.
    const bool isGlass =
        anyContains("GLASS") || anyContains("WINDOW") || anyContains("GLSY");
    if (mesh.blendOverride >= 0)
        gm.blendMode = (uint8_t)mesh.blendOverride;
    else if (isWater)
        gm.blendMode = 3;   // translucent water (transparent pass, depth-off)
    else if (opaqueSurface || isGlass)
        gm.blendMode = 1;
    else if (anyContains("GLOW") || anyContains("NEON") ||
             anyContains("FLARE") || anyContains("CHEVRON") ||
             anyContains("ARROWSIGN"))
        gm.blendMode = 2;

    if (gm.vertexCount == 0 || gm.indexCount == 0) return gm;

    glGenVertexArrays(1, &gm.vao);
    glGenBuffers(1, &gm.vbo);
    glGenBuffers(1, &gm.ebo);

    glBindVertexArray(gm.vao);

    // Vertex buffer: pos(3f) normal(3f) uv(2f) color(4ub) = 36 bytes
    glBindBuffer(GL_ARRAY_BUFFER, gm.vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 (GLsizeiptr)(mesh.vertices.size() * sizeof(SolidMeshVertex)),
                 mesh.vertices.data(), GL_STATIC_DRAW);

    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(SolidMeshVertex),
                          (void*)offsetof(SolidMeshVertex, pos));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(SolidMeshVertex),
                          (void*)offsetof(SolidMeshVertex, normal));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(SolidMeshVertex),
                          (void*)offsetof(SolidMeshVertex, uv));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(SolidMeshVertex),
                          (void*)offsetof(SolidMeshVertex, color));
    glEnableVertexAttribArray(3);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gm.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 (GLsizeiptr)(mesh.indices.size() * sizeof(uint16_t)),
                 mesh.indices.data(), GL_STATIC_DRAW);

    glBindVertexArray(0);
    // Issue #13 fix: check for GL errors after upload. On GL_OUT_OF_MEMORY the
    // buffers were allocated but data may be corrupt; free them now so handles
    // are not orphaned when callers discard the mesh on uploaded==false.
    if (glGetError() != GL_NO_ERROR) {
        gm.Delete();
        return gm;
    }
    gm.uploaded = true;
    return gm;
}

uint64_t MeshRenderer::UploadGeometry(const SolidObject& obj) {
    GPUGeometry geom;
    geom.handle      = nextGeomHandle_++;
    geom.localBounds = obj.bbox;

    for (const auto& mesh : obj.meshes) {
        if (mesh.indexOutOfRange) continue; // skip meshes that would render garbage
        GPUMesh gm = UploadMesh(mesh);
        if (gm.uploaded) {
            geom.meshes.push_back(std::move(gm));
            if (!obj.bbox.Valid())
                geom.localBounds.Expand(mesh.ComputeAABB());
        }
    }

    if (geom.meshes.empty()) return 0;

    uint64_t handle = geom.handle;
    geometries_.emplace(handle, std::move(geom));
    return handle;
}

void MeshRenderer::AddInstance(ObjectID editorId, uint64_t geometry,
                               const glm::mat4& transform) {
    auto geomIt = geometries_.find(geometry);
    if (geomIt == geometries_.end() || editorId == kInvalidID) return;

    GPUInstance inst;
    inst.editorId    = editorId;
    inst.geometry    = geometry;
    inst.transform   = transform;
    inst.worldBounds = TransformAABB(geomIt->second.localBounds, transform);
    instances_[editorId] = inst;
}

void MeshRenderer::RemoveInstance(ObjectID editorId) {
    instances_.erase(editorId);
}

void MeshRenderer::UpdateInstanceTransform(ObjectID editorId, const glm::mat4& transform) {
    auto it = instances_.find(editorId);
    if (it == instances_.end()) return;
    it->second.transform = transform;
    auto geomIt = geometries_.find(it->second.geometry);
    if (geomIt != geometries_.end())
        it->second.worldBounds = TransformAABB(geomIt->second.localBounds, transform);
}

void MeshRenderer::SetInstanceVisible(ObjectID editorId, bool visible) {
    auto it = instances_.find(editorId);
    if (it != instances_.end()) it->second.visible = visible;
}

void MeshRenderer::SetInstanceSelected(ObjectID editorId, bool selected) {
    auto it = instances_.find(editorId);
    if (it != instances_.end()) it->second.selected = selected;
}

void MeshRenderer::SetInstanceFarLOD(ObjectID editorId, bool farLOD) {
    auto it = instances_.find(editorId);
    if (it != instances_.end()) it->second.farLOD = farLOD;
}

void MeshRenderer::ClearSelection() {
    for (auto& [id, inst] : instances_) inst.selected = false;
}

void MeshRenderer::Clear() {
    for (auto& [h, g] : geometries_) g.Delete();
    geometries_.clear();
    instances_.clear();
}

void MeshRenderer::DeleteGeometry(uint64_t handle) {
    auto it = geometries_.find(handle);
    if (it != geometries_.end()) {
        it->second.Delete();
        geometries_.erase(it);
    }
}

void MeshRenderer::DrawInstance(const ShaderProgram& shader, const GPUInstance& inst,
                                const TextureManager* textures, int pass) const {
    auto geomIt = geometries_.find(inst.geometry);
    if (geomIt == geometries_.end()) return;

    bool modelSet = false;
    for (const auto& m : geomIt->second.meshes) {
        if (!m.uploaded) continue;
        if (hideShadows_ && m.isShadow) continue;   // View > Hide Shadow Textures
        // Pass 0 draws opaque meshes (incl. SHD_ baked road/terrain surfaces,
        // blendMode 1); pass 1 draws the transparent layer — additive glows
        // (mode 2) and translucent water (mode 3) — with depth writes off.
        const bool decalPass = (m.blendMode == 2 || m.blendMode == 3);
        if ((pass == 0) == decalPass) continue;

        if (!modelSet) {
            shader.SetMat4("uModel", inst.transform);
            // Issue #17: compute the normal matrix once per instance on the
            // CPU instead of per-vertex in the shader.
            shader.SetMat3("uNormalMat",
                           glm::mat3(glm::transpose(glm::inverse(inst.transform))));
            shader.SetBool("uSelected", inst.selected);
            modelSet = true;
        }

        bool hasTex    = false;
        bool texOpaque = false;
        if (textures && m.textureHash) {
            uint32_t handle = textures->FindGL(m.textureHash, &texOpaque);
            if (handle) {
                if (handle != lastBoundTex_) {
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, handle);
                    lastBoundTex_ = handle;
                }
                hasTex = true;
                ++g_dbgTexHit;
            } else {
                ++g_dbgTexMiss;
                if (g_dbgMissN < 8) g_dbgMissSample[g_dbgMissN++] = m.textureHash;
            }
        } else if (!m.textureHash) {
            ++g_dbgNoHash;
        }
        shader.SetBool("uHasTex", hasTex);
        // Additive meshes stay additive even without a texture (trigger
        // fences and other editor-generated glow geometry use vertex colour).
        //
        // Data-driven cutout override: the name-based blendMode classification
        // can miss road/terrain surfaces whose texture name never resolved
        // (hash gaps), leaving them in mode 0 where the alpha-test discards
        // them (their alpha channel is baked occlusion, not coverage — the
        // "invisible roads" bug). If the bound texture's pixel data provably
        // has no transparency, there is nothing to cut out: promote to the
        // opaque path regardless of what the name heuristic guessed.
        int blend = m.blendMode;
        if (hasTex && blend == 0 && texOpaque) blend = 1;
        // Additive glows (2) and water (3) keep their mode even when their
        // texture is absent — untextured water still needs its translucent
        // look (the animated-water TPKAnimBlock is not decoded, so those
        // surfaces have no bound texture).
        shader.SetInt("uBlendMode", (hasTex || m.blendMode >= 2) ? blend : 0);

        if (pass == 1) {
            if (m.blendMode == 2) glBlendFunc(GL_SRC_ALPHA, GL_ONE);     // additive glow
            else                  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); // water/decal
        }

        glBindVertexArray(m.vao);
        glDrawElements(GL_TRIANGLES, m.indexCount, GL_UNSIGNED_SHORT, nullptr);
    }
}

namespace {

/// Gribb-Hartmann frustum plane extraction from a combined view-projection
/// matrix. Planes are (a,b,c,d) with inward-pointing normals.
void ExtractFrustum(const glm::mat4& vp, glm::vec4 planes[6]) {
    const glm::mat4 m = glm::transpose(vp);
    planes[0] = m[3] + m[0];   // left
    planes[1] = m[3] - m[0];   // right
    planes[2] = m[3] + m[1];   // bottom
    planes[3] = m[3] - m[1];   // top
    planes[4] = m[3] + m[2];   // near
    planes[5] = m[3] - m[2];   // far
    for (int i = 0; i < 6; ++i) {
        float len = glm::length(glm::vec3(planes[i]));
        if (len > 1e-6f) planes[i] /= len;
    }
}

bool SphereInFrustum(const glm::vec4 planes[6], const glm::vec3& c, float r) {
    for (int i = 0; i < 6; ++i)
        if (glm::dot(glm::vec3(planes[i]), c) + planes[i].w < -r)
            return false;
    return true;
}

/// World-sized props (skydomes, global shadow shells) span kilometres; their
/// AABBs enclose everything and must never win ray queries.
bool IsWorldSized(const AABB& b) {
    return b.Valid() && glm::length(b.max - b.min) > 4000.0f;
}

} // namespace

void MeshRenderer::RenderAll(const ShaderProgram& shader,
                              const glm::mat4& view, const glm::mat4& proj,
                              const TextureManager* textures,
                              float lodScale) const {
    shader.Bind();
    shader.SetMat4("uView", view);
    shader.SetMat4("uProj", proj);
    shader.SetInt("uTex", 0);
    lastBoundTex_ = 0;

    // Culling setup: a full city is ~100k instances - draw only what matters.
    glm::vec4 planes[6];
    ExtractFrustum(proj * view, planes);
    const glm::vec3 eye = glm::vec3(glm::inverse(view)[3]);

    // FOV-aware screen coverage: proj[1][1] = cot(fovY/2), so
    // (r * proj11 / dist) is the object's radius as a fraction of the half
    // screen height, independent of zoom level. The threshold is therefore
    // a real on-screen size: 0.002 of half-height is roughly 1 px at 1080p.
    const float proj11 = proj[1][1];
    const float kMinScreenFrac = 0.0020f / std::max(lodScale, 0.05f);

    // Collect visible instances once, then draw in two passes the way the
    // game does: opaque geometry first, shadow decals + additive glows after
    // (without depth writes so they layer onto the world correctly).
    // Issue #6: reuse a persistent buffer instead of allocating a new
    // vector every frame; clear() keeps the capacity.
    std::vector<const GPUInstance*>& visible = visibleCache_;
    visible.clear();
    if (visible.capacity() < 1024) visible.reserve(1024);
    // Panorama swap distance: a far-LOD mesh is skipped while the camera is
    // close to the area it depicts (the detailed world covers it), exactly
    // like the game's streaming swap.
    constexpr float kPanoramaNear = 650.0f;

    for (const auto& [id, inst] : instances_) {
        if (!inst.visible) continue;

        if (inst.worldBounds.Valid()) {
            const glm::vec3 c = inst.worldBounds.Center();
            const float     r = glm::length(inst.worldBounds.Extents());

            if (inst.farLOD && !inst.selected) {
                // Skip while the camera is close to the depicted area, and
                // from god views above it: the game only ever shows these
                // from street level looking out.
                const glm::vec3 q = glm::clamp(eye, inst.worldBounds.min,
                                               inst.worldBounds.max);
                if (glm::length(eye - q) < kPanoramaNear) continue;
                if (eye.z > inst.worldBounds.max.z + 150.0f) continue;
            }
            // Screen-size cull (always draw selected so it can't vanish).
            if (!inst.selected) {
                const float dist = glm::length(c - eye);
                if (dist > 1.0f && (r * proj11) / dist < kMinScreenFrac) continue;
            }
            // Frustum cull.
            if (!SphereInFrustum(planes, c, r)) continue;
        }
        visible.push_back(&inst);
    }

    // Sort by geometry so instances sharing meshes draw back-to-back:
    // far fewer VAO + texture binds (the big fps cost at city scale).
    std::sort(visible.begin(), visible.end(),
              [](const GPUInstance* a, const GPUInstance* b) {
                  return a->geometry < b->geometry;
              });

    for (const GPUInstance* inst : visible)
        DrawInstance(shader, *inst, textures, /*pass=*/0);

    // Decal pass with polygon offset: shadow lightmaps sit exactly on the
    // road surface and z-fight into speckles at grazing angles without it.
    glDepthMask(GL_FALSE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, -2.0f);
    for (const GPUInstance* inst : visible)
        DrawInstance(shader, *inst, textures, /*pass=*/1);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDepthMask(GL_TRUE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glBindVertexArray(0);
}

void MeshRenderer::RenderSelected(const ShaderProgram& shader,
                                   const glm::mat4& view, const glm::mat4& proj) const {
    bool any = false;
    for (const auto& [id, inst] : instances_)
        if (inst.selected) { any = true; break; }
    if (!any) return;

    shader.Bind();
    shader.SetMat4("uView", view);
    shader.SetMat4("uProj", proj);
    shader.SetVec4("uColor", { 1.0f, 0.55f, 0.05f, 1.0f }); // orange outline

    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glLineWidth(1.5f);
    glEnable(GL_POLYGON_OFFSET_LINE);
    glPolygonOffset(-1.0f, -1.0f);

    for (const auto& [id, inst] : instances_) {
        if (!inst.selected || !inst.visible) continue;
        auto geomIt = geometries_.find(inst.geometry);
        if (geomIt == geometries_.end()) continue;
        shader.SetMat4("uModel", inst.transform);
        for (const auto& m : geomIt->second.meshes) {
            if (!m.uploaded) continue;
            glBindVertexArray(m.vao);
            glDrawElements(GL_TRIANGLES, m.indexCount, GL_UNSIGNED_SHORT, nullptr);
        }
    }

    glDisable(GL_POLYGON_OFFSET_LINE);
    glLineWidth(1.0f);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glBindVertexArray(0);
}

ObjectID MeshRenderer::PickAABB(const glm::vec3& rayOrigin, const glm::vec3& rayDir) const {
    float    bestT  = std::numeric_limits<float>::max();
    ObjectID bestId = kInvalidID;

    for (const auto& [id, inst] : instances_) {
        if (!inst.visible || !inst.worldBounds.Valid()) continue;
        if (inst.farLOD) continue;                      // panorama billboards
        if (IsWorldSized(inst.worldBounds)) continue;   // skydome etc.
        float t = 0.0f;
        if (RayAABB(rayOrigin, rayDir, inst.worldBounds.min, inst.worldBounds.max, t)) {
            if (t < bestT) { bestT = t; bestId = id; }
        }
    }
    return bestId;
}

void MeshRenderer::PickCandidates(const glm::vec3& rayOrigin, const glm::vec3& rayDir,
                                  std::vector<ObjectID>& out) const {
    out.clear();
    for (const auto& [id, inst] : instances_) {
        if (!inst.visible || !inst.worldBounds.Valid()) continue;
        if (inst.farLOD) continue;                      // panorama billboards
        if (IsWorldSized(inst.worldBounds)) continue;   // skydome etc.
        float t = 0.0f;
        if (RayAABB(rayOrigin, rayDir, inst.worldBounds.min, inst.worldBounds.max, t))
            out.push_back(id);
    }
}

bool MeshRenderer::RaycastNearest(const glm::vec3& rayOrigin, const glm::vec3& rayDir,
                                  glm::vec3& hitPoint) const {
    float bestT = std::numeric_limits<float>::max();
    bool  found = false;
    for (const auto& [id, inst] : instances_) {
        if (!inst.visible || !inst.worldBounds.Valid()) continue;
        if (inst.farLOD) continue;                      // panorama billboards
        if (IsWorldSized(inst.worldBounds)) continue;   // skydome etc.
        float t = 0.0f;
        if (RayAABB(rayOrigin, rayDir, inst.worldBounds.min, inst.worldBounds.max, t)) {
            if (t > 0.01f && t < bestT) { bestT = t; found = true; }
        }
    }
    if (found) hitPoint = rayOrigin + rayDir * bestT;
    return found;
}

void MeshRenderer::RenderGeometryImmediate(uint64_t geometry,
                                           const ShaderProgram& shader,
                                           const glm::mat4& view,
                                           const glm::mat4& proj,
                                           const TextureManager* textures) const {
    auto it = geometries_.find(geometry);
    if (it == geometries_.end()) return;

    shader.Bind();
    shader.SetMat4("uView", view);
    shader.SetMat4("uProj", proj);
    shader.SetInt("uTex", 0);
    lastBoundTex_ = 0;

    GPUInstance tmp;
    tmp.geometry  = geometry;
    tmp.transform = glm::mat4(1.0f);
    tmp.visible   = true;

    DrawInstance(shader, tmp, textures, /*pass=*/0);
    glDepthMask(GL_FALSE);
    DrawInstance(shader, tmp, textures, /*pass=*/1);
    glDepthMask(GL_TRUE);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(0);
}

const GPUInstance* MeshRenderer::FindInstance(ObjectID id) const {
    auto it = instances_.find(id);
    return it != instances_.end() ? &it->second : nullptr;
}

void MeshRenderer::LogTextureResolution(const TextureManager& textures) const {
    // Collect every unique non-zero textureHash across all uploaded geometries
    // and check which ones still lack a GPU handle. This is called once after
    // batch load so the LOG gives a clean post-load inventory.
    std::unordered_set<uint32_t> resolved, unresolved;
    for (const auto& [handle, geom] : geometries_) {
        for (const auto& m : geom.meshes) {
            if (!m.textureHash) continue;
            if (textures.FindGL(m.textureHash))
                resolved.insert(m.textureHash);
            else
                unresolved.insert(m.textureHash);
        }
    }
    // A hash in both sets is resolved (loaded later; remove from unresolved).
    for (uint32_t h : resolved) unresolved.erase(h);

    LOG_INFO("Texture resolution after batch load: {} resolved, {} unresolved "
             "unique hashes across {} geometries",
             resolved.size(), unresolved.size(), geometries_.size());
    if (!unresolved.empty()) {
        size_t n = 0;
        for (uint32_t h : unresolved) {
            LOG_DEBUG("  unresolved texture hash: 0x{:08X}", h);
            if (++n >= 32) { LOG_DEBUG("  ... ({} more)", unresolved.size() - n); break; }
        }
    }
}

// ─── Ray utilities ────────────────────────────────────────────────────────────
glm::vec3 ScreenToWorldRay(glm::vec2 mouseNDC,
                            const glm::mat4& invProj,
                            const glm::mat4& invView) {
    glm::vec4 rayClip  { mouseNDC.x, mouseNDC.y, -1.0f, 1.0f };
    glm::vec4 rayView  = invProj * rayClip;
    rayView.z = -1.0f; rayView.w = 0.0f;
    glm::vec4 rayWorld = invView * rayView;
    return glm::normalize(glm::vec3(rayWorld));
}

bool RayAABB(const glm::vec3& ro, const glm::vec3& rd,
             const glm::vec3& bmin, const glm::vec3& bmax, float& t) {
    glm::vec3 invD = 1.0f / rd;
    glm::vec3 t0   = (bmin - ro) * invD;
    glm::vec3 t1   = (bmax - ro) * invD;
    float tmin = glm::compMax(glm::min(t0, t1));
    float tmax = glm::compMin(glm::max(t0, t1));
    if (tmax < 0.0f || tmin > tmax) return false;
    t = tmin < 0.0f ? tmax : tmin;
    return true;
}

} // namespace nfsmw
