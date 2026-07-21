#include "formats/SolidList.h"
#include "core/Logger.h"
#include "core/StringHash.h"
#include <cstring>
#include <algorithm>

namespace nfsmw {

namespace {

/// Shading group record, 104 bytes (see SolidList.h for field map).
struct ShadingGroupRec {
    glm::vec3 bbMin{}, bbMax{};
    uint8_t   texIdx[5]{};
    uint8_t   shaderIdx = 0;
    uint32_t  texCount  = 0;
    uint32_t  fvfFlags  = 0;
    uint32_t  vertexCount = 0;
    uint32_t  triCount    = 0;
    uint32_t  firstIndex  = 0;
    uint32_t  indexCount  = 0;
};
constexpr size_t kGroupRecSize = 104;

ShadingGroupRec ReadGroup(std::span<const uint8_t> d) {
    ShadingGroupRec g;
    auto rdF = [&](size_t off) { float v; std::memcpy(&v, d.data() + off, 4); return v; };
    auto rdU = [&](size_t off) { uint32_t v; std::memcpy(&v, d.data() + off, 4); return v; };
    g.bbMin = { rdF(0), rdF(4), rdF(8) };
    g.bbMax = { rdF(12), rdF(16), rdF(20) };
    for (int i = 0; i < 5; ++i) g.texIdx[i] = d[24 + i];
    g.shaderIdx   = d[29];
    g.texCount    = rdU(48);
    g.fvfFlags    = rdU(56);
    g.vertexCount = rdU(60);
    g.triCount    = rdU(64);
    g.firstIndex  = rdU(68);
    g.indexCount  = rdU(92);
    return g;
}

/// Vertex stride hinted by the FVF flags, verified against retail data.
///
/// World solids use two layouts, distinguished by a single bit:
///   • 0x00200000 set  → 60-byte (pos + normal + colour + uv + tangent), e.g.
///                       0x2A4000, 0x224000, 0x22C000, 0x2A4040, 0x224012 …
///   • 0x00004000 set  → 36-byte (pos + normal + colour + uv), e.g.
///                       0x4000, 0xC000, 0x4008, 0x4012, 0x4040 …
/// The remaining low/high flag bits (0x8000, 0x40, 0x12, 0x08, 0x02 …) are
/// per-group render flags that do NOT change the stride. The earlier table
/// mis-mapped 0xC000 → 72 and returned 0 for the 0x..40 / 0x..C000 variants,
/// which produced coincidental wrong fits; this bit test matches every FVF
/// observed across all 720 retail sections. Unknown layouts return 0 so the
/// caller derives the stride from the buffer size instead.
uint32_t StrideForFVF(uint32_t fvf) {
    if (fvf & 0x00200000u) return 60;
    if (fvf & 0x00004000u) return 36;
    return 0; // unknown - derive from buffer size
}

/// Plausible world-vertex strides (multiples of 4, position-first layouts).
constexpr uint32_t kStrideCandidates[] = { 36, 60, 24, 48, 72, 28, 32, 40, 44, 52, 56, 64, 80, 96 };

/// One vertex-buffer chunk, kept RAW (not pad-stripped). Stripping leading
/// 0x11 bytes is unsafe here: a buffer whose first real byte is 0x11 (the low
/// byte of the first vertex position) would lose a byte and every fit would
/// then be one short. We keep the raw span and the leading-0x11 count, and let
/// the fitter try both interpretations.
struct VBData {
    std::span<const uint8_t> raw;
    uint32_t                 pad = 0;  ///< count of leading 0x11 bytes
};

/// Assignment of a run of shading groups to one vertex buffer.
struct VBAssignment {
    size_t   firstGroup = 0;
    size_t   groupCount = 0;
    uint32_t stride     = 0;
    uint32_t byteOffset = 0;  ///< where the run's vertices start within vb.raw
};

/// Fit: starting at group `gi`, find a stride and a consecutive run of groups
/// whose summed vertex data fills the tail of the vertex buffer.
///
/// Vertex data is right-aligned behind a run of 0x11 alignment bytes:
///   [ 0x11 × lead ][ V vertices × stride ]   with lead + V*stride == raw.size()
/// We do NOT trust the counted 0x11 length as the data offset, because the
/// data's own first byte (low byte of the first position) can also be 0x11,
/// making the count one (or a few) too high. Instead the authoritative
/// per-group vertex counts pin `need = V*stride`, and the implied
/// `lead = raw.size() - need` is accepted when it falls within the counted
/// alignment run (`lead <= pad`). Because real alignment pads are tiny next to
/// a group's data, this cannot mis-split a multi-group buffer.
bool FitGroupsToVB(const std::vector<ShadingGroupRec>& groups, size_t gi,
                   const VBData& vb, VBAssignment& out, bool requireAll = false) {
    const uint64_t cap = vb.raw.size();
    // Prefer the stride hinted by the first group's FVF, then fall back.
    std::vector<uint32_t> candidates;
    if (uint32_t hint = StrideForFVF(groups[gi].fvfFlags))
        candidates.push_back(hint);
    for (uint32_t s : kStrideCandidates)
        if (candidates.empty() || s != candidates[0])
            candidates.push_back(s);

    // `requireAll`: only accept a fit that consumes EVERY remaining group.
    // Set for single-vertex-buffer objects, where all groups must share the one
    // buffer. Without it, the FVF-hinted stride can win a spurious partial fit
    // at the wrong stride (a treeline's group-0 FVF 0x224008 decodes 60-byte
    // and fits 2 of its 3 groups, lead 20; the mesh is really 36-byte and all 3
    // fit, lead 68) — the old first-match took the 60-byte partial and every
    // vertex decoded to ~1e38, stretching triangles across the screen.
    const size_t remaining = groups.size() - gi;
    VBAssignment best{};
    bool have = false;
    auto leadDist = [&](uint32_t l) { return l > vb.pad ? l - vb.pad : vb.pad - l; };
    for (uint32_t s : candidates) {
        uint64_t sum = 0;
        for (size_t k = 0; gi + k < groups.size(); ++k) {
            sum += groups[gi + k].vertexCount;
            const uint64_t need = sum * s;
            if (need > cap) break;
            const uint64_t lead = cap - need;
            if (lead > vb.pad) continue;
            if (requireAll) {
                if (k + 1 != remaining) continue;         // complete fits only
                VBAssignment cand{ gi, k + 1, s, (uint32_t)lead };
                if (!have || leadDist(cand.byteOffset) < leadDist(best.byteOffset)) {
                    best = cand; have = true;
                }
            } else {
                out = { gi, k + 1, s, (uint32_t)lead };    // old first-fit
                return true;
            }
        }
    }
    if (have) { out = best; return true; }
    return false;
}

void DecodeVertices(std::span<const uint8_t> vb, uint32_t stride, uint32_t count,
                    std::vector<SolidMeshVertex>& out) {
    out.resize(count);
    const bool hasNormal = stride >= 36;
    const size_t colorOff = hasNormal ? 24 : 12;
    const size_t uvOff    = hasNormal ? 28 : 16;

    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* src = vb.data() + size_t(i) * stride;
        SolidMeshVertex& v = out[i];
        std::memcpy(v.pos, src, 12);
        if (hasNormal) std::memcpy(v.normal, src + 12, 12);
        else { v.normal[0] = 0; v.normal[1] = 0; v.normal[2] = 1; }
        // D3DCOLOR is stored B,G,R,A - swizzle to RGBA.
        const uint8_t* c = src + colorOff;
        v.color[0] = c[2]; v.color[1] = c[1]; v.color[2] = c[0]; v.color[3] = c[3];
        std::memcpy(v.uv, src + uvOff, 8);
    }
}

SimSurface ClassifySurface(const std::string& mn) {
    // Issue #10 fix: avoid heap-allocating a lowercased copy for every mesh.
    // Use a case-insensitive search with a comparator projection instead.
    auto iCmp = [](unsigned char a, unsigned char b) {
        return std::tolower(a) == std::tolower(b);
    };
    auto hasL = [&](const char* needle) {
        std::string_view n(needle);
        return std::search(mn.begin(), mn.end(), n.begin(), n.end(), iCmp) != mn.end();
    };
    if (hasL("asphalt") || hasL("road")) return SimSurface::Asphalt;
    if (hasL("concrete") || hasL("cement")) return SimSurface::Concrete;
    if (hasL("grass"))   return SimSurface::Grass;
    if (hasL("dirt"))    return SimSurface::Dirt;
    if (hasL("gravel"))  return SimSurface::Gravel;
    if (hasL("sand"))    return SimSurface::Sand;
    if (hasL("water"))   return SimSurface::Water;
    if (hasL("metal"))   return SimSurface::Metal;
    if (hasL("wood"))    return SimSurface::Wood;
    if (hasL("brick"))   return SimSurface::Concrete;
    return SimSurface::Unknown;
}

void IterateChunks(std::span<const uint8_t> data,
                   const std::function<void(uint32_t, std::span<const uint8_t>, size_t)>& fn) {
    size_t off = 0;
    while (off + sizeof(ChunkHeader) <= data.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, data.data() + off, sizeof(hdr));
        if (off + sizeof(hdr) + hdr.size > data.size()) break;
        fn(hdr.id, data.subspan(off + sizeof(hdr), hdr.size), off + sizeof(hdr));
        off += sizeof(hdr) + hdr.size;
    }
}

} // namespace

// ----------------------------------------------------------------------------
Result<SolidList> SolidListParser::Parse(std::span<const uint8_t> payload, uint64_t absOffset) {
    SolidList list;
    int warnings = 0;

    IterateChunks(payload, [&](uint32_t id, std::span<const uint8_t> p, size_t rel) {
        switch (id) {
            case ChunkID::GeometryInfo: {
                IterateChunks(p, [&](uint32_t id2, std::span<const uint8_t> p2, size_t) {
                    if (id2 == ChunkID::GeometryInfoHeader && p2.size() > 16) {
                        // Class/file name is a C string at +16.
                        const char* s = reinterpret_cast<const char*>(p2.data() + 16);
                        size_t maxLen = p2.size() - 16;
                        list.sectionName.assign(s, strnlen(s, maxLen));
                    } else if (id2 == ChunkID::GeometryHashTable) {
                        size_t n = p2.size() / 8;
                        list.hashTable.reserve(n);
                        for (size_t i = 0; i < n; ++i) {
                            uint32_t h;
                            std::memcpy(&h, p2.data() + i * 8, 4);
                            list.hashTable.push_back(h);
                        }
                    }
                });
                break;
            }
            case ChunkID::GeometryObject: {
                auto obj = ParseObject(p, absOffset + rel, warnings);
                if (obj) {
                    list.objects.push_back(std::move(obj.value));
                } else {
                    ++warnings;
                    LOG_WARN("SolidList: object parse error: {}", obj.error);
                }
                break;
            }
            default:
                break; // null/alignment chunks
        }
    });

    list.parseWarnings = warnings;
    LOG_DEBUG("SolidList '{}': {} objects, {} verts, {} tris, {} warnings",
              list.sectionName, list.objects.size(),
              list.TotalVertexCount(), list.TotalTriCount(), warnings);
    return Result<SolidList>::Ok(std::move(list));
}

// ----------------------------------------------------------------------------
Result<SolidObject> SolidListParser::ParseObject(std::span<const uint8_t> payload,
                                                 uint64_t absOffset, int& warnings) {
    SolidObject obj;

    IterateChunks(payload, [&](uint32_t id, std::span<const uint8_t> p, size_t rel) {
        switch (id) {
            case ChunkID::GeometryObjectHeader: {
                // Strip 0x11 alignment padding, remember the patch offset.
                size_t pad = 0;
                while (pad < p.size() && p[pad] == kChunkPadByte) ++pad;
                auto d = p.subspan(pad);
                if (d.size() < 160) { ++warnings; return; }

                obj.headerFileOffset = absOffset + rel + pad;

                BinaryReader r(d);
                r.Skip(12);                       // zeros
                r.ReadU32();                      // version (0x16)
                obj.nameHash = r.ReadU32();
                obj.numTris  = r.ReadU32();
                obj.flags    = r.ReadU32();
                r.ReadU32();                      // zero
                glm::vec4 bmin = r.ReadVec4();
                glm::vec4 bmax = r.ReadVec4();
                obj.bbox.min = glm::vec3(bmin);
                obj.bbox.max = glm::vec3(bmax);
                obj.transform = r.ReadMat4();
                r.Skip(32);                       // runtime pointers / params
                // Name: remainder of the chunk, null-terminated.
                obj.name = r.ReadCString(d.size() - r.Pos()); // Issue #12 fix: removed +1 overshoot
                if (obj.name.empty()) {
                    char buf[16];
                    std::snprintf(buf, sizeof(buf), "0x%08X", obj.nameHash);
                    obj.name = buf;
                }
                HashResolver::Instance().RegisterHash(obj.nameHash, obj.name);
                break;
            }
            case ChunkID::GeometryTextureRefs: {
                size_t n = p.size() / 8;
                obj.textureHashes.reserve(n);
                for (size_t i = 0; i < n; ++i) {
                    uint32_t h;
                    std::memcpy(&h, p.data() + i * 8, 4);
                    obj.textureHashes.push_back(h);
                }
                break;
            }
            case ChunkID::GeometryMesh:
                ParseMeshContainer(p, obj, warnings);
                break;
            default:
                break;
        }
    });

    if (obj.name.empty() && obj.meshes.empty())
        return Result<SolidObject>::Err("empty 0x80134010 container");
    return Result<SolidObject>::Ok(std::move(obj));
}

// ----------------------------------------------------------------------------
void SolidListParser::ParseMeshContainer(std::span<const uint8_t> payload, SolidObject& obj,
                                         int& warnings) {
    std::vector<ShadingGroupRec> groups;
    std::vector<VBData>          vertexBuffers;
    std::span<const uint8_t>     indexData;
    std::vector<std::string>     materialNames;

    // The mesh header (0x00134900) declares the authoritative group count,
    // which we use to find the shading-group array's true start (see below).
    uint32_t                 hdrNumGroups = 0;
    std::span<const uint8_t> groupChunk;   ///< raw 0x00134B02 payload (pre-strip)

    IterateChunks(payload, [&](uint32_t id, std::span<const uint8_t> p, size_t) {
        switch (id) {
            case ChunkID::MeshHeader: {
                // The header starts with two zero dwords, so a plain pad-strip
                // is safe here; numGroups is the dword at +16.
                auto d = StripAlignPad(p);
                if (d.size() >= 20) std::memcpy(&hdrNumGroups, d.data() + 16, 4);
                break;
            }
            case ChunkID::MeshShadingGroups:
                groupChunk = p;            // parsed after iteration (needs numGroups)
                break;
            case ChunkID::MeshVertices: {
                uint32_t pad = 0;
                while (pad < p.size() && p[pad] == kChunkPadByte) ++pad;
                vertexBuffers.push_back({ p, pad });
                break;
            }
            case ChunkID::MeshIndices:
                indexData = StripAlignPad(p);
                break;
            case ChunkID::MeshMaterialName: {
                const char* s = reinterpret_cast<const char*>(p.data());
                std::string name(s, strnlen(s, p.size()));
                if (!name.empty()) materialNames.push_back(std::move(name));
                break;
            }
            default:
                break;
        }
    });

    // -- Parse shading-group records ------------------------------------------
    // The 0x00134B02 payload is numGroups × 104 bytes, optionally preceded by a
    // few 0x11 alignment bytes. We derive the lead from the authoritative count
    // rather than blindly stripping 0x11: when the first record's first byte
    // (low byte of bbMin.x) is itself 0x11, a blind strip eats a real byte and
    // shifts every record into garbage (billion-vertex counts, bogus FVFs).
    {
        const size_t recsBytes = size_t(hdrNumGroups) * kGroupRecSize;
        size_t lead;
        if (hdrNumGroups && groupChunk.size() >= recsBytes &&
            groupChunk.size() - recsBytes < kGroupRecSize) {
            lead = groupChunk.size() - recsBytes;        // exact leading pad (often 0)
        } else {
            lead = groupChunk.size() - StripAlignPad(groupChunk).size(); // fallback
        }
        auto d = groupChunk.subspan(std::min(lead, groupChunk.size()));
        for (size_t off = 0; off + kGroupRecSize <= d.size(); off += kGroupRecSize)
            groups.push_back(ReadGroup(d.subspan(off, kGroupRecSize)));
    }

    if (groups.empty()) return;

    const size_t totalIndices = indexData.size() / 2;

    // -- Assign vertex buffers to consecutive group runs (exact byte fit) ----
    struct GroupSlot {
        std::span<const uint8_t> vb;          ///< raw VB payload
        uint32_t stride      = 0;
        uint32_t byteOffset  = 0;             ///< byte where this group's verts begin
        uint32_t vertsBefore = 0;             ///< verts before it within the VB
        uint32_t countOverride = 0;           ///< decode this many verts instead of
                                              ///< the group's own count (shared-VB salvage)
        bool     valid       = false;
    };
    std::vector<GroupSlot> slots(groups.size());

    std::vector<bool> vbUsed(vertexBuffers.size(), false);
    size_t gi = 0;
    while (gi < groups.size()) {
        bool assigned = false;
        // Try every unused vertex buffer (order is usually sequential, but a
        // few retail objects interleave them).
        for (size_t vbi = 0; vbi < vertexBuffers.size() && !assigned; ++vbi) {
            if (vbUsed[vbi]) continue;
            VBAssignment assign;
            const bool requireAll = (vertexBuffers.size() == 1);
            if (FitGroupsToVB(groups, gi, vertexBuffers[vbi], assign, requireAll)) {
                uint32_t cursorBytes = assign.byteOffset;
                uint32_t cursorVerts = 0;
                for (size_t k = 0; k < assign.groupCount; ++k) {
                    auto& slot = slots[gi + k];
                    slot.vb          = vertexBuffers[vbi].raw;
                    slot.stride      = assign.stride;
                    slot.byteOffset  = cursorBytes;
                    slot.vertsBefore = cursorVerts;
                    slot.valid       = true;
                    cursorBytes += groups[gi + k].vertexCount * assign.stride;
                    cursorVerts += groups[gi + k].vertexCount;
                }
                vbUsed[vbi] = true;
                gi += assign.groupCount;
                assigned = true;
            }
        }
        if (assigned) continue;

        // No fit anywhere with a known stride: salvage a single group by
        // deriving an arbitrary plausible stride from the buffer size, trying
        // each leading-pad offset within the counted alignment run.
        const auto& g = groups[gi];
        for (size_t vbi = 0; vbi < vertexBuffers.size() && !slots[gi].valid; ++vbi) {
            if (vbUsed[vbi] || !g.vertexCount) continue;
            const VBData& vb = vertexBuffers[vbi];
            for (uint32_t lead = 0; lead <= vb.pad && !slots[gi].valid; ++lead) {
                if (vb.raw.size() < lead) break;
                const size_t data = vb.raw.size() - lead;
                if (data % g.vertexCount) continue;
                uint32_t s = (uint32_t)(data / g.vertexCount);
                // 24 = minimum plausible stride (pos[12] + uv[8] = 20, → 24).
                // 128 = maximum known stride (full FVF skinning layout).
                if (s >= 24 && s <= 128) {
                    slots[gi] = { vb.raw, s, lead, 0, 0, true };
                    vbUsed[vbi] = true;
                }
            }
        }
        if (!slots[gi].valid) {
            // Shared-buffer salvage: the shading-group array declares more
            // groups than there are vertex buffers (e.g. 4 groups, 3 VBs).
            // The orphan group has no dedicated buffer; it indexes into a peer
            // group's buffer through its own index range. Validate the guess
            // with the orphan's ACTUAL indices: adopt a peer's buffer only if
            // every orphan index lands inside that buffer's vertex capacity.
            size_t ifirst = g.firstIndex;
            size_t icount = g.indexCount ? g.indexCount : size_t(g.triCount) * 3;
            if (ifirst < totalIndices) {
                icount = std::min(icount, totalIndices - ifirst);
                uint16_t maxIdx = 0;
                for (size_t k = 0; k < icount; ++k) {
                    uint16_t v;
                    std::memcpy(&v, indexData.data() + (ifirst + k) * 2, 2);
                    maxIdx = std::max(maxIdx, v);
                }
                const uint32_t hint = StrideForFVF(g.fvfFlags);
                for (size_t pi = 0; pi < gi && !slots[gi].valid; ++pi) {
                    const auto& peer = slots[pi];
                    if (!peer.valid) continue;
                    if (hint && peer.stride != hint) continue;   // format must agree
                    const uint32_t runStart =
                        peer.byteOffset - peer.vertsBefore * peer.stride;
                    const uint32_t capacity =
                        (uint32_t)((peer.vb.size() - runStart) / peer.stride);
                    if (icount && maxIdx < capacity) {
                        slots[gi] = { peer.vb, peer.stride, runStart, 0,
                                      uint32_t(maxIdx) + 1, true };
                        LOG_DEBUG("SolidObject '{}': group {} salvaged onto peer "
                                  "group {}'s vertex buffer ({} verts decoded)",
                                  obj.name, gi, pi, maxIdx + 1);
                    }
                }
            }
        }
        if (!slots[gi].valid) {
            LOG_WARN("SolidObject '{}': group {} has no dedicated vertex buffer "
                     "(fvf 0x{:X}, {} VBs, {} verts) — no peer buffer validated; skipped",
                     obj.name, gi, g.fvfFlags, vertexBuffers.size(),
                     g.vertexCount);
            ++warnings;
        }
        ++gi;
    }

    // -- Build one SolidMesh per shading group --------------------------------
    for (size_t i = 0; i < groups.size(); ++i) {
        const auto& g    = groups[i];
        const auto& slot = slots[i];
        if (!slot.valid) { ++warnings; continue; }

        SolidMesh mesh;
        mesh.bbox.min     = g.bbMin;
        mesh.bbox.max     = g.bbMax;
        mesh.fvfFlags     = g.fvfFlags;
        mesh.strideInFile = slot.stride;

        const size_t vbBytes = slot.vb.size();
        uint32_t count = slot.countOverride ? slot.countOverride : g.vertexCount;
        if (size_t(slot.byteOffset) + size_t(count) * slot.stride > vbBytes) {
            const size_t avail = vbBytes > slot.byteOffset
                ? (vbBytes - slot.byteOffset) / slot.stride : 0;
            count = (uint32_t)avail;
            ++warnings;
        }
        DecodeVertices(slot.vb.subspan(slot.byteOffset, size_t(count) * slot.stride),
                       slot.stride, count, mesh.vertices);

        // -- Resolve index range --
        size_t first  = g.firstIndex;
        size_t icount = g.indexCount ? g.indexCount : size_t(g.triCount) * 3;
        if (first + icount > totalIndices) {
            icount = totalIndices > first ? totalIndices - first : 0;
            ++warnings;
        }
        mesh.indices.resize(icount);
        if (icount)
            std::memcpy(mesh.indices.data(), indexData.data() + first * 2, icount * 2);

        // Indices may be group-relative or VB-absolute; normalise to relative.
        if (!mesh.indices.empty() && !mesh.vertices.empty()) {
            uint16_t maxIdx = 0, minIdx = 0xFFFF;
            for (uint16_t idx : mesh.indices) {
                maxIdx = std::max(maxIdx, idx);
                minIdx = std::min(minIdx, idx);
            }
            if (maxIdx >= mesh.vertices.size() && slot.vertsBefore > 0 &&
                minIdx >= slot.vertsBefore &&
                maxIdx < slot.vertsBefore + mesh.vertices.size()) {
                for (auto& idx : mesh.indices)
                    idx = (uint16_t)(idx - slot.vertsBefore);
                maxIdx = (uint16_t)(maxIdx - slot.vertsBefore);
            }
            if (maxIdx >= mesh.vertices.size()) {
                mesh.indexOutOfRange = true;
                ++warnings;
            }
        }

        // -- Texture / material --
        if (g.texIdx[0] < obj.textureHashes.size())
            mesh.textureHash = obj.textureHashes[g.texIdx[0]];
        if (i < materialNames.size())
            mesh.materialName = materialNames[i];
        else if (!materialNames.empty())
            mesh.materialName = materialNames.front();
        mesh.surface = ClassifySurface(mesh.materialName);

        obj.meshes.push_back(std::move(mesh));
    }
}

} // namespace nfsmw
