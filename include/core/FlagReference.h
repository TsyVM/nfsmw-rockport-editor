#pragma once
#include <cstdint>
#include <vector>
#include <string>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// FlagReference — evidence-based decoder for the raw object flag fields.
//
// SolidObject.flags (geometry) and SceneryInstance.flagsA/flagsB are stored raw.
// Their meanings were derived by correlating every object on the retail Rockport
// track against its model-name category (MapCLI `flagscan` on TRACKS/L2RA.BUN),
// NOT from an authoritative schema — so each decoded bit carries an explicit
// confidence. Strong = near-universal / exclusive in the data; Candidate =
// correlated with a category but not exclusive; Reserved = constant on all
// retail data. In-game probing is still needed to promote Candidates to facts.
//
// Findings the decode below is built on (full-map flagscan, all 720 retail
// L2RA sections, 2026-07):
//   scenery flagsB : high word is ALWAYS 0xFFFF (reserved); low word a small id
//   scenery flagsA : bit 0x00008000 set on ~every placed object (active;
//                    terrain patches are the main exception);
//                    0x100 rides on ~99% of road instances, 0x200 on
//                    terrain/panorama; low bits 0x02/0x10/0x20/0x40/0x80 are
//                    surface/detail sub-flags (0x10 = 91% of ANM_ animated);
//                    class bits — road 0x00040000 (exclusive), prop 0x00080000,
//                    structure 0x00100000, vegetation 0x00200000,
//                    building 0x00400000, object 0x00800000,
//                    panorama 0x01000000, street furniture 0x02000000,
//                    wall 0x08000000, movable prop 0x40000000
//   geometry flags : road == 0x00000100 (always); 0x200/0x400 render variants
// ─────────────────────────────────────────────────────────────────────────────

enum class FlagField : uint8_t {
    GeometryFlags,   ///< SolidObject.flags
    SceneryFlagsA,   ///< SceneryInstance.flagsA
    SceneryFlagsB,   ///< SceneryInstance.flagsB
};

enum class FlagConfidence : uint8_t {
    Strong,     ///< near-universal or exclusive in the retail correlation
    Candidate,  ///< correlated with a category, not exclusive — needs probing
    Reserved,   ///< constant across all retail data
};

struct DecodedFlag {
    uint32_t       mask  = 0;     ///< the bit(s) this annotation covers
    std::string    label;         ///< human-readable meaning
    FlagConfidence confidence = FlagConfidence::Candidate;
};

const char* FlagConfidenceTag(FlagConfidence c);

/// Decode the SET, known bits of `value` for the given field into annotations.
/// Bits that are set but not recognised are reported once as a trailing
/// "unmapped bits 0x…" entry (confidence Candidate) so nothing is hidden.
std::vector<DecodedFlag> DecodeFlags(FlagField field, uint32_t value);

/// Every named flag defined for a field (whether set or not) - lets the UI
/// present each as a labelled, toggleable checkbox instead of raw hex.
std::vector<DecodedFlag> AllKnownFlags(FlagField field);

} // namespace nfsmw
