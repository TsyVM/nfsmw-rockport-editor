#include "ui/Theme.h"
#include "core/AppConfig.h"
#include <vangui.h>
#include <vangui_themes.h>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace nfsmw {
namespace Theme {

static char  sCurrent[64] = "rockport_dark";
static float sDpiScale    = 1.0f;

// ---- font ---------------------------------------------------------------

static void LoadFont() {
    VanGuiIO& io = VanGui::GetIO();
    const float size = 17.0f * (sDpiScale > 1.0f ? sDpiScale : 1.0f);
#ifdef _WIN32
    const char* candidates[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\tahoma.ttf",
    };
    for (const char* path : candidates) {
        if (std::filesystem::exists(path)) {
            if (io.Fonts->AddFontFromFileTTF(path, size)) {
                io.FontGlobalScale = 1.0f;
                return;
            }
        }
    }
#endif
    (void)size;
    io.FontGlobalScale = sDpiScale > 1.0f ? sDpiScale : 1.15f;
}

// ---- Rockport Dark preset -----------------------------------------------
// Deep navy-blue background with a cobalt accent — the editor's native look.

static void ApplyRockportDark() {
    VanGuiStyle& style = VanGui::GetStyle();
    style = VanGuiStyle();

    style.WindowRounding          = 0.0f;
    style.ChildRounding           = 6.0f;
    style.FrameRounding           = 4.0f;
    style.GrabRounding            = 4.0f;
    style.PopupRounding           = 6.0f;
    style.ScrollbarRounding       = 8.0f;
    style.TabRounding             = 4.0f;
    style.WindowPadding           = VanVec2(12, 12);
    style.FramePadding            = VanVec2(9, 6);
    style.ItemSpacing             = VanVec2(9, 7);
    style.ItemInnerSpacing        = VanVec2(7, 5);
    style.IndentSpacing           = 16.0f;
    style.ScrollbarSize           = 12.0f;
    style.GrabMinSize             = 12.0f;
    style.WindowBorderSize        = 0.0f;
    style.ChildBorderSize         = 0.0f;
    style.FrameBorderSize         = 0.0f;
    style.SeparatorTextBorderSize = 1.0f;

    VanVec4* c = style.Colors;
    const VanVec4 bg0   (0.106f, 0.113f, 0.136f, 1.00f);
    const VanVec4 bg1   (0.137f, 0.145f, 0.173f, 1.00f);
    const VanVec4 bg2   (0.180f, 0.190f, 0.224f, 1.00f);
    const VanVec4 bg3   (0.227f, 0.239f, 0.282f, 1.00f);
    const VanVec4 accent (0.260f, 0.510f, 0.890f, 1.00f);
    const VanVec4 accentH(0.330f, 0.580f, 0.950f, 1.00f);

    c[VanGuiCol_WindowBg]             = bg0;
    c[VanGuiCol_ChildBg]              = VanVec4(0, 0, 0, 0.12f);
    c[VanGuiCol_PopupBg]              = bg0;
    c[VanGuiCol_MenuBarBg]            = bg0;
    c[VanGuiCol_Border]               = VanVec4(0.26f, 0.27f, 0.32f, 0.50f);
    c[VanGuiCol_FrameBg]              = bg1;
    c[VanGuiCol_FrameBgHovered]       = bg2;
    c[VanGuiCol_FrameBgActive]        = bg3;
    c[VanGuiCol_TitleBg]              = bg0;
    c[VanGuiCol_TitleBgActive]        = bg1;
    c[VanGuiCol_ScrollbarBg]          = VanVec4(0, 0, 0, 0.15f);
    c[VanGuiCol_ScrollbarGrab]        = bg2;
    c[VanGuiCol_ScrollbarGrabHovered] = bg3;
    c[VanGuiCol_ScrollbarGrabActive]  = accent;
    c[VanGuiCol_CheckMark]            = accentH;
    c[VanGuiCol_SliderGrab]           = accent;
    c[VanGuiCol_SliderGrabActive]     = accentH;
    c[VanGuiCol_Button]               = bg2;
    c[VanGuiCol_ButtonHovered]        = bg3;
    c[VanGuiCol_ButtonActive]         = accent;
    c[VanGuiCol_Header]               = VanVec4(accent.x, accent.y, accent.z, 0.28f);
    c[VanGuiCol_HeaderHovered]        = VanVec4(accent.x, accent.y, accent.z, 0.42f);
    c[VanGuiCol_HeaderActive]         = VanVec4(accent.x, accent.y, accent.z, 0.55f);
    c[VanGuiCol_Separator]            = VanVec4(0.26f, 0.27f, 0.32f, 0.60f);
    c[VanGuiCol_ResizeGrip]           = VanVec4(accent.x, accent.y, accent.z, 0.25f);
    c[VanGuiCol_ResizeGripHovered]    = VanVec4(accent.x, accent.y, accent.z, 0.60f);
    c[VanGuiCol_ResizeGripActive]     = accent;
    c[VanGuiCol_Tab]                  = bg1;
    c[VanGuiCol_TabHovered]           = bg3;
    c[VanGuiCol_PlotHistogram]        = accent;
    c[VanGuiCol_PlotHistogramHovered] = accentH;
    c[VanGuiCol_TextSelectedBg]       = VanVec4(accent.x, accent.y, accent.z, 0.35f);
    c[VanGuiCol_NavCursor]            = accentH;
    c[VanGuiCol_Text]                 = VanVec4(0.92f, 0.93f, 0.95f, 1.00f);
    c[VanGuiCol_TextDisabled]         = VanVec4(0.52f, 0.54f, 0.60f, 1.00f);

    if (sDpiScale > 1.0f)
        style.ScaleAllSizes(sDpiScale);
}

// ---- public API ---------------------------------------------------------

void Init(float dpiScale) {
    sDpiScale = dpiScale;
    LoadFont();
    AppConfig cfg = AppConfig::Load();
    const std::string& saved = cfg.ThemeName();
    Apply(saved.empty() ? "rockport_dark" : saved.c_str());
}

void Apply(const char* name) {
    if (!name || !name[0] || std::strcmp(name, "rockport_dark") == 0) {
        ApplyRockportDark();
        std::snprintf(sCurrent, sizeof(sCurrent), "rockport_dark");
    } else {
        VanGui::LoadTheme(name);
        if (sDpiScale > 1.0f)
            VanGui::GetStyle().ScaleAllSizes(sDpiScale);
        std::snprintf(sCurrent, sizeof(sCurrent), "%s", name);
    }
}

void SetAndPersist(const char* name) {
    Apply(name);
    AppConfig cfg = AppConfig::Load();
    cfg.SetThemeName(name ? name : "rockport_dark");
    cfg.Save();
}

const char* Current() {
    return sCurrent;
}

} // namespace Theme
} // namespace nfsmw
