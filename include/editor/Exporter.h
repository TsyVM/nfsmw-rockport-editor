#pragma once
#include "Common.h"
#include "editor/Scene.h"
#include <filesystem>

namespace nfsmw {

/// Writes edits back to the game files.
///
/// Strategy: IN-PLACE PATCHING. All editor operations in this version
/// (transform edits) keep every chunk size identical, so the exporter
/// patches fixed-size records inside the original STREAM*.BUN:
///   - SceneryInstance: 64-byte record — bounds (24B @+0), position (12B @+32),
///     fixed-point rotation (18B @+44). Flags and info index are untouched.
///   - SolidObject: 4x4 float matrix (64B @+64 of the 0x00134011 payload).
/// The master .BUN is never modified (offsets/sizes are unchanged), which
/// guarantees the result still streams correctly in-game.
class Exporter {
public:
    struct SaveReport {
        size_t instancesPatched   = 0;
        size_t objectsPatched     = 0;
        size_t regionsPatched     = 0;   ///< trigger zones (master file)
        size_t sectionsRebuilt    = 0;   ///< structural (add/delete) saves
        size_t texturesSaved      = 0;   ///< TPK packs rewritten
        bool   streamRewritten    = false; ///< full stream-file rewrite occurred
        std::filesystem::path backupPath;
    };

    /// Save all edits into the game files. Transform edits are patched in
    /// place; structural edits (added/deleted instances) rebuild the affected
    /// scenery chunks - fitted into the section's existing file slack when
    /// possible, otherwise the stream file is rewritten with updated master
    /// offsets. Creates "<file>.bak" backups on first save. On success the
    /// scene is marked saved.
    static Result<SaveReport> SaveInPlace(Scene& scene, bool makeBackup = true);

    /// Export loaded geometry (optionally only `onlySection`, 0 = all) to a
    /// Wavefront OBJ for inspection in external tools. Coordinates are kept
    /// in game space (Z-up) — import with "Z up" in Blender.
    static Result<void> ExportOBJ(const Scene& scene,
                                  const std::filesystem::path& path,
                                  uint32_t onlySection = 0,
                                  bool includeScenery = true);

    /// TEST HOOK (MapCLI `rebuildcheck`): run the structural section rebuild
    /// on `sec` against its original bytes and return the rebuilt blob.
    /// Chunks are rebuilt according to the sections' structureDirty flags,
    /// exactly as a real save would. Used to prove writer fidelity: a forced
    /// rebuild with zero semantic edits must be byte-identical.
    static Result<std::vector<uint8_t>> RebuildSectionForTest(
        StreamSection& sec, const std::vector<uint8_t>& original);
};

} // namespace nfsmw
