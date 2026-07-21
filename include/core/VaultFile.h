#pragma once
#include "Common.h"
#include <filesystem>
#include <vector>
#include <string>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// EA attribute vaults (VLT-II), as shipped in MW 2005:
//
//   GLOBAL/attributes.bin — VPAK v1, one vault "db" (the master attribute
//     database: pursuit, smackable, surface classes ...).
//     Header (verified): u32 'VPAK', u32 version=1, u32 headerSize=0x40,
//     u32 count, then at +0x10: u32 zero, u32 vltSize, u32 binSize,
//     u32 vltOffset; +0x20: u32 binOffset. Name at +0x40.
//
//   GLOBAL/gameplay.bin — VPAK v0x110 packing hundreds of small per-event
//     vaults (races, speedtraps, zones). Rather than depending on the v272
//     directory layout, vaults are located by their self-describing chunks.
//
//   Vault chunks: u32 tag, u32 byteSize, payload. Observed tags
//   (stored little-endian, shown as file bytes):
//     'ErtS' — string table (NUL-separated source names)
//     'NpeD' — dependencies; carries the vault's own file names
//              ("db.vlt\0db.bin\0", "11_5_1_r_speedtrap.vlt\0...")
//     'NrtS' — secondary string block
//     'NtaD' — record data (class/collection payloads)
//
// This reader is the recon layer: byte-exact blobs + names + strings.
// Field-level (class schema) decoding builds on top of it.
// ─────────────────────────────────────────────────────────────────────────────

struct VaultChunk {
    uint32_t tag    = 0;     ///< 4cc as read (LE)
    uint64_t offset = 0;     ///< absolute payload offset in the source file
    uint32_t size   = 0;
};

struct VaultBlob {
    std::string              name;     ///< from DepN ("db", "11_5_1_speedtrap", ...)
    uint64_t                 offset = 0;
    uint32_t                 size   = 0;
    std::vector<VaultChunk>  chunks;
    std::vector<std::string> strings;  ///< from the string-table chunks

    /// Best-effort world position from the record data (first plausible
    /// float triple inside the city bounds) — lets the editor fly to the
    /// event this vault describes. Heuristic until the schema is decoded.
    glm::vec3 approxPos{ 0.0f };
    bool      hasPos = false;
};

struct VaultPack {
    std::filesystem::path  sourceFile;
    uint32_t               version = 0;
    std::vector<VaultBlob> vaults;
    std::vector<uint8_t>   raw;        ///< whole file, byte-exact

    /// All vaults whose name contains `needle` (case-insensitive).
    std::vector<const VaultBlob*> FindByName(const std::string& needle) const;
};

class VaultPackParser {
public:
    static Result<VaultPack> Load(const std::filesystem::path& path);
};

} // namespace nfsmw
