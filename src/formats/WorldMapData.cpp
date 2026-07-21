#include "formats/WorldMapData.h"
#include "core/Logger.h"
#include <cstring>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// The master 0x0003B800 chunk is a CARP article container (same family as the
// per-section WCollisionPack): 0x11 padding, a 16-byte 'PRAC' header, 16-byte
// TOC rows { u32 tag, u32 typeCode, u32 count, u32 offset } terminated by an
// 0xAA row, fill, then the article data region. Tags are stored byte-reversed
// on disk ('RNnd' appears as 'd','n','N','R').
//
// Verified on retail L2RA v1.3: 'RNnd' 4385 nodes @+211104 (32-byte stride),
// 'RNsg' 6538 segments @+407280 (22-byte stride); neighbouring row offsets
// confirm the strides exactly (RNpf 64 B, RNrd 8 B).
//
// The data-region base is not stored explicitly; it is recovered by scanning
// a small window after the TOC for the first base at which the node records
// decode to finite world-range coordinates. A legacy linear tag scan is kept
// as a fallback for dump variants that store tags in forward byte order.
// ─────────────────────────────────────────────────────────────────────────────

static constexpr uint32_t kMagicPRAC = 0x43415250u; // bytes 'P','R','A','C'
static constexpr uint32_t kTagRNndRev = 0x524E6E64u; // bytes 'd','n','N','R'
static constexpr uint32_t kTagRNsgRev = 0x524E7367u; // bytes 'g','s','N','R'

// Legacy (forward byte order) tags for the fallback scanner.
static constexpr uint32_t kTagRNnd = 0x646E4E52u; // 'R','N','n','d'
static constexpr uint32_t kTagRNsg = 0x67734E52u; // 'R','N','s','g'

static constexpr size_t kNodeStride = 32u;
static constexpr size_t kSegStride  = 22u;
static constexpr uint32_t kMaxNodes = 65536u;
static constexpr uint32_t kMaxSegs  = 131072u;
static constexpr float    kWorldRange = 20000.0f;

static uint32_t RdU32(std::span<const uint8_t> d, size_t off) {
    uint32_t v = 0;
    if (off + 4 <= d.size()) std::memcpy(&v, d.data() + off, 4);
    return v;
}

static bool PlausibleNode(std::span<const uint8_t> d, size_t off) {
    if (off + 12 > d.size()) return false;
    float f[3];
    std::memcpy(f, d.data() + off, 12);
    for (float v : f) {
        if (!(v == v) || v < -kWorldRange || v > kWorldRange) return false;
    }
    // Record layout is { x, height, y }: horizontal components are large on
    // road nodes while height stays small. Demand BOTH horizontals non-zero
    // and a sane height so an 8-byte-early anchor (which reads a trailing
    // zero pair + the next node's x) cannot pass.
    return f[0] != 0.0f && f[2] != 0.0f && f[1] > -1000.0f && f[1] < 2000.0f;
}

/// Scan `data` for the 4-byte tag and return the byte index just after it,
/// or SIZE_MAX if not found (legacy fallback path).
static size_t ScanForTag(std::span<const uint8_t> data, uint32_t tag) {
    if (data.size() < 4) return SIZE_MAX;
    const size_t lim = data.size() - 3;
    for (size_t i = 0; i < lim; ++i) {
        uint32_t v = 0;
        std::memcpy(&v, data.data() + i, 4);
        if (v == tag) return i + 4;
    }
    return SIZE_MAX;
}

static void ParseNodes(std::span<const uint8_t> payload, size_t pos,
                       uint32_t count, WorldRoadNetwork& net) {
    if (count > kMaxNodes) {
        LOG_WARN("WorldMapDataParser: node count {} exceeds sanity limit {}",
                 count, kMaxNodes);
        return;
    }
    if (pos + (size_t)count * kNodeStride > payload.size()) {
        LOG_WARN("WorldMapDataParser: node records overrun payload");
        return;
    }
    net.nodes.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        RoadNode n;
        // On-disk record order is { x, height, y }; the editor world is Z-up.
        std::memcpy(&n.x, payload.data() + pos + i * kNodeStride + 0, 4);
        std::memcpy(&n.z, payload.data() + pos + i * kNodeStride + 4, 4);
        std::memcpy(&n.y, payload.data() + pos + i * kNodeStride + 8, 4);
        net.nodes.push_back(n);
    }
    LOG_INFO("WorldMapDataParser: {} road nodes parsed", count);
}

static void ParseSegments(std::span<const uint8_t> payload, size_t pos,
                          uint32_t count, WorldRoadNetwork& net) {
    if (count > kMaxSegs) {
        LOG_WARN("WorldMapDataParser: segment count {} exceeds sanity limit {}",
                 count, kMaxSegs);
        return;
    }
    if (pos + (size_t)count * kSegStride > payload.size()) {
        LOG_WARN("WorldMapDataParser: segment records overrun payload");
        return;
    }
    net.segments.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        RoadSegment s;
        // Endpoint node indices sit at record +18/+20 (verified: 100% of
        // sampled retail records index inside the node array there, vs ~40%
        // at the old +0/+2 guess).
        std::memcpy(&s.nodeA, payload.data() + pos + i * kSegStride + 18, 2);
        std::memcpy(&s.nodeB, payload.data() + pos + i * kSegStride + 20, 2);
        if (s.nodeA < net.nodes.size() && s.nodeB < net.nodes.size())
            net.segments.push_back(s);
    }
    LOG_INFO("WorldMapDataParser: {} road segments parsed ({} invalid dropped)",
             net.segments.size(), count - net.segments.size());
}

/*static*/ WorldRoadNetwork WorldMapDataParser::Parse(std::span<const uint8_t> payload) {
    WorldRoadNetwork net;

    // ── Preferred path: structured CARP TOC ──────────────────────────────────
    size_t pad = 0;
    while (pad < payload.size() && payload[pad] == 0x11) ++pad;
    if (pad + 16 <= payload.size() && RdU32(payload, pad) == kMagicPRAC) {
        // 16-byte TOC rows after the 16-byte header, until the 0xAA terminator.
        size_t rowOff = pad + 16;
        uint32_t ndCount = 0, ndRel = 0, sgCount = 0, sgRel = 0;
        size_t tocEnd = rowOff;
        while (rowOff + 16 <= payload.size()) {
            const uint32_t tag = RdU32(payload, rowOff);
            if (tag == 0xAAAAAAAAu) { tocEnd = rowOff + 16; break; }
            const uint32_t count  = RdU32(payload, rowOff + 8);
            const uint32_t offset = RdU32(payload, rowOff + 12);
            if (tag == kTagRNndRev) { ndCount = count; ndRel = offset; }
            if (tag == kTagRNsgRev) { sgCount = count; sgRel = offset; }
            rowOff += 16;
            tocEnd = rowOff;
            if (rowOff > pad + 16 + 16 * 256) break;   // runaway guard
        }

        if (ndCount && ndRel) {
            // The data-region base is not recorded; probe a small window after
            // the TOC for the base at which the first nodes decode as finite
            // world coordinates.
            size_t base = SIZE_MAX;
            for (size_t b = tocEnd; b < tocEnd + 0x400 && b < payload.size();
                 b += 4) {
                const size_t at = b + ndRel;
                // Sample nodes spread across the array; require them all.
                bool ok = true;
                for (uint32_t s = 0; s < 6 && ok; ++s) {
                    const uint32_t idx = (ndCount > 1)
                        ? (uint32_t)(((uint64_t)s * (ndCount - 1)) / 5) : 0;
                    ok = PlausibleNode(payload, at + (size_t)idx * kNodeStride);
                }
                if (ok) { base = b; break; }
            }
            if (base != SIZE_MAX) {
                ParseNodes(payload, base + ndRel, ndCount, net);
                if (sgCount && sgRel)
                    ParseSegments(payload, base + sgRel, sgCount, net);
                if (!net.nodes.empty()) return net;
            } else {
                LOG_WARN("WorldMapDataParser: CARP TOC found but data base "
                         "could not be located; falling back to linear scan");
            }
        } else {
            LOG_WARN("WorldMapDataParser: CARP TOC has no 'RNnd' row; "
                     "falling back to linear scan");
        }
    }

    // ── Legacy fallback: linear scan for forward-order tags ──────────────────
    {
        size_t pos = ScanForTag(payload, kTagRNnd);
        if (pos == SIZE_MAX) {
            LOG_WARN("WorldMapDataParser: 'RNnd' section not found in CARP blob");
            return net;
        }
        if (pos + 4 > payload.size()) return net;
        const uint32_t count = RdU32(payload, pos);
        ParseNodes(payload, pos + 4, count, net);
    }
    {
        size_t pos = ScanForTag(payload, kTagRNsg);
        if (pos == SIZE_MAX) {
            LOG_WARN("WorldMapDataParser: 'RNsg' section not found; keeping {} nodes",
                     net.nodes.size());
            return net;
        }
        if (pos + 4 > payload.size()) return net;
        const uint32_t count = RdU32(payload, pos);
        ParseSegments(payload, pos + 4, count, net);
    }

    return net;
}

} // namespace nfsmw
