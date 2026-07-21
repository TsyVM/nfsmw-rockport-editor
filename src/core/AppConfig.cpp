#include "core/AppConfig.h"
#include "core/Logger.h"
#include <fstream>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nfsmw {

namespace fs = std::filesystem;

namespace {

/// Directory of the running executable (so the config sits next to it rather
/// than in whatever happens to be the working directory). Falls back to cwd.
fs::path ExeDir() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
        return fs::path(buf).parent_path();
#endif
    std::error_code ec;
    return fs::current_path(ec);
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

} // namespace

fs::path AppConfig::ConfigPath() {
    return ExeDir() / "mapeditor_config.txt";
}

AppConfig AppConfig::Load() {
    AppConfig cfg;
    std::ifstream in(ConfigPath());
    if (!in) return cfg;

    std::string line;
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));
        if (key == "lastInstallDir" && !val.empty())
            cfg.lastInstallDir_ = fs::path(val);
        else if (key == "theme" && !val.empty())
            cfg.themeName_ = val;
    }
    return cfg;
}

void AppConfig::Save() const {
    std::ofstream out(ConfigPath(), std::ios::trunc);
    if (!out) {
        LOG_WARN("AppConfig: could not write {}", ConfigPath().string());
        return;
    }
    out << "# Rockport Editor settings\n";
    if (!lastInstallDir_.empty())
        out << "lastInstallDir=" << lastInstallDir_.string() << "\n";
    if (!themeName_.empty())
        out << "theme=" << themeName_ << "\n";
}

} // namespace nfsmw
