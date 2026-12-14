#ifndef _RWENGINE_SOFTRASTERIZER_HPP_
#define _RWENGINE_SOFTRASTERIZER_HPP_

#include <cstdint>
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
    uint16_t* colour() {
        return fb.data();
    }
    const float* depth() const {
        return zb.data();
    }

    /// Fill with a vertical gradient (the sky) and reset depth.
    void clear(float topR, float topG, float topB, float bottomR,
               float bottomG, float bottomB);

    /// Fill each row with its own colour (565) and reset depth.
    void clearRows(const uint16_t* rowColours);

    void triangle(const State& state, const Vertex& v0, const Vertex& v1,
                  const Vertex& v2);

    struct Stats {
        uint64_t triangles = 0;
        uint64_t pixels = 0;
    };
    Stats stats;

    static uint16_t pack565(int r, int g, int b) {
        return uint16_t(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }

private:
    template <bool Paletted>
    void span(const State& st, const float* f, const float* dfdx, int x,
              int xEnd, uint16_t* crow, float* zrow);

    int w, h;
    std::vector<uint16_t> fb;
    std::vector<float> zb;
};

}  // namespace soft

#endif
