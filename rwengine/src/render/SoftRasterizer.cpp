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

/// int(std::ceil(v)), in one instruction on the badge.
inline int ceilInt(float v) {
#if defined(__riscv_flen)
    int i;
    __asm__("fcvt.w.s %0, %1, rup" : "=r"(i) : "f"(v));
    return i;
#else
    return int(std::ceil(v));
#endif
}

/// The first row whose centre lies at or below y.
inline int firstRow(float y) {
    return ceilInt(y - 0.5f);
}

// What drawBands() hands out. Static, so it sits in internal RAM on the
// badge; only one flush() runs at a time.
std::atomic<int> nextBand;
std::atomic<uint32_t> pixelsDrawn;

int clampByte(float v) {
    return v <= 0.f ? 0 : (v >= 255.f ? 255 : int(v));
}

/// part/32 of one RGB565 colour over another. Only the low 16 bits count.
inline uint32_t mix565(uint32_t over, uint32_t under, uint32_t part) {
    constexpr uint32_t kMask = 0x07E0F81Fu;  // g, r and b apart
    over = (over | over << 16) & kMask;
    under = (under | under << 16) & kMask;
    const uint32_t mix = ((over * part + under * (32 - part)) >> 5) & kMask;
    return mix | mix >> 16;
}

int wrap(int i, int n) {
    if ((n & (n - 1)) == 0) {
        return i & (n - 1);
    }
    i %= n;
    return i < 0 ? i + n : i;
}
}  // namespace

Batch::Batch(int width, int height)
    : w(width), h(height), bins(std::size_t(height + kBandRows - 1) / kBandRows) {
    setState({});
}

void Batch::clear() {
    if (!count) {
        return;
    }
    count = 0;
    for (auto& bin : bins) bin.clear();
    states.erase(states.begin(), states.end() - 1);
}

void Batch::grow() {
    const std::size_t more = std::min(kMaxTriangles, std::max<std::size_t>(1024, capacity * 2));
    std::unique_ptr<Waiting[]> bigger(new Waiting[more]);
    std::copy(waiting.get(), waiting.get() + count, bigger.get());
    waiting = std::move(bigger);
    capacity = more;
}

void Batch::setState(const State& st) {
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
    s.shiftW = s.powerOfTwo ? uint8_t(__builtin_ctz(unsigned(tex->width))) : 0;
    s.plain = s.powerOfTwo && st.blend != Blend::Additive && st.depthTest &&
              st.depthWrite && !st.alphaOnly;
    // A state that no triangle used makes room for this one, so there are
    // never more states than triangles, plus one.
    if (!states.empty() &&
        (!count || waiting[count - 1].state != states.size() - 1)) {
        states.back() = s;
    } else {
        states.push_back(s);
    }
}

Rasterizer::Parallel Rasterizer::parallel = nullptr;

Rasterizer::Rasterizer(int width, int height)
    : w(width)
    , h(height)
    , fb(size_t(width) * height)
    , zb(size_t(width) * height)
    , blocksPerBand((width + kBlock - 1) / kBlock)
    , blocks(size_t(blocksPerBand) * size_t((height + kBandRows - 1) / kBandRows))
    , own(width, height)
    , clearColours(size_t(height)) {
}

void Rasterizer::clearRows(const uint16_t* rowColours) {
    std::copy(rowColours, rowColours + h, clearColours.begin());
    clearWaiting = true;
    // At once, not with the bands: maybeVisible() may come first.
    std::fill(blocks.begin(), blocks.end(), Block{});
    own.clear();
}

void Rasterizer::setState(const State& state) {
    own.setState(state);
}

void Rasterizer::triangle(const Vertex& v0, const Vertex& v1,
                          const Vertex& v2) {
    if (own.size() >= kOwnTriangles) {
        flush();
    }
    own.triangle(v0, v1, v2);
}

void Rasterizer::flush() {
    draw(nullptr, 0);
}

void Rasterizer::draw(Batch* const* batches, std::size_t n) {
    drawing.clear();
    if (own.size()) drawing.push_back(&own);
    for (std::size_t i = 0; i < n; ++i) {
        if (batches[i]->size()) drawing.push_back(batches[i]);
    }
    if (drawing.empty() && !clearWaiting) {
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
    for (Batch* batch : drawing) {
        stats.triangles += batch->size();
        batch->clear();
    }
    stats.flushUs += uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now() - start)
                                  .count());
}

void Rasterizer::drawBands() {
    uint32_t drawn = 0;
    for (;;) {
        const int band = nextBand.fetch_add(1);
        if (band * kBandRows >= h) break;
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
    for (const Batch* batch : drawing) {
        int current = -1;
        WaitingState state;
        for (const uint16_t i : batch->bins[size_t(band)]) {
            const Waiting& t = batch->waiting[i];
            if (t.state != current) {
                current = t.state;
                state = batch->states[t.state];
                state.st.texture = &state.texture;
            }
            const int b0 = blockAt(std::min({t.a.x, t.b.x, t.c.x}));
            const int b1 = blockAt(std::max({t.a.x, t.b.x, t.c.x}));
            if (state.st.depthTest && bandHidden(t, band, b0, b1)) {
                continue;
            }
            Triangle triangle(t);
            int yStart = std::max(top, firstRow(t.a.y));
            const int yEnd = std::min(bottom, firstRow(t.c.y));
            if (state.st.depthTest) {
                // The plane tells more than the corners when it is large.
                if (b0 != b1 && bandHidden(triangle, band, b0, b1)) {
                    continue;
                }
                yStart = firstVisibleRow(triangle, yStart, yEnd);
                if (yStart >= yEnd) {
                    continue;
                }
            }
            setUp(triangle, state);
            const uint64_t n = rows(state, triangle, yStart, yEnd);
            drawn += n;
            if (n && state.st.depthWrite) {
                // Which blocks got how many is not known: share them out.
                const uint32_t each = uint32_t(n) / uint32_t(b1 - b0 + 1) + 1;
                for (int b = b0; b <= b1; ++b) {
                    blocks[size_t(band * blocksPerBand + b)].changed += each;
                }
            }
        }
    }
    // For maybeVisible(), which must not change anything.
    for (int b = 0; b < blocksPerBand; ++b) {
        Block& block = blocks[size_t(band * blocksPerBand + b)];
        if (block.changed) {
            block.farthest = farthestOf(b, band, 0.f);
            block.changed = 0;
        }
    }
    return drawn;
}

int Rasterizer::blockAt(float x) const {
    return x <= 0.f ? 0 : std::min(blocksPerBand - 1, int(std::min(x, float(w))) / kBlock);
}

// The farthest depth in a block, or a value at or below `enough` as soon as
// one is found.
float Rasterizer::farthestOf(int block, int band, float enough) const {
    const int x0 = block * kBlock, x1 = std::min(w, x0 + kBlock);
    const int y0 = band * kBandRows, y1 = std::min(h, y0 + kBandRows);
    float farthest = 1e30f;
    for (int y = y0; y < y1; ++y) {
        const float* z = zb.data() + size_t(y) * w;
        for (int x = x0; x < x1; ++x) {
            farthest = z[x] < farthest ? z[x] : farthest;
        }
        if (farthest <= enough) break;
    }
    return farthest;
}

bool Rasterizer::blockHidden(Block& block, int b, int band, float nearest) const {
    if (nearest <= block.farthest) {
        return true;
    }
    if (block.changed < kBlock * kBandRows / 8) {
        return false;
    }
    block.changed = 0;
    const float farthest = farthestOf(b, band, nearest);
    if (farthest <= nearest) {  // the scan stops at `nearest` too
        return false;
    }
    block.farthest = farthest;
    return true;
}

bool Rasterizer::bandHidden(const Waiting& t, int band, int b0, int b1) const {
    // None of the triangle is nearer than its nearest corner. A little
    // nearer, for the rounding in the rows.
    const float nearest = std::max({t.a.invW, t.b.invW, t.c.invW}) * 1.001f;
    for (int b = b0; b <= b1; ++b) {
        if (!blockHidden(blocks[size_t(band * blocksPerBand + b)], b, band, nearest)) {
            return false;
        }
    }
    return true;
}

bool Rasterizer::bandHidden(const Triangle& t, int band, int b0, int b1) const {
    const Vertex &a = t.corners.a, &b = t.corners.b, &c = t.corners.c;
    const float corners = std::max({a.invW, b.invW, c.invW});
    // And none is nearer than the plane at the block's nearest corner.
    const float dzdx = t.dfdx[0], dzdy = t.dfdy[0];
    const float top = std::max(a.y, float(band * kBandRows));
    const float bottom = std::min(c.y, float((band + 1) * kBandRows));
    const float rowZ = t.f0[0] + dzdy * ((dzdy > 0.f ? bottom : top) - a.y);
    for (int i = b0; i <= b1; ++i) {
        const float nearX = float(dzdx > 0.f ? (i + 1) * kBlock : i * kBlock);
        const float nearest = std::min(corners, rowZ + dzdx * (nearX - a.x)) * 1.001f;
        if (!blockHidden(blocks[size_t(band * blocksPerBand + i)], i, band, nearest)) {
            return false;
        }
    }
    return true;
}

bool Rasterizer::maybeVisible(int x0, int y0, int x1, int y1,
                              float nearest) const {
    x0 = std::max(x0, 0), y0 = std::max(y0, 0);
    x1 = std::min(x1, w), y1 = std::min(y1, h);
    if (x0 >= x1 || y0 >= y1) {
        return false;
    }
    nearest *= 1.001f;
    for (int band = y0 / kBandRows; band <= (y1 - 1) / kBandRows; ++band) {
        for (int b = x0 / kBlock; b <= (x1 - 1) / kBlock; ++b) {
            if (nearest > blocks[size_t(band * blocksPerBand + b)].farthest) {
                return true;
            }
        }
    }
    return false;
}

// One row of a textured triangle with power-of-two texture sides. The
// texture coordinates are exact (u/w divided by 1/w) every kSpan pixels and
// linear in between; colour, alpha and fog step in 16.16 fixed point. The
// depth test comes first, so a hidden pixel costs no texel read.
template <bool Paletted>
uint64_t Rasterizer::span(const WaitingState& state, const float* f,
                          const float* dfdx, int x, int xEnd, uint16_t* crow,
                          float* zrow) {
    constexpr int kSpan = 16;
    const State& st = state.st;
    const Texture& tex = state.texture;
    const uint32_t* texels = tex.texels;
    const uint8_t* indices = tex.indices;
    const uint32_t* palette = tex.palette;
    const uint32_t alphaOnly = st.alphaOnly ? 0x00FFFFFFu : 0u;
    const int shiftW = state.shiftW;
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

bool Batch::mayCover(const Vertex& v0, const Vertex& v1, const Vertex& v2) const {
    const float top = std::min({v0.y, v1.y, v2.y});
    const float bottom = std::max({v0.y, v1.y, v2.y});
    if (firstRow(top) >= firstRow(bottom) || bottom <= 0.5f || top > float(h) - 0.5f) {
        return false;
    }
    const float left = std::min({v0.x, v1.x, v2.x});
    const float right = std::max({v0.x, v1.x, v2.x});
    if (ceilInt(left - 0.5f) >= ceilInt(right - 0.5f) || right <= 0.f ||
        left >= float(w)) {
        return false;
    }
    const float area =
        (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    return std::fabs(area) >= 1e-6f;
}

void Batch::add(const Vertex& v0, const Vertex& v1, const Vertex& v2) {
    const Vertex* a = &v0;
    const Vertex* b = &v1;
    const Vertex* c = &v2;
    if (a->y > b->y) std::swap(a, b);
    if (b->y > c->y) std::swap(b, c);
    if (a->y > b->y) std::swap(a, b);

    // Rows whose centre lies in [a.y, c.y).
    const int yStart = std::max(0, firstRow(a->y));
    const int yEnd = std::min(h, firstRow(c->y));
    if (count >= capacity) {
        if (count >= kMaxTriangles) {
            return;  // the caller keeps batches far below this
        }
        grow();
    }

    const uint16_t index = uint16_t(count++);
    Waiting& t = waiting[index];
    t.a = *a, t.b = *b, t.c = *c;
    t.state = uint16_t(states.size() - 1);
    t.alpha = v0.a == v1.a && v0.a == v2.a ? int16_t(clampByte(v0.a)) : int16_t(-1);

    for (int band = yStart / kBandRows; band <= (yEnd - 1) / kBandRows; ++band) {
        bins[size_t(band)].push_back(index);
    }
}

// Works out light and fog, and when it can the texture coordinates, as integer
// planes. Float: the state, or the light, needs more than integerRows() does.
Rasterizer::Planes Rasterizer::integerPlanes(Triangle& t,
                                             const WaitingState& s) const {
    const int alpha = t.corners.alpha;
    if (!s.plain || (s.st.blend == Blend::None ? alpha != 255 : alpha < 0)) {
        return Planes::Float;
    }
    const Vertex &v0 = t.corners.a, &v1 = t.corners.b, &v2 = t.corners.c;
    const float inv = t.inv;
    const Vertex* const v[3] = {&v0, &v1, &v2};
    const float highest =
        std::max({v0.r, v0.g, v0.b, v1.r, v1.g, v1.b, v2.r, v2.g, v2.b});
    const float change =
        std::max({std::fabs(v1.r - v0.r), std::fabs(v1.g - v0.g),
                  std::fabs(v1.b - v0.b), std::fabs(v2.r - v0.r),
                  std::fabs(v2.g - v0.g), std::fabs(v2.b - v0.b)});
    const float fogMost = std::max({v0.fog, v1.fog, v2.fog});
    const float fogChange = fogMost - std::min({v0.fog, v1.fog, v2.fog});
    t.bright = highest > 255.f;
    // Colour times 1 - fog is off by a quarter of this between the corners,
    // and the limit for bright light holds for one amount of fog.
    if (change * fogChange > 16.f || highest > 1000.f ||
        (t.bright && fogChange > 0.04f)) {
        return Planes::Float;
    }

    const float x1 = v1.x - v0.x, y1 = v1.y - v0.y;
    const float x2 = v2.x - v0.x, y2 = v2.y - v0.y;
    // The pixel near corner a that is on the screen.
    auto startPixel = [](float corner, int size) {
        return corner > 0.f ? (corner < float(size) ? int(corner) : size - 1) : 0;
    };
    t.pixelX = startPixel(v0.x, w);
    t.pixelY = startPixel(v0.y, h);
    const float toX = float(t.pixelX) + 0.5f - v0.x;
    const float toY = float(t.pixelY) + 0.5f - v0.y;
    auto plane = [&](int slot, const float* c, float steepest) {
        const float d1 = c[1] - c[0], d2 = c[2] - c[0];
        const float gx = (d1 * y2 - d2 * y1) * inv;
        const float gy = (d2 * x1 - d1 * x2) * inv;
        const float first = c[0] + gx * toX + gy * toY;
        // Not for slivers: their planes are too steep for integers.
        if (!(std::fabs(gx) < steepest && std::fabs(gy) < steepest &&
              std::fabs(first) < 2e9f)) {
            return false;
        }
        t.i0[slot] = int32_t(first);
        t.didx[slot] = int32_t(gx);
        t.didy[slot] = int32_t(gy);
        return true;
    };

    constexpr float kOne = float(1 << 20);
    float light[4][3];  // the factors of r, g and b, fog
    for (int i = 0; i < 3; ++i) {
        const float clear = (1.f - v[i]->fog) * (kOne / 255.f);
        // A little up: rounding must not take a factor below 0.
        light[0][i] = v[i]->r * clear + 1024.f;
        light[1][i] = v[i]->g * clear + 1024.f;
        light[2][i] = v[i]->b * clear + 1024.f;
        light[3][i] = v[i]->fog * kOne;
    }
    for (int k = 0; k < 4; ++k) {
        if (!plane(k < 3 ? k + 3 : 7, light[k], float(1 << 26))) {
            return Planes::Float;
        }
    }
    t.i0[6] = int32_t(255.f * (1.f - fogMost) * kOne);

    // Texture coordinates may be linear on the screen when the triangle is
    // small, or its corners are about as far away.
    const float nearest = std::max({v0.invW, v1.invW, v2.invW});
    const float farthest = std::min({v0.invW, v1.invW, v2.invW});
    if (!(farthest > 1e-9f) || nearest > farthest * 2.f) {
        return Planes::Light;
    }
    const float depth[3] = {1.f / v0.invW, 1.f / v1.invW, 1.f / v2.invW};
    for (int k = 0; k < 2; ++k) {
        const float side = float(k ? s.texture.height : s.texture.width);
        float c[3];
        for (int i = 0; i < 3; ++i) {
            c[i] = (k ? v[i]->vOverW : v[i]->uOverW) * depth[i];
        }
        const float lowest = std::min({c[0], c[1], c[2]});
        const float extent = (std::max({c[0], c[1], c[2]}) - lowest) * side;
        // Halfway between two corners, linear is off by a quarter of this.
        if (!(extent * (nearest - farthest) <= 3.f * farthest) || extent > 4096.f) {
            return Planes::Light;
        }
        const float whole = std::floor(lowest);  // whole repeats of the texture
        for (float& value : c) {
            value = (value - whole) * side * 65536.f;
        }
        if (!plane(k + 1, c, float(1 << 29))) {
            return Planes::Light;
        }
    }
    return Planes::All;
}

void Rasterizer::setUp(Triangle& t, const WaitingState& state) const {
    t.planes = integerPlanes(t, state);
    if (t.planes == Planes::All) {
        return;
    }
    const Vertex &a = t.corners.a, &b = t.corners.b, &c = t.corners.c;
    const float x1 = b.x - a.x, y1 = b.y - a.y, x2 = c.x - a.x, y2 = c.y - a.y;
    float f1[kAttributes], f2[kAttributes];
    int planes = kAttributes;
    if (t.planes == Planes::Float) {
        attributes(a, t.f0);
        attributes(b, f1);
        attributes(c, f2);
    } else {
        t.f0[1] = a.uOverW, f1[1] = b.uOverW, f2[1] = c.uOverW;
        t.f0[2] = a.vOverW, f1[2] = b.vOverW, f2[2] = c.vOverW;
        planes = 3;
    }
    for (int i = 1; i < planes; ++i) {
        const float d1 = f1[i] - t.f0[i];
        const float d2 = f2[i] - t.f0[i];
        t.dfdx[i] = (d1 * y2 - d2 * y1) * t.inv;
        t.dfdy[i] = (d2 * x1 - d1 * x2) * t.inv;
    }
}

Rasterizer::Triangle::Triangle(const Waiting& t) : corners(t) {
    const Vertex &a = t.a, &b = t.b, &c = t.c;
    const float x1 = b.x - a.x, y1 = b.y - a.y, x2 = c.x - a.x, y2 = c.y - a.y;
    const float area = x1 * y2 - x2 * y1;  // Batch leaves out the tiny ones
    inv = area == 0.f ? 0.f : 1.f / area;
    const float d1 = b.invW - a.invW, d2 = c.invW - a.invW;
    f0[0] = a.invW;
    dfdx[0] = (d1 * y2 - d2 * y1) * inv;
    dfdy[0] = (d2 * x1 - d1 * x2) * inv;
    // The edges as slopes. Two triangles that share an edge have the same
    // corners in the same order here, so there is no gap between them.
    longSlope = y2 == 0.f ? 0.f : x2 / y2;
    topSlope = y1 == 0.f ? 0.f : x1 / y1;
    const float y3 = c.y - b.y;
    bottomSlope = y3 == 0.f ? 0.f : (c.x - b.x) / y3;
}

template <class Row>
void Rasterizer::eachRow(const Triangle& t, int yStart, int yEnd, Row&& row) const {
    const Vertex &a = t.corners.a, &b = t.corners.b;
    for (int y = yStart; y < yEnd; ++y) {
        const float py = float(y) + 0.5f;
        const float xLong = a.x + t.longSlope * (py - a.y);
        const float xShort = py < b.y ? a.x + t.topSlope * (py - a.y)
                                      : b.x + t.bottomSlope * (py - b.y);
        const int xStart = std::max(0, ceilInt(std::min(xLong, xShort) - 0.5f));
        const int xEnd = std::min(w, ceilInt(std::max(xLong, xShort) - 0.5f));
        if (xStart < xEnd && !row(y, xStart, xEnd)) {
            return;
        }
    }
}

int Rasterizer::firstVisibleRow(const Triangle& t, int yStart, int yEnd) const {
    const Vertex& a = t.corners.a;
    const float dz = t.dfdx[0];
    int first = yEnd;
    eachRow(t, yStart, yEnd, [&](int y, int xStart, int xEnd) {
        const float* d = zb.data() + size_t(y) * w + xStart;
        const float* const dEnd = d + (xEnd - xStart);
        float z = t.f0[0] + dz * (float(xStart) + 0.5f - a.x) +
                  t.dfdy[0] * (float(y) + 0.5f - a.y);
        do {
            if (z > *d) {
                first = y;
                return false;
            }
            z += dz;
        } while (++d < dEnd);
        return true;
    });
    return first;
}

// The world's normal case: texture * light + fog, opaque or blended, with light
// and fog stepped as integers from the triangle's planes:
//   min(texel * (colour * (1 - fog)), limit) + fog colour * fog
// The values may wrap on the way: at a pixel of the triangle they are right
// again. Texture coordinates are the planes' too, or else exact (u/w divided
// by 1/w) every kRun pixels and linear in between. Blended pixels are mixed in
// RGB565, with 33 steps of alpha.
template <bool Paletted, bool Blended, bool Bright>
uint64_t Rasterizer::integerRows(const WaitingState& state, const Triangle& t,
                                 int yStart, int yEnd) const {
    constexpr int kRun = 16;
    static constexpr float kPart[kRun + 1] = {
        0.f,      1.f,      1.f / 2,  1.f / 3,  1.f / 4,  1.f / 5,
        1.f / 6,  1.f / 7,  1.f / 8,  1.f / 9,  1.f / 10, 1.f / 11,
        1.f / 12, 1.f / 13, 1.f / 14, 1.f / 15, 1.f / 16};
    const Texture& tex = state.texture;
    const uint32_t* const texels = tex.texels;
    const uint8_t* const indices = tex.indices;
    const uint32_t* const palette = tex.palette;
    const int shiftW = state.shiftW, shiftV = 16 - shiftW;
    const uint32_t maskU = uint32_t(tex.width - 1);
    const uint32_t maskV = uint32_t(tex.height - 1) << shiftW;
    const float scaleU = float(tex.width) * 65536.f;
    const float scaleV = float(tex.height) * 65536.f;
    const bool exact = t.planes != Planes::All;
    uint32_t alpha = uint32_t(t.corners.alpha);
    alpha += alpha >> 7;  // 0..256
    const float originX = t.corners.a.x, originY = t.corners.a.y;
    const int pixelX = t.pixelX, pixelY = t.pixelY;
    const float dz = t.dfdx[0];
    const uint32_t dmr = uint32_t(t.didx[3]), dmg = uint32_t(t.didx[4]),
                   dmb = uint32_t(t.didx[5]);
    const uint32_t limit = uint32_t(t.i0[6]);
    const uint32_t fogR = uint32_t(clampByte(state.st.fogR)),
                   fogG = uint32_t(clampByte(state.st.fogG)),
                   fogB = uint32_t(clampByte(state.st.fogB));
    const uint32_t dfog = uint32_t(t.didx[7]);
    const uint32_t dkr = fogR * dfog, dkg = fogG * dfog, dkb = fogB * dfog;
    auto lit = [limit](uint32_t value, uint32_t factor) {
        const uint32_t l = value * factor;
        return Bright && l > limit ? limit : l;
    };
    uint64_t drawn = 0;

    eachRow(t, yStart, yEnd, [&](int y, int xStart, int xEnd) {
        uint16_t* const crow = fb.data() + size_t(y) * w;
        float* const zrow = zb.data() + size_t(y) * w;
        const float dy = float(y) + 0.5f - originY;
        const uint32_t down = uint32_t(y - pixelY);
        float zStart = t.f0[0] + dz * (float(xStart) + 0.5f - originX) + t.dfdy[0] * dy;
        for (int x = xStart; x < xEnd;) {
            const int n = exact ? std::min(kRun, xEnd - x) : xEnd - x;
            const float zNext = zStart + dz * float(n);
            float* d = zrow + x;
            float* const dEnd = d + n;
            float z = zStart;
            while (d < dEnd && !(z > *d)) {
                z += dz;
                ++d;
            }
            if (d == dEnd) {  // all hidden
                x += n;
                zStart = zNext;
                continue;
            }
            const uint32_t skip = uint32_t(d - (zrow + x));
            const uint32_t right = uint32_t(x - pixelX) + skip;
            auto at = [&](int i) {
                return uint32_t(t.i0[i]) + uint32_t(t.didx[i]) * right +
                       uint32_t(t.didy[i]) * down;
            };
            uint32_t u, v, du, dv;
            if (exact) {
                // One division for both ends of the run.
                const float dx = float(x) + 0.5f - originX;
                const float zEnd = zNext > 1e-9f ? zNext : zStart;
                const float both = 1.f / (zStart * zEnd);
                const float wStart = both * zEnd, wEnd = both * zStart;
                const float uw = t.f0[1] + t.dfdx[1] * dx + t.dfdy[1] * dy;
                const float vw = t.f0[2] + t.dfdx[2] * dx + t.dfdy[2] * dy;
                float u0 = uw * wStart, v0 = vw * wStart;
                const float u1 = (uw + t.dfdx[1] * float(n)) * wEnd;
                const float v1 = (vw + t.dfdx[2] * float(n)) * wEnd;
                du = uint32_t(int32_t((u1 - u0) * kPart[n] * scaleU));
                dv = uint32_t(int32_t((v1 - v0) * kPart[n] * scaleV));
                // Keep the 16.16 values small: drop whole texture repeats.
                u0 -= float(int(u0));
                v0 -= float(int(v0));
                u = uint32_t(int32_t(u0 * scaleU)) + du * skip;
                v = uint32_t(int32_t(v0 * scaleV)) + dv * skip;
            } else {
                u = at(1), v = at(2);
                du = uint32_t(t.didx[1]), dv = uint32_t(t.didx[2]);
            }
            uint32_t mr = at(3), mg = at(4), mb = at(5);
            const uint32_t fog = at(7);
            // A quarter of a step up: rounding must not take a channel below 0.
            constexpr uint32_t kUp = 1u << 18;
            uint32_t kr = fogR * fog + kUp, kg = fogG * fog + kUp,
                     kb = fogB * fog + kUp;
            uint16_t* c = crow + x + skip;
            for (;;) {
                if (z > *d) {
                    const uint32_t i = ((v >> shiftV) & maskV) | ((u >> 16) & maskU);
                    const uint32_t p = Paletted ? palette[indices[i]] : texels[i];
                    const uint32_t a = Blended ? ((p >> 24) * alpha) >> 8 : p >> 24;
                    if (a >= 2) {  // the shader drops alpha <= 1/255
                        uint32_t colour =
                            (((lit(p & 0xFF, mr) + kr) >> 12) & 0xF800u) |
                            (((lit((p >> 8) & 0xFF, mg) + kg) >> 17) & 0x07E0u) |
                            ((lit((p >> 16) & 0xFF, mb) + kb) >> 23);
                        if (Blended && a < 252) {
                            colour = mix565(colour, *c, (a + 4) >> 3);
                        }
                        *c = uint16_t(colour);
                        *d = z;
                        ++drawn;
                    }
                }
                if (++d == dEnd) break;
                ++c;
                z += dz;
                u += du;
                v += dv;
                mr += dmr;
                mg += dmg;
                mb += dmb;
                kr += dkr;
                kg += dkg;
                kb += dkb;
            }
            x += n;
            zStart = zNext;
        }
        return true;
    });
    return drawn;
}

// The rows yStart to yEnd (not included) of one triangle.
uint64_t Rasterizer::rows(const WaitingState& state, const Triangle& t,
                          int yStart, int yEnd) const {
    if (t.planes != Planes::Float) {
        using Rows = uint64_t (Rasterizer::*)(const WaitingState&, const Triangle&,
                                              int, int) const;
        static constexpr Rows kRows[8] = {
            &Rasterizer::integerRows<false, false, false>,
            &Rasterizer::integerRows<false, false, true>,
            &Rasterizer::integerRows<false, true, false>,
            &Rasterizer::integerRows<false, true, true>,
            &Rasterizer::integerRows<true, false, false>,
            &Rasterizer::integerRows<true, false, true>,
            &Rasterizer::integerRows<true, true, false>,
            &Rasterizer::integerRows<true, true, true>,
        };
        const int which = (state.texture.indices ? 4 : 0) |
                          (state.st.blend != Blend::None ? 2 : 0) | (t.bright ? 1 : 0);
        return (this->*kRows[which])(state, t, yStart, yEnd);
    }
    const State& st = state.st;
    const Texture* tex = &state.texture;
    const bool textured = state.textured;
    const float tw = textured ? float(tex->width) : 0.f;
    const float th = textured ? float(tex->height) : 0.f;
    const float* f0 = t.f0;
    const float* dfdx = t.dfdx;
    const float* dfdy = t.dfdy;
    const float originX = t.corners.a.x, originY = t.corners.a.y;
    uint64_t drawn = 0;

    eachRow(t, yStart, yEnd, [&](int y, int xStart, int xEnd) {
        const float py = float(y) + 0.5f;
        uint16_t* crow = fb.data() + size_t(y) * w;
        float* zrow = zb.data() + size_t(y) * w;
        float f[kAttributes];
        const float dx = float(xStart) + 0.5f - originX;
        const float dy = py - originY;
        for (int i = 0; i < kAttributes; ++i) {
            f[i] = f0[i] + dfdx[i] * dx + dfdy[i] * dy;
        }

        if (state.powerOfTwo) {
            if (tex->indices) {
                drawn += span<true>(state, f, dfdx, xStart, xEnd, crow, zrow);
            } else {
                drawn += span<false>(state, f, dfdx, xStart, xEnd, crow, zrow);
            }
            return true;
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
        return true;
    });
    return drawn;
}

}  // namespace soft
