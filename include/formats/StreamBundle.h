#pragma once
#include "Common.h"
#include "formats/SolidList.h"
#include "formats/TPKBlock.h"
#include "formats/ScenerySection.h"
#include "formats/WorldCollision.h"
#include "formats/TrackStreamingSections.h"
#include "formats/EventTriggers.h"
#include "formats/TroughBoundary.h"
#include "formats/WorldMapData.h"
#include "core/VaultFile.h"
#include "core/GameInstall.h"
#include <filesystem>
#include <vector>
#include <map>
#include <memory>

namespace nfsmw {

/// Top-level chunk descriptor (kept for diagnostics / round-trip).
struct ChunkDescriptor {
    uint32_t id     = 0;
    uint64_t offset = 0;   ///< absolute offset of the chunk header in its file
    uint32_t size   = 0;
};

/// File footprint of a rebuildable chunk inside the stream file.
struct ChunkFootprint {
    uint64_t offset = 0;   ///< absolute offset of the 8-byte chunk header
    uint32_t size   = 0;   ///< payload size (excluding header)
};

/// Contents of one parsed stream section blob.
struct StreamSection {
    StreamingSectionEntry        ref;        ///< table entry (offset/size/number)
    std::vector<SolidList>       solidLists;
    std::vector<ScenerySection>  sceneries;
    std::vector<ChunkFootprint>  sceneryFootprints; ///< parallel to sceneries
    std::vector<TPKBlock>        texturePacks;
    std::vector<SmackablePack>     smackables;        ///< 0x00034027 (usually one)
    std::vector<TerrainCollision>  terrainCollision;  ///< 0x00034159 (usually one)
    std::vector<CollisionPack>     collisionPacks;    ///< 0x0003B801 (usually one)
    std::vector<EmitterPlacementPack> emitterPlacements; ///< 0x0003BC00
    std::vector<ChunkDescriptor> chunks;     ///< every top-level chunk in the blob
    int                          parseWarnings = 0;

    size_t TotalObjects() const {
        size_t n = 0;
        for (const auto& sl : solidLists) n += sl.objects.size();
        return n;
    }
    size_t TotalInstances() const {
        size_t n = 0;
        for (const auto& sc : sceneries) n += sc.instances.size();
        return n;
    }
    size_t TotalTextures() const {
        size_t n = 0;
        for (const auto& tp : texturePacks) n += tp.textures.size();
        return n;
    }
};

// ─────────────────────────────────────────────────────────────────────────────
/// Parses an in-memory chunk blob (a section slice or a whole .BUN/.BIN file).
class StreamBundleLoader {
public:
    /// Parse raw chunk data. `absOffset` is the absolute offset of `data`
    /// within its file (so patch offsets recorded by sub-parsers are correct).
    static Result<StreamSection> ParseBlob(std::span<const uint8_t> data,
                                           uint64_t absOffset = 0);

    /// Convenience: load + (if JDLZ) decompress + parse a whole file.
    /// Note: decompressed files lose their patch offsets (export disabled).
    static Result<StreamSection> Load(const std::filesystem::path& path);
};

// ─────────────────────────────────────────────────────────────────────────────
/// A loaded track: master .BUN + its STREAM*.BUN, with lazy section loading.
class TrackDatabase {
public:
    /// Load a master track file (e.g. TRACKS/L2RA.BUN).
    /// `gameRoot` is the install root used to resolve the shared GLOBAL packs
    /// and gameplay vaults; when empty it falls back to the legacy
    /// masterPath.parent_path().parent_path() guess (kept for the CLI / direct
    /// file use). `streamPath` overrides stream-file resolution; when empty the
    /// matching STREAM<stem>.BUN is located beside the master.
    Result<void> LoadMaster(const std::filesystem::path& masterPath,
                            const std::filesystem::path& gameRoot   = {},
                            const std::filesystem::path& streamPath = {});

    /// Preferred entry point: load a track from a validated install. Resolves
    /// the master, stream, root, and sidecars from `install` so nothing depends
    /// on path guessing. Errors if `trackName` is not in the install.
    Result<void> LoadTrack(const GameInstall& install, std::string_view trackName);

    /// Parse one streaming section from the stream file.
    Result<const StreamSection*> LoadSection(uint32_t sectionNumber);
    void UnloadSection(uint32_t sectionNumber);

    /// Load the shared texture packs from the game's GLOBAL folder
    /// (GLOBALA.BUN / GLOBALB.BUN, with GlobalB.lzc as JDLZ fallback).
    /// Call after LoadMaster(); safe to call when files are missing.
    Result<void> LoadGlobalTexturePacks();
    std::vector<TPKBlock>&       GlobalTexturePacks()       { return globalTPKs_; }
    const std::vector<TPKBlock>& GlobalTexturePacks() const { return globalTPKs_; }

    bool IsSectionLoaded(uint32_t number) const { return sections_.count(number) > 0; }

    const StreamingSectionTable& Table() const { return table_; }
    StreamingSectionTable&       MutableTable() { return table_; }
    const std::map<uint32_t, StreamSection>& LoadedSections() const { return sections_; }
    std::map<uint32_t, StreamSection>&       LoadedSections()       { return sections_; }

    const std::filesystem::path& MasterPath() const { return masterPath_; }
    const std::filesystem::path& StreamPath() const { return streamPath_; }
    const std::filesystem::path& GameRoot()   const { return gameRoot_; }
    const std::vector<ChunkDescriptor>& MasterChunks() const { return masterChunks_; }

    // ── Gameplay trigger data (parsed from the master file, read-only) ───────
    const TriggerRegionPack&           TriggerRegions() const { return triggerRegions_; }
    TriggerRegionPack&                 MutableTriggerRegions() { return triggerRegions_; }

    /// After a structural master-file rebuild: shift every stored absolute
    /// master offset at/after `from` by `delta` bytes.
    void ShiftMasterOffsets(uint64_t from, int64_t delta);
    const std::vector<PositionMarker>& Markers()        const { return markers_; }
    const std::vector<EventSequence>&  EventSequences() const { return eventSequences_; }
    int  MasterParseWarnings() const { return masterParseWarnings_; }

    /// Road boundary / collision corridors (TRACKS/<stem>/TroughBoundary.bin),
    /// loaded by LoadMaster() when present beside the master file. Read-only.
    const TroughBoundary& Trough() const { return trough_; }

    /// AI / GPS road network parsed from the 0x0003B800 CARP chunk.
    /// Empty if the master file has no WorldMapData chunk. Read-only.
    const WorldRoadNetwork& RoadNetwork() const { return roadNet_; }

    /// Load GLOBAL/attributes.bin + gameplay.bin (the VLT attribute vaults:
    /// race/speedtrap events, car lot / shop / safehouse zones, smackable
    /// parameters). Safe to call when the files are missing.
    Result<void> LoadGameplayVaults();
    const std::vector<VaultPack>& GameplayVaults() const { return vaults_; }

    bool Loaded() const { return !table_.entries.empty(); }

private:
    std::filesystem::path masterPath_;
    std::filesystem::path streamPath_;
    std::filesystem::path gameRoot_;   ///< install root (GLOBAL/, vaults resolve here)
    StreamingSectionTable table_;
    std::vector<ChunkDescriptor> masterChunks_;
    std::map<uint32_t, StreamSection> sections_;
    std::vector<TPKBlock> globalTPKs_;

    TriggerRegionPack           triggerRegions_;
    std::vector<PositionMarker> markers_;
    std::vector<EventSequence>  eventSequences_;
    int                         masterParseWarnings_ = 0;
    std::vector<VaultPack>      vaults_;
    TroughBoundary              trough_;
    WorldRoadNetwork            roadNet_;
};

} // namespace nfsmw
