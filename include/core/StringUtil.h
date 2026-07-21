#pragma once

// Issue #20: ContainsCI() was previously defined identically (and separately)
// in AssetLibraryPanel.cpp, OutlinerPanel.cpp, and TextureBrowserPanel.cpp.
// Consolidated here so all three (and any future callers) share one
// implementation.

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

namespace nfsmw {

/// Case-insensitive substring search. An empty/null `needle` matches anything.
inline bool ContainsCI(const std::string& haystack, const char* needle) {
    if (!needle || !needle[0]) return true;
    auto it = std::search(haystack.begin(), haystack.end(),
                          needle, needle + std::strlen(needle),
                          [](char a, char b) {
                              return std::tolower((unsigned char)a) ==
                                     std::tolower((unsigned char)b);
                          });
    return it != haystack.end();
}

} // namespace nfsmw
