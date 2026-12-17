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
    /// The box around kPartTriangles triangles that follow each other, in the
    /// vertices' units: half a map piece is often off the screen.
    struct SoftPart {
        int16_t centre[3];
        int16_t half[3];
    };
    static constexpr std::size_t kPartTriangles = 16;  // even, for strips
    struct SoftMesh {
        std::vector<SoftVertex> vertices;
        std::vector<uint16_t> indices;
        std::vector<SoftPart> parts;
        /// For each range of indices that is drawn: where it starts, and its
        /// first part. Ranges that are too short to bother have none.
        struct Range {
            uint32_t start, firstPart;
        };
        std::vector<Range> ranges;
        float origin[3] = {0.f, 0.f, 0.f};
        float posScale = 1.f;  ///< position = origin + q * posScale
        float uvScale = 1.f;   ///< uv = q * uvScale
        bool faded = false;    ///< a vertex has an alpha below 255

        std::size_t bytes() const {
            return vertices.size() * sizeof(SoftVertex) +
                   indices.size() * sizeof(uint16_t) +
                   parts.size() * sizeof(SoftPart) + ranges.size() * sizeof(Range);
        }
        /// The parts of the range that starts here, or null.
        const SoftPart* partsOf(std::size_t start) const {
            for (const Range& range : ranges) {
                if (range.start == start) return parts.data() + range.firstPart;
            }
            return nullptr;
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
