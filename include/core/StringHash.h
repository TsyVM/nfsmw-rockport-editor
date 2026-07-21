#pragma once
#include <string_view>
#include <string>
#include <cstdint>
#include <unordered_map>

namespace nfsmw {

/// Jenkins One-at-a-Time hash — the identifier algorithm used throughout EAGL.
inline uint32_t JoaatHash(std::string_view key) noexcept {
    uint32_t hash = 0;
    for (unsigned char c : key) {
        hash += c;
        hash += (hash << 10);
        hash ^= (hash >> 6);
    }
    hash += (hash << 3);
    hash ^= (hash >> 11);
    hash += (hash << 15);
    return hash;
}

/// Case-insensitive variant (game uses lower-case keys internally).
inline uint32_t JoaatHashCI(std::string_view key) noexcept {
    uint32_t hash = 0;
    for (unsigned char c : key) {
        if (c >= 'A' && c <= 'Z') c += 32; // tolower
        hash += c;
        hash += (hash << 10);
        hash ^= (hash >> 6);
    }
    hash += (hash << 3);
    hash ^= (hash >> 11);
    hash += (hash << 15);
    return hash;
}

/// Bin (sum) hash, used by some attribute systems.
inline uint32_t BinHash(std::string_view key) noexcept {
    uint32_t hash = 0xFFFFFFFFu;
    for (unsigned char c : key)
        hash = c + 33 * hash;
    return hash;
}

/// Jenkins lookup2 with seed 0xABCDEF00 — EA's VLT class/field-name hash.
/// Proof: lookup2("default") == 0xEEC2271A (confirmed in retail speed.exe @0x006A5BAF).
uint32_t Lookup2Hash(std::string_view key) noexcept;

/// Global reverse-lookup table: hash → original string, populated as names
/// are encountered while parsing (object names, texture names, ...).
class HashResolver {
public:
    static HashResolver& Instance();

    void Register(std::string_view name);
    void RegisterHash(uint32_t hash, std::string_view name);

    /// Returns the known name, or a hex placeholder like "0x0743CFB1".
    /// Issue #34: returns a reference (no per-call std::string copy) for
    /// registered names; unregistered hashes format into a thread-local
    /// buffer reused across calls on the same thread.
    const std::string& Resolve(uint32_t hash) const;

    /// Returns nullptr if unknown.
    const std::string* TryResolve(uint32_t hash) const;

    size_t Count() const { return table_.size(); }

private:
    std::unordered_map<uint32_t, std::string> table_;
};

/// Human-readable name for a hash — NEVER a hex placeholder. Returns the
/// resolved name if known, otherwise `fallback` (or "(unnamed)" when the
/// fallback is empty). Use this everywhere the UI would otherwise print a raw
/// 0x… hash: the editor shows only human-readable logic to the user.
inline std::string HumanName(uint32_t hash, std::string_view fallback = {}) {
    if (const std::string* n = HashResolver::Instance().TryResolve(hash); n && !n->empty())
        return *n;
    return fallback.empty() ? std::string("(unnamed)") : std::string(fallback);
}

} // namespace nfsmw
