#pragma once
#include "Common.h"
#include "core/VaultFile.h"
#include <filesystem>
#include <vector>
#include <cstdint>

namespace nfsmw {

/// Byte size of one element of the given vault type hash (0 = variable/unknown).
uint32_t AttribTypeSize(uint32_t typeHash) noexcept;

/// Human-readable name for a vault type hash, or nullptr if unknown.
const char* AttribTypeName(uint32_t typeHash) noexcept;

/// One decoded NtaD record from attributes.bin.
/// Records with size >= 40 bytes carry the full field-metadata header;
/// 12-byte compact records carry only a key hash and an inline u32 value.
struct AttribRecord {
    uint32_t fieldHash  = 0;   ///< lookup2 of field/attribute name (e.g. "AxlePair")
    uint32_t typeHash   = 0;   ///< lookup2 of element type (e.g. Float = 0x3C16EC5E)
    uint32_t keyHash    = 0;   ///< lookup2 of collection key (car name, event id, ...)
    uint32_t classHash  = 0;   ///< lookup2 of class/collection (e.g. "chassis")
    uint32_t parentHash = 0;   ///< lookup2 of inherited key (e.g. "default")
    uint32_t count      = 0;   ///< element count (0 = no inline value)
    uint64_t valueOffset= 0;   ///< absolute byte offset of inline value in raw file
    uint32_t valueSize  = 0;   ///< count * elementSize (0 if type unknown or no value)
};

/// Decoded + editable view of attributes.bin's NtaD block.
/// Parse() extracts all standard records; SetFloat() stages a float edit;
/// SaveInPlace() writes the patched bytes back (original is backed up as .bak).
class AttribVault {
public:
    static Result<AttribVault> Parse(const VaultPack& pack);

    const std::vector<AttribRecord>& Records()  const { return records_; }
    const std::vector<uint8_t>&      Raw()      const { return raw_; }
    bool Empty()   const { return records_.empty(); }
    bool Dirty()   const { return dirty_; }

    /// Patch a float element at the given record + element index.
    void SetFloat(size_t recordIdx, size_t elemIdx, float value);

    /// Patch a 4-byte integer/bool/enum element at the given record + element index.
    void SetU32(size_t recordIdx, size_t elemIdx, uint32_t value);

    /// Write patched bytes to attributesPath (copies original to .bak first).
    Result<void> SaveInPlace(const std::filesystem::path& attributesPath) const;

private:
    std::vector<AttribRecord> records_;
    std::vector<uint8_t>      raw_;
    bool                      dirty_ = false;
};

} // namespace nfsmw
