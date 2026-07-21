#include "ui/GameplayPanel.h"
#include "core/StringHash.h"
#include <vangui.h>
#include <cstdio>
#include <map>

namespace nfsmw {

void GameplayPanel::Apply(EditorContext& ctx) {
    const auto* ids = ctx.scene->SectionEntities(0);
    if (!ids) return;
    const auto& regions = ctx.scene->Database().TriggerRegions().regions;

    for (ObjectID id : *ids) {
        auto* e = ctx.scene->Find(id);
        if (!e) continue;
        if (e->kind == EntityKind::TriggerRegion) {
            bool vis = showRegions_;
            if (vis && e->elementIndex < regions.size()) {
                const uint32_t t = regions[e->elementIndex].type;
                if (t < kMaxType) vis = showType_[t];
            }
            ctx.scene->SetVisible(e->id, vis);
        } else if (e->kind == EntityKind::PositionMarker) {
            ctx.scene->SetVisible(e->id, showMarkers_);
        } else if (e->kind == EntityKind::RoadBoundary) {
            ctx.scene->SetVisible(e->id, showBoundaries_);
        } else if (e->kind == EntityKind::RoadNetEdge) {
            ctx.scene->SetVisible(e->id, showRoadNet_);
        }
    }
}

void GameplayPanel::DrawContents(EditorContext& ctx) {
    auto& db = ctx.scene->Database();
    if (!db.Loaded()) {
        VanGui::TextDisabled("No track loaded.");
        return;
    }

    if (!initialised_) {
        showType_.fill(true);
        initialised_ = true;
    }

    const auto& regions = db.TriggerRegions().regions;
    const auto& markers = db.Markers();
    const auto& seqs    = db.EventSequences();

    if (regions.empty() && markers.empty() && seqs.empty() &&
        db.Trough().segments.empty() && db.RoadNetwork().empty()) {
        VanGui::TextDisabled("This master file has no gameplay data chunks.");
        return;
    }

    VanGui::TextDisabled("Trigger zones are movable (translate) and save\n"
                        "back into the master file. Markers stay read-only.");
    VanGui::TextDisabled("Everything below is hidden by default so the\n"
                        "viewport looks like in-game free roam.");
    VanGui::Spacing();

    // ── Event-only props (chevron race barriers, NIS cutscene props) ─────────
    {
        size_t eventProps = 0;
        ctx.scene->ForEach([&](SceneEntity& e) { if (e.eventOnly) ++eventProps; });
        char lbl[80];
        std::snprintf(lbl, sizeof(lbl), "Event-only props (%zu)", eventProps);
        if (VanGui::Checkbox(lbl, &showEventProps_)) {
            ctx.scene->ForEach([&](SceneEntity& e) {
                if (e.eventOnly) ctx.scene->SetVisible(e.id, showEventProps_);
            });
        }
        if (VanGui::IsItemHovered())
            VanGui::SetTooltip("Chevron race barriers and NIS cutscene props.\n"
                              "The game only spawns these during events.");
    }
    VanGui::Spacing();

    // ── Trigger regions ───────────────────────────────────────────────────────
    std::map<uint32_t, size_t> typeHist;
    for (const auto& r : regions) ++typeHist[r.type];

    bool changed = false;
    char label[96];
    std::snprintf(label, sizeof(label), "Trigger regions (%zu)", regions.size());
    changed |= VanGui::Checkbox(label, &showRegions_);

    if (showRegions_ && !typeHist.empty()) {
        VanGui::Indent();
        for (auto& [t, n] : typeHist) {
            if (t >= kMaxType) continue;
            const uint8_t* c = TriggerRegionTypeColor(t);
            (void)VanGui::ColorButton(("##col" + std::to_string(t)).c_str(),
                                     VanVec4(c[0] / 255.0f, c[1] / 255.0f,
                                            c[2] / 255.0f, 1.0f),
                                     VanGuiColorEditFlags_NoTooltip |
                                     VanGuiColorEditFlags_NoPicker, VanVec2(14, 14));
            VanGui::SameLine();
            std::snprintf(label, sizeof(label), "T%u %s (%zu)##t%u",
                          t, TriggerRegionTypeDesc(t), n, t);
            changed |= VanGui::Checkbox(label, &showType_[t]);
        }
        VanGui::Unindent();
        VanGui::TextDisabled("Names describe the measured record shapes.\n"
                            "Confirming what fires each type needs in-game\n"
                            "probing - the next recon milestone.");
    }

    VanGui::Spacing();
    std::snprintf(label, sizeof(label), "Position markers (%zu)", markers.size());
    changed |= VanGui::Checkbox(label, &showMarkers_);

    // ── Road boundaries / collision corridors (TroughBoundary.bin) ───────────
    const auto& trough = db.Trough();
    if (!trough.segments.empty()) {
        VanGui::Spacing();
        std::snprintf(label, sizeof(label), "Road boundaries (%zu)",
                      trough.segments.size());
        changed |= VanGui::Checkbox(label, &showBoundaries_);
        if (VanGui::IsItemHovered())
            VanGui::SetTooltip("Road collision corridors / invisible walls\n"
                              "(TroughBoundary.bin). Drawn as cyan ribbons.");
    }

    // ── AI / GPS road network (WorldMapData CARP graph) ───────────────────────
    const auto& roadNet = db.RoadNetwork();
    if (!roadNet.empty()) {
        VanGui::Spacing();
        std::snprintf(label, sizeof(label), "Road network (%zu nodes, %zu segs)",
                      roadNet.nodes.size(), roadNet.segments.size());
        if (VanGui::Checkbox(label, &showRoadNet_))
            Apply(ctx);
        if (VanGui::IsItemHovered())
            VanGui::SetTooltip("AI / GPS road graph from the CARP chunk\n"
                              "(WorldMapData 0x0003B800). Drawn as yellow\n"
                              "lines between road nodes. Read-only.");
    }

    if (changed) Apply(ctx);

    // ── Pursuit-breaker event sequences ──────────────────────────────────────
    VanGui::Spacing();
    VanGui::SeparatorText("Event sequences");
    VanGui::TextDisabled("Scripts that drive destructibles / pursuit breakers\n"
                        "(chunk 0x8003B810). Preserved byte-exact on save.");

    // ── Locations: quick-jump to POI zones ───────────────────────────────────
    // Click = select + fly there (and auto-show that zone type so you can
    // see what you're looking at). Covers the evidence-ranked POI types.
    {
        VanGui::Spacing();
        VanGui::SeparatorText("Locations");
        VanGui::TextDisabled("Click to fly to a zone. Zones are movable:\n"
                            "drag with the gizmo, Ctrl+S to save.");

        struct Group { uint32_t type; const char* label; };
        static const Group kGroups[] = {
            { 13, "Car lots / dealerships" },
            {  7, "Custom shops" },
            { 12, "Hiding spots" },
            {  8, "Pursuit breakers" },
            { 14, "POI zones B" },
        };

        const auto* ids = ctx.scene->SectionEntities(0);
        for (const auto& g : kGroups) {
            if (!ids) break;
            // Collect entities of this region type.
            // Issue #22: reuse a member-level buffer instead of allocating a
            // new vector for every group, every frame.
            std::vector<SceneEntity*>& ents = groupEntsCache_;
            ents.clear();
            for (ObjectID id : *ids) {
                auto* e = ctx.scene->Find(id);
                if (!e || e->kind != EntityKind::TriggerRegion) continue;
                if (e->elementIndex < regions.size() &&
                    regions[e->elementIndex].type == g.type)
                    ents.push_back(e);
            }
            if (ents.empty()) continue;

            const uint8_t* c = TriggerRegionTypeColor(g.type);
            (void)VanGui::ColorButton(("##loc" + std::to_string(g.type)).c_str(),
                                     VanVec4(c[0] / 255.0f, c[1] / 255.0f,
                                            c[2] / 255.0f, 1.0f),
                                     VanGuiColorEditFlags_NoTooltip |
                                     VanGuiColorEditFlags_NoPicker, VanVec2(14, 14));
            VanGui::SameLine();
            std::snprintf(label, sizeof(label), "+##add%u", g.type);
            if (VanGui::SmallButton(label)) {
                // New zone at the camera target; select + frame it.
                const glm::vec3 t = ctx.viewport->Camera().target;
                auto r = ctx.scene->AddRegion(g.type, glm::vec2(t.x, t.y));
                if (r) {
                    if (const auto* ze = ctx.scene->Find(r.value))
                        ctx.undo->Push(std::make_unique<AddRegionCommand>(
                            ze->id, ze->elementIndex, ze->name),
                            /*execute=*/true);   // first Do() is a no-op
                    if (g.type < kMaxType) {
                        showType_[g.type] = true;
                        showRegions_ = true;
                        Apply(ctx);
                    }
                    ctx.scene->SetVisible(r.value, true);
                    ctx.selection->Select(r.value);
                    ctx.frameEntity(r.value);
                }
            }
            if (VanGui::IsItemHovered())
                VanGui::SetTooltip("Add a new zone of this type at the camera\n"
                                  "target. Delete key removes a selected zone.\n"
                                  "Ctrl+S rebuilds the master file.");
            VanGui::SameLine();
            std::snprintf(label, sizeof(label), "%s (%zu)##locg%u",
                          g.label, ents.size(), g.type);
            if (VanGui::TreeNode(label)) {
                for (size_t i = 0; i < ents.size(); ++i) {
                    SceneEntity* e = ents[i];
                    const glm::vec3 p = e->Position();
                    std::snprintf(label, sizeof(label),
                                  "#%zu  (%.0f, %.0f)%s##loc%u_%zu",
                                  i + 1, p.x, p.y, e->dirty ? " *" : "",
                                  g.type, i);
                    if (VanGui::Selectable(label,
                                          ctx.selection->IsSelected(e->id))) {
                        // Make the zone visible, select it, fly to it.
                        if (g.type < kMaxType && !showType_[g.type]) {
                            showType_[g.type] = true;
                            showRegions_ = true;
                            Apply(ctx);
                        }
                        ctx.scene->SetVisible(e->id, true);
                        ctx.selection->Select(e->id);
                        ctx.frameEntity(e->id);
                    }
                }
                VanGui::TreePop();
            }
        }
        VanGui::TextDisabled("Type names are evidence-ranked; in-game\n"
                            "verification is the next recon pass.");
    }

    // ── Gameplay vaults (GLOBAL/attributes.bin + gameplay.bin) ───────────────
    const auto& vaults = db.GameplayVaults();
    if (!vaults.empty()) {
        VanGui::Spacing();
        VanGui::SeparatorText("Gameplay vaults");
        VanGui::TextDisabled("Race/speedtrap events, car lot / shop /\n"
                            "safehouse zones, smackable parameters.\n"
                            "Read-only; field editing is in progress.");
        for (const auto& pack : vaults) {
            std::snprintf(label, sizeof(label), "%s (%zu vaults)##vp%X",
                          pack.sourceFile.filename().string().c_str(),
                          pack.vaults.size(), pack.version);
            if (VanGui::TreeNode(label)) {
                for (size_t vi = 0; vi < pack.vaults.size(); ++vi) {
                    const auto& v = pack.vaults[vi];
                    // Highlight the entries the next milestone unlocks.
                    const bool poi =
                        v.name.find("speedtrap") != std::string::npos ||
                        v.name.find("carlot")    != std::string::npos ||
                        v.name.find("customshop")!= std::string::npos ||
                        v.name.find("safehouse") != std::string::npos;
                    if (poi)
                        VanGui::PushStyleColor(VanGuiCol_Text,
                                              VanVec4(0.55f, 0.85f, 1.0f, 1.0f));
                    std::snprintf(label, sizeof(label), "%s##v%zu",
                                  v.name.c_str(), vi);
                    if (VanGui::Selectable(label) && v.hasPos) {
                        // Fly to the event's location.
                        auto& cam = ctx.viewport->Camera();
                        cam.target = v.approxPos + glm::vec3(0, 0, 5.0f);
                        cam.radius = 180.0f;
                        ctx.Status("Flying to " + v.name);
                    }
                    if (poi) VanGui::PopStyleColor();
                    if (VanGui::IsItemHovered()) {
                        if (v.hasPos)
                            VanGui::SetTooltip("%u bytes | %zu strings\n"
                                              "Click: fly to (%.0f, %.0f)",
                                              v.size, v.strings.size(),
                                              v.approxPos.x, v.approxPos.y);
                        else
                            VanGui::SetTooltip("%u bytes | %zu strings",
                                              v.size, v.strings.size());
                    }
                }
                VanGui::TreePop();
            }
        }
    }

    VanGui::Spacing();
    std::snprintf(label, sizeof(label), "Scripts (%zu)##seqs", seqs.size());
    if (VanGui::TreeNode(label)) {
        for (size_t i = 0; i < seqs.size(); ++i) {
            const auto& s = seqs[i];
            // Resolve the 'Ni' name hash to its real sequence name (e.g.
            // "gazebo_seq", "watertower_seq") via the multi-hash dictionary.
            std::snprintf(label, sizeof(label), "%s (%zu B)##seq%zu",
                          HumanName(s.nameHash, "event sequence").c_str(),
                          s.raw.size(), i);
            if (VanGui::TreeNode(label)) {
                if (s.strings.empty()) {
                    VanGui::TextDisabled("(no readable strings)");
                } else {
                    for (const auto& str : s.strings)
                        VanGui::BulletText("%s", str.c_str());
                }
                VanGui::TreePop();
            }
        }
        VanGui::TreePop();
    }
}

} // namespace nfsmw
