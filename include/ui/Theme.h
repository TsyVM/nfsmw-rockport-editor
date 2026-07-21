#pragma once

namespace nfsmw {
namespace Theme {

/// Called once after VanGUI context creation, before the first frame.
/// Loads the editor font and applies the last-saved theme from AppConfig
/// (falls back to Rockport Dark). dpiScale from glfwGetWindowContentScale.
void Init(float dpiScale);

/// Apply a named theme by canonical name. "rockport_dark" applies the
/// editor's custom dark-blue preset. Any other name is forwarded to
/// VanGui::LoadTheme (built-ins: "dark", "light", "classic", "dracula",
/// "nord", "monokai", "gruvbox_dark"). Safe to call any time after Init.
void Apply(const char* name);

/// Apply the named theme and persist the choice to AppConfig.
void SetAndPersist(const char* name);

/// Canonical name of the currently applied theme.
const char* Current();

} // namespace Theme
} // namespace nfsmw
