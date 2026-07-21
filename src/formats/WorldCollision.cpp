#include "formats/WorldCollision.h"
#include "core/Logger.h"
#include <algorithm>
#include <cstring>

namespace nfsmw {

namespace {

constexpr uint8_t kFillByte = 0xAA;   // uninitialised fill inside WCollisionPack

/// Bytes of 0x11 padding needed so `offset` reaches the next 16-byte boundary
/// (0 when already aligned) — mirrors the retail loader's (ptr+0x17) & ~0xF.
uint32_t PadTo16(uint64_t offset) {
    return (uint32_t)((16 - (offset & 15)) & 15);
}

uint32_t RdU32(std::span<const uint8_t> d, size_t off) {
    uint32_t v = 0;
    if (off + 4 <= d.size()) std::memcpy(&v, d.data() + off, 4);
    return v;
}

void AppendU32(std::vector<uint8_t>& v, uint32_t x) {
    const size_t n = v.size();
    v.resize(n + 4);
    std::memcpy(v.data() + n, &x, 4);
}

size_t Skip11(std::span<const uint8_t> d) {
    size_t o = 0;
    while (o < d.size() && d[o] == kChunkPadByte) ++o;
    return o;
}

} // namespace

// ── SmackableRecord field accessors ──────────────────────────────────────────

glm::vec3 SmackableRecord::StoredDir() const {
    glm::vec3 v;
    std::memcpy(&v, raw.data() + 0x04, 12);
    return v;
}
glm::vec3 SmackableRecord::StoredPos() const {
    glm::vec3 v;
    std::memcpy(&v, raw.data() + 0x10, 12);
    return v;
}
void SmackableRecord::SetWorldPos(const glm::vec3& w) {
    const glm::vec3 s = SmackableWorldToStored(w);
    std::memcpy(raw.data() + 0x10, &s, 12);
}
void SmackableRecord::SetStoredDir(const glm::vec3& d) {
    std::memcpy(raw.data() + 0x04, &d, 12);
}
uint32_t SmackableRecord::AssetHash() const {
    uint32_t v; std::memcpy(&v, raw.data() + 0x20, 4); return v;
}
uint32_t SmackableRecord::ParamHash() const {
    uint32_t v; std::memcpy(&v, raw.data() + 0x28, 4); return v;
}
uint16_t SmackableRecord::GlobalId() const {
    uint16_t v; std::memcpy(&v, raw.data() + 0x2C, 2); return v;
}
uint32_t SmackableRecord::LocalIndex() const {
    uint32_t v; std::memcpy(&v, raw.data() + 0x30, 4); return v;
}
void SmackableRecord::SetLocalIndex(uint32_t idx) {
    std::memcpy(raw.data() + 0x30, &idx, 4);
}

// ── SmackablePack ─────────────────────────────────────────────────────────────

Result<SmackablePack> SmackablePackParser::Parse(std::span<const uint8_t> payload,
                                                 uint64_t absPayloadOffset) {
    SmackablePack pack;
    const size_t pad = Skip11(payload);
    if (pad + 16 > payload.size())
        return Result<SmackablePack>::Err("Smackable chunk too small");

    std::memcpy(pack.headerRaw.data(), payload.data() + pad, 16);

    int16_t count = 0;
    std::memcpy(&count, pack.headerRaw.data() + 0x0C, 2);
    if (count < 0)
        return Result<SmackablePack>::Err("Smackable count negative");

    const size_t recBase = pad + 16;
    if (recBase + (size_t)count * 64 > payload.size())
        return Result<SmackablePack>::Err(
            "Smackable records exceed chunk payload (count " +
            std::to_string(count) + ")");

    pack.records.resize((size_t)count);
    for (size_t i = 0; i < (size_t)count; ++i)
        std::memcpy(pack.records[i].raw.data(),
                    payload.data() + recBase + i * 64, 64);
    pack.diskCount = pack.records.size();

    pack.fileOffset = absPayloadOffset >= 8 ? absPayloadOffset - 8 : 0;
    return Result<SmackablePack>::Ok(std::move(pack));
}

std::vector<uint8_t> SmackablePackParser::Build(const SmackablePack& pack,
                                                uint64_t chunkStartOffset) {
    // Payload starts at chunkStartOffset + 8; the 16B header must land on a
    // 16-byte boundary.
    const uint32_t pad = PadTo16(chunkStartOffset + 8);
    const uint16_t live = (uint16_t)pack.LiveCount();

    std::vector<uint8_t> payload;
    payload.reserve(pad + 16 + (size_t)live * 64);
    payload.insert(payload.end(), pad, kChunkPadByte);

    std::array<uint8_t, 16> hdr = pack.headerRaw;
    const int16_t count16 = (int16_t)live;
    std::memcpy(hdr.data() + 0x0C, &count16, 2);
    hdr[0x0E] = 0;   // runtime "processed" flag must be clear on disk
    payload.insert(payload.end(), hdr.begin(), hdr.end());

    for (const auto& rec : pack.records) {
        if (rec.deleted) continue;
        // localIndex is preserved as stored: retail sections start at a
        // per-section base (header +0x0A), so re-sequencing from zero would
        // corrupt the mapping. Clones receive fresh indices at clone time.
        payload.insert(payload.end(), rec.raw.begin(), rec.raw.end());
    }

    std::vector<uint8_t> out;
    out.reserve(payload.size() + 8);
    AppendU32(out, ChunkIDExt::SmackableSpawners);
    AppendU32(out, (uint32_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// ── TerrainCollision ──────────────────────────────────────────────────────────

Result<TerrainCollision> TerrainCollisionParser::Parse(
        std::span<const uint8_t> payload, uint64_t absPayloadOffset) {
    TerrainCollision mesh;
    const size_t pad = Skip11(payload);
    if (pad + 24 > payload.size())
        return Result<TerrainCollision>::Err("Terrain collision chunk too small");

    std::memcpy(mesh.headerRaw.data(), payload.data() + pad, 24);
    const uint32_t count = RdU32(payload, pad + 0x0C);

    const size_t triBase = pad + 24;
    if (triBase + (size_t)count * 18 > payload.size())
        return Result<TerrainCollision>::Err(
            "Terrain triangles exceed chunk payload (count " +
            std::to_string(count) + ")");

    mesh.tris.resize(count);
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* r = payload.data() + triBase + i * 18;
        std::memcpy(mesh.tris[i].x.data(), r,      6);
        std::memcpy(mesh.tris[i].y.data(), r + 6,  6);
        std::memcpy(mesh.tris[i].z.data(), r + 12, 6);
    }
    mesh.tailRaw.assign(payload.begin() + (std::ptrdiff_t)(triBase + count * 18),
                        payload.end());
    mesh.fileOffset = absPayloadOffset >= 8 ? absPayloadOffset - 8 : 0;
    return Result<TerrainCollision>::Ok(std::move(mesh));
}

std::vector<uint8_t> TerrainCollisionParser::Build(const TerrainCollision& mesh,
                                                   uint64_t chunkStartOffset) {
    const uint32_t pad = PadTo16(chunkStartOffset + 8);
    const uint32_t live = (uint32_t)mesh.LiveCount();

    std::vector<uint8_t> payload;
    payload.reserve(pad + 24 + (size_t)live * 18 + mesh.tailRaw.size());
    payload.insert(payload.end(), pad, kChunkPadByte);

    std::array<uint8_t, 24> hdr = mesh.headerRaw;
    std::memcpy(hdr.data() + 0x0C, &live, 4);
    // +0x10..0x17 hold runtime list links once loaded; keep zero on disk.
    std::memset(hdr.data() + 0x10, 0, 8);
    payload.insert(payload.end(), hdr.begin(), hdr.end());

    for (const auto& t : mesh.tris) {
        if (t.deleted) continue;
        uint8_t r[18];
        std::memcpy(r,      t.x.data(), 6);
        std::memcpy(r + 6,  t.y.data(), 6);
        std::memcpy(r + 12, t.z.data(), 6);
        payload.insert(payload.end(), r, r + 18);
    }
    payload.insert(payload.end(), mesh.tailRaw.begin(), mesh.tailRaw.end());

    std::vector<uint8_t> out;
    out.reserve(payload.size() + 8);
    AppendU32(out, ChunkIDExt::TerrainCollision);
    AppendU32(out, (uint32_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// ── EmitterPlacementPack (0x0003BC00) ─────────────────────────────────────────

uint32_t EmitterPlacement::EmitterHash() const {
    uint32_t v; std::memcpy(&v, raw.data(), 4); return v;
}
glm::vec3 EmitterPlacement::Position() const {
    glm::vec3 p; std::memcpy(&p, raw.data() + 0x10 + 12 * 4, 12); return p;
}
void EmitterPlacement::SetPosition(const glm::vec3& p) {
    std::memcpy(raw.data() + 0x10 + 12 * 4, &p, 12);
}

Result<EmitterPlacementPack> EmitterPlacementParser::Parse(
        std::span<const uint8_t> payload, uint64_t absPayloadOffset) {
    EmitterPlacementPack pack;
    const size_t pad = Skip11(payload);
    if (pad + 16 > payload.size())
        return Result<EmitterPlacementPack>::Err("Emitter chunk too small");
    std::memcpy(pack.headerRaw.data(), payload.data() + pad, 16);
    const uint32_t count = RdU32(payload, pad + 8);
    const size_t base = pad + 16;
    if (base + (size_t)count * 80 > payload.size())
        return Result<EmitterPlacementPack>::Err(
            "Emitter records exceed chunk payload (count " +
            std::to_string(count) + ")");
    pack.records.resize(count);
    for (size_t i = 0; i < count; ++i)
        std::memcpy(pack.records[i].raw.data(), payload.data() + base + i * 80,
                    80);
    pack.tailRaw.assign(payload.begin() + (std::ptrdiff_t)(base + (size_t)count * 80),
                        payload.end());
    pack.fileOffset = absPayloadOffset >= 8 ? absPayloadOffset - 8 : 0;
    return Result<EmitterPlacementPack>::Ok(std::move(pack));
}

std::vector<uint8_t> EmitterPlacementParser::Build(
        const EmitterPlacementPack& pack, uint64_t chunkStartOffset) {
    const uint32_t pad = PadTo16(chunkStartOffset + 8);
    const uint32_t live = (uint32_t)pack.LiveCount();
    std::vector<uint8_t> payload;
    payload.reserve(pad + 16 + (size_t)live * 80);
    payload.insert(payload.end(), pad, kChunkPadByte);
    std::array<uint8_t, 16> hdr = pack.headerRaw;
    std::memcpy(hdr.data() + 8, &live, 4);
    payload.insert(payload.end(), hdr.begin(), hdr.end());
    for (const auto& r : pack.records) {
        if (r.deleted) continue;
        payload.insert(payload.end(), r.raw.begin(), r.raw.end());
    }
    payload.insert(payload.end(), pack.tailRaw.begin(), pack.tailRaw.end());
    std::vector<uint8_t> out;
    out.reserve(payload.size() + 8);
    AppendU32(out, ChunkIDExt::EmitterPlacements);
    AppendU32(out, (uint32_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

// ── CollisionPack (WCollisionPack, 0x0003B801) ────────────────────────────────

Result<CollisionPack> CollisionPackParser::Parse(std::span<const uint8_t> payload,
                                                 uint64_t absPayloadOffset) {
    CollisionPack pack;
    const size_t pad = Skip11(payload);
    pack.leadPad = (uint32_t)pad;
    pack.totalChunkPayloadSize = (uint32_t)payload.size();
    pack.fileOffset = absPayloadOffset >= 8 ? absPayloadOffset - 8 : 0;

    if (pad + 16 + 0x28 > payload.size())
        return Result<CollisionPack>::Err("Collision pack too small");

    const size_t base = pad + 16;                 // after the inner header
    pack.sectionId = RdU32(payload, pad + 4);
    std::memcpy(pack.carpHeaderRaw.data(), payload.data() + base, 0x28);

    if (RdU32(payload, base) != 0x43415250u)      // 'PRAC'
        return Result<CollisionPack>::Err("Collision pack missing CARP magic");

    // TOC rows follow the CARP header until the terminator row.
    size_t rowOff = base + 0x28;
    std::vector<std::array<uint8_t, 16>> rows;
    bool haveTerm = false;
    while (rowOff + 16 <= payload.size()) {
        std::array<uint8_t, 16> row{};
        std::memcpy(row.data(), payload.data() + rowOff, 16);
        // Tag bytes are stored low-to-high: +10 = 'a'/'i', +11 = 'c'.
        const char cLo = (char)row[10], cHi = (char)row[11];
        const bool isArticle = (cHi == 'c') && (cLo == 'a' || cLo == 'i');
        if (!isArticle) {
            // Terminator row: { u32 caCount, u32 runtime-size hint, 0xAA
            // fill }. The hint does not match any in-file span on several
            // retail sections — preserved verbatim, never interpreted.
            std::memcpy(pack.terminatorRaw.data(), row.data(), 16);
            haveTerm = true;
            rowOff += 16;
            break;
        }
        rows.push_back(row);
        rowOff += 16;
        if (rows.size() > 4096)
            return Result<CollisionPack>::Err("Collision pack TOC runaway");
    }
    if (!haveTerm)
        return Result<CollisionPack>::Err("Collision pack TOC has no terminator");

    // Between the terminator and the article data sits 0xAA fill, the
    // section-name string, and more fill; keep the whole span verbatim in
    // midRaw and decode the name for diagnostics only.
    size_t dataStart = rowOff;
    {
        while (dataStart < payload.size() && payload[dataStart] == kFillByte)
            ++dataStart;
        const size_t nameStart = dataStart;
        while (dataStart < payload.size() && payload[dataStart] != 0)
            ++dataStart;
        pack.name.assign((const char*)payload.data() + nameStart,
                         dataStart - nameStart);
        if (dataStart < payload.size()) ++dataStart;   // NUL
        while (dataStart < payload.size() && payload[dataStart] == kFillByte)
            ++dataStart;                               // fill up to data
    }
    pack.midRaw.assign(payload.begin() + (std::ptrdiff_t)rowOff,
                       payload.begin() + (std::ptrdiff_t)dataStart);

    // Slice articles by cumulative end offsets.
    uint32_t prevEnd = 0;
    for (const auto& row : rows) {
        CollisionArticle art;
        art.flags    = RdU32(std::span<const uint8_t>(row), 0);
        const uint32_t end = RdU32(std::span<const uint8_t>(row), 4);
        std::memcpy(&art.index, row.data() + 8, 2);
        art.tag[0] = (char)row[11];        // 'c'
        art.tag[1] = (char)row[10];        // 'a' / 'i'
        art.sizeCode = RdU32(std::span<const uint8_t>(row), 12);
        if (end < prevEnd || dataStart + end > payload.size())
            return Result<CollisionPack>::Err("Collision article span invalid");
        art.data.assign(payload.begin() + (std::ptrdiff_t)(dataStart + prevEnd),
                        payload.begin() + (std::ptrdiff_t)(dataStart + end));
        prevEnd = end;
        pack.articles.push_back(std::move(art));
    }
    // Everything after the last article (undecoded footer + fill) verbatim.
    pack.tailRaw.assign(payload.begin() + (std::ptrdiff_t)(dataStart + prevEnd),
                        payload.end());

    return Result<CollisionPack>::Ok(std::move(pack));
}

std::vector<uint8_t> CollisionPackParser::Build(const CollisionPack& pack) {
    std::vector<uint8_t> payload;
    payload.reserve(pack.totalChunkPayloadSize + 8);
    payload.insert(payload.end(), pack.leadPad, kChunkPadByte);

    // Inner header: innerTotal patched after assembly, sectionId, zero.
    const size_t innerHdrAt = payload.size();
    AppendU32(payload, 0);                    // innerTotal placeholder
    AppendU32(payload, pack.sectionId);
    AppendU32(payload, 0);
    AppendU32(payload, 0);

    payload.insert(payload.end(), pack.carpHeaderRaw.begin(),
                   pack.carpHeaderRaw.end());

    // TOC rows with recomputed cumulative ends (deleted => zero-size span).
    uint32_t cum = 0;
    uint32_t caCount = 0;
    for (const auto& art : pack.articles) {
        if (!art.deleted) cum += (uint32_t)art.data.size();
        std::array<uint8_t, 16> row{};
        std::memcpy(row.data(), &art.flags, 4);
        std::memcpy(row.data() + 4, &cum, 4);
        std::memcpy(row.data() + 8, &art.index, 2);
        row[10] = (uint8_t)art.tag[1];     // 'a' / 'i'
        row[11] = (uint8_t)art.tag[0];     // 'c'
        std::memcpy(row.data() + 12, &art.sizeCode, 4);
        payload.insert(payload.end(), row.begin(), row.end());
        if (art.tag[1] == 'a' && !art.deleted) ++caCount;
    }
    // Terminator row preserved verbatim (see Parse); silence the otherwise
    // unused live-'ca' counter, kept for future use once the terminator's
    // count semantics are probed in-game.
    (void)caCount;
    payload.insert(payload.end(), pack.terminatorRaw.begin(),
                   pack.terminatorRaw.end());

    payload.insert(payload.end(), pack.midRaw.begin(), pack.midRaw.end());

    for (const auto& art : pack.articles) {
        if (art.deleted) continue;
        payload.insert(payload.end(), art.data.begin(), art.data.end());
    }

    // Original trailing bytes verbatim, then extend with 0xAA when deletions
    // shrank the data region — keeps the chunk size (and everything after it
    // in the section) exactly in place.
    payload.insert(payload.end(), pack.tailRaw.begin(), pack.tailRaw.end());
    if (payload.size() < pack.totalChunkPayloadSize)
        payload.insert(payload.end(),
                       pack.totalChunkPayloadSize - payload.size(), kFillByte);
    else if (payload.size() > pack.totalChunkPayloadSize)
        LOG_WARN("CollisionPack: rebuilt payload larger than original "
                 "({} > {}) — chunk will grow", payload.size(),
                 pack.totalChunkPayloadSize);

    // innerTotal = bytes following the 16-byte inner header.
    const uint32_t innerTotal = (uint32_t)(payload.size() - innerHdrAt - 16);
    std::memcpy(payload.data() + innerHdrAt, &innerTotal, 4);

    std::vector<uint8_t> out;
    out.reserve(payload.size() + 8);
    AppendU32(out, ChunkIDExt::WCollisionPack);
    AppendU32(out, (uint32_t)payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

} // namespace nfsmw
