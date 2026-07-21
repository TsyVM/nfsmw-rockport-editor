#include "ui/EmitterPanel.h"
#include "editor/Scene.h"
#include "core/FxAttributes.h"
#include <vangui.h>
#include <cstring>
#include <cctype>

namespace nfsmw {

namespace {
bool ContainsCI(const std::string& hay, const char* needle) {
    if (!needle || !*needle) return true;
    std::string h = hay, n = needle;
    auto low = [](std::string& s){ for (auto& c : s) c = (char)std::tolower((unsigned char)c); };
    low(h); low(n);
    return h.find(n) != std::string::npos;
}
} // namespace

void EmitterPanel::DrawContents(EditorContext& ctx, float height) {
    auto& ev = ctx.scene->Emitters();
    const auto& emitters = ev.Emitters();
    if (emitters.empty()) {
        VanGui::TextWrapped("No emitter definitions loaded.");
        VanGui::TextDisabled("These come from GLOBAL\\attributes.bin when a game "
                            "directory is open.");
        return;
    }

    // Deferred select request (from the Properties "edit FX" link).
    if (pendingSelectHash_) {
        for (size_t i = 0; i < emitters.size(); ++i)
            if (emitters[i].nameHash == pendingSelectHash_) { selected_ = (int)i; break; }
        pendingSelectHash_ = 0;
    }

    // ── Toolbar: search + save ───────────────────────────────────────────────
    VanGui::SetNextItemWidth(-90);
    (void)VanGui::InputTextWithHint("##fxsearch", "search emitters...", filter_, sizeof(filter_));
    VanGui::SameLine();
    const bool dirty = ev.Dirty();
    if (!dirty) VanGui::BeginDisabled();
    if (VanGui::Button("Save", VanVec2(-1, 0)) && ctx.saveEmitters) ctx.saveEmitters();
    if (!dirty) VanGui::EndDisabled();
    VanGui::TextDisabled("%zu emitters%s", emitters.size(), dirty ? " (unsaved edits)" : "");
    VanGui::Separator();

    const float listH = height * 0.42f;
    if (VanGui::BeginChild("##fxlist", VanVec2(0, listH), VanGuiChildFlags_Borders)) {
        for (size_t i = 0; i < emitters.size(); ++i) {
            const auto& em = emitters[i];
            // This is a MAP editor: show world/map/object emitters only, not
            // vehicle (emcar_*) effects, which belong to a car editor.
            if (em.family == FxFamily::Car) continue;
            if (!ContainsCI(em.name, filter_)) continue;
            char label[160];
            std::snprintf(label, sizeof(label), "%s  [%s]",
                          em.name.c_str(), FxFamilyLabel(em.family));
            if (VanGui::Selectable(label, selected_ == (int)i)) {
                selected_ = (int)i;
                if (ctx.frameEmitter) ctx.frameEmitter(em.name);  // snap camera to placement
            }
        }
    }
    VanGui::EndChild();

    // ── Selected emitter's fields ────────────────────────────────────────────
    if (selected_ < 0 || selected_ >= (int)emitters.size()) {
        VanGui::TextDisabled("Select an emitter to edit its fields.");
        return;
    }
    const auto& em = emitters[selected_];
    VanGui::TextWrapped("%s", em.name.c_str());
    if (std::string d = DescribeFx(em.name); !d.empty()) VanGui::TextDisabled("%s", d.c_str());
    VanGui::Spacing();

    if (VanGui::BeginChild("##fxfields", VanVec2(0, 0), VanGuiChildFlags_Borders)) {
        for (size_t f = 0; f < em.fields.size(); ++f) {
            const auto& fld = em.fields[f];
            VanGui::PushID((int)f);
            VanGui::SetNextItemWidth(-140);
            glm::vec4 v = fld.value;
            bool changed = false;
            switch (fld.type) {
                case EmitterFieldType::Vec4:
                    changed = VanGui::DragFloat4("##v", &v.x, 0.05f);
                    break;
                case EmitterFieldType::Color: {
                    // Stored as D3DCOLOR bytes B,G,R,A -> show as RGBA 0..1.
                    float col[4] = { v.z/255.f, v.y/255.f, v.x/255.f, v.w/255.f };
                    if (VanGui::ColorEdit4("##c", col,
                            VanGuiColorEditFlags_AlphaBar | VanGuiColorEditFlags_Uint8)) {
                        v = { col[2]*255.f, col[1]*255.f, col[0]*255.f, col[3]*255.f };
                        changed = true;
                    }
                    break;
                }
                case EmitterFieldType::Float:
                    changed = VanGui::DragFloat("##f", &v.x, 0.05f);
                    break;
                case EmitterFieldType::Bool: {
                    bool bv = v.x != 0.0f;
                    if (VanGui::Checkbox("##b", &bv)) { v.x = bv ? 1.f : 0.f; changed = true; }
                    break;
                }
                default: { // Int / Enum / Tex
                    int iv = (int)v.x;
                    if (VanGui::InputInt("##i", &iv)) { v.x = (float)iv; changed = true; }
                    break;
                }
            }
            VanGui::SameLine();
            VanGui::Text("%s", fld.name.c_str());
            if (changed) ev.SetField((size_t)selected_, f, v);
            VanGui::PopID();
        }
    }
    VanGui::EndChild();
}

} // namespace nfsmw
