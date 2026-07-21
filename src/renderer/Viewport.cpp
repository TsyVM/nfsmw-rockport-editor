#include "renderer/Viewport.h"
#include "renderer/TextureManager.h"
#include "core/AppConfig.h"
#include "core/Logger.h"

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <vangui.h>
#include <vangui_impl_glfw.h>
#include <vangui_impl_opengl3.h>

#ifdef _WIN32
// windows.h (pulled in by glfw3native/dwmapi) defines min/max macros that
// break std::min/std::max — disable them and keep the header lean.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <dwmapi.h>
#endif

#include <algorithm>
#include <cmath>

namespace nfsmw {

// All GLSL now lives in assets/shaders/ and is managed by ShaderLibrary
// (with embedded fallbacks). Press F5 in the viewport to hot-reload it.

// ─── Viewport ─────────────────────────────────────────────────────────────────
Viewport::~Viewport() {
    Shutdown();
}

Result<void> Viewport::Init(int width, int height, const std::string& title) {
    width_  = width;
    height_ = height;

    if (!glfwInit())
        return Result<void>::Err("GLFW init failed");

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES, 4);

    window_ = glfwCreateWindow(width, height, title.c_str(), nullptr, nullptr);
    if (!window_)
        return Result<void>::Err("GLFW window creation failed");

    glfwMakeContextCurrent(window_);
    glfwSwapInterval(1); // vsync

#ifdef _WIN32
    // Match the title bar to the editor theme (dark navy like the sidebar).
    if (HWND hwnd = glfwGetWin32Window(window_)) {
        const BOOL darkMode = TRUE;
        DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/,
                              &darkMode, sizeof(darkMode));
        const COLORREF caption = RGB(24, 38, 66);    // sidebar blue
        DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/,
                              &caption, sizeof(caption));
        const COLORREF captionText = RGB(222, 226, 234);
        DwmSetWindowAttribute(hwnd, 36 /*DWMWA_TEXT_COLOR*/,
                              &captionText, sizeof(captionText));
    }
#endif

    if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)))
        return Result<void>::Err("GLAD loader failed");

    glfwSetWindowUserPointer(window_, this);
    glfwSetFramebufferSizeCallback(window_, FramebufferSizeCallback);
    glfwSetScrollCallback(window_, ScrollCallback);
    glfwSetKeyCallback(window_, KeyCallback);

    // Dear VanGui setup
    (void)VANGUI_CHECKVERSION();
    (void)VanGui::CreateContext();
    VanGuiIO& io = VanGui::GetIO();
    io.ConfigFlags |= VanGuiConfigFlags_DockingEnable;
    // Only dock when SHIFT is held. Otherwise dragging a panel by its title bar
    // just moves it freely, without the full-screen dock-target compass + cyan
    // preview overlay popping up on every move (very distracting). Hold Shift
    // while dragging to dock intentionally.
    io.ConfigDockingWithShift = true;
    VanGui::StyleColorsDark();

    VanGuiStyle& style = VanGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.Colors[VanGuiCol_WindowBg].w = 0.98f;
    // Tone the docking preview way down so even an intentional Shift-dock shows
    // a subtle tint instead of a big opaque shape.
    style.Colors[VanGuiCol_DockingPreview] = VanVec4(0.26f, 0.59f, 0.98f, 0.22f);
    style.Colors[VanGuiCol_DockingEmptyBg] = VanVec4(0.00f, 0.00f, 0.00f, 0.00f);

    VanGui_ImplGlfw_InitForOpenGL(window_, true);
    VanGui_ImplOpenGL3_Init("#version 330");
    imguiInitialised_ = true;

    // Shader library — loads assets/shaders/ next to the exe, embedded fallback.
    const auto baseDir = AppConfig::ConfigPath().parent_path();
    if (auto r = shaders_.Init(baseDir); !r)
        return Result<void>::Err("Shaders: " + r.error);

    glGenVertexArrays(1, &skyVAO_);   // attribute-less fullscreen sky triangle
    grid_.Init();

    // Post-process is optional: if the FBOs or shaders are unavailable the
    // viewport renders directly (identical to the classic path).
    if (auto r = post_.Init(&shaders_.Get("prefilter"), &shaders_.Get("blur"),
                            &shaders_.Get("composite")); !r)
        LOG_WARN("Viewport: post-process disabled ({})", r.error);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_MULTISAMPLE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    // No face culling: retail meshes are predominantly CCW-wound (verified
    // 99.3% across sections) but a minority are CW, and editors should show
    // every surface regardless. Culling them hid all roads/terrain.
    glDisable(GL_CULL_FACE);

    LOG_INFO("Viewport: OpenGL {} initialised ({}x{})",
             reinterpret_cast<const char*>(glGetString(GL_VERSION)), width, height);
    return Result<void>::Ok();
}

bool Viewport::IsOpen() const {
    return window_ && !glfwWindowShouldClose(window_);
}

void Viewport::BeginFrame() {
    glfwPollEvents();
    HandleCameraInput();

    VanGui_ImplOpenGL3_NewFrame();
    VanGui_ImplGlfw_NewFrame();
    VanGui::NewFrame();
    // The scene clear now happens inside RenderScene() (it targets either the
    // default framebuffer or the post-process FBO depending on settings).
}

void Viewport::EndFrame() {
    RenderScene();

    if (OnRenderOverlay)
        OnRenderOverlay(camera_.View(), camera_.Proj(AspectRatio()));

    VanGui::Render();
    VanGui_ImplOpenGL3_RenderDrawData(VanGui::GetDrawData());

    glfwSwapBuffers(window_);
}

void Viewport::RenderScene() {
    const glm::mat4 view = camera_.View();
    const glm::mat4 proj = camera_.Proj(AspectRatio());

    // Daylight palette matched against in-game free roam: bright, low-contrast
    // sun (the world's lighting is baked) + atmospheric scattering haze.
    static const glm::vec3 kHorizon{ 0.63f, 0.67f, 0.72f };
    static const glm::vec3 kZenith { 0.42f, 0.55f, 0.74f };
    static const glm::vec3 kSunDir { -0.45f, -0.35f, -0.82f }; // travel dir, Z-up

    // Build/refresh the post-process targets first so Ready() reflects this
    // frame's size (it is false until the FBOs exist).
    if (settings_.postProcess)
        post_.Resize(width_, height_);
    const bool usePost = settings_.postProcess && post_.Ready();
    if (usePost) {
        post_.BeginScene();
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, width_, height_);
    }
    glClearColor(settings_.bgColor[0], settings_.bgColor[1], settings_.bgColor[2], 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // Sky gradient first (no depth write; world draws over it).
    const ShaderProgram& sky = shaders_.Get("sky");
    if (skyVAO_ && sky.Valid()) {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        sky.Bind();
        sky.SetMat4("uInvVP", camera_.ViewInv() * InvProj());
        sky.SetVec3("uCamPos", camera_.EyePos());
        sky.SetVec3("uHorizon", kHorizon);
        sky.SetVec3("uZenith",  kZenith);
        sky.SetVec3("uLightDir", kSunDir);
        sky.SetVec3("uSunColor", glm::vec3(1.00f, 0.86f, 0.62f) * 0.6f);
        glBindVertexArray(skyVAO_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
    }

    // World shading uniforms (see world.frag — MW world.fx model).
    const ShaderProgram& world = shaders_.Get("world");
    world.Bind();
    world.SetVec3("uLightDir",   kSunDir);
    // The world's lighting is BAKED into vertex colours; keep the realtime sun
    // subtle so a lit surface reads like in-game daylight, not a bright CAD view.
    world.SetVec3("uLightColor", { 0.11f, 0.10f, 0.09f });
    world.SetVec3("uAmbient",    { 0.50f, 0.50f, 0.54f });
    world.SetVec3("uCamPos",     camera_.EyePos());
    world.SetVec3("uFogColor",   kHorizon);
    // Street-level views get full in-game haze; zoomed-out god views thin it
    // out aggressively so the textured city stays readable from above.
    const float fogScale = glm::clamp(600.0f / std::max(camera_.radius, 120.0f),
                                      0.06f, 1.0f);
    const bool  fogOn    = settings_.fog;
    world.SetFloat("uFogDensity",      fogOn ? fogScale / 4200.0f : 0.0f);
    world.SetVec3 ("uScatterColor",    fogOn ? glm::vec3(0.55f, 0.42f, 0.28f)
                                             : glm::vec3(0.0f));
    world.SetFloat("uScatterStrength", fogOn ? 0.35f : 0.0f);
    world.SetFloat("uMinLight", 0.16f);  // ambient floor (anti-black)
    world.SetBool ("uDebugUntex", settings_.debugUntextured);

    const TextureManager* tm = settings_.showTextures ? textures_ : nullptr;
    renderer_.SetHideShadows(settings_.hideShadows);

    if (settings_.wireframe) {
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        renderer_.RenderAll(world, view, proj, tm, settings_.lodScale);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    } else {
        renderer_.RenderAll(world, view, proj, tm, settings_.lodScale);
    }

    // Selection highlight (wireframe overlay)
    renderer_.RenderSelected(shaders_.Get("wire"), view, proj);

    if (settings_.showGrid)
        grid_.Render(shaders_.Get("grid"), view, proj, camera_.EyePos());

    // Resolve + bloom + vignette to the default framebuffer.
    if (usePost)
        post_.Composite();
}

void Viewport::ReloadShaders() {
    shaders_.ReloadAll();
    // Re-point the post programs and rebuild targets (covers a shader that just
    // recompiled after being edited/broken).
    if (auto r = post_.Init(&shaders_.Get("prefilter"), &shaders_.Get("blur"),
                            &shaders_.Get("composite")); r)
        post_.Resize(width_, height_);
    LOG_INFO("Viewport: shaders reloaded from {}", shaders_.ShaderDir().string());
}

void Viewport::HandleCameraInput() {
    if (!window_) return;

    double mx, my;
    glfwGetCursorPos(window_, &mx, &my);
    if (!cameraInputInit_) {
        lastMouseX_ = mx;
        lastMouseY_ = my;
        lastInputTime_ = glfwGetTime();
        cameraInputInit_ = true;
    }
    double dx = mx - lastMouseX_, dy = my - lastMouseY_;
    lastMouseX_ = mx; lastMouseY_ = my;

    const bool imguiWantsMouse =
        imguiInitialised_ && VanGui::GetCurrentContext() && VanGui::GetIO().WantCaptureMouse;

    // Frame time for fly-speed scaling.
    const double now = glfwGetTime();
    const float  dt  = std::min((float)(now - lastInputTime_), 0.1f);
    lastInputTime_ = now;

    OrbitCamera::InputState input;
    input.viewportH = (float)height_;

    if (!inputBlocked_ && !imguiWantsMouse) {
        bool mmb  = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS;
        bool lmb  = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_LEFT)   == GLFW_PRESS;
        bool rmb  = glfwGetMouseButton(window_, GLFW_MOUSE_BUTTON_RIGHT)  == GLFW_PRESS;
        bool alt  = glfwGetKey(window_, GLFW_KEY_LEFT_ALT)  == GLFW_PRESS
                 || glfwGetKey(window_, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS;
        bool shift= glfwGetKey(window_, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS
                 || glfwGetKey(window_, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS;

        input.looking  = rmb;
        input.orbiting = !rmb && ((mmb && !shift) || (lmb && alt && !shift));
        input.panning  = !rmb && ((mmb && shift) || (lmb && alt && shift));
        input.deltaX   = static_cast<float>(dx);
        input.deltaY   = static_cast<float>(dy);
        input.scroll   = scrollDelta_;

        // RMB fly: WASD + QE, Shift = 4x. Speed scales with zoom level.
        if (rmb) {
            float speed = std::clamp(camera_.radius, 2.0f, 2500.0f) * 1.6f * dt;
            if (shift) speed *= 4.0f;
            glm::vec3 mv(0.0f);
            if (glfwGetKey(window_, GLFW_KEY_W) == GLFW_PRESS) mv.y += 1;
            if (glfwGetKey(window_, GLFW_KEY_S) == GLFW_PRESS) mv.y -= 1;
            if (glfwGetKey(window_, GLFW_KEY_D) == GLFW_PRESS) mv.x += 1;
            if (glfwGetKey(window_, GLFW_KEY_A) == GLFW_PRESS) mv.x -= 1;
            if (glfwGetKey(window_, GLFW_KEY_E) == GLFW_PRESS) mv.z += 1;
            if (glfwGetKey(window_, GLFW_KEY_Q) == GLFW_PRESS) mv.z -= 1;
            input.moveLocal = mv * speed;
        }

        // Zoom-to-cursor: find the world point under the mouse.
        if (scrollDelta_ != 0.0f) {
            glm::vec3 ro, rd;
            MouseRay(ro, rd);
            glm::vec3 hit;
            if (renderer_.RaycastNearest(ro, rd, hit) &&
                glm::length(hit - ro) > camera_.nearZ * 4.0f) {
                input.zoomTarget = hit;
                input.hasZoomTarget = true;
            } else if (std::abs(rd.z) > 1e-5f) {
                // Fall back to the ground plane (z = 0).
                float t = -ro.z / rd.z;
                if (t > 0.0f && t < camera_.farZ) {
                    input.zoomTarget = ro + rd * t;
                    input.hasZoomTarget = true;
                }
            }
        }
    }
    scrollDelta_ = 0.0f;
    camera_.Update(input);
}

glm::vec2 Viewport::MouseNDC() const {
    double mx, my;
    glfwGetCursorPos(window_, &mx, &my);
    return {
        (float)(mx / width_)  * 2.0f - 1.0f,
        1.0f - (float)(my / height_) * 2.0f
    };
}

glm::mat4 Viewport::InvProj() const {
    const float aspect = AspectRatio();
    // Proj()'s near/far now scale with camera distance, so the cache must
    // invalidate on zoom too — otherwise the picking ray and sky go stale.
    if (invProjAspect_ != aspect || invProjRadius_ != camera_.radius) {
        invProjCache_  = glm::inverse(camera_.Proj(aspect));
        invProjAspect_ = aspect;
        invProjRadius_ = camera_.radius;
    }
    return invProjCache_;
}

void Viewport::MouseRay(glm::vec3& origin, glm::vec3& dir) const {
    origin = camera_.EyePos();
    dir = ScreenToWorldRay(MouseNDC(), InvProj(), camera_.ViewInv());
}

void Viewport::Shutdown() {
    // Release GL resources while the context is still current.
    post_.ReleaseGL();
    shaders_.Clear();
    if (skyVAO_) { glDeleteVertexArrays(1, &skyVAO_); skyVAO_ = 0; }
    if (imguiInitialised_) {
        VanGui_ImplOpenGL3_Shutdown();
        VanGui_ImplGlfw_Shutdown();
        VanGui::DestroyContext();
        imguiInitialised_ = false;
    }
    if (window_) {
        glfwDestroyWindow(window_);
        window_ = nullptr;
        glfwTerminate();
    }
}

void Viewport::FramebufferSizeCallback(GLFWwindow* w, int width, int height) {
    auto* vp = static_cast<Viewport*>(glfwGetWindowUserPointer(w));
    if (vp) { vp->width_ = width; vp->height_ = height; }
    glViewport(0, 0, width, height);
}

// NOTE: these callbacks are installed BEFORE VanGui_ImplGlfw_InitForOpenGL
// (which chains to previously-installed callbacks), so VanGui has already
// processed the event by the time we get here — no manual forwarding.
void Viewport::ScrollCallback(GLFWwindow* w, double /*dx*/, double dy) {
    auto* vp = static_cast<Viewport*>(glfwGetWindowUserPointer(w));
    if (!vp) return;
    if (VanGui::GetCurrentContext() && VanGui::GetIO().WantCaptureMouse) return;
    vp->scrollDelta_ += static_cast<float>(dy);
}

void Viewport::KeyCallback(GLFWwindow* w, int key, int /*scancode*/, int action, int mods) {
    auto* vp = static_cast<Viewport*>(glfwGetWindowUserPointer(w));
    if (!vp) return;
    // F5 hot-reloads shaders even while the UI has keyboard focus.
    if (key == GLFW_KEY_F5 && action == GLFW_PRESS) { vp->ReloadShaders(); return; }
    if (VanGui::GetCurrentContext() && VanGui::GetIO().WantCaptureKeyboard) return;
    if (vp->OnKeyPress) vp->OnKeyPress(key, action, mods);
}

} // namespace nfsmw
