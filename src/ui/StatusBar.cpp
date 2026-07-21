#include "ui/StatusBar.h"
#include <vangui.h>

namespace nfsmw {

void StatusBar::Draw(EditorContext& ctx) {
    const VanGuiViewport* vp = VanGui::GetMainViewport();
    const float height = VanGui::GetFrameHeight() * 1.2f;

    VanGui::SetNextWindowPos(VanVec2(vp->Pos.x, vp->Pos.y + vp->Size.y - height));
    VanGui::SetNextWindowSize(VanVec2(vp->Size.x, height));

    constexpr VanGuiWindowFlags flags =
        VanGuiWindowFlags_NoTitleBar | VanGuiWindowFlags_NoResize |
        VanGuiWindowFlags_NoMove | VanGuiWindowFlags_NoScrollbar |
        VanGuiWindowFlags_NoSavedSettings | VanGuiWindowFlags_NoDocking |
        VanGuiWindowFlags_NoBringToFrontOnFocus;

    if (!VanGui::Begin("##statusbar", nullptr, flags)) { VanGui::End(); return; }

    const auto& db = ctx.scene->Database();
    if (db.Loaded()) {
        VanGui::Text("%s", db.MasterPath().filename().string().c_str());
        VanGui::SameLine(0, 24);
        if (ctx.IsLoading()) {
            VanGui::TextColored(VanVec4(0.4f, 0.7f, 1.0f, 1.0f),
                               "Loading map %zu / %zu sections",
                               ctx.loadDone, ctx.loadTotal);
            VanGui::SameLine(0, 12);
            VanGui::SetNextItemWidth(180);
            VanGui::ProgressBar(ctx.loadTotal ? (float)ctx.loadDone / ctx.loadTotal : 0.0f,
                               VanVec2(180, 0));
        } else {
            VanGui::TextDisabled("%zu sections", db.LoadedSections().size());
        }
    } else {
        VanGui::TextDisabled("no track loaded");
    }

    VanGui::SameLine(0, 24);
    if (size_t dirty = ctx.scene->DirtyCount() + ctx.scene->StructureDirtyCount();
        dirty > 0)
        VanGui::TextColored(VanVec4(1.0f, 0.75f, 0.2f, 1.0f),
                           "%zu unsaved edit%s", dirty, dirty == 1 ? "" : "s");
    else
        VanGui::TextDisabled("saved");

    VanGui::SameLine(0, 24);
    if (size_t n = ctx.selection->Count(); n > 0)
        VanGui::Text("%zu selected", n);

    // Right-aligned: fps + counts, then the status message.
    char stats[96];
    std::snprintf(stats, sizeof(stats), "%.0f fps  |  %zu objects",
                  VanGui::GetIO().Framerate,
                  ctx.viewport->Renderer().InstanceCount());
    const float msgWidth   = VanGui::CalcTextSize(ctx.statusMessage.c_str()).x;
    const float statsWidth = VanGui::CalcTextSize(stats).x;
    VanGui::SameLine(VanGui::GetWindowWidth() - msgWidth - statsWidth - 48);
    VanGui::TextDisabled("%s", stats);
    VanGui::SameLine(VanGui::GetWindowWidth() - msgWidth - 16);
    VanGui::TextDisabled("%s", ctx.statusMessage.c_str());

    VanGui::End();
}

} // namespace nfsmw
