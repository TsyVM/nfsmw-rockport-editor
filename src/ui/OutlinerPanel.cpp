#include "ui/OutlinerPanel.h"
#include "core/StringUtil.h"
#include <vangui.h>
#include <algorithm>
#include <cstring>
#include <cstdio>

namespace nfsmw {


void OutlinerPanel::DrawContents(EditorContext& ctx, float height) {
    if (!ctx.scene->Database().Loaded()) {
        VanGui::TextWrapped("No track loaded.");
        VanGui::Spacing();
        VanGui::TextWrapped("Use File > Open Game Directory and select your "
                           "Most Wanted install folder (the one with speed.exe), "
                           "then pick a track. The whole map loads automatically.");
        return;
    }

    VanGui::SetNextItemWidth(-1);
    (void)VanGui::InputTextWithHint("##entityfilter", "search objects...",
                                   entityFilter_, sizeof(entityFilter_));

    if (!VanGui::BeginChild("##world", VanVec2(0, height), VanGuiChildFlags_Borders)) {
        VanGui::EndChild();
        return;
    }

    auto& db = ctx.scene->Database();
    const bool filtering = entityFilter_[0] != '\0';

    auto drawEntity = [&](SceneEntity& e) {
        VanGui::PushID((int)e.id);
        bool vis = e.visible;
        if (VanGui::Checkbox("##vis", &vis))
            ctx.scene->SetVisible(e.id, vis);
        VanGui::SameLine();
        bool sel = ctx.selection->IsSelected(e.id);
        // Issue #21: avoid a heap-allocated std::string concatenation for
        // every visible entity, every frame. Most entities aren't dirty, so
        // pass e.name.c_str() directly; only the rare dirty case uses a
        // small stack buffer.
        const char* label;
        char dirtyBuf[256];
        if (e.dirty) {
            std::snprintf(dirtyBuf, sizeof(dirtyBuf), "%s *", e.name.c_str());
            label = dirtyBuf;
        } else {
            label = e.name.c_str();
        }
        if (VanGui::Selectable(label, sel,
                              VanGuiSelectableFlags_AllowDoubleClick)) {
            ctx.selection->Select(e.id, VanGui::GetIO().KeyCtrl);
            ctx.frameEntity(e.id);   // snap the camera to the object
        }
        VanGui::PopID();
    };

    // ── Gameplay data from the master file (triggers, markers) ───────────────
    if (const auto* masterIds = ctx.scene->SectionEntities(0);
        masterIds && !masterIds->empty()) {
        size_t trigN = 0, markN = 0;
        for (ObjectID id : *masterIds) {
            if (auto* e = ctx.scene->Find(id)) {
                if (!ContainsCI(e->name, entityFilter_)) continue;
                (e->kind == EntityKind::TriggerRegion ? trigN : markN)++;
            }
        }
        if (!filtering || trigN + markN > 0) {
            VanGuiTreeNodeFlags f = filtering ? VanGuiTreeNodeFlags_DefaultOpen
                                             : VanGuiTreeNodeFlags_None;
            if (VanGui::TreeNodeEx("Gameplay  ·  master file##gameplay", f)) {
                auto drawKind = [&](EntityKind kind, const char* label, size_t n) {
                    if (!n) return;
                    std::string l = std::string(label) + " (" + std::to_string(n) +
                                    ")##" + label;
                    if (VanGui::TreeNodeEx(l.c_str(), f)) {
                        for (ObjectID id : *masterIds) {
                            auto* e = ctx.scene->Find(id);
                            if (!e || e->kind != kind) continue;
                            if (!ContainsCI(e->name, entityFilter_)) continue;
                            drawEntity(*e);
                        }
                        VanGui::TreePop();
                    }
                };
                drawKind(EntityKind::TriggerRegion,  "Trigger regions", trigN);
                drawKind(EntityKind::PositionMarker, "Markers",         markN);
                VanGui::TreePop();
            }
        }
    }

    for (const auto& [num, sec] : db.LoadedSections()) {
        const auto* ids = ctx.scene->SectionEntities(num);
        if (!ids) continue;

        // Count filter matches first so empty sections collapse away.
        size_t geomN = 0, scenN = 0;
        for (ObjectID id : *ids) {
            if (auto* e = ctx.scene->Find(id)) {
                if (!ContainsCI(e->name, entityFilter_)) continue;
                (e->kind == EntityKind::GeometryObject ? geomN : scenN)++;
            }
        }
        if (filtering && geomN + scenN == 0) continue;

        std::string label = sec.ref.name + "  \u00b7  " + std::to_string(num) +
                            "##sec" + std::to_string(num);
        VanGuiTreeNodeFlags secFlags = filtering ? VanGuiTreeNodeFlags_DefaultOpen
                                                : VanGuiTreeNodeFlags_None;
        if (!VanGui::TreeNodeEx(label.c_str(), secFlags)) continue;

        if (geomN) {
            std::string gl = "Geometry (" + std::to_string(geomN) + ")##g" +
                             std::to_string(num);
            if (VanGui::TreeNodeEx(gl.c_str(),
                                  filtering ? VanGuiTreeNodeFlags_DefaultOpen
                                            : VanGuiTreeNodeFlags_None)) {
                for (ObjectID id : *ids) {
                    auto* e = ctx.scene->Find(id);
                    if (!e || e->kind != EntityKind::GeometryObject) continue;
                    if (!ContainsCI(e->name, entityFilter_)) continue;
                    drawEntity(*e);
                }
                VanGui::TreePop();
            }
        }
        if (scenN) {
            std::string sl = "Scenery (" + std::to_string(scenN) + ")##s" +
                             std::to_string(num);
            if (VanGui::TreeNodeEx(sl.c_str(),
                                  filtering ? VanGuiTreeNodeFlags_DefaultOpen
                                            : VanGuiTreeNodeFlags_None)) {
                for (ObjectID id : *ids) {
                    auto* e = ctx.scene->Find(id);
                    if (!e || e->kind != EntityKind::SceneryInstance) continue;
                    if (!ContainsCI(e->name, entityFilter_)) continue;
                    drawEntity(*e);
                }
                VanGui::TreePop();
            }
        }
        VanGui::TreePop();
    }

    if (db.LoadedSections().empty()) {
        if (ctx.IsLoading())
            VanGui::TextDisabled("Loading map...");
        else
            VanGui::TextDisabled("No sections in this track.");
    }

    VanGui::EndChild();
}

} // namespace nfsmw
