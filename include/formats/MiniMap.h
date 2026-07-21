#pragma once
// formats/MiniMap.h — parser for MINI_MAP.BIN (tiled overhead-map texture).
//
// On-disk layout:
//   File = N contiguous chunks, each:
//     [+0]  uint32  chunkID   = 0x0003A100
//     [+4]  uint32  chunkSize (payload bytes, excl. header)
//     [+8]  <chunkSize bytes>  JDLZ-compressed TPK block
//
//   Each JDLZ payload decompresses to a 0xB3300000 TPK containing exactly
//   one 128×128 DXT3 texture entry.  Grid layout (retail Rockport):
//     gridCols=8, gridRows=8 → 64 tiles, composited 1024×1024 px.
//
#include "Common.h"
#include "core/LZCDecompressor.h"
#include <filesystem>
#include <string>
#include <vector>
#include <cstdint>

namespace nfsmw {

constexpr uint32_t kChunkMiniMapTile = 0x0003A100u;
constexpr uint32_t kTileWidth        = 128u;
constexpr uint32_t kTileHeight       = 128u;
// DXT3 = 1 byte/pixel (16B per 4×4 block)
constexpr uint32_t kTilePixelBytes   = kTileWidth * kTileHeight;

struct MinimapTile {
    std::string          name;          ///< e.g. "MINI_MAP_CHOP0"
    uint32_t             nameHash = 0;
    uint32_t             index    = 0;  ///< 0-based within file
    std::vector<uint8_t> dxt3Data;      ///< raw DXT3 pixels (kTilePixelBytes bytes)
    uint64_t             fileChunkOffset = 0; ///< byte offset of the 0x0003A100 header
    uint32_t             fileChunkSize   = 0; ///< header + compressed payload
};

struct MinimapFile {
    std::filesystem::path    path;
    std::vector<MinimapTile> tiles;
    int gridCols = 0;
    int gridRows = 0;

    uint32_t TileCount()  const { return static_cast<uint32_t>(tiles.size()); }
    uint32_t CompositeW() const { return static_cast<uint32_t>(gridCols) * kTileWidth;  }
    uint32_t CompositeH() const { return static_cast<uint32_t>(gridRows) * kTileHeight; }
};

class MinimapParser {
public:
    /// Load and decompress MINI_MAP.BIN; populates dxt3Data for each tile.
    static Result<MinimapFile> Load(const std::filesystem::path& path);

    /// Walk a chunk stream to find `targetID`; returns payload start offset
    /// or std::string::npos on failure.
    static size_t FindChunk(const uint8_t* buf, size_t bufLen,
                            size_t offset, uint32_t targetID);

private:
    static bool ParseTPK(const std::vector<uint8_t>& decompressed,
                         MinimapTile& tile);
    static void ComputeGrid(int n, int& cols, int& rows);
};

} // namespace nfsmw
