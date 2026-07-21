#include "renderer/Grid.h"
#include "renderer/ShaderProgram.h"
#include "core/Logger.h"

#include <glad/glad.h>

namespace nfsmw {

Grid::~Grid() {
    if (vao_) { glDeleteVertexArrays(1, &vao_); glDeleteBuffers(1, &vbo_); }
}

void Grid::Init() {
    if (initialised_) return;

    // Large quad on the XY plane (two triangles), recentred in the shader.
    const float S = 60000.0f;
    float verts[] = {
        -S, -S, 0,   S, -S, 0,   S,  S, 0,
        -S, -S, 0,   S,  S, 0,  -S,  S, 0,
    };
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 12, nullptr);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
    initialised_ = true;
}

void Grid::Render(const ShaderProgram& shader, const glm::mat4& view,
                  const glm::mat4& proj, const glm::vec3& camPos,
                  const glm::vec3& lineColor) {
    if (!initialised_ || !shader.Valid()) return;
    shader.Bind();
    shader.SetMat4("uView", view);
    shader.SetMat4("uProj", proj);
    shader.SetVec3("uCamPos", camPos);
    shader.SetVec3("uLineColor", lineColor);
    shader.SetFloat("uSpacing", spacing_);
    glDepthMask(GL_FALSE);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
}

} // namespace nfsmw
