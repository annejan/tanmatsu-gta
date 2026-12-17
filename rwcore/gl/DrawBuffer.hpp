#ifndef _LIBRW_DRAWBUFFER_HPP_
#define _LIBRW_DRAWBUFFER_HPP_

#include <gl/SoftInUse.hpp>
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

    /// A compact CPU copy of a world mesh, for the software renderer:
    /// position and texture coordinates as int16 scaled per mesh, the
    /// prelit colour, and 16-bit indices (DFF meshes have fewer than 65536
    /// vertices). Empty for buffers that are not world meshes.
    struct SoftVertex {
        int16_t x, y, z;
        int16_t u, v;
        uint8_t r, g, b, a;
    };
    struct SoftMesh {
        std::vector<SoftVertex> vertices;
        std::vector<uint16_t> indices;
        float origin[3] = {0.f, 0.f, 0.f};
        float posScale = 1.f;  ///< position = origin + q * posScale
        float uvScale = 1.f;   ///< uv = q * uvScale

        std::size_t bytes() const {
            return vertices.size() * sizeof(SoftVertex) +
                   indices.size() * sizeof(uint16_t);
        }
        /// Bytes held by all live soft meshes (for the memory log).
        static std::size_t& total() {
            static std::size_t n = 0;
            return n;
        }
        SoftMesh() = default;
        SoftMesh(const SoftMesh&) = delete;
        SoftMesh& operator=(const SoftMesh&) = delete;
        ~SoftMesh() {
            SoftInUse::wait();
            total() -= bytes();
        }
    };
    SoftMesh soft;
};

#endif
