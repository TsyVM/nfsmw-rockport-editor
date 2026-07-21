#include <unordered_set>
#include "editor/Exporter.h"
#include "formats/ScenerySection.h"
#include "core/Logger.h"
#include <fstream>
#include <cstring>
#include <algorithm>
#include <map>
#include <set>

namespace nfsmw {

namespace {

/// RAII guard that removes a .tmp file on scope exit unless committed.
/// Ensures the temporary is never orphaned if an early return or exception
/// fires after the file has been opened but before the rename succeeds.
struct TmpFileGuard {
    std::filesystem::path path;
    bool committed = false;
    ~TmpFileGuard() {
        if (!committed && !path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
            // Ignore ec: we are already on a failure path.
        }
    }
};

bool WriteAt(std::fstream& f, uint64_t offset, const void* data, size_t size) {
    f.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
    f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(f);
}

void AppendU32(std::vector<uint8_t>& v, uint32_t x) {
    const size_t n = v.size();
    v.resize(n + 4);
    std::memcpy(v.data() + n, &x, 4);
}

void AppendChunk(std::vector<uint8_t>& v, uint32_t id, const std::vector<uint8_t>& payload) {
    AppendU32(v, id);
    AppendU32(v, (uint32_t)payload.size());
    v.insert(v.end(), payload.begin(), payload.end());
}

/// Serialize one 64-byte scenery instance record.
void WriteInstanceRecord(std::vector<uint8_t>& v, const SceneryInstance& inst) {
    uint8_t rec[64] = {};
    ScenerySectionParser::PatchInstanceTransform(rec, inst);   // bounds, pos, rot
    std::memcpy(rec + 24, &inst.flagsA, 4);
    std::memcpy(rec + 28, &inst.flagsB, 4);
    std::memcpy(rec + 62, &inst.infoIndex, 2);
    v.insert(v.end(), rec, rec + 64);
}

/// Bytes of 0x11 padding needed so `offset` reaches the next 16-byte boundary
/// (0 when already aligned) — mirrors the retail loaders' (ptr+0x17) & ~0xF.
uint32_t PadTo16(uint64_t offset) {
    return (uint32_t)((16 - (offset & 15)) & 15);
}

/// Has the live-instance set changed since the section was parsed? (Any
/// editor-added instance, or any on-disk instance flagged deleted.) When
/// true the 0x00034105 visibility buckets index the wrong instances and must
/// be regenerated — a stale tree is exactly the "my new object pops out of
/// view / my deleted object still occupies a bucket" class of in-game bug.
bool CullTreeStale(const ScenerySection& sc) {
    if (sc.cullTreeStale) return true;      // far-move flag from SaveInPlace
    for (const auto& inst : sc.instances) {
        if (!inst.deleted && inst.fileOffset == 0) return true;   // added
        if (inst.deleted && inst.fileOffset != 0)  return true;   // deleted
    }
    // Index remap check: after any historical delete the live order differs
    // from the on-disk order the buckets index.
    size_t live = 0;
    for (const auto& inst : sc.instances)
        if (!inst.deleted) ++live;
    if (live != sc.instances.size()) return true;
    return false;
}

/// Regenerate the 0x00034105 payload from the live instances: sort by X then
/// bucket in groups of <= 5 (spatially coherent enough for the game's
/// coarse per-bucket test), each node's bbox = union of its members' world
/// AABBs. Indices refer to the REBUILT instance order (deleted slots
/// skipped), matching what BuildSceneryChunk emits into 0x00034103.
std::vector<uint8_t> BuildCullTreePayload(const ScenerySection& sc) {
    struct Item { uint16_t idx; glm::vec3 lo, hi; float sortX; };
    std::vector<Item> items;
    uint16_t liveIdx = 0;
    for (const auto& inst : sc.instances) {
        if (inst.deleted) continue;
        Item it;
        it.idx = liveIdx++;
        if (inst.bounds.Valid()) { it.lo = inst.bounds.min; it.hi = inst.bounds.max; }
        else { it.lo = inst.position - glm::vec3(1.0f);
               it.hi = inst.position + glm::vec3(1.0f); }
        it.sortX = (it.lo.x + it.hi.x) * 0.5f;
        items.push_back(it);
    }
    std::sort(items.begin(), items.end(),
              [](const Item& a, const Item& b) { return a.sortX < b.sortX; });

    std::vector<uint8_t> out;
    out.reserve(((items.size() + kCullNodeCapacity - 1) / kCullNodeCapacity) *
                kCullNodeSize);
    for (size_t at = 0; at < items.size(); at += kCullNodeCapacity) {
        const size_t n = std::min(kCullNodeCapacity, items.size() - at);
        glm::vec3 lo = items[at].lo, hi = items[at].hi;
        for (size_t i = 1; i < n; ++i) {
            lo = glm::min(lo, items[at + i].lo);
            hi = glm::max(hi, items[at + i].hi);
        }
        uint8_t rec[kCullNodeSize] = {};
        std::memcpy(rec + 0,  &lo, 12);
        std::memcpy(rec + 12, &hi, 12);
        const uint16_t cnt = (uint16_t)n;
        std::memcpy(rec + 24, &cnt, 2);
        for (size_t i = 0; i < n; ++i)
            std::memcpy(rec + 26 + i * 2, &items[at + i].idx, 2);
        out.insert(out.end(), rec, rec + kCullNodeSize);
    }
    return out;
}

/// Rebuild a full 0x80034100 chunk (header + payload), preserving original
/// child order. `instRelOffsets` receives payload-relative offsets of each
/// surviving instance record (same order as the survivors).
///
/// `chunkStartOffset` is the section-relative offset the scenery chunk's
/// 8-byte header will be written at. The instance records MUST land on a
/// 16-byte boundary (verified on all retail sections; the game aligns with
/// (ptr+0x17) & ~0xF), so the 0x11 padding is recomputed for the chunk's new
/// position instead of reusing the original pad — reusing it silently
/// misaligned every instance record whenever an info record (72 bytes,
/// not a multiple of 16) was added, corrupting the section in-game.
std::vector<uint8_t> BuildSceneryChunk(const ScenerySection& sc,
                                       std::vector<uint32_t>& instRelOffsets,
                                       uint64_t chunkStartOffset) {
    std::vector<uint8_t> payload;
    size_t preservedIdx = 0;
    instRelOffsets.clear();

    for (uint32_t id : sc.childOrder) {
        switch (id) {
            case ChunkID::SceneryHeader:
                AppendChunk(payload, id, sc.headerRaw);
                break;
            case ChunkID::SceneryInfos: {
                std::vector<uint8_t> buf;
                buf.reserve(sc.infos.size() * 72);
                for (const auto& info : sc.infos) {
                    uint8_t rec[72] = {};
                    std::memcpy(rec, info.raw.data(),
                                std::min<size_t>(info.raw.size(), 72));
                    buf.insert(buf.end(), rec, rec + 72);
                }
                AppendChunk(payload, id, buf);
                break;
            }
            case ChunkID::SceneryInstances: {
                std::vector<uint8_t> buf;
                // Absolute (= section-relative; sections are 2048-aligned)
                // offset of this child's payload: scenery header (8) +
                // children so far + this child's own header (8).
                const uint64_t instPayloadAbs =
                    chunkStartOffset + 8 + payload.size() + 8;
                buf.insert(buf.end(), PadTo16(instPayloadAbs), kChunkPadByte);
                for (const auto& inst : sc.instances) {
                    if (inst.deleted) continue;
                    // payload-relative = current payload size + 8 (this chunk's
                    // header) + position inside this chunk's payload
                    instRelOffsets.push_back(
                        (uint32_t)(payload.size() + 8 + buf.size()));
                    WriteInstanceRecord(buf, inst);
                }
                AppendChunk(payload, id, buf);
                break;
            }
            case ChunkID::SceneryTreeNodes: {
                // Visibility buckets: regenerate when the live-instance set
                // changed, otherwise keep the original bytes (zero-edit
                // rebuilds stay byte-exact).
                const RawChunk* orig = nullptr;
                if (preservedIdx < sc.preserved.size() &&
                    sc.preserved[preservedIdx].id == id)
                    orig = &sc.preserved[preservedIdx++];
                else
                    for (const auto& pc : sc.preserved)
                        if (pc.id == id) { orig = &pc; break; }
                if (CullTreeStale(sc)) {
                    AppendChunk(payload, id, BuildCullTreePayload(sc));
                } else if (orig) {
                    AppendChunk(payload, id, orig->data);
                }
                break;
            }
            default: {
                if (preservedIdx < sc.preserved.size() &&
                    sc.preserved[preservedIdx].id == id) {
                    AppendChunk(payload, id, sc.preserved[preservedIdx].data);
                    ++preservedIdx;
                } else {
                    // Order mismatch fallback: find by id.
                    for (size_t i = 0; i < sc.preserved.size(); ++i) {
                        if (sc.preserved[i].id == id) {
                            AppendChunk(payload, id, sc.preserved[i].data);
                            break;
                        }
                    }
                }
                break;
            }
        }
    }

    std::vector<uint8_t> out;
    out.reserve(payload.size() + 8);
    AppendU32(out, ChunkID::ScenerySection);
    AppendU32(out, (uint32_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// ─── TPK rebuild ─────────────────────────────────────────────────────────────
uint32_t FormatToFourCC(TexFormat f) {
    switch (f) {
        case TexFormat::DXT1: return 0x31545844;  // 'DXT1'
        case TexFormat::DXT3: return 0x33545844;
        case TexFormat::DXT5: return 0x35545844;
        case TexFormat::ARGB32: return 0x15;      // D3DFMT_A8R8G8B8
        default: return 0;
    }
}

/// Rebuild a full 0xB3300000 chunk with replaced texture data. The pixel
/// blob is reassembled (original slices for untouched textures, imported
/// bytes for replaced ones) and every entry's offset/size/dims are patched.
/// `newOffsets` receives each texture's new data offset; `newDataRawRel`
/// the payload-relative offset of the post-pad pixel blob.
std::vector<uint8_t> RebuildTPKChunk(const TPKBlock& tpk,
                                     std::span<const uint8_t> original,
                                     std::vector<uint32_t>& newOffsets,
                                     uint64_t& newDataRawRel) {
    // Locate the original raw pixel payload (for untouched slices).
    std::span<const uint8_t> origPayload = original.subspan(8);
    std::span<const uint8_t> origRaw;
    size_t origRawPad = 0;
    {
        size_t off = 0;
        while (off + 8 <= origPayload.size()) {
            uint32_t id, size;
            std::memcpy(&id, origPayload.data() + off, 4);
            std::memcpy(&size, origPayload.data() + off + 4, 4);
            if (off + 8 + size > origPayload.size()) break;
            if (id == ChunkID::TPKData) {
                auto p = origPayload.subspan(off + 8, size);
                size_t o2 = 0;
                while (o2 + 8 <= p.size()) {
                    uint32_t id2, s2;
                    std::memcpy(&id2, p.data() + o2, 4);
                    std::memcpy(&s2, p.data() + o2 + 4, 4);
                    if (o2 + 8 + s2 > p.size()) break;
                    if (id2 == ChunkID::TPKDataRaw) {
                        auto raw = p.subspan(o2 + 8, s2);
                        size_t pad = 0;
                        while (pad < raw.size() && raw[pad] == kChunkPadByte) ++pad;
                        origRawPad = pad;
                        origRaw = raw.subspan(pad);
                    }
                    o2 += 8 + s2;
                }
            }
            off += 8 + size;
        }
    }

    // New pixel blob + per-texture offsets.
    std::vector<uint8_t> blob;
    newOffsets.assign(tpk.textures.size(), 0);
    for (size_t i = 0; i < tpk.textures.size(); ++i) {
        const auto& t = tpk.textures[i];
        // 128-byte alignment within the blob keeps the GPU-friendly layout.
        while (blob.size() % 128) blob.push_back(0);
        newOffsets[i] = (uint32_t)blob.size();
        if (t.replaced) {
            blob.insert(blob.end(), t.data.begin(), t.data.end());
        } else if (t.fileDataOffset + (uint64_t)t.fileDataSize <= origRaw.size()) {
            blob.insert(blob.end(),
                        origRaw.begin() + t.fileDataOffset,
                        origRaw.begin() + t.fileDataOffset + t.fileDataSize);
        }
    }

    // Walk the original payload and emit the new one.
    std::vector<uint8_t> payload;
    size_t off = 0;
    while (off + 8 <= origPayload.size()) {
        uint32_t id, size;
        std::memcpy(&id, origPayload.data() + off, 4);
        std::memcpy(&size, origPayload.data() + off + 4, 4);
        auto p = origPayload.subspan(off + 8, size);

        if (id == ChunkID::TPKInfo) {
            std::vector<uint8_t> info;
            size_t o2 = 0;
            while (o2 + 8 <= p.size()) {
                uint32_t id2, s2;
                std::memcpy(&id2, p.data() + o2, 4);
                std::memcpy(&s2, p.data() + o2 + 4, 4);
                auto p2 = p.subspan(o2 + 8, s2);

                if (id2 == ChunkID::TPKEntries) {
                    std::vector<uint8_t> entries(p2.begin(), p2.end());
                    const size_t entryCount = entries.size() / 124;
                    // Issue #9: previously this mismatch was silent — any
                    // texture beyond `entryCount` (or any extra entry slot
                    // beyond tpk.textures.size()) would be skipped without
                    // warning, leaving stale offsets/sizes in the file.
                    if (entryCount != tpk.textures.size()) {
                        LOG_WARN("Exporter: TPK entry count mismatch ({} entries in file vs "
                                 "{} textures parsed) — only the first {} will be patched",
                                 entryCount, tpk.textures.size(),
                                 std::min(entryCount, tpk.textures.size()));
                    }
                    for (size_t i = 0; i < tpk.textures.size() &&
                                       (i + 1) * 124 <= entries.size(); ++i) {
                        const auto& t = tpk.textures[i];
                        uint8_t* e = entries.data() + i * 124;
                        uint32_t sz = t.replaced ? (uint32_t)t.data.size()
                                                 : t.fileDataSize;
                        std::memcpy(e + 48, &newOffsets[i], 4);
                        std::memcpy(e + 56, &sz, 4);
                        std::memcpy(e + 68, &t.width, 2);
                        std::memcpy(e + 70, &t.height, 2);
                        e[78] = t.mipmaps;
                        // log2 dimension bytes
                        uint8_t lw = 0, lh = 0;
                        while ((1u << lw) < t.width  && lw < 15) ++lw;
                        while ((1u << lh) < t.height && lh < 15) ++lh;
                        e[72] = lw; e[73] = lh;
                    }
                    AppendChunk(info, id2, entries);
                } else if (id2 == ChunkID::TPKCompInfo) {
                    std::vector<uint8_t> comp(p2.begin(), p2.end());
                    const size_t compCount = comp.size() / 32;
                    if (compCount != tpk.textures.size()) {
                        LOG_WARN("Exporter: TPK CompInfo count mismatch ({} entries in file vs "
                                 "{} textures parsed) — only the first {} will be patched",
                                 compCount, tpk.textures.size(),
                                 std::min(compCount, tpk.textures.size()));
                    }
                    for (size_t i = 0; i < tpk.textures.size() &&
                                       (i + 1) * 32 <= comp.size(); ++i) {
                        if (!tpk.textures[i].replaced) continue;
                        uint32_t fcc = FormatToFourCC(tpk.textures[i].format);
                        std::memcpy(comp.data() + i * 32 + 20, &fcc, 4);
                    }
                    AppendChunk(info, id2, comp);
                } else {
                    AppendChunk(info, id2, std::vector<uint8_t>(p2.begin(), p2.end()));
                }
                o2 += 8 + s2;
            }
            AppendChunk(payload, id, info);
        } else if (id == ChunkID::TPKData) {
            std::vector<uint8_t> dataC;
            size_t o2 = 0;
            while (o2 + 8 <= p.size()) {
                uint32_t id2, s2;
                std::memcpy(&id2, p.data() + o2, 4);
                std::memcpy(&s2, p.data() + o2 + 4, 4);
                auto p2 = p.subspan(o2 + 8, s2);
                if (id2 == ChunkID::TPKDataRaw) {
                    std::vector<uint8_t> raw;
                    raw.insert(raw.end(), origRawPad, kChunkPadByte);
                    newDataRawRel = payload.size() + 8 /*TPKData hdr*/ +
                                    dataC.size() + 8 /*raw hdr*/ + origRawPad;
                    raw.insert(raw.end(), blob.begin(), blob.end());
                    AppendChunk(dataC, id2, raw);
                } else {
                    AppendChunk(dataC, id2,
                                std::vector<uint8_t>(p2.begin(), p2.end()));
                }
                o2 += 8 + s2;
            }
            AppendChunk(payload, id, dataC);
        } else {
            AppendChunk(payload, id, std::vector<uint8_t>(p.begin(), p.end()));
        }
        off += 8 + size;
    }

    std::vector<uint8_t> out;
    AppendU32(out, ChunkID::TPKContainer);
    AppendU32(out, (uint32_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

/// Recursively splice a rebuilt chunk over the chunk whose header starts at
/// absolute offset `target`, fixing every ancestor container's size.
std::vector<uint8_t> SpliceChunkTree(std::span<const uint8_t> data, uint64_t base,
                                     uint64_t target,
                                     const std::vector<uint8_t>& newChunk,
                                     bool& done) {
    std::vector<uint8_t> out;
    size_t off = 0;
    while (off + 8 <= data.size()) {
        uint32_t id, size;
        std::memcpy(&id, data.data() + off, 4);
        std::memcpy(&size, data.data() + off + 4, 4);
        if (off + 8 + size > data.size()) {
            out.insert(out.end(), data.begin() + off, data.end());
            break;
        }
        const uint64_t abs = base + off;
        if (abs == target) {
            out.insert(out.end(), newChunk.begin(), newChunk.end());
            done = true;
        } else if (!done && ChunkReader::IsContainer(id) &&
                   target > abs + 8 && target < abs + 8 + size) {
            auto sub = SpliceChunkTree(data.subspan(off + 8, size), abs + 8,
                                       target, newChunk, done);
            AppendU32(out, id);
            AppendU32(out, (uint32_t)sub.size());
            out.insert(out.end(), sub.begin(), sub.end());
        } else {
            out.insert(out.end(), data.begin() + off,
                       data.begin() + off + 8 + size);
        }
        off += 8 + size;
    }
    return out;
}

/// Read a GeometryObject sub-chunk's nameHash (0x00134011 payload +16, after
/// the 0x11 alignment padding). Returns 0 if not found.
uint32_t ReadObjectHash(std::span<const uint8_t> objPayload) {
    size_t o = 0;
    while (o + 8 <= objPayload.size()) {
        uint32_t id, sz;
        std::memcpy(&id, objPayload.data() + o, 4);
        std::memcpy(&sz, objPayload.data() + o + 4, 4);
        if (o + 8 + sz > objPayload.size()) break;
        if (id == ChunkID::GeometryObjectHeader) {
            size_t pad = 0;
            while (pad < sz && objPayload[o + 8 + pad] == kChunkPadByte) ++pad;
            if (o + 8 + pad + 20 <= objPayload.size()) {
                uint32_t h;
                std::memcpy(&h, objPayload.data() + o + 8 + pad + 16, 4);
                return h;
            }
            return 0;
        }
        o += 8 + sz;
    }
    return 0;
}

/// Rebuild a 0x80134000 GeometryContainer with objects whose nameHash is in
/// `deleted` removed. Surviving objects are copied BYTE-EXACT (the parser
/// normalises vertex data, so re-serialising would be lossy — a raw splice is
/// the only safe path). The hash table (0x00134003) drops matching entries and
/// the object count (0x00134002 payload +12) is set to the survivor count.
/// Keyed by hash (not index) so it stays correct across repeated saves, where
/// the on-disk container and the in-memory model may already differ.
/// With an empty `deleted` set the result is byte-identical to the input.
std::vector<uint8_t> BuildSolidListChunk(
        const std::unordered_set<uint32_t>& deleted,
        std::span<const uint8_t> origChunk) {
    std::span<const uint8_t> payload = origChunk.subspan(8);

    // Count survivors (for the info-header object count).
    uint32_t live = 0;
    {
        size_t o = 0;
        while (o + 8 <= payload.size()) {
            uint32_t id, sz;
            std::memcpy(&id, payload.data() + o, 4);
            std::memcpy(&sz, payload.data() + o + 4, 4);
            if (o + 8 + sz > payload.size()) break;
            if (id == ChunkID::GeometryObject) {
                const uint32_t h = ReadObjectHash(payload.subspan(o + 8, sz));
                if (!deleted.count(h)) ++live;
            }
            o += 8 + sz;
        }
    }

    std::vector<uint8_t> np;
    size_t o = 0;
    while (o + 8 <= payload.size()) {
        uint32_t id, sz;
        std::memcpy(&id, payload.data() + o, 4);
        std::memcpy(&sz, payload.data() + o + 4, 4);
        if (o + 8 + sz > payload.size()) break;
        auto child = payload.subspan(o + 8, sz);

        if (id == ChunkID::GeometryInfo) {
            std::vector<uint8_t> ip;
            size_t io = 0;
            while (io + 8 <= child.size()) {
                uint32_t id2, sz2;
                std::memcpy(&id2, child.data() + io, 4);
                std::memcpy(&sz2, child.data() + io + 4, 4);
                if (io + 8 + sz2 > child.size()) break;
                auto sub = child.subspan(io + 8, sz2);
                if (id2 == ChunkID::GeometryInfoHeader && sz2 >= 16) {
                    std::vector<uint8_t> h(sub.begin(), sub.end());
                    std::memcpy(h.data() + 12, &live, 4);   // object count
                    AppendChunk(ip, id2, h);
                } else if (id2 == ChunkID::GeometryHashTable) {
                    std::vector<uint8_t> ht;
                    const size_t n = sub.size() / 8;
                    for (size_t i = 0; i < n; ++i) {
                        uint32_t h;
                        std::memcpy(&h, sub.data() + i * 8, 4);
                        if (!deleted.count(h))
                            ht.insert(ht.end(), sub.begin() + i * 8,
                                      sub.begin() + i * 8 + 8);
                    }
                    AppendChunk(ip, id2, ht);
                } else {
                    AppendChunk(ip, id2,
                                std::vector<uint8_t>(sub.begin(), sub.end()));
                }
                io += 8 + sz2;
            }
            if (io < child.size())        // preserve trailing bytes
                ip.insert(ip.end(), child.begin() + (std::ptrdiff_t)io, child.end());
            AppendChunk(np, id, ip);
        } else if (id == ChunkID::GeometryObject) {
            const uint32_t h = ReadObjectHash(child);
            if (!deleted.count(h))
                np.insert(np.end(), payload.begin() + (std::ptrdiff_t)o,
                          payload.begin() + (std::ptrdiff_t)(o + 8 + sz));
        } else {
            np.insert(np.end(), payload.begin() + (std::ptrdiff_t)o,
                      payload.begin() + (std::ptrdiff_t)(o + 8 + sz));
        }
        o += 8 + sz;
    }
    if (o < payload.size())               // preserve trailing bytes
        np.insert(np.end(), payload.begin() + (std::ptrdiff_t)o, payload.end());

    std::vector<uint8_t> out;
    AppendU32(out, ChunkID::GeometryContainer);
    AppendU32(out, (uint32_t)np.size());
    out.insert(out.end(), np.begin(), np.end());
    return out;
}

/// Set of deleted-object nameHashes for one solid list.
std::unordered_set<uint32_t> DeletedObjectHashes(const SolidList& sl) {
    std::unordered_set<uint32_t> s;
    for (const auto& o : sl.objects) if (o.deleted && o.nameHash) s.insert(o.nameHash);
    return s;
}

/// Bookkeeping for one rebuilt stream section.
struct RebuiltSection {
    uint32_t number = 0;
    std::vector<uint8_t> blob;            ///< full new section bytes
    // For each rebuilt scenery container: (container index,
    //   chunk offset within blob, payload-relative instance offsets)
    struct SceneryFix {
        size_t containerIndex = 0;
        uint64_t chunkPosInBlob = 0;
        std::vector<uint32_t> instRelOffsets;
    };
    std::vector<SceneryFix> fixes;

    struct TPKFix {
        size_t tpkIndex = 0;
        uint64_t chunkPosInBlob = 0;
        std::vector<uint32_t> newOffsets;   ///< per-texture data offsets
        uint64_t dataRawRel = 0;            ///< payload-relative pixel blob
    };
    std::vector<TPKFix> tpkFixes;
};

/// Rebuild a section blob: copy original top-level chunks, replacing dirty
/// scenery/TPK/collision chunks with freshly built ones.
///
/// ALIGNMENT INVARIANT: the game aligns record data inside many chunks with
/// (ptr + 0x17) & ~0xF (16 bytes) and TPK pixel bases to 128 bytes, all
/// relative to the section start (sections are 2048-aligned in the stream).
/// When a rebuilt chunk changes size, every following chunk would shift and
/// its internal 0x11 padding / pixel alignment would silently break — the
/// classic cause of in-game corruption and crashes after structural edits.
/// This rebuild therefore re-synthesises the null padding chunks
/// (0x00000000) between top-level chunks so that every chunk keeps its
/// ORIGINAL start offset modulo 128.
Result<RebuiltSection> RebuildSectionBlob(StreamSection& sec,
                                          const std::vector<uint8_t>& original) {
    RebuiltSection out;
    out.number = sec.ref.number;

    // Emit a null chunk so the next chunk starts congruent (mod 128) with its
    // original position.
    auto alignTo = [&](uint64_t origStart) {
        const uint64_t cur = out.blob.size();
        uint32_t pad = (uint32_t)((origStart - cur) & 127);
        if (pad == 0) return;                // already congruent mod 128
        if (pad < 8) pad += 128;             // a null chunk needs its 8B header
        AppendU32(out.blob, ChunkID::Null);
        AppendU32(out.blob, pad - 8);
        out.blob.insert(out.blob.end(), pad - 8, 0);
    };

    size_t off = 0;
    size_t sceneryIdx = 0;
    size_t tpkIdx = 0;
    size_t smackIdx = 0;
    size_t terrainIdx = 0;
    size_t collIdx = 0;
    size_t emitIdx = 0;
    size_t solidIdx = 0;
    bool   drifted = false;   // a size change happened earlier in the blob
    while (off + 8 <= original.size()) {
        uint32_t id, size;
        std::memcpy(&id, original.data() + off, 4);
        std::memcpy(&size, original.data() + off + 4, 4);
        if (off + 8 + size > original.size())
            return Result<RebuiltSection>::Err("Corrupt section blob during rebuild");

        if (id == ChunkID::Null) {
            // Original spacing: only re-emit while nothing has drifted (keeps
            // untouched prefixes byte-identical); after a drift the spacing is
            // re-synthesised by alignTo() in front of the next real chunk.
            if (!drifted)
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            off += 8 + size;
            continue;
        }

        if (drifted) alignTo(off);
        const size_t emitted = out.blob.size();

        if (id == ChunkID::TPKContainer) {
            if (tpkIdx < sec.texturePacks.size() &&
                sec.texturePacks[tpkIdx].structureDirty) {
                auto& tpk = sec.texturePacks[tpkIdx];
                RebuiltSection::TPKFix fix;
                fix.tpkIndex = tpkIdx;
                fix.chunkPosInBlob = out.blob.size();
                auto chunk = RebuildTPKChunk(
                    tpk, std::span<const uint8_t>(original.data() + off, 8 + size),
                    fix.newOffsets, fix.dataRawRel);
                out.blob.insert(out.blob.end(), chunk.begin(), chunk.end());
                out.tpkFixes.push_back(std::move(fix));
            } else {
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            }
            ++tpkIdx;
        } else if (id == ChunkID::ScenerySection) {
            if (sceneryIdx < sec.sceneries.size() &&
                sec.sceneries[sceneryIdx].structureDirty) {
                auto& sc = sec.sceneries[sceneryIdx];
                RebuiltSection::SceneryFix fix;
                fix.containerIndex = sceneryIdx;
                fix.chunkPosInBlob = out.blob.size();
                auto chunk = BuildSceneryChunk(sc, fix.instRelOffsets,
                                               out.blob.size());
                out.blob.insert(out.blob.end(), chunk.begin(), chunk.end());
                out.fixes.push_back(std::move(fix));
            } else {
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            }
            ++sceneryIdx;
        } else if (id == ChunkIDExt::SmackableSpawners) {
            if (smackIdx < sec.smackables.size() &&
                sec.smackables[smackIdx].structureDirty) {
                auto chunk = SmackablePackParser::Build(sec.smackables[smackIdx],
                                                        out.blob.size());
                out.blob.insert(out.blob.end(), chunk.begin(), chunk.end());
            } else {
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            }
            ++smackIdx;
        } else if (id == ChunkIDExt::TerrainCollision) {
            if (terrainIdx < sec.terrainCollision.size() &&
                sec.terrainCollision[terrainIdx].structureDirty) {
                auto chunk = TerrainCollisionParser::Build(
                    sec.terrainCollision[terrainIdx], out.blob.size());
                out.blob.insert(out.blob.end(), chunk.begin(), chunk.end());
            } else {
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            }
            ++terrainIdx;
        } else if (id == ChunkIDExt::EmitterPlacements) {
            if (emitIdx < sec.emitterPlacements.size() &&
                sec.emitterPlacements[emitIdx].structureDirty) {
                auto chunk = EmitterPlacementParser::Build(
                    sec.emitterPlacements[emitIdx], out.blob.size());
                out.blob.insert(out.blob.end(), chunk.begin(), chunk.end());
            } else {
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            }
            ++emitIdx;
        } else if (id == ChunkIDExt::WCollisionPack) {
            if (collIdx < sec.collisionPacks.size() &&
                sec.collisionPacks[collIdx].structureDirty) {
                auto chunk = CollisionPackParser::Build(sec.collisionPacks[collIdx]);
                out.blob.insert(out.blob.end(), chunk.begin(), chunk.end());
            } else {
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            }
            ++collIdx;
        } else if (id == ChunkID::GeometryContainer) {
            if (solidIdx < sec.solidLists.size() &&
                sec.solidLists[solidIdx].structureDirty) {
                auto chunk = BuildSolidListChunk(
                    DeletedObjectHashes(sec.solidLists[solidIdx]),
                    std::span<const uint8_t>(original.data() + off, 8 + size));
                out.blob.insert(out.blob.end(), chunk.begin(), chunk.end());
            } else {
                out.blob.insert(out.blob.end(), original.begin() + off,
                                original.begin() + off + 8 + size);
            }
            ++solidIdx;
        } else {
            out.blob.insert(out.blob.end(), original.begin() + off,
                            original.begin() + off + 8 + size);
        }

        const size_t newSize = out.blob.size() - emitted;
        if (newSize != (size_t)size + 8) drifted = true;
        off += 8 + size;
    }
    return Result<RebuiltSection>::Ok(std::move(out));
}

Result<void> MakeBackupOnce(const std::filesystem::path& file,
                            std::filesystem::path& backupOut) {
    auto bak = file;
    bak += ".bak";

    // A backup is only trustworthy if it is COMPLETE. An interrupted copy
    // (crash, kill, power loss) leaves a truncated .bak which must never be
    // kept - and absolutely never restored over the original. Copy to a
    // temp name first, verify the size, then atomically rename into place.
    std::error_code ec;
    if (std::filesystem::exists(bak)) {
        const auto srcSize = std::filesystem::file_size(file, ec);
        const auto bakSize = std::filesystem::file_size(bak, ec);
        if (!ec && bakSize == srcSize) {
            backupOut = bak;          // existing backup is plausible - keep it
            return Result<void>::Ok();
        }
        LOG_WARN("Exporter: existing backup {} has wrong size ({} vs {}) - "
                 "recreating it", bak.string(), bakSize, srcSize);
        std::filesystem::remove(bak, ec);
    }

    auto tmp = bak;
    tmp += ".tmp";
    std::filesystem::remove(tmp, ec);
    std::filesystem::copy_file(file, tmp, ec);
    if (ec) return Result<void>::Err("Backup failed: " + ec.message());
    if (std::filesystem::file_size(tmp, ec) !=
        std::filesystem::file_size(file, ec)) {
        std::filesystem::remove(tmp, ec);
        return Result<void>::Err("Backup verification failed (size mismatch)");
    }
    std::filesystem::rename(tmp, bak, ec);
    if (ec) return Result<void>::Err("Backup rename failed: " + ec.message());
    LOG_INFO("Exporter: backup created at {}", bak.string());
    backupOut = bak;
    return Result<void>::Ok();
}

constexpr uint64_t kSectionAlign = 2048;

} // namespace

// ─────────────────────────────────────────────────────────────────────────────
Result<std::vector<uint8_t>> Exporter::RebuildSectionForTest(
        StreamSection& sec, const std::vector<uint8_t>& original) {
    auto r = RebuildSectionBlob(sec, original);
    if (!r) return Result<std::vector<uint8_t>>::Err(r.error);
    return Result<std::vector<uint8_t>>::Ok(std::move(r.value.blob));
}

// ─────────────────────────────────────────────────────────────────────────────
Result<Exporter::SaveReport> Exporter::SaveInPlace(Scene& scene, bool makeBackup) {
    SaveReport report;
    auto& db = scene.Database();

    const auto& streamPath = db.StreamPath();
    const auto& masterPath = db.MasterPath();
    if (streamPath.empty() || !std::filesystem::exists(streamPath))
        return Result<SaveReport>::Err("Stream file not found: " + streamPath.string());

    bool tpkDirty = false;
    for (const auto& tpk : db.GlobalTexturePacks())
        if (tpk.structureDirty) { tpkDirty = true; break; }
    for (const auto& [num, sec] : db.LoadedSections())
        for (const auto& tpk : sec.texturePacks)
            if (tpk.structureDirty) { tpkDirty = true; break; }
    const bool structural = scene.StructureDirtyCount() > 0 || tpkDirty;
    if (scene.DirtyCount() == 0 && !structural)
        return Result<SaveReport>::Ok(std::move(report));

    if (makeBackup) {
        if (auto r = MakeBackupOnce(streamPath, report.backupPath); !r)
            return Result<SaveReport>::Err(r.error);
        if (structural) {
            std::filesystem::path mbak;
            if (auto r = MakeBackupOnce(masterPath, mbak); !r)
                return Result<SaveReport>::Err(r.error);
        }
    }

    // ── Phase 1: rebuild structurally-edited sections ────────────────────────
    std::vector<RebuiltSection> rebuilt;
    std::map<uint32_t, size_t> rebuiltByNumber;

    if (structural) {
        std::ifstream in(streamPath, std::ios::binary);
        if (!in) return Result<SaveReport>::Err("Cannot read " + streamPath.string());

        for (auto& [num, sec] : db.LoadedSections()) {
            bool dirty = false;
            for (const auto& sc : sec.sceneries)
                if (sc.structureDirty) { dirty = true; break; }
            for (const auto& tpk : sec.texturePacks)
                if (tpk.structureDirty) { dirty = true; break; }
            for (const auto& sp : sec.smackables)
                if (sp.structureDirty) { dirty = true; break; }
            for (const auto& tc : sec.terrainCollision)
                if (tc.structureDirty) { dirty = true; break; }
            for (const auto& cp : sec.collisionPacks)
                if (cp.structureDirty) { dirty = true; break; }
            for (const auto& ep : sec.emitterPlacements)
                if (ep.structureDirty) { dirty = true; break; }
            for (const auto& sl : sec.solidLists)
                if (sl.structureDirty) { dirty = true; break; }
            if (!dirty) {
                // A far-moved instance leaves its visibility bucket's bbox —
                // force the rebuild path so the bucket bounds regenerate.
                // (Matches ValidationSystem::kCullTreeSafeMove.)
                constexpr float kSafeMove = 60.0f;
                for (auto& sc : sec.sceneries) {
                    for (auto& inst : sc.instances) {
                        if (inst.deleted || inst.editorId == kInvalidID) continue;
                        const auto* e = scene.Find(inst.editorId);
                        if (!e || !e->dirty) continue;
                        const glm::vec3 moved =
                            glm::vec3(e->transform[3]) -
                            glm::vec3(e->originalTransform[3]);
                        if (glm::length(moved) > kSafeMove) {
                            sc.structureDirty = true;   // rebuild this section
                            sc.cullTreeStale  = true;   // and its buckets
                            dirty = true;
                            break;
                        }
                    }
                    if (dirty) break;
                }
            }
            if (!dirty) continue;

            std::vector<uint8_t> original(sec.ref.size);
            in.seekg((std::streamoff)sec.ref.offset, std::ios::beg);
            in.read((char*)original.data(), (std::streamsize)original.size());
            if (!in) return Result<SaveReport>::Err("Read error rebuilding section " +
                                                    std::to_string(num));

            auto r = RebuildSectionBlob(sec, original);
            if (!r) return Result<SaveReport>::Err(r.error);
            rebuiltByNumber[num] = rebuilt.size();
            rebuilt.push_back(std::move(r.value));
        }
    }

    // ── Phase 2: write the stream file ───────────────────────────────────────
    // Try the cheap path first: every rebuilt blob fits inside its section's
    // original footprint plus the padding slack before the next section.
    auto& table = db.MutableTable();
    std::map<uint32_t, std::pair<uint64_t, uint32_t>> finalPlacement; // num -> (offset,size)
    bool needRewrite = false;

    if (!rebuilt.empty()) {
        // Sorted section offsets to compute per-section slack.
        std::vector<std::pair<uint64_t, uint32_t>> spans; // (offset, size)
        for (const auto& e : table.entries)
            if (e.size) spans.push_back({ e.offset, e.size });
        std::sort(spans.begin(), spans.end());
        const uint64_t streamSize = std::filesystem::file_size(streamPath);

        auto slackAfter = [&](uint64_t offset, uint32_t size) -> uint64_t {
            uint64_t end = offset + size;
            for (const auto& [o, s] : spans)
                if (o >= end) return o - end;
            return streamSize > end ? streamSize - end : 0;
        };

        for (const auto& rb : rebuilt) {
            const auto* entry = table.FindByNumber(rb.number);
            if (!entry) return Result<SaveReport>::Err("Missing table entry");
            if (rb.blob.size() > entry->size + slackAfter(entry->offset, entry->size)) {
                needRewrite = true;
                break;
            }
        }

        if (!needRewrite) {
            std::fstream f(streamPath, std::ios::binary | std::ios::in | std::ios::out);
            if (!f) return Result<SaveReport>::Err("Cannot open stream for writing");
            for (const auto& rb : rebuilt) {
                const auto* entry = table.FindByNumber(rb.number);
                if (!WriteAt(f, entry->offset, rb.blob.data(), rb.blob.size()))
                    return Result<SaveReport>::Err("Write error in section " +
                                                   std::to_string(rb.number));
                finalPlacement[rb.number] = { entry->offset, (uint32_t)rb.blob.size() };
            }
            f.flush();
            if (!f) return Result<SaveReport>::Err("Flush failed");
        } else {
            // Full rewrite: lay all sections out again, 2048-aligned.
            auto tmpPath = streamPath;
            tmpPath += ".tmp";
            // Guard ensures the .tmp is always removed on any early return
            // or I/O error — prevents stale files being left on disk (issue #16).
            TmpFileGuard tmpGuard{tmpPath};
            std::ifstream in(streamPath, std::ios::binary);
            std::ofstream outF(tmpPath, std::ios::binary | std::ios::trunc);
            if (!in || !outF)
                return Result<SaveReport>::Err("Cannot open files for rewrite");

            // Entries sorted by original offset to keep locality.
            std::vector<StreamingSectionEntry*> order;
            for (auto& e : table.entries) order.push_back(&e);
            std::sort(order.begin(), order.end(),
                      [](auto* a, auto* b) { return a->offset < b->offset; });

            std::vector<char> buf(8 * 1024 * 1024);
            // Issue #23: padding is always < kSectionAlign bytes; use one
            // static zero buffer instead of allocating a new vector<char>
            // for every section's alignment gap.
            static const std::vector<char> kZeroPad(kSectionAlign, 0);
            uint64_t cursor = 0;
            for (auto* e : order) {
                if (e->size == 0) continue;
                // Align.
                uint64_t aligned = (cursor + kSectionAlign - 1) & ~(kSectionAlign - 1);
                if (aligned > cursor) {
                    outF.write(kZeroPad.data(), (std::streamsize)(aligned - cursor));
                    cursor = aligned;
                }

                auto it = rebuiltByNumber.find(e->number);
                uint32_t newSize;
                if (it != rebuiltByNumber.end()) {
                    const auto& rb = rebuilt[it->second];
                    outF.write((const char*)rb.blob.data(),
                               (std::streamsize)rb.blob.size());
                    newSize = (uint32_t)rb.blob.size();
                } else {
                    in.seekg((std::streamoff)e->offset, std::ios::beg);
                    uint64_t remaining = e->size;
                    while (remaining) {
                        size_t n = (size_t)std::min<uint64_t>(remaining, buf.size());
                        in.read(buf.data(), (std::streamsize)n);
                        outF.write(buf.data(), (std::streamsize)n);
                        remaining -= n;
                    }
                    newSize = e->size;
                }
                if (!in || !outF)
                    return Result<SaveReport>::Err("I/O error during stream rewrite");
                finalPlacement[e->number] = { cursor, newSize };
                cursor += newSize;
            }
            outF.close();
            in.close();

            std::error_code ec;
            std::filesystem::rename(tmpPath, streamPath, ec);
            if (ec) {
                std::filesystem::copy_file(tmpPath, streamPath,
                    std::filesystem::copy_options::overwrite_existing, ec);
                std::filesystem::remove(tmpPath);
                if (ec) return Result<SaveReport>::Err("Replacing stream failed: " +
                                                       ec.message());
            }
            // Rename/copy succeeded — guard must not remove the file it just
            // moved (or the copy that is now the live stream).
            tmpGuard.committed = true;
            report.streamRewritten = true;
        }
    }

    // ── Phase 3: patch the master table + fix in-memory offsets ─────────────
    if (!finalPlacement.empty()) {
        std::fstream mf(masterPath, std::ios::binary | std::ios::in | std::ios::out);
        if (!mf) return Result<SaveReport>::Err("Cannot open master for writing");

        for (auto& e : table.entries) {
            auto it = finalPlacement.find(e.number);
            if (it == finalPlacement.end()) continue;
            const auto [newOffset, newSize] = it->second;
            const int64_t delta = (int64_t)newOffset - (int64_t)e.offset;

            uint32_t off32 = (uint32_t)newOffset;
            uint32_t size32 = newSize;
            if (!WriteAt(mf, e.entryFileOffset + 20, &off32, 4) ||
                !WriteAt(mf, e.entryFileOffset + 24, &size32, 4) ||
                !WriteAt(mf, e.entryFileOffset + 28, &size32, 4) ||
                !WriteAt(mf, e.entryFileOffset + 32, &size32, 4))
                return Result<SaveReport>::Err("Master table write failed");

            std::memcpy(e.raw.data() + 20, &off32, 4);
            std::memcpy(e.raw.data() + 24, &size32, 4);
            std::memcpy(e.raw.data() + 28, &size32, 4);
            std::memcpy(e.raw.data() + 32, &size32, 4);
            e.offset = off32;
            e.size   = size32;

            // Shift all stored offsets in this loaded section.
            auto secIt = db.LoadedSections().find(e.number);
            if (secIt != db.LoadedSections().end() && delta != 0) {
                auto& sec = secIt->second;
                sec.ref.offset = off32;
                sec.ref.size   = size32;
                for (auto& sl : sec.solidLists)
                    for (auto& obj : sl.objects)
                        if (obj.headerFileOffset)
                            obj.headerFileOffset =
                                (uint64_t)((int64_t)obj.headerFileOffset + delta);
                for (auto& sc : sec.sceneries)
                    for (auto& inst : sc.instances)
                        if (inst.fileOffset)
                            inst.fileOffset =
                                (uint64_t)((int64_t)inst.fileOffset + delta);
                for (auto& fp : sec.sceneryFootprints)
                    fp.offset = (uint64_t)((int64_t)fp.offset + delta);
                for (auto& sp : sec.smackables)
                    if (sp.fileOffset)
                        sp.fileOffset = (uint64_t)((int64_t)sp.fileOffset + delta);
                for (auto& tc : sec.terrainCollision)
                    if (tc.fileOffset)
                        tc.fileOffset = (uint64_t)((int64_t)tc.fileOffset + delta);
                for (auto& cp : sec.collisionPacks)
                    if (cp.fileOffset)
                        cp.fileOffset = (uint64_t)((int64_t)cp.fileOffset + delta);
            } else if (secIt != db.LoadedSections().end()) {
                secIt->second.ref.size = size32;
            }
        }
        mf.flush();
        if (!mf) return Result<SaveReport>::Err("Master flush failed");

        // Assign fresh file offsets to surviving instances of rebuilt chunks.
        for (const auto& rb : rebuilt) {
            auto secIt = db.LoadedSections().find(rb.number);
            if (secIt == db.LoadedSections().end()) continue;
            auto& sec = secIt->second;
            const uint64_t base = finalPlacement.at(rb.number).first;

            for (const auto& fix : rb.fixes) {
                auto& sc = sec.sceneries[fix.containerIndex];
                size_t k = 0;
                for (auto& inst : sc.instances) {
                    if (inst.deleted) continue;
                    if (k < fix.instRelOffsets.size())
                        inst.fileOffset = base + fix.chunkPosInBlob + 8 +
                                          fix.instRelOffsets[k];
                    ++k;
                }
                sc.structureDirty = false;
                sc.cullTreeStale  = false;
            }
            for (const auto& fix : rb.tpkFixes) {
                auto& tpk = sec.texturePacks[fix.tpkIndex];
                tpk.chunkOffset = base + fix.chunkPosInBlob;
                tpk.dataRawAbs  = base + fix.chunkPosInBlob + 8 + fix.dataRawRel;
                for (size_t i = 0; i < tpk.textures.size(); ++i) {
                    auto& t = tpk.textures[i];
                    if (i < fix.newOffsets.size())
                        t.fileDataOffset = fix.newOffsets[i];
                    if (t.replaced) {
                        t.fileDataSize = (uint32_t)t.data.size();
                        t.replaced = false;
                        t.data.clear();
                        t.data.shrink_to_fit();
                    }
                }
                tpk.structureDirty = false;
                ++report.texturesSaved;
            }
            // Collision side-data: the rebuilt chunks now match memory.
            // Records flagged `deleted` are kept in memory (like deleted
            // scenery instances) so undo still works after a save; the
            // builders skip them on every rebuild.
            for (auto& sp : sec.smackables) {
                sp.structureDirty = false;
                // Everything not flagged deleted is now on disk; the session
                // delta (project autosave) restarts from here.
                sp.diskCount = sp.records.size();
            }
            for (auto& tc : sec.terrainCollision) tc.structureDirty = false;
            for (auto& cp : sec.collisionPacks)   cp.structureDirty = false;
            // Geometry-object deletions are now committed to disk. Unlike
            // scenery (re-serialised from records, so deleted slots can be
            // kept for undo), solid objects are spliced from raw bytes that no
            // longer exist after the write — so the deleted objects are dropped
            // from the model to keep it in sync with the file, and surviving
            // objects lose their in-place patch offset (a reload re-establishes
            // it). Geometry delete is therefore permanent on save (restore via
            // the .bak backup).
            for (auto& sl : sec.solidLists) {
                if (!sl.structureDirty) continue;
                std::erase_if(sl.objects,
                              [](const SolidObject& o) { return o.deleted; });
                for (auto& obj : sl.objects) obj.headerFileOffset = 0;
                sl.structureDirty = false;
            }
            for (auto& ep : sec.emitterPlacements) ep.structureDirty = false;
            ++report.sectionsRebuilt;
        }
    }

    // ── Phase 3.5: rewrite GLOBAL files with replaced textures ───────────────
    for (auto& tpk : db.GlobalTexturePacks()) {
        if (!tpk.structureDirty) continue;
        if (!tpk.CanEdit())
            return Result<SaveReport>::Err("Texture pack '" + tpk.name +
                                           "' is read-only (compressed source)");
        if (makeBackup) {
            std::filesystem::path gbak;
            if (auto r = MakeBackupOnce(tpk.sourceFile, gbak); !r)
                return Result<SaveReport>::Err(r.error);
        }

        // Load the whole file (global packs live in small BUNs).
        std::ifstream in(tpk.sourceFile, std::ios::binary | std::ios::ate);
        if (!in) return Result<SaveReport>::Err("Cannot read " +
                                                tpk.sourceFile.string());
        std::vector<uint8_t> file((size_t)in.tellg());
        in.seekg(0);
        in.read((char*)file.data(), (std::streamsize)file.size());
        in.close();

        std::vector<uint32_t> newOffsets;
        uint64_t dataRawRel = 0;
        if (tpk.chunkOffset + 8 + (uint64_t)tpk.chunkSize > file.size())
            return Result<SaveReport>::Err("Stale chunk offset in '" + tpk.name + "'");
        auto newChunk = RebuildTPKChunk(
            tpk, std::span<const uint8_t>(file.data() + tpk.chunkOffset,
                                          8 + tpk.chunkSize),
            newOffsets, dataRawRel);

        bool done = false;
        auto rebuiltFile = SpliceChunkTree(file, 0, tpk.chunkOffset, newChunk, done);
        if (!done)
            return Result<SaveReport>::Err("Could not locate TPK chunk in " +
                                           tpk.sourceFile.string());

        std::ofstream outF(tpk.sourceFile, std::ios::binary | std::ios::trunc);
        if (!outF) return Result<SaveReport>::Err("Cannot write " +
                                                  tpk.sourceFile.string());
        outF.write((const char*)rebuiltFile.data(),
                   (std::streamsize)rebuiltFile.size());
        outF.close();

        // NOTE: sibling chunk offsets in this file shifted; conservatively
        // mark every pack from the same file stale for export until reload.
        const auto savedFile = tpk.sourceFile;
        const uint64_t oldOffset = tpk.chunkOffset;
        for (auto& other : db.GlobalTexturePacks()) {
            if (other.sourceFile != savedFile) continue;
            if (other.chunkOffset > oldOffset) other.chunkOffset = 0; // stale
        }
        tpk.chunkOffset = 0;   // stale after splice; reload to re-anchor
        tpk.dataRawAbs  = 0;
        for (size_t i = 0; i < tpk.textures.size(); ++i) {
            auto& t = tpk.textures[i];
            if (i < newOffsets.size()) t.fileDataOffset = newOffsets[i];
            if (t.replaced) {
                t.fileDataSize = (uint32_t)t.data.size();
                t.replaced = false;
                t.data.clear();
                t.data.shrink_to_fit();
            }
        }
        tpk.structureDirty = false;
        ++report.texturesSaved;
        LOG_INFO("Exporter: rewrote {} with replaced textures",
                 savedFile.filename().string());
    }

    // ── Phase 3.6: zone adds/deletes — structural master rebuild ────────────
    // Added/deleted zones change the 0x0003414A chunk size, so the master
    // file is spliced: bytes before/after the 0x80034147 container are kept
    // verbatim and every stored offset is shifted by the size delta. The
    // master is small (~1.4 MB), so this is cheap and safe.
    bool zonesSpliced = false;
    if (db.TriggerRegions().structureDirty) {
        auto& pack = db.MutableTriggerRegions();

        std::ifstream min(masterPath, std::ios::binary | std::ios::ate);
        if (!min) return Result<SaveReport>::Err("Cannot read master");
        std::vector<uint8_t> mdata((size_t)min.tellg());
        min.seekg(0);
        min.read((char*)mdata.data(), (std::streamsize)mdata.size());
        min.close();

        // Locate the 0x80034147 container at top level.
        uint64_t cOff = 0, cSize = 0;
        bool found = false;
        for (size_t off = 0; off + 8 <= mdata.size();) {
            uint32_t id, sz;
            std::memcpy(&id, mdata.data() + off, 4);
            std::memcpy(&sz, mdata.data() + off + 4, 4);
            if (off + 8 + (uint64_t)sz > mdata.size()) break;
            if (id == ChunkID::TriggerRegionParent) {
                cOff = off; cSize = sz; found = true; break;
            }
            off += 8 + sz;
        }
        if (!found)
            return Result<SaveReport>::Err("No zone container in the master");

        // Serialise all live zones.
        std::vector<uint8_t> payload;
        std::vector<std::pair<size_t, uint32_t>> placed; // (regionIdx, relOff)
        for (size_t i = 0; i < pack.regions.size(); ++i) {
            auto& r = pack.regions[i];
            if (r.deleted) continue;
            placed.push_back({ i, (uint32_t)payload.size() });
            auto putU32 = [&](uint32_t v) {
                const uint8_t* p = (const uint8_t*)&v;
                payload.insert(payload.end(), p, p + 4);
            };
            auto putF = [&](float v) {
                const uint8_t* p = (const uint8_t*)&v;
                payload.insert(payload.end(), p, p + 4);
            };
            putU32(r.type);
            putF(r.center.x); putF(r.center.y);
            putF(r.dir.x);    putF(r.dir.y);
            putF(r.radius);
            putU32(r.flagA);  putU32(r.flagB);
            putF(r.bbMin.x);  putF(r.bbMin.y);
            putF(r.bbMax.x);  putF(r.bbMax.y);
            payload.insert(payload.end(), r.extra.begin(), r.extra.end());
            const uint16_t cnt = (uint16_t)r.outline.size();
            const uint16_t rs  = (uint16_t)(68 + cnt * 8);
            const uint8_t* pc = (const uint8_t*)&cnt;
            payload.insert(payload.end(), pc, pc + 2);
            const uint8_t* ps = (const uint8_t*)&rs;
            payload.insert(payload.end(), ps, ps + 2);
            for (const auto& v : r.outline) { putF(v.x); putF(v.y); }
        }

        // Rebuild the container's children: replace the 0x0003414A chunk with
        // the freshly serialised zones and preserve every OTHER child chunk
        // byte-exact, in original order. Writing only the zones chunk here
        // would silently drop any sibling data the container carries — the
        // classic "preserve what you don't fully understand" rule
        // (MWEncyclopedia C13).
        std::vector<uint8_t> children;
        uint32_t zonesRelInContainer = 0;   // offset of the new zones chunk
        {
            const uint8_t* cp = mdata.data() + cOff + 8;
            size_t in = 0;
            bool wrote = false;
            auto putHdrTo = [](std::vector<uint8_t>& v, uint32_t id, uint32_t sz) {
                const uint8_t* p = (const uint8_t*)&id;
                v.insert(v.end(), p, p + 4);
                p = (const uint8_t*)&sz;
                v.insert(v.end(), p, p + 4);
            };
            while (in + 8 <= cSize) {
                uint32_t id, sz;
                std::memcpy(&id, cp + in, 4);
                std::memcpy(&sz, cp + in + 4, 4);
                if (in + 8 + (uint64_t)sz > cSize) break;
                if (id == ChunkID::TriggerRegions && !wrote) {
                    zonesRelInContainer = (uint32_t)children.size();
                    putHdrTo(children, ChunkID::TriggerRegions,
                             (uint32_t)payload.size());
                    children.insert(children.end(), payload.begin(), payload.end());
                    wrote = true;
                } else {
                    children.insert(children.end(), cp + in, cp + in + 8 + sz);
                }
                in += 8 + sz;
            }
            if (!wrote) {   // container had no zones chunk (unexpected): append
                zonesRelInContainer = (uint32_t)children.size();
                putHdrTo(children, ChunkID::TriggerRegions,
                         (uint32_t)payload.size());
                children.insert(children.end(), payload.begin(), payload.end());
            }
        }

        // Splice: [0..cOff) + container(children) + [pad] + tail.
        //
        // ALIGNMENT FIX (new-zone game crash): every chunk after the container
        // — position markers (0x11-padded records), event sequences and the
        // CARP road network — relies on 16/128-byte alignment of its data,
        // which the game resolves relative to the file. If the container's
        // size delta is not a multiple of 128 the whole tail shifts and those
        // chunks misalign, crashing the game on track load. Absorb the delta
        // with a null padding chunk between the container and the tail so the
        // tail keeps its exact alignment residue. Any null chunk left by a
        // previous save is absorbed first, keeping repeat saves stable.
        uint64_t tailStart = cOff + 8 + cSize;
        if (tailStart + 8 <= mdata.size()) {
            uint32_t nid, nsz;
            std::memcpy(&nid, mdata.data() + tailStart, 4);
            std::memcpy(&nsz, mdata.data() + tailStart + 4, 4);
            if (nid == ChunkID::Null && tailStart + 8 + nsz <= mdata.size())
                tailStart += 8 + (uint64_t)nsz;   // swallow the old pad chunk
        }
        std::vector<uint8_t> out;
        out.reserve(mdata.size() + payload.size() + 136);
        out.insert(out.end(), mdata.begin(), mdata.begin() + cOff);
        auto putHdr = [&](uint32_t id, uint32_t sz) {
            const uint8_t* p = (const uint8_t*)&id;
            out.insert(out.end(), p, p + 4);
            p = (const uint8_t*)&sz;
            out.insert(out.end(), p, p + 4);
        };
        putHdr(ChunkID::TriggerRegionParent, (uint32_t)children.size());
        out.insert(out.end(), children.begin(), children.end());
        {
            // Only the residue mod 128 matters: chunk data alignment is what
            // the game requires, absolute positions are free to move.
            uint32_t pad = (uint32_t)((tailStart - out.size()) & 127);
            if (pad != 0) {
                if (pad < 8) pad += 128;   // null chunk needs its 8B header
                putHdr(ChunkID::Null, pad - 8);
                out.insert(out.end(), pad - 8, 0);
            }
        }
        const uint64_t newTailStart = out.size();
        out.insert(out.end(), mdata.begin() + (std::ptrdiff_t)tailStart,
                   mdata.end());

        auto tmp = masterPath;
        tmp += ".tmp";
        {
            std::ofstream of(tmp, std::ios::binary | std::ios::trunc);
            if (!of) return Result<SaveReport>::Err("Cannot write master tmp");
            of.write((const char*)out.data(), (std::streamsize)out.size());
            if (!of) return Result<SaveReport>::Err("Master tmp write failed");
        }
        std::error_code ec;
        std::filesystem::rename(tmp, masterPath, ec);
        if (ec) return Result<SaveReport>::Err("Master replace failed: " +
                                               ec.message());

        // Refresh in-memory offsets. The container now holds ALL preserved
        // children; the zones payload sits at its recorded position inside it.
        const int64_t delta = (int64_t)newTailStart - (int64_t)tailStart;
        const uint64_t innerPayloadAbs = cOff + 8 + zonesRelInContainer + 8;
        for (auto& [idx, rel] : placed)
            pack.regions[idx].fileOffset = innerPayloadAbs + rel;
        pack.fileOffset = innerPayloadAbs;
        db.ShiftMasterOffsets(tailStart, delta);
        pack.structureDirty = false;
        report.regionsPatched += placed.size();
        zonesSpliced = true;
        LOG_INFO("Exporter: master rebuilt with {} zones (delta {} bytes)",
                 placed.size(), delta);
    }

    // ── Phase 3.7: gameplay trigger zones (master file, fixed-size) ─────────
    // Moving a zone shifts centre/bbox/outline by the same delta; the record
    // size never changes, so this is a byte-exact in-place patch.
    if (!zonesSpliced) {
        const auto& regions = db.TriggerRegions().regions;
        std::vector<const TriggerRegion*> dirtyRegions;
        for (ObjectID id : scene.EntityOrder()) {
            const auto* e = scene.Find(id);
            if (!e || !e->dirty || e->kind != EntityKind::TriggerRegion) continue;
            if (e->elementIndex >= regions.size()) continue;
            if (regions[e->elementIndex].fileOffset == 0) continue;
            dirtyRegions.push_back(&regions[e->elementIndex]);
        }
        if (!dirtyRegions.empty()) {
            if (makeBackup) {
                std::filesystem::path mbak;
                if (auto r = MakeBackupOnce(masterPath, mbak); !r)
                    return Result<SaveReport>::Err(r.error);
            }
            std::fstream mf(masterPath,
                            std::ios::binary | std::ios::in | std::ios::out);
            if (!mf)
                return Result<SaveReport>::Err("Cannot open master for zone patch");
            for (const TriggerRegion* r : dirtyRegions) {
                const float c[2]  = { r->center.x, r->center.y };
                const float bb[4] = { r->bbMin.x, r->bbMin.y,
                                      r->bbMax.x, r->bbMax.y };
                if (!WriteAt(mf, r->fileOffset + 4, c, sizeof(c)) ||
                    !WriteAt(mf, r->fileOffset + 32, bb, sizeof(bb)))
                    return Result<SaveReport>::Err("Zone patch write failed");
                if (!r->outline.empty()) {
                    std::vector<float> verts;
                    verts.reserve(r->outline.size() * 2);
                    for (const auto& v : r->outline) {
                        verts.push_back(v.x);
                        verts.push_back(v.y);
                    }
                    if (!WriteAt(mf, r->fileOffset + 68, verts.data(),
                                 verts.size() * sizeof(float)))
                        return Result<SaveReport>::Err("Zone outline write failed");
                }
                ++report.regionsPatched;
            }
            mf.flush();
            if (!mf) return Result<SaveReport>::Err("Master flush failed (zones)");
            LOG_INFO("Exporter: patched {} trigger zone(s) in the master file",
                     report.regionsPatched);
        }
    }

    // ── Phase 4: in-place transform patches (non-rebuilt data) ──────────────
    // Rebuilt scenery containers already encode current transforms.
    std::set<std::pair<uint32_t, size_t>> rebuiltContainers;
    for (const auto& rb : rebuilt)
        for (const auto& fix : rb.fixes)
            rebuiltContainers.insert({ rb.number, fix.containerIndex });
    {
        std::fstream f(streamPath, std::ios::binary | std::ios::in | std::ios::out);
        if (!f) return Result<SaveReport>::Err("Cannot open stream for patching");

        for (ObjectID id : scene.EntityOrder()) {
            const auto* e = scene.Find(id);
            if (!e || !e->dirty) continue;

            auto secIt = db.LoadedSections().find(e->sectionNumber);
            if (secIt == db.LoadedSections().end()) continue;
            auto& sec = secIt->second;

            if (e->kind == EntityKind::SceneryInstance) {
                if (rebuiltContainers.count({ e->sectionNumber, e->containerIndex }))
                    continue;   // already encoded by the rebuild
                if (e->containerIndex >= sec.sceneries.size()) continue;
                auto& sc = sec.sceneries[e->containerIndex];
                if (e->elementIndex >= sc.instances.size()) continue;
                const auto& inst = sc.instances[e->elementIndex];
                if (inst.fileOffset == 0)
                    return Result<SaveReport>::Err(
                        "Instance '" + e->name + "' has no file offset");

                uint8_t rec[64] = {};
                ScenerySectionParser::PatchInstanceTransform(rec, inst);
                // Persist editable flags (record +24 / +28) alongside the
                // transform. Unchanged instances write back the same bytes.
                std::memcpy(rec + 24, &inst.flagsA, 4);
                std::memcpy(rec + 28, &inst.flagsB, 4);
                if (!WriteAt(f, inst.fileOffset,      rec,      32) ||
                    !WriteAt(f, inst.fileOffset + 32, rec + 32, 30))
                    return Result<SaveReport>::Err("Write error at '" + e->name + "'");
                ++report.instancesPatched;
            } else {
                if (e->containerIndex >= sec.solidLists.size()) continue;
                auto& sl = sec.solidLists[e->containerIndex];
                if (e->elementIndex >= sl.objects.size()) continue;
                const auto& obj = sl.objects[e->elementIndex];
                if (obj.headerFileOffset == 0)
                    return Result<SaveReport>::Err(
                        "Object '" + e->name + "' has no file offset");

                float m[16];
                std::memcpy(m, glm::value_ptr(obj.transform), sizeof(m));
                // Persist the transform (header +64) and editable flags (+24).
                if (!WriteAt(f, obj.headerFileOffset + 64, m, sizeof(m)) ||
                    !WriteAt(f, obj.headerFileOffset + 24, &obj.flags, 4))
                    return Result<SaveReport>::Err("Write error at '" + e->name + "'");
                ++report.objectsPatched;
            }
        }
        f.flush();
        if (!f) return Result<SaveReport>::Err("Flush failed");
    }

    scene.MarkSaved();
    LOG_INFO("Exporter: {} instances + {} objects patched, {} sections rebuilt{}",
             report.instancesPatched, report.objectsPatched, report.sectionsRebuilt,
             report.streamRewritten ? " (stream rewritten)" : "");
    return Result<SaveReport>::Ok(std::move(report));
}

// ─── OBJ export ───────────────────────────────────────────────────────────────
Result<void> Exporter::ExportOBJ(const Scene& scene, const std::filesystem::path& path,
                                 uint32_t onlySection, bool includeScenery) {
    std::ofstream out(path);
    if (!out)
        return Result<void>::Err("Cannot create " + path.string());

    out << "# NFSMW Map Editor OBJ export\n";
    out << "# Coordinates are in game space (Z-up)\n";

    size_t vertexBase = 1;

    auto writeObject = [&](const SolidObject& obj, const glm::mat4& xf,
                           const std::string& name) {
        if (obj.meshes.empty()) return;
        out << "o " << name << "\n";
        for (const auto& mesh : obj.meshes) {
            for (const auto& v : mesh.vertices) {
                glm::vec4 p = xf * glm::vec4(v.pos[0], v.pos[1], v.pos[2], 1.0f);
                out << "v " << p.x << ' ' << p.y << ' ' << p.z << "\n";
            }
            for (const auto& v : mesh.vertices)
                out << "vt " << v.uv[0] << ' ' << 1.0f - v.uv[1] << "\n";
            for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                size_t a = vertexBase + mesh.indices[i];
                size_t b = vertexBase + mesh.indices[i + 1];
                size_t c = vertexBase + mesh.indices[i + 2];
                out << "f " << a << '/' << a << ' '
                            << b << '/' << b << ' '
                            << c << '/' << c << "\n";
            }
            vertexBase += mesh.vertices.size();
        }
    };

    const auto& db = scene.Database();
    for (const auto& [num, sec] : db.LoadedSections()) {
        if (onlySection && num != onlySection) continue;

        for (const auto& sl : sec.solidLists)
            for (const auto& obj : sl.objects)
                writeObject(obj, obj.transform,
                            obj.name + "_s" + std::to_string(num));

        if (includeScenery) {
            for (const auto& sc : sec.sceneries) {
                for (size_t i = 0; i < sc.instances.size(); ++i) {
                    const auto& inst = sc.instances[i];
                    if (inst.deleted) continue;
                    const auto* info = sc.InfoFor(inst);
                    if (!info) continue;
                    const SolidObject* model = nullptr;
                    for (int h = 0; h < 3 && !model; ++h)
                        if (info->modelHash[h])
                            model = scene.FindGeometryByHash(info->modelHash[h]);
                    if (!model) continue;
                    writeObject(*model, inst.Transform(),
                                info->name + "_i" + std::to_string(i));
                }
            }
        }
    }

    out.close();
    LOG_INFO("Exporter: OBJ written to {}", path.string());
    return Result<void>::Ok();
}

} // namespace nfsmw
