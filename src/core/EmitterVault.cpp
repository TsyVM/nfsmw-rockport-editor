#include "core/EmitterVault.h"
#include "core/StringHash.h"
#include "core/Logger.h"
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace nfsmw {

namespace fs = std::filesystem;

const char* EmitterFieldTypeName(EmitterFieldType t) {
    switch (t) {
        case EmitterFieldType::Vec4:  return "vec4";
        case EmitterFieldType::Color: return "color";
        case EmitterFieldType::Float: return "float";
        case EmitterFieldType::Int:   return "int";
        case EmitterFieldType::Bool:  return "bool";
        case EmitterFieldType::Enum:  return "enum";
        case EmitterFieldType::Tex:   return "tex";
        default:                      return "?";
    }
}

namespace {

uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
float    rdf (const uint8_t* p) { float v;    std::memcpy(&v, p, 4); return v; }

// Field name -> semantic type (the emitterdata class schema; 42 fields).
struct FieldDef { const char* name; EmitterFieldType type; };
const FieldDef kFieldDefs[] = {
    {"AccelDelta",EmitterFieldType::Vec4},{"AccelStart",EmitterFieldType::Vec4},
    {"AlphaToKillAt",EmitterFieldType::Int},{"AxisConstraint",EmitterFieldType::Enum},
    {"Color1",EmitterFieldType::Color},{"Color2",EmitterFieldType::Color},
    {"Color3",EmitterFieldType::Color},{"Color4",EmitterFieldType::Color},
    {"Drag",EmitterFieldType::Float},{"EliminateUnnecessaryRandomness",EmitterFieldType::Bool},
    {"FarClip",EmitterFieldType::Float},{"Gravity",EmitterFieldType::Float},
    {"InitialAngleRange",EmitterFieldType::Float},{"IsOneShot",EmitterFieldType::Bool},
    {"KeyPositions",EmitterFieldType::Vec4},{"Life",EmitterFieldType::Float},
    {"LifeVariance",EmitterFieldType::Float},{"MotionInherit",EmitterFieldType::Float},
    {"MotionInheritVariance",EmitterFieldType::Float},{"MotionLive",EmitterFieldType::Int},
    {"NoKillAtAlpha",EmitterFieldType::Bool},{"NumParticles",EmitterFieldType::Float},
    {"NumParticlesVariance",EmitterFieldType::Float},{"OffCycle",EmitterFieldType::Float},
    {"OffCycleVariance",EmitterFieldType::Float},{"OnCycle",EmitterFieldType::Float},
    {"OnCycleVariance",EmitterFieldType::Float},{"RandomRotationDirection",EmitterFieldType::Int},
    {"RelativeAngle",EmitterFieldType::Vec4},{"RotationVariance",EmitterFieldType::Float},
    {"Size",EmitterFieldType::Vec4},{"Speed",EmitterFieldType::Float},
    {"SpeedVariance",EmitterFieldType::Float},{"SpreadAngle",EmitterFieldType::Float},
    {"SpreadAsDisc",EmitterFieldType::Int},{"StartDelay",EmitterFieldType::Float},
    {"StartDelayRandomVariance",EmitterFieldType::Bool},{"Texture",EmitterFieldType::Tex},
    {"VelocityDelta",EmitterFieldType::Vec4},{"VelocityStart",EmitterFieldType::Vec4},
    {"VolumeCenter",EmitterFieldType::Vec4},{"VolumeExtent",EmitterFieldType::Vec4},
};

size_t TypeSize(EmitterFieldType t) {
    switch (t) {
        case EmitterFieldType::Vec4:  return 16;
        case EmitterFieldType::Color: return 4;   // 4 x u8 RGBA
        case EmitterFieldType::Bool:  return 1;
        default:                      return 4;   // float / int / enum / tex
    }
}

constexpr uint32_t kMarker = 0xEFFECADDu;

} // namespace

uint32_t VltJenkinsHash(const std::string& s) {
    return Lookup2Hash(s);
}

// ─── Parse ────────────────────────────────────────────────────────────────────
Result<EmitterVault> EmitterVault::Parse(const VaultPack& pack) {
    EmitterVault ev;
    ev.raw_ = pack.raw;
    const auto& b = ev.raw_;
    const size_t n = b.size();
    if (n < 64) return Result<EmitterVault>::Err("attributes.bin too small");

    // Build hash->name from (a) the embedded field dictionary and (b) every
    // printable NUL-terminated string in the file (the emitter names live in
    // the leading string table).
    std::unordered_map<uint32_t, std::string> hashName;
    std::unordered_map<uint32_t, EmitterFieldType> fieldType;
    for (const auto& fd : kFieldDefs) {
        const uint32_t h = VltJenkinsHash(fd.name);
        hashName[h] = fd.name;
        fieldType[h] = fd.type;
    }
    for (size_t i = 0; i < n; ) {
        if (b[i] >= 32 && b[i] < 127) {
            size_t j = i;
            while (j < n && b[j] >= 32 && b[j] < 127) ++j;
            if (j - i >= 3 && j < n && b[j] == 0) {
                std::string s(reinterpret_cast<const char*>(&b[i]), j - i);
                hashName.emplace(VltJenkinsHash(s), s);  // don't clobber field names
            }
            i = j + 1;
        } else ++i;
    }

    (void)fieldType;  // types now come from the class schema's type-hashes

    // attributes.bin section bases (VPAK header): binOffset (raw value/data
    // section) at +0x1C, vltOffset (collection/VLT section) at +0x20.
    const uint32_t binOffset = rd32(&b[0x1C]);
    const uint32_t vltOffset = rd32(&b[0x20]);

    // Map a typeHash -> our field type + value size.
    auto typeOf = [](uint32_t t) -> EmitterFieldType {
        switch (t) {
            case 0x34FDE6BBu: return EmitterFieldType::Vec4;
            case 0x3C16EC5Eu: return EmitterFieldType::Float;
            case 0x939992BBu: return EmitterFieldType::Color;
            case 0x064BEC37u: return EmitterFieldType::Bool;
            case 0x6F27B5BCu: return EmitterFieldType::Int;
            case 0x5763DA41u: return EmitterFieldType::Int;  // int4
            case 0xA0CB89D4u: return EmitterFieldType::Enum;
            case 0x3DFD8048u: return EmitterFieldType::Tex;
            default:          return EmitterFieldType::Unknown;
        }
    };

    // Relocation table (tag 'NrtP' = 0x5074724E): 12-byte entries
    // { u32 src, u16 blockType, u16 id, u32 dst }. While the "load VLT" stream
    // is active (blockType 2, id 0), blockType 1/3 entries map a VLT-section
    // src offset to its raw-section dst offset.
    std::unordered_map<uint32_t, uint32_t> reloc;
    {
        size_t nrtp = n;
        for (size_t o = 0; o + 8 <= n; o += 4)
            if (rd32(&b[o]) == 0x5074724Eu) { nrtp = o; break; }
        if (nrtp + 8 <= n) {
            size_t p = nrtp + 8; bool lv = false;
            while (p + 12 <= n) {
                const uint32_t src = rd32(&b[p]);
                const uint16_t bt = (uint16_t)(rd32(&b[p + 4]) & 0xFFFF);
                const uint16_t id = (uint16_t)(rd32(&b[p + 4]) >> 16);
                const uint32_t dst = rd32(&b[p + 8]);
                p += 12;
                if (bt == 2)        lv = (id == 0);
                else if (bt == 0)   break;
                else if ((bt == 1 || bt == 3) && lv) reloc[src] = dst;
            }
        }
    }
    auto rawBaseFor = [&](size_t markerOff, bool& ok) -> uint32_t {
        auto it = reloc.find((uint32_t)(markerOff - vltOffset));
        ok = (it != reloc.end());
        return ok ? it->second : 0;
    };

    const uint32_t EMIT = VltJenkinsHash("emitterdata");

    // Class schema: the emitterdata definition marker has EMIT at marker-12;
    // its field table (totalFields * {u32 hash, u32 type, u16 off}) lives at
    // binOffset + reloc[classMarker - vltOffset].
    struct SchemaField { uint32_t hash, type; uint16_t off; };
    std::vector<SchemaField> schema;
    for (size_t o = 0; o + 4 <= n; o += 4) {
        if (rd32(&b[o]) != kMarker || o < 12) continue;
        if (rd32(&b[o - 12]) != EMIT) continue;
        const uint32_t totalFields = rd32(&b[o - 4]);
        bool ok = false; const uint32_t cr = rawBaseFor(o, ok);
        if (!ok) continue;
        size_t cf = size_t(binOffset) + cr;
        for (uint32_t i = 0; i < totalFields && cf + 16 <= n; ++i, cf += 16)
            schema.push_back({ rd32(&b[cf]), rd32(&b[cf + 4]),
                               (uint16_t)(rd32(&b[cf + 8]) & 0xFFFF) });
        break;
    }

    // Each emitter instance: a CollectionLoad marker with EMIT at marker-24,
    // name hash at marker-28, value base = binOffset + reloc[marker - vltOffset].
    for (size_t o = 0; o + 4 <= n; o += 4) {
        if (rd32(&b[o]) != kMarker || o < 28) continue;
        if (rd32(&b[o - 24]) != EMIT) continue;
        bool ok = false; const uint32_t ir = rawBaseFor(o, ok);
        if (!ok) continue;

        EmitterDef def;
        def.nameHash    = rd32(&b[o - 28]);
        def.blockOffset = o;
        if (auto it = hashName.find(def.nameHash); it != hashName.end()) def.name = it->second;
        else { char t[12]; std::snprintf(t, sizeof(t), "0x%08X", def.nameHash); def.name = t; }
        def.family = FxFamilyOfName(def.name);

        const size_t base = size_t(binOffset) + ir;
        for (const auto& sf : schema) {
            EmitterField fld;
            fld.keyHash    = sf.hash;
            fld.type       = typeOf(sf.type);
            fld.fileOffset = base + sf.off;
            if (auto it = hashName.find(sf.hash); it != hashName.end()) fld.name = it->second;
            else { char t[12]; std::snprintf(t, sizeof(t), "0x%08X", sf.hash); fld.name = t; }
            const size_t vp = fld.fileOffset;
            if (vp + TypeSize(fld.type) <= n) {
                switch (fld.type) {
                    case EmitterFieldType::Vec4:
                        fld.value = { rdf(&b[vp]), rdf(&b[vp+4]), rdf(&b[vp+8]), rdf(&b[vp+12]) }; break;
                    case EmitterFieldType::Color:
                        fld.value = { (float)b[vp], (float)b[vp+1], (float)b[vp+2], (float)b[vp+3] }; break;
                    case EmitterFieldType::Float: fld.value = { rdf(&b[vp]), 0, 0, 0 }; break;
                    case EmitterFieldType::Bool:  fld.value = { (float)b[vp], 0, 0, 0 }; break;
                    default: fld.value = { (float)(int32_t)rd32(&b[vp]), 0, 0, 0 }; break;
                }
            }
            def.fields.push_back(std::move(fld));
        }
        ev.emitters_.push_back(std::move(def));
    }
    LOG_INFO("EmitterVault: schema {} fields, {} emitters (VLT@0x{:X} BIN@0x{:X})",
             schema.size(), ev.emitters_.size(), vltOffset, binOffset);

    LOG_INFO("EmitterVault: {} emitters decoded from {}",
             ev.emitters_.size(), pack.sourceFile.filename().string());
    return Result<EmitterVault>::Ok(std::move(ev));
}

// ─── Edit + Save ────────────────────────────────────────────────────────────
void EmitterVault::SetField(size_t ei, size_t fi, const glm::vec4& v) {
    if (ei >= emitters_.size()) return;
    auto& def = emitters_[ei];
    if (fi >= def.fields.size()) return;
    auto& fld = def.fields[fi];
    const size_t vp = fld.fileOffset;
    if (vp + TypeSize(fld.type) > raw_.size()) return;

    fld.value = v;
    auto putf = [&](size_t off, float f) { std::memcpy(&raw_[off], &f, 4); };
    switch (fld.type) {
        case EmitterFieldType::Vec4:
            putf(vp, v.x); putf(vp+4, v.y); putf(vp+8, v.z); putf(vp+12, v.w); break;
        case EmitterFieldType::Color:
            raw_[vp]=(uint8_t)v.x; raw_[vp+1]=(uint8_t)v.y;
            raw_[vp+2]=(uint8_t)v.z; raw_[vp+3]=(uint8_t)v.w; break;
        case EmitterFieldType::Float: putf(vp, v.x); break;
        case EmitterFieldType::Bool:  raw_[vp]=(uint8_t)(v.x != 0.0f); break;
        default: { int32_t iv=(int32_t)v.x; std::memcpy(&raw_[vp], &iv, 4); } break;
    }
    dirty_ = true;
}

Result<void> EmitterVault::SaveInPlace(const fs::path& path) const {
    if (!dirty_) return Result<void>::Ok();
    std::error_code ec;
    if (fs::exists(path, ec)) {
        const fs::path bak = path.string() + ".bak";
        if (!fs::exists(bak, ec)) fs::copy_file(path, bak, ec);  // keep first original
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return Result<void>::Err("cannot open for write: " + path.string());
    out.write(reinterpret_cast<const char*>(raw_.data()), (std::streamsize)raw_.size());
    if (!out) return Result<void>::Err("write failed: " + path.string());
    return Result<void>::Ok();
}

} // namespace nfsmw
