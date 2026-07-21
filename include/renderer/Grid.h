#pragma once
#include "Common.h"

namespace nfsmw {

class ShaderProgram;

/// Infinite-feeling reference grid rendered on the XY plane (Z = 0, game
/// ground plane). Uses screen-space derivative fading to avoid aliasing.
/// The GLSL program is owned by the ShaderLibrary and passed into Render().
class Grid {
public:
    Grid() = default;
    ~Grid();

    /// Create the ground-plane VAO/VBO (no shader — that comes from the library).
    void Init();
    void Render(const ShaderProgram& shader, const glm::mat4& view,
                const glm::mat4& proj, const glm::vec3& camPos,
                const glm::vec3& lineColor = glm::vec3(0.5f, 0.5f, 0.58f));
    void SetSpacing(float spacing) { spacing_ = spacing; }

private:
    uint32_t vao_ = 0;
    uint32_t vbo_ = 0;
    float    spacing_ = 10.0f;
    bool     initialised_ = false;
};

} // namespace nfsmw
