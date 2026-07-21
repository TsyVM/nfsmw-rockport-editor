#include "core/GameInstall.h"
#include "core/Logger.h"
#include <algorithm>
#include <cctype>

namespace nfsmw {

namespace fs = std::filesystem;

namespace {

std::string ToLower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return out;
}

/// True if `dir` exists and is a directory (swallows filesystem errors).
bool IsDir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

/// Resolve STREAM<stem>.BUN, trying common extension spellings across the
/// locations it is known to appear: TRACKS/ (retail), a TRACKS/STREAM<stem>/
/// subfolder (level-editor project layout), and the game root (tolerant
/// fallback). Returns "" if no stream file exists.
fs::path ResolveStream(const fs::path& root, const fs::path& tracksDir,
                       const std::string& stem) {
    const std::string base = "STREAM" + stem;
    for (const fs::path& dir : { tracksDir, tracksDir / base, root }) {
        for (const char* ext : { ".BUN", ".bun", ".BIN", ".bin" }) {
            if (auto p = ResolveInDir(dir, base + ext); !p.empty())
                return p;
        }
    }
    return {};
}

} // namespace

// ─── ResolveInDir ─────────────────────────────────────────────────────────────
fs::path ResolveInDir(const fs::path& dir, std::string_view filename) {
    if (!IsDir(dir)) return {};

    // Fast path: exact name as given.
    std::error_code ec;
    fs::path direct = dir / fs::path(filename);
    if (fs::exists(direct, ec)) return direct;

    // Slow path: case-insensitive scan.
    const std::string want = ToLower(filename);
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ToLower(entry.path().filename().string()) == want)
            return entry.path();
    }
    return {};
}

// ─── GameInstall ──────────────────────────────────────────────────────────────
Result<GameInstall> GameInstall::Open(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return Result<GameInstall>::Err("Not a folder: " + dir.string());

    GameInstall inst;
    inst.root_ = fs::weakly_canonical(dir, ec);
    if (inst.root_.empty()) inst.root_ = dir;

    const fs::path tracksDir = inst.root_ / "TRACKS";
    const fs::path globalDir = inst.root_ / "GLOBAL";

    // Validation: a Most Wanted install has TRACKS/ + GLOBAL/ (or speed.exe).
    const bool hasTracks = IsDir(tracksDir);
    const bool hasGlobal = IsDir(globalDir);
    const bool hasExe    = !ResolveInDir(inst.root_, "speed.exe").empty();
    if (!hasTracks || !(hasGlobal || hasExe)) {
        return Result<GameInstall>::Err(
            "Not a Most Wanted install: expected TRACKS\\ and GLOBAL\\ folders in \"" +
            inst.root_.string() + "\". Pick the folder that contains speed.exe.");
    }
    if (!hasGlobal)
        inst.warnings_.push_back("No GLOBAL\\ folder - shared textures and "
                                 "gameplay vaults will be missing.");

    // Discover tracks: every TRACKS/*.BUN that is not a STREAM* file.
    for (const auto& entry : fs::directory_iterator(tracksDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const fs::path& p = entry.path();
        if (ToLower(p.extension().string()) != ".bun") continue;
        const std::string stem = p.stem().string();
        if (ToLower(stem).rfind("stream", 0) == 0) continue; // a stream file

        GameTrack t;
        t.name       = stem;
        t.masterPath = p;
        t.sidecarDir = tracksDir / stem;
        t.streamPath = ResolveStream(inst.root_, tracksDir, stem);
        t.hasStream  = !t.streamPath.empty();
        if (!t.hasStream)
            inst.warnings_.push_back("Track " + stem + ": no STREAM" + stem +
                                     ".BUN found - world geometry will not load.");
        inst.tracks_.push_back(std::move(t));
    }

    std::sort(inst.tracks_.begin(), inst.tracks_.end(),
              [](const GameTrack& a, const GameTrack& b) { return a.name < b.name; });

    if (inst.tracks_.empty())
        return Result<GameInstall>::Err(
            "No track files (TRACKS\\*.BUN) found in \"" + inst.root_.string() + "\".");

    // Note (not fail) on missing shared packs - the map still opens, just bare.
    for (const char* g : { "GLOBALA.BUN", "GLOBALB.BUN" })
        if (inst.Global(g).empty() && inst.Global("GlobalB.lzc").empty())
            inst.warnings_.push_back(std::string("Missing GLOBAL\\") + g +
                                     " - some textures may be absent.");

    LOG_INFO("GameInstall: '{}' -> {} track(s), {} warning(s)",
             inst.root_.string(), inst.tracks_.size(), inst.warnings_.size());
    return Result<GameInstall>::Ok(std::move(inst));
}

const GameTrack* GameInstall::FindTrack(std::string_view name) const {
    const std::string want = ToLower(name);
    for (const auto& t : tracks_)
        if (ToLower(t.name) == want) return &t;
    return nullptr;
}

fs::path GameInstall::Global(std::string_view logicalName) const {
    return ResolveInDir(GlobalDir(), logicalName);
}

} // namespace nfsmw
