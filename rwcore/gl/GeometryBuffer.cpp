#include "gl/GeometryBuffer.hpp"

GeometryBuffer::~GeometryBuffer() {
    if (vbo != 0) {
        glDeleteBuffers(1, &vbo);
    }
}

void GeometryBuffer::uploadVertices(GLsizei num, GLsizeiptr size,
                                    const GLvoid* mem) {
    if (vbo == 0) {
        glGenBuffers(1, &vbo);
    }
    this->num = num;
    const auto* bytes = static_cast<const uint8_t*>(mem);
    cpuData.assign(bytes, bytes + size);
    cpuStride = num > 0 ? static_cast<std::size_t>(size) / num : 0;
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, size, mem, GL_STATIC_DRAW);
}
