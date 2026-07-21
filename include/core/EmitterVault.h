#pragma once
#include "Common.h"
#include "core/VaultFile.h"
#include "core/FxAttributes.h"
#include <filesystem>
#include <string>
#include <vector>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// EmitterVault — decode + edit the particle/FX *emitter* definitions inside
// GLOBAL/attributes.bin (the VLT-II attribute vault).
//
// Each emitter is an OpenNFSTools-style "CollectionLoad" block: a run of fields
// ending with the marker 0xEFFECADD. The 7 u32 before the marker are
//   { NameHash, ClassNameHash, ParentHash, CountOptional, Num1, CountOpt2, Count }
// Collections whose ClassNameHash == jh("emitterdata") are emitters. After the
// marker come `Count` type-hashes, then `CountOptional` field entries
//   { u32 fieldNameHash, u32 valueOffset, i16 flags1, i16 flags2 }.
// Each field's value lives at the absolute `valueOffset` in the file; its size
// depends on the type (vec4 = 4 floats, color = 4 bytes RGBA, float = 1 float,
// int/int4/enum/tex = 4 bytes, bool = 1 byte).
//
// Names/hashes use the Jenkins lookup2 hash (NOT the simple JOAAT used by the
// scenery/geometry name resolver). Emitter names come from the file's string
// table; field names from a built-in dictionary.
// ─────────────────────────────────────────────────────────────────────────────

enum class EmitterFieldType : uint8_t {
    Unknown = 0, Vec4, Color, Float, Int, Bool, Enum, Tex
};

const char* EmitterFieldTypeName(EmitterFieldType t);

/// One editable field of an emitter (value lives at `fileOffset`).
struct EmitterField {
    std::string      name;       ///< resolved field name, or "0xHASH"
    uint32_t         keyHash = 0;
    EmitterFieldType type = EmitterFieldType::Unknown;
    uint64_t         fileOffset = 0;  ///< absolute offset of the value bytes
    glm::vec4        value{ 0.0f };   ///< decoded (float/int/bool promoted to .x;
                                      ///< color as 0..255 in xyzw)
};

/// One emitter definition (e.g. "emcar_coplightblue").
struct EmitterDef {
    std::string               name;
    uint32_t                  nameHash = 0;
    FxFamily                  family = FxFamily::None;
    uint64_t                  blockOffset = 0;   ///< collection header offset
    std::vector<EmitterField> fields;
};

/// JOAAT-sibling: the Jenkins lookup2 hash EA uses for VLT class/field names.
uint32_t VltJenkinsHash(const std::string& s);

class EmitterVault {
public:
    /// Decode the emitters from an already-loaded attributes.bin VaultPack.
    static Result<EmitterVault> Parse(const VaultPack& attributes);

    const std::vector<EmitterDef>& Emitters() const { return emitters_; }
    std::vector<EmitterDef>&       Emitters()       { return emitters_; }
    bool Empty() const { return emitters_.empty(); }

    /// Stage an edit to one field (updates the working raw bytes + the value).
    void SetField(size_t emitter, size_t field, const glm::vec4& v);

    bool Dirty() const { return dirty_; }

    /// Write the (patched) bytes back to `attributesPath` in place, copying the
    /// original to <path>.bak first. No-op if nothing changed.
    Result<void> SaveInPlace(const std::filesystem::path& attributesPath) const;

private:
    std::vector<EmitterDef> emitters_;
    std::vector<uint8_t>    raw_;      ///< working copy of the whole file
    bool                    dirty_ = false;
};

} // namespace nfsmw
