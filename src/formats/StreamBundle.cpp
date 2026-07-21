#include "formats/StreamBundle.h"
#include "formats/WorldMapData.h"
#include "core/BINFile.h"
#include "core/LZCDecompressor.h"
#include "core/Logger.h"
#include <cstring>

namespace nfsmw {

// ─── StreamBundleLoader ───────────────────────────────────────────────────────
Result<StreamSection> StreamBundleLoader::ParseBlob(std::span<const uint8_t> data,
                                                    uint64_t absOffset) {
    StreamSection section;

    size_t off = 0;
    while (off + sizeof(ChunkHeader) <= data.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, data.data() + off, sizeof(hdr));
        if (off + sizeof(hdr) + hdr.size > data.size()) {
            LOG_WARN("StreamBundle: chunk 0x{:08X} overruns blob at offset {}",
                     hdr.id, absOffset + off);
            ++section.parseWarnings;
            break;
        }
        auto payload = data.subspan(off + sizeof(hdr), hdr.size);
        const uint64_t payloadAbs = absOffset + off + sizeof(hdr);

        section.chunks.push_back({ hdr.id, absOffset + off, hdr.size });

        switch (hdr.id) {
            case ChunkID::GeometryContainer: {
                auto r = SolidListParser::Parse(payload, payloadAbs);
                if (r) {
                    section.parseWarnings += r.value.parseWarnings;
                    section.solidLists.push_back(std::move(r.value));
                } else {
                    ++section.parseWarnings;
                    LOG_WARN("StreamBundle: SolidList parse error: {}", r.error);
                }
                break;
            }
            case ChunkID::ScenerySection: {
                auto r = ScenerySectionParser::Parse(payload, payloadAbs);
                if (r) {
                    section.parseWarnings += r.value.parseWarnings;
                    section.sceneries.push_back(std::move(r.value));
                    section.sceneryFootprints.push_back(
                        { absOffset + off, hdr.size });
                } else {
                    ++section.parseWarnings;
                    LOG_WARN("StreamBundle: ScenerySection parse error: {}", r.error);
                }
                break;
            }
            case ChunkID::TPKContainer: {
                auto r = TPKBlockParser::Parse(payload, payloadAbs);
                if (r) {
                    section.parseWarnings += r.value.parseWarnings;
                    section.texturePacks.push_back(std::move(r.value));
                } else {
                    ++section.parseWarnings;
                    LOG_WARN("StreamBundle: TPKBlock parse error: {}", r.error);
                }
                break;
            }
            case ChunkIDExt::SmackableSpawners: {
                auto r = SmackablePackParser::Parse(payload, payloadAbs);
                if (r) {
                    r.value.fileOffset = absOffset + off;
                    section.smackables.push_back(std::move(r.value));
                } else {
                    ++section.parseWarnings;
                    LOG_WARN("StreamBundle: Smackable parse error: {}", r.error);
                }
                break;
            }
            case ChunkIDExt::TerrainCollision: {
                auto r = TerrainCollisionParser::Parse(payload, payloadAbs);
                if (r) {
                    r.value.fileOffset = absOffset + off;
                    section.terrainCollision.push_back(std::move(r.value));
                } else {
                    ++section.parseWarnings;
                    LOG_WARN("StreamBundle: TerrainCollision parse error: {}", r.error);
                }
                break;
            }
            case ChunkIDExt::EmitterPlacements: {
                auto r = EmitterPlacementParser::Parse(payload, payloadAbs);
                if (r) {
                    r.value.fileOffset = absOffset + off;
                    section.emitterPlacements.push_back(std::move(r.value));
                } else {
                    ++section.parseWarnings;
                    LOG_WARN("StreamBundle: EmitterPlacement parse error: {}", r.error);
                }
                break;
            }
            case ChunkIDExt::WCollisionPack: {
                auto r = CollisionPackParser::Parse(payload, payloadAbs);
                if (r) {
                    r.value.fileOffset = absOffset + off;
                    section.collisionPacks.push_back(std::move(r.value));
                } else {
                    ++section.parseWarnings;
                    LOG_WARN("StreamBundle: WCollisionPack parse error: {}", r.error);
                }
                break;
            }
            default:
                break; // null chunks, lights, animations, ... kept as descriptors
        }

        off += sizeof(hdr) + hdr.size;
    }

    LOG_INFO("StreamBundle: {} chunks -> {} solid lists ({} objects), "
             "{} scenery sections ({} instances), {} TPKs ({} textures), {} warnings",
             section.chunks.size(), section.solidLists.size(), section.TotalObjects(),
             section.sceneries.size(), section.TotalInstances(),
             section.texturePacks.size(), section.TotalTextures(), section.parseWarnings);

    return Result<StreamSection>::Ok(std::move(section));
}

Result<StreamSection> StreamBundleLoader::Load(const std::filesystem::path& path) {
    BINFile file;
    auto loadResult = file.Load(path);
    if (!loadResult) return Result<StreamSection>::Err(loadResult.error);

    auto data = file.Data();
    std::vector<uint8_t> decompressed;
    uint64_t absBase = 0;

    if (LZCDecompressor::IsCompressed(data)) {
        auto dc = LZCDecompressor::Decompress(data);
        if (!dc) return Result<StreamSection>::Err(dc.error);
        decompressed = std::move(dc.value);
        data = decompressed;
        absBase = 0; // offsets refer to decompressed image; patching disabled
        LOG_INFO("StreamBundle: decompressed {} -> {} bytes", file.Size(), decompressed.size());
    }

    auto r = ParseBlob(data, absBase);
    if (r) r.value.ref.name = path.stem().string();
    return r;
}

// ─── TrackDatabase ────────────────────────────────────────────────────────────
Result<void> TrackDatabase::LoadTrack(const GameInstall& install,
                                      std::string_view trackName) {
    const GameTrack* t = install.FindTrack(trackName);
    if (!t)
        return Result<void>::Err("Track not found in install: " +
                                 std::string(trackName));
    return LoadMaster(t->masterPath, install.Root(), t->streamPath);
}

Result<void> TrackDatabase::LoadMaster(const std::filesystem::path& masterPath,
                                       const std::filesystem::path& gameRoot,
                                       const std::filesystem::path& streamPath) {
    BINFile file;
    auto loadResult = file.Load(masterPath);
    if (!loadResult) return Result<void>::Err(loadResult.error);

    masterPath_ = masterPath;
    table_      = {};
    masterChunks_.clear();
    sections_.clear();
    triggerRegions_ = {};
    markers_.clear();
    eventSequences_.clear();
    masterParseWarnings_ = 0;
    trough_ = {};

    // Install root: explicit when called via a GameInstall, else the legacy
    // "two levels up" guess (TRACKS/L2RA.BUN -> install root) for CLI / direct
    // file use. GLOBAL packs and gameplay vaults resolve relative to this.
    gameRoot_ = gameRoot.empty() ? masterPath.parent_path().parent_path()
                                 : gameRoot;

    // Stream file: caller-supplied (already resolved by GameInstall, may live in
    // TRACKS/ or the root) or located beside the master as a fallback.
    auto dir  = masterPath.parent_path();
    auto stem = masterPath.stem().string();
    if (!streamPath.empty()) {
        streamPath_ = streamPath;
    } else {
        streamPath_ = dir / ("STREAM" + stem + ".BUN");
        if (!std::filesystem::exists(streamPath_)) {
            if (auto alt = ResolveInDir(dir, "STREAM" + stem + ".BUN"); !alt.empty())
                streamPath_ = alt;
            else LOG_WARN("TrackDatabase: stream file not found: {}", streamPath_.string());
        }
    }

    auto data = file.Data();
    size_t off = 0;
    bool foundTable = false;
    while (off + sizeof(ChunkHeader) <= data.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, data.data() + off, sizeof(hdr));
        if (off + sizeof(hdr) + hdr.size > data.size()) break;

        masterChunks_.push_back({ hdr.id, off, hdr.size });

        auto payload = data.subspan(off + sizeof(hdr), hdr.size);
        const uint64_t payloadAbs = off + sizeof(hdr);

        switch (hdr.id) {
            case ChunkID::StreamingSections: {
                auto r = StreamingSectionTableParser::Parse(payload, payloadAbs);
                if (!r) return Result<void>::Err(r.error);
                table_ = std::move(r.value);
                foundTable = true;
                break;
            }
            case ChunkID::TriggerRegionParent: {
                // Container wraps a single 0x0003414A chunk.
                size_t in = 0;
                while (in + sizeof(ChunkHeader) <= payload.size()) {
                    ChunkHeader ih{};
                    std::memcpy(&ih, payload.data() + in, sizeof(ih));
                    if (in + sizeof(ih) + ih.size > payload.size()) break;
                    if (ih.id == ChunkID::TriggerRegions) {
                        auto r = TriggerRegionParser::Parse(
                            payload.subspan(in + sizeof(ih), ih.size),
                            payloadAbs + in + sizeof(ih));
                        if (r) {
                            masterParseWarnings_ += r.value.parseWarnings;
                            triggerRegions_ = std::move(r.value);
                        } else {
                            ++masterParseWarnings_;
                            LOG_WARN("TriggerRegions parse error: {}", r.error);
                        }
                    }
                    in += sizeof(ih) + ih.size;
                }
                break;
            }
            case ChunkID::TrackPositionMarkers: {
                auto r = PositionMarkerParser::Parse(payload, payloadAbs,
                                                     &masterParseWarnings_);
                if (r) {
                    markers_ = std::move(r.value);
                } else {
                    ++masterParseWarnings_;
                    LOG_WARN("PositionMarkers parse error: {}", r.error);
                }
                break;
            }
            case ChunkID::EventSequencePack: {
                size_t in = 0;
                while (in + sizeof(ChunkHeader) <= payload.size()) {
                    ChunkHeader ih{};
                    std::memcpy(&ih, payload.data() + in, sizeof(ih));
                    if (in + sizeof(ih) + ih.size > payload.size()) break;
                    if (ih.id == ChunkID::EventSequenceChunk) {
                        auto r = EventSequenceParser::Parse(
                            payload.subspan(in + sizeof(ih), ih.size),
                            payloadAbs + in + sizeof(ih));
                        if (r) eventSequences_.push_back(std::move(r.value));
                        else   ++masterParseWarnings_;
                    }
                    in += sizeof(ih) + ih.size;
                }
                break;
            }
            case ChunkID::WorldMapData: {
                // CARP blob: AI/GPS road-graph. Parsed read-only; the raw
                // bytes are preserved as a masterChunks_ descriptor above.
                auto net = WorldMapDataParser::Parse(payload);
                if (!net.empty()) {
                    roadNet_ = std::move(net);
                    LOG_INFO("TrackDatabase: CARP road network — {} nodes, {} segs",
                             roadNet_.nodes.size(), roadNet_.segments.size());
                } else {
                    LOG_WARN("TrackDatabase: WorldMapData chunk present but no "
                             "nodes/segments parsed");
                }
                break;
            }
            default:
                break;   // everything else stays a descriptor (round-trip safe)
        }
        off += sizeof(hdr) + hdr.size;
    }

    if (!foundTable)
        return Result<void>::Err("No streaming section table (0x00034110) in " +
                                 masterPath.string());

    // ── Master/stream pairing check ──────────────────────────────────────────
    // A crash between the stream write and the master-table patch of an
    // earlier save leaves a table that disagrees with the stream file. Catch
    // it at load instead of streaming garbage: every referenced slice must
    // lie inside the stream file.
    {
        std::error_code ec;
        const uint64_t streamSize =
            std::filesystem::exists(streamPath_, ec)
                ? (uint64_t)std::filesystem::file_size(streamPath_, ec) : 0;
        size_t bad = 0;
        for (const auto& e : table_.entries)
            if (e.size && (uint64_t)e.offset + e.size > streamSize) ++bad;
        if (bad) {
            LOG_WARN("TrackDatabase: {} section table entr{} point past the "
                     "end of {} ({} bytes) — the master and stream files are "
                     "out of sync (torn save?). Restore the .bak pair before "
                     "editing.", bad, bad == 1 ? "y" : "ies",
                     streamPath_.filename().string(), streamSize);
            masterParseWarnings_ += (int)bad;
        }
    }

    // Road boundary / collision corridors live in a sibling subfolder:
    // TRACKS/L2RA.BUN -> TRACKS/L2RA/TroughBoundary.bin. Optional; absent on
    // some tracks, so a miss is logged, not fatal.
    {
        auto troughPath = dir / stem / "TroughBoundary.bin";
        if (std::filesystem::exists(troughPath)) {
            if (auto t = TroughBoundaryParser::Load(troughPath.string()); t) {
                trough_ = std::move(t.value);
                LOG_INFO("TrackDatabase: loaded {} road-boundary segments from {}",
                         trough_.segments.size(), troughPath.filename().string());
            } else {
                LOG_WARN("TroughBoundary parse failed: {}", t.error);
            }
        }
    }

    LOG_INFO("TrackDatabase: '{}' with {} sections, stream file '{}'; "
             "{} trigger regions, {} markers, {} event sequences",
             masterPath.filename().string(), table_.entries.size(),
             streamPath_.filename().string(), triggerRegions_.regions.size(),
             markers_.size(), eventSequences_.size());
    return Result<void>::Ok();
}

Result<const StreamSection*> TrackDatabase::LoadSection(uint32_t sectionNumber) {
    auto it = sections_.find(sectionNumber);
    if (it != sections_.end())
        return Result<const StreamSection*>::Ok(&it->second);

    const auto* entry = table_.FindByNumber(sectionNumber);
    if (!entry)
        return Result<const StreamSection*>::Err("Unknown section number " +
                                                 std::to_string(sectionNumber));
    if (entry->size == 0)
        return Result<const StreamSection*>::Err("Section " + std::to_string(sectionNumber) +
                                                 " is empty");

    BINFile slice;
    auto loadResult = slice.LoadSlice(streamPath_, entry->offset, entry->size);
    if (!loadResult) return Result<const StreamSection*>::Err(loadResult.error);

    auto parsed = StreamBundleLoader::ParseBlob(slice.Data(), entry->offset);
    if (!parsed) return Result<const StreamSection*>::Err(parsed.error);

    parsed.value.ref = *entry;
    for (auto& tpk : parsed.value.texturePacks)
        tpk.sourceFile = streamPath_;
    auto [insIt, _] = sections_.emplace(sectionNumber, std::move(parsed.value));
    return Result<const StreamSection*>::Ok(&insIt->second);
}

void TrackDatabase::UnloadSection(uint32_t sectionNumber) {
    sections_.erase(sectionNumber);
}

// ─── Global texture packs ─────────────────────────────────────────────────────
namespace {

/// Recursively collect every TPK container in a chunk buffer.
/// `base` is the absolute file offset of `data`.
void CollectTPKs(std::span<const uint8_t> data, uint64_t base,
                 std::vector<TPKBlock>& out, int depth) {
    if (depth > 8) return;
    size_t off = 0;
    while (off + sizeof(ChunkHeader) <= data.size()) {
        ChunkHeader hdr{};
        std::memcpy(&hdr, data.data() + off, sizeof(hdr));
        if (off + sizeof(hdr) + hdr.size > data.size()) break;
        auto payload = data.subspan(off + sizeof(hdr), hdr.size);

        if (hdr.id == ChunkID::TPKContainer) {
            auto r = TPKBlockParser::Parse(payload, base + off + sizeof(hdr));
            if (r && !r.value.textures.empty())
                out.push_back(std::move(r.value));
        } else if (ChunkReader::IsContainer(hdr.id) && hdr.size >= sizeof(ChunkHeader)) {
            CollectTPKs(payload, base + off + sizeof(hdr), out, depth + 1);
        }
        off += sizeof(hdr) + hdr.size;
    }
}

} // namespace

void TrackDatabase::ShiftMasterOffsets(uint64_t from, int64_t delta) {
    if (!delta) return;
    auto shift = [&](uint64_t& off) {
        if (off >= from) off = (uint64_t)((int64_t)off + delta);
    };
    for (auto& m : markers_)        shift(m.fileOffset);
    for (auto& s : eventSequences_) shift(s.fileOffset);
    shift(table_.chunkPayloadOffset);
    for (auto& e : table_.entries)  shift(e.entryFileOffset);
    for (auto& c : masterChunks_)   shift(c.offset);
}

Result<void> TrackDatabase::LoadGameplayVaults() {
    vaults_.clear();
    if (masterPath_.empty())
        return Result<void>::Err("No master file loaded");

    const auto globalDir = gameRoot_ / "GLOBAL";
    for (const char* name : { "attributes.bin", "gameplay.bin" }) {
        const auto path = ResolveInDir(globalDir, name);
        if (path.empty()) continue;
        auto r = VaultPackParser::Load(path);
        if (r) vaults_.push_back(std::move(r.value));
        else   LOG_WARN("Gameplay vaults: {}: {}", name, r.error);
    }
    return Result<void>::Ok();
}

Result<void> TrackDatabase::LoadGlobalTexturePacks() {
    globalTPKs_.clear();
    if (masterPath_.empty())
        return Result<void>::Err("No master file loaded");

    // <game root>/GLOBAL/... resolved case-insensitively from the install root.
    const auto globalDir = gameRoot_ / "GLOBAL";
    std::vector<std::filesystem::path> candidates;
    for (const char* name : {
            "GLOBALA.BUN",
            "GLOBALB.BUN",
            // Shared in-game texture packs. InGameA/B carry the TEX_INFO
            // metadata that the world stream references by hash (HUD, shared
            // world/menu textures); without them some world surfaces resolve no
            // texture. INGAMEC + DYNTEX add reflections / animated-scrolling
            // textures. Each is a single 0xB3300000 TPK, handled by CollectTPKs.
            "InGameA.bun",
            "InGameB.bun",
            "INGAMEC.BUN",
            "DYNTEX.BIN",
        }) {
        if (auto p = ResolveInDir(globalDir, name); !p.empty())
            candidates.push_back(std::move(p));
    }
    // *.lzc are JDLZ copies of their .BUN siblings - use only as fallbacks.
    if (ResolveInDir(globalDir, "GLOBALB.BUN").empty())
        if (auto p = ResolveInDir(globalDir, "GlobalB.lzc"); !p.empty())
            candidates.push_back(std::move(p));
    if (ResolveInDir(globalDir, "InGameB.bun").empty())
        if (auto p = ResolveInDir(globalDir, "InGameB.lzc"); !p.empty())
            candidates.push_back(std::move(p));

    size_t textures = 0;
    for (const auto& path : candidates) {
        if (!std::filesystem::exists(path)) continue;

        BINFile file;
        if (auto r = file.Load(path); !r) {
            LOG_WARN("Global textures: {}", r.error);
            continue;
        }

        auto data = file.Data();
        std::vector<uint8_t> decompressed;
        bool wasCompressed = false;
        if (LZCDecompressor::IsCompressed(data)) {
            auto dc = LZCDecompressor::Decompress(data);
            if (!dc) {
                LOG_WARN("Global textures: {}: {}", path.filename().string(), dc.error);
                continue;
            }
            decompressed = std::move(dc.value);
            data = decompressed;
            wasCompressed = true;
        }

        const size_t before = globalTPKs_.size();
        CollectTPKs(data, 0, globalTPKs_, 0);
        size_t added = 0;
        for (size_t i = before; i < globalTPKs_.size(); ++i) {
            globalTPKs_[i].sourceFile = path;
            globalTPKs_[i].compressedSource = wasCompressed;
            added += globalTPKs_[i].textures.size();
        }
        textures += added;
        LOG_INFO("Global textures: {} -> {} packs, {} textures",
                 path.filename().string(), globalTPKs_.size() - before, added);
    }

    LOG_INFO("Global textures: {} packs, {} textures total",
             globalTPKs_.size(), textures);
    return Result<void>::Ok();
}

} // namespace nfsmw
