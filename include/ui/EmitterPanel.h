#pragma once
#include "ui/EditorContext.h"
#include <string>

namespace nfsmw {

/// Browse + edit the FX emitter definitions decoded from attributes.bin
/// (colours, sizes, particle counts, life, flare params, …). Edits are staged
/// into the EmitterVault's working bytes and written back with "Save".
class EmitterPanel {
public:
    void DrawContents(EditorContext& ctx, float height);

    /// Select the emitter whose model hash matches (used by the "edit this
    /// emitter's FX" link from a placed AFX_*_EMITTER in the Properties panel).
    void SelectByHash(uint32_t nameHash) { pendingSelectHash_ = nameHash; }

private:
    int          selected_ = -1;          ///< index into EmitterVault::Emitters()
    char         filter_[64] = "";
    int          familyFilter_ = -1;      ///< -1 = all FxFamily
    uint32_t     pendingSelectHash_ = 0;  ///< deferred select request
};

} // namespace nfsmw
