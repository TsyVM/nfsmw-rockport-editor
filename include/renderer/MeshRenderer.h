#pragma once
#include "Common.h"
#include "formats/SolidList.h"
#include "renderer/ShaderProgram.h"
#include <map>

namespace nfsmw {

class TextureManager;

/// GPU-side representation of a single sub-mesh.
/// Non-copyable: copies would duplicate raw OpenGL handles, leading to
/// double-delete corruption when the original or copy is destroyed.
/// Move-only: the move constructor/assignment zero the source handles.
struct GPUMesh {
    uint32_t vao = 0;
    uint32_t vbo = 0;
    uint32_t ebo = 0;
    uint32_t indexCount  = 0;
    uint32_t vertexCount = 0;
    uint32_t textureHash = 0;
    /// How the game draws this mesh: 0 = opaque/cutout, 1 = shadow decal
    /// (SHD_* lightmap, darkens what is under it), 2 = additive glow.
    uint8_t  blendMode   = 0;
    bool     isShadow    = false;  ///< SHD_/SHADOW overlay (hideable in View)
    bool     uploaded    = false;

    GPUMesh() = default;
    ~GPUMesh() { Delete(); }

    // Non-copyable.
    GPUMesh(const GPUMesh&)            = delete;
    GPUMesh& operator=(const GPUMesh&) = delete;

    // Move transfers ownership and zeros the source so its destructor is a no-op.
    GPUMesh(GPUMesh&& o) noexcept
        : vao(o.vao), vbo(o.vbo), ebo(o.ebo),
          indexCount(o.indexCount), vertexCount(o.vertexCount),
          textureHash(o.textureHash), blendMode(o.blendMode),
          isShadow(o.isShadow), uploaded(o.uploaded)
    { o.vao = o.vbo = o.ebo = 0; o.uploaded = false; }

    GPUMesh& operator=(GPUMesh&& o) noexcept {
        if (this != &o) {
            Delete();
            vao = o.vao; vbo = o.vbo; ebo = o.ebo;
            indexCount = o.indexCount; vertexCount = o.vertexCount;
            textureHash = o.textureHash; blendMode = o.blendMode;
            isShadow = o.isShadow; uploaded = o.uploaded;
            o.vao = o.vbo = o.ebo = 0; o.uploaded = false;
        }
        return *this;
    }

    void Delete();
};

/// Uploaded geometry, shared by any number of instances.
struct GPUGeometry {
    uint64_t              handle = 0;
    std::vector<GPUMesh>  meshes;
    AABB                  localBounds;

    void Delete() { for (auto& m : meshes) m.Delete(); }
};

/// One drawable placement of a GPUGeometry, keyed by the editor entity id.
struct GPUInstance {
    ObjectID  editorId   = kInvalidID;
    uint64_t  geometry   = 0;
    glm::mat4 transform{ 1.0f };
    AABB      worldBounds;
    bool      visible  = true;
    bool      selected = false;
    /// Far-distance panorama/LOD mesh (PAN_*, *_LOD*): the game swaps these
    /// in for distant areas only. Drawn only when the camera is far from
    /// the area they depict; never pickable.
    bool      farLOD   = false;
};

// ─────────────────────────────────────────────────────────────────────────────
/// Manages GPU mesh upload and instanced scene rendering.
class MeshRenderer {
public:
    MeshRenderer() = default;
    ~MeshRenderer();

    /// Upload a SolidObject's meshes. Returns a geometry handle (0 on failure).
    uint64_t UploadGeometry(const SolidObject& obj);

    /// Place an instance of uploaded geometry, keyed by editor entity id.
    void AddInstance(ObjectID editorId, uint64_t geometry, const glm::mat4& transform);
    void RemoveInstance(ObjectID editorId);
    void UpdateInstanceTransform(ObjectID editorId, const glm::mat4& transform);
    void SetInstanceVisible(ObjectID editorId, bool visible);
    void SetInstanceSelected(ObjectID editorId, bool selected);
    void SetInstanceFarLOD(ObjectID editorId, bool farLOD);
    void ClearSelection();

    /// Remove everything (geometry + instances).
    void Clear();

    /// Delete a specific geometry (VAO/VBO/EBO) by handle.
    /// Called on section unload to release GPU memory that belongs only to
    /// that section. Instances referencing the handle must already be removed.
    void DeleteGeometry(uint64_t handle);

    /// Render all visible instances. Pass a TextureManager to enable textures.
    /// `lodScale` scales the screen-size culling distance (1 = default,
    /// higher = small objects stay visible further away).
    void RenderAll(const ShaderProgram& shader,
                   const glm::mat4& view, const glm::mat4& proj,
                   const TextureManager* textures = nullptr,
                   float lodScale = 1.0f) const;

    /// Render selection highlight (wireframe overlay pass).
    void RenderSelected(const ShaderProgram& shader,
                        const glm::mat4& view, const glm::mat4& proj) const;

    /// Ray-cast against instance world AABBs. Returns the nearest hit id.
    ObjectID PickAABB(const glm::vec3& rayOrigin, const glm::vec3& rayDir) const;

    /// Broad-phase pick: collect every pickable instance whose world AABB the
    /// ray hits (unsorted). The caller refines with a ray-triangle test against
    /// the CPU mesh data so a building on top of a road's huge AABB is selected
    /// correctly instead of the road.
    void PickCandidates(const glm::vec3& rayOrigin, const glm::vec3& rayDir,
                        std::vector<ObjectID>& out) const;

    /// Ray-cast for the nearest hit POINT (camera zoom-to-cursor helper).
    bool RaycastNearest(const glm::vec3& rayOrigin, const glm::vec3& rayDir,
                        glm::vec3& hitPoint) const;

    size_t InstanceCount() const { return instances_.size(); }
    size_t GeometryCount() const { return geometries_.size(); }

    /// After batch load: count unique unresolved texture hashes across all
    /// uploaded geometries and log a summary. Useful for diagnosing missing
    /// textures after cross-section streaming completes.
    void LogTextureResolution(const TextureManager& textures) const;

    const GPUInstance* FindInstance(ObjectID id) const;

    /// Hide meshes textured with the SHD_/SHADOW shadow overlays (View menu).
    void SetHideShadows(bool h) { hideShadows_ = h; }
    bool HideShadows() const { return hideShadows_; }

    /// Draw one uploaded geometry immediately with the given camera —
    /// used by the thumbnail renderer (no instance bookkeeping involved).
    void RenderGeometryImmediate(uint64_t geometry, const ShaderProgram& shader,
                                 const glm::mat4& view, const glm::mat4& proj,
                                 const TextureManager* textures = nullptr) const;

private:
    bool hideShadows_ = false;   ///< View > Hide Shadow Textures
    std::unordered_map<uint64_t, GPUGeometry> geometries_;
    std::unordered_map<ObjectID, GPUInstance> instances_;
    uint64_t nextGeomHandle_ = 1;
    mutable uint32_t lastBoundTex_ = 0;   ///< texture bind cache (per pass)

    static GPUMesh UploadMesh(const SolidMesh& mesh);
    void DrawInstance(const ShaderProgram& shader, const GPUInstance& inst,
                      const TextureManager* textures, int pass) const;

    // Issue #6: reused across RenderAll() calls so the visible-instance list
    // doesn't heap-allocate every frame. `mutable` because RenderAll() is const.
    mutable std::vector<const GPUInstance*> visibleCache_;
};

// ─── Ray-cast utilities ───────────────────────────────────────────────────────
/// Unproject a screen-space point (NDC) to a world-space ray direction.
/// Issue #4: takes the already-inverted projection/view matrices so callers
/// can supply cached inverses instead of paying for glm::inverse() here.
glm::vec3 ScreenToWorldRay(glm::vec2 mouseNDC,
                            const glm::mat4& invProj,
                            const glm::mat4& invView);

/// AABB ray intersection (slab method). Returns true and sets t.
bool RayAABB(const glm::vec3& ro, const glm::vec3& rd,
             const glm::vec3& bmin, const glm::vec3& bmax,
             float& t);

} // namespace nfsmw
