#include "ui/ToolPanels.h"
#include "ui/EditorContext.h"
#include "core/LogRing.h"
#include "editor/UndoStack.h"
#include "renderer/OrbitCamera.h"
#include <vangui.h>
#include <cstdio>
#include <cstring>

namespace nfsmw {

namespace {
struct LevelInfo { const char* name; VanVec4 col; spdlog::level::level_enum lvl; };
const LevelInfo kLevels[] = {
    { "Trace",    VanVec4(0.55f, 0.55f, 0.60f, 1.0f), spdlog::level::trace    },
    { "Debug",    VanVec4(0.60f, 0.70f, 0.85f, 1.0f), spdlog::level::debug    },
    { "Info",     VanVec4(0.80f, 0.85f, 0.90f, 1.0f), spdlog::level::info     },
    { "Warn",     VanVec4(1.00f, 0.80f, 0.30f, 1.0f), spdlog::level::warn     },
    { "Error",    VanVec4(1.00f, 0.45f, 0.40f, 1.0f), spdlog::level::err      },
    { "Critical", VanVec4(1.00f, 0.30f, 0.75f, 1.0f), spdlog::level::critical },
};
VanVec4 LevelColor(spdlog::level::level_enum l) {
    for (const auto& li : kLevels) if (li.lvl == l) return li.col;
    return VanVec4(0.85f, 0.85f, 0.85f, 1.0f);
}
} // namespace

// ─── Console ─────────────────────────────────────────────────────────────────
void ConsolePanel::Draw(bool* open) {
    if (!VanGui::Begin("Console", open)) { VanGui::End(); return; }

    VanGui::SetNextItemWidth(120);
    (void)VanGui::Combo("##lvl", &level_,
                        "Trace\0Debug\0Info\0Warn\0Error\0Critical\0");
    VanGui::SameLine();
    VanGui::SetNextItemWidth(-160);
    (void)VanGui::InputTextWithHint("##consfilter", "filter...", filter_, sizeof(filter_));
    VanGui::SameLine();
    (void)VanGui::Checkbox("Autoscroll", &autoScroll_);
    VanGui::SameLine();
    auto ring = LogRing::Instance();
    if (VanGui::SmallButton("Clear") && ring) ring->Clear();

    VanGui::Separator();
    if (!VanGui::BeginChild("##conscroll", VanVec2(0, 0),
                            VanGuiChildFlags_Borders)) {
        VanGui::EndChild(); VanGui::End(); return;
    }
    if (ring) {
        std::string sub = filter_;
        ring->ForEach(kLevels[level_].lvl, sub, [](const LogRing::Entry& e) {
            VanGui::TextColored(LevelColor(e.level), "%s", e.text.c_str());
        });
        const uint64_t s = ring->Serial();
        if (autoScroll_ && s != lastSerial_) {
            VanGui::SetScrollHereY(1.0f);
            lastSerial_ = s;
        }
    }
    VanGui::EndChild();
    VanGui::End();
}

// ─── Stats ───────────────────────────────────────────────────────────────────
void StatsPanel::Draw(bool* open, EditorContext& ctx) {
    if (!VanGui::Begin("Statistics", open)) { VanGui::End(); return; }

    VanGuiIO& io = VanGui::GetIO();
    frameMs_[head_] = io.DeltaTime * 1000.0f;
    head_ = (head_ + 1) % kHist;
    float avg = 0.0f, mx = 0.0f;
    for (float v : frameMs_) { avg += v; mx = v > mx ? v : mx; }
    avg /= kHist;

    char ov[48];
    std::snprintf(ov, sizeof(ov), "%.2f ms  (%.0f fps)", avg,
                  avg > 0.0001f ? 1000.0f / avg : 0.0f);
    VanGui::PlotLines("##frame", frameMs_, kHist, head_, ov, 0.0f,
                      mx > 0 ? mx * 1.25f : 33.0f, VanVec2(-1, 60));

    VanGui::SeparatorText("World");
    if (ctx.scene) {
        const auto st = ctx.scene->GetStats();
        VanGui::Text("Sections loaded : %zu", st.sectionsLoaded);
        VanGui::Text("Entities        : %zu", st.entities);
        VanGui::Text("  geometry      : %zu", st.geometryObjects);
        VanGui::Text("  scenery inst  : %zu", st.sceneryInstances);
        VanGui::Text("  triggers      : %zu", st.triggerEntities);
        VanGui::Text("Triangles       : %zu", st.triangles);
        VanGui::Text("Textures        : %zu", st.textures);
        if (st.parseWarnings)
            VanGui::TextColored(VanVec4(1, 0.8f, 0.3f, 1), "Parse warnings  : %d",
                                st.parseWarnings);

        // Decoded collision side-data totals across loaded sections.
        size_t smk = 0, tri = 0, emi = 0;
        for (const auto& [num, sec] : ctx.scene->Database().LoadedSections()) {
            for (const auto& sp : sec.smackables)       smk += sp.LiveCount();
            for (const auto& tc : sec.terrainCollision) tri += tc.LiveCount();
            for (const auto& ep : sec.emitterPlacements) emi += ep.LiveCount();
        }
        const auto& net = ctx.scene->Database().RoadNetwork();
        VanGui::SeparatorText("Decoded side-data");
        VanGui::Text("Smackable spawners : %zu", smk);
        VanGui::Text("Collision tris     : %zu", tri);
        VanGui::Text("FX emitters        : %zu", emi);
        VanGui::Text("Road nodes / segs  : %zu / %zu", net.nodes.size(),
                     net.segments.size());

        VanGui::SeparatorText("Session");
        const size_t dirty = ctx.scene->DirtyCount();
        const size_t sdirty = ctx.scene->StructureDirtyCount();
        if (dirty || sdirty)
            VanGui::TextColored(VanVec4(1, 0.8f, 0.3f, 1),
                                "Unsaved: %zu edits, %zu structural",
                                dirty, sdirty);
        else
            VanGui::TextColored(VanVec4(0.4f, 0.9f, 0.5f, 1), "All changes saved");
    }
    VanGui::End();
}

// ─── Bookmarks ───────────────────────────────────────────────────────────────
void BookmarkPanel::Draw(bool* open, EditorContext& ctx) {
    if (!VanGui::Begin("Camera Bookmarks", open)) { VanGui::End(); return; }
    if (!ctx.viewport) { VanGui::TextDisabled("No viewport"); VanGui::End(); return; }
    auto& cam = ctx.viewport->Camera();

    VanGui::SetNextItemWidth(-90);
    (void)VanGui::InputTextWithHint("##bmname", "bookmark name", nameBuf_, sizeof(nameBuf_));
    VanGui::SameLine();
    if (VanGui::Button("Save", VanVec2(80, 0))) {
        Bookmark b;
        b.name   = nameBuf_[0] ? nameBuf_ : ("View " + std::to_string(marks_.size() + 1));
        b.target = cam.target;
        b.yaw = cam.yaw; b.pitch = cam.pitch; b.radius = cam.radius;
        marks_.push_back(std::move(b));
        nameBuf_[0] = 0;
    }
    VanGui::Separator();

    int toDelete = -1;
    for (int i = 0; i < (int)marks_.size(); ++i) {
        VanGui::PushID(i);
        if (VanGui::Selectable(marks_[i].name.c_str())) {
            cam.target = marks_[i].target;
            cam.yaw = marks_[i].yaw; cam.pitch = marks_[i].pitch;
            cam.radius = marks_[i].radius;
        }
        if (VanGui::IsItemHovered())
            VanGui::SetTooltip("(%.0f, %.0f, %.0f)  r=%.0f",
                               marks_[i].target.x, marks_[i].target.y,
                               marks_[i].target.z, marks_[i].radius);
        VanGui::SameLine(VanGui::GetContentRegionAvail().x - 20);
        if (VanGui::SmallButton("x")) toDelete = i;
        VanGui::PopID();
    }
    if (toDelete >= 0) marks_.erase(marks_.begin() + toDelete);
    if (marks_.empty())
        VanGui::TextDisabled("No bookmarks. Frame a view and press Save.");
    VanGui::End();
}

// ─── Undo history ────────────────────────────────────────────────────────────
void UndoHistoryPanel::Draw(bool* open, EditorContext& ctx) {
    if (!VanGui::Begin("History", open)) { VanGui::End(); return; }
    if (!ctx.undo) { VanGui::TextDisabled("No undo stack"); VanGui::End(); return; }

    VanGui::BeginDisabled(!ctx.undo->CanUndo());
    if (VanGui::SmallButton("Undo")) ctx.undo->Undo();
    VanGui::EndDisabled();
    VanGui::SameLine();
    VanGui::BeginDisabled(!ctx.undo->CanRedo());
    if (VanGui::SmallButton("Redo")) ctx.undo->Redo();
    VanGui::EndDisabled();
    VanGui::SameLine();
    VanGui::TextDisabled("%zu in stack", ctx.undo->Size());
    VanGui::Separator();

    // The stack is a linear command list; the cursor is CanUndo()'s depth.
    // Render the two available directions with names.
    if (ctx.undo->CanUndo())
        VanGui::TextColored(VanVec4(0.6f, 0.8f, 1.0f, 1.0f), "Undo: %s",
                            ctx.undo->UndoName().c_str());
    else
        VanGui::TextDisabled("Nothing to undo");
    if (ctx.undo->CanRedo())
        VanGui::TextColored(VanVec4(0.7f, 1.0f, 0.7f, 1.0f), "Redo: %s",
                            ctx.undo->RedoName().c_str());
    else
        VanGui::TextDisabled("Nothing to redo");

    VanGui::End();
}

// ─── Overlays ────────────────────────────────────────────────────────────────
void OverlayPanel::Draw(bool* open, DebugOverlay& overlay) {
    if (!VanGui::Begin("Overlays", open)) { VanGui::End(); return; }
    auto& f = overlay.Toggles();

    auto row = [&](const char* label, bool* v, const VanVec4& col,
                   const char* tip) {
        (void)VanGui::ColorButton((std::string("##c") + label).c_str(), col,
                                  VanGuiColorEditFlags_NoTooltip |
                                  VanGuiColorEditFlags_NoPicker, VanVec2(14, 14));
        VanGui::SameLine();
        (void)VanGui::Checkbox(label, v);
        if (VanGui::IsItemHovered()) VanGui::SetTooltip("%s", tip);
    };

    VanGui::TextDisabled("Decoded world side-data");
    row("Terrain collision", &f.terrainCollision,
        VanVec4(0.30f, 0.85f, 0.45f, 1), "0x00034159 ground triangles (wire)");
    row("Smackable spawners", &f.smackables,
        VanVec4(1.00f, 0.55f, 0.15f, 1), "0x00034027 breakable props + facing");
    row("FX emitters", &f.emitters,
        VanVec4(0.45f, 0.65f, 1.00f, 1), "0x0003BC00 effect placements");
    row("Road network", &f.roadNetwork,
        VanVec4(0.65f, 0.35f, 0.95f, 1), "0x0003B800 CARP AI/GPS graph");
    VanGui::Separator();
    VanGui::TextDisabled("Editor aids");
    row("Section bounds", &f.sectionBounds,
        VanVec4(0.55f, 0.75f, 0.95f, 1), "Per-section AABB + number");
    row("Object AABBs", &f.objectBounds,
        VanVec4(1.00f, 0.90f, 0.25f, 1), "Every scenery instance box");
    row("Cull buckets", &f.cullBuckets,
        VanVec4(0.20f, 0.90f, 0.90f, 1), "0x00034105 visibility bucket boxes");

    VanGui::End();
}

} // namespace nfsmw
