#include "core/LZCDecompressor.h"
#include "core/Logger.h"
#include <cstring>
#include <algorithm>

namespace nfsmw {

// ─── Magic constants ──────────────────────────────────────────────────────────
static constexpr uint32_t kMagicJDLZ = 0x5A4C444A; // 'JDLZ'
static constexpr uint32_t kMagicHUFF = 0x46465548; // 'HUFF' (unsupported)
static constexpr uint32_t kMagicRAWW = 0x57574152; // 'RAWW' (stored)
static constexpr uint32_t kMagicCOMP = 0x504D4F43; // 'COMP' (unsupported)

bool LZCDecompressor::IsCompressed(std::span<const uint8_t> data) {
    if (data.size() < 4) return false;
    uint32_t magic = 0;
    std::memcpy(&magic, data.data(), 4);
    return magic == kMagicJDLZ || magic == kMagicHUFF ||
           magic == kMagicRAWW || magic == kMagicCOMP;
}

Result<std::vector<uint8_t>> LZCDecompressor::Decompress(std::span<const uint8_t> data) {
    if (data.size() < 16)
        return Result<std::vector<uint8_t>>::Err("LZC: buffer too small for header");

    uint32_t magic = 0;
    std::memcpy(&magic, data.data(), 4);

    switch (magic) {
        case kMagicJDLZ:
            return DecompressJDLZ(data);
        case kMagicRAWW: {
            // Stored, not compressed: payload follows the 16-byte header.
            std::vector<uint8_t> out(data.begin() + 16, data.end());
            return Result<std::vector<uint8_t>>::Ok(std::move(out));
        }
        case kMagicHUFF:
            return Result<std::vector<uint8_t>>::Err("LZC: HUFF compression not supported");
        case kMagicCOMP:
            return Result<std::vector<uint8_t>>::Err("LZC: COMP compression not supported");
        default:
            return Result<std::vector<uint8_t>>::Err("LZC: unknown magic");
    }
}

// ─── JDLZ ────────────────────────────────────────────────────────────────────
// Two interleaved flag streams (flags1/flags2), refilled a byte at a time with
// a 0x100 sentinel. flags1 selects literal vs back-reference; flags2 selects
// the back-reference encoding:
//   near: length = ((b0 & 0xF0) << 4 | b1) + 3,  distance = (b0 & 0x0F) + 1
//   far:  length = (b0 & 0x1F) + 3,              distance = ((b0 & 0xE0) << 3 | b1) + 17
Result<std::vector<uint8_t>> LZCDecompressor::DecompressJDLZ(std::span<const uint8_t> data) {
    uint32_t outLen = 0;
    std::memcpy(&outLen, data.data() + 8, 4);

    // Guard against absurd headers (corrupt files).
    if (outLen > (1u << 30))
        return Result<std::vector<uint8_t>>::Err("JDLZ: implausible decompressed size");

    std::vector<uint8_t> out(outLen);

    size_t pos    = 16;
    size_t outPos = 0;
    uint32_t flags1 = 1, flags2 = 1;

    const size_t n = data.size();

    while (pos < n && outPos < outLen) {
        if (flags1 == 1) {
            if (pos >= n) break;
            flags1 = data[pos++] | 0x100u;
        }
        if (flags2 == 1) {
            if (pos >= n) break;
            flags2 = data[pos++] | 0x100u;
        }

        if (flags1 & 1) {
            if (pos + 1 >= n) break;
            size_t length, dist;
            if (flags2 & 1) { // near reference
                length = ((static_cast<size_t>(data[pos]) & 0xF0) << 4 | data[pos + 1]) + 3;
                dist   = (static_cast<size_t>(data[pos]) & 0x0F) + 1;
            } else {          // far reference
                length = (static_cast<size_t>(data[pos]) & 0x1F) + 3;
                dist   = ((static_cast<size_t>(data[pos]) & 0xE0) << 3 | data[pos + 1]) + 17;
            }
            pos += 2;

            if (dist > outPos)
                return Result<std::vector<uint8_t>>::Err("JDLZ: back-reference before start of output");

            for (size_t i = 0; i < length && outPos < outLen; ++i, ++outPos)
                out[outPos] = out[outPos - dist];

            flags2 >>= 1;
        } else {
            if (outPos < outLen)
                out[outPos++] = data[pos++];
        }
        flags1 >>= 1;
    }

    if (outPos != outLen) {
        LOG_WARN("JDLZ: expected {} bytes, produced {}", outLen, outPos);
        return Result<std::vector<uint8_t>>::Err("JDLZ: truncated stream");
    }

    LOG_DEBUG("JDLZ: decompressed {} -> {} bytes", data.size(), out.size());
    return Result<std::vector<uint8_t>>::Ok(std::move(out));
}

// ─── JDLZ compression ──────────────────────────────────────────────────────────
// Faithful inverse of DecompressJDLZ: a greedy LZ77 encoder that simulates the
// decoder's exact two-flag-stream state machine, reserving each control byte at
// the moment the decoder would read it and back-patching its bits.
//
//   flags1 bit 0 = literal, 1 = back-reference (refilled every 8 tokens)
//   flags2 bit 1 = near ref, 0 = far ref       (refilled every 8 references;
//                                                also read once at the start)
//   near: dist 1..16,    length 3..4098   (b0/b1: len-3 in 12 bits, dist-1 lo)
//   far:  dist 17..2064, length 3..34     (b0/b1: dist-17 in 11 bits, len-3 lo)
Result<std::vector<uint8_t>> LZCDecompressor::Compress(std::span<const uint8_t> data) {
    const size_t n = data.size();
    std::vector<uint8_t> out;
    out.reserve(n + n / 7 + 32);

    // 16-byte header; sizes patched at the end.
    const uint8_t hdr[16] = { 'J','D','L','Z', 0x02, 0x10, 0,0, 0,0,0,0, 0,0,0,0 };
    out.insert(out.end(), hdr, hdr + 16);
    { uint32_t dl = (uint32_t)n; std::memcpy(out.data() + 8, &dl, 4); }

    // ── Match finder: hash of 3 bytes -> chained previous positions ──────────
    constexpr int      kMaxNear = 16;     // near-ref max distance
    constexpr int      kMaxDist = 2064;   // far-ref max distance (window)
    constexpr size_t   kNearMaxLen = 4098;
    constexpr size_t   kFarMaxLen  = 34;
    constexpr int      kMaxProbes  = 64;  // chain search depth (speed vs ratio)
    constexpr uint32_t kHashSize   = 1u << 16;

    std::vector<int> head(kHashSize, -1);
    std::vector<int> prev(n, -1);
    auto hash3 = [&](size_t p) -> uint32_t {
        return ((uint32_t)data[p] * 506832829u +
                (uint32_t)data[p + 1] * 2654435761u +
                (uint32_t)data[p + 2] * 40503u) >> 16 & (kHashSize - 1);
    };
    auto insert = [&](size_t p) {
        if (p + 2 >= n) return;
        uint32_t h = hash3(p);
        prev[p] = head[h];
        head[h] = (int)p;
    };

    // ── Flag-stream bookkeeping (mirrors the decoder) ────────────────────────
    uint32_t f1 = 1, f2 = 1;          // 1 == "exhausted, needs refill"
    size_t   f1Idx = 0, f2Idx = 0;    // output index of the live control byte
    int      f1Bit = 0, f2Bit = 0;    // next bit position within that byte

    size_t i = 0;
    while (i < n) {
        // Loop top: refill flags1 then flags2, exactly as the decoder reads them.
        if (f1 == 1) { out.push_back(0); f1Idx = out.size() - 1; f1Bit = 0; f1 = 0x100; }
        if (f2 == 1) { out.push_back(0); f2Idx = out.size() - 1; f2Bit = 0; f2 = 0x100; }

        // Find the longest match within the window.
        size_t bestLen = 0, bestDist = 0;
        if (i + 2 < n) {
            const size_t minPos = i > (size_t)kMaxDist ? i - kMaxDist : 0;
            int cand = head[hash3(i)];
            int probes = kMaxProbes;
            while (cand >= 0 && (size_t)cand >= minPos && probes-- > 0) {
                const size_t dist = i - (size_t)cand;
                // Max length this distance can encode.
                const size_t cap = dist <= (size_t)kMaxNear ? kNearMaxLen : kFarMaxLen;
                size_t maxLen = std::min(cap, n - i);
                if (maxLen > bestLen) {
                    size_t l = 0;
                    while (l < maxLen && data[(size_t)cand + l] == data[i + l]) ++l;
                    if (l > bestLen) { bestLen = l; bestDist = dist; }
                }
                cand = prev[cand];
            }
        }

        if (bestLen >= 3) {
            // Emit a back-reference. Set flags1 bit = 1.
            out[f1Idx] = (uint8_t)(out[f1Idx] | (1u << f1Bit));
            uint8_t b0, b1;
            if (bestDist <= (size_t)kMaxNear) {           // near
                const size_t lf = bestLen - 3;            // 0..4095
                b0 = (uint8_t)((((lf >> 8) & 0x0F) << 4) | ((bestDist - 1) & 0x0F));
                b1 = (uint8_t)(lf & 0xFF);
                out[f2Idx] = (uint8_t)(out[f2Idx] | (1u << f2Bit)); // near = 1
            } else {                                      // far
                const size_t df = bestDist - 17;          // 0..2047
                b0 = (uint8_t)((((df >> 8) & 0x07) << 5) | ((bestLen - 3) & 0x1F));
                b1 = (uint8_t)(df & 0xFF);
                // far = 0 (bit already clear)
            }
            out.push_back(b0);
            out.push_back(b1);

            // Insert hashes for every covered position so later matches see them.
            const size_t end = i + bestLen;
            for (; i < end; ++i) insert(i);

            f2 >>= 1; ++f2Bit;   // a reference consumes one flags2 bit
        } else {
            // Literal: flags1 bit stays 0.
            out.push_back(data[i]);
            insert(i);
            ++i;
        }
        f1 >>= 1; ++f1Bit;       // every token consumes one flags1 bit
    }

    uint32_t cl = (uint32_t)out.size();
    std::memcpy(out.data() + 12, &cl, 4);   // compressed size == file size
    return Result<std::vector<uint8_t>>::Ok(std::move(out));
}

} // namespace nfsmw
