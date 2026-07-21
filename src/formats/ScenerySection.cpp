#include "formats/ScenerySection.h"
#include "core/Logger.h"
#include "core/StringHash.h"
#include <cstring>
#include <cmath>
#include <algorithm>

namespace {
bool PlausiblePosition(const glm::vec3& p) {
    constexpr float kLimit = 50000.0f;
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
           std::abs(p.x) < kLimit && std::abs(p.y) < kLimit && std::abs(p.z) < kLimit;
}
} // namespace

namespace nfsmw {

namespace {
constexpr size_t kInfoSize     = 72;
constexpr size_t kInstanceSize = 64;
} // namespace

Result<ScenerySection> ScenerySectionParser::Parse(std::span<const uint8_t> payload,
                                                   uint64_t absOffset) {
    ScenerySection section;

    size_t off = 0;
    while (off + sizeof(ChunkHeader) <= payload.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, payload.data() + off, sizeof(hdr));
        if (off + sizeof(hdr) + hdr.size > payload.size()) break;
        auto p = payload.subspan(off + sizeof(hdr), hdr.size);
        const uint64_t chunkAbs = absOffset + off + sizeof(hdr);

        section.childOrder.push_back(hdr.id);

        switch (hdr.id) {
            case ChunkID::SceneryHeader: {
                section.headerRaw.assign(p.begin(), p.end());
                if (p.size() >= 16)
                    std::memcpy(&section.sectionNumber, p.data() + 12, 4);
                break;
            }
            case ChunkID::SceneryInfos: {
                if (p.size() % kInfoSize != 0) {
                    LOG_WARN("ScenerySection: info chunk size {} not a multiple of {}",
                             p.size(), kInfoSize);
                    ++section.parseWarnings;
                }
                size_t n = p.size() / kInfoSize;
                section.infos.reserve(n);
                for (size_t i = 0; i < n; ++i) {
                    const uint8_t* e = p.data() + i * kInfoSize;
                    SceneryInfo info;
                    const char* nm = reinterpret_cast<const char*>(e);
                    info.name.assign(nm, strnlen(nm, 24));
                    std::memcpy(info.modelHash, e + 24, 12);
                    info.raw.assign(e, e + kInfoSize);
                    HashResolver::Instance().Register(info.name);
                    section.infos.push_back(std::move(info));
                }
                break;
            }
            case ChunkID::SceneryInstances: {
                // The 0x11 padding aligns the records to a 16-byte boundary
                // (game loaders do (ptr+0x17) & ~0xF). Compute it from the
                // chunk's absolute position instead of scanning: a greedy
                // scan eats the first byte of the first record whenever its
                // bounds.min.x float happens to end in 0x11 — retail section
                // 463 does exactly that and silently lost an instance.
                size_t pad = (size_t)((16 - (chunkAbs & 15)) & 15);
                bool padOk = pad <= p.size();
                for (size_t i = 0; padOk && i < pad; ++i)
                    if (p[i] != kChunkPadByte) padOk = false;
                if (!padOk) {
                    // Defensive fallback for non-retail dumps whose chunks
                    // are not 16-aligned the standard way.
                    pad = 0;
                    while (pad < p.size() && p[pad] == kChunkPadByte) ++pad;
                    LOG_WARN("ScenerySection: non-standard instance padding "
                             "({} bytes by scan)", pad);
                }
                section.instancePad = (uint32_t)pad;
                auto d = p.subspan(pad);
                if (d.size() % kInstanceSize != 0) {
                    // Unknown record layout (other game revision / DLC track):
                    // keep the section read-only instead of producing garbage.
                    LOG_WARN("ScenerySection: instance chunk size {} not a multiple "
                             "of {} - skipping (read-only)", d.size(), kInstanceSize);
                    ++section.parseWarnings;
                    break;
                }
                size_t n = d.size() / kInstanceSize;
                section.instances.reserve(n);
                for (size_t i = 0; i < n; ++i) {
                    const uint8_t* e = d.data() + i * kInstanceSize;
                    SceneryInstance inst;

                    float bb[6];
                    std::memcpy(bb, e, 24);
                    inst.bounds.min = { bb[0], bb[1], bb[2] };
                    inst.bounds.max = { bb[3], bb[4], bb[5] };

                    std::memcpy(&inst.flagsA, e + 24, 4);
                    std::memcpy(&inst.flagsB, e + 28, 4);

                    float pos[3];
                    std::memcpy(pos, e + 32, 12);
                    inst.position = { pos[0], pos[1], pos[2] };

                    int16_t rot[9];
                    std::memcpy(rot, e + 44, 18);
                    // The engine stores ALL matrices in D3D row-vector layout,
                    // and the verified rule (MWEncyclopedia C1.5) is: read them
                    // in straight MEMORY order into a column-major/column-vector
                    // library — the memory copy IS the convention conversion.
                    // BinaryReader::ReadMat4 already does this for the 4x4
                    // object transforms; the int16 3x3 must match. The previous
                    // elementwise copy (glm(r,c) = file(r,c)) was a mathematical
                    // transpose — i.e. the INVERSE rotation — which made every
                    // rotated prop turn the wrong way in the viewport.
                    for (int k = 0; k < 9; ++k)   // k: avoid shadowing record idx i
                        inst.rotation[k / 3][k % 3] = rot[k] / kSceneryRotScale;

                    std::memcpy(&inst.infoIndex, e + 62, 2);
                    if (inst.infoIndex >= section.infos.size() && !section.infos.empty())
                        ++section.parseWarnings;

                    inst.fileOffset = chunkAbs + pad + i * kInstanceSize;
                    section.instances.push_back(inst);
                }

                // Sanity sweep: if a large share of records decode to nonsense
                // (bogus positions / info indices), this section uses a layout
                // we don't understand - drop all instances (read-only) rather
                // than litter the world. Otherwise drop just the bad ones.
                if (!section.instances.empty()) {
                    // Issue #29 fix: use std::stable_partition so the predicate
                    // runs once per instance instead of twice (once for counting,
                    // once for erase_if). The partition boundary gives us the bad
                    // count without a second pass.
                    auto isBad = [&](const SceneryInstance& inst) {
                        const bool badIdx = !section.infos.empty() &&
                                            inst.infoIndex >= section.infos.size();
                        return badIdx || !PlausiblePosition(inst.position);
                    };
                    auto badBegin = std::stable_partition(
                        section.instances.begin(), section.instances.end(),
                        [&](const SceneryInstance& inst) { return !isBad(inst); });
                    const size_t bad = static_cast<size_t>(
                        std::distance(badBegin, section.instances.end()));

                    if (bad * 5 > section.instances.size()) {       // >20% garbage
                        LOG_WARN("ScenerySection {}: {}/{} implausible instances - "
                                 "unknown layout, section kept read-only",
                                 section.sectionNumber, bad, section.instances.size());
                        section.instances.clear();
                        ++section.parseWarnings;
                    } else if (bad) {
                        section.instances.erase(badBegin, section.instances.end());
                        section.parseWarnings += (int)bad;
                    }
                }
                break;
            }
            default: {
                RawChunk rc;
                rc.id = hdr.id;
                rc.data.assign(p.begin(), p.end());
                section.preserved.push_back(std::move(rc));
                break;
            }
        }
        off += sizeof(hdr) + hdr.size;
    }

    LOG_DEBUG("ScenerySection {}: {} infos, {} instances, {} preserved chunks",
              section.sectionNumber, section.infos.size(), section.instances.size(),
              section.preserved.size());
    return Result<ScenerySection>::Ok(std::move(section));
}

// Issue #43 fix: renamed from PatchInstanceRecord to PatchInstanceTransform to
// make explicit that this function only writes bounds/position/rotation and does
// NOT write flagsA or flagsB. Full records are produced by WriteInstanceRecord.
void ScenerySectionParser::PatchInstanceTransform(uint8_t* rec, const SceneryInstance& inst) {
    float bb[6] = { inst.bounds.min.x, inst.bounds.min.y, inst.bounds.min.z,
                    inst.bounds.max.x, inst.bounds.max.y, inst.bounds.max.z };
    std::memcpy(rec, bb, 24);

    float pos[3] = { inst.position.x, inst.position.y, inst.position.z };
    std::memcpy(rec + 32, pos, 12);

    int16_t rot[9];
    // Mirror of the parse-side convention: write GLM's memory order straight
    // back into the record (see Parse — MWEncyclopedia C1.5 straight-read rule).
    for (int i = 0; i < 9; ++i) {
        float v = inst.rotation[i / 3][i % 3] * kSceneryRotScale;
        v = std::clamp(v, -32768.0f, 32767.0f);
        rot[i] = static_cast<int16_t>(std::lround(v));
    }
    std::memcpy(rec + 44, rot, 18);
}

} // namespace nfsmw
