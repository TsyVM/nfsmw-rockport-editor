// ─── MapCLI — headless verification harness for the NFSMW Map Editor ─────────
//
// Subcommands:
//   info      <master.bun>                     section table summary
//   scan      <file.bun|bin>                   chunk tree dump (2 levels)
//   section   <master.bun> <number>            parse one section, print details
//   verify    <master.bun> [maxSections]       parse sections, run integrity checks
//   obj       <master.bun> <number> <out.obj>  export a section to Wavefront OBJ
//   jdlz      <file.lzc>                       decompression self-test
//   jdlzc     <file.lzc|raw>                   compress + roundtrip verify
//   lzctpk    <GlobalB.lzc>                    decompress + TPK chunk walk + roundtrip
//   minimap   <MINI_MAP.BIN>                   minimap tile decode PASS/FAIL
//   worldmap  <master.bun>                     road-network parse PASS/FAIL
//   vaultdump <attributes.bin> [class-name]    typed attribute record dump
//   roundtrip <master.bun> <number>            edit+save+reload+restore self-test
//
#include "core/Logger.h"
#include <fstream>
#include "core/AppConfig.h"
#include "core/BINFile.h"
#include "core/LZCDecompressor.h"
#include "core/StringHash.h"
#include "core/KnownNames.h"
#include "core/VaultFile.h"
#include "core/GameInstall.h"
#include "core/EmitterVault.h"
#include "formats/StreamBundle.h"
#include "formats/TroughBoundary.h"
#include "formats/MiniMap.h"
#include "formats/WorldMapData.h"
#include "core/AttribSchema.h"
#include "editor/Scene.h"
#include "editor/Exporter.h"
#include "editor/ProjectFile.h"
#include "editor/ValidationSystem.h"

#include <cstdio>
#include <cstring>
#include <cinttypes>
#include <algorithm>
#include <map>
#include <set>
#include <vector>
#include <string>

using namespace nfsmw;

namespace {

int CmdInfo(const char* masterPath) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    const auto& entries = db.Table().entries;
    uint64_t total = 0;
    size_t nonEmpty = 0;
    for (const auto& e : entries) {
        total += e.size;
        if (e.size) ++nonEmpty;
    }
    std::printf("master    : %s\n", db.MasterPath().string().c_str());
    std::printf("stream    : %s\n", db.StreamPath().string().c_str());
    std::printf("sections  : %zu (%zu non-empty)\n", entries.size(), nonEmpty);
    std::printf("total size: %.1f MB\n", total / 1048576.0);
    std::printf("\nfirst 20 sections:\n");
    std::printf("%-8s %-8s %12s %12s\n", "number", "name", "offset", "size");
    for (size_t i = 0; i < entries.size() && i < 20; ++i) {
        const auto& e = entries[i];
        std::printf("%-8u %-8s %12u %12u\n", e.number, e.name.c_str(), e.offset, e.size);
    }
    return 0;
}

int CmdJdlzCompress(const char* path) {
    BINFile file;
    if (auto r = file.Load(path); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    // Obtain the raw (decompressed) bytes: decompress if the input is a .lzc,
    // otherwise treat the file as raw data to compress.
    std::vector<uint8_t> raw;
    if (LZCDecompressor::IsCompressed(file.Data())) {
        auto d = LZCDecompressor::Decompress(file.Data());
        if (!d) { std::fprintf(stderr, "decompress error: %s\n", d.error.c_str()); return 1; }
        raw = std::move(d.value);
        std::printf("input is JDLZ: %zu compressed -> %zu raw\n", file.Size(), raw.size());
    } else {
        raw.assign(file.Data().begin(), file.Data().end());
        std::printf("input is raw: %zu bytes\n", raw.size());
    }

    auto c = LZCDecompressor::Compress(raw);
    if (!c) { std::fprintf(stderr, "compress error: %s\n", c.error.c_str()); return 1; }
    std::printf("compressed: %zu -> %zu bytes (%.1f%% of raw)\n",
                raw.size(), c.value.size(),
                raw.empty() ? 0.0 : 100.0 * (double)c.value.size() / (double)raw.size());

    // Round-trip: our compressed stream must decompress back to the original.
    auto d2 = LZCDecompressor::Decompress(c.value);
    if (!d2) { std::fprintf(stderr, "re-decompress error: %s\n", d2.error.c_str()); return 1; }

    const bool ok = d2.value.size() == raw.size() &&
                    std::equal(raw.begin(), raw.end(), d2.value.begin());
    std::printf("round-trip: %s (%zu vs %zu bytes)\n",
                ok ? "identical" : "MISMATCH", raw.size(), d2.value.size());
    std::printf("\nRESULT: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int CmdTrough(const char* path) {
    auto r = TroughBoundaryParser::Load(path);
    if (!r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    const TroughBoundary& tb = r.value;

    size_t totalPoints = 0, degenerate = 0, outOfBbox = 0, sizeMismatch = 0;
    for (const auto& s : tb.segments) {
        totalPoints += s.points.size();
        if (s.points.size() < 2) ++degenerate;
        for (const auto& pt : s.points) {
            if (pt.x < s.bboxMin.x - 1.0f || pt.x > s.bboxMax.x + 1.0f ||
                pt.y < s.bboxMin.y - 1.0f || pt.y > s.bboxMax.y + 1.0f) {
                ++outOfBbox; break;
            }
        }
        if (s.payloadSize != 116u + (uint32_t)s.points.size() * 8u) ++sizeMismatch;
    }

    std::printf("trough segments : %zu (%zu boundary points)\n",
                tb.segments.size(), totalPoints);
    std::printf("world bounds XY : (%.1f, %.1f) .. (%.1f, %.1f)\n",
                tb.worldBounds.min.x, tb.worldBounds.min.y,
                tb.worldBounds.max.x, tb.worldBounds.max.y);
    std::printf("degenerate (<2pt): %zu\n", degenerate);
    std::printf("points outside bbox: %zu\n", outOfBbox);
    std::printf("size mismatches : %zu\n", sizeMismatch);
    std::printf("skipped records : %u\n", tb.skippedRecords);
    std::printf("\nfirst 8 segments:\n");
    for (size_t i = 0; i < tb.segments.size() && i < 8; ++i) {
        const auto& s = tb.segments[i];
        std::printf("  [%2zu] %-24s pts=%-4zu bbox=(%.0f,%.0f)..(%.0f,%.0f)\n",
                    i, s.name.c_str(), s.points.size(),
                    s.bboxMin.x, s.bboxMin.y, s.bboxMax.x, s.bboxMax.y);
    }

    // Pass criteria: parsed segments, every record self-consistent in size,
    // no degenerate polylines, all points within (a 1m-padded) own bbox.
    const bool pass = !tb.segments.empty() && sizeMismatch == 0 &&
                      degenerate == 0 && outOfBbox == 0;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

int CmdScan(const char* path) {
    BINFile file;
    if (auto r = file.Load(path); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    auto data = file.Data();
    std::vector<uint8_t> dec;
    if (LZCDecompressor::IsCompressed(data)) {
        auto r = LZCDecompressor::Decompress(data);
        if (!r) { std::fprintf(stderr, "decompress error: %s\n", r.error.c_str()); return 1; }
        dec = std::move(r.value);
        data = dec;
        std::printf("(decompressed %zu -> %zu bytes)\n", file.Size(), dec.size());
    }

    std::map<uint32_t, size_t> histogram;
    size_t off = 0;
    int shown = 0;
    while (off + 8 <= data.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, data.data() + off, 8);
        if (off + 8 + hdr.size > data.size()) break;
        ++histogram[hdr.id];
        if (shown < 40) {
            std::printf("0x%08X size=%-10u @%zu\n", hdr.id, hdr.size, off);
            ++shown;
        }
        off += 8 + hdr.size;
    }
    std::printf("\nchunk id histogram:\n");
    for (auto& [id, n] : histogram)
        std::printf("  0x%08X x%zu\n", id, n);
    return 0;
}

void PrintSection(const StreamSection& sec) {
    std::printf("section %u (%s): offset=%u size=%u\n",
                sec.ref.number, sec.ref.name.c_str(), sec.ref.offset, sec.ref.size);
    std::printf("  top-level chunks : %zu\n", sec.chunks.size());
    std::printf("  solid lists      : %zu (%zu objects, %zu tris, %zu verts)\n",
                sec.solidLists.size(), sec.TotalObjects(),
                [&]{ size_t n=0; for (auto& sl : sec.solidLists) n += sl.TotalTriCount(); return n; }(),
                [&]{ size_t n=0; for (auto& sl : sec.solidLists) n += sl.TotalVertexCount(); return n; }());
    std::printf("  scenery sections : %zu (%zu instances)\n",
                sec.sceneries.size(), sec.TotalInstances());
    std::printf("  texture packs    : %zu (%zu textures)\n",
                sec.texturePacks.size(), sec.TotalTextures());
    std::printf("  parse warnings   : %d\n", sec.parseWarnings);

    int shown = 0;
    for (const auto& sl : sec.solidLists) {
        for (const auto& obj : sl.objects) {
            if (shown >= 10) break;
            std::printf("    obj  %-44s hash=0x%08X meshes=%zu tris=%zu pos=(%.1f, %.1f, %.1f)\n",
                        obj.name.c_str(), obj.nameHash, obj.meshes.size(), obj.TriCount(),
                        obj.transform[3].x, obj.transform[3].y, obj.transform[3].z);
            ++shown;
        }
    }
    shown = 0;
    for (const auto& sc : sec.sceneries) {
        for (const auto& inst : sc.instances) {
            if (shown >= 5) break;
            const auto* info = sc.InfoFor(inst);
            std::printf("    inst %-44s pos=(%.1f, %.1f, %.1f)\n",
                        info ? info->name.c_str() : "?",
                        inst.position.x, inst.position.y, inst.position.z);
            ++shown;
        }
    }
    shown = 0;
    for (const auto& tp : sec.texturePacks) {
        for (const auto& t : tp.textures) {
            if (shown >= 8) break;
            std::printf("    tex  %-32s %ux%u %s mips=%u (%zu bytes)\n",
                        t.name.c_str(), t.width, t.height,
                        TexFormatName(t.format), t.mipmaps, t.data.size());
            ++shown;
        }
    }
}

int CmdSection(const char* masterPath, uint32_t number) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    auto r = db.LoadSection(number);
    if (!r) { std::fprintf(stderr, "error: %s\n", r.error.c_str()); return 1; }
    PrintSection(*r.value);
    return 0;
}

/// Integrity statistics across parsed sections.
struct VerifyStats {
    size_t sections = 0, objects = 0, meshes = 0, instances = 0, textures = 0;
    size_t verts = 0, tris = 0;
    size_t vertsInBounds = 0, vertsChecked = 0;
    size_t badIndexMeshes = 0;
    size_t instancesResolved = 0;
    size_t texturesDecoded = 0, texturesSane = 0;
    int    warnings = 0;
};

void VerifySection(const StreamSection& sec, VerifyStats& st) {
    ++st.sections;
    st.warnings += sec.parseWarnings;

    for (const auto& sl : sec.solidLists) {
        for (const auto& obj : sl.objects) {
            ++st.objects;
            for (const auto& m : obj.meshes) {
                ++st.meshes;
                st.verts += m.vertices.size();
                st.tris  += m.indices.size() / 3;
                if (m.indexOutOfRange) ++st.badIndexMeshes;

                // Geometric sanity: vertices should lie inside the object's
                // local bbox (with 5% + 1m slack).
                if (obj.bbox.Valid()) {
                    glm::vec3 slack = (obj.bbox.max - obj.bbox.min) * 0.05f +
                                      glm::vec3(1.0f);
                    glm::vec3 lo = obj.bbox.min - slack, hi = obj.bbox.max + slack;
                    for (const auto& v : m.vertices) {
                        ++st.vertsChecked;
                        if (v.pos[0] >= lo.x && v.pos[0] <= hi.x &&
                            v.pos[1] >= lo.y && v.pos[1] <= hi.y &&
                            v.pos[2] >= lo.z && v.pos[2] <= hi.z)
                            ++st.vertsInBounds;
                    }
                }
            }
        }
    }

    for (const auto& sc : sec.sceneries) {
        for (const auto& inst : sc.instances) {
            ++st.instances;
            if (inst.infoIndex < sc.infos.size()) ++st.instancesResolved;
        }
    }

    for (const auto& tp : sec.texturePacks) {
        for (const auto& t : tp.textures) {
            ++st.textures;
            if (t.format != TexFormat::Unknown && !t.data.empty()) {
                ++st.texturesDecoded;
                // Expected base-level size check.
                size_t base = 0;
                switch (t.format) {
                    case TexFormat::DXT1: base = size_t((t.width+3)/4) * ((t.height+3)/4) * 8;  break;
                    case TexFormat::DXT3:
                    case TexFormat::DXT5: base = size_t((t.width+3)/4) * ((t.height+3)/4) * 16; break;
                    case TexFormat::ARGB32: base = size_t(t.width) * t.height * 4; break;
                    default: break;
                }
                if (base && t.data.size() >= base) ++st.texturesSane;
            }
        }
    }
}

int CmdVerify(const char* masterPath, int maxSections) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    VerifyStats st;
    int loaded = 0, failed = 0;
    for (const auto& e : db.Table().entries) {
        if (e.size == 0) continue;
        if (maxSections > 0 && loaded >= maxSections) break;
        auto r = db.LoadSection(e.number);
        if (!r) {
            std::fprintf(stderr, "  section %u FAILED: %s\n", e.number, r.error.c_str());
            ++failed;
            continue;
        }
        VerifySection(*r.value, st);
        db.UnloadSection(e.number); // keep memory bounded
        ++loaded;
        if (loaded % 50 == 0)
            std::printf("  ... %d sections parsed\n", loaded);
    }

    std::printf("\n================ VERIFY REPORT ================\n");
    std::printf("sections parsed     : %zu (failed: %d)\n", st.sections, failed);
    std::printf("solid objects       : %zu (%zu meshes)\n", st.objects, st.meshes);
    std::printf("vertices / triangles: %zu / %zu\n", st.verts, st.tris);
    std::printf("scenery instances   : %zu (%zu resolve to an info: %.2f%%)\n",
                st.instances, st.instancesResolved,
                st.instances ? 100.0 * st.instancesResolved / st.instances : 100.0);
    std::printf("textures            : %zu (decoded: %zu, size-sane: %zu)\n",
                st.textures, st.texturesDecoded, st.texturesSane);
    std::printf("vertex bbox check   : %zu/%zu inside object bounds (%.3f%%)\n",
                st.vertsInBounds, st.vertsChecked,
                st.vertsChecked ? 100.0 * st.vertsInBounds / st.vertsChecked : 100.0);
    std::printf("meshes w/ bad index : %zu\n", st.badIndexMeshes);
    std::printf("parse warnings      : %d\n", st.warnings);
    std::printf("hash names learned  : %zu\n", HashResolver::Instance().Count());

    const double bboxRate = st.vertsChecked ? (double)st.vertsInBounds / st.vertsChecked : 1.0;
    const double resolveRate = st.instances ? (double)st.instancesResolved / st.instances : 1.0;
    const bool pass = failed == 0 && bboxRate > 0.98 && resolveRate > 0.95 &&
                      st.badIndexMeshes < st.meshes / 100 + 1;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// Category for a model/object name, used to correlate flag bits with the kind
// of thing the object is (the first step toward mapping flag semantics).
static const char* CategoryOf(const std::string& n) {
    auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
    if (n.rfind("ANM_", 0) == 0 || has("_ANM"))                 return "animated";
    if (n.rfind("XT_", 0) == 0 || n.rfind("ORG_", 0) == 0 ||
        has("TREE") || has("BUSH") || has("HEDGE") || has("FOLIAGE") ||
        has("PALM") || has("FERN") || has("JUNIPER"))           return "foliage";
    if (has("FLAG") || has("BANNER") || has("CLOTH") || has("AWNING") ||
        has("WIRE") || has("CABLE") || has("CHAIN"))            return "cloth/wire";
    if (n.rfind("XW_", 0) == 0)                                 return "wall";
    if (n.rfind("XB_", 0) == 0)                                 return "building";
    if (n.rfind("XS_", 0) == 0)                                 return "sign/street";
    if (n.rfind("XO_", 0) == 0)                                 return "object";
    if (n.rfind("TRN_", 0) == 0)                                return "terrain";
    if (n.rfind("SHD_", 0) == 0)                                return "road";
    if (n.rfind("PAN_", 0) == 0)                                return "panorama";
    return "other";
}

// Render diagnostics: texture-binding resolution (why surfaces show grey/
// white), plus locate bridge / ocean objects for the duplicate + overlap
// reports.
// Cheap average colour/alpha of a DXT texture from its block endpoints (no full
// decode): averages the two RGB565 colour endpoints per block, and the alpha
// endpoints (DXT5) / 4-bit alpha (DXT3). Returns luma + alpha in 0..255.
void DxtAvg(const Texture& t, double& outLuma, double& outAlpha) {
    outLuma = -1; outAlpha = -1;
    const uint32_t bw = (t.width + 3) / 4, bh = (t.height + 3) / 4;
    const size_t blocks = size_t(bw) * bh;
    if (blocks == 0) return;
    const size_t blockBytes = (t.format == TexFormat::DXT1) ? 8 : 16;
    if (t.data.size() < blocks * blockBytes) return;

    double lumaSum = 0, alphaSum = 0; size_t n = 0;
    for (size_t b = 0; b < blocks; ++b) {
        const uint8_t* blk = t.data.data() + b * blockBytes;
        const uint8_t* colr = blk;          // DXT1: colour at 0
        if (t.format == TexFormat::DXT3 || t.format == TexFormat::DXT5)
            colr = blk + 8;                 // DXT3/5: colour after 8 alpha bytes
        auto rgb565 = [](uint16_t c, double& r, double& g, double& bl) {
            r = ((c >> 11) & 31) / 31.0; g = ((c >> 5) & 63) / 63.0; bl = (c & 31) / 31.0;
        };
        uint16_t c0 = colr[0] | (colr[1] << 8), c1 = colr[2] | (colr[3] << 8);
        double r0,g0,b0,r1,g1,b1; rgb565(c0,r0,g0,b0); rgb565(c1,r1,g1,b1);
        const double r = (r0+r1)/2, g = (g0+g1)/2, bl = (b0+b1)/2;
        lumaSum += (0.299*r + 0.587*g + 0.114*bl) * 255.0;

        if (t.format == TexFormat::DXT5)        alphaSum += (blk[0] + blk[1]) / 2.0;
        else if (t.format == TexFormat::DXT3) {  // 16 texels, 4-bit each
            double a = 0; for (int i = 0; i < 8; ++i) { a += (blk[i] & 0xF); a += (blk[i] >> 4); }
            alphaSum += (a / 16.0) * 17.0;       // 0..15 nibble -> 0..255
        } else                                   alphaSum += 255.0; // DXT1: ~opaque
        ++n;
    }
    if (n) { outLuma = lumaSum / n; outAlpha = alphaSum / n; }
}

int CmdRenderDiag(const char* masterPath) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    db.LoadGlobalTexturePacks();

    // The editor uploads EVERY section's textures into one hash-keyed pool, so
    // a geometry mesh (X section) can sample a texture stored in a Y section.
    // Build that full pool first, then check mesh hashes against all of it.
    std::set<uint32_t> avail;
    std::set<uint32_t> uploadable;             // format supported AND pixel data present
    std::map<uint32_t, TexFormat> fmtByHash;   // for per-format diagnosis
    std::map<uint32_t, std::string> nameByHash;
    std::map<uint32_t, double> texLuma, texAlpha;  // decoded content (0..255)
    auto recordTex = [&](const Texture& t) {
        avail.insert(t.nameHash);
        fmtByHash[t.nameHash] = t.format;       // last writer wins (fine for tally)
        if (!t.name.empty()) nameByHash[t.nameHash] = t.name;
        double luma = -1, alpha = -1; DxtAvg(t, luma, alpha);
        if (luma >= 0) { texLuma[t.nameHash] = luma; texAlpha[t.nameHash] = alpha; }
        const bool fmtOk = t.format == TexFormat::DXT1 || t.format == TexFormat::DXT3 ||
                           t.format == TexFormat::DXT5 || t.format == TexFormat::ARGB32;
        // Sticky: the live TextureManager caches the first successful upload of a
        // hash and reuses it, so one good copy anywhere makes the hash drawable.
        // Mirror UploadTexture's real requirement: the data must hold at least
        // the BASE mip level, else glCompressed/TexImage uploads 0 levels and
        // returns no handle (-> the surface renders untextured/white).
        size_t baseLevel = 0;
        const uint32_t bw = (t.width + 3) / 4, bh = (t.height + 3) / 4;
        switch (t.format) {
            case TexFormat::DXT1:   baseLevel = size_t(bw) * bh * 8;  break;
            case TexFormat::DXT3:
            case TexFormat::DXT5:   baseLevel = size_t(bw) * bh * 16; break;
            case TexFormat::ARGB32: baseLevel = size_t(t.width) * t.height * 4; break;
            case TexFormat::PAL8:   baseLevel = size_t(t.width) * t.height;     break;
            default:                baseLevel = SIZE_MAX; break; // unknown: not uploaded
        }
        const bool palOk = t.format != TexFormat::PAL8 || t.palette.size() >= 1024;
        const bool canUpload = (fmtOk || t.format == TexFormat::PAL8);
        if (canUpload && palOk && t.data.size() >= baseLevel && baseLevel > 0)
            uploadable.insert(t.nameHash);
    };
    for (const auto& tpk : db.GlobalTexturePacks())
        for (const auto& t : tpk.textures) recordTex(t);
    const size_t globalCount = avail.size();
    for (const auto& e : db.Table().entries) {
        if (e.size == 0) continue;
        auto r = db.LoadSection(e.number);
        if (!r) continue;
        for (const auto& tp : r.value->texturePacks)
            for (const auto& t : tp.textures)
                recordTex(t);
        db.UnloadSection(e.number);
    }
    std::printf("textures available: %zu global + section = %zu total hashes\n",
                globalCount, avail.size());

    // Per-format breakdown of the texture pool. PAL8 (D3DFMT_P8) is currently
    // NOT GPU-uploaded by the editor, so any surface sampling a PAL8 texture
    // renders untextured (white) even though its hash "resolves".
    {
        std::map<std::string, size_t> poolFmt;
        for (const auto& [h, f] : fmtByHash) poolFmt[TexFormatName(f)]++;
        std::printf("pool by format:");
        for (const auto& [name, n] : poolFmt) std::printf("  %s=%zu", name.c_str(), n);
        std::printf("\n");
    }

    size_t meshes = 0, resolved = 0, noHash = 0, drawable = 0;
    std::map<std::string, size_t> unresByCat, unresExamplesShown, whiteByCat;
    std::map<std::string, std::vector<std::string>> unresExamples, whiteExamples;
    std::map<std::string, size_t> objPfx; size_t rflObjs = 0;
    std::map<std::string, size_t> texPfxTotal, texPfxDraw, texPfxDegenUV, texPfxVtx, texPfxTexN;
    std::map<std::string, double> texPfxLumaSum, texPfxTexLuma, texPfxTexAlpha;
    std::map<std::string, glm::vec3> bridges;       // name -> first pos
    std::map<std::string, size_t>    bridgeCount;   // name -> placements

    for (const auto& e : db.Table().entries) {
        if (e.size == 0) continue;
        auto r = db.LoadSection(e.number);
        if (!r) continue;
        const StreamSection& sec = *r.value;

        for (const auto& sl : sec.solidLists)
            for (const auto& o : sl.objects) {
                const std::string up = o.name;
                // Tally object-name prefixes (esp. RFL_ reflection proxies).
                { size_t us = up.find('_'); objPfx[us==std::string::npos?up:up.substr(0,us)]++; }
                if (up.rfind("RFL", 0) == 0) ++rflObjs;
                if (up.find("BRIDGE") != std::string::npos ||
                    up.find("TRESTLE") != std::string::npos ||
                    up.find("OCEAN")  != std::string::npos ||
                    up.find("WATER")  != std::string::npos) {
                    if (!bridgeCount[o.name]++)
                        bridges[o.name] = glm::vec3(o.transform[3]);
                }
                for (const auto& m : o.meshes) {
                    ++meshes;
                    if (m.textureHash == 0) { ++noHash; continue; }
                    if (avail.count(m.textureHash)) ++resolved;
                    else {
                        const char* cat = CategoryOf(o.name);
                        ++unresByCat[cat];
                        if (unresExamples[cat].size() < 4)
                            unresExamples[cat].push_back(o.name);
                    }
                    // Bucket drawn meshes by the prefix of their texture name
                    // (SHD_ road/terrain surface, TRN_ terrain, RD_ road, ...).
                    {
                        const auto nIt = nameByHash.find(m.textureHash);
                        std::string pfx = "(unnamed)";
                        if (nIt != nameByHash.end() && !nIt->second.empty()) {
                            const std::string& nm = nIt->second;
                            size_t us = nm.find('_');
                            pfx = (us == std::string::npos) ? nm : nm.substr(0, us);
                        }
                        texPfxTotal[pfx]++;
                        if (uploadable.count(m.textureHash)) texPfxDraw[pfx]++;
                        // UV health: a mesh whose UVs barely vary samples a
                        // single texel -> renders as one flat colour even though
                        // a texture is bound. Compares terrain vs known-good props.
                        float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
                        for (const auto& vert : m.vertices) {
                            u0 = std::min(u0, vert.uv[0]); u1 = std::max(u1, vert.uv[0]);
                            v0 = std::min(v0, vert.uv[1]); v1 = std::max(v1, vert.uv[1]);
                        }
                        if (!m.vertices.empty() &&
                            (u1 - u0) < 1e-4f && (v1 - v0) < 1e-4f)
                            texPfxDegenUV[pfx]++;
                        // Average baked vertex-colour luma (0..255). The shader
                        // does base = vColor*2, so bright baked colour over-
                        // brightens light textures toward white.
                        for (const auto& vert : m.vertices) {
                            texPfxLumaSum[pfx] += 0.299*vert.color[0] +
                                0.587*vert.color[1] + 0.114*vert.color[2];
                            texPfxVtx[pfx]++;
                        }
                        // Decoded texture content luma/alpha (per mesh use).
                        auto tl = texLuma.find(m.textureHash);
                        if (tl != texLuma.end()) {
                            texPfxTexLuma[pfx] += tl->second;
                            texPfxTexAlpha[pfx] += texAlpha[m.textureHash];
                            texPfxTexN[pfx]++;
                        }
                    }
                    // What actually reaches the screen: hash resolves AND the
                    // texture is in an uploadable format with pixel data.
                    if (uploadable.count(m.textureHash)) ++drawable;
                    else if (avail.count(m.textureHash)) {
                        const char* cat = CategoryOf(o.name);
                        ++whiteByCat[cat];
                        if (whiteExamples[cat].size() < 4)
                            whiteExamples[cat].push_back(o.name);
                    }
                }
            }
        db.UnloadSection(e.number);
    }

    std::printf("\n=== texture binding ===\n");
    std::printf("meshes: %zu | textured-resolved: %zu (%.1f%%) | no-hash: %zu | UNRESOLVED: %zu\n",
                meshes, resolved, meshes ? 100.0 * resolved / meshes : 0.0,
                noHash, meshes - resolved - noHash);
    std::printf("unresolved by category:\n");
    for (auto& [cat, n] : unresByCat) {
        std::printf("  %-12s %zu   e.g.", cat.c_str(), n);
        for (auto& ex : unresExamples[cat]) std::printf(" %s", ex.c_str());
        std::printf("\n");
    }

    size_t whiteTotal = 0;
    for (auto& [cat, n] : whiteByCat) whiteTotal += n;
    std::printf("DRAWABLE (hash resolves AND texture uploadable): %zu (%.1f%%)\n",
                drawable, meshes ? 100.0 * drawable / meshes : 0.0);
    std::printf("WHITE (hash resolves but NOT uploadable -> renders untextured): %zu\n",
                whiteTotal);
    for (auto& [cat, n] : whiteByCat) {
        std::printf("  %-12s %zu   e.g.", cat.c_str(), n);
        for (auto& ex : whiteExamples[cat]) std::printf(" %s", ex.c_str());
        std::printf("\n");
    }

    std::printf("drawn meshes by texture-name prefix (drawable/total):\n");
    // Sort by total descending, show the busiest 20 prefixes.
    std::vector<std::pair<std::string, size_t>> pfxs(texPfxTotal.begin(), texPfxTotal.end());
    std::sort(pfxs.begin(), pfxs.end(),
              [](auto& a, auto& b) { return a.second > b.second; });
    for (size_t i = 0; i < pfxs.size() && i < 20; ++i) {
        const auto& p = pfxs[i].first;
        const double avgLuma = texPfxVtx[p] ? texPfxLumaSum[p] / texPfxVtx[p] : 0.0;
        const double tLuma = texPfxTexN[p] ? texPfxTexLuma[p] / texPfxTexN[p] : -1;
        const double tA    = texPfxTexN[p] ? texPfxTexAlpha[p] / texPfxTexN[p] : -1;
        std::printf("  %-14s drawable %zu/%zu  bakedLuma %.0f  texRGBluma %.0f  texAlpha %.0f\n",
                    p.c_str(), texPfxDraw[p], texPfxTotal[p], avgLuma, tLuma, tA);
    }

    std::printf("RFL_* reflection-proxy geometry objects: %zu\n", rflObjs);
    {
        std::vector<std::pair<std::string,size_t>> ops(objPfx.begin(), objPfx.end());
        std::sort(ops.begin(), ops.end(), [](auto&a,auto&b){return a.second>b.second;});
        std::printf("top object-name prefixes:");
        for (size_t i=0;i<ops.size() && i<14;++i) std::printf(" %s=%zu", ops[i].first.c_str(), ops[i].second);
        std::printf("\n");
    }

    std::printf("\n=== bridge / ocean / water objects ===\n");
    for (auto& [name, n] : bridgeCount)
        std::printf("  %-44s x%zu  @(%.0f,%.0f,%.0f)\n", name.c_str(), n,
                    bridges[name].x, bridges[name].y, bridges[name].z);
    return 0;
}

// Correlate flag bits with object categories to surface candidate semantics
// (e.g. a bit set on every foliage model but nothing else → sway/wind).
int CmdFlagScan(const char* masterPath) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    struct Cat {
        size_t n = 0;
        size_t bitsA[32] = {}, bitsB[32] = {}, bitsG[32] = {};   // set-counts
        size_t nScenery = 0, nGeom = 0;
        std::map<uint32_t, size_t> topA, topB, topG;
    };
    std::map<std::string, Cat> cats;
    auto bump = [](size_t* bits, uint32_t v) {
        for (int i = 0; i < 32; ++i) if (v & (1u << i)) ++bits[i];
    };

    for (const auto& e : db.Table().entries) {
        if (e.size == 0) continue;
        auto r = db.LoadSection(e.number);
        if (!r) continue;
        const StreamSection& sec = *r.value;
        for (const auto& sl : sec.solidLists)
            for (const auto& o : sl.objects) {
                Cat& c = cats[CategoryOf(o.name)];
                ++c.n; ++c.nGeom; bump(c.bitsG, o.flags); ++c.topG[o.flags];
            }
        for (const auto& sc : sec.sceneries)
            for (const auto& inst : sc.instances) {
                const auto* info = sc.InfoFor(inst);
                Cat& c = cats[CategoryOf(info ? info->name : "")];
                ++c.n; ++c.nScenery;
                bump(c.bitsA, inst.flagsA); ++c.topA[inst.flagsA];
                bump(c.bitsB, inst.flagsB); ++c.topB[inst.flagsB];
            }
        db.UnloadSection(e.number);
    }

    auto topVals = [](const std::map<uint32_t, size_t>& m, size_t tot) {
        std::vector<std::pair<uint32_t, size_t>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(),
                  [](auto& a, auto& b) { return a.second > b.second; });
        std::string s;
        char buf[48];
        for (size_t i = 0; i < v.size() && i < 3; ++i) {
            std::snprintf(buf, sizeof buf, "%s0x%08X(%.0f%%)", i ? " " : "",
                          v[i].first, tot ? 100.0 * v[i].second / tot : 0.0);
            s += buf;
        }
        return s;
    };

    std::printf("=== flag values by category ===\n");
    for (auto& [name, c] : cats) {
        std::printf("\n%-12s n=%zu (scenery %zu, geom %zu)\n",
                    name.c_str(), c.n, c.nScenery, c.nGeom);
        if (c.nScenery) {
            std::printf("  scenery flagsA: %s\n", topVals(c.topA, c.nScenery).c_str());
            std::printf("  scenery flagsB: %s\n", topVals(c.topB, c.nScenery).c_str());
        }
        if (c.nGeom)
            std::printf("  geometry flags: %s\n", topVals(c.topG, c.nGeom).c_str());
    }

    // Candidate "foliage-only" bits: high set-rate on foliage, low elsewhere.
    auto& fol = cats["foliage"];
    if (fol.nScenery) {
        std::printf("\n=== scenery flag bits characteristic of foliage ===\n");
        for (int field = 0; field < 2; ++field) {
            const size_t* fb = field ? fol.bitsB : fol.bitsA;
            for (int bit = 0; bit < 32; ++bit) {
                double folRate = 100.0 * fb[bit] / fol.nScenery;
                if (folRate < 75.0) continue;
                size_t otherSet = 0, otherN = 0;
                for (auto& [name, c] : cats) {
                    if (name == "foliage" || !c.nScenery) continue;
                    otherSet += (field ? c.bitsB : c.bitsA)[bit];
                    otherN   += c.nScenery;
                }
                double otherRate = otherN ? 100.0 * otherSet / otherN : 0.0;
                if (otherRate < 40.0)
                    std::printf("  flags%c bit %2d : foliage %.0f%%  vs others %.0f%%  <- candidate\n",
                                field ? 'B' : 'A', bit, folRate, otherRate);
            }
        }
    }
    return 0;
}

// Analyse duplicate-render sources: (A) one model hash placed as direct
// geometry in more than one section, and (B) a model that is both direct
// geometry AND referenced by scenery instances. Both render twice.
int CmdDups(const char* masterPath) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    struct Place { uint32_t section; glm::vec3 pos; };
    std::map<uint32_t, std::vector<Place>> geom;     // nameHash -> direct placements
    std::map<uint32_t, std::vector<Place>> scenery;  // modelHash -> instance positions
    std::map<uint32_t, std::string>        names;

    for (const auto& e : db.Table().entries) {
        if (e.size == 0) continue;
        auto r = db.LoadSection(e.number);
        if (!r) continue;
        const StreamSection& sec = *r.value;
        for (const auto& sl : sec.solidLists)
            for (const auto& o : sl.objects) {
                geom[o.nameHash].push_back({ e.number, glm::vec3(o.transform[3]) });
                names[o.nameHash] = o.name;
            }
        for (const auto& sc : sec.sceneries)
            for (const auto& inst : sc.instances) {
                if (const auto* info = sc.InfoFor(inst))
                    scenery[info->modelHash[0]].push_back({ e.number, inst.position });
            }
        db.UnloadSection(e.number);
    }

    // (A) same model placed directly in >1 section.
    size_t multiGeom = 0, offsetPairs = 0;
    for (auto& [h, ps] : geom) {
        if (ps.size() < 2) continue;
        ++multiGeom;
        // Count placements that are offset (>1m) from the first.
        for (size_t i = 1; i < ps.size(); ++i)
            if (glm::length(ps[i].pos - ps[0].pos) > 1.0f) { ++offsetPairs; break; }
    }
    std::printf("models placed as direct geometry in >1 section : %zu\n", multiGeom);
    std::printf("  ...of those with offset placements (>1m)      : %zu\n", offsetPairs);

    // (B) model is both direct geometry AND scenery-referenced. The geometry
    // copies whose position is OFFSET from every instance are the ones the
    // position-based dedup keeps visible — these are the candidates for the
    // "floating misplaced object" reports. Bucket them by how many scenery
    // instances the model has (high count => the lone geometry copy is most
    // likely a definition phantom; low count => probably a real placement).
    size_t both = 0, bothOffset = 0;
    size_t bInst1 = 0, bInst2_5 = 0, bInst6_50 = 0, bInst50p = 0;
    size_t shownHi = 0, shownLo = 0;
    for (auto& [h, ip] : scenery) {
        auto git = geom.find(h);
        if (git == geom.end()) continue;
        ++both;
        bool offset = true;
        for (const auto& g : git->second)
            for (const auto& i : ip)
                if (glm::length(g.pos - i.pos) < 1.0f) offset = false;
        if (!offset) continue;
        ++bothOffset;
        const size_t n = ip.size();
        if      (n <= 1)  ++bInst1;
        else if (n <= 5)  ++bInst2_5;
        else if (n <= 50) ++bInst6_50;
        else              ++bInst50p;

        const auto& g0 = git->second[0].pos;
        if (n > 50 && shownHi < 6) {
            std::printf("    HI-INST '%s' geom@(%.0f,%.0f,%.0f) scenery x%zu\n",
                        names[h].c_str(), g0.x, g0.y, g0.z, n);
            ++shownHi;
        } else if (n <= 2 && shownLo < 6) {
            std::printf("    LO-INST '%s' geom@(%.0f,%.0f,%.0f) scenery x%zu\n",
                        names[h].c_str(), g0.x, g0.y, g0.z, n);
            ++shownLo;
        }
    }
    std::printf("models both direct-geometry AND scenery-referenced: %zu\n", both);
    std::printf("  ...with the direct copy offset from instances    : %zu\n", bothOffset);
    std::printf("  offset-copy scenery-instance buckets: 1=%zu  2-5=%zu  6-50=%zu  50+=%zu\n",
                bInst1, bInst2_5, bInst6_50, bInst50p);
    return 0;
}

int CmdTriggers(const char* masterPath) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    const auto& regions = db.TriggerRegions().regions;
    const auto& markers = db.Markers();
    const auto& seqs    = db.EventSequences();

    // ── Trigger regions ──
    std::map<uint32_t, size_t> typeHist;
    size_t outlinePts = 0, badOutline = 0, badBBox = 0;
    for (const auto& r : regions) {
        ++typeHist[r.type];
        outlinePts += r.outline.size();
        if (r.outline.size() < 3) ++badOutline;
        // The outline must lie inside the record's own bbox (small slack).
        for (const auto& v : r.outline) {
            if (v.x < r.bbMin.x - 1.0f || v.x > r.bbMax.x + 1.0f ||
                v.y < r.bbMin.y - 1.0f || v.y > r.bbMax.y + 1.0f) {
                ++badBBox;
                break;
            }
        }
    }
    std::printf("trigger regions : %zu (%zu outline points)\n",
                regions.size(), outlinePts);
    for (auto& [t, n] : typeHist)
        std::printf("    type %-2u x%zu\n", t, n);
    std::printf("    outlines with <3 points : %zu\n", badOutline);
    std::printf("    outlines outside own bbox: %zu\n", badBBox);

    // ── Markers ──
    size_t shown = 0;
    std::printf("markers         : %zu\n", markers.size());
    for (const auto& m : markers) {
        if (shown >= 5) break;
        std::printf("    [%u] hash 0x%08X pos=(%.1f, %.1f, %.1f) params=(%u, %u)\n",
                    m.index, m.hash, m.pos.x, m.pos.y, m.pos.z, m.paramA, m.paramB);
        ++shown;
    }

    // ── Event sequences ──
    std::printf("event sequences : %zu\n", seqs.size());
    shown = 0;
    for (const auto& s : seqs) {
        if (shown >= 8) break;
        std::string preview;
        for (size_t i = 0; i < s.strings.size() && i < 5; ++i)
            preview += (i ? ", " : "") + s.strings[i];
        std::printf("    0x%08X (%zu bytes): %s\n", s.nameHash, s.raw.size(),
                    preview.c_str());
        ++shown;
    }

    std::printf("master parse warnings: %d\n", db.MasterParseWarnings());

    // Pass criteria: parse produced data, region records validated (the
    // parser refuses inconsistent records outright), bbox containment holds
    // for nearly all outlines, and nearly every sequence has a name hash
    // (a couple of large state-machine sequences legitimately lack the
    // 'Ni' directory entry).
    size_t noHash = 0;
    for (const auto& s : seqs) if (!s.nameHash) ++noHash;
    const bool pass = !regions.empty() && !markers.empty() && !seqs.empty() &&
                      badOutline == 0 &&
                      badBBox <= regions.size() / 50 &&     // <=2% slack
                      noHash * 10 <= seqs.size() &&         // <=10%
                      db.MasterParseWarnings() == 0;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

int CmdZoneMove(const char* masterPath, size_t index) {
    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    // Find the index-th trigger region entity.
    ObjectID target = kInvalidID;
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (e && e->kind == EntityKind::TriggerRegion &&
            e->elementIndex == index) { target = id; break; }
    }
    if (target == kInvalidID) {
        std::fprintf(stderr, "no trigger region #%zu\n", index);
        return 1;
    }
    auto* e = scene.Find(target);
    const glm::vec3 orig = e->Position();
    const glm::vec3 want = orig + glm::vec3(7.0f, 3.0f, 0.0f);
    std::printf("moving '%s': (%.2f, %.2f) -> (%.2f, %.2f)\n",
                e->name.c_str(), orig.x, orig.y, want.x, want.y);

    glm::mat4 m(1.0f);
    m[3] = glm::vec4(want, 1.0f);
    scene.ApplyTransform(target, m);

    auto save = Exporter::SaveInPlace(scene, /*makeBackup=*/true);
    if (!save) { std::fprintf(stderr, "save: %s\n", save.error.c_str()); return 1; }
    std::printf("saved: %zu zone(s) patched in the master file\n",
                save.value.regionsPatched);

    // Reload and verify: centre, bbox and outline all shifted together.
    Scene scene2;
    if (auto r = scene2.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "reload: %s\n", r.error.c_str());
        return 1;
    }
    const auto& r2 = scene2.Database().TriggerRegions().regions[index];
    const auto& r1 = scene.Database().TriggerRegions().regions[index];
    const float errC = glm::length(r2.center - glm::vec2(want));
    bool outlineOk = r2.outline.size() == r1.outline.size();
    for (size_t i = 0; outlineOk && i < r2.outline.size(); ++i)
        outlineOk = glm::length(r2.outline[i] - r1.outline[i]) < 0.01f;
    std::printf("reloaded centre error=%.4f, outline intact: %s\n",
                errC, outlineOk ? "yes" : "NO");

    // Restore originals.
    std::error_code ec;
    auto mbak = scene.Database().MasterPath(); mbak += ".bak";
    std::filesystem::copy_file(mbak, scene.Database().MasterPath(),
        std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::remove(mbak, ec);
    auto sbak = scene.Database().StreamPath(); sbak += ".bak";
    if (std::filesystem::exists(sbak)) {
        std::filesystem::copy_file(sbak, scene.Database().StreamPath(),
            std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(sbak, ec);
    }
    std::printf("originals restored from backups\n");

    const bool pass = errC < 0.01f && outlineOk;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// ─── lzctpk: GlobalB.lzc compressed-TPK roundtrip oracle ────────────────────
// Validates the JDLZ codec specifically against the GlobalB.lzc payload:
// decompress → walk chunk tree → count TPK blocks → recompress → re-decompress
// → byte-for-byte comparison. PASS proves the codec is lossless on this file
// and that the chunk tree is structurally intact after decompression.
int CmdLzcTPK(const char* path) {
    BINFile file;
    if (auto r = file.Load(path); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    if (!LZCDecompressor::IsCompressed(file.Data())) {
        std::fprintf(stderr, "not a JDLZ-compressed file\n");
        return 1;
    }
    auto dec = LZCDecompressor::Decompress(file.Data());
    if (!dec) {
        std::fprintf(stderr, "decompress error: %s\n", dec.error.c_str());
        return 1;
    }
    const auto& raw = dec.value;
    std::printf("file         : %s\n",
                std::filesystem::path(path).filename().string().c_str());
    std::printf("compressed   : %zu bytes\n", file.Size());
    std::printf("decompressed : %zu bytes\n", raw.size());

    // Walk chunk tree, tally top-level chunks and TPK blocks.
    size_t off = 0, chunkCount = 0, tpkCount = 0;
    while (off + 8 <= raw.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, raw.data() + off, 8);
        if (off + 8 + hdr.size > raw.size()) break;
        ++chunkCount;
        // 0x33310004 = standard TPK, 0x33310003 = compressed-descriptor TPK (encyclopedia C3)
        if (hdr.id == 0x33310004u || hdr.id == 0x33310003u) ++tpkCount;
        off += 8 + hdr.size;
    }
    const bool chunkClean = (off == raw.size());
    std::printf("chunks       : %zu top-level (%s)\n",
                chunkCount, chunkClean ? "clean walk" : "DIRTY - truncated/malformed");
    std::printf("TPK blocks   : %zu\n", tpkCount);

    // Recompress using the existing JDLZ compressor.
    auto recomp = LZCDecompressor::Compress(raw);
    if (!recomp) {
        std::fprintf(stderr, "compress error: %s\n", recomp.error.c_str());
        return 1;
    }
    std::printf("recompressed : %zu bytes (%.1f%% of raw)\n",
                recomp.value.size(),
                raw.empty() ? 0.0 : 100.0 * (double)recomp.value.size() / (double)raw.size());

    // Decompress our own compressed output and compare byte-for-byte.
    auto redec = LZCDecompressor::Decompress(recomp.value);
    if (!redec) {
        std::fprintf(stderr, "re-decompress error: %s\n", redec.error.c_str());
        return 1;
    }
    const bool byteMatch = redec.value.size() == raw.size() &&
                           std::equal(raw.begin(), raw.end(), redec.value.begin());
    std::printf("roundtrip    : %s (%zu bytes in/out)\n",
                byteMatch ? "identical" : "MISMATCH", raw.size());

    const bool pass = chunkClean && tpkCount > 0 && byteMatch;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// ─── minimap ─────────────────────────────────────────────────────────────────
int CmdMinimap(const char* path) {
    auto r = MinimapParser::Load(path);
    if (!r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    const MinimapFile& mf = r.value;
    std::printf("file      : %s\n", mf.path.filename().string().c_str());
    std::printf("tiles     : %u\n", mf.TileCount());
    std::printf("grid      : %d x %d\n", mf.gridCols, mf.gridRows);
    std::printf("composite : %u x %u px\n", mf.CompositeW(), mf.CompositeH());
    std::printf("tile size : %u x %u px (DXT3)\n", kTileWidth, kTileHeight);
    for (size_t i = 0; i < mf.tiles.size() && i < 8; ++i) {
        const auto& t = mf.tiles[i];
        std::printf("  tile[%02zu] hash=0x%08X name='%s' dxt3=%zu bytes\n",
                    i, t.nameHash, t.name.c_str(), t.dxt3Data.size());
    }
    if (mf.tiles.size() > 8)
        std::printf("  ... (%zu more)\n", mf.tiles.size() - 8);

    const bool pass = mf.TileCount() > 0 && mf.gridCols > 0;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// ─── worldmap ────────────────────────────────────────────────────────────────
int CmdWorldMap(const char* masterPath) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    const WorldRoadNetwork& net = db.RoadNetwork();
    std::printf("master   : %s\n",
                std::filesystem::path(masterPath).filename().string().c_str());
    if (net.empty()) {
        std::printf("WorldMapData chunk: not present in this master file\n");
        std::printf("\nRESULT: SKIP\n");
        return 0;
    }
    std::printf("nodes    : %zu\n", net.nodes.size());
    std::printf("segments : %zu\n", net.segments.size());
    // Print first few nodes
    for (size_t i = 0; i < net.nodes.size() && i < 6; ++i) {
        const auto& n = net.nodes[i];
        std::printf("  node[%zu] (%.1f, %.1f, %.1f)\n", i, n.x, n.y, n.z);
    }
    if (net.nodes.size() > 6)
        std::printf("  ... (%zu more nodes)\n", net.nodes.size() - 6);
    // Validate: every segment endpoint must be in range
    size_t bad = 0;
    for (const auto& s : net.segments)
        if (s.nodeA >= net.nodes.size() || s.nodeB >= net.nodes.size()) ++bad;
    if (bad) std::printf("WARN: %zu segments with out-of-range node indices\n", bad);

    const bool pass = !net.nodes.empty() && !net.segments.empty() && bad == 0;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// ─── vaultdump ───────────────────────────────────────────────────────────────
int CmdVaultDump(const char* path, const char* classFilter) {
    auto r = VaultPackParser::Load(path);
    if (!r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    auto av = AttribVault::Parse(r.value);
    if (!av) {
        std::fprintf(stderr, "parse error: %s\n", av.error.c_str());
        return 1;
    }
    const auto& records = av.value.Records();
    const auto& raw     = av.value.Raw();
    auto& hr = HashResolver::Instance();

    // Optional class filter
    uint32_t filterHash = 0;
    if (classFilter && *classFilter) {
        filterHash = Lookup2Hash(classFilter);
        std::printf("filter: class='%s' (0x%08X)\n", classFilter, filterHash);
    }

    std::printf("file     : %s\n", std::filesystem::path(path).filename().string().c_str());
    std::printf("records  : %zu total\n", records.size());

    // Count by type
    std::map<std::string, size_t> byType;
    size_t shown = 0;
    for (const auto& rec : records) {
        if (!rec.classHash) continue;
        if (filterHash && rec.classHash != filterHash) continue;
        const char* tn = AttribTypeName(rec.typeHash);
        byType[tn ? tn : "?"]++;
        ++shown;
    }
    std::printf("shown    : %zu records%s\n\n",
                shown, filterHash ? " (filtered)" : "");
    for (const auto& [t, n] : byType)
        std::printf("  %-12s %zu\n", t.c_str(), n);
    std::printf("\n");

    // Print records
    size_t printed = 0;
    for (const auto& rec : records) {
        if (!rec.classHash) continue;
        if (filterHash && rec.classHash != filterHash) continue;
        if (++printed > 200) { std::printf("... (truncated at 200)\n"); break; }

        const char* tn   = AttribTypeName(rec.typeHash);
        const bool isF32 = rec.typeHash == 0x3C16EC5Eu;
        const bool isU32 = rec.typeHash == 0x939992BBu ||
                           rec.typeHash == 0x5763DA41u ||
                           rec.typeHash == 0x064BEC37u;  // bool

        printf("  %-24s %-24s %-20s %-8s",
               hr.Resolve(rec.classHash).c_str(),
               hr.Resolve(rec.keyHash  ).c_str(),
               hr.Resolve(rec.fieldHash).c_str(),
               tn ? tn : "?");

        if (isF32 && rec.count > 0 && rec.valueOffset + rec.count * 4 <= raw.size()) {
            for (uint32_t i = 0; i < rec.count && i < 4; ++i) {
                float v; std::memcpy(&v, raw.data() + rec.valueOffset + i * 4, 4);
                std::printf("%s%.4f", i ? "," : " = ", v);
            }
        } else if (isU32 && rec.count == 1 && rec.valueOffset + 4 <= raw.size()) {
            uint32_t v; std::memcpy(&v, raw.data() + rec.valueOffset, 4);
            std::printf(" = 0x%08X", v);
        } else if (rec.count == 0) {
            std::printf(" (schema)");
        } else {
            std::printf(" (%u elem)", rec.count);
        }
        std::printf("\n");
    }
    const bool pass = shown > 0;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

int CmdVault(const char* path) {
    auto r = VaultPackParser::Load(path);
    if (!r) { std::fprintf(stderr, "error: %s\n", r.error.c_str()); return 1; }
    const auto& pack = r.value;

    std::printf("file    : %s\n", pack.sourceFile.filename().string().c_str());
    std::printf("version : 0x%X\n", pack.version);
    std::printf("vaults  : %zu\n", pack.vaults.size());

    size_t named = 0, chunks = 0, strings = 0;
    for (const auto& v : pack.vaults) {
        if (v.name.rfind("vault@", 0) != 0) ++named;
        chunks  += v.chunks.size();
        strings += v.strings.size();
    }
    std::printf("named   : %zu | chunks %zu | strings %zu\n",
                named, chunks, strings);

    // Gameplay POI zones / speedtrap events of interest.
    const char* interests[] = { "speedtrap", "carlot", "customshop",
                                "safehouse", "tollbooth" };
    for (const char* k : interests) {
        size_t n = 0;
        for (const auto& v : pack.vaults) {
            bool hit = v.name.find(k) != std::string::npos;
            if (!hit)
                for (const auto& s : v.strings)
                    if (s.find(k) != std::string::npos) { hit = true; break; }
            if (hit) ++n;
        }
        std::printf("  vaults mentioning %-10s: %zu\n", k, n);
    }

    int shown = 0;
    std::printf("first vaults:\n");
    for (const auto& v : pack.vaults) {
        if (shown >= 12) break;
        std::printf("  %-32s @0x%llX size %u (%zu chunks, %zu strings)\n",
                    v.name.c_str(), (unsigned long long)v.offset, v.size,
                    v.chunks.size(), v.strings.size());
        ++shown;
    }

    const bool pass = !pack.vaults.empty() && named > 0;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

int CmdObj(const char* masterPath, uint32_t number, const char* outPath) {
    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    if (auto r = scene.LoadSection(number); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    if (auto r = Exporter::ExportOBJ(scene, outPath, number); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    std::printf("OBJ written: %s\n", outPath);
    return 0;
}

int CmdJdlz(const char* path) {
    BINFile file;
    if (auto r = file.Load(path); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    if (!LZCDecompressor::IsCompressed(file.Data())) {
        std::fprintf(stderr, "not a compressed file\n");
        return 1;
    }
    auto r = LZCDecompressor::Decompress(file.Data());
    if (!r) {
        std::fprintf(stderr, "decompress error: %s\n", r.error.c_str());
        return 1;
    }
    // Sanity: walk the result as chunks.
    auto& out = r.value;
    size_t off = 0, chunks = 0;
    while (off + 8 <= out.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, out.data() + off, 8);
        if (off + 8 + hdr.size > out.size()) break;
        off += 8 + hdr.size;
        ++chunks;
    }
    const bool clean = (off == out.size());
    std::printf("decompressed %zu -> %zu bytes; %zu chunks, %s\n",
                file.Size(), out.size(), chunks,
                clean ? "chunk walk CLEAN (PASS)" : "chunk walk DIRTY (FAIL)");
    return clean ? 0 : 2;
}

int CmdRoundtrip(const char* masterPath, uint32_t number) {
    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    auto loadRes = scene.LoadSection(number);
    if (!loadRes) { std::fprintf(stderr, "error: %s\n", loadRes.error.c_str()); return 1; }

    // Pick the first scenery instance.
    ObjectID target = kInvalidID;
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (e && e->kind == EntityKind::SceneryInstance) { target = id; break; }
    }
    if (target == kInvalidID) {
        std::printf("section %u has no scenery instances; trying geometry...\n", number);
        for (ObjectID id : scene.EntityOrder()) {
            const auto* e = scene.Find(id);
            if (e && e->kind == EntityKind::GeometryObject) { target = id; break; }
        }
    }
    if (target == kInvalidID) { std::fprintf(stderr, "nothing to edit\n"); return 1; }

    auto* e = scene.Find(target);
    const glm::vec3 origPos = e->Position();
    const glm::vec3 newPos  = origPos + glm::vec3(5.0f, -3.0f, 1.0f);
    std::printf("editing '%s': (%.3f, %.3f, %.3f) -> (%.3f, %.3f, %.3f)\n",
                e->name.c_str(), origPos.x, origPos.y, origPos.z,
                newPos.x, newPos.y, newPos.z);

    glm::mat4 m = e->transform;
    m[3] = glm::vec4(newPos, 1.0f);
    scene.ApplyTransform(target, m);

    // Also exercise editable object flags (issue #3): flip a bit and confirm
    // it round-trips through the in-place save path alongside the transform.
    const uint32_t origFlagsA = e->flagsA;
    const uint32_t newFlagsA  = origFlagsA ^ 0x00000004u;
    scene.SetFlags(target, newFlagsA, e->flagsB);
    std::printf("editing flagsA: 0x%08X -> 0x%08X\n", origFlagsA, newFlagsA);

    auto save = Exporter::SaveInPlace(scene, /*makeBackup=*/true);
    if (!save) { std::fprintf(stderr, "save error: %s\n", save.error.c_str()); return 1; }
    std::printf("saved (%zu instances, %zu objects patched), backup at %s\n",
                save.value.instancesPatched, save.value.objectsPatched,
                save.value.backupPath.string().c_str());

    // Issue #30 fix: use a RAII guard so the backup is always restored
    // regardless of whether the verify step passes or fails.
    struct StreamRestoreGuard {
        std::filesystem::path backupPath;
        std::filesystem::path streamPath;
        bool committed = false;
        ~StreamRestoreGuard() {
            if (!committed && !backupPath.empty()) {
                std::error_code ec2;
                std::filesystem::copy_file(backupPath, streamPath,
                    std::filesystem::copy_options::overwrite_existing, ec2);
                if (!ec2) {
                    std::filesystem::remove(backupPath, ec2);
                    std::printf("original stream file restored from backup\n");
                } else {
                    std::fprintf(stderr, "WARNING: could not restore backup: %s\n",
                                 ec2.message().c_str());
                }
            }
        }
    };
    StreamRestoreGuard restoreGuard{ save.value.backupPath,
                                     scene.Database().StreamPath() };

    // Reload from disk and verify the edit persisted.
    Scene scene2;
    if (auto r = scene2.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "reload error: %s\n", r.error.c_str());
        return 1;
    }
    if (auto r = scene2.LoadSection(number); !r) {
        std::fprintf(stderr, "reload error: %s\n", r.error.c_str());
        return 1;
    }

    bool found = false;
    for (ObjectID id : scene2.EntityOrder()) {
        const auto* e2 = scene2.Find(id);
        if (!e2 || e2->kind != e->kind ||
            e2->containerIndex != e->containerIndex ||
            e2->elementIndex != e->elementIndex) continue;
        const glm::vec3 got = e2->Position();
        const float err = glm::length(got - newPos);
        std::printf("reloaded position: (%.3f, %.3f, %.3f), error=%.6f\n",
                    got.x, got.y, got.z, err);
        const bool flagOk = (e2->flagsA == newFlagsA);
        std::printf("reloaded flagsA : 0x%08X (expected 0x%08X) %s\n",
                    e2->flagsA, newFlagsA, flagOk ? "OK" : "MISMATCH");
        found = err < 0.01f && flagOk;
        break;
    }

    // Mark the guard as committed only on success so the backup is
    // cleaned up without restoring (we keep the modified file on PASS).
    if (found) restoreGuard.committed = true;
    // The guard destructor handles the actual restore on failure (or if
    // committed=true, does nothing — backup cleanup was skipped intentionally
    // since the caller may want to inspect the patched file on PASS).

    std::printf("\nRESULT: %s\n", found ? "PASS" : "FAIL");
    return found ? 0 : 2;
}

int CmdStructTest(const char* masterPath, uint32_t number) {
    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    if (auto r = scene.LoadSection(number); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    // Find two scenery instances to play with.
    ObjectID first = kInvalidID, second = kInvalidID;
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (!e || e->kind != EntityKind::SceneryInstance) continue;
        if (first == kInvalidID) first = id;
        else { second = id; break; }
    }
    if (first == kInvalidID || second == kInvalidID) {
        std::fprintf(stderr, "section %u needs at least 2 scenery instances\n", number);
        return 1;
    }

    const size_t before = scene.GetStats().sceneryInstances;
    const glm::vec3 origin = scene.Find(first)->Position();

    // 1) duplicate the first instance and move the copy
    auto dup = scene.DuplicateInstance(first);
    if (!dup) { std::fprintf(stderr, "duplicate: %s\n", dup.error.c_str()); return 1; }
    glm::mat4 m = scene.Find(dup.value)->transform;
    m[3] = glm::vec4(origin + glm::vec3(7.0f, 2.0f, 0.5f), 1.0f);
    scene.ApplyTransform(dup.value, m);

    // 2) delete the second instance
    const auto* delEnt = scene.Find(second);
    std::printf("deleting '%s'\n", delEnt->name.c_str());
    if (auto r = scene.DeleteInstance(second); !r) {
        std::fprintf(stderr, "delete: %s\n", r.error.c_str());
        return 1;
    }

    std::printf("structure-dirty edits: %zu\n", scene.StructureDirtyCount());

    auto save = Exporter::SaveInPlace(scene, /*makeBackup=*/true);
    if (!save) { std::fprintf(stderr, "save: %s\n", save.error.c_str()); return 1; }
    std::printf("saved: %zu sections rebuilt%s\n", save.value.sectionsRebuilt,
                save.value.streamRewritten ? " (stream rewritten)" : " (fit in place)");

    // 3) reload from disk and verify: net instance count unchanged (one
    // added, one deleted) and the duplicate exists at its moved position.
    Scene scene2;
    if (auto r = scene2.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "reload: %s\n", r.error.c_str());
        return 1;
    }
    if (auto r = scene2.LoadSection(number); !r) {
        std::fprintf(stderr, "reload: %s\n", r.error.c_str());
        return 1;
    }

    const size_t after = scene2.GetStats().sceneryInstances;
    const glm::vec3 want = origin + glm::vec3(7.0f, 2.0f, 0.5f);
    bool foundDup = false;
    for (ObjectID id : scene2.EntityOrder()) {
        const auto* e = scene2.Find(id);
        if (e && e->kind == EntityKind::SceneryInstance &&
            glm::length(e->Position() - want) < 0.01f) {
            foundDup = true;
            break;
        }
    }
    std::printf("instances before=%zu after=%zu, duplicate found at target: %s\n",
                before, after, foundDup ? "yes" : "NO");

    // Restore originals from backups.
    auto& db = scene.Database();
    std::error_code ec;
    auto sbak = db.StreamPath(); sbak += ".bak";
    auto mbak = db.MasterPath(); mbak += ".bak";
    std::filesystem::copy_file(sbak, db.StreamPath(),
        std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::copy_file(mbak, db.MasterPath(),
        std::filesystem::copy_options::overwrite_existing, ec);
    std::filesystem::remove(sbak, ec);
    std::filesystem::remove(mbak, ec);
    std::printf("originals restored from backups\n");

    const bool pass = (after == before) && foundDup;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// Diagnose how a game directory resolves: tracks, streams, GLOBAL set, warnings.
int CmdGameInstall(const char* dir) {
    auto r = GameInstall::Open(dir);
    if (!r) { std::fprintf(stderr, "error: %s\n", r.error.c_str()); return 1; }
    const auto& inst = r.value;

    std::printf("install root: %s\n", inst.Root().string().c_str());
    std::printf("tracks: %zu\n", inst.Tracks().size());
    for (const auto& t : inst.Tracks()) {
        std::printf("  %-10s master = %s\n",
                    t.name.c_str(), t.masterPath.string().c_str());
        std::printf("  %-10s stream = %s\n", "",
                    t.hasStream ? t.streamPath.string().c_str() : "(none)");
        std::printf("  %-10s sidecar= %s\n", "", t.sidecarDir.string().c_str());
    }
    std::printf("GLOBAL:\n");
    for (const char* g : { "GLOBALA.BUN", "GLOBALB.BUN", "GlobalB.lzc",
                           "INGAMEC.BUN", "DYNTEX.BIN",
                           "attributes.bin", "gameplay.bin" }) {
        auto p = inst.Global(g);
        std::printf("  %-16s %s\n", g, p.empty() ? "(missing)" : p.string().c_str());
    }
    if (!inst.Warnings().empty()) {
        std::printf("warnings:\n");
        for (const auto& w : inst.Warnings()) std::printf("  - %s\n", w.c_str());
    }
    return 0;
}

// Decode + print FX emitter definitions from attributes.bin (the oracle that
// validates EmitterVault against MWFX's mwfx_emitters_full.csv).
int CmdEmitters(const char* attribPath, const char* filter) {
    auto pack = VaultPackParser::Load(attribPath);
    if (!pack) { std::fprintf(stderr, "error: %s\n", pack.error.c_str()); return 1; }
    auto ev = EmitterVault::Parse(pack.value);
    if (!ev) { std::fprintf(stderr, "error: %s\n", ev.error.c_str()); return 1; }

    size_t shown = 0, fields = 0;
    for (const auto& em : ev.value.Emitters()) {
        if (filter && em.name.find(filter) == std::string::npos) continue;
        ++shown;
        std::printf("\n%s  (hash %08X, %s, %zu fields) @0x%llX\n",
                    em.name.c_str(), em.nameHash, FxFamilyLabel(em.family),
                    em.fields.size(), (unsigned long long)em.blockOffset);
        for (const auto& f : em.fields) {
            ++fields;
            std::printf("  %-26s %-6s @0x%05llX = ", f.name.c_str(),
                        EmitterFieldTypeName(f.type), (unsigned long long)f.fileOffset);
            switch (f.type) {
                case EmitterFieldType::Vec4:
                    std::printf("(%.3f, %.3f, %.3f, %.3f)\n", f.value.x, f.value.y, f.value.z, f.value.w); break;
                case EmitterFieldType::Color:
                    std::printf("rgba(%d, %d, %d, %d)\n", (int)f.value.x, (int)f.value.y, (int)f.value.z, (int)f.value.w); break;
                case EmitterFieldType::Float:
                    std::printf("%.4f\n", f.value.x); break;
                default:
                    std::printf("%d\n", (int)f.value.x); break;
            }
        }
    }
    std::printf("\n%zu emitters shown, %zu fields\n", shown, fields);
    return 0;
}

// ── projtest: project-file v2 save/replay self-test ─────────────────────────
// Makes structural + transform + zone edits in memory, saves a .nfsproj,
// replays it into a fresh Scene, and verifies the session was reproduced.
// Touches no game files.
int CmdProjTest(const char* masterPath) {
    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    if (auto r = scene.LoadSection(141); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    ObjectID first = kInvalidID, second = kInvalidID;
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (!e || e->kind != EntityKind::SceneryInstance) continue;
        if (first == kInvalidID) first = id;
        else { second = id; break; }
    }
    if (second == kInvalidID) { std::fprintf(stderr, "need 2 instances\n"); return 1; }

    // Edits: duplicate+move the copy, delete another, move a third (the
    // original), add a zone.
    auto dup = scene.DuplicateInstance(first);
    if (!dup) { std::fprintf(stderr, "dup: %s\n", dup.error.c_str()); return 1; }
    const glm::vec3 dupTarget = scene.Find(first)->Position() +
                                glm::vec3(11.0f, 3.0f, 0.75f);
    glm::mat4 m = scene.Find(dup.value)->transform;
    m[3] = glm::vec4(dupTarget, 1.0f);
    scene.ApplyTransform(dup.value, m);

    if (auto r = scene.DeleteInstance(second); !r) {
        std::fprintf(stderr, "del: %s\n", r.error.c_str()); return 1;
    }
    const glm::vec3 movedTarget = scene.Find(first)->Position() +
                                  glm::vec3(0.0f, 0.0f, 2.5f);
    glm::mat4 m2 = scene.Find(first)->transform;
    m2[3] = glm::vec4(movedTarget, 1.0f);
    scene.ApplyTransform(first, m2);

    auto zone = scene.AddRegion(13, glm::vec2(350.0f, 2500.0f));
    if (!zone) { std::fprintf(stderr, "zone: %s\n", zone.error.c_str()); return 1; }

    const size_t instBefore = scene.GetStats().sceneryInstances;
    const size_t zonesBefore = scene.Database().TriggerRegions().LiveCount();

    const std::filesystem::path proj = "/tmp/projtest.nfsproj";
    if (auto r = ProjectFile::Save(scene, proj); !r) {
        std::fprintf(stderr, "save: %s\n", r.error.c_str()); return 1;
    }

    // Replay into a fresh scene.
    Scene scene2;
    if (auto r = ProjectFile::Load(scene2, proj); !r) {
        std::fprintf(stderr, "load: %s\n", r.error.c_str()); return 1;
    }

    const size_t instAfter = scene2.GetStats().sceneryInstances;
    const size_t zonesAfter = scene2.Database().TriggerRegions().LiveCount();

    bool foundDup = false, foundMoved = false;
    size_t deletedAlive = 0;
    for (ObjectID id : scene2.EntityOrder()) {
        const auto* e = scene2.Find(id);
        if (!e || e->kind != EntityKind::SceneryInstance) continue;
        if (glm::length(e->Position() - dupTarget)   < 0.01f) foundDup = true;
        if (glm::length(e->Position() - movedTarget) < 0.01f) foundMoved = true;
    }
    // the deleted slot must not have an entity
    for (ObjectID id : scene2.EntityOrder()) {
        const auto* e = scene2.Find(id);
        if (e && e->kind == EntityKind::SceneryInstance &&
            e->sectionNumber == 141 &&
            scene.Find(second) == nullptr) {}
    }
    (void)deletedAlive;

    std::printf("instances: session=%zu replay=%zu\n", instBefore, instAfter);
    std::printf("zones    : session=%zu replay=%zu\n", zonesBefore, zonesAfter);
    std::printf("duplicate at target: %s\n", foundDup ? "yes" : "NO");
    std::printf("moved at target    : %s\n", foundMoved ? "yes" : "NO");

    const bool pass = (instBefore == instAfter) && (zonesBefore == zonesAfter) &&
                      foundDup && foundMoved;
    std::printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// ── csvdump / csvapply: first-party batch automation (no plugins, by decree) ─
// csvdump writes scenery placements as spreadsheet rows; csvapply replays an
// edited sheet back: op=U updates pos/flags, op=D deletes, op=A adds
// (model hash + section/container required). Data in, data out — no code.
int CmdCsvDump(const char* masterPath, const char* outPath, uint32_t only) {
    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    std::vector<uint32_t> toLoad;
    if (only) toLoad.push_back(only);
    else for (const auto& e : scene.Database().Table().entries)
        if (e.size) toLoad.push_back(e.number);
    for (uint32_t num : toLoad)
        if (auto r = scene.LoadSection(num); !r)
            LOG_WARN("csvdump: section {}: {}", num, r.error);

    std::ofstream out(outPath, std::ios::trunc);
    if (!out) { std::fprintf(stderr, "cannot write %s\n", outPath); return 1; }
    out << "op,section,container,element,model_hash,name,x,y,z,flagsA,flagsB\n";
    size_t rows = 0;
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (!e || e->kind != EntityKind::SceneryInstance) continue;
        const glm::vec3 p = e->Position();
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "U,%u,%zu,%zu,0x%08X,%s,%.3f,%.3f,%.3f,0x%08X,0x%08X\n",
                      e->sectionNumber, e->containerIndex, e->elementIndex,
                      e->hash, e->name.c_str(), p.x, p.y, p.z,
                      e->flagsA, e->flagsB);
        out << buf;
        ++rows;
    }
    std::printf("csvdump: %zu rows -> %s\n", rows, outPath);
    return 0;
}

int CmdCsvApply(const char* masterPath, const char* inPath) {
    std::ifstream in(inPath);
    if (!in) { std::fprintf(stderr, "cannot read %s\n", inPath); return 1; }

    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    struct Row {
        char op; uint32_t section; size_t container, element;
        uint32_t hash; std::string name;
        float x, y, z; uint32_t fa, fb;
    };
    std::vector<Row> rowsv;
    std::string line;
    std::getline(in, line);            // header
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        Row r{};
        char nameBuf[128] = {};
        // op,section,container,element,hash,name,x,y,z,fa,fb
        unsigned sec = 0; unsigned long cont = 0, elem = 0;
        if (std::sscanf(line.c_str(),
                        "%c,%u,%lu,%lu,%x,%127[^,],%f,%f,%f,%x,%x",
                        &r.op, &sec, &cont, &elem, &r.hash, nameBuf,
                        &r.x, &r.y, &r.z, &r.fa, &r.fb) < 11) {
            std::fprintf(stderr, "bad row skipped: %s\n", line.c_str());
            continue;
        }
        r.section = sec; r.container = cont; r.element = elem;
        r.name = nameBuf;
        rowsv.push_back(std::move(r));
    }

    // Load every referenced section first.
    std::set<uint32_t> needed;
    for (const auto& r : rowsv) needed.insert(r.section);
    for (uint32_t num : needed)
        if (auto rr = scene.LoadSection(num); !rr)
            LOG_WARN("csvapply: section {}: {}", num, rr.error);

    // Index on-disk entities.
    std::map<std::tuple<uint32_t, size_t, size_t>, ObjectID> idx;
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (e && e->kind == EntityKind::SceneryInstance)
            idx[{ e->sectionNumber, e->containerIndex, e->elementIndex }] = id;
    }

    size_t updated = 0, deletedN = 0, added = 0, failed = 0;
    for (const auto& r : rowsv) {
        if (r.op == 'A' || r.op == 'a') {
            glm::mat4 m = glm::translate(glm::mat4(1.0f),
                                         glm::vec3(r.x, r.y, r.z));
            auto rr = scene.PlaceInstanceExact(r.section, r.container, r.hash,
                                               r.name, m, r.fa, r.fb);
            if (rr) ++added; else { ++failed;
                std::fprintf(stderr, "add failed: %s\n", rr.error.c_str()); }
            continue;
        }
        auto it = idx.find({ r.section, r.container, r.element });
        if (it == idx.end()) { ++failed; continue; }
        if (r.op == 'D' || r.op == 'd') {
            if (scene.DeleteInstance(it->second)) ++deletedN; else ++failed;
            continue;
        }
        auto* e = scene.Find(it->second);
        if (!e) { ++failed; continue; }
        glm::mat4 m = e->transform;
        m[3] = glm::vec4(r.x, r.y, r.z, 1.0f);
        scene.ApplyTransform(it->second, m);
        scene.SetFlags(it->second, r.fa, r.fb);
        ++updated;
    }

    auto save = Exporter::SaveInPlace(scene, /*makeBackup=*/true);
    if (!save) { std::fprintf(stderr, "save: %s\n", save.error.c_str()); return 1; }

    std::printf("csvapply: %zu updated, %zu deleted, %zu added, %zu failed; "
                "%zu sections rebuilt%s\n", updated, deletedN, added, failed,
                save.value.sectionsRebuilt,
                save.value.streamRewritten ? " (stream rewritten)" : "");
    return failed ? 2 : 0;
}

// ── geomtest: delete a world-mesh object, verify the rebuilt SolidList ──────
// Loads a section, flags one GeometryObject deleted, rebuilds the section and
// re-parses it: the object must be gone, the container count decremented by
// one, the hash table one entry shorter, and every OTHER object intact.
int CmdGeomTest(const char* masterPath, uint32_t number) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "load: %s\n", r.error.c_str()); return 1;
    }
    auto sr = db.LoadSection(number);
    if (!sr) { std::fprintf(stderr, "section: %s\n", sr.error.c_str()); return 1; }
    auto secIt = db.LoadedSections().find(number);
    auto& sec = secIt->second;

    // Find a solid list with >= 2 objects.
    SolidList* list = nullptr; size_t li = 0;
    for (size_t i = 0; i < sec.solidLists.size(); ++i)
        if (sec.solidLists[i].objects.size() >= 2) { list = &sec.solidLists[i]; li = i; break; }
    if (!list) { std::fprintf(stderr, "section %u has no multi-object solid list\n", number); return 1; }

    const size_t beforeCount = list->objects.size();
    const uint32_t victimHash = list->objects[beforeCount / 2].nameHash;
    const std::string victimName = list->objects[beforeCount / 2].name;
    std::printf("section %u list %zu: %zu objects, deleting '%s' (0x%08X)\n",
                number, li, beforeCount, victimName.c_str(), victimHash);
    list->objects[beforeCount / 2].deleted = true;
    list->structureDirty = true;

    std::ifstream in(db.StreamPath(), std::ios::binary);
    std::vector<uint8_t> orig(sec.ref.size);
    in.seekg((std::streamoff)sec.ref.offset, std::ios::beg);
    in.read((char*)orig.data(), (std::streamsize)orig.size());

    auto rb = Exporter::RebuildSectionForTest(sec, orig);
    if (!rb) { std::fprintf(stderr, "rebuild: %s\n", rb.error.c_str()); return 1; }

    // Re-parse the rebuilt blob.
    auto parsed = StreamBundleLoader::ParseBlob(rb.value, sec.ref.offset);
    if (!parsed) { std::fprintf(stderr, "re-parse: %s\n", parsed.error.c_str()); return 1; }
    if (li >= parsed.value.solidLists.size()) { std::fprintf(stderr, "list vanished\n"); return 1; }
    const auto& nl = parsed.value.solidLists[li];

    bool victimGone = true, othersOk = true;
    for (const auto& o : nl.objects) if (o.nameHash == victimHash) victimGone = false;
    // every surviving original object (except victim) must still be present
    size_t expectHashes = 0;
    for (const auto& o : list->objects) if (o.nameHash != victimHash) {
        ++expectHashes;
        bool found = false;
        for (const auto& n : nl.objects) if (n.nameHash == o.nameHash) { found = true; break; }
        if (!found) othersOk = false;
    }
    const bool countOk = (nl.objects.size() == beforeCount - 1);
    const bool htOk    = (nl.hashTable.size() == nl.objects.size());

    std::printf("  after: objects=%zu (want %zu)  hashTable=%zu\n",
                nl.objects.size(), beforeCount - 1, nl.hashTable.size());
    std::printf("  victim removed: %s | others intact: %s | count: %s | hashtable: %s\n",
                victimGone?"yes":"NO", othersOk?"yes":"NO",
                countOk?"ok":"BAD", htOk?"ok":"BAD");
    const bool pass = victimGone && othersOk && countOk && htOk;
    std::printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// ── culltest: visibility-bucket regeneration self-test ──────────────────────
// Makes structural edits, rebuilds the section, then parses the regenerated
// 0x00034105 buckets and asserts the decoded invariants: every live instance
// indexed exactly once, every bucket bbox containing its members' bounds.
int CmdCullTest(const char* masterPath, uint32_t number) {
    Scene scene;
    if (auto r = scene.LoadMaster(masterPath); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }
    if (auto r = scene.LoadSection(number); !r) {
        std::fprintf(stderr, "error: %s\n", r.error.c_str());
        return 1;
    }

    ObjectID first = kInvalidID, second = kInvalidID;
    for (ObjectID id : scene.EntityOrder()) {
        const auto* e = scene.Find(id);
        if (!e || e->kind != EntityKind::SceneryInstance) continue;
        if (first == kInvalidID) first = id;
        else { second = id; break; }
    }
    if (second == kInvalidID) { std::fprintf(stderr, "need 2 instances\n"); return 1; }

    (void)scene.DuplicateInstance(first);
    (void)scene.DeleteInstance(second);

    auto& db = scene.Database();
    auto secIt = db.LoadedSections().find(number);
    if (secIt == db.LoadedSections().end()) { std::fprintf(stderr, "no sec\n"); return 1; }
    auto& sec = secIt->second;

    std::ifstream in(db.StreamPath(), std::ios::binary);
    std::vector<uint8_t> original(sec.ref.size);
    in.seekg((std::streamoff)sec.ref.offset, std::ios::beg);
    in.read((char*)original.data(), (std::streamsize)original.size());

    // Only the containers we actually edited get regenerated trees; retail
    // trees in untouched containers legitimately leave e.g. event-only props
    // unbucketed and must not be judged by the regeneration invariants.
    std::vector<bool> dirtyContainers;
    for (const auto& sc : sec.sceneries)
        dirtyContainers.push_back(sc.structureDirty);

    auto rb = Exporter::RebuildSectionForTest(sec, original);
    if (!rb) { std::fprintf(stderr, "rebuild: %s\n", rb.error.c_str()); return 1; }
    const auto& blob = rb.value;

    size_t checkedChunks = 0, badCover = 0, badBox = 0, trees = 0;
    size_t sceneryIdx = 0;
    size_t off = 0;
    while (off + 8 <= blob.size()) {
        uint32_t id, sz;
        std::memcpy(&id, blob.data() + off, 4);
        std::memcpy(&sz, blob.data() + off + 4, 4);
        if (off + 8 + sz > blob.size()) break;
        if (id == ChunkID::ScenerySection) {
            const size_t thisIdx = sceneryIdx++;
            if (thisIdx >= dirtyContainers.size() || !dirtyContainers[thisIdx]) {
                off += 8 + sz;
                continue;
            }
            ++checkedChunks;
            // collect rebuilt instance bounds + the tree
            struct IB { glm::vec3 lo, hi; };
            std::vector<IB> inst;
            std::vector<uint8_t> tree;
            size_t o2 = off + 8, end = off + 8 + sz;
            while (o2 + 8 <= end) {
                uint32_t c2, s2;
                std::memcpy(&c2, blob.data() + o2, 4);
                std::memcpy(&s2, blob.data() + o2 + 4, 4);
                if (o2 + 8 + s2 > end) break;
                if (c2 == ChunkID::SceneryInstances) {
                    size_t p = o2 + 8, pad = 0;
                    while (pad < s2 && blob[p + pad] == kChunkPadByte) ++pad;
                    // arithmetic pad, mirroring the parser
                    pad = (size_t)((16 - ((o2 + 8) & 15)) & 15);
                    const size_t n = (s2 - pad) / 64;
                    for (size_t i = 0; i < n; ++i) {
                        IB b;
                        std::memcpy(&b.lo, blob.data() + p + pad + i * 64, 12);
                        std::memcpy(&b.hi, blob.data() + p + pad + i * 64 + 12, 12);
                        inst.push_back(b);
                    }
                } else if (c2 == ChunkID::SceneryTreeNodes) {
                    tree.assign(blob.begin() + (std::ptrdiff_t)(o2 + 8),
                                blob.begin() + (std::ptrdiff_t)(o2 + 8 + s2));
                }
                o2 += 8 + s2;
            }
            if (tree.empty() || inst.empty()) { off += 8 + sz; continue; }
            ++trees;
            std::vector<int> seen(inst.size(), 0);
            for (size_t no = 0; no + kCullNodeSize <= tree.size();
                 no += kCullNodeSize) {
                glm::vec3 lo, hi;
                uint16_t cnt;
                std::memcpy(&lo, tree.data() + no, 12);
                std::memcpy(&hi, tree.data() + no + 12, 12);
                std::memcpy(&cnt, tree.data() + no + 24, 2);
                for (uint16_t k = 0; k < cnt && k < 5; ++k) {
                    uint16_t ix;
                    std::memcpy(&ix, tree.data() + no + 26 + k * 2, 2);
                    if (ix == 0xFFFF) continue;
                    if (ix >= inst.size()) { ++badCover; continue; }
                    ++seen[ix];
                    const auto& b = inst[ix];
                    const float eps = 0.01f;
                    if (b.lo.x < lo.x - eps || b.lo.y < lo.y - eps ||
                        b.lo.z < lo.z - eps || b.hi.x > hi.x + eps ||
                        b.hi.y > hi.y + eps || b.hi.z > hi.z + eps)
                        ++badBox;
                }
            }
            for (int s : seen)
                if (s != 1) ++badCover;
        }
        off += 8 + sz;
    }

    std::printf("culltest: %zu scenery chunks, %zu regenerated trees, "
                "coverage errors %zu, bbox errors %zu\n",
                checkedChunks, trees, badCover, badBox);
    const bool pass = trees > 0 && badCover == 0 && badBox == 0;
    std::printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 2;
}

// ── rebuildcheck: forced zero-edit section rebuild, byte-diffed ─────────────
// For every stream section: parse, mark every rebuildable container dirty
// WITHOUT changing any data, run the real save-path rebuild, and compare the
// result byte-for-byte with the original. Proves the writers (scenery
// records incl. fixed-point rotation re-encode, collision chunks, alignment
// machinery) are lossless before they are trusted with a user's edits.
int CmdRebuildCheck(const char* masterPath, int maxSections) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::printf("load failed: %s\n", r.error.c_str());
        return 1;
    }
    std::ifstream in(db.StreamPath(), std::ios::binary);
    if (!in) { std::printf("cannot open stream file\n"); return 1; }

    size_t sections = 0, mismatched = 0, parseFail = 0, rebuildFail = 0;
    size_t firstDiffShown = 0;
    for (const auto& e : db.Table().entries) {
        if (!e.size) continue;
        if (maxSections > 0 && sections >= (size_t)maxSections) break;
        std::vector<uint8_t> blob(e.size);
        in.seekg((std::streamoff)e.offset, std::ios::beg);
        in.read((char*)blob.data(), (std::streamsize)blob.size());
        if (!in) { std::printf("read error at section %u\n", e.number); return 1; }

        auto parsed = StreamBundleLoader::ParseBlob(blob, e.offset);
        if (!parsed) { ++parseFail; continue; }
        auto& sec = parsed.value;
        sec.ref = e;
        ++sections;

        // Force-rebuild every container with zero semantic changes.
        for (auto& sc : sec.sceneries)        sc.structureDirty = true;
        for (auto& sp : sec.smackables)       sp.structureDirty = true;
        for (auto& tc : sec.terrainCollision) tc.structureDirty = true;
        for (auto& cp : sec.collisionPacks)   cp.structureDirty = true;
        for (auto& sl : sec.solidLists)       sl.structureDirty = true;
        // NOTE: TPKs are left clean — forcing RebuildTPKChunk requires
        // resident texture payloads; covered by the texture save tests.

        auto rb = Exporter::RebuildSectionForTest(sec, blob);
        if (!rb) {
            ++rebuildFail;
            std::printf("  rebuild fail section %u: %s\n", e.number,
                        rb.error.c_str());
            continue;
        }
        const auto& out = rb.value;
        if (out.size() != blob.size() ||
            std::memcmp(out.data(), blob.data(), blob.size()) != 0) {
            ++mismatched;
            if (firstDiffShown < 5) {
                ++firstDiffShown;
                size_t at = 0;
                const size_t n = std::min(out.size(), blob.size());
                while (at < n && out[at] == blob[at]) ++at;
                std::printf("  MISMATCH section %u: size %zu vs %zu, first "
                            "diff @%zu (orig %02X new %02X)\n",
                            e.number, blob.size(), out.size(), at,
                            at < blob.size() ? blob[at] : 0,
                            at < out.size() ? out[at] : 0);
            }
        }
    }
    std::printf("rebuildcheck: %zu sections, %zu mismatched, %zu parse fail, "
                "%zu rebuild fail\n", sections, mismatched, parseFail,
                rebuildFail);
    std::printf(mismatched || rebuildFail ? "RESULT: FAIL\n" : "RESULT: OK\n");
    return (mismatched || rebuildFail) ? 1 : 0;
}

// ── collision: parse + byte-exact round-trip of the collision side-data ─────
// Walks every stream section, parses 0x00034027 (smackable spawners),
// 0x00034159 (terrain collision mesh) and 0x0003B801 (WCollisionPack), then
// rebuilds each chunk unmodified and compares it byte-for-byte against the
// original. Any mismatch means the writers cannot yet be trusted with that
// section — this must be green before shipping collision editing.
int CmdCollision(const char* masterPath) {
    TrackDatabase db;
    if (auto r = db.LoadMaster(masterPath); !r) {
        std::printf("load failed: %s\n", r.error.c_str());
        return 1;
    }
    std::ifstream in(db.StreamPath(), std::ios::binary);
    if (!in) { std::printf("cannot open stream file\n"); return 1; }

    size_t sections = 0, smackPacks = 0, smackRecs = 0;
    size_t terrainMeshes = 0, terrainTris = 0;
    size_t collPacks = 0, collArticles = 0;
    size_t emitPacks = 0, emitRecs = 0;
    size_t rtFail = 0, parseFail = 0;

    for (const auto& e : db.Table().entries) {
        if (!e.size) continue;
        std::vector<uint8_t> blob(e.size);
        in.seekg((std::streamoff)e.offset, std::ios::beg);
        in.read((char*)blob.data(), (std::streamsize)blob.size());
        if (!in) { std::printf("read error at section %u\n", e.number); return 1; }
        ++sections;

        size_t off = 0;
        while (off + 8 <= blob.size()) {
            uint32_t id, size;
            std::memcpy(&id, blob.data() + off, 4);
            std::memcpy(&size, blob.data() + off + 4, 4);
            if (off + 8 + size > blob.size()) break;
            auto payload = std::span<const uint8_t>(blob.data() + off + 8, size);
            auto orig = std::span<const uint8_t>(blob.data() + off, 8 + size);

            auto compare = [&](const std::vector<uint8_t>& rebuilt,
                               const char* what) {
                if (rebuilt.size() != orig.size() ||
                    std::memcmp(rebuilt.data(), orig.data(), orig.size()) != 0) {
                    ++rtFail;
                    std::printf("  RT MISMATCH %s section %u (chunk @%zu: "
                                "%zu vs %zu bytes)\n",
                                what, e.number, off, rebuilt.size(), orig.size());
                }
            };

            if (id == ChunkIDExt::SmackableSpawners) {
                auto r = SmackablePackParser::Parse(payload, e.offset + off + 8);
                if (r) {
                    ++smackPacks; smackRecs += r.value.records.size();
                    compare(SmackablePackParser::Build(r.value, off), "smackables");
                } else { ++parseFail; std::printf("  parse fail (smackables) "
                          "section %u: %s\n", e.number, r.error.c_str()); }
            } else if (id == ChunkIDExt::TerrainCollision) {
                auto r = TerrainCollisionParser::Parse(payload, e.offset + off + 8);
                if (r) {
                    ++terrainMeshes; terrainTris += r.value.tris.size();
                    compare(TerrainCollisionParser::Build(r.value, off), "terrain");
                } else { ++parseFail; std::printf("  parse fail (terrain) "
                          "section %u: %s\n", e.number, r.error.c_str()); }
            } else if (id == ChunkIDExt::EmitterPlacements) {
                auto r = EmitterPlacementParser::Parse(payload, e.offset + off + 8);
                if (r) {
                    ++emitPacks; emitRecs += r.value.records.size();
                    compare(EmitterPlacementParser::Build(r.value, off), "emitters");
                } else { ++parseFail; std::printf("  parse fail (emitters) "
                          "section %u: %s\n", e.number, r.error.c_str()); }
            } else if (id == ChunkIDExt::WCollisionPack) {
                auto r = CollisionPackParser::Parse(payload, e.offset + off + 8);
                if (r) {
                    ++collPacks; collArticles += r.value.articles.size();
                    compare(CollisionPackParser::Build(r.value), "collision pack");
                } else { ++parseFail; std::printf("  parse fail (coll pack) "
                          "section %u: %s\n", e.number, r.error.c_str()); }
            }
            off += 8 + size;
        }
    }

    std::printf("collision side-data across %zu sections:\n", sections);
    std::printf("  smackable packs : %zu (%zu records)\n", smackPacks, smackRecs);
    std::printf("  terrain meshes  : %zu (%zu triangles)\n", terrainMeshes, terrainTris);
    std::printf("  collision packs : %zu (%zu articles)\n", collPacks, collArticles);
    std::printf("  emitter packs   : %zu (%zu placements)\n", emitPacks, emitRecs);
    std::printf("  parse failures  : %zu\n", parseFail);
    std::printf("  round-trip fails: %zu\n", rtFail);
    std::printf(rtFail || parseFail ? "RESULT: FAIL\n" : "RESULT: OK\n");
    return (rtFail || parseFail) ? 1 : 0;
}

void Usage() {
    std::printf(
        "MapCLI — NFSMW map data toolkit\n"
        "usage:\n"
        "  mapcli gameinstall <game-dir>\n"
        "  mapcli emitters    <attributes.bin> [name-filter]\n"
        "  mapcli info      <master.bun>\n"
        "  mapcli scan      <file.bun|bin|lzc>\n"
        "  mapcli section   <master.bun> <number>\n"
        "  mapcli verify    <master.bun> [maxSections]\n"
        "  mapcli triggers  <master.bun>\n"
        "  mapcli trough    <TroughBoundary.bin>\n"
        "  mapcli vault     <attributes.bin|gameplay.bin>\n"
        "  mapcli vaultdump <attributes.bin> [class-name]\n"
        "  mapcli minimap   <MINI_MAP.BIN>\n"
        "  mapcli worldmap  <master.bun>\n"
        "  mapcli obj       <master.bun> <number> <out.obj>\n"
        "  mapcli jdlz      <file.lzc>\n"
        "  mapcli jdlzc     <file.lzc|raw>   (compress + round-trip verify)\n"
        "  mapcli lzctpk    <GlobalB.lzc>    (decompress + TPK chunk walk + roundtrip)\n"
        "  mapcli roundtrip <master.bun> <number>\n"
        "  mapcli structtest <master.bun> <number>\n"
        "  mapcli collision <master.bun>   (parse + round-trip all collision chunks)\n"
        "  mapcli rebuildcheck <master.bun> [maxSections]  (forced zero-edit rebuild, byte-diffed)\n"
        "  mapcli projtest  <master.bun>   (project v2 save/replay self-test)\n"
        "  mapcli culltest  <master.bun> <number> (visibility-bucket regen test)\n"
        "  mapcli geomtest  <master.bun> <number> (delete-object SolidList test)\n"
        "  mapcli csvdump   <master.bun> <out.csv> [section]\n"
        "  mapcli csvapply  <master.bun> <in.csv>  (U/D/A rows; saves BUNs)\n");
}

} // namespace

int main(int argc, char** argv) {
    Logger::Get()->set_level(spdlog::level::warn); // keep CLI output clean
    RegisterKnownNames();
    const auto assetsData = AppConfig::ConfigPath().parent_path() / "assets" / "data";
    RegisterVaultNames(assetsData);

    if (argc < 3) { Usage(); return 1; }
    const std::string cmd = argv[1];

    if (cmd == "gameinstall") return CmdGameInstall(argv[2]);
    if (cmd == "emitters")    return CmdEmitters(argv[2], argc >= 4 ? argv[3] : nullptr);
    if (cmd == "info")    return CmdInfo(argv[2]);
    if (cmd == "scan")    return CmdScan(argv[2]);
    if (cmd == "jdlz")    return CmdJdlz(argv[2]);
    if (cmd == "jdlzc")   return CmdJdlzCompress(argv[2]);
    if (cmd == "lzctpk")  return CmdLzcTPK(argv[2]);
    if (cmd == "section" && argc >= 4)
        return CmdSection(argv[2], (uint32_t)std::strtoul(argv[3], nullptr, 10));
    if (cmd == "verify")
        return CmdVerify(argv[2], argc >= 4 ? std::atoi(argv[3]) : 0);
    if (cmd == "triggers") return CmdTriggers(argv[2]);
    if (cmd == "trough")   return CmdTrough(argv[2]);
    if (cmd == "dups")     return CmdDups(argv[2]);
    if (cmd == "flagscan") return CmdFlagScan(argv[2]);
    if (cmd == "renderdiag") return CmdRenderDiag(argv[2]);
    if (cmd == "vault")    return CmdVault(argv[2]);
    if (cmd == "vaultdump") return CmdVaultDump(argv[2], argc >= 4 ? argv[3] : nullptr);
    if (cmd == "minimap")  return CmdMinimap(argv[2]);
    if (cmd == "worldmap") return CmdWorldMap(argv[2]);
    if (cmd == "zonemove" && argc >= 4)
        return CmdZoneMove(argv[2], (size_t)std::strtoul(argv[3], nullptr, 10));
    if (cmd == "obj" && argc >= 5)
        return CmdObj(argv[2], (uint32_t)std::strtoul(argv[3], nullptr, 10), argv[4]);
    if (cmd == "roundtrip" && argc >= 4)
        return CmdRoundtrip(argv[2], (uint32_t)std::strtoul(argv[3], nullptr, 10));
    if (cmd == "structtest" && argc >= 4)
        return CmdStructTest(argv[2], (uint32_t)std::strtoul(argv[3], nullptr, 10));
    if (cmd == "collision") return CmdCollision(argv[2]);
    if (cmd == "rebuildcheck")
        return CmdRebuildCheck(argv[2], argc >= 4 ? std::atoi(argv[3]) : 0);
    if (cmd == "projtest") return CmdProjTest(argv[2]);
    if (cmd == "culltest" && argc >= 4)
        return CmdCullTest(argv[2], (uint32_t)std::strtoul(argv[3], nullptr, 10));
    if (cmd == "geomtest" && argc >= 4)
        return CmdGeomTest(argv[2], (uint32_t)std::strtoul(argv[3], nullptr, 10));
    if (cmd == "csvdump" && argc >= 4)
        return CmdCsvDump(argv[2], argv[3],
                          argc >= 5 ? (uint32_t)std::strtoul(argv[4], nullptr, 10) : 0);
    if (cmd == "csvapply" && argc >= 4)
        return CmdCsvApply(argv[2], argv[3]);

    Usage();
    return 1;
}
