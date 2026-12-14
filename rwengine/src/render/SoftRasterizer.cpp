#include "render/SoftRasterizer.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace soft {

namespace {
constexpr int kAttributes = 8;  // invW, u/w, v/w, r, g, b, a, fog

void attributes(const Vertex& v, float* out) {
    out[0] = v.invW;
    out[1] = v.uOverW;
    out[2] = v.vOverW;
    out[3] = v.r;
    out[4] = v.g;
    out[5] = v.b;
    out[6] = v.a;
    out[7] = v.fog;
}

float edgeX(const Vertex& a, const Vertex& b, float y) {
    const float dy = b.y - a.y;
    if (dy == 0.f) {
        return a.x;
    }
    return a.x + (b.x - a.x) * (y - a.y) / dy;
}

int clampByte(float v) {
    return v <= 0.f ? 0 : (v >= 255.f ? 255 : int(v));
}

int wrap(int i, int n) {
    if ((n & (n - 1)) == 0) {
        return i & (n - 1);
    }
    i %= n;
    return i < 0 ? i + n : i;
}
}  // namespace

Rasterizer::Rasterizer(int width, int height)
    : w(width), h(height), fb(size_t(width) * height), zb(size_t(width) * height) {
}

void Rasterizer::clear(float topR, float topG, float topB, float bottomR,
                       float bottomG, float bottomB) {
    for (int y = 0; y < h; ++y) {
        const float t = h > 1 ? float(y) / float(h - 1) : 0.f;
        const uint16_t c = pack565(clampByte(topR + (bottomR - topR) * t),
                                   clampByte(topG + (bottomG - topG) * t),
                                   clampByte(topB + (bottomB - topB) * t));
        std::fill(fb.begin() + size_t(y) * w, fb.begin() + size_t(y + 1) * w, c);
    }
    std::fill(zb.begin(), zb.end(), 0.f);
}

void Rasterizer::clearRows(const uint16_t* rowColours) {
    for (int y = 0; y < h; ++y) {
        std::fill(fb.begin() + size_t(y) * w, fb.begin() + size_t(y + 1) * w,
                  rowColours[y]);
    }
    std::fill(zb.begin(), zb.end(), 0.f);
}

void Rasterizer::triangle(const State& st, const Vertex& v0, const Vertex& v1,
                          const Vertex& v2) {
    const float area =
        (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    if (std::fabs(area) < 1e-6f) {
        return;
    }
    stats.triangles++;

    // Attribute gradients across the screen (the plane through the
    // three vertices), so every pixel gets f0 + dfdx*dx + dfdy*dy.
    float f0[kAttributes], f1[kAttributes], f2[kAttributes];
    attributes(v0, f0);
    attributes(v1, f1);
    attributes(v2, f2);
    float dfdx[kAttributes], dfdy[kAttributes];
    const float inv = 1.f / area;
    for (int i = 0; i < kAttributes; ++i) {
        const float d1 = f1[i] - f0[i];
        const float d2 = f2[i] - f0[i];
        dfdx[i] = (d1 * (v2.y - v0.y) - d2 * (v1.y - v0.y)) * inv;
        dfdy[i] = (d2 * (v1.x - v0.x) - d1 * (v2.x - v0.x)) * inv;
    }

    const Vertex* a = &v0;
    const Vertex* b = &v1;
    const Vertex* c = &v2;
    if (a->y > b->y) std::swap(a, b);
    if (b->y > c->y) std::swap(b, c);
    if (a->y > b->y) std::swap(a, b);

    // Rows whose centre lies in [a.y, c.y).
    const int yStart = std::max(0, int(std::ceil(a->y - 0.5f)));
    const int yEnd = std::min(h, int(std::ceil(c->y - 0.5f)));

    const Texture* tex = st.texture;
    const bool textured = tex && tex->texels && tex->width > 0 && tex->height > 0;
    const float tw = textured ? float(tex->width) : 0.f;
    const float th = textured ? float(tex->height) : 0.f;

    for (int y = yStart; y < yEnd; ++y) {
        const float py = float(y) + 0.5f;
        const float xLong = edgeX(*a, *c, py);
        const float xShort = py < b->y ? edgeX(*a, *b, py) : edgeX(*b, *c, py);
        const float left = std::min(xLong, xShort);
        const float right = std::max(xLong, xShort);
        const int xStart = std::max(0, int(std::ceil(left - 0.5f)));
        const int xEnd = std::min(w, int(std::ceil(right - 0.5f)));
        if (xStart >= xEnd) {
            continue;
        }

        float f[kAttributes];
        const float dx = float(xStart) + 0.5f - v0.x;
        const float dy = py - v0.y;
        for (int i = 0; i < kAttributes; ++i) {
            f[i] = f0[i] + dfdx[i] * dx + dfdy[i] * dy;
        }

        uint16_t* crow = fb.data() + size_t(y) * w;
        float* zrow = zb.data() + size_t(y) * w;
        for (int x = xStart; x < xEnd; ++x) {
            const float invW = f[0];
            if (!st.depthTest || invW > zrow[x]) {
                float r = f[3], g = f[4], bl = f[5], al = f[6];
                if (textured) {
                    const float wv = 1.f / invW;
                    const int tx = wrap(int(std::floor(f[1] * wv * tw)), tex->width);
                    const int ty = wrap(int(std::floor(f[2] * wv * th)), tex->height);
                    const uint32_t t = tex->texels[size_t(ty) * tex->width + tx];
                    r *= float(t & 0xFF) * (1.f / 255.f);
                    g *= float((t >> 8) & 0xFF) * (1.f / 255.f);
                    bl *= float((t >> 16) & 0xFF) * (1.f / 255.f);
                    al *= float(t >> 24) * (1.f / 255.f);
                }
                if (al > 1.f) {  // the shader discards alpha <= 1/255
                    const float fog = std::clamp(f[7], 0.f, 1.f);
                    r += (st.fogR - r) * fog;
                    g += (st.fogG - g) * fog;
                    bl += (st.fogB - bl) * fog;

                    int sr = clampByte(r), sg = clampByte(g), sb = clampByte(bl);
                    if (st.blend != Blend::None) {
                        const uint16_t d = crow[x];
                        const int dr = ((d >> 11) & 0x1F) * 255 / 31;
                        const int dg = ((d >> 5) & 0x3F) * 255 / 63;
                        const int db = (d & 0x1F) * 255 / 31;
                        if (st.blend == Blend::Alpha) {
                            const int sa = clampByte(al);
                            sr = (sr * sa + dr * (255 - sa)) / 255;
                            sg = (sg * sa + dg * (255 - sa)) / 255;
                            sb = (sb * sa + db * (255 - sa)) / 255;
                        } else {
                            sr = std::min(255, sr + dr);
                            sg = std::min(255, sg + dg);
                            sb = std::min(255, sb + db);
                        }
                    }
                    crow[x] = pack565(sr, sg, sb);
                    if (st.depthWrite) {
                        zrow[x] = invW;
                    }
                    stats.pixels++;
                }
            }
            for (int i = 0; i < kAttributes; ++i) {
                f[i] += dfdx[i];
            }
        }
    }
}

}  // namespace soft
