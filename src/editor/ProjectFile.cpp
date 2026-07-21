#include "editor/ProjectFile.h"
#include "core/Logger.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <unordered_map>

using json = nlohmann::json;

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// .nfsproj VERSION 2 — a complete session delta.
//
// Version 1 stored only dirty transforms and silently dropped structural
// edits (placed/deleted instances, zones, flags, smackable changes) — a user
// who "saved the project" lost them with a success toast. Version 2
// serialises the full unsaved state:
//
//   adds        — instances with fileOffset==0 (full transform+flags+model)
//   deletes     — on-disk instances flagged deleted
//   transforms  — dirty on-disk entities (scenery / geometry / zones),
//                 with flags for kinds that carry them
//   zone_adds   — full new-region records (type, footprint, extra, outline)
//   zone_deletes— on-disk regions flagged deleted
//   smackables  — per-pack delta vs diskCount: deactivated indices + added
//                 raw 64-byte records (hex)
//
// The delta is always relative to the CURRENT game files: after a successful
// BUN save everything becomes clean and a project save records just the open
// track/sections. Replay order — deletes, adds, transforms/flags, zones,
// smackables — reproduces the session deterministically from that base.
//
// The master path is stored both absolute and relative to the project file;
// load prefers whichever exists (projects survive folder moves).
// ─────────────────────────────────────────────────────────────────────────────

namespace {

std::array<float, 16> MatToArr(const glm::mat4& m) {
    std::array<float, 16> a{};
    std::memcpy(a.data(), glm::value_ptr(m), sizeof(float) * 16);
    return a;
}

glm::mat4 ArrToMat(const std::array<float, 16>& a) {
    glm::mat4 m;
    std::memcpy(glm::value_ptr(m), a.data(), sizeof(float) * 16);
    return m;
}

std::string BytesToHex(const uint8_t* d, size_t n) {
    static const char* k = "0123456789ABCDEF";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s.push_back(k[d[i] >> 4]);
        s.push_back(k[d[i] & 15]);
    }
    return s;
}

bool HexToBytes(const std::string& s, uint8_t* out, size_t n) {
    if (s.size() != n * 2) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (size_t i = 0; i < n; ++i) {
        const int hi = nib(s[i * 2]), lo = nib(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

const char* KindName(EntityKind k) {
    switch (k) {
        case EntityKind::SceneryInstance: return "scenery";
        case EntityKind::GeometryObject:  return "geometry";
        case EntityKind::TriggerRegion:   return "zone";
        default:                          return "other";
    }
}

} // namespace

Result<void> ProjectFile::Save(const Scene& scene, const std::filesystem::path& path) {
    json j;
    j["version"] = kVersion;
    const auto& master = scene.Database().MasterPath();
    j["master"] = master.string();
    {
        std::error_code ec;
        auto rel = std::filesystem::relative(master, path.parent_path(), ec);
        if (!ec && !rel.empty()) j["master_rel"] = rel.generic_string();
    }

    json sections = json::array();
    for (const auto& [num, sec] : scene.Database().LoadedSections())
        sections.push_back(num);
    j["sections"] = sections;

    json adds = json::array(), deletes = json::array(), edits = json::array();

    // ── Instances: structural delta + dirty transforms/flags ────────────────
    for (const auto& [num, sec] : scene.Database().LoadedSections()) {
        for (size_t ci = 0; ci < sec.sceneries.size(); ++ci) {
            const auto& sc = sec.sceneries[ci];
            for (size_t ei = 0; ei < sc.instances.size(); ++ei) {
                const auto& inst = sc.instances[ei];
                if (inst.fileOffset == 0 && !inst.deleted) {
                    // Editor-added instance: serialise it whole.
                    const SceneryInfo* info =
                        inst.infoIndex < sc.infos.size()
                            ? &sc.infos[inst.infoIndex] : nullptr;
                    json a;
                    a["section"]   = num;
                    a["container"] = ci;
                    a["model"]     = info ? info->modelHash[0] : 0u;
                    a["name"]      = info ? info->name : std::string();
                    a["transform"] = MatToArr(inst.Transform());
                    a["flagsA"]    = inst.flagsA;
                    a["flagsB"]    = inst.flagsB;
                    adds.push_back(std::move(a));
                } else if (inst.fileOffset != 0 && inst.deleted) {
                    json d;
                    d["kind"]      = "scenery";
                    d["section"]   = num;
                    d["container"] = ci;
                    d["element"]   = ei;
                    deletes.push_back(std::move(d));
                }
            }
        }
    }

    // ── Dirty on-disk entities (transform + flags) ──────────────────────────
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (!e || !e->dirty) continue;
        if (e->kind == EntityKind::SceneryInstance) {
            // Added instances are fully covered by `adds`.
            const auto secIt = scene.Database().LoadedSections().find(e->sectionNumber);
            if (secIt != scene.Database().LoadedSections().end() &&
                e->containerIndex < secIt->second.sceneries.size()) {
                const auto& sc = secIt->second.sceneries[e->containerIndex];
                if (e->elementIndex < sc.instances.size() &&
                    sc.instances[e->elementIndex].fileOffset == 0)
                    continue;
            }
        }
        if (e->kind == EntityKind::TriggerRegion) {
            // Added zones are fully covered by `zone_adds`.
            const auto& regions = scene.Database().TriggerRegions().regions;
            if (e->elementIndex < regions.size() &&
                regions[e->elementIndex].fileOffset == 0)
                continue;
        }
        json edit;
        edit["kind"]      = KindName(e->kind);
        edit["section"]   = e->sectionNumber;
        edit["container"] = e->containerIndex;
        edit["element"]   = e->elementIndex;
        edit["name"]      = e->name;
        edit["transform"] = MatToArr(e->transform);
        if (e->kind == EntityKind::SceneryInstance ||
            e->kind == EntityKind::GeometryObject) {
            edit["flagsA"] = e->flagsA;
            edit["flagsB"] = e->flagsB;
        }
        edits.push_back(std::move(edit));
    }

    // ── Zones: structural delta ─────────────────────────────────────────────
    json zoneAdds = json::array(), zoneDeletes = json::array();
    {
        const auto& regions = scene.Database().TriggerRegions().regions;
        for (size_t i = 0; i < regions.size(); ++i) {
            const auto& r = regions[i];
            if (r.fileOffset == 0 && !r.deleted) {
                json z;
                z["type"]   = r.type;
                z["center"] = { r.center.x, r.center.y };
                z["dir"]    = { r.dir.x, r.dir.y };
                z["radius"] = r.radius;
                z["flagA"]  = r.flagA;
                z["flagB"]  = r.flagB;
                z["bbMin"]  = { r.bbMin.x, r.bbMin.y };
                z["bbMax"]  = { r.bbMax.x, r.bbMax.y };
                z["extra"]  = BytesToHex(r.extra.data(), r.extra.size());
                json outline = json::array();
                for (const auto& v : r.outline) outline.push_back({ v.x, v.y });
                z["outline"] = std::move(outline);
                zoneAdds.push_back(std::move(z));
            } else if (r.fileOffset != 0 && r.deleted) {
                zoneDeletes.push_back(i);
            }
        }
    }

    // ── Smackable delta (vs on-disk diskCount split) ────────────────────────
    json smack = json::array();
    for (const auto& [num, sec] : scene.Database().LoadedSections()) {
        for (size_t pi = 0; pi < sec.smackables.size(); ++pi) {
            const auto& sp = sec.smackables[pi];
            json deact = json::array(), added = json::array();
            for (size_t i = 0; i < sp.records.size(); ++i) {
                const auto& r = sp.records[i];
                if (i < sp.diskCount) {
                    if (r.deleted) deact.push_back(i);
                } else if (!r.deleted) {
                    added.push_back(BytesToHex(r.raw.data(), r.raw.size()));
                }
            }
            if (!deact.empty() || !added.empty()) {
                json s;
                s["section"]     = num;
                s["pack"]        = pi;
                s["deactivated"] = std::move(deact);
                s["added"]       = std::move(added);
                smack.push_back(std::move(s));
            }
        }
    }

    j["adds"]         = std::move(adds);
    j["deletes"]      = std::move(deletes);
    j["edits"]        = std::move(edits);
    j["zone_adds"]    = std::move(zoneAdds);
    j["zone_deletes"] = std::move(zoneDeletes);
    j["smackables"]   = std::move(smack);

    std::ofstream f(path);
    if (!f) return Result<void>::Err("Cannot create " + path.string());
    f << j.dump(2);
    if (!f) return Result<void>::Err("Write error: " + path.string());

    LOG_INFO("ProjectFile: saved {} ({} adds, {} deletes, {} edits, "
             "{} zone adds, {} zone deletes, {} smackable deltas)",
             path.string(), j["adds"].size(), j["deletes"].size(),
             j["edits"].size(), j["zone_adds"].size(),
             j["zone_deletes"].size(), j["smackables"].size());
    return Result<void>::Ok();
}

Result<void> ProjectFile::Load(Scene& scene, const std::filesystem::path& path) {
    std::ifstream f(path);
    if (!f) return Result<void>::Err("Cannot open " + path.string());

    json j;
    try {
        f >> j;
    } catch (const json::exception& e) {
        return Result<void>::Err(std::string("JSON parse error: ") + e.what());
    }

    const int fileVer = j.value("version", 0);
    if (fileVer > kVersion)
        return Result<void>::Err("Project file is from a newer editor version");
    if (fileVer < kVersion)
        LOG_WARN("ProjectFile: version {} project — older format; transform "
                 "edits load, structural edits were not recorded by that "
                 "version", fileVer);

    // Resolve the master path: relative-to-project first, then absolute.
    std::filesystem::path master;
    {
        const std::string rel = j.value("master_rel", "");
        if (!rel.empty()) {
            auto cand = path.parent_path() / rel;
            std::error_code ec;
            if (std::filesystem::exists(cand, ec)) master = cand;
        }
        if (master.empty()) {
            const std::string abs = j.value("master", "");
            if (abs.empty())
                return Result<void>::Err("Project file has no master path");
            master = abs;
        }
    }

    if (auto r = scene.LoadMaster(master.string()); !r)
        return Result<void>::Err(r.error);

    for (const auto& s : j.value("sections", json::array())) {
        uint32_t num = s.get<uint32_t>();
        if (auto r = scene.LoadSection(num); !r)
            LOG_WARN("ProjectFile: failed to load section {}: {}", num, r.error);
    }

    // Entity index for on-disk targets: (kind, section, container, element).
    struct EditKey {
        EntityKind kind;
        uint32_t   section;
        size_t     container;
        size_t     element;
        bool operator==(const EditKey& o) const {
            return kind == o.kind && section == o.section &&
                   container == o.container && element == o.element;
        }
    };
    struct EditKeyHash {
        size_t operator()(const EditKey& k) const {
            size_t h = std::hash<int>()((int)k.kind);
            h ^= std::hash<uint32_t>()(k.section) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<size_t>()(k.container) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<size_t>()(k.element)   + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };
    auto buildIndex = [&scene]() {
        std::unordered_map<EditKey, ObjectID, EditKeyHash> idx;
        idx.reserve(scene.EntityOrder().size());
        for (ObjectID id : scene.EntityOrder()) {
            const auto* e = scene.Find(id);
            if (!e) continue;
            idx[{ e->kind, e->sectionNumber, e->containerIndex,
                  e->elementIndex }] = id;
        }
        return idx;
    };
    auto kindFromName = [](const std::string& s) {
        if (s == "scenery")  return EntityKind::SceneryInstance;
        if (s == "zone")     return EntityKind::TriggerRegion;
        return EntityKind::GeometryObject;
    };

    size_t applied = 0, failed = 0;

    // 1) Deletes (indices refer to on-disk slots — do these first).
    {
        auto idx = buildIndex();
        for (const auto& d : j.value("deletes", json::array())) {
            EditKey k{ kindFromName(d.value("kind", "scenery")),
                       d.value("section", 0u),
                       d.value("container", size_t(0)),
                       d.value("element", size_t(0)) };
            auto it = idx.find(k);
            if (it != idx.end() && scene.DeleteInstance(it->second)) ++applied;
            else ++failed;
        }
        for (const auto& z : j.value("zone_deletes", json::array())) {
            const size_t ei = z.get<size_t>();
            auto it = idx.find({ EntityKind::TriggerRegion, 0u, 0u, ei });
            if (it != idx.end() && scene.DeleteRegion(it->second)) ++applied;
            else ++failed;
        }
    }

    // 2) Instance adds (deterministic replay into the recorded container).
    for (const auto& a : j.value("adds", json::array())) {
        auto r = scene.PlaceInstanceExact(
            a.value("section", 0u), a.value("container", size_t(0)),
            a.value("model", 0u), a.value("name", std::string()),
            ArrToMat(a.value("transform", std::array<float, 16>{})),
            a.value("flagsA", 0u), a.value("flagsB", 0u));
        if (r) ++applied; else { ++failed;
            LOG_WARN("ProjectFile: add replay failed: {}", r.error); }
    }

    // 3) Transform/flag edits on on-disk entities.
    {
        auto idx = buildIndex();
        for (const auto& edit : j.value("edits", json::array())) {
            EditKey k{ kindFromName(edit.value("kind", "geometry")),
                       edit.value("section", 0u),
                       edit.value("container", size_t(0)),
                       edit.value("element", size_t(0)) };
            auto it = idx.find(k);
            if (it == idx.end()) { ++failed; continue; }
            scene.ApplyTransform(it->second,
                                 ArrToMat(edit.value("transform",
                                                     std::array<float, 16>{})));
            if (edit.contains("flagsA"))
                scene.SetFlags(it->second, edit.value("flagsA", 0u),
                               edit.value("flagsB", 0u));
            ++applied;
        }
    }

    // 4) Zone adds.
    for (const auto& z : j.value("zone_adds", json::array())) {
        TriggerRegion r;
        r.type   = z.value("type", 0u);
        auto c   = z.value("center", std::vector<float>{ 0, 0 });
        auto dr  = z.value("dir", std::vector<float>{ 1, 0 });
        auto bmn = z.value("bbMin", std::vector<float>{ 0, 0 });
        auto bmx = z.value("bbMax", std::vector<float>{ 0, 0 });
        if (c.size() == 2)   r.center = { c[0], c[1] };
        if (dr.size() == 2)  r.dir    = { dr[0], dr[1] };
        if (bmn.size() == 2) r.bbMin  = { bmn[0], bmn[1] };
        if (bmx.size() == 2) r.bbMax  = { bmx[0], bmx[1] };
        r.radius = z.value("radius", 0.0f);
        r.flagA  = z.value("flagA", 0u);
        r.flagB  = z.value("flagB", 0u);
        (void)HexToBytes(z.value("extra", std::string()),
                         r.extra.data(), r.extra.size());
        for (const auto& v : z.value("outline", json::array()))
            if (v.is_array() && v.size() == 2)
                r.outline.push_back({ v[0].get<float>(), v[1].get<float>() });
        if (scene.AddRegionFull(r)) ++applied; else ++failed;
    }

    // 5) Smackable deltas.
    for (const auto& s : j.value("smackables", json::array())) {
        const uint32_t num = s.value("section", 0u);
        const size_t   pi  = s.value("pack", size_t(0));
        auto secIt = scene.Database().LoadedSections().find(num);
        if (secIt == scene.Database().LoadedSections().end() ||
            pi >= secIt->second.smackables.size()) { ++failed; continue; }
        auto& sp = secIt->second.smackables[pi];
        for (const auto& di : s.value("deactivated", json::array())) {
            const size_t i = di.get<size_t>();
            if (i < sp.records.size()) {
                sp.records[i].deleted = true;
                sp.structureDirty = true;
            }
        }
        for (const auto& hx : s.value("added", json::array())) {
            SmackableRecord rec;
            if (HexToBytes(hx.get<std::string>(), rec.raw.data(),
                           rec.raw.size())) {
                sp.records.push_back(rec);
                sp.structureDirty = true;
            }
        }
        ++applied;
    }

    LOG_INFO("ProjectFile: loaded {} ({} ops applied, {} failed)",
             path.string(), applied, failed);
    if (failed)
        return Result<void>::Err(std::to_string(failed) +
                                 " project operation(s) no longer match the "
                                 "game files (saved BUNs changed?) - the rest "
                                 "were applied");
    return Result<void>::Ok();
}

} // namespace nfsmw
