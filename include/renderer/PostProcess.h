#pragma once
#include "Common.h"

namespace nfsmw {

class ShaderProgram;

/// Off-screen HDR-ish scene target plus a bloom + vignette composite pass —
/// the editor's stand-in for MW's `visualtreatment.fx` look.
///
/// The scene is drawn into a multisampled colour+depth FBO, resolved to a
/// texture, a thresholded bloom is blurred at half resolution, and the two are
/// composited to the default framebuffer with exposure + vignette. Everything is
/// guarded: if any framebuffer is incomplete the class reports `!Ready()` and the
/// viewport renders directly instead (identical to the pre-post behaviour), so a
/// GL limitation can never produce a black screen.
class PostProcess {
public:
    PostProcess() = default;
    ~PostProcess();

    PostProcess(const PostProcess&)            = delete;
    PostProcess& operator=(const PostProcess&) = delete;

    /// Bind the shared programs (owned by the ShaderLibrary) and create the
    /// fullscreen VAO. Does not allocate FBOs yet (that happens on first Resize).
    Result<void> Init(const ShaderProgram* prefilter,
                      const ShaderProgram* blur,
                      const ShaderProgram* composite);

    /// (Re)allocate the render targets for a framebuffer size. Cheap to call
    /// every frame — it only rebuilds when the size actually changes.
    void Resize(int width, int height);

    bool Ready() const { return ok_; }

    /// Bind the multisampled scene FBO and set the viewport. The caller then
    /// clears and draws the scene as usual.
    void BeginScene();

    /// Resolve + bloom + composite to the default framebuffer. Leaves FBO 0
    /// bound with a cleared depth buffer and depth testing enabled, ready for
    /// overlays (gizmo) and the UI.
    void Composite();

    /// Free all GL objects (call while the context is still current).
    void ReleaseGL();

    // ── Tunables ──────────────────────────────────────────────────────────────
    float bloomThreshold  = 0.72f;
    float bloomStrength    = 0.55f;
    float vignette         = 0.30f;
    float exposure         = 1.02f;
    int   bloomIterations  = 5;

private:
    const ShaderProgram* prefilter_ = nullptr;
    const ShaderProgram* blur_      = nullptr;
    const ShaderProgram* composite_ = nullptr;

    int  w_ = 0, h_ = 0;      // full-res scene target
    int  bw_ = 0, bh_ = 0;    // half-res bloom targets
    int  samples_ = 4;
    bool ok_      = false;

    uint32_t vao_ = 0;                       // attribute-less fullscreen triangle

    uint32_t sceneFbo_ = 0;                  // multisample scene target
    uint32_t sceneColorRb_ = 0;
    uint32_t sceneDepthRb_ = 0;

    uint32_t resolveFbo_ = 0;                // single-sample resolve
    uint32_t resolveTex_ = 0;

    uint32_t bloomFbo_[2] = { 0, 0 };        // half-res ping-pong
    uint32_t bloomTex_[2] = { 0, 0 };

    bool Build();
    void Destroy();
};

} // namespace nfsmw
