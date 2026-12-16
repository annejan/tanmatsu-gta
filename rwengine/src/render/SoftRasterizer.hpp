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
 * Triangles are collected first and drawn by flush(), in bands of kBandRows
 * rows. A band's colour and depth stay in the cache while all its triangles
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
};

/// A vertex after projection to the screen.
struct Vertex {
    float x, y;          ///< pixels; pixel centres are at +0.5
    float invW;          ///< 1/w
    float uOverW, vOverW;
    float r, g, b, a;    ///< 0..255, before the texture
    float fog;           ///< 0 (none) .. 1 (fog colour only)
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
    /// that still wait are dropped: they would be painted over.
    void clearRows(const uint16_t* rowColours);

    /// The state of the triangles that follow. The texture's texels must
    /// stay in place until the next flush(); the Texture itself is copied.
    void setState(const State& state);

    void triangle(const Vertex& v0, const Vertex& v1, const Vertex& v2);

    /// Draw everything that waits.
    void flush();

    struct Stats {
        uint64_t triangles = 0;  ///< with at least one row on the screen
        uint64_t pixels = 0;
        uint64_t flushUs = 0;    ///< time spent in flush()
    };
    Stats stats;

    /// Runs job(arg) on every core that may draw, and returns when all of
    /// them are done. Null: flush() draws everything on the calling core.
    using Parallel = void (*)(void (*job)(void*), void* arg);
    static Parallel parallel;

    static uint16_t pack565(int r, int g, int b) {
        return uint16_t(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }

private:
    static constexpr int kAttributes = 8;  // invW, u/w, v/w, r, g, b, a, fog
    static constexpr int kBandRows = 16;
    static constexpr size_t kMaxTriangles = 4096;

    /// A triangle that waits: the plane of each attribute, and the corners
    /// from top to bottom. One cache line of the ESP32-P4.
    struct alignas(128) Waiting {
        float f0[kAttributes], dfdx[kAttributes], dfdy[kAttributes];
        float ax, ay, bx, by, cx, cy;
        uint16_t state;
        uint8_t origin;  ///< the corner that f0 belongs to: 0 a, 1 b, 2 c
        bool opaque;     ///< alpha is 255 at all corners
    };
    struct WaitingState {
        State st;
        Texture texture;
        bool textured;
        bool powerOfTwo;
        uint8_t shiftW;  ///< log2 of the texture's width, with powerOfTwo
        /// Nothing but texture, colour and fog: no blending, depth on.
        bool plain;
    };

    void drawBands();
    uint64_t drawBand(int band) const;
    uint64_t rows(const WaitingState& state, const Waiting& t, int yStart,
                  int yEnd) const;
    /// One row with any State. f: the attributes at pixel x.
    template <bool Paletted>
    static uint64_t span(const WaitingState& state, const float* f,
                         const float* dfdx, int x, int xEnd, uint16_t* crow,
                         float* zrow);
    /// One row with a plain state and full vertex alpha; dy is the distance
    /// of the row from the corner that t.f0 belongs to.
    template <bool Paletted>
    static uint64_t plainSpan(const WaitingState& state, const Waiting& t,
                              float dy, float originX, int x, int xEnd,
                              uint16_t* crow, float* zrow);

    int w, h;
    // The bands write through these from a const object: each band has its
    // own rows.
    mutable std::vector<uint16_t> fb;
    mutable std::vector<float> zb;
    std::unique_ptr<Waiting[]> waiting;  ///< kMaxTriangles, not cleared
    size_t waitingCount = 0;
    std::vector<WaitingState> states;
    std::vector<std::vector<uint16_t>> bins;  ///< per band: indices in waiting
    std::vector<uint16_t> clearColours;       ///< per row
    bool clearWaiting = false;
};

}  // namespace soft

#endif
