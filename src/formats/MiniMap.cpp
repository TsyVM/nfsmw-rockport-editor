#include "formats/MiniMap.h"
#include "core/Logger.h"
#include "core/StringHash.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <algorithm>

namespace nfsmw {

/*static*/ void MinimapParser::ComputeGrid(int n, int& cols, int& rows) {
    if (n <= 0) { cols = rows = 0; return; }
    cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n))));
    rows = (n + cols - 1) / cols;
}

/*static*/ size_t MinimapParser::FindChunk(const uint8_t* buf, size_t bufLen,
                                            size_t offset, uint32_t targetID) {
    while (offset + 8 <= bufLen) {
        uint32_t id = 0, size = 0;
        std::memcpy(&id,   buf + offset,     4);
        std::memcpy(&size, buf + offset + 4, 4);
        if ((id & 0x7FFFFFFFu) == (targetID & 0x7FFFFFFFu))
            return offset + 8;
        offset += 8 + size;
    }
    return std::string::npos;
}

/*static*/ bool MinimapParser::ParseTPK(const std::vector<uint8_t>& dec,
                                         MinimapTile& tile) {
    // Walk: TPKContainer → TPKInfo → TPKEntries (124-byte TexInfoEntry)
    //       TPKContainer → TPKData → TPKDataRaw (DXT3 pixels)
    const uint8_t* buf    = dec.data();
    const size_t   bufLen = dec.size();
    if (bufLen < 8) return false;

    // Locate TPKInfo
    size_t infoPayload = FindChunk(buf, bufLen, 8, 0xB3310000u);
    if (infoPayload == std::string::npos) {
        LOG_WARN("MinimapParser::ParseTPK: TPKInfo not found");
        return false;
    }
    uint32_t infoContainerSize = 0;
    std::memcpy(&infoContainerSize, buf + (infoPayload - 8) + 4, 4);
    const size_t infoEnd = infoPayload + infoContainerSize;

    // Locate TPKEntries inside TPKInfo
    size_t entriesPayload = FindChunk(buf, std::min(bufLen, infoEnd), infoPayload, 0x33310004u);
    if (entriesPayload == std::string::npos) {
        LOG_WARN("MinimapParser::ParseTPK: TPKEntries not found");
        return false;
    }

    // Parse first 124-byte TexInfoEntry
    constexpr size_t kEntrySize = 124;
    if (entriesPayload + kEntrySize > bufLen) {
        LOG_WARN("MinimapParser::ParseTPK: TPKEntries too short");
        return false;
    }
    const uint8_t* entry = buf + entriesPayload;
    char name[25] = {};
    std::memcpy(name, entry + 12, 24);
    tile.name = name;
    std::memcpy(&tile.nameHash, entry + 36, 4);
    HashResolver::Instance().RegisterHash(tile.nameHash, tile.name);

    // Locate TPKData → TPKDataRaw
    size_t dataPayload = FindChunk(buf, bufLen, 8, 0xB3320000u);
    if (dataPayload == std::string::npos) {
        LOG_WARN("MinimapParser::ParseTPK: TPKData not found");
        return false;
    }
    uint32_t dataContainerSize = 0;
    std::memcpy(&dataContainerSize, buf + (dataPayload - 8) + 4, 4);
    const size_t dataEnd = dataPayload + dataContainerSize;

    size_t rawPayload = FindChunk(buf, std::min(bufLen, dataEnd), dataPayload, 0x33320002u);
    if (rawPayload == std::string::npos) {
        LOG_WARN("MinimapParser::ParseTPK: TPKDataRaw not found");
        return false;
    }
    uint32_t rawSize = 0;
    std::memcpy(&rawSize, buf + (rawPayload - 8) + 4, 4);
    if (rawPayload + rawSize > bufLen) {
        LOG_WARN("MinimapParser::ParseTPK: TPKDataRaw overruns buffer");
        return false;
    }
    if (rawSize < kTilePixelBytes) {
        LOG_WARN("MinimapParser::ParseTPK: raw pixel data too small ({} < {})",
                 rawSize, kTilePixelBytes);
        return false;
    }
    tile.dxt3Data.assign(buf + rawPayload, buf + rawPayload + kTilePixelBytes);
    return true;
}

/*static*/ Result<MinimapFile> MinimapParser::Load(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        return Result<MinimapFile>::Err("MinimapParser: cannot open '" + path.string() + "'");

    const auto fileSize = static_cast<size_t>(in.tellg());
    in.seekg(0);
    std::vector<uint8_t> fileData(fileSize);
    if (!in.read(reinterpret_cast<char*>(fileData.data()), static_cast<std::streamsize>(fileSize)))
        return Result<MinimapFile>::Err("MinimapParser: read error on '" + path.string() + "'");

    MinimapFile mf;
    mf.path = path;

    size_t pos = 0;
    uint32_t tileIndex = 0;
    while (pos + 8 <= fileSize) {
        uint32_t chunkID = 0, chunkSize = 0;
        std::memcpy(&chunkID,   fileData.data() + pos,     4);
        std::memcpy(&chunkSize, fileData.data() + pos + 4, 4);

        if (chunkID != kChunkMiniMapTile) {
            LOG_WARN("MinimapParser: unexpected chunk 0x{:08X} at offset {}", chunkID, pos);
            pos += 8 + chunkSize;
            continue;
        }
        if (pos + 8 + chunkSize > fileSize)
            return Result<MinimapFile>::Err(
                "MinimapParser: chunk overruns file at offset " + std::to_string(pos));

        MinimapTile tile;
        tile.index           = tileIndex;
        tile.fileChunkOffset = static_cast<uint64_t>(pos);
        tile.fileChunkSize   = 8 + chunkSize;

        std::span<const uint8_t> payload(fileData.data() + pos + 8, chunkSize);
        auto decompResult = LZCDecompressor::Decompress(payload);
        if (!decompResult)
            return Result<MinimapFile>::Err(
                "MinimapParser: tile " + std::to_string(tileIndex) +
                " decompression failed: " + decompResult.error);

        if (!ParseTPK(decompResult.value, tile))
            return Result<MinimapFile>::Err(
                "MinimapParser: tile " + std::to_string(tileIndex) + " TPK parse failed");

        mf.tiles.push_back(std::move(tile));
        ++tileIndex;
        pos += 8 + chunkSize;
    }

    if (mf.tiles.empty())
        return Result<MinimapFile>::Err("MinimapParser: no tiles found in '" + path.string() + "'");

    ComputeGrid(static_cast<int>(mf.tiles.size()), mf.gridCols, mf.gridRows);
    LOG_INFO("MinimapParser: {} tiles ({}×{} grid) from '{}'",
             mf.tiles.size(), mf.gridCols, mf.gridRows, path.filename().string());
    return Result<MinimapFile>::Ok(std::move(mf));
}

} // namespace nfsmw
