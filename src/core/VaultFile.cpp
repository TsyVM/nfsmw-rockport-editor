#include "core/VaultFile.h"
#include "core/BINFile.h"
#include "core/Logger.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace nfsmw {

namespace {

constexpr uint32_t kTagStrE = 0x53747245; // file bytes 'ErtS'
constexpr uint32_t kTagDepN = 0x4465704E; // file bytes 'NpeD'
constexpr uint32_t kTagStrN = 0x5374724E; // file bytes 'NrtS'
constexpr uint32_t kTagDatN = 0x4461744E; // file bytes 'NtaD'

bool IsVaultTag(uint32_t t) {
    return t == kTagStrE || t == kTagDepN || t == kTagStrN || t == kTagDatN;
}

uint32_t ReadU32(const std::vector<uint8_t>& d, size_t off) {
    uint32_t v;
    std::memcpy(&v, d.data() + off, 4);
    return v;
}

/// Walk vault chunks starting at `off`; returns one VaultBlob (chunks +
/// strings + name from DepN) and sets `end` past the last chunk.
VaultBlob WalkVault(const std::vector<uint8_t>& d, size_t off, size_t limit,
                    size_t& end) {
    VaultBlob v;
    v.offset = off;
    size_t p = off;
    while (p + 8 <= limit) {
        const uint32_t tag = ReadU32(d, p);
        const uint32_t sz  = ReadU32(d, p + 4);
        if (!IsVaultTag(tag) || p + 8 + (uint64_t)sz > limit) break;

        v.chunks.push_back({ tag, p + 8, sz });

        if (tag == kTagStrE || tag == kTagStrN) {
            std::string cur;
            for (size_t i = p + 8; i < p + 8 + sz; ++i) {
                const char c = (char)d[i];
                if (c) { cur.push_back(c); }
                else if (!cur.empty()) { v.strings.push_back(cur); cur.clear(); }
            }
        } else if (tag == kTagDatN && !v.hasPos) {
            // Best-effort event position: first float triple inside the
            // city bounds (rejects the repeated flag-pattern constants).
            for (size_t i = p + 8; i + 12 <= p + 8 + sz; i += 4) {
                float f[3];
                std::memcpy(f, d.data() + i, 12);
                if (f[0] > -6000.0f && f[0] < 10000.0f &&
                    f[1] > -6000.0f && f[1] < 10000.0f &&
                    f[2] > -60.0f   && f[2] < 600.0f &&
                    (std::abs(f[0]) > 50.0f || std::abs(f[1]) > 50.0f) &&
                    f[0] != f[1] && f[1] != f[2]) {
                    v.approxPos = { f[0], f[1], f[2] };
                    v.hasPos = true;
                    break;
                }
            }
        } else if (tag == kTagDepN && v.name.empty()) {
            // Payload: u32 header fields, then "name.vlt\0name.bin\0".
            for (size_t i = p + 8; i + 4 < p + 8 + sz; ++i) {
                if (std::isalnum(d[i]) || d[i] == '_') {
                    std::string s;
                    for (size_t j = i; j < p + 8 + sz && d[j]; ++j)
                        s.push_back((char)d[j]);
                    auto dot = s.rfind(".vlt");
                    if (dot != std::string::npos) {
                        v.name = s.substr(0, dot);
                        break;
                    }
                    i += s.size();
                }
            }
        }
        p += 8 + sz;
    }
    end = p;
    v.size = (uint32_t)(p - off);
    return v;
}

} // namespace

std::vector<const VaultBlob*> VaultPack::FindByName(const std::string& needle) const {
    // Issue #27 fix: avoid two heap string allocations per vault per search.
    // Use std::search with a case-insensitive comparator projection instead.
    auto iCmp = [](unsigned char a, unsigned char b) {
        return std::tolower(a) == std::tolower(b);
    };
    std::vector<const VaultBlob*> out;
    for (const auto& v : vaults) {
        auto it = std::search(v.name.begin(), v.name.end(),
                              needle.begin(), needle.end(), iCmp);
        if (it != v.name.end()) out.push_back(&v);
    }
    return out;
}

Result<VaultPack> VaultPackParser::Load(const std::filesystem::path& path) {
    BINFile file;
    if (auto r = file.Load(path); !r) return Result<VaultPack>::Err(r.error);

    VaultPack pack;
    pack.sourceFile = path;
    pack.raw.assign(file.Data().begin(), file.Data().end());
    const auto& d = pack.raw;

    if (d.size() < 0x40 || std::memcmp(d.data(), "VPAK", 4) != 0)
        return Result<VaultPack>::Err(path.filename().string() + ": not a VPAK");

    pack.version = ReadU32(d, 4);

    // Locate vaults by their self-describing chunk runs: scan for a vault
    // tag at a 16-byte-aligned offset whose chunk walk consumes sensibly.
    // (The VPAK v1 header also gives exact offsets, which this finds too.)
    size_t p = 0x40;
    while (p + 8 <= d.size()) {
        if (IsVaultTag(ReadU32(d, p))) {
            size_t end = p;
            VaultBlob v = WalkVault(d, p, d.size(), end);
            if (!v.chunks.empty() && v.size >= 0x20) {
                if (v.name.empty())
                    v.name = "vault@" + std::to_string(p);
                pack.vaults.push_back(std::move(v));
                p = (end + 15) & ~size_t(15);
                continue;
            }
        }
        p += 16;
    }

    // A vault is stored as two chunk runs: the .vlt half (starts with a
    // string table — anonymous) and the .bin half (starts with DepN, which
    // names it). Attach each anonymous run to the adjacent named one,
    // preferring the run that follows it (vlt precedes bin on disk).
    auto isAnon = [](const VaultBlob& v) {
        return v.name.rfind("vault@", 0) == 0;
    };
    std::vector<VaultBlob> merged;
    for (size_t i = 0; i < pack.vaults.size(); ++i) {
        VaultBlob& v = pack.vaults[i];
        if (isAnon(v) && i + 1 < pack.vaults.size() &&
            !isAnon(pack.vaults[i + 1])) {
            // Prepend into the following named vault. insert(begin(), ...)
            // would shift every existing element of `nx` (O(|nx|) per
            // anonymous run, and these runs can be numerous → effectively
            // O(n^2) across a large vault pack). Instead append `nx`'s data
            // onto the end of `v` (the small anonymous run) and move the
            // result into `nx` — O(|v| + |nx|) with no front-shift.
            VaultBlob& nx = pack.vaults[i + 1];
            v.chunks.insert(v.chunks.end(), nx.chunks.begin(), nx.chunks.end());
            v.strings.insert(v.strings.end(), nx.strings.begin(), nx.strings.end());
            nx.chunks  = std::move(v.chunks);
            nx.strings = std::move(v.strings);
            nx.size  += (uint32_t)(nx.offset - v.offset);
            nx.offset = v.offset;
        } else if (isAnon(v) && !merged.empty()) {
            auto& prev = merged.back();
            prev.size = (uint32_t)((v.offset + v.size) - prev.offset);
            prev.chunks.insert(prev.chunks.end(), v.chunks.begin(), v.chunks.end());
            prev.strings.insert(prev.strings.end(), v.strings.begin(), v.strings.end());
        } else {
            merged.push_back(std::move(v));
        }
    }
    pack.vaults = std::move(merged);

    LOG_INFO("VaultPack '{}': version 0x{:X}, {} vaults",
             path.filename().string(), pack.version, pack.vaults.size());
    return Result<VaultPack>::Ok(std::move(pack));
}

} // namespace nfsmw
