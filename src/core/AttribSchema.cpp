#include "core/AttribSchema.h"
#include "core/Logger.h"
#include <cstring>
#include <fstream>
#include <filesystem>

namespace nfsmw {

namespace fs = std::filesystem;

// ─── Type table (18 types, verified from retail speed.exe + encyclopedia) ─────

namespace {

struct TypeEntry { uint32_t hash; uint32_t size; const char* name; };

constexpr TypeEntry kTypes[] = {
    { 0x064BEC37u, 1, "Bool"             },
    { 0x019C17B0u, 1, "Char"             },
    { 0x6F27B5BCu, 1, "Int8"             },
    { 0x671ECBE2u, 1, "UInt8"            },
    { 0x391C6E95u, 2, "Int16"            },
    { 0xE51A99C1u, 2, "UInt16"           },
    { 0x3C16EC5Eu, 4, "Float"            },
    { 0x939992BBu, 4, "UInt32"           },
    { 0x5763DA41u, 4, "Int32"            },
    { 0xA502A824u, 4, "StringKey"        },
    { 0x2B936EB7u, 4, "RefSpec"          },
    { 0x39342EC3u, 4, "AttribKey"        },
    { 0xA0CB89D4u, 4, "Enum"             },  // emitter-specific enum
    { 0x3DFD8048u, 4, "Tex"              },  // emitter texture ref
    { 0x34FDE6BBu, 16,"Vec4"             },  // emitter vec4
    { 0x935FF2F8u, 8, "Int64"            },
    { 0xADEC51AAu, 8, "UInt64"           },
    { 0x9ABBEF67u, 8, "Double"           },
    { 0xA3F0C234u, 0, "Text"             },  // variable length
};

} // namespace

uint32_t AttribTypeSize(uint32_t h) noexcept {
    for (const auto& t : kTypes) if (t.hash == h) return t.size;
    return 4; // safe default
}

const char* AttribTypeName(uint32_t h) noexcept {
    for (const auto& t : kTypes) if (t.hash == h) return t.name;
    return nullptr;
}

// ─── Parse ───────────────────────────────────────────────────────────────────

Result<AttribVault> AttribVault::Parse(const VaultPack& pack) {
    AttribVault av;
    av.raw_ = pack.raw;
    const auto& b = av.raw_;
    const size_t n = b.size();

    // Find the NtaD chunk in attributes.bin ('NtaD' LE = 0x4461744E)
    constexpr uint32_t kTagDatN = 0x4461744E;
    uint64_t chunkOff = 0;
    uint32_t chunkSz  = 0;
    for (const auto& vault : pack.vaults) {
        for (const auto& chunk : vault.chunks) {
            if (chunk.tag == kTagDatN) {
                chunkOff = chunk.offset;
                chunkSz  = chunk.size;
                goto found;
            }
        }
    }
    found:
    if (!chunkSz) return Result<AttribVault>::Err("no NtaD chunk");

    const size_t end = std::min((size_t)(chunkOff + chunkSz), n);

    // Build a fast type-size lookup
    std::unordered_map<uint32_t, uint32_t> typeSize;
    for (const auto& t : kTypes) if (t.size) typeSize[t.hash] = t.size;

    auto rd32 = [&](size_t off) -> uint32_t {
        uint32_t v; std::memcpy(&v, b.data() + off, 4); return v;
    };

    // Collect marker positions (scan by 4 — markers are 4-byte aligned in NtaD)
    constexpr uint32_t kMarker = 0xEFFECADDu;
    std::vector<size_t> marks;
    marks.reserve(5000);
    for (size_t i = chunkOff; i + 4 <= end; i += 4) {
        if (rd32(i) == kMarker) marks.push_back(i);
    }
    marks.push_back(end); // sentinel

    for (size_t mi = 0; mi + 1 < marks.size(); ++mi) {
        const size_t  pos  = marks[mi];
        const size_t  next = marks[mi + 1];
        const uint32_t rsz = (uint32_t)(next - pos);

        AttribRecord rec;
        rec.valueOffset = 0;
        rec.valueSize   = 0;

        if (rsz >= 40 && pos + 40 <= end) {
            // Standard 40-byte header: [marker][field][type][key][class][parent]
            //                          [0][0][0][count]
            const uint32_t pad0 = rd32(pos + 24);
            const uint32_t pad1 = rd32(pos + 28);
            const uint32_t pad2 = rd32(pos + 32);
            // The three "reserved" dwords must be zero; this filters emitter
            // CollectionLoad records whose post-marker layout differs.
            if (pad0 || pad1 || pad2) continue;

            rec.fieldHash  = rd32(pos + 4);
            rec.typeHash   = rd32(pos + 8);
            rec.keyHash    = rd32(pos + 12);
            rec.classHash  = rd32(pos + 16);
            rec.parentHash = rd32(pos + 20);
            rec.count      = rd32(pos + 36);

            if (rec.classHash == 0) continue; // skip structural/header records

            if (rec.count > 0 && rec.count <= 64) {
                auto it = typeSize.find(rec.typeHash);
                if (it != typeSize.end()) {
                    rec.valueOffset = pos + 40;
                    rec.valueSize   = rec.count * it->second;
                    if (rec.valueOffset + rec.valueSize > end)
                        rec.valueSize = 0;
                }
            }
            av.records_.push_back(rec);

        } else if (rsz == 12 && pos + 12 <= end) {
            // Compact: [marker][keyHash][valueU32]
            rec.keyHash     = rd32(pos + 4);
            if (!rec.keyHash) continue;
            rec.valueOffset = pos + 8;
            rec.valueSize   = 4;
            rec.count       = 1;
            av.records_.push_back(rec);
        }
    }

    LOG_INFO("AttribVault: {} records from {} markers in NtaD ({}B)",
             av.records_.size(), marks.size() - 1, chunkSz);
    return Result<AttribVault>::Ok(std::move(av));
}

// ─── Edit + Save ─────────────────────────────────────────────────────────────

void AttribVault::SetFloat(size_t ri, size_t ei, float value) {
    if (ri >= records_.size()) return;
    const auto& rec = records_[ri];
    const size_t off = (size_t)rec.valueOffset + ei * 4;
    // Use valueSize/4 as the max element count so Vec4 components (4×float
    // packed in a 16-byte record with count==1) can all be addressed.
    const uint32_t maxElems = rec.valueSize / 4u;
    if (!maxElems || ei >= maxElems || off + 4 > raw_.size()) return;
    std::memcpy(raw_.data() + off, &value, 4);
    dirty_ = true;
}

void AttribVault::SetU32(size_t ri, size_t ei, uint32_t value) {
    if (ri >= records_.size()) return;
    const auto& rec = records_[ri];
    const uint32_t elemSize = AttribTypeSize(rec.typeHash);
    if (!elemSize || elemSize > 4) return;
    const size_t off = (size_t)rec.valueOffset + ei * elemSize;
    if (ei >= rec.count || off + elemSize > raw_.size()) return;
    std::memcpy(raw_.data() + off, &value, elemSize);
    dirty_ = true;
}

Result<void> AttribVault::SaveInPlace(const fs::path& path) const {
    if (!dirty_) return Result<void>::Ok();
    std::error_code ec;
    if (fs::exists(path, ec)) {
        const fs::path bak = path.string() + ".bak";
        if (!fs::exists(bak, ec)) fs::copy_file(path, bak, ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return Result<void>::Err("cannot open for write: " + path.string());
    out.write(reinterpret_cast<const char*>(raw_.data()), (std::streamsize)raw_.size());
    if (!out) return Result<void>::Err("write failed: " + path.string());
    return Result<void>::Ok();
}

} // namespace nfsmw
