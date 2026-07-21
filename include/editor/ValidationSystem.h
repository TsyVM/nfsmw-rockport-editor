#pragma once
#include "Common.h"
#include "editor/Scene.h"
#include <vector>
#include <string>

namespace nfsmw {

enum class IssueSeverity : uint8_t { Info, Warning, Error };

inline const char* IssueSeverityName(IssueSeverity s) {
    switch (s) {
        case IssueSeverity::Info:    return "Info";
        case IssueSeverity::Warning: return "Warning";
        case IssueSeverity::Error:   return "Error";
    }
    return "?";
}

struct ValidationIssue {
    IssueSeverity severity = IssueSeverity::Info;
    ObjectID      entity   = kInvalidID;  ///< kInvalidID = scene-level issue
    std::string   message;
};

/// Static analysis over the loaded scene: catches edits that would break the
/// game (NaN matrices, absurd scales, out-of-world positions) and reports
/// parser diagnostics (index overruns, dangling scenery info references).
class ValidationSystem {
public:
    /// World extents considered sane for MW2005 Rockport.
    static constexpr float kWorldLimit = 30000.0f;
    static constexpr float kMinScale   = 0.001f;
    static constexpr float kMaxScale   = 1000.0f;
    /// Distance a scenery instance can move before its (unrebuilt) section
    /// visibility-tree node is likely to cull it wrongly in-game (C6.3).
    static constexpr float kCullTreeSafeMove = 60.0f;

    static std::vector<ValidationIssue> Validate(const Scene& scene);

    /// True if no Error-severity issues exist (Warnings allowed).
    static bool IsExportSafe(const std::vector<ValidationIssue>& issues) {
        for (const auto& i : issues)
            if (i.severity == IssueSeverity::Error) return false;
        return true;
    }
};

} // namespace nfsmw
