#pragma once
#include "Common.h"
#include <vector>
#include <span>

namespace nfsmw {

/// EA Black Box JDLZ decompressor.
///
/// NFSMW (PC) compresses some files (e.g. GLOBAL/GlobalB.lzc) with JDLZ,
/// a byte-oriented LZ77 variant with two interleaved flag streams.
///
/// Verified against retail data: GLOBAL/GlobalB.lzc (1,520,744 bytes)
/// decompresses to exactly 2,803,648 bytes of valid chunk data.
///
/// Header layout (16 bytes):
///   [0]  magic 'JDLZ'
///   [4]  u8 version (0x02)
///   [5]  u8 header size (0x10)
///   [6]  u16 reserved
///   [8]  u32 decompressed size
///   [12] u32 compressed size (== file size)
class LZCDecompressor {
public:
    /// Check whether the given buffer starts with a known compression magic.
    static bool IsCompressed(std::span<const uint8_t> data);

    /// Decompress a JDLZ buffer (including its 16-byte header).
    static Result<std::vector<uint8_t>> Decompress(std::span<const uint8_t> data);

    /// Compress a raw buffer into a JDLZ file (16-byte header + token stream),
    /// byte-compatible with DecompressJDLZ above. Greedy LZ77 over the JDLZ
    /// near/far reference encoding. The result always round-trips:
    /// Decompress(Compress(x)) == x. Use to re-pack edited .lzc assets
    /// (e.g. GLOBAL/GlobalB.lzc) the game can stream.
    static Result<std::vector<uint8_t>> Compress(std::span<const uint8_t> data);

private:
    static Result<std::vector<uint8_t>> DecompressJDLZ(std::span<const uint8_t> data);
};

} // namespace nfsmw
