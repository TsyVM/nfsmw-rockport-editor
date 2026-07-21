#pragma once
#include "ui/EditorContext.h"
#include <vector>
#include <string>

namespace nfsmw {

/// Browsable library of every unique model loaded from the track, in the
/// spirit of AAA editor asset browsers: search by name, see triangle cost
/// and how many placements use each model, jump to one in the viewport.
class AssetLibraryPanel {
public:
    void DrawContents(EditorContext& ctx, float height);

private:
    struct Entry {
        uint32_t    hash      = 0;
        std::string name;
        size_t      tris      = 0;
        size_t      meshes    = 0;
        size_t      uses      = 0;          ///< placements (geometry + scenery)
        ObjectID    firstUse  = kInvalidID; ///< entity to select / frame
    };

    std::vector<Entry> entries_;
    size_t  cachedEntityCount_ = SIZE_MAX;  ///< rebuild trigger
    char    filter_[64] = {};

    // Issue #19: cache of pointers into entries_ matching `filter_`,
    // rebuilt only when the filter text or entries_ change, instead of
    // every single frame.
    std::vector<const Entry*> filtered_;
    std::string lastFilter_;
    bool filterDirty_ = true;

    void RebuildCache(EditorContext& ctx);
};

} // namespace nfsmw
