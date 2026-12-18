#ifndef _RWENGINE_SOFTRASTERIZER_HPP_
#define _RWENGINE_SOFTRASTERIZER_HPP_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

/**
 * A triangle rasterizer for machines without a GPU (the Tanmatsu's
 * ESP32-P4). No GL and no OpenRW types: it takes projected vertices and
 * draws into an RGB565 colour buffer with a 1/w depth buffer.
 *
 * Per pixel it does what OpenRW's world shader does: texture times the
 * interpolated colour, discard at alpha <= 1/255, linear fog, then the
 * blend mode. Texture coordinates are perspective-correct; colour and fog
 * are interpolated in screen space.
 *
 * Triangles are collected in a Batch first and drawn later, in bands of
 * kBandRows rows. A band's colour and depth stay in the cache while all its triangles
 * are drawn, and two cores can draw different bands at the same time. Within
 * a band the triangles keep their order, so the picture is the same as when
 * each one is drawn at once.
 */
namespace soft {

struct Texture {
    const uint32_t* texels = nullptr;   ///< R G B A bytes, row 0 first
    const uint8_t* indices = nullptr;   ///< or: 8-bit indices, row 0 first
    const uint32_t* palette = nullptr;  ///< R G B A bytes, for indices
    int width = 0;
    int height = 0;
    int colours = 256;  ///< in the palette; no index is higher
    uint32_t at(size_t i) const {
        return indices ? palette[indices[i]] : texels[i];
    }
};

enum class Blend { None, Alpha, Additive };

struct State {
    const Texture* texture = nullptr;  ///< null: white
    Blend blend = Blend::None;
    bool depthTest = true;
    bool depthWrite = true;
    bool alphaOnly = false;  ///< take only the texture's alpha (text)
    float fogR = 0.f, fogG = 0.f, fogB = 0.f;  ///< 0..255
    /// 1 or -1: only triangles whose corners go round this way on the screen
    /// are drawn (the sign of their area, y down); 0: all.
    int8_t facing = 0;
};

/// A place on the screen.
struct Point {
    float x, y;          ///< pixels; pixel centres are at +0.5
    float invW;          ///< 1/w
};

/// How a vertex looks.
struct Shade {
    float uOverW, vOverW;
    float r, g, b, a;    ///< 0..255, before the texture
    float fog;           ///< 0 (none) .. 1 (fog colour only)
};

/// A vertex after projection to the screen.
struct Vertex : Point, Shade {};

/// Triangles that wait to be drawn. Different batches can be filled on
/// different cores at the same time.
class Batch {
public:
    Batch(int width, int height);

    /// The state of the triangles that follow. The texture's texels must
    /// stay in place until the batch is drawn; the Texture itself is copied.
    void setState(const State& state);

    void triangle(const Vertex& v0, const Vertex& v1, const Vertex& v2) {
        if (mayCover(v0, v1, v2) && hasRoom()) {
            const uint16_t a = vertex(v0), b = vertex(v1), c = vertex(v2);
            add(a, b, c);
        }
    }

    /// False when the triangle has no pixel on the screen; many are far away
    /// and tiny. The rest of the vertices can wait until it says true.
    bool mayCover(const Point& v0, const Point& v1, const Point& v2) const;
    /// Adds such a triangle in two steps, so that triangles can share a vertex:
    /// its vertices, then it. Ask hasRoom() first.
    uint16_t vertex(const Vertex& v) {
        Shade* shade;
        const uint16_t i = vertex(v, shade);
        *shade = v;
        return i;
    }
    /// The caller writes the shade, before it adds anything else.
    uint16_t vertex(const Point& p, Shade*& shade) {
        if (vertexCount == vertexCapacity) growVertices();
        points[vertexCount] = p;
        shade = &shades[vertexCount];
        return uint16_t(vertexCount++);
    }
    void add(uint16_t v0, uint16_t v1, uint16_t v2);
    /// For one more triangle. Callers keep batches far below this.
    bool hasRoom() const {
        return count < kMaxTriangles && vertexCount + 3 <= kMaxVertices;
    }

    std::size_t size() const {
        return count;
    }
    void clear();

    static constexpr int kBandRows = 16;
    static constexpr std::size_t kMaxTriangles = 0xFFFF, kMaxVertices = 0xFFFF;

private:
    friend class Rasterizer;

    /// A triangle that waits: its corners from top to bottom. Most triangles
    /// turn out to be hidden. To see that takes this and three Points; the
    /// Shades stay in slow memory until a pixel of it shows.
    struct Waiting {
        uint16_t a, b, c;
        uint16_t state;
        int16_t alpha;  ///< 0..255 when all corners have the same, else -1
    };
    struct WaitingState {
        State st;
        Texture texture;
        bool textured;
        bool powerOfTwo;
        uint8_t shiftW;  ///< log2 of the texture's width, with powerOfTwo
        /// Texture, colour and fog, opaque or blended by alpha, depth tested.
        bool plain;
    };

    void grow();
    void growVertices();
    int w, h;
    std::unique_ptr<Waiting[]> waiting;  ///< not cleared
    std::size_t count = 0, capacity = 0;
    std::unique_ptr<Point[]> points;  ///< of the vertices; not cleared
    std::unique_ptr<Shade[]> shades;
    std::size_t vertexCount = 0, vertexCapacity = 0;
    float facing = 0.f;  ///< of the last state
    std::vector<WaitingState> states;
    std::vector<std::vector<uint16_t>> bins;  ///< per band: indices in waiting
};

class Rasterizer {
public:
    Rasterizer(int width, int height);

    int width() const {
        return w;
    }
    int height() const {
        return h;
    }
    /// The finished picture: draws what is still waiting.
    uint16_t* colour() {
        flush();
        return fb.data();
    }
    const float* depth() {
        flush();
        return zb.data();
    }

    /// Fill each row with its own colour (565) and reset depth. Triangles
    /// that still wait are dropped: they would be painted over. So many rows
    /// at the top and at the bottom take nothing that is depth tested: there
    /// something else will cover them.
    void clearRows(const uint16_t* rowColours, int coveredRows = 0);

    /// As Batch, in a batch of the rasteriser's own.
    void setState(const State& state);
    void triangle(const Vertex& v0, const Vertex& v1, const Vertex& v2);

    /// Draw everything that waits in the own batch.
    void flush();

    /// Draw the own batch, then these in their order, and empty them.
    void draw(Batch* const* batches, std::size_t n);

    /// False when everything in this rectangle of pixels (x1 and y1 not
    /// included) is already nearer than 1/w = nearest. Call it between two
    /// draw()s, from any core.
    bool maybeVisible(int x0, int y0, int x1, int y1, float nearest) const;

    struct Stats {
        uint64_t triangles = 0;  ///< with at least one row on the screen
        uint64_t pixels = 0;
        uint64_t flushUs = 0;    ///< time spent drawing
    };
    Stats stats;

    /// Runs job(arg) on every core that may draw, and returns when all of
    /// them are done. Null: one core does everything.
    using Parallel = void (*)(void (*job)(void*), void* arg);
    static Parallel parallel;

    static uint16_t pack565(int r, int g, int b) {
        return uint16_t(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }

private:
    static constexpr int kAttributes = 8;  // invW, u/w, v/w, r, g, b, a, fog
    static constexpr int kBandRows = Batch::kBandRows;
    static constexpr std::size_t kOwnTriangles = 4096;
    using Waiting = Batch::Waiting;
    using WaitingState = Batch::WaitingState;

    /// For each block of kBlock x kBandRows pixels a depth that none of its
    /// pixels lies behind. Depth only comes nearer within a frame, so an old
    /// value is still right, only less useful; `changed` counts (roughly)
    /// the pixels drawn since.
    static constexpr int kBlock = 16;
    struct Block {
        float farthest = 0.f;
        uint32_t changed = 0;
    };

    struct Corners {
        const Point &a, &b, &c;
        const Waiting& waiting;
        const Shade* shades;
        const Shade& shadeA() const {
            return shades[waiting.a];
        }
        const Shade& shadeB() const {
            return shades[waiting.b];
        }
        const Shade& shadeC() const {
            return shades[waiting.c];
        }
        int alpha() const {
            return waiting.alpha;
        }
    };

    /// What drawBand() works out for a triangle: its edges and the plane of
    /// its depth, and, from setUp() on, the planes of the other attributes.
    /// Their first value is at corner a. From Planes::Light on, the last five
    /// are integers instead (12.20), with their first value at the pixel
    /// (pixelX, pixelY): the texel's factor for r, g and b (colour times
    /// 1 - fog), fog, and in place of alpha the highest value that texel times
    /// factor may have. With Planes::All u and v too, in texels (16.16).
    enum class Planes : uint8_t { Float, Light, All };
    struct Triangle {
        explicit Triangle(const Corners& t);

        const Corners& corners;
        float longSlope, topSlope, bottomSlope;
        float inv;  ///< 1 / (twice the area)
        union {
            struct { float f0[kAttributes], dfdx[kAttributes], dfdy[kAttributes]; };
            struct { int32_t i0[kAttributes], didx[kAttributes], didy[kAttributes]; };
        };
        int pixelX, pixelY;
        int lightRun;  ///< pixels for which light and fog may stand still
        Planes planes;
        bool bright;  ///< the light is above 255 somewhere
    };

    /// Palettes as they look under some light. Each core that draws has its own.
    struct LitPalettes;

    void drawBands();
    uint64_t drawBand(int band, LitPalettes& palettes) const;
    /// True when no pixel of the triangle in this band can pass the depth
    /// test. b0 and b1: the blocks it touches.
    bool bandHidden(const Point& a, const Point& b, const Point& c, int band, int b0,
                    int b1) const;
    bool bandHidden(const Triangle& t, int band, int b0, int b1) const;
    bool blockHidden(Block& block, int b, int band, float nearest) const;
    bool rescanHides(Block& block, int b, int band, float nearest) const;
    /// The first row with a pixel that passes the depth test, or yEnd.
    int firstVisibleRow(const Triangle& t, int yStart, int yEnd) const;
    void setUp(Triangle& t, const WaitingState& state) const;
    Planes integerPlanes(Triangle& t, const WaitingState& state) const;
    uint64_t rows(const WaitingState& state, const Triangle& t, int yStart,
                  int yEnd, LitPalettes& palettes) const;
    /// Calls row(y, xStart, xEnd) for the rows yStart to yEnd (not included)
    /// that have pixels, until it returns false.
    template <class Row>
    void eachRow(const Triangle& t, int yStart, int yEnd, Row&& row) const;
    /// rows() for a triangle with integer planes.
    template <bool Paletted, bool Blended, bool Bright>
    uint64_t integerRows(const WaitingState& state, const Triangle& t,
                         int yStart, int yEnd) const;
    /// The same when light and fog are as good as the same all over the
    /// triangle. Then each colour of the palette is lit once, before the rows.
    /// Returns false, with nothing drawn, when they are not, or when there are
    /// too few pixels for it.
    bool flatRows(const WaitingState& state, const Triangle& t, int yStart,
                  int yEnd, LitPalettes& palettes, uint64_t& drawn) const;
    template <bool Exact, bool Blended>
    uint64_t litRows(const WaitingState& state, const Triangle& t,
                     const uint32_t* lit, int yStart, int yEnd) const;
    /// One row with any State. f: the attributes at pixel x.
    template <bool Paletted>
    static uint64_t span(const WaitingState& state, const float* f,
                         const float* dfdx, int x, int xEnd, uint16_t* crow,
                         float* zrow);

    int w, h;
    // The bands write through these from a const object: each band has its
    // own rows.
    mutable std::vector<uint16_t> fb;
    mutable std::vector<float> zb;
    int blockAt(float x) const;
    float farthestOf(int block, int band, float enough) const;
    int blocksPerBand;
    mutable std::vector<Block> blocks;
    std::vector<uint8_t> bandOrder;  ///< the order in which the bands are drawn
    std::vector<uint32_t> bandWork;  ///< triangles in each band
    Batch own;
    std::vector<Batch*> drawing;         ///< what drawBands() draws
    std::vector<uint16_t> clearColours;  ///< per row
    bool clearWaiting = false;
    int covered = 0;  ///< rows at the top and at the bottom, see clearRows()
};

}  // namespace soft

#endif
