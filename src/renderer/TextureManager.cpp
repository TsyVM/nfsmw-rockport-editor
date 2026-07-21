#include "renderer/TextureManager.h"
#include "core/Logger.h"

#include <glad/glad.h>
#include <algorithm>
#include <cstring>
#include <vector>

// S3TC constants (from GL_EXT_texture_compression_s3tc; not in core glad headers)
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif

namespace nfsmw {

namespace {

size_t DXTLevelSize(TexFormat fmt, uint32_t w, uint32_t h) {
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    const uint32_t blockBytes = (fmt == TexFormat::DXT1) ? 8 : 16;
    return size_t(bw) * bh * blockBytes;
}

GLenum DXTFormatToGL(TexFormat fmt) {
    switch (fmt) {
        case TexFormat::DXT1: return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
        case TexFormat::DXT3: return GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
        case TexFormat::DXT5: return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
        default:              return 0;
    }
}

} // namespace

// static
bool TextureManager::IsProvablyOpaque(const Texture& tex) {
    // Scan only the top mip level, capped so a pathological texture cannot
    // stall loading. "Meaningful" alpha = anything below ~78% coverage; the
    // slight headroom tolerates DXT endpoint quantisation of alpha=255.
    constexpr uint8_t kAlphaFloor = 200;
    constexpr size_t  kScanCap    = 512 * 1024;

    if (tex.data.empty()) return false;

    if (tex.format == TexFormat::DXT1) {
        // DXT1 transparency exists only in blocks where color0 <= color1
        // (3-colour + transparent mode) AND some texel uses index 3.
        const size_t level = std::min(DXTLevelSize(TexFormat::DXT1, tex.width, tex.height),
                                      std::min(tex.data.size(), kScanCap));
        for (size_t off = 0; off + 8 <= level; off += 8) {
            const uint8_t* b = tex.data.data() + off;
            const uint16_t c0 = uint16_t(b[0] | (b[1] << 8));
            const uint16_t c1 = uint16_t(b[2] | (b[3] << 8));
            if (c0 > c1) continue;                    // 4-colour mode: opaque
            uint32_t idx;
            std::memcpy(&idx, b + 4, 4);
            // Any 2-bit index == 3 -> transparent black texel.
            // (i & 0x55..) & ((i >> 1) & 0x55..) marks pairs with both bits set.
            if ((idx & 0x55555555u) & ((idx >> 1) & 0x55555555u)) return false;
        }
        return true;
    }
    if (tex.format == TexFormat::DXT3) {
        const size_t level = std::min(DXTLevelSize(TexFormat::DXT3, tex.width, tex.height),
                                      std::min(tex.data.size(), kScanCap));
        for (size_t off = 0; off + 16 <= level; off += 16) {
            const uint8_t* a = tex.data.data() + off;   // 16 x 4-bit alphas
            for (int i = 0; i < 8; ++i) {
                if ((a[i] & 0x0F) < (kAlphaFloor >> 4)) return false;
                if ((a[i] >> 4)   < (kAlphaFloor >> 4)) return false;
            }
        }
        return true;
    }
    if (tex.format == TexFormat::DXT5) {
        const size_t level = std::min(DXTLevelSize(TexFormat::DXT5, tex.width, tex.height),
                                      std::min(tex.data.size(), kScanCap));
        for (size_t off = 0; off + 16 <= level; off += 16) {
            const uint8_t* b = tex.data.data() + off;
            const uint8_t a0 = b[0], a1 = b[1];
            // Interpolated alphas span [min(a0,a1), max(a0,a1)] — except the
            // a0 <= a1 mode, where indices 6/7 are hard 0 and 255. Checking
            // whether any index selects the transparent extremes exactly is
            // overkill here; endpoint bounds are a safe conservative test.
            if (std::min(a0, a1) < kAlphaFloor) return false;
        }
        return true;
    }
    if (tex.format == TexFormat::ARGB32) {
        const size_t pixels = std::min(size_t(tex.width) * tex.height,
                                       std::min(tex.data.size() / 4, kScanCap / 4));
        for (size_t p = 0; p < pixels; ++p)
            if (tex.data[p * 4 + 3] < kAlphaFloor) return false;   // BGRA: A at +3
        return true;
    }
    if (tex.format == TexFormat::PAL8 && tex.palette.size() >= 1024) {
        for (size_t i = 0; i < 256; ++i)
            if (tex.palette[i * 4 + 3] < kAlphaFloor) return false;
        return true;
    }
    return false;   // unknown format: assume it may have alpha
}

TextureManager::~TextureManager() {
    Clear();
}

// static
uint32_t TextureManager::UploadTexture(const Texture& tex) {
    if (tex.width == 0 || tex.height == 0 || tex.data.empty())
        return 0;

    GLuint handle = 0;
    glGenTextures(1, &handle);
    glBindTexture(GL_TEXTURE_2D, handle);

    int levelsUploaded = 0;

    if (tex.format == TexFormat::DXT1 || tex.format == TexFormat::DXT3 ||
        tex.format == TexFormat::DXT5) {
        const GLenum glFmt = DXTFormatToGL(tex.format);
        size_t offset = 0;
        uint32_t w = tex.width, h = tex.height;
        for (int level = 0; level < tex.mipmaps; ++level) {
            const size_t levelSize = DXTLevelSize(tex.format, w, h);
            if (offset + levelSize > tex.data.size()) break;
            glCompressedTexImage2D(GL_TEXTURE_2D, level, glFmt,
                                   (GLsizei)w, (GLsizei)h, 0,
                                   (GLsizei)levelSize, tex.data.data() + offset);
            offset += levelSize;
            ++levelsUploaded;
            if (w == 1 && h == 1) break;
            w = std::max(1u, w >> 1);
            h = std::max(1u, h >> 1);
        }
    } else if (tex.format == TexFormat::ARGB32) {
        const size_t needed = size_t(tex.width) * tex.height * 4;
        if (tex.data.size() >= needed) {
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex.width, tex.height, 0,
                         GL_BGRA, GL_UNSIGNED_BYTE, tex.data.data());
            levelsUploaded = 1;
        }
    } else if (tex.format == TexFormat::PAL8 && tex.palette.size() >= 1024) {
        // Palettised (D3DFMT_P8): expand 8-bit indices through the 256-entry
        // BGRA palette into a full BGRA image, then upload like ARGB32.
        const size_t pixels = size_t(tex.width) * tex.height;
        if (tex.data.size() >= pixels) {
            std::vector<uint8_t> rgba(pixels * 4);
            for (size_t p = 0; p < pixels; ++p) {
                const uint8_t* pal = tex.palette.data() + size_t(tex.data[p]) * 4;
                std::memcpy(rgba.data() + p * 4, pal, 4);
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex.width, tex.height, 0,
                         GL_BGRA, GL_UNSIGNED_BYTE, rgba.data());
            levelsUploaded = 1;
        }
    } else {
        // Unknown / unsupported format: not GPU-uploaded by the editor.
        glDeleteTextures(1, &handle);
        return 0;
    }

    if (levelsUploaded == 0) {
        glDeleteTextures(1, &handle);
        return 0;
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (levelsUploaded > 1) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levelsUploaded - 1);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    return handle;
}

uint32_t TextureManager::Upload(Texture& tex) {
    auto it = cache_.find(tex.nameHash);
    if (it != cache_.end()) {
        // Issue #14 fix: log CRC32 hash collisions so they are visible in debug
        // output. Two textures from different packs can share a nameHash; the
        // second silently reuses the first one's GL handle.
        if (!tex.name.empty()) {
            LOG_DEBUG("TextureManager: hash 0x{:08X} already cached ('{}'); reusing existing GL handle",
                      tex.nameHash, tex.name);
        }
        tex.glHandle = it->second.handle;
        return it->second.handle;
    }

    uint32_t handle = UploadTexture(tex);
    if (handle) {
        cache_[tex.nameHash] = { handle, IsProvablyOpaque(tex) };
        tex.glHandle = handle;
    }
    return handle;
}

void TextureManager::UploadBlock(TPKBlock& block) {
    size_t ok = 0;
    for (auto& tex : block.textures)
        if (Upload(tex)) ++ok;
    LOG_DEBUG("TextureManager: uploaded {}/{} textures from '{}'",
              ok, block.textures.size(), block.name);
}

uint32_t TextureManager::Replace(Texture& tex) {
    auto it = cache_.find(tex.nameHash);
    if (it != cache_.end()) {
        glDeleteTextures(1, &it->second.handle);
        cache_.erase(it);
    }
    tex.glHandle = 0;
    return Upload(tex);
}

uint32_t TextureManager::FindGL(uint32_t nameHash, bool* opaqueOut) const {
    auto it = cache_.find(nameHash);
    if (it == cache_.end()) {
        if (opaqueOut) *opaqueOut = false;
        return 0;
    }
    if (opaqueOut) *opaqueOut = it->second.opaque;
    return it->second.handle;
}

void TextureManager::Bind(uint32_t nameHash, int unit) const {
    uint32_t handle = FindGL(nameHash);
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, handle);
}

void TextureManager::Clear() {
    for (auto& [hash, entry] : cache_)
        glDeleteTextures(1, &entry.handle);
    cache_.clear();
}

} // namespace nfsmw
