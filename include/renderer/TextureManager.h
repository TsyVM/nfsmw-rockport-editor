#pragma once
#include "Common.h"
#include "formats/TPKBlock.h"
#include <unordered_map>

namespace nfsmw {

/// Manages OpenGL texture objects. Uploads DXT/ARGB data, caches by hash.
class TextureManager {
public:
    TextureManager()  = default;
    ~TextureManager();

    /// Upload a Texture's data to OpenGL. Returns GL handle (0 on failure).
    uint32_t Upload(Texture& tex);

    /// Upload all textures in a TPKBlock.
    void UploadBlock(TPKBlock& block);

    /// Replace an existing GPU texture with new pixel data (hot-swap).
    uint32_t Replace(Texture& tex);

    /// Find a GL handle by Joaat hash. Returns 0 if not found.
    /// If `opaqueOut` is non-null it receives true when the texture's pixel
    /// data provably contains no meaningful transparency (scanned at upload).
    /// Renderers use this to skip the cutout alpha-test for opaque surfaces
    /// (road/terrain textures store baked occlusion in alpha, NOT coverage —
    /// alpha-testing them discards the whole surface).
    uint32_t FindGL(uint32_t nameHash, bool* opaqueOut = nullptr) const;

    /// Bind a texture to a texture unit (0-based).
    void Bind(uint32_t nameHash, int unit = 0) const;

    /// Release all GL textures.
    void Clear();

    size_t Count() const { return cache_.size(); }

private:
    struct CacheEntry {
        uint32_t handle = 0;
        bool     opaque = false;  ///< pixel data has no meaningful alpha
    };
    std::unordered_map<uint32_t, CacheEntry> cache_;  ///< nameHash → entry

    static uint32_t UploadTexture(const Texture& tex);

    /// Scan the texture's top mip level for real transparency. Returns true
    /// when the data provably has none (DXT1 without punch-through blocks,
    /// DXT3/DXT5/ARGB with all alphas near 255, PAL8 with an opaque palette).
    static bool IsProvablyOpaque(const Texture& tex);
};

} // namespace nfsmw
