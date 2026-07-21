#pragma once
#include "ui/EditorContext.h"

namespace nfsmw {

class MenuBar {
public:
    void Draw(EditorContext& ctx);

private:
    bool showAbout_ = false;
};

} // namespace nfsmw
