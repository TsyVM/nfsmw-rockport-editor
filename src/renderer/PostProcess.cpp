#include "renderer/PostProcess.h"
#include "renderer/ShaderProgram.h"
#include "core/Logger.h"

#include <glad/glad.h>
#include <algorithm>

namespace nfsmw {

PostProcess::~PostProcess() {
    Destroy();
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
}

Result<void> PostProcess::Init(const ShaderProgram* prefilter,
                               const ShaderProgram* blur,
                               const ShaderProgram* composite) {
    prefilter_ = prefilter;
    blur_      = blur;
    composite_ = composite;

    if (!prefilter_ || !blur_ || !composite_ ||
        !prefilter_->Valid() || !blur_->Valid() || !composite_->Valid())
        return Result<void>::Err("post-process shaders not available");

    // Clamp MSAA to what the driver supports (the default window FB uses 4x).
    GLint maxSamples = 1;
    glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
    samples_ = std::clamp(4, 1, std::max(1, maxSamples));

    if (!vao_)
        glGenVertexArrays(1, &vao_);   // attribute-less; the VS builds a triangle
    return Result<void>::Ok();
}

void PostProcess::ReleaseGL() {
    Destroy();
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
}

void PostProcess::Destroy() {
    if (sceneColorRb_) { glDeleteRenderbuffers(1, &sceneColorRb_); sceneColorRb_ = 0; }
    if (sceneDepthRb_) { glDeleteRenderbuffers(1, &sceneDepthRb_); sceneDepthRb_ = 0; }
    if (sceneFbo_)     { glDeleteFramebuffers(1, &sceneFbo_);      sceneFbo_ = 0; }
    if (resolveTex_)   { glDeleteTextures(1, &resolveTex_);        resolveTex_ = 0; }
    if (resolveFbo_)   { glDeleteFramebuffers(1, &resolveFbo_);    resolveFbo_ = 0; }
    for (int i = 0; i < 2; ++i) {
        if (bloomTex_[i]) { glDeleteTextures(1, &bloomTex_[i]); bloomTex_[i] = 0; }
        if (bloomFbo_[i]) { glDeleteFramebuffers(1, &bloomFbo_[i]); bloomFbo_[i] = 0; }
    }
    ok_ = false;
}

bool PostProcess::Build() {
    Destroy();
    if (w_ <= 0 || h_ <= 0 || !vao_) return false;

    bw_ = std::max(1, w_ / 2);
    bh_ = std::max(1, h_ / 2);

    const GLsizei W = static_cast<GLsizei>(w_);
    const GLsizei H = static_cast<GLsizei>(h_);

    // ── Multisample scene FBO (colour + depth renderbuffers) ──
    glGenFramebuffers(1, &sceneFbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, sceneFbo_);

    glGenRenderbuffers(1, &sceneColorRb_);
    glBindRenderbuffer(GL_RENDERBUFFER, sceneColorRb_);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples_, GL_RGBA8, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                              GL_RENDERBUFFER, sceneColorRb_);

    glGenRenderbuffers(1, &sceneDepthRb_);
    glBindRenderbuffer(GL_RENDERBUFFER, sceneDepthRb_);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples_, GL_DEPTH_COMPONENT24, W, H);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER, sceneDepthRb_);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        LOG_WARN("PostProcess: scene FBO incomplete; disabling post-process");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        Destroy();
        return false;
    }

    auto makeColorTarget = [](uint32_t& fbo, uint32_t& tex, GLsizei w, GLsizei h) -> bool {
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    };

    bool okTargets = makeColorTarget(resolveFbo_, resolveTex_, W, H);
    const GLsizei BW = static_cast<GLsizei>(bw_);
    const GLsizei BH = static_cast<GLsizei>(bh_);
    okTargets = okTargets && makeColorTarget(bloomFbo_[0], bloomTex_[0], BW, BH);
    okTargets = okTargets && makeColorTarget(bloomFbo_[1], bloomTex_[1], BW, BH);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindRenderbuffer(GL_RENDERBUFFER, 0);

    // Always drain the error queue so a failure here can't be misattributed to
    // a later pass (MeshRenderer etc. also poll glGetError()).
    const GLenum err = glGetError();
    if (!okTargets || err != GL_NO_ERROR) {
        LOG_WARN("PostProcess: resolve/bloom target incomplete (err 0x{:X}); "
                 "disabling post-process", err);
        Destroy();
        return false;
    }

    ok_ = true;
    return true;
}

void PostProcess::Resize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (ok_ && width == w_ && height == h_) return;
    w_ = width;
    h_ = height;
    Build();   // sets ok_
}

void PostProcess::BeginScene() {
    if (!ok_) return;
    glBindFramebuffer(GL_FRAMEBUFFER, sceneFbo_);
    glViewport(0, 0, w_, h_);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
}

void PostProcess::Composite() {
    if (!ok_) return;

    // 1) Resolve the multisampled scene into a sampleable texture.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, sceneFbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolveFbo_);
    glBlitFramebuffer(0, 0, w_, h_, 0, 0, w_, h_, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    // Post passes never test or write depth.
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glBindVertexArray(vao_);

    // 2) Bright-pass into the first half-res bloom buffer.
    glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[0]);
    glViewport(0, 0, bw_, bh_);
    prefilter_->Bind();
    prefilter_->SetInt("uTex", 0);
    prefilter_->SetFloat("uThreshold", bloomThreshold);
    prefilter_->SetVec2("uTexel", glm::vec2(1.0f / static_cast<float>(w_),
                                            1.0f / static_cast<float>(h_)));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, resolveTex_);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // 3) Separable Gaussian ping-pong (H then V per iteration). Result -> tex[0].
    blur_->Bind();
    blur_->SetInt("uTex", 0);
    const float tx = 1.0f / static_cast<float>(bw_);
    const float ty = 1.0f / static_cast<float>(bh_);
    const int iters = std::max(1, bloomIterations);
    for (int i = 0; i < iters; ++i) {
        // Horizontal: read tex[0] -> write fbo[1]
        glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[1]);
        blur_->SetVec2("uDir", glm::vec2(tx, 0.0f));
        glBindTexture(GL_TEXTURE_2D, bloomTex_[0]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        // Vertical: read tex[1] -> write fbo[0]
        glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[0]);
        blur_->SetVec2("uDir", glm::vec2(0.0f, ty));
        glBindTexture(GL_TEXTURE_2D, bloomTex_[1]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // 4) Composite scene + bloom to the default framebuffer.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w_, h_);
    composite_->Bind();
    composite_->SetInt("uScene", 0);
    composite_->SetInt("uBloom", 1);
    composite_->SetFloat("uBloomStrength", bloomStrength);
    composite_->SetFloat("uVignette", vignette);
    composite_->SetFloat("uExposure", exposure);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, resolveTex_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, bloomTex_[0]);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);

    // Fresh depth so overlays (gizmo) draw correctly on top of the composite.
    glDepthMask(GL_TRUE);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

} // namespace nfsmw
