#pragma once
#include "Common.h"
#include "editor/Scene.h"
#include <filesystem>

namespace nfsmw {

/// JSON project files (.nfsproj): remembers which track + sections were open
/// and any unsaved transform edits, so a session can be resumed without
/// touching the game files.
class ProjectFile {
public:
    static constexpr int kVersion = 2;

    /// Serialise the current session.
    static Result<void> Save(const Scene& scene, const std::filesystem::path& path);

    /// Restore a session: loads the master file and sections listed in the
    /// project, then re-applies recorded edits.
    static Result<void> Load(Scene& scene, const std::filesystem::path& path);
};

} // namespace nfsmw
