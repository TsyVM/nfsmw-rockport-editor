#include "ui/VaultPanel.h"
#include "editor/Scene.h"
#include "core/AttribSchema.h"
#include "core/StringHash.h"
#include <vangui.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdio>

namespace nfsmw {

namespace {

bool ContainsCI(const std::string& hay, const char* needle) {
    if (!needle || !*needle) return true;
    const size_t nLen = std::strlen(needle);
    auto ciEq = [](unsigned char a, unsigned char b) {
        return std::tolower(a) == std::tolower(b);
    };
    return std::search(hay.begin(), hay.end(),
                       needle, needle + nLen, ciEq) != hay.end();
}

float ReadF32(const std::vector<uint8_t>& raw, uint64_t off, uint32_t elem) {
    float v = 0.0f;
    const size_t byte_off = (size_t)off + elem * 4u;
    if (byte_off + 4 <= raw.size()) std::memcpy(&v, raw.data() + byte_off, 4);
    return v;
}

} // namespace

void VaultPanel::RebuildClassList(EditorContext& ctx) {
    classListDirty_ = false;
    classList_.clear();
    const auto& records = ctx.scene->AttribData().Records();
    for (const auto& rec : records) {
        if (!rec.classHash) continue;
        bool found = false;
        for (const auto& ce : classList_) if (ce.hash == rec.classHash) { found = true; break; }
        if (!found) classList_.push_back({ rec.classHash, HumanName(rec.classHash) });
    }
    std::sort(classList_.begin(), classList_.end(),
              [](const ClassEntry& a, const ClassEntry& b) { return a.name < b.name; });
}

void VaultPanel::DrawContents(EditorContext& ctx, float height) {
    auto& av = ctx.scene->AttribData();
    if (av.Empty()) {
        VanGui::TextWrapped("No attribute vault data loaded.");
        VanGui::TextDisabled("Opened alongside any track (from GLOBAL/attributes.bin).");
        return;
    }

    if (classListDirty_) RebuildClassList(ctx);

    // ── Toolbar ─────────────────────────────────────────────────────────────
    VanGui::SetNextItemWidth(150);
    (void)VanGui::InputTextWithHint("##vsearch", "filter...", filter_, sizeof(filter_));
    VanGui::SameLine();

    // Class combo
    const char* selClass = (classFilter_ == 0) ? "All classes"
                          : classList_[classFilter_ - 1].name.c_str();
    VanGui::SetNextItemWidth(180);
    if (VanGui::BeginCombo("##vclass", selClass)) {
        if (VanGui::Selectable("All classes", classFilter_ == 0)) classFilter_ = 0;
        for (int i = 0; i < (int)classList_.size(); ++i) {
            const bool sel = (classFilter_ == i + 1);
            if (VanGui::Selectable(classList_[i].name.c_str(), sel)) classFilter_ = i + 1;
            if (sel) VanGui::SetItemDefaultFocus();
        }
        VanGui::EndCombo();
    }
    VanGui::SameLine();

    const bool dirty = av.Dirty();
    if (!dirty) VanGui::BeginDisabled();
    if (VanGui::Button("Save", VanVec2(-1, 0)) && ctx.saveAttribs) ctx.saveAttribs();
    if (!dirty) VanGui::EndDisabled();

    const uint32_t filterHash = (classFilter_ > 0) ? classList_[classFilter_ - 1].hash : 0;

    // ── Record count hint ────────────────────────────────────────────────────
    const auto& records = av.Records();
    size_t shown = 0;
    for (const auto& r : records)
        if ((!filterHash || r.classHash == filterHash) && r.classHash)
            ++shown;
    char hint[64];
    std::snprintf(hint, sizeof(hint), "%zu records%s", shown,
                  dirty ? " (unsaved edits)" : "");
    VanGui::TextDisabled("%s", hint);
    VanGui::Separator();

    // ── Table ────────────────────────────────────────────────────────────────
    const float tableH = height - 88.0f;
    constexpr VanGuiTableFlags tFlags =
        VanGuiTableFlags_ScrollY | VanGuiTableFlags_Borders |
        VanGuiTableFlags_RowBg   | VanGuiTableFlags_Resizable |
        VanGuiTableFlags_SizingStretchProp;
    if (!VanGui::BeginTable("##vrecords", 5, tFlags, VanVec2(0, tableH))) return;

    VanGui::TableSetupScrollFreeze(0, 1);
    VanGui::TableSetupColumn("Class",  VanGuiTableColumnFlags_WidthStretch, 0.16f);
    VanGui::TableSetupColumn("Key",    VanGuiTableColumnFlags_WidthStretch, 0.16f);
    VanGui::TableSetupColumn("Field",  VanGuiTableColumnFlags_WidthStretch, 0.18f);
    VanGui::TableSetupColumn("Type",   VanGuiTableColumnFlags_WidthFixed,   60.0f);
    VanGui::TableSetupColumn("Value(s)", VanGuiTableColumnFlags_WidthStretch, 0.30f);
    VanGui::TableHeadersRow();

    const auto& raw = av.Raw();

    VanGuiListClipper clipper;
    // Pre-build filtered indices so clipper knows the true row count
    // (re-built only when filter changes — detect via a hash of filter strings)
    // For simplicity here we use a full-scan approach; 1K-4K records is fast.
    std::vector<size_t> visIdx;
    visIdx.reserve(records.size());
    for (size_t i = 0; i < records.size(); ++i) {
        const auto& rec = records[i];
        if (!rec.classHash) continue;
        if (filterHash && rec.classHash != filterHash) continue;
        if (filter_[0]) {
            const std::string className = HumanName(rec.classHash);
            const std::string keyName   = HumanName(rec.keyHash);
            const std::string fieldName = HumanName(rec.fieldHash);
            if (!ContainsCI(className, filter_) &&
                !ContainsCI(keyName,   filter_) &&
                !ContainsCI(fieldName, filter_)) continue;
        }
        visIdx.push_back(i);
    }

    clipper.Begin((int)visIdx.size());
    while (clipper.Step()) {
        for (int ci = clipper.DisplayStart; ci < clipper.DisplayEnd; ++ci) {
            const size_t i   = visIdx[ci];
            const auto&  rec = records[i];
            VanGui::TableNextRow();
            VanGui::PushID((int)i);

            (void)VanGui::TableSetColumnIndex(0);
            VanGui::TextUnformatted(HumanName(rec.classHash).c_str());

            (void)VanGui::TableSetColumnIndex(1);
            VanGui::TextUnformatted(HumanName(rec.keyHash).c_str());

            (void)VanGui::TableSetColumnIndex(2);
            VanGui::TextUnformatted(HumanName(rec.fieldHash).c_str());

            (void)VanGui::TableSetColumnIndex(3);
            const char* tn = AttribTypeName(rec.typeHash);
            VanGui::TextUnformatted(tn ? tn : "?");

            (void)VanGui::TableSetColumnIndex(4);
            const bool isFloat  = (rec.typeHash == 0x3C16EC5Eu);
            const bool isVec4   = (rec.typeHash == 0x34FDE6BBu);
            const bool isBool   = (rec.typeHash == 0x064BEC37u);
            const bool isUInt32 = (rec.typeHash == 0x939992BBu);
            const bool isInt32  = (rec.typeHash == 0x5763DA41u);
            const bool hasVal   = rec.valueSize > 0 &&
                                  rec.valueOffset + rec.valueSize <= raw.size();

            if (isFloat && rec.count > 0 && rec.valueSize >= 4 && hasVal) {
                for (uint32_t e = 0; e < rec.count && e < 4; ++e) {
                    float v = ReadF32(raw, rec.valueOffset, e);
                    VanGui::PushID((int)e);
                    VanGui::SetNextItemWidth(72.0f);
                    if (VanGui::DragFloat("##fv", &v, 0.0001f, 0.0f, 0.0f, "%.4f"))
                        av.SetFloat(i, e, v);
                    VanGui::PopID();
                    if (e + 1 < rec.count && e + 1 < 4) VanGui::SameLine(0.0f, 4.0f);
                }
            } else if (isVec4 && rec.count == 1 && rec.valueSize >= 16 && hasVal) {
                for (uint32_t e = 0; e < 4; ++e) {
                    float v = ReadF32(raw, rec.valueOffset, e);
                    VanGui::PushID((int)e);
                    VanGui::SetNextItemWidth(62.0f);
                    if (VanGui::DragFloat("##v4", &v, 0.001f, 0.0f, 0.0f, "%.3f"))
                        av.SetFloat(i, e, v);
                    VanGui::PopID();
                    if (e < 3) VanGui::SameLine(0.0f, 4.0f);
                }
            } else if (isBool && rec.count == 1 && hasVal) {
                bool b = raw[(size_t)rec.valueOffset] != 0;
                if (VanGui::Checkbox("##bv", &b))
                    av.SetU32(i, 0, b ? 1u : 0u);
            } else if (isUInt32 && rec.count == 1 && rec.valueSize >= 4 && hasVal) {
                uint32_t uv = 0;
                std::memcpy(&uv, raw.data() + (size_t)rec.valueOffset, 4);
                VanGui::SetNextItemWidth(100.0f);
                if (VanGui::DragScalar("##uv", VanGuiDataType_U32, &uv, 1.0f))
                    av.SetU32(i, 0, uv);
            } else if (isInt32 && rec.count == 1 && rec.valueSize >= 4 && hasVal) {
                int32_t iv = 0;
                std::memcpy(&iv, raw.data() + (size_t)rec.valueOffset, 4);
                VanGui::SetNextItemWidth(100.0f);
                if (VanGui::DragInt("##iv", &iv, 1.0f))
                    av.SetU32(i, 0, (uint32_t)iv);
            } else if (rec.count == 1 && rec.valueSize == 4 && hasVal) {
                uint32_t uv = 0;
                std::memcpy(&uv, raw.data() + (size_t)rec.valueOffset, 4);
                char buf[16]; std::snprintf(buf, sizeof(buf), "%u", uv);
                VanGui::TextUnformatted(buf);
            } else if (rec.count == 0) {
                VanGui::TextDisabled("(schema)");
            } else {
                char buf[24];
                std::snprintf(buf, sizeof(buf), "(%u elem)", rec.count);
                VanGui::TextDisabled("%s", buf);
            }

            VanGui::PopID();
        }
    }
    clipper.End();
    VanGui::EndTable();
}

} // namespace nfsmw
