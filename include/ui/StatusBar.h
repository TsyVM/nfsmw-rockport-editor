#pragma once
#include "ui/EditorContext.h"

namespace nfsmw {

/// Bottom status strip: open file, selection, dirty count, last message.
class StatusBar {
public:
    void Draw(EditorContext& ctx);
};

} // namespace nfsmw
