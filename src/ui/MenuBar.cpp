#include "ui/MenuBar.h"
#include "ui/FileDialog.h"
#include "ui/Theme.h"
#include "editor/Exporter.h"
#include <vangui.h>
#include <vangui_command_palette.h>
#include <cstring>

namespace nfsmw {

void MenuBar::Draw(EditorContext& ctx) {
    if (!VanGui::BeginMainMenuBar()) return;

    // --- File -------------------------------------------------------------------
    if (VanGui::BeginMenu("File")) {
        if (VanGui::MenuItem("Open Game Directory...", "Ctrl+O")) {
            ctx.fileDialog->PickFolder(
                "Select your Need for Speed: Most Wanted folder",
                [&ctx](const std::filesystem::path& p) {
                    if (ctx.openGameDir) ctx.openGameDir(p);
                });
        }
        VanGui::Separator();
        const bool dirty = ctx.scene && (ctx.scene->HasUnsavedChanges() ||
                                         ctx.scene->StructureDirtyCount() > 0);
        if (VanGui::MenuItem("Save Changes to BUN", "Ctrl+S", false, dirty))
            ctx.saveChanges();
        VanGui::Separator();
        if (VanGui::MenuItem("Export OBJ...", nullptr, false,
                            ctx.scene && ctx.scene->GetStats().entities > 0)) {
            ctx.fileDialog->Show("Export OBJ", FileDialog::Mode::Save, { ".obj" },
                                 [&ctx](const std::filesystem::path& p) {
                                     ctx.exportOBJ(p, 0);
                                 },
                                 "export.obj");
        }
        VanGui::Separator();
        if (VanGui::MenuItem("Save Project...")) {
            ctx.fileDialog->Show("Save project", FileDialog::Mode::Save, { ".nfsproj" },
                                 [&ctx](const std::filesystem::path& p) {
                                     ctx.saveProject(p);
                                 },
                                 "session.nfsproj");
        }
        if (VanGui::MenuItem("Load Project...")) {
            ctx.fileDialog->Show("Load project", FileDialog::Mode::Open, { ".nfsproj" },
                                 [&ctx](const std::filesystem::path& p) {
                                     ctx.loadProject(p);
                                 });
        }
        VanGui::Separator();
        if (VanGui::MenuItem("Exit", "Alt+F4"))
            ctx.requestExit = true;
        VanGui::EndMenu();
    }

    // --- Edit -------------------------------------------------------------------
    if (VanGui::BeginMenu("Edit")) {
        // Issue #39 fix: use stack buffers instead of heap-allocating two
        // std::strings on every frame the menu bar is drawn.
        char undoBuf[128] = "Undo";
        if (ctx.undo->CanUndo())
            std::snprintf(undoBuf, sizeof(undoBuf), "Undo %s", ctx.undo->UndoName().c_str());
        char redoBuf[128] = "Redo";
        if (ctx.undo->CanRedo())
            std::snprintf(redoBuf, sizeof(redoBuf), "Redo %s", ctx.undo->RedoName().c_str());
        // Alias to match the existing MenuItem calls below.
        const char* undoLabel = undoBuf;
        const char* redoLabel = redoBuf;

        if (VanGui::MenuItem(undoLabel, "Ctrl+Z", false, ctx.undo->CanUndo()))
            ctx.undo->Undo();
        if (VanGui::MenuItem(redoLabel, "Ctrl+Y", false, ctx.undo->CanRedo()))
            ctx.undo->Redo();
        VanGui::Separator();

        bool snap = ctx.gizmo->SnapEnabled();
        if (VanGui::MenuItem("Snap", "X", &snap))
            ctx.gizmo->SetSnap(snap);

        VanGui::Separator();
        if (VanGui::MenuItem("Duplicate", "Ctrl+D", false, !ctx.selection->Empty()))
            { if (ctx.duplicateSelection) ctx.duplicateSelection(); }
        if (VanGui::MenuItem("Delete", "Del", false, !ctx.selection->Empty()))
            { if (ctx.deleteSelection) ctx.deleteSelection(); }
        VanGui::Separator();
        if (VanGui::MenuItem("Deselect All", "Esc", false, !ctx.selection->Empty()))
            ctx.selection->Clear();
        VanGui::EndMenu();
    }

    // --- View -------------------------------------------------------------------
    if (VanGui::BeginMenu("View")) {
        auto& s = ctx.viewport->Settings();
        (void)VanGui::MenuItem("Wireframe", "F4", &s.wireframe);
        (void)VanGui::MenuItem("Grid",      "F5", &s.showGrid);
        (void)VanGui::MenuItem("Textures",  "F6", &s.showTextures);
        (void)VanGui::MenuItem("Debug: tint untextured magenta", nullptr, &s.debugUntextured);
        (void)VanGui::MenuItem("Hide Shadow Textures", nullptr, &s.hideShadows);
        if (VanGui::IsItemHovered())
            VanGui::SetTooltip("Hide EVERY SHD_/SHADOW textured mesh (the dark\n"
                              "blobs on terrain). This also hides shaded road\n"
                              "surfaces, which use SHD_ textures. Data untouched.");
        VanGui::Separator();
        (void)VanGui::MenuItem("Allow world-mesh edits", nullptr,
                               &ctx.allowWorldMeshEdits);
        if (VanGui::IsItemHovered())
            VanGui::SetTooltip("Let the gizmo move raw world geometry\n"
                              "(buildings/terrain meshes). Off by default:\n"
                              "such edits rewrite shared solids and the\n"
                              "game's visibility data does not follow them.");
        VanGui::Separator();
        if (ctx.showOverlays)
            (void)VanGui::MenuItem("Overlays\xe2\x80\xa6", nullptr, ctx.showOverlays);
        if (ctx.uiScale) {
            VanGui::SetNextItemWidth(140);
            if (VanGui::SliderFloat("UI Scale", ctx.uiScale, 0.75f, 2.0f, "%.2fx"))
                VanGui::GetIO().FontGlobalScale = *ctx.uiScale;
        }
        VanGui::Separator();
        (void)VanGui::MenuItem("Status Bar", nullptr, &ctx.showStatusBar);
        (void)VanGui::MenuItem("Validation", nullptr, &ctx.showValidation);
        VanGui::Separator();
        if (VanGui::BeginMenu("Theme")) {
            struct ThemeItem { const char* name; const char* label; };
            static constexpr ThemeItem kThemes[] = {
                { "rockport_dark", "Rockport Dark (Default)" },
                { "dark",          "Dark" },
                { "light",         "Light" },
                { "classic",       "Classic" },
                { "dracula",       "Dracula" },
                { "nord",          "Nord" },
                { "monokai",       "Monokai" },
                { "gruvbox_dark",  "Gruvbox Dark" },
            };
            for (const auto& t : kThemes) {
                const bool active = std::strcmp(Theme::Current(), t.name) == 0;
                if (VanGui::MenuItem(t.label, nullptr, active))
                    Theme::SetAndPersist(t.name);
            }
            VanGui::EndMenu();
        }
        VanGui::EndMenu();
    }

    // --- Window -----------------------------------------------------------------
    if (VanGui::BeginMenu("Window")) {
        (void)VanGui::MenuItem("Outliner",   nullptr, &ctx.showOutliner);
        (void)VanGui::MenuItem("Properties", nullptr, &ctx.showProperties);
        (void)VanGui::MenuItem("Tools",      nullptr, &ctx.showTools);
        (void)VanGui::MenuItem("Gameplay",   nullptr, &ctx.showGameplay);
        VanGui::Separator();
        if (ctx.showOverlays)  (void)VanGui::MenuItem("Overlays",  nullptr, ctx.showOverlays);
        if (ctx.showConsole)   (void)VanGui::MenuItem("Console",   nullptr, ctx.showConsole);
        if (ctx.showStats)     (void)VanGui::MenuItem("Statistics",nullptr, ctx.showStats);
        if (ctx.showHistory)   (void)VanGui::MenuItem("History",   nullptr, ctx.showHistory);
        if (ctx.showBookmarks) (void)VanGui::MenuItem("Camera Bookmarks", nullptr, ctx.showBookmarks);
        VanGui::Separator();
        (void)VanGui::MenuItem("Status Bar", nullptr, &ctx.showStatusBar);
        (void)VanGui::MenuItem("Validation", nullptr, &ctx.showValidation);
        VanGui::Separator();
        if (VanGui::MenuItem("Reset Layout"))
            ctx.requestResetLayout = true;
        if (VanGui::IsItemHovered())
            VanGui::SetTooltip("Reopen every panel and snap it back to the\n"
                              "default arrangement (undocks floating panels).");
        VanGui::EndMenu();
    }

    // --- Tools ------------------------------------------------------------------
    if (VanGui::BeginMenu("Tools")) {
        if (VanGui::MenuItem("Validate Scene")) {
            ctx.runValidation();
            ctx.showValidation = true;
        }
        if (VanGui::MenuItem("Command Palette\xe2\x80\xa6", "Ctrl+K"))
            VanGui::OpenCommandPalette();
        VanGui::EndMenu();
    }

    // --- Help -------------------------------------------------------------------
    if (VanGui::BeginMenu("Help")) {
        (void)VanGui::MenuItem("About", nullptr, &showAbout_);
        VanGui::EndMenu();
    }

    // --- PLAY toggle (right-aligned, prominent) ---------------------------------
    {
        const char* label = ctx.isPlaying ? "  \xE2\x96\xA0 Stop  " : "  \xE2\x96\xB6 Play  ";
        const float w = VanGui::CalcTextSize(label).x + VanGui::GetStyle().FramePadding.x * 4.0f;
        VanGui::SameLine(VanGui::GetWindowWidth() - w - 12.0f);
        const VanVec4 col = ctx.isPlaying ? VanVec4(0.75f, 0.20f, 0.20f, 1.0f)
                                         : VanVec4(0.20f, 0.55f, 0.25f, 1.0f);
        VanGui::PushStyleColor(VanGuiCol_Button, col);
        if (VanGui::SmallButton(label) && ctx.togglePlay) ctx.togglePlay();
        VanGui::PopStyleColor();
    }

    VanGui::EndMainMenuBar();

    if (showAbout_) {
        VanGui::SetNextWindowSize(VanVec2(460, 0), VanGuiCond_FirstUseEver);
        if (VanGui::Begin("About Rockport Editor##re", &showAbout_, VanGuiWindowFlags_NoCollapse)) {
            VanGui::TextWrapped("Rockport Editor");
            VanGui::TextDisabled("Made by TeamVanilla");
            VanGui::Separator();
            VanGui::TextWrapped(
                "A world editor for Need for Speed: Most Wanted (2005).\n\n"
                "Open your Most Wanted install folder (the one with speed.exe), "
                "then pick a track - the whole map loads automatically. "
                "Left-click selects objects, W/E/R "
                "switches the gizmo, F frames the selection, Ctrl+S saves "
                "edits back into the stream file (a .bak backup is created).\n\n"
                "Camera: MMB = orbit, Shift+MMB = pan, wheel = zoom toward "
                "cursor, RMB = look around, RMB + WASD/QE = fly "
                "(Shift = 4x speed).");
        }
        VanGui::End();
    }
}

} // namespace nfsmw
