#include "formats/EventTriggers.h"
#include "core/Logger.h"
#include <cstring>
#include <cmath>
#include <unordered_set>

namespace nfsmw {

namespace {

template<typename T>
T ReadAt(std::span<const uint8_t> d, size_t off) {
    T v{};
    std::memcpy(&v, d.data() + off, sizeof(T));
    return v;
}

} // namespace

// ─── TriggerRegionParser ──────────────────────────────────────────────────────
Result<TriggerRegionPack> TriggerRegionParser::Parse(std::span<const uint8_t> payload,
                                                     uint64_t absOffset) {
    constexpr size_t kFixed = 68;   // bytes before the outline floats

    TriggerRegionPack pack;
    pack.fileOffset = absOffset;

    size_t off = 0;
    while (off + kFixed <= payload.size()) {
        TriggerRegion r;
        r.fileOffset = absOffset + off;
        r.type     = ReadAt<uint32_t>(payload, off + 0);
        r.center.x = ReadAt<float>(payload, off + 4);
        r.center.y = ReadAt<float>(payload, off + 8);
        r.dir.x    = ReadAt<float>(payload, off + 12);
        r.dir.y    = ReadAt<float>(payload, off + 16);
        r.radius   = ReadAt<float>(payload, off + 20);
        r.flagA    = ReadAt<uint32_t>(payload, off + 24);
        r.flagB    = ReadAt<uint32_t>(payload, off + 28);
        r.bbMin.x  = ReadAt<float>(payload, off + 32);
        r.bbMin.y  = ReadAt<float>(payload, off + 36);
        r.bbMax.x  = ReadAt<float>(payload, off + 40);
        r.bbMax.y  = ReadAt<float>(payload, off + 44);
        std::memcpy(r.extra.data(), payload.data() + off + 48, 16);
        const uint16_t vertexCount = ReadAt<uint16_t>(payload, off + 64);
        const uint16_t recordSize  = ReadAt<uint16_t>(payload, off + 66);

        // The embedded size field self-validates the layout. Refuse to
        // guess past a mismatch — a wrong stride would produce garbage
        // entities silently.
        const size_t expected = kFixed + size_t(vertexCount) * 8;
        if (recordSize != expected || off + expected > payload.size()) {
            return Result<TriggerRegionPack>::Err(
                "Trigger region record at +" + std::to_string(off) +
                " is inconsistent (count=" + std::to_string(vertexCount) +
                ", recordSize=" + std::to_string(recordSize) +
                ", expected=" + std::to_string(expected) + ")");
        }
        if (!std::isfinite(r.center.x) || !std::isfinite(r.center.y))
            ++pack.parseWarnings;

        r.outline.reserve(vertexCount);
        for (size_t i = 0; i < vertexCount; ++i) {
            glm::vec2 v;
            v.x = ReadAt<float>(payload, off + kFixed + i * 8);
            v.y = ReadAt<float>(payload, off + kFixed + i * 8 + 4);
            r.outline.push_back(v);
        }

        pack.regions.push_back(std::move(r));
        off += expected;
    }

    // Issue #41 fix: return a warning instead of a hard error on trailing bytes.
    // Retail files commonly pad chunks to alignment boundaries; hard-erroring
    // here drops all trigger regions even when every record parsed correctly.
    if (off != payload.size()) {
        ++pack.parseWarnings;
        LOG_WARN("TriggerRegions: {} trailing bytes after {} records — likely "
                 "alignment padding; regions retained",
                 payload.size() - off, pack.regions.size());
    }

    LOG_INFO("TriggerRegions: {} records parsed (exact consumption)",
             pack.regions.size());
    return Result<TriggerRegionPack>::Ok(std::move(pack));
}

// ─── PositionMarkerParser ─────────────────────────────────────────────────────
Result<std::vector<PositionMarker>> PositionMarkerParser::Parse(
        std::span<const uint8_t> payload, uint64_t absOffset, int* warnings) {
    constexpr size_t kRecord = 48;

    // Optional leading pad dword (0x11111111 on retail data).
    size_t off = 0;
    while (off + 4 <= payload.size() &&
           ReadAt<uint32_t>(payload, off) == 0x11111111u &&
           (payload.size() - off - 4) % kRecord == 0)
        off += 4;

    if ((payload.size() - off) % kRecord != 0) {
        return Result<std::vector<PositionMarker>>::Err(
            "Position marker chunk size " + std::to_string(payload.size()) +
            " is not pad + N*48");
    }

    std::vector<PositionMarker> out;
    out.reserve((payload.size() - off) / kRecord);
    int warn = 0;

    for (; off + kRecord <= payload.size(); off += kRecord) {
        // Sanity: every record starts 11, 11 on retail data (version pair).
        if (ReadAt<uint32_t>(payload, off + 0) != 11 ||
            ReadAt<uint32_t>(payload, off + 4) != 11)
            ++warn;

        PositionMarker m;
        m.fileOffset = absOffset + off;
        m.hash   = ReadAt<uint32_t>(payload, off + 8);
        m.index  = ReadAt<uint32_t>(payload, off + 12);
        m.pos.x  = ReadAt<float>(payload, off + 16);
        m.pos.y  = ReadAt<float>(payload, off + 20);
        m.pos.z  = ReadAt<float>(payload, off + 24);
        m.paramA = ReadAt<uint32_t>(payload, off + 32);
        m.paramB = ReadAt<uint32_t>(payload, off + 36);
        if (!std::isfinite(m.pos.x) || !std::isfinite(m.pos.y) ||
            !std::isfinite(m.pos.z)) {
            ++warn;
            continue;
        }
        out.push_back(m);
    }

    if (warnings) *warnings += warn;
    LOG_INFO("PositionMarkers: {} records parsed ({} warnings)", out.size(), warn);
    return Result<std::vector<PositionMarker>>::Ok(std::move(out));
}

// ─── EventSequenceParser ──────────────────────────────────────────────────────
Result<EventSequence> EventSequenceParser::Parse(std::span<const uint8_t> payload,
                                                 uint64_t absOffset) {
    EventSequence seq;
    seq.fileOffset = absOffset;
    seq.raw.assign(payload.begin(), payload.end());

    // Header: 8 pad bytes, control dword, zeros, then a 'CARP' directory at
    // +0x18. The 'CARP' entry's second dword is the number of 16-byte
    // entries that follow (can exceed the 0x118 minimum header). Each entry:
    // u16 index, char tag[2], u8 typeCode, u24 size, u32 value, u32 offset.
    // The 'Ni' entry's value is the sequence name hash.
    size_t hdrEnd = std::min<size_t>(0x118, payload.size());
    if (payload.size() >= 0x28 &&
        payload[0x18 + 2] == 'A' && payload[0x18 + 3] == 'C') {   // 'CARP' LE
        const uint32_t count = ReadAt<uint32_t>(payload, 0x20);
        if (count <= 4096)
            hdrEnd = std::min(payload.size(), size_t(0x28) + size_t(count) * 16);
    }
    for (size_t off = 0x28; off + 16 <= hdrEnd; off += 16) {
        const char t0 = (char)payload[off + 2];
        const char t1 = (char)payload[off + 3];
        if (t0 == 'N' && t1 == 'i') {
            seq.nameHash = ReadAt<uint32_t>(payload, off + 8);
            break;
        }
        // Directory can end early at the 0xAA fill.
        if (payload[off] == 0xAA && payload[off + 1] == 0xAA) break;
    }

    // Embedded ASCII strings (event/sfx/particle names) from the script
    // records — display only.
    // Issue #36: track seen strings in a hash set so dedup is O(1) instead
    // of an O(n) std::find against seq.strings for every candidate.
    std::string cur;
    std::unordered_set<std::string> seen;
    for (size_t i = hdrEnd; i < payload.size(); ++i) {
        const char c = (char)payload[i];
        if (c >= 0x20 && c < 0x7F) {
            cur.push_back(c);
        } else {
            if (cur.size() >= 4 && seen.insert(cur).second)
                seq.strings.push_back(cur);
            cur.clear();
        }
        if (seq.strings.size() >= 32) break;   // plenty for display
    }

    return Result<EventSequence>::Ok(std::move(seq));
}

} // namespace nfsmw
