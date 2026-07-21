#include "formats/TrafficPath.h"
#include "core/Logger.h"
#include <cstring>
#include <cmath>

namespace nfsmw {

Result<TrafficPath> TrafficPathParser::Parse(std::span<const uint8_t> payload,
                                             uint64_t absOffset,
                                             const AABB& worldBounds) {
    TrafficPath path;
    path.raw.assign(payload.begin(), payload.end());
    path.fileOffset = absOffset;

    if (!worldBounds.Valid())
        return Result<TrafficPath>::Ok(std::move(path));

    const size_t n = payload.size();
    for (size_t off = 0; off + 12 <= n; off += 4) {
        float v[3];
        std::memcpy(v, payload.data() + off, 12);
        bool ok = true;
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(v[i])) { ok = false; break; }
        if (!ok) continue;

        glm::vec3 p{ v[0], v[1], v[2] };
        if (p.x < worldBounds.min.x || p.x > worldBounds.max.x ||
            p.y < worldBounds.min.y || p.y > worldBounds.max.y ||
            p.z < worldBounds.min.z || p.z > worldBounds.max.z)
            continue;
        if (glm::length(p) < 1.0f) continue;

        path.nodes.push_back({ p, absOffset + off });
        off += 12;
    }

    LOG_DEBUG("TrafficPath: {} bytes preserved, {} candidate nodes",
              path.raw.size(), path.nodes.size());
    return Result<TrafficPath>::Ok(std::move(path));
}

} // namespace nfsmw
