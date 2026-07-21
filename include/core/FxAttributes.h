#pragma once
#include <string>
#include <string_view>
#include <cstdint>

namespace nfsmw {

// ─────────────────────────────────────────────────────────────────────────────
// FxAttributes — the attribute reference for the game's particle / VFX classes.
//
// GLOBAL/attributes.bin (the master "db" VPAK vault) holds, in its 'ErtS'
// string table, the named VFX classes the runtime looks up to drive emitters:
// environmental ambience (birds, smoke stacks, fountains, leaves, steam, dust
// motes, ripples), car effects (nitrous, tyre smoke, exhaust, cop lights),
// per-terrain driving effects (fxtd_dr_<surface>), explosions, fire, water, and
// so on. KnownNames.cpp registers the raw names so hashes resolve to text; this
// module adds the *meaning*: each class's family + a human-readable description,
// and the link from an in-world EMITTER object (e.g. "AFX_HAZEFOG_EMITTER_01",
// "AFX_LEAF_EMITTER_03") to the fx class it spawns.
//
// Verified name set: GLOBAL/attributes.bin 'ErtS' (see RIVALS_AND_VAULTS_Audit
// .txt). Emitter naming: scene BINs (CAR_LOT.BIN etc., per FILE_AUDIT.txt).
// ─────────────────────────────────────────────────────────────────────────────

enum class FxFamily : uint8_t {
    None = 0,
    Environmental,  ///< fxenv_*  — ambient world VFX (birds, smoke, fountains…)
    Car,            ///< fxcar_*  — car effects (nitrous, tyre smoke, cop lights)
    TerrainDriving, ///< fxtd_*   — per-surface driving effects (dust, skids)
    Game,           ///< fxgame_* — gameplay icons / flares
    NIS,            ///< fxnis_*  — cutscene (NIS) effects
    Misc,           ///< fxmis_*  — small impact bits (coins, glass, paper…)
    Smoke,          ///< fxsmk_*  — smoke trails
    Spark,          ///< fxsprk_* — sparks
    Explosion,      ///< fxex_*   — explosions
    Fire,           ///< fxfire_* — fire
    Water,          ///< fxwtr_*  — water (fountains, barrels)
    Dust,           ///< fxdust_* — dust billows
    Surface,        ///< material/surface class (carsurface, terraindriving…)
};

const char* FxFamilyLabel(FxFamily f);

/// Family inferred from a class/effect name's prefix (fxenv_/fxcar_/…).
FxFamily FxFamilyOfName(std::string_view name);

/// Human-readable description of a specific fx class name, e.g.
/// "fxenv_bird" -> "Environmental: birds taking off / flying". Falls back to a
/// family-level description when the exact class isn't catalogued, and to ""
/// when the name isn't an fx/surface class at all.
std::string DescribeFx(std::string_view name);

/// True if `name` looks like an in-world particle EMITTER object
/// (e.g. "AFX_HAZEFOG_EMITTER_01", "*_EMITTER_*", "*_EMTR_*").
bool IsEmitterName(std::string_view name);

/// Best-effort: given an emitter object name, return a short description of the
/// effect it spawns (e.g. "AFX_LEAF_EMITTER_03" -> "spawns leaves (fxenv_leaves)").
/// Returns "" if `name` is not an emitter.
std::string DescribeEmitter(std::string_view name);

} // namespace nfsmw
