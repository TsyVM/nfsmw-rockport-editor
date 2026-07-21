#pragma once
#include "Common.h"
#include "renderer/OrbitCamera.h"
#include "renderer/MeshRenderer.h"
#include "renderer/ShaderProgram.h"
#include "renderer/ShaderLibrary.h"
#include "renderer/PostProcess.h"
#include "renderer/Grid.h"
#include <string>
#include <functional>

struct GLFWwindow;

namespace nfsmw {

class TextureManager;

struct ViewportSettings {
    bool wireframe      = false;
    bool showGrid       = true;
    bool showTextures   = true;
    bool debugUntextured = false; ///< tint meshes with no bound GL texture magenta
    bool hideShadows    = false;  ///< hide SHD_/SHADOW overlay meshes
    bool postProcess    = true;   ///< bloom + vignette + grade (the MW look)
    bool fog            = true;    ///< atmospheric scattering haze
    float lodScale      = 1.0f;   ///< detail-size multiplier (0.1 .. 20)
    float bgColor[3]    = { 0.12f, 0.12f, 0.16f };
};

// ─────────────────────────────────────────────────────────────────────────────
/// Main 3D viewport: owns the GLFW window, GL context, shaders, camera and
/// mesh renderer. The Z-up game world renders directly — no axis conversion.
class Viewport {
public:
    Viewport() = default;
    ~Viewport();

    // Non-copyable
    Viewport(const Viewport&) = delete;
    Viewport& operator=(const Viewport&) = delete;

    /// Initialise GLFW + OpenGL + Dear VanGui. Call once at startup.
    Result<void> Init(int width, int height, const std::string& title);

    /// Returns true while the window is open.
    bool IsOpen() const;

    /// Begin a new frame (poll events, camera input, VanGui new frame).
    void BeginFrame();

    /// Render the 3D scene, then VanGui, then swap buffers.
    void EndFrame();

    /// Shut down VanGui + GLFW.
    void Shutdown();

    // ── Accessors ────────────────────────────────────────────────────────────
    GLFWwindow*    Window()      const { return window_; }
    OrbitCamera&   Camera()            { return camera_; }
    MeshRenderer&  Renderer()          { return renderer_; }
    ViewportSettings& Settings()       { return settings_; }
    /// The textured scene shader (used by the thumbnail renderer too).
    const ShaderProgram& PhongShader() const { return shaders_.Get("world"); }

    void SetTextureManager(const TextureManager* tm) { textures_ = tm; }

    /// Access to the render post-process stack (bloom/vignette tuning).
    PostProcess& Post() { return post_; }

    /// Recompile every shader from assets/shaders/ (F5 hot-reload).
    void ReloadShaders();

    int Width()  const { return width_; }
    int Height() const { return height_; }
    float AspectRatio() const { return height_ > 0 ? (float)width_ / height_ : 1.f; }

    /// Current mouse position in NDC [-1,1].
    glm::vec2 MouseNDC() const;

    /// World-space picking ray from the current mouse position.
    void MouseRay(glm::vec3& origin, glm::vec3& dir) const;

    /// Block camera input this frame (e.g. while the gizmo is dragging).
    void SetInputBlocked(bool blocked) { inputBlocked_ = blocked; }

    // ── Callbacks ────────────────────────────────────────────────────────────
    std::function<void(int key, int action, int mods)> OnKeyPress;

    /// Invoked inside EndFrame() after the scene render but before VanGui —
    /// the place to draw 3D overlays such as the transform gizmo.
    std::function<void(const glm::mat4& view, const glm::mat4& proj)> OnRenderOverlay;

private:
    GLFWwindow*    window_   = nullptr;
    int            width_    = 1600;
    int            height_   = 900;

    OrbitCamera    camera_;
    MeshRenderer   renderer_;
    ViewportSettings settings_;
    const TextureManager* textures_ = nullptr;

    ShaderLibrary  shaders_;      ///< all GLSL programs (editable, hot-reloadable)
    PostProcess    post_;         ///< bloom + vignette + grade composite
    uint32_t       skyVAO_ = 0;   ///< empty VAO for the fullscreen sky triangle
    Grid           grid_;

    bool           imguiInitialised_ = false;
    bool           inputBlocked_     = false;
    float          scrollDelta_      = 0.0f;

    // Issue #18: previously function-local `static` state inside
    // HandleCameraInput(); now per-instance members so multiple Viewport
    // instances don't share/clobber mouse-delta and frame-time tracking.
    double         lastMouseX_ = 0.0;
    double         lastMouseY_ = 0.0;
    double         lastInputTime_ = 0.0;
    bool           cameraInputInit_ = false;

    // Issue #4: cache the inverse projection matrix; only recompute when the
    // aspect ratio (or camera near/far/fov) actually changes.
    mutable glm::mat4 invProjCache_{1.0f};
    mutable float     invProjAspect_ = -1.0f;
    mutable float     invProjRadius_ = -1.0f;   ///< Proj() near/far scale with zoom
    glm::mat4 InvProj() const;

    void RenderScene();
    void HandleCameraInput();
    static void FramebufferSizeCallback(GLFWwindow* w, int width, int height);
    static void ScrollCallback(GLFWwindow* w, double dx, double dy);
    static void KeyCallback(GLFWwindow* w, int key, int scancode, int action, int mods);
};

} // namespace nfsmw
