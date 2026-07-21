#pragma once
#include "ui/EditorContext.h"
#include <vector>
#include <cstdint>

namespace nfsmw {

/// Browse + edit car/gameplay attribute records decoded from attributes.bin.
/// Displays the full NtaD record table grouped by collection class, with
/// inline float editing. Edits are staged into AttribVault and written back
/// with "Save" (same .bak pattern as the FX Emitter panel).
class VaultPanel {
public:
    void DrawContents(EditorContext& ctx, float height);

private:
    char     filter_[64] = "";
    int      classFilter_ = 0;          ///< 0 = show all; index into classList_

    // Lazily built index of unique class hashes + resolved names
    struct ClassEntry { uint32_t hash; std::string name; };
    std::vector<ClassEntry> classList_;
    bool classListDirty_ = true;

    void RebuildClassList(EditorContext& ctx);
};

} // namespace nfsmw
