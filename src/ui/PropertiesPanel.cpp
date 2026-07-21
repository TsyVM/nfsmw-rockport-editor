#include "ui/PropertiesPanel.h"
#include "core/StringHash.h"
#include "core/FxAttributes.h"
#include "core/FlagReference.h"
#include <vangui.h>
#include <cstdio>
#include <cmath>

namespace nfsmw {

void PropertiesPanel::DrawContents(EditorContext& ctx) {
    ObjectID primary = ctx.selection->Primary();
    SceneEntity* e = primary ? ctx.scene->Find(primary) : nullptr;

    if (!e) {
        VanGui::TextDisabled("Nothing selected.");
        VanGui::TextDisabled("Left-click an object in the viewport.");
        return;
    }

    // ── Identity ─────────────────────────────────────────────────────────────
    VanGui::Text("%s", e->name.c_str());
    VanGui::TextDisabled("%s | section %u%s",
                        EntityKindName(e->kind), e->sectionNumber,
                        e->dirty ? " | modified" : "");
    if (ctx.selection->Count() > 1)
        VanGui::TextDisabled("(+%zu more selected)", ctx.selection->Count() - 1);

    // ── FX / emitter attribute reference ─────────────────────────────────────
    // Particle emitters (AFX_*_EMITTER) spawn the named fx classes catalogued
    // in attributes.bin; fx-named objects are those classes directly. Surface
    // what the object emits so the world's VFX (birds, smoke stacks, fountains,
    // leaves…) is legible while editing.
    if (IsEmitterName(e->name)) {
        std::string what = DescribeEmitter(e->name);
        VanGui::TextColored(VanVec4(0.40f, 0.80f, 1.00f, 1.0f), "Emitter");
        if (!what.empty()) {
            VanGui::SameLine();
            VanGui::TextDisabled("- %s", what.c_str());
        }
    } else if (FxFamily fam = FxFamilyOfName(e->name); fam != FxFamily::None) {
        std::string desc = DescribeFx(e->name);
        VanGui::TextColored(VanVec4(0.40f, 0.80f, 1.00f, 1.0f), "FX [%s]",
                           FxFamilyLabel(fam));
        if (!desc.empty()) {
            VanGui::SameLine();
            VanGui::TextDisabled("- %s", desc.c_str());
        }
    }
    VanGui::Separator();

    DrawTransform(ctx, *e);
    VanGui::Separator();
    DrawDetails(ctx, *e);
}

void PropertiesPanel::DrawTransform(EditorContext& ctx, SceneEntity& e) {
    if (IsReadOnlyKind(e.kind)) {
        const glm::vec3 p = e.Position();
        VanGui::Text("Position: (%.1f, %.1f, %.1f)", p.x, p.y, p.z);
        VanGui::TextDisabled("Read-only: field-level editing comes after the\n"
                            "layout is verified against in-game behaviour.");
        AABB wb = e.WorldBounds();
        if (wb.Valid())
            VanGui::TextDisabled("Bounds: (%.1f, %.1f, %.1f) .. (%.1f, %.1f, %.1f)",
                                wb.min.x, wb.min.y, wb.min.z,
                                wb.max.x, wb.max.y, wb.max.z);
        return;
    }

    if (e.kind == EntityKind::TriggerRegion) {
        // Zones move (translate-only); the record stores no rotation/scale.
        glm::vec3 pos = e.Position();
        bool changed  = VanGui::DragFloat3("Position", &pos.x, 0.05f);
        bool active   = VanGui::IsItemActivated();
        bool done     = VanGui::IsItemDeactivatedAfterEdit();
        if (active && !editing_) { editing_ = true; editBefore_ = e.transform; }
        if (changed && editing_) {
            glm::mat4 t(1.0f);
            t[3] = glm::vec4(pos, 1.0f);
            ctx.scene->ApplyTransform(e.id, t);
        }
        if (done && editing_) {
            editing_ = false;
            if (e.transform != editBefore_)
                ctx.undo->Push(std::make_unique<TransformCommand>(
                    "Move " + e.name,
                    std::vector<TransformCommand::Entry>{
                        { e.id, editBefore_, e.transform } }),
                    /*execute=*/false);
        }
        VanGui::TextDisabled("Zone: translate-only. The game stores 2D - Z\n"
                            "moves the visualisation, X/Y move the zone.\n"
                            "Ctrl+S patches the master file in place.");
        if (e.dirty && VanGui::SmallButton("Revert to original")) {
            ctx.undo->Push(std::make_unique<TransformCommand>(
                "Revert " + e.name,
                std::vector<TransformCommand::Entry>{
                    { e.id, e.transform, e.originalTransform } }));
        }
        return;
    }

    glm::vec3 pos   = e.Position();
    glm::vec3 euler = e.EulerDegrees();
    glm::vec3 scale = e.Scale();

    bool changed = false;
    changed |= VanGui::DragFloat3("Position", &pos.x, 0.05f);
    bool posActive = VanGui::IsItemActivated();
    bool posDone   = VanGui::IsItemDeactivatedAfterEdit();
    changed |= VanGui::DragFloat3("Rotation", &euler.x, 0.25f);
    bool rotActive = VanGui::IsItemActivated();
    bool rotDone   = VanGui::IsItemDeactivatedAfterEdit();
    changed |= VanGui::DragFloat3("Scale", &scale.x, 0.005f, 0.001f, 1000.0f);
    bool scaleActive = VanGui::IsItemActivated();
    bool scaleDone   = VanGui::IsItemDeactivatedAfterEdit();

    if ((posActive || rotActive || scaleActive) && !editing_) {
        editing_    = true;
        editBefore_ = e.transform;
    }

    if (changed && editing_) {
        glm::mat4 m = SceneEntity::Compose(pos, euler, scale);
        ctx.scene->ApplyTransform(e.id, m);
    }

    if ((posDone || rotDone || scaleDone) && editing_) {
        editing_ = false;
        if (e.transform != editBefore_) {
            ctx.undo->Push(std::make_unique<TransformCommand>(
                "Edit " + e.name,
                std::vector<TransformCommand::Entry>{
                    { e.id, editBefore_, e.transform } }),
                /*execute=*/false);
        }
    }

    if (e.dirty) {
        if (VanGui::SmallButton("Revert to original")) {
            ctx.undo->Push(std::make_unique<TransformCommand>(
                "Revert " + e.name,
                std::vector<TransformCommand::Entry>{
                    { e.id, e.transform, e.originalTransform } }));
        }
    }

    AABB wb = e.WorldBounds();
    if (wb.Valid()) {
        VanGui::TextDisabled("Bounds: (%.1f, %.1f, %.1f) .. (%.1f, %.1f, %.1f)",
                            wb.min.x, wb.min.y, wb.min.z, wb.max.x, wb.max.y, wb.max.z);
    }
}

void PropertiesPanel::DrawDetails(EditorContext& ctx, const SceneEntity& e) {
    auto& db = ctx.scene->Database();

    if (e.kind == EntityKind::TriggerRegion) {
        const auto& regions = db.TriggerRegions().regions;
        if (e.elementIndex >= regions.size()) return;
        const auto& r = regions[e.elementIndex];
        VanGui::Text("Type: %s | radius %.1f m | %zu outline points",
                    TriggerRegionTypeName(r.type).c_str(), r.radius,
                    r.outline.size());
        // Heading is a unit (cos, sin) pair — show it as a compass angle too.
        VanGui::Text("Heading: %.1f deg", glm::degrees(std::atan2(r.dir.y, r.dir.x)));
        if (r.flagA || r.flagB)
            VanGui::TextDisabled("Has type-specific flags set");
        VanGui::TextDisabled("2D region - the game stores no height;\n"
                            "shown at the nearest marker's height.");
        bool extraNonZero = false;
        for (uint8_t b : r.extra) if (b) { extraNonZero = true; break; }
        if (extraNonZero && VanGui::TreeNode("Type-specific payload (16B)")) {
            char buf[64]; char* p = buf;
            for (size_t i = 0; i < r.extra.size(); ++i)
                p += std::snprintf(p, 4, "%02X ", r.extra[i]);
            VanGui::TextUnformatted(buf);
            VanGui::TreePop();
        }
        return;
    }
    if (e.kind == EntityKind::PositionMarker) {
        const auto& markers = db.Markers();
        if (e.elementIndex >= markers.size()) return;
        const auto& m = markers[e.elementIndex];
        const std::string mn = HumanName(m.hash, "");
        if (!mn.empty() && mn != "(unnamed)")
            VanGui::Text("Index: %u | %s", m.index, mn.c_str());
        else
            VanGui::Text("Index: %u", m.index);
        VanGui::Text("Params: A %u  B %u", m.paramA, m.paramB);
        VanGui::TextDisabled("Point marker");
        return;
    }

    auto secIt = db.LoadedSections().find(e.sectionNumber);
    if (secIt == db.LoadedSections().end()) return;
    const auto& sec = secIt->second;

    if (e.kind == EntityKind::GeometryObject) {
        if (e.containerIndex >= sec.solidLists.size()) return;
        const auto& sl = sec.solidLists[e.containerIndex];
        if (e.elementIndex >= sl.objects.size()) return;
        const auto& obj = sl.objects[e.elementIndex];

        VanGui::Text("Meshes: %zu | Tris: %zu | Verts: %zu",
                    obj.meshes.size(), obj.TriCount(), obj.VertexCount());

        // Placement triage: is this geometry copy a duplicate of a scenery
        // placement (or a likely definition phantom)? Cached per selection.
        if (e.id != dupStatId_) {
            auto [n, d] = ctx.scene->SceneryPlacementStats(e.hash, e.Position());
            dupStatId_ = e.id; dupStatCount_ = n; dupStatNearest_ = d;
        }
        if (dupStatCount_ > 0) {
            if (dupStatNearest_ < 2.0f)
                VanGui::TextColored(VanVec4(1, 0.6f, 0.3f, 1),
                    "Scenery also places this model here (x%zu) - likely a duplicate",
                    dupStatCount_);
            else
                VanGui::TextColored(VanVec4(1, 0.82f, 0.45f, 1),
                    "Same model placed by scenery x%zu (nearest %.0f m)%s",
                    dupStatCount_, dupStatNearest_,
                    dupStatCount_ >= 50 ? " - this copy may be a phantom" : "");
        }

        VanGui::Separator();
        VanGui::TextDisabled("Flags (raw — animation / sway / wind bits not yet\n"
                            "mapped; toggle a bit, Ctrl+S, and test in-game).");
        DrawFlagField(ctx, e, "flags", 0);
        VanGui::Separator();

        if (VanGui::TreeNode("Sub-meshes")) {
            for (size_t i = 0; i < obj.meshes.size(); ++i) {
                const auto& m = obj.meshes[i];
                VanGui::BulletText("%zu: %zu tris | tex %s | mat '%s' (%s)%s",
                                  i, m.indices.size() / 3,
                                  HumanName(m.textureHash, "untextured").c_str(),
                                  m.materialName.c_str(), SimSurfaceName(m.surface),
                                  m.indexOutOfRange ? " [BAD INDICES]" : "");
            }
            VanGui::TreePop();
        }
        if (!obj.textureHashes.empty() && VanGui::TreeNode("Textures")) {
            for (uint32_t h : obj.textureHashes)
                VanGui::BulletText("%s", HumanName(h, "texture").c_str());
            VanGui::TreePop();
        }
    } else {
        if (e.containerIndex >= sec.sceneries.size()) return;
        const auto& sc = sec.sceneries[e.containerIndex];
        if (e.elementIndex >= sc.instances.size()) return;
        const auto& inst = sc.instances[e.elementIndex];

        VanGui::Text("Info index: %u", inst.infoIndex);
        VanGui::TextDisabled("Flags (raw — semantics not yet mapped):");
        DrawFlagField(ctx, e, "flagsA", 0);
        DrawFlagField(ctx, e, "flagsB", 1);
        if (const auto* info = sc.InfoFor(inst)) {
            VanGui::Text("Model: %s", info->name.c_str());
            for (int i = 0; i < 3; ++i)
                if (info->modelHash[i])
                    VanGui::TextDisabled("  LOD%d: %s", i,
                        HumanName(info->modelHash[i], "model").c_str());
            const bool resolved =
                ctx.scene->FindGeometryByHash(info->modelHash[0]) != nullptr;
            if (!resolved)
                VanGui::TextColored(VanVec4(1, 0.7f, 0.3f, 1),
                                   "Mesh not in any loaded section\n(shown as box)");
        }
    }
}

void PropertiesPanel::DrawFlagField(EditorContext& ctx, const SceneEntity& e,
                                    const char* label, int which) {
    const bool     scenery = (e.kind == EntityKind::SceneryInstance);
    const uint32_t cur     = (which == 0) ? e.flagsA : e.flagsB;

    // Commit a new value for this field via an undoable command. Reads the
    // entity's *current* flags as the "before" so undo restores them exactly.
    auto apply = [&](uint32_t nv) {
        const uint32_t newA = (which == 0) ? nv : e.flagsA;
        const uint32_t newB = (which == 0) ? e.flagsB : nv;
        if (newA == e.flagsA && newB == e.flagsB) return;
        ctx.undo->Push(std::make_unique<FlagsCommand>(
            std::string("Edit ") + label,
            std::vector<FlagsCommand::Entry>{
                { e.id, e.flagsA, e.flagsB, newA, scenery ? newB : 0u } }));
    };

    VanGui::PushID(which);
    uint32_t v = cur;
    VanGui::SetNextItemWidth(110);
    if (VanGui::InputScalar(label, VanGuiDataType_U32, &v, nullptr, nullptr, "%08X",
                           VanGuiInputTextFlags_CharsHexadecimal |
                           VanGuiInputTextFlags_EnterReturnsTrue))
        apply(v);
    VanGui::SameLine();
    if (VanGui::SmallButton("bits"))
        VanGui::OpenPopup("bitpop");
    if (VanGui::BeginPopup("bitpop")) {
        // 4 rows of 8, MSB (bit 31) top-left.
        for (int bit = 31; bit >= 0; --bit) {
            bool on = (cur >> bit) & 1u;
            char lbl[8];
            std::snprintf(lbl, sizeof lbl, "%02d", bit);
            if (VanGui::Checkbox(lbl, &on))
                apply(on ? (cur | (1u << bit)) : (cur & ~(1u << bit)));
            if (bit % 8 != 0) VanGui::SameLine();
        }
        VanGui::EndPopup();
    }

    VanGui::SameLine();
    VanGui::TextDisabled("(?)");
    if (VanGui::IsItemHovered())
        VanGui::SetTooltip(
            "Meanings below are from correlating every object by model-name\n"
            "category on retail Rockport (MapCLI flagscan), not an authoritative\n"
            "schema. [strong] = near-universal/exclusive, [candidate] = correlated\n"
            "but not exclusive, [reserved] = constant on all retail data.\n"
            "Toggle a bit, Ctrl+S, then observe in-game to confirm a candidate.");

    const FlagField field = !scenery ? FlagField::GeometryFlags
                          : (which == 0) ? FlagField::SceneryFlagsA
                                         : FlagField::SceneryFlagsB;

    auto confColor = [](FlagConfidence c) {
        return c == FlagConfidence::Strong   ? VanVec4(0.55f, 0.90f, 0.55f, 1.0f)
             : c == FlagConfidence::Reserved ? VanVec4(0.65f, 0.65f, 0.65f, 1.0f)
                                             : VanVec4(0.95f, 0.80f, 0.45f, 1.0f);
    };

    const auto known = AllKnownFlags(field);
    if (known.empty()) {
        // SceneryFlagsB: sentinel + per-instance id, not per-bit toggles.
        for (const auto& d : DecodeFlags(field, cur)) {
            VanGui::TextColored(confColor(d.confidence), "    %s", d.label.c_str());
            VanGui::SameLine();
            VanGui::TextDisabled("[%s]", FlagConfidenceTag(d.confidence));
        }
    } else {
        // Each named flag is a checkbox: tick it to ADD that property to the
        // object (e.g. "animated (ANM_)"), untick to remove it. Saved on Ctrl+S.
        uint32_t knownMask = 0;
        for (const auto& k : known) {
            knownMask |= k.mask;
            bool on = (cur & k.mask) == k.mask;
            VanGui::PushID((int)k.mask);
            VanGui::PushStyleColor(VanGuiCol_Text, confColor(k.confidence));
            const bool changed = VanGui::Checkbox(k.label.c_str(), &on);
            VanGui::PopStyleColor();
            VanGui::SameLine();
            VanGui::TextDisabled("[%s]", FlagConfidenceTag(k.confidence));
            VanGui::PopID();
            if (changed) apply(on ? (cur | k.mask) : (cur & ~k.mask));
        }
        const uint32_t unmapped = cur & ~knownMask;
        if (unmapped) {
            int extra = 0;
            for (uint32_t bits = unmapped; bits; bits &= bits - 1) ++extra;
            VanGui::TextDisabled("    + %d unmapped bit%s set  (use 'bits' to edit)",
                                extra, extra == 1 ? "" : "s");
        }
    }
    VanGui::PopID();
}

} // namespace nfsmw
