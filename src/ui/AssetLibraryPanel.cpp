#include "ui/AssetLibraryPanel.h"
#include "core/StringUtil.h"
#include <vangui.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace nfsmw {

void AssetLibraryPanel::RebuildCache(EditorContext& ctx) {
    entries_.clear();
    std::unordered_map<uint32_t, size_t> byHash;   // hash -> entries_ index

    // Every unique model across all loaded sections.
    for (const auto& [num, sec] : ctx.scene->Database().LoadedSections()) {
        for (const auto& sl : sec.solidLists) {
            for (const auto& obj : sl.objects) {
                if (obj.meshes.empty()) continue;
                if (byHash.count(obj.nameHash)) continue;
                Entry e;
                e.hash   = obj.nameHash;
                e.name   = obj.name;
                e.tris   = obj.TriCount();
                e.meshes = obj.meshes.size();
                byHash[obj.nameHash] = entries_.size();
                entries_.push_back(std::move(e));
            }
        }
    }

    // Usage counts + a representative entity for select/frame.
    ctx.scene->ForEach([&](SceneEntity& e) {
        auto it = byHash.find(e.hash);
        if (it == byHash.end()) return;
        Entry& entry = entries_[it->second];
        ++entry.uses;
        if (entry.firstUse == kInvalidID) entry.firstUse = e.id;
    });

    std::sort(entries_.begin(), entries_.end(),
              [](const Entry& a, const Entry& b) { return a.name < b.name; });
}

void AssetLibraryPanel::DrawContents(EditorContext& ctx, float height) {
    // Rebuild when the world changes size (sections loaded/unloaded).
    const size_t count = ctx.scene->EntityOrder().size();
    if (count != cachedEntityCount_ && !ctx.IsLoading()) {
        cachedEntityCount_ = count;
        RebuildCache(ctx);
        filterDirty_ = true;
    }

    if (entries_.empty()) {
        VanGui::TextDisabled(ctx.IsLoading() ? "Indexing models..."
                                            : "No models loaded.");
        return;
    }

    VanGui::SetNextItemWidth(-1);
    if (VanGui::InputTextWithHint("##assetfilter", "search models...",
                                  filter_, sizeof(filter_))) {
        filterDirty_ = true;
    }

    if (!VanGui::BeginChild("##assets", VanVec2(0, height), VanGuiChildFlags_Borders)) {
        VanGui::EndChild();
        return;
    }

    // Issue #19: filtered view + clipper (the library holds ~20k models).
    // Rebuilt only when entries_ or the filter text changed, not every frame.
    if (filterDirty_ || lastFilter_ != filter_) {
        filtered_.clear();
        filtered_.reserve(entries_.size());
        for (const auto& e : entries_)
            if (ContainsCI(e.name, filter_))
                filtered_.push_back(&e);
        lastFilter_ = filter_;
        filterDirty_ = false;
    }
    std::vector<const Entry*>& filtered = filtered_;

    // Rows with preview images. Thumbnails render lazily (a few per frame),
    // and only for rows the clipper actually shows, so scrolling a 20k-model
    // library stays smooth while previews fill in.
    const float kThumb = 44.0f;
    const float rowH   = kThumb + VanGui::GetStyle().ItemSpacing.y;

    VanGuiListClipper clipper;
    clipper.Begin((int)filtered.size(), rowH);
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const Entry* e = filtered[i];
            VanGui::PushID((int)e->hash);

            const uint32_t tex = ctx.thumbnailFor ? ctx.thumbnailFor(e->hash) : 0;

            // Row background selectable first; overlapping widgets (the [+]
            // button) are submitted after and take input priority.
            const VanVec2 rowMin = VanGui::GetCursorScreenPos();
            const float  rowW   = VanGui::GetContentRegionAvail().x;
            if (VanGui::Selectable("##row", false,
                                  VanGuiSelectableFlags_AllowOverlap,
                                  VanVec2(0, kThumb))) {
                if (e->firstUse != kInvalidID) {
                    ctx.selection->Select(e->firstUse);
                    ctx.frameEntity(e->firstUse);   // snap the camera
                }
            }
            if (VanGui::IsItemHovered())
                VanGui::SetTooltip("%s\n%zu meshes | %zu tris | "
                                  "%zu placement%s\nClick: select + fly to it | "
                                  "[+]: place a copy at the camera target",
                                  e->name.c_str(), e->meshes, e->tris,
                                  e->uses, e->uses == 1 ? "" : "s");

            // Preview image (or placeholder) + name, drawn over the row.
            VanDrawList* dl = VanGui::GetWindowDrawList();
            const VanVec2 imgMax(rowMin.x + kThumb, rowMin.y + kThumb);
            if (tex) {
                dl->AddImage((VanTextureID)(intptr_t)tex, rowMin, imgMax);
            } else {
                dl->AddRectFilled(rowMin, imgMax, VAN_COL32(50, 50, 60, 255), 3.0f);
                dl->AddText(VanVec2(rowMin.x + kThumb * 0.32f,
                                   rowMin.y + kThumb * 0.30f),
                            VAN_COL32(120, 120, 135, 255), "...");
            }
            dl->AddText(VanVec2(rowMin.x + kThumb + 8.0f,
                               rowMin.y + (kThumb - VanGui::GetTextLineHeight()) * 0.5f),
                        VanGui::GetColorU32(VanGuiCol_Text), e->name.c_str());

            char uses[16];
            std::snprintf(uses, sizeof(uses), "%zux", e->uses);
            dl->AddText(VanVec2(rowMin.x + rowW - 64.0f,
                               rowMin.y + (kThumb - VanGui::GetTextLineHeight()) * 0.5f),
                        VanGui::GetColorU32(VanGuiCol_TextDisabled), uses);

            // [+] place button, overlapping the row's right edge.
            VanGui::SetCursorScreenPos(VanVec2(
                rowMin.x + rowW - 28.0f,
                rowMin.y + (kThumb - VanGui::GetFrameHeight()) * 0.5f + 2.0f));
            if (VanGui::SmallButton("+")) {
                if (ctx.placeModel) ctx.placeModel(e->hash, e->name);
            }
            if (VanGui::IsItemHovered())
                VanGui::SetTooltip("Place a copy at the camera target");
            // Re-anchor the cursor at the row bottom and submit a zero-size
            // item: keeps the clipper pitch exact and satisfies VanGui's
            // "submit an item after SetCursorPos" rule (no boundary assert).
            VanGui::SetCursorScreenPos(VanVec2(rowMin.x, rowMin.y + kThumb));
            VanGui::Dummy(VanVec2(0.0f, 0.0f));
            VanGui::PopID();
        }
    }
    clipper.End();
    VanGui::EndChild();
    VanGui::TextDisabled("%zu unique models", filtered.size());
}

} // namespace nfsmw
