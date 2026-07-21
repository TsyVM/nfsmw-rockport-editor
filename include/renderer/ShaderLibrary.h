#pragma once
#include "Common.h"
#include "renderer/ShaderProgram.h"
#include <string>
#include <string_view>
#include <filesystem>
#include <unordered_map>

namespace nfsmw {

/// Named registry of the editor's GLSL programs.
///
/// Each program is loaded from an editable file under `<baseDir>/assets/shaders/`
/// when present (so the shaders are a real, moddable, hot-reloadable library),
/// and falls back to a compact embedded source otherwise — the editor therefore
/// always renders even if the shader assets are missing. Press F5 in the
/// viewport to reload every program from disk after editing.
class ShaderLibrary {
public:
    /// Build all built-in programs. `baseDir` is the directory that contains
    /// `assets/shaders/` (normally the executable directory).
    Result<void> Init(const std::filesystem::path& baseDir);

    /// Rebuild every program from disk (or embedded fallback). A program that
    /// fails to recompile keeps its previous working version. Returns the number
    /// of programs that compiled successfully.
    int ReloadAll();

    /// Look up a program by name ("world","sky","grid","wire","prefilter",
    /// "blur","composite"). Returns an inert invalid program if unknown.
    const ShaderProgram& Get(std::string_view name) const;

    /// Write the embedded default sources to `<baseDir>/assets/shaders/` so a
    /// user without the asset files can start editing them. Best-effort.
    Result<void> ExportDefaults() const;

    const std::filesystem::path& ShaderDir() const { return shaderDir_; }

    /// Destroy every program (call while the GL context is still current).
    void Clear() { programs_.clear(); }

private:
    std::filesystem::path shaderDir_;
    std::unordered_map<std::string, ShaderProgram> programs_;

    /// Build one named program from files (preferred) or embedded fallback.
    bool BuildProgram(const char* name, const char* vsFile, const char* fsFile,
                      const char* vsFallback, const char* fsFallback);
};

} // namespace nfsmw
