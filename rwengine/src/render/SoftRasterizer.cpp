#include "render/SoftRasterizer.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <utility>

namespace soft {

namespace {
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

float edgeX(float ax, float ay, float bx, float by, float y) {
    const float dy = by - ay;
    if (dy == 0.f) {
        return ax;
    }
    return ax + (bx - ax) * (y - ay) / dy;
}

/// The first row whose centre lies at or below y.
int firstRow(float y) {
    return int(std::ceil(y - 0.5f));
}

// What drawBands() hands out. Static, so it sits in internal RAM on the
// badge; only one flush() runs at a time.
std::atomic<int> nextBand;
std::atomic<uint32_t> pixelsDrawn;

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

Rasterizer::Parallel Rasterizer::parallel = nullptr;

Rasterizer::Rasterizer(int width, int height)
    : w(width)
    , h(height)
    , fb(size_t(width) * height)
    , zb(size_t(width) * height)
    , bins(size_t(height + kBandRows - 1) / kBandRows)
    , clearColours(size_t(height)) {
    waiting.reserve(kMaxTriangles);
    setState({});
}

void Rasterizer::clearRows(const uint16_t* rowColours) {
    std::copy(rowColours, rowColours + h, clearColours.begin());
    clearWaiting = true;
    if (!waiting.empty()) {
        waiting.clear();
        for (auto& bin : bins) bin.clear();
        states.erase(states.begin(), states.end() - 1);
    }
}

void Rasterizer::setState(const State& st) {
    if (states.size() >= 0xFFFF) {
        flush();
    }
    WaitingState s;
    s.st = st;
    const Texture* tex = st.texture;
    s.textured = tex && (tex->texels || (tex->indices && tex->palette)) &&
                 tex->width > 0 && tex->height > 0;
    if (s.textured) {
        s.texture = *tex;
    }
    s.st.texture = nullptr;  // drawBand() points it at the copy
    s.powerOfTwo = s.textured && (tex->width & (tex->width - 1)) == 0 &&
                   (tex->height & (tex->height - 1)) == 0;
    // A state that no triangle used makes room for this one.
    if (!states.empty() &&
        (waiting.empty() || waiting.back().state != states.size() - 1)) {
        states.back() = s;
    } else {
        states.push_back(s);
    }
}

void Rasterizer::flush() {
    if (waiting.empty() && !clearWaiting) {
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    nextBand = 0;
    pixelsDrawn = 0;
    auto job = [](void* self) { static_cast<Rasterizer*>(self)->drawBands(); };
    if (parallel) {
        parallel(job, this);
    } else {
        job(this);
    }
    stats.pixels += pixelsDrawn;
    clearWaiting = false;
    waiting.clear();
    for (auto& bin : bins) bin.clear();
    states.erase(states.begin(), states.end() - 1);
    stats.flushUs += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now() - start)
                                  .count());
}

void Rasterizer::drawBands() {
    uint32_t drawn = 0;
    for (;;) {
        const int band = nextBand.fetch_add(1);
        if (band >= int(bins.size())) break;
        drawn += uint32_t(drawBand(band));
    }
    pixelsDrawn += drawn;
}

uint64_t Rasterizer::drawBand(int band) const {
    const int top = band * kBandRows, bottom = std::min(h, top + kBandRows);
    if (clearWaiting) {
        for (int y = top; y < bottom; ++y) {
            std::fill_n(fb.begin() + size_t(y) * w, w, clearColours[size_t(y)]);
        }
        std::fill_n(zb.begin() + size_t(top) * w, size_t(bottom - top) * w, 0.f);
    }
    uint64_t drawn = 0;
    int current = -1;
    WaitingState state;
    for (const uint16_t i : bins[size_t(band)]) {
        const Waiting& t = waiting[i];
        if (t.state != current) {
            current = t.state;
            state = states[t.state];
            state.st.texture = &state.texture;
        }
        drawn += rows(state, t, std::max(top, firstRow(t.ay)),
                      std::min(bottom, firstRow(t.cy)));
    }
    return drawn;
}

// One row of a textured triangle with power-of-two texture sides. The
// texture coordinates are exact (u/w divided by 1/w) every kSpan pixels and
// linear in between; colour, alpha and fog step in 16.16 fixed point. The
// depth test comes first, so a hidden pixel costs no texel read.
template <bool Paletted>
uint64_t Rasterizer::span(const State& st, const float* f, const float* dfdx,
                          int x, int xEnd, uint16_t* crow, float* zrow) {
    constexpr int kSpan = 16;
    const Texture& tex = *st.texture;
    const uint32_t* texels = tex.texels;
    const uint8_t* indices = tex.indices;
    const uint32_t* palette = tex.palette;
    const uint32_t alphaOnly = st.alphaOnly ? 0x00FFFFFFu : 0u;
    const int shiftW = __builtin_ctz(unsigned(tex.width));
    const uint32_t maskU = uint32_t(tex.width - 1);
    const uint32_t maskV = uint32_t(tex.height - 1);
    const float tw = float(tex.width), th = float(tex.height);

    auto fix = [](float v) { return int32_t(v * 65536.f); };
    // value + step * n, wrapping: the same as n single steps.
    auto ahead = [](int32_t value, int32_t step, int n) {
        return int32_t(uint32_t(value) + uint32_t(step) * uint32_t(n));
    };
    const bool depthTest = st.depthTest, depthWrite = st.depthWrite;
    const Blend blend = st.blend;
    const int xStart = x;

    // Most pixels lie behind something nearer (the list is drawn near to
    // far): until the first visible one, only the depth is stepped. Colour
    // and fog are set up there, the texture position once per run.
    bool ready = false;
    int32_t r0 = 0, g0 = 0, b0 = 0, a0 = 0, fog0 = 0;
    int32_t dr = 0, dg = 0, db = 0, da = 0, dfog = 0;
    int fogR = 0, fogG = 0, fogB = 0;
    uint64_t drawn = 0;

    float z = f[0];
    const float dz = dfdx[0];
    float uw = f[1], vw = f[2];
    const float duw = dfdx[1], dvw = dfdx[2];

    while (x < xEnd) {
        const int n = std::min(kSpan, xEnd - x);
        const float zStart = z;
        const float zEnd = z + dz * float(n);
        int i = 0;
        if (depthTest) {
            while (i < n && !(z > zrow[x + i])) {
                z += dz;
                ++i;
            }
        }
        if (i < n) {
            if (!ready) {
                ready = true;
                r0 = fix(f[3]), g0 = fix(f[4]), b0 = fix(f[5]), a0 = fix(f[6]);
                dr = fix(dfdx[3]), dg = fix(dfdx[4]), db = fix(dfdx[5]);
                da = fix(dfdx[6]);
                // Fog as 0..256 in 16.16, clamped per pixel.
                fog0 = fix(f[7] * 256.f);
                dfog = fix(dfdx[7] * 256.f);
                fogR = clampByte(st.fogR), fogG = clampByte(st.fogG);
                fogB = clampByte(st.fogB);
            }
            const float rw = 1.f / zStart, rwEnd = 1.f / zEnd;
            const float u0 = uw * rw * tw, v0 = vw * rw * th;
            const float u1 = (uw + duw * float(n)) * rwEnd * tw;
            const float v1 = (vw + dvw * float(n)) * rwEnd * th;
            // Keep the 16.16 values small: drop whole texture repeats.
            const float bu = std::floor(u0 / tw) * tw, bv = std::floor(v0 / th) * th;
            const uint32_t du = uint32_t(fix((u1 - u0) / float(n)));
            const uint32_t dv = uint32_t(fix((v1 - v0) / float(n)));
            uint32_t u = uint32_t(fix(u0 - bu)) + du * uint32_t(i);
            uint32_t v = uint32_t(fix(v0 - bv)) + dv * uint32_t(i);
            const int steps = x + i - xStart;
            int32_t r = ahead(r0, dr, steps), g = ahead(g0, dg, steps),
                    b = ahead(b0, db, steps), a = ahead(a0, da, steps),
                    fog = ahead(fog0, dfog, steps);

            for (;;) {
                const uint32_t texel =
                    (((v >> 16) & maskV) << shiftW) | ((u >> 16) & maskU);
                const uint32_t t =
                    (Paletted ? palette[indices[texel]] : texels[texel]) | alphaOnly;
                const int ta = int(t >> 24);
                const int va = std::clamp<int32_t>(a >> 16, 0, 255);
                if (va * ta > 255 * 1) {  // the shader discards alpha <= 1/255
                    int cr = (std::clamp<int32_t>(r >> 16, 0, 511) * int(t & 0xFF) * 257) >> 16;
                    int cg = (std::clamp<int32_t>(g >> 16, 0, 511) * int((t >> 8) & 0xFF) * 257) >> 16;
                    int cb = (std::clamp<int32_t>(b >> 16, 0, 511) * int((t >> 16) & 0xFF) * 257) >> 16;
                    cr = std::min(cr, 255);
                    cg = std::min(cg, 255);
                    cb = std::min(cb, 255);
                    const int fg = std::clamp<int32_t>(fog >> 16, 0, 256);
                    cr += ((fogR - cr) * fg) >> 8;
                    cg += ((fogG - cg) * fg) >> 8;
                    cb += ((fogB - cb) * fg) >> 8;
                    if (blend != Blend::None) {
                        const uint16_t d = crow[x + i];
                        const int dr8 = ((d >> 11) & 0x1F) * 255 / 31;
                        const int dg8 = ((d >> 5) & 0x3F) * 255 / 63;
                        const int db8 = (d & 0x1F) * 255 / 31;
                        if (blend == Blend::Alpha) {
                            const int sa = (va * ta * 257) >> 16;
                            cr = (cr * sa + dr8 * (255 - sa)) / 255;
                            cg = (cg * sa + dg8 * (255 - sa)) / 255;
                            cb = (cb * sa + db8 * (255 - sa)) / 255;
                        } else {
                            cr = std::min(255, cr + dr8);
                            cg = std::min(255, cg + dg8);
                            cb = std::min(255, cb + db8);
                        }
                    }
                    crow[x + i] = pack565(cr, cg, cb);
                    if (depthWrite) {
                        zrow[x + i] = z;
                    }
                    ++drawn;
                }
                // To the next visible pixel of this run.
                int skip = 0;
                do {
                    z += dz;
                    ++i;
                    ++skip;
                } while (i < n && depthTest && !(z > zrow[x + i]));
                if (i >= n) break;
                if (skip == 1) {
                    u += du;
                    v += dv;
                    r += dr;
                    g += dg;
                    b += db;
                    a += da;
                    fog += dfog;
                } else {
                    u += du * uint32_t(skip);
                    v += dv * uint32_t(skip);
                    r = ahead(r, dr, skip);
                    g = ahead(g, dg, skip);
                    b = ahead(b, db, skip);
                    a = ahead(a, da, skip);
                    fog = ahead(fog, dfog, skip);
                }
            }
        }
        x += n;
        uw += duw * float(n);
        vw += dvw * float(n);
        z = zEnd;  // no drift across runs
    }
    return drawn;
}

void Rasterizer::triangle(const Vertex& v0, const Vertex& v1,
                          const Vertex& v2) {
    const float area =
        (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    if (std::fabs(area) < 1e-6f) {
        return;
    }
    const Vertex* a = &v0;
    const Vertex* b = &v1;
    const Vertex* c = &v2;
    if (a->y > b->y) std::swap(a, b);
    if (b->y > c->y) std::swap(b, c);
    if (a->y > b->y) std::swap(a, b);

    // Rows whose centre lies in [a.y, c.y).
    const int yStart = std::max(0, firstRow(a->y));
    const int yEnd = std::min(h, firstRow(c->y));
    if (yStart >= yEnd) {
        return;
    }
    stats.triangles++;
    if (waiting.size() >= kMaxTriangles) {
        flush();
    }

    waiting.emplace_back();
    Waiting& t = waiting.back();
    t.state = uint16_t(states.size() - 1);
    t.ax = a->x, t.ay = a->y, t.bx = b->x, t.by = b->y, t.cx = c->x, t.cy = c->y;
    t.origin = a == &v0 ? 0 : (b == &v0 ? 1 : 2);

    // Attribute gradients across the screen (the plane through the
    // three vertices), so every pixel gets f0 + dfdx*dx + dfdy*dy.
    float f1[kAttributes], f2[kAttributes];
    attributes(v0, t.f0);
    attributes(v1, f1);
    attributes(v2, f2);
    const float inv = 1.f / area;
    for (int i = 0; i < kAttributes; ++i) {
        const float d1 = f1[i] - t.f0[i];
        const float d2 = f2[i] - t.f0[i];
        t.dfdx[i] = (d1 * (v2.y - v0.y) - d2 * (v1.y - v0.y)) * inv;
        t.dfdy[i] = (d2 * (v1.x - v0.x) - d1 * (v2.x - v0.x)) * inv;
    }

    const uint16_t index = uint16_t(waiting.size() - 1);
    for (int band = yStart / kBandRows; band <= (yEnd - 1) / kBandRows; ++band) {
        bins[size_t(band)].push_back(index);
    }
}

// The rows yStart to yEnd (not included) of one triangle.
uint64_t Rasterizer::rows(const WaitingState& state, const Waiting& t,
                          int yStart, int yEnd) const {
    const State& st = state.st;
    const Texture* tex = &state.texture;
    const bool textured = state.textured;
    const float tw = textured ? float(tex->width) : 0.f;
    const float th = textured ? float(tex->height) : 0.f;
    const float* f0 = t.f0;
    const float* dfdx = t.dfdx;
    const float* dfdy = t.dfdy;
    const float originX = t.origin == 0 ? t.ax : (t.origin == 1 ? t.bx : t.cx);
    const float originY = t.origin == 0 ? t.ay : (t.origin == 1 ? t.by : t.cy);
    uint64_t drawn = 0;

    for (int y = yStart; y < yEnd; ++y) {
        const float py = float(y) + 0.5f;
        const float xLong = edgeX(t.ax, t.ay, t.cx, t.cy, py);
        const float xShort = py < t.by ? edgeX(t.ax, t.ay, t.bx, t.by, py)
                                       : edgeX(t.bx, t.by, t.cx, t.cy, py);
        const float left = std::min(xLong, xShort);
        const float right = std::max(xLong, xShort);
        const int xStart = std::max(0, int(std::ceil(left - 0.5f)));
        const int xEnd = std::min(w, int(std::ceil(right - 0.5f)));
        if (xStart >= xEnd) {
            continue;
        }

        float f[kAttributes];
        const float dx = float(xStart) + 0.5f - originX;
        const float dy = py - originY;
        for (int i = 0; i < kAttributes; ++i) {
            f[i] = f0[i] + dfdx[i] * dx + dfdy[i] * dy;
        }

        uint16_t* crow = fb.data() + size_t(y) * w;
        float* zrow = zb.data() + size_t(y) * w;
        if (state.powerOfTwo) {
            if (tex->indices) {
                drawn += span<true>(st, f, dfdx, xStart, xEnd, crow, zrow);
            } else {
                drawn += span<false>(st, f, dfdx, xStart, xEnd, crow, zrow);
            }
            continue;
        }
        for (int x = xStart; x < xEnd; ++x) {
            const float invW = f[0];
            if (!st.depthTest || invW > zrow[x]) {
                float r = f[3], g = f[4], bl = f[5], al = f[6];
                if (textured) {
                    const float wv = 1.f / invW;
                    const int tx = wrap(int(std::floor(f[1] * wv * tw)), tex->width);
                    const int ty = wrap(int(std::floor(f[2] * wv * th)), tex->height);
                    const uint32_t t = tex->at(size_t(ty) * tex->width + tx) |
                                       (st.alphaOnly ? 0x00FFFFFFu : 0u);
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
                    ++drawn;
                }
            }
            for (int i = 0; i < kAttributes; ++i) {
                f[i] += dfdx[i];
            }
        }
    }
    return drawn;
}

}  // namespace soft
