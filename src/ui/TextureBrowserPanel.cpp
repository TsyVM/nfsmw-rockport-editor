#include "ui/TextureBrowserPanel.h"
#include "ui/FileDialog.h"
#include "core/StringUtil.h"
#include <vangui.h>
#include <algorithm>
#include <fstream>
#include <cstring>
#include <unordered_set>

namespace nfsmw {


void TextureBrowserPanel::RebuildCache(EditorContext& ctx) {
    entries_.clear();
    std::unordered_set<uint32_t> seen;

    auto addPack = [&](TPKBlock& tpk, const std::string& source) {
        for (size_t i = 0; i < tpk.textures.size(); ++i) {
            const auto& t = tpk.textures[i];
            if (!seen.insert(t.nameHash).second) continue;
            Entry e;
            e.hash   = t.nameHash;
            e.name   = t.name;
            e.source = source;
            e.width  = t.width;
            e.height = t.height;
            e.mips   = t.mipmaps;
            e.format = TexFormatName(t.format);
            e.pack   = &tpk;
            e.index  = i;
            entries_.push_back(std::move(e));
        }
    };

    for (auto& tpk : ctx.scene->Database().GlobalTexturePacks())
        addPack(tpk, "GLOBAL/" + tpk.name);
    for (auto& [num, sec] : ctx.scene->Database().LoadedSections())
        for (auto& tpk : sec.texturePacks)
            addPack(tpk, "section " + std::to_string(num));

    std::sort(entries_.begin(), entries_.end(),
              [](const Entry& a, const Entry& b) { return a.name < b.name; });
}

void TextureBrowserPanel::DrawContents(EditorContext& ctx, float height) {
    const size_t count = ctx.textures->Count();
    if (count != cachedCount_ && !ctx.IsLoading()) {
        cachedCount_ = count;
        RebuildCache(ctx);
    }

    if (entries_.empty()) {
        VanGui::TextDisabled(ctx.IsLoading() ? "Indexing textures..."
                                            : "No textures loaded.");
        return;
    }

    VanGui::SetNextItemWidth(-1);
    (void)VanGui::InputTextWithHint("##texfilter", "search textures...",
                                   filter_, sizeof(filter_));

    // ── Preview of the selected texture ──────────────────────────────────────
    const Entry* sel = nullptr;
    for (const auto& e : entries_)
        if (e.hash == selectedHash_) { sel = &e; break; }
    if (sel) {
        uint32_t gl = ctx.textures->FindGL(sel->hash);
        if (gl) {
            const float maxW = VanGui::GetContentRegionAvail().x - 8;
            float w = (float)sel->width, h = (float)sel->height;
            if (w > maxW) { h *= maxW / w; w = maxW; }
            if (h > 160)  { w *= 160 / h; h = 160; }
            VanGui::Image((VanTextureID)(intptr_t)gl, VanVec2(w, h));
        }
        VanGui::TextDisabled("%s  %ux%u %s, %u mips\n%s",
                            sel->name.c_str(), sel->width, sel->height,
                            sel->format, sel->mips, sel->source.c_str());

        // --- Import / Export -------------------------------------------------
        const bool editable = sel->pack && sel->pack->CanEdit();
        Texture& tex = sel->pack->textures[sel->index];

        VanGui::BeginDisabled(!editable);
        if (VanGui::Button("Import DDS...")) {
            TPKBlock* pack = sel->pack;
            const size_t idx = sel->index;
            ctx.fileDialog->Show("Import DDS texture", FileDialog::Mode::Open,
                { ".dds" },
                [&ctx, pack, idx](const std::filesystem::path& p) {
                    Texture& t = pack->textures[idx];
                    auto r = DDSCodec::Import(t, p);
                    if (r) {
                        pack->structureDirty = true;
                        ctx.textures->Replace(t);
                        ctx.Status("Imported over '" + t.name +
                                   "' - Ctrl+S to save into the game files");
                    } else {
                        ctx.Status("Import failed: " + r.error);
                    }
                });
        }
        VanGui::EndDisabled();
        if (!editable && VanGui::IsItemHovered(VanGuiHoveredFlags_AllowWhenDisabled))
            VanGui::SetTooltip("This pack comes from a compressed source file\n"
                              "and cannot be edited in place.");
        VanGui::SameLine();
        if (VanGui::Button("Export DDS...")) {
            TPKBlock* pack = sel->pack;
            const size_t idx = sel->index;
            ctx.fileDialog->Show("Export DDS texture", FileDialog::Mode::Save,
                { ".dds" },
                [&ctx, pack, idx](const std::filesystem::path& p) {
                    Texture& t = pack->textures[idx];
                    std::vector<uint8_t> pixels = t.data;
                    if (pixels.empty() && pack->dataRawAbs &&
                        !pack->sourceFile.empty()) {
                        std::ifstream f(pack->sourceFile, std::ios::binary);
                        if (f) {
                            pixels.resize(t.fileDataSize);
                            f.seekg((std::streamoff)(pack->dataRawAbs +
                                                     t.fileDataOffset));
                            f.read((char*)pixels.data(),
                                   (std::streamsize)pixels.size());
                            if (!f) pixels.clear();
                        }
                    }
                    auto r = DDSCodec::Export(t, pixels, p);
                    ctx.Status(r ? "Exported " + t.name + ".dds"
                                 : "Export failed: " + r.error);
                },
                tex.name + ".dds");
        }
        if (tex.replaced) {
            VanGui::SameLine();
            VanGui::TextColored(VanVec4(1.0f, 0.75f, 0.2f, 1.0f), "modified");
        }
        VanGui::Separator();
    }

    const float listH = height - (sel ? 200.0f : 0.0f);
    if (!VanGui::BeginChild("##texlist", VanVec2(0, std::max(listH, 90.0f)),
                           VanGuiChildFlags_Borders)) {
        VanGui::EndChild();
        return;
    }

    std::vector<const Entry*> filtered;
    filtered.reserve(entries_.size());
    for (const auto& e : entries_)
        if (ContainsCI(e.name, filter_))
            filtered.push_back(&e);

    VanGuiListClipper clipper;
    clipper.Begin((int)filtered.size());
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const Entry* e = filtered[i];
            VanGui::PushID((int)e->hash);
            if (VanGui::Selectable(e->name.c_str(), e->hash == selectedHash_))
                selectedHash_ = e->hash;
            // Hover tooltip: preview + data, so you can read a texture without
            // clicking it.
            if (VanGui::IsItemHovered(VanGuiHoveredFlags_DelayShort)) {
                (void)VanGui::BeginTooltip();
                uint32_t gl = ctx.textures->FindGL(e->hash);
                if (gl) {
                    const float pw = 200.0f;
                    const float aspect = e->height ? (float)e->width / (float)e->height : 1.0f;
                    float w = pw, hh = pw / std::max(aspect, 0.05f);
                    if (hh > 200.0f) { w *= 200.0f / hh; hh = 200.0f; }
                    VanGui::Image((VanTextureID)(intptr_t)gl, VanVec2(w, hh));
                }
                VanGui::Text("%s", e->name.c_str());
                VanGui::TextDisabled("%ux%u  %s  %u mip%s", e->width, e->height,
                                    e->format, e->mips, e->mips == 1 ? "" : "s");
                VanGui::TextDisabled("%s", e->source.c_str());
                VanGui::EndTooltip();
            }
            VanGui::SameLine(VanGui::GetContentRegionAvail().x - 86);
            VanGui::TextDisabled("%ux%u %s", e->width, e->height, e->format);
            VanGui::PopID();
        }
    }
    clipper.End();
    VanGui::EndChild();
    VanGui::TextDisabled("%zu textures", filtered.size());
}

} // namespace nfsmw
