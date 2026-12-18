#ifndef _RWENGINE_SOFTRENDERER_HPP_
#define _RWENGINE_SOFTRENDERER_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "render/OpenGLRenderer.hpp"
#include "render/SoftRasterizer.hpp"

class DrawBuffer;
class TextureData;

/**
 * Draws OpenRW's world render list on the CPU with soft::Rasterizer.
 *
 * It reads the CPU copies that rwcore keeps of vertices (GeometryBuffer),
 * indices (DrawBuffer) and texels (TextureData), and lights each vertex
 * like OpenRW's world shader: (vertex colour + ambient * ambient factor)
 * * material colour, with linear fog by distance from the camera.
 */
class SoftRenderer {
public:
    SoftRenderer(int width, int height);
    ~SoftRenderer();
    SoftRenderer(const SoftRenderer&) = delete;
    SoftRenderer& operator=(const SoftRenderer&) = delete;

    /// All that a picture of the world is drawn from: the opaque objects, the
    /// water, the blended objects. Meshes and textures stay where they are.
    /// A place in the order of drawing.
    struct Turn {
        uint32_t index;    ///< in World::list
        uint32_t indices;  ///< its DrawParameters::count
    };
    struct World {
        Renderer::SceneUniformData scene{};
        glm::vec3 skyTop{0.f}, skyBottom{0.f};
        std::vector<Renderer::RenderInstruction> list;
        std::vector<Turn> order;  ///< of the list, which is not sorted
        std::size_t opaque = 0;   ///< the first so many of the order
        const float* waterHeights = nullptr;
        const uint8_t* waterTiles = nullptr;
        const TextureData* waterTexture = nullptr;
        uint64_t listUs = 0;  ///< building and sorting the list
        /// The part of the height, at the top and at the bottom, that black
        /// bars will cover.
        float bars = 0.f;
    };
    /// The world to draw next. The one before may still be drawn.
    void queue(World&& world);
    /// False too when a mesh or texture has gone since queue(): queue again.
    bool queued() const {
        return hasNext;
    }
    /// Draw the queued world on the second core, or with one core at once.
    /// Until finish() nothing else may be drawn. Meshes and textures wait
    /// for it by themselves before they go (SoftInUse).
    void start();
    /// Returns when the started world is drawn. Without one it draws the
    /// queued world, on all cores.
    void finish();

    void beginFrame(const Renderer::SceneUniformData& scene,
                    const glm::vec3& skyTop, const glm::vec3& skyBottom);

    /// The sea and the canals, from OpenRW's 128x128 water table: one flat
    /// quad per tile within fog range. The GL water pass comes first and has
    /// no depth. Here it comes after the opaque objects, behind everything,
    /// so it only fills the pixels that are still empty: the same picture.
    void drawWater(const float* heights, const uint8_t* tiles,
                   const TextureData* texture);

    /// World::list in this order. The vertices of different parts of it are
    /// worked out on all cores, then the pixels.
    void drawList(const Turn* first, const Turn* end);

    /// 2D on top of the frame, in window pixels (x right, y down), scaled
    /// to the raster. Colour 0..1, times the texture (or its alpha only).
    void setWindowSize(int width, int height) {
        windowW = width > 0 ? width : rasterizer.width();
        windowH = height > 0 ? height : rasterizer.height();
    }
    void quad2D(float x0, float y0, float x1, float y1, float u0, float v0,
                float u1, float v1, const TextureData* texture,
                const glm::vec4& colour, bool blend, bool alphaOnly = false);

    /// A quad of size x size window pixels around centre, turned by angle
    /// (radians), with the whole texture on it.
    void quadRotated2D(const glm::vec2& centre, float size, float angle,
                       const TextureData* texture, const glm::vec4& colour);

    /// The CPU copy of a texture as a soft::Texture; false when it has none.
    static bool toSoftTexture(const TextureData* td, soft::Texture& out);

    int windowWidth() const {
        return windowW ? windowW : rasterizer.width();
    }
    int windowHeight() const {
        return windowH ? windowH : rasterizer.height();
    }

    soft::Rasterizer& raster() {
        return rasterizer;
    }

    struct Stats {
        uint64_t draws = 0;
        uint64_t trianglesIn = 0;    ///< before culling and clipping
        uint64_t trianglesDrawn = 0; ///< handed to the rasterizer
        uint64_t hidden = 0;         ///< draws left out: behind others
        uint64_t parts = 0;          ///< groups of triangles looked at
        uint64_t partsLeftOut = 0;   ///< outside of the screen, or behind others
        uint64_t listUs = 0;         ///< building and sorting the list
    };
    /// Counts for the last frame (reset by beginFrame).
    Stats stats;

private:
    void drawWorld();
    void join();
    /// Before something that a world may use goes away.
    void release();
    World world, next;
    uint32_t number = 0, nextNumber = 0;  ///< of SoftInUse::lastQueued()
    bool hasNext = false;    ///< next is to be drawn
    bool isStarted = false;  ///< the second core draws world
    bool isDrawn = false;    ///< world was started and is done, before finish()

    int windowW = 0, windowH = 0;
    /// A vertex of the mesh that is being drawn: its place on the screen. The
    /// rest of it waits until a triangle with it has a pixel.
    struct Placed {
        soft::Point screen;  ///< not with kNear
        /// Its number in the mesh, from bit 16 on the planes that it lies
        /// outside of, and from bit 22 on the number of the draw.
        uint32_t key;
    };
    /// What one core needs to turn meshes into triangles.
    enum : uint32_t { kIn = 0, kRight = 1, kLeft = 2, kTop = 4, kBottom = 8, kFar = 16, kNear = 32 };
    struct Worker {
        soft::Batch* out = nullptr;
        Stats stats;
        uint32_t drawNumber = 0;  ///< 1 to 1023, for Placed::key
    };

    struct ClipVertex {
        glm::vec4 clip;
        glm::vec2 uv;
        glm::vec4 colour;  ///< 0..255
        float fog;
    };

    /// The last vertices, by the low bits of their number. Triangles that share
    /// one mostly follow each other.
    struct VertexCache {
        static constexpr uint32_t kSize = 512;
        Placed placed[kSize];
        uint16_t inBatch[kSize];  ///< where the batch has it, or kNotYet
    };
    static constexpr uint16_t kNotYet = 0xFFFF;
    static VertexCache vertexCache[2];

    void draw(Worker& worker, const glm::mat4& model, DrawBuffer* dbuff,
              const Renderer::DrawParameters& p) const;
    void drawParts();
    bool hidden(const Renderer::RenderInstruction& ri) const;
    template <class Out>
    void triangle(Out& out, Stats& stats, const ClipVertex& a,
                  const ClipVertex& b, const ClipVertex& c) const;
    soft::Vertex project(const ClipVertex& v) const;

    soft::Rasterizer rasterizer;
    Renderer::SceneUniformData scene{};
    glm::mat4 viewProjection{1.f};

    std::vector<uint16_t> skyRows;

    /// drawList() cuts the list into parts of about this many triangles and
    /// draws the pixels after every kParts of them.
    static constexpr std::size_t kPartTriangles = 512;
    /// 16 against 8 a round: 2.2% shorter frames on the badge, as fewer
    /// jobs end with one core waiting for the other; 32: the same as 16.
    static constexpr std::size_t kParts = 16;
    struct Part {
        std::unique_ptr<soft::Batch> batch;
        const Turn* first = nullptr;
        const Turn* last = nullptr;
    };
    Part parts[kParts];
    std::size_t partCount = 0;
    Worker workers[2];
};

#endif
