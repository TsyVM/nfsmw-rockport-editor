#include "core/FxAttributes.h"
#include <array>
#include <algorithm>
#include <cctype>

namespace nfsmw {

namespace {

std::string ToLower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = (char)std::tolower((unsigned char)c);
    return out;
}

bool StartsWith(const std::string& s, std::string_view pfx) {
    return s.size() >= pfx.size() && s.compare(0, pfx.size(), pfx) == 0;
}

bool Contains(const std::string& s, std::string_view sub) {
    return s.find(sub) != std::string::npos;
}

struct FxDesc { std::string_view name; std::string_view desc; };

// Descriptions for the notable, individually-meaningful fx classes from
// attributes.bin's 'ErtS' table (the ambient/world ones a map editor cares
// about most). Names not listed here fall back to a family-level description.
constexpr std::array<FxDesc, 28> kFxDescriptions = {{
    // Environmental ambience
    { "fxenv_bird",            "Environmental: a single bird taking off / flying" },
    { "fxenv_birdblack01",     "Environmental: black bird flock" },
    { "fxenv_blackbird02",     "Environmental: black bird flock (variant)" },
    { "fxenv_smokestack",      "Environmental: factory chimney / smoke-stack plume" },
    { "fxenv_smokestack_blk",  "Environmental: black chimney smoke" },
    { "fxenv_smokestack_brn",  "Environmental: brown chimney smoke" },
    { "fxenv_smokestack_long", "Environmental: tall chimney smoke column" },
    { "fxenv_chimney1",        "Environmental: house chimney smoke" },
    { "fxenv_fountain1",       "Environmental: water fountain spray" },
    { "fxenv_fountain2",       "Environmental: water fountain spray (variant)" },
    { "fxenv_fountain3",       "Environmental: water fountain spray (variant)" },
    { "fxenv_leaves1",         "Environmental: drifting leaves" },
    { "fxenv_leaffall_hvy",    "Environmental: heavy falling-leaf shower" },
    { "fxenv_dustmotes1",      "Environmental: floating dust motes in light" },
    { "fxenv_ripple1",         "Environmental: water-surface ripples" },
    { "fxenv_ripple2",         "Environmental: water-surface ripples (variant)" },
    { "fxenv_fog1",            "Environmental: ground fog / haze" },
    { "fxenv_fog2",            "Environmental: ground fog (variant)" },
    { "fxenv_small_steam1",    "Environmental: small steam jet (vent/grate)" },
    // Car
    { "fxcar_nos",             "Car: nitrous exhaust burst" },
    { "fxcar_dusttrail1",      "Car: dust trail kicked up while driving" },
    { "fxcar_coplightblue",    "Car: police light bar (blue)" },
    { "fxcar_coplightred",     "Car: police light bar (red)" },
    // Water / fire / explosion exemplars
    { "fxwtr_fountain1",       "Water: fountain spray" },
    { "fxfire_lg_area1",       "Fire: large area fire" },
    { "fxex_gasstation",       "Explosion: gas-station blast" },
    // Terrain-driving exemplar
    { "fxtd_dr_asphalt_leaves","Terrain driving: tyres over leafy asphalt" },
    { "fxtd_dr_dirt",          "Terrain driving: tyres over dirt (dust)" },
}};

} // namespace

const char* FxFamilyLabel(FxFamily f) {
    switch (f) {
        case FxFamily::Environmental:  return "Environmental";
        case FxFamily::Car:            return "Car";
        case FxFamily::TerrainDriving: return "Terrain driving";
        case FxFamily::Game:           return "Gameplay";
        case FxFamily::NIS:            return "Cutscene (NIS)";
        case FxFamily::Misc:           return "Misc impact";
        case FxFamily::Smoke:          return "Smoke";
        case FxFamily::Spark:          return "Sparks";
        case FxFamily::Explosion:      return "Explosion";
        case FxFamily::Fire:           return "Fire";
        case FxFamily::Water:          return "Water";
        case FxFamily::Dust:           return "Dust";
        case FxFamily::Surface:        return "Surface/material";
        default:                       return "";
    }
}

FxFamily FxFamilyOfName(std::string_view nameIn) {
    const std::string n = ToLower(nameIn);
    if (StartsWith(n, "fxenv_"))  return FxFamily::Environmental;
    if (StartsWith(n, "fxcar_"))  return FxFamily::Car;
    if (StartsWith(n, "fxtd_"))   return FxFamily::TerrainDriving;
    if (StartsWith(n, "fxgame_")) return FxFamily::Game;
    if (StartsWith(n, "fxnis_"))  return FxFamily::NIS;
    if (StartsWith(n, "fxmis_"))  return FxFamily::Misc;
    if (StartsWith(n, "fxsmk_"))  return FxFamily::Smoke;
    if (StartsWith(n, "fxsprk_")) return FxFamily::Spark;
    if (StartsWith(n, "fxex_"))   return FxFamily::Explosion;
    if (StartsWith(n, "fxfire_")) return FxFamily::Fire;
    if (StartsWith(n, "fxwtr_"))  return FxFamily::Water;
    if (StartsWith(n, "fxdust_")) return FxFamily::Dust;
    if (StartsWith(n, "fxcs_"))   return FxFamily::Environmental;  // crash-site fx
    // Emitter-instance names (em*) — the records edited in the Emitter panel.
    if (StartsWith(n, "emcar_"))  return FxFamily::Car;
    if (StartsWith(n, "emenv_"))  return FxFamily::Environmental;
    if (StartsWith(n, "emtd_"))   return FxFamily::TerrainDriving;
    if (StartsWith(n, "emgame_")) return FxFamily::Game;
    if (StartsWith(n, "emnis_"))  return FxFamily::NIS;
    if (StartsWith(n, "emcs_"))   return FxFamily::Environmental;
    if (StartsWith(n, "em"))      return FxFamily::Misc;  // any other emitter
    if (n == "carsurface" || n == "terraindriving" || n == "environmental" ||
        n == "destruction" || n == "xecs_solid_wall" || n == "xeci_car" ||
        n == "solid" || n == "concrete" || n == "metal" || n == "wood" ||
        n == "glass" || n == "water" || n == "fire" || n == "dust" ||
        n == "smoke" || n == "sparks" || n == "debris" || n == "plastic")
        return FxFamily::Surface;
    return FxFamily::None;
}

std::string DescribeFx(std::string_view nameIn) {
    const std::string n = ToLower(nameIn);
    for (const auto& d : kFxDescriptions)
        if (n == d.name) return std::string(d.desc);

    const FxFamily fam = FxFamilyOfName(nameIn);
    switch (fam) {
        case FxFamily::Environmental:  return "Environmental ambience effect";
        case FxFamily::Car:            return "Car-attached effect";
        case FxFamily::TerrainDriving: return "Per-surface driving effect";
        case FxFamily::Game:           return "Gameplay icon / flare effect";
        case FxFamily::NIS:            return "Cutscene (NIS) effect";
        case FxFamily::Misc:           return "Small impact effect";
        case FxFamily::Smoke:          return "Smoke trail";
        case FxFamily::Spark:          return "Spark burst";
        case FxFamily::Explosion:      return "Explosion effect";
        case FxFamily::Fire:           return "Fire effect";
        case FxFamily::Water:          return "Water effect";
        case FxFamily::Dust:           return "Dust effect";
        case FxFamily::Surface:        return "Surface / material attribute class";
        default:                       return "";
    }
}

bool IsEmitterName(std::string_view nameIn) {
    const std::string n = ToLower(nameIn);
    return Contains(n, "emitter") || Contains(n, "_emtr") ||
           Contains(n, "afx_")   || Contains(n, "_afx");
}

std::string DescribeEmitter(std::string_view nameIn) {
    if (!IsEmitterName(nameIn)) return "";
    const std::string n = ToLower(nameIn);

    // Map the descriptive keyword baked into the emitter name to the fx class
    // it drives. (Emitter names like AFX_<KEYWORD>_EMITTER_NN carry the effect.)
    struct Map { std::string_view key, fx, what; };
    static constexpr std::array<Map, 14> kMap = {{
        { "hazefog",  "fxenv_fog1",         "haze / ground fog" },
        { "fog",      "fxenv_fog1",         "fog / haze" },
        { "leaf",     "fxenv_leaves1",      "drifting leaves" },
        { "leaves",   "fxenv_leaves1",      "drifting leaves" },
        { "bird",     "fxenv_bird",         "birds" },
        { "smokestack","fxenv_smokestack",  "chimney smoke" },
        { "smoke",    "fxenv_smokestack",   "smoke" },
        { "chimney",  "fxenv_chimney1",     "chimney smoke" },
        { "steam",    "fxenv_small_steam1", "steam" },
        { "fountain", "fxenv_fountain1",    "fountain spray" },
        { "ripple",   "fxenv_ripple1",      "water ripples" },
        { "dust",     "fxenv_dustmotes1",   "dust motes" },
        { "fire",     "fxfire_lg_area1",    "fire" },
        { "spark",    "fxsprk_md_dir",      "sparks" },
    }};
    for (const auto& m : kMap)
        if (Contains(n, m.key))
            return "spawns " + std::string(m.what) + " (" + std::string(m.fx) + ")";

    return "particle emitter (effect class not identified from name)";
}

} // namespace nfsmw
