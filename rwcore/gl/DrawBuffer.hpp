#ifndef _LIBRW_DRAWBUFFER_HPP_
#define _LIBRW_DRAWBUFFER_HPP_

#include <gl/gl_core_3_3.h>

#include <cstdint>
#include <vector>

class GeometryBuffer;

/**
 * DrawBuffer stores VAO state
 */
class DrawBuffer {
    GLuint vao;
    GLenum facetype;
    GeometryBuffer* geometry = nullptr;

public:
    DrawBuffer();
    ~DrawBuffer();

    GLuint getVAOName() const {
        return vao;
    }

    void setFaceType(GLenum ft) {
        facetype = ft;
    }

    GLenum getFaceType() const {
        return facetype;
    }

    /**
     * Adds a Geometry Buffer to the Draw Buffer.
     */
    void addGeometry(GeometryBuffer* gbuff);

    /// The vertex buffer last added, for the software renderer.
    GeometryBuffer* getGeometry() const {
        return geometry;
    }

    /// CPU copy of the element buffer, for the software renderer.
    std::vector<uint32_t> indices;
};

#endif
