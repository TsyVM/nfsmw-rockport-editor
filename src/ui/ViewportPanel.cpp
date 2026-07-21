#include "ui/ViewportPanel.h"
#include <vangui.h>

namespace nfsmw {

void ViewportPanel::DrawContents(EditorContext& ctx) {
    // --- Gizmo mode -----------------------------------------------------------
    auto mode = ctx.gizmo->GetMode();
    auto modeButton = [&](const char* label, TransformGizmo::Mode m,
                          const char* tip, float width) {
        const bool active = (mode == m);
        if (active) {
            VanGui::PushStyleColor(VanGuiCol_Button,
                                  VanGui::GetStyleColorVec4(VanGuiCol_ButtonActive));
        }
        if (VanGui::Button(label, VanVec2(width, 0))) ctx.gizmo->SetMode(m);
        if (active) VanGui::PopStyleColor();
        if (VanGui::IsItemHovered()) VanGui::SetTooltip("%s", tip);
    };

    const float w = (VanGui::GetContentRegionAvail().x -
                     VanGui::GetStyle().ItemSpacing.x * 2) / 3.0f;
    modeButton("Move",   TransformGizmo::Mode::Translate, "Translate (W)", w);
    VanGui::SameLine();
    modeButton("Rotate", TransformGizmo::Mode::Rotate,    "Rotate (E)", w);
    VanGui::SameLine();
    modeButton("Scale",  TransformGizmo::Mode::Scale,     "Scale (R)", w);

    bool snap = ctx.gizmo->SnapEnabled();
    if (VanGui::Checkbox("Snap", &snap))
        ctx.gizmo->SetSnap(snap, snapMove_, snapRotDeg_);
    if (snap) {
        VanGui::SameLine();
        VanGui::SetNextItemWidth(58);
        if (VanGui::DragFloat("##snapm", &snapMove_, 0.1f, 0.01f, 100.0f, "%.2fm"))
            ctx.gizmo->SetSnap(true, snapMove_, snapRotDeg_);
        VanGui::SameLine();
        VanGui::SetNextItemWidth(52);
        if (VanGui::DragFloat("##snapd", &snapRotDeg_, 1.0f, 1.0f, 90.0f, "%.0f\u00b0"))
            ctx.gizmo->SetSnap(true, snapMove_, snapRotDeg_);
    }

    VanGui::Spacing();
    VanGui::SeparatorText("View");

    auto& s = ctx.viewport->Settings();
    (void)VanGui::Checkbox("Wire", &s.wireframe);
    VanGui::SameLine();
    (void)VanGui::Checkbox("Grid", &s.showGrid);
    VanGui::SameLine();
    (void)VanGui::Checkbox("Tex", &s.showTextures);

    VanGui::SetNextItemWidth(-52);
    (void)VanGui::SliderFloat("LOD", &s.lodScale, 0.1f, 20.0f, "%.1fx",
                              VanGuiSliderFlags_Logarithmic);
    if (VanGui::IsItemHovered())
        VanGui::SetTooltip("Detail size: objects smaller than ~1 screen pixel\n"
                          "at 1.0x are skipped. Higher keeps small objects\n"
                          "visible further away (more detail, lower fps).\n"
                          "The cutoff is FOV-aware, so zooming in brings\n"
                          "detail back automatically.");

    // --- Render / shaders ------------------------------------------------------
    VanGui::Spacing();
    VanGui::SeparatorText("Render");
    (void)VanGui::Checkbox("Post FX", &s.postProcess);
    if (VanGui::IsItemHovered())
        VanGui::SetTooltip("Bloom + vignette + grade (the Most Wanted look).\n"
                          "Falls back to direct rendering if unsupported.");
    VanGui::SameLine();
    (void)VanGui::Checkbox("Fog", &s.fog);
    if (VanGui::IsItemHovered())
        VanGui::SetTooltip("Atmospheric scattering haze that tints toward the sun.");
    VanGui::SameLine();
    if (VanGui::Button("Reload"))
        ctx.viewport->ReloadShaders();
    if (VanGui::IsItemHovered())
        VanGui::SetTooltip("Recompile assets/shaders/*.glsl from disk (F5).");

    if (s.postProcess) {
        auto& pp = ctx.viewport->Post();
        VanGui::SetNextItemWidth(-70);
        (void)VanGui::SliderFloat("Bloom",    &pp.bloomStrength, 0.0f, 2.0f, "%.2f");
        VanGui::SetNextItemWidth(-70);
        (void)VanGui::SliderFloat("Vignette", &pp.vignette,      0.0f, 1.0f, "%.2f");
        VanGui::SetNextItemWidth(-70);
        (void)VanGui::SliderFloat("Exposure", &pp.exposure,      0.5f, 1.8f, "%.2f");
    }

    const float bw = (VanGui::GetContentRegionAvail().x -
                      VanGui::GetStyle().ItemSpacing.x * 2) / 3.0f;
    if (VanGui::Button("Frame (F)", VanVec2(bw, 0))) {
        if (!ctx.selection->Empty())
            ctx.frameEntity(ctx.selection->Primary());
    }
    VanGui::SameLine();
    if (VanGui::Button("Frame All", VanVec2(bw, 0)))
        ctx.viewport->Camera().FrameAll(ctx.scene->WorldBounds());
    VanGui::SameLine();
    if (VanGui::Button("Street (G)", VanVec2(bw, 0))) {
        if (ctx.streetView) ctx.streetView();
    }
    if (VanGui::IsItemHovered())
        VanGui::SetTooltip("Drop to street level under the view target -\n"
                          "the in-game driving perspective. RMB+WASD to move.");
}

} // namespace nfsmw
