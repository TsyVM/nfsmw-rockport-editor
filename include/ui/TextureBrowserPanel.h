#pragma once
#include "ui/EditorContext.h"
#include <vector>
#include <string>

namespace nfsmw {

/// Texture management: browse every texture loaded from the stream sections
/// and the GLOBAL packs, search by name, preview on the GPU, inspect format /
/// resolution / source pack.
class TextureBrowserPanel {
public:
    void DrawContents(EditorContext& ctx, float height);

private:
    struct Entry {
        uint32_t    hash   = 0;
        std::string name;
        std::string source;       ///< pack name / section
        uint16_t    width  = 0;
        uint16_t    height = 0;
        uint8_t     mips   = 1;
        const char* format = "?";
        TPKBlock*   pack   = nullptr;   ///< owning pack (stable while loaded)
        size_t      index  = 0;         ///< texture index within the pack
    };

    std::vector<Entry> entries_;
    size_t   cachedCount_ = SIZE_MAX;
    char     filter_[64] = {};
    uint32_t selectedHash_ = 0;

    void RebuildCache(EditorContext& ctx);
};

} // namespace nfsmw
