#pragma once
#include <filesystem>
#include <string>

namespace nfsmw {

/// Tiny persisted editor settings, stored as a flat `key=value` text file
/// beside the executable (matching the game's own editor_config.txt habit).
/// Currently just remembers the last opened install directory so the editor
/// can offer to reopen it on the next launch.
class AppConfig {
public:
    /// Load from the default config path; missing file = empty config.
    static AppConfig Load();
    /// Write current values to the default config path (best-effort).
    void Save() const;

    const std::filesystem::path& LastInstallDir() const { return lastInstallDir_; }
    void SetLastInstallDir(std::filesystem::path p) { lastInstallDir_ = std::move(p); }

    const std::string& ThemeName() const { return themeName_; }
    void SetThemeName(std::string name) { themeName_ = std::move(name); }

    /// Path of the config file (beside the running executable when resolvable).
    static std::filesystem::path ConfigPath();

private:
    std::filesystem::path lastInstallDir_;
    std::string           themeName_;
};

} // namespace nfsmw
