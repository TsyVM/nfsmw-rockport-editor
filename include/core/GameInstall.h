#pragma once
#include "Common.h"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace nfsmw {

/// Case- and extension-tolerant file lookup inside a single directory.
/// Returns the real (correctly-cased) path of the first entry whose filename
/// matches `filename` ignoring case, or an empty path if none exists. The game
/// ships mixed-case names (GLOBALA.BUN, GlobalB.lzc, attributes.bin) and mods
/// vary the casing further, so every resolution in the editor goes through here
/// instead of hardcoding a single spelling.
std::filesystem::path ResolveInDir(const std::filesystem::path& dir,
                                   std::string_view filename);

/// One drivable world discovered inside <root>/TRACKS (e.g. "L2RA" = Rockport).
/// A track is *not* self-contained: rendering needs its stream file plus the
/// shared GLOBAL packs (resolved on the owning GameInstall).
struct GameTrack {
    std::string           name;        ///< stem, e.g. "L2RA"
    std::filesystem::path masterPath;  ///< <root>/TRACKS/L2RA.BUN
    std::filesystem::path streamPath;  ///< resolved STREAM file ("" if absent)
    std::filesystem::path sidecarDir;  ///< <root>/TRACKS/L2RA/ (trough, minimap)
    bool                  hasStream = false;
};

/// A validated Need for Speed: Most Wanted (2005) install directory.
///
/// This is the single authoritative path resolver for the editor. Instead of
/// picking one master .BUN and guessing every sibling via parent_path(), the
/// user selects the install folder and GameInstall resolves the whole set of
/// files a track needs (stream, GLOBAL texture packs + vaults, per-track
/// sidecars) from one known root.
class GameInstall {
public:
    /// Validate `dir` is a Most Wanted install and enumerate its tracks.
    /// Returns Err(...) with a human-readable reason when `dir` is not an
    /// install (missing TRACKS/ or GLOBAL/, no master files, etc.).
    static Result<GameInstall> Open(const std::filesystem::path& dir);

    const std::filesystem::path&  Root()    const { return root_; }
    const std::filesystem::path   TracksDir() const { return root_ / "TRACKS"; }
    const std::filesystem::path   GlobalDir() const { return root_ / "GLOBAL"; }
    const std::vector<GameTrack>& Tracks()  const { return tracks_; }

    /// Find a discovered track by stem (case-insensitive); nullptr if absent.
    const GameTrack* FindTrack(std::string_view name) const;

    /// Case/extension-tolerant resolution of a file in GLOBAL/ (e.g.
    /// "GLOBALA.BUN", "attributes.bin"); empty path if not present.
    std::filesystem::path Global(std::string_view logicalName) const;

    /// Non-fatal issues found while validating (missing GLOBAL packs, a track
    /// with no stream file, ...). The UI surfaces these so the user knows why a
    /// map may render incomplete instead of failing silently.
    const std::vector<std::string>& Warnings() const { return warnings_; }

private:
    std::filesystem::path    root_;
    std::vector<GameTrack>   tracks_;
    std::vector<std::string> warnings_;
};

} // namespace nfsmw
