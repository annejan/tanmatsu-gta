#include "render/SoftRasterizer.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <utility>

/// For lambdas: as a function of its own, one reads all it captured from memory
/// again for each row.
#define RW_ALWAYS_INLINE __attribute__((always_inline))

namespace soft {

namespace {
void attributes(const Point& p, const Shade& v, float* out) {
    out[0] = p.invW;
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

/// One instruction each on the badge, where std::max() of a list goes through
/// memory and branches.
inline float least(float a, float b) {
#if defined(__riscv_flen)
    return __builtin_fminf(a, b);
#else
    return b < a ? b : a;
#endif
}
inline float most(float a, float b) {
#if defined(__riscv_flen)
    return __builtin_fmaxf(a, b);
#else
    return a < b ? b : a;
#endif
}
inline float least(float a, float b, float c) {
    return least(least(a, b), c);
}
inline float most(float a, float b, float c) {
    return most(most(a, b), c);
}

/// The first row whose centre lies at or below y.
inline int firstRow(float y) {
    return ceilInt(y - 0.5f);
}

/// Parts of 1 (1 << 20) in which flatRows() counts light and fog: a quarter of
/// a level of RGB565's 32 at most beside the real value.
constexpr int kLightStep = 14;
/// Light and fog, in the same parts, that vary by this much count as the same:
/// from their middle that is half a level of the 32 at most.
constexpr float kFlat = float(1 << 20) / 32.f;
constexpr uint32_t kLightOne = 1u << (20 - kLightStep);

/// A depth in front of everything.
constexpr float kCovered = 1e30f;

// What drawBands() hands out. Static, so it sits in internal RAM on the
// badge; only one flush() runs at a time.
std::atomic<int> nextBand;
std::atomic<uint32_t> pixelsDrawn;
std::atomic<int> nextPalettes;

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

/// Two pixels per store.
inline void fillRow(uint16_t* p, int n, uint16_t colour) {
    if (n > 0 && (reinterpret_cast<uintptr_t>(p) & 2)) {
        *p++ = colour;
        --n;
    }
    const uint32_t two = uint32_t(colour) << 16 | colour;
    auto* q = reinterpret_cast<uint32_t*>(p);
    for (; n >= 8; n -= 8, q += 4) {
        q[0] = two, q[1] = two, q[2] = two, q[3] = two;
    }
    p = reinterpret_cast<uint16_t*>(q);
    for (; n > 0; --n) *p++ = colour;
}

/// 1 / i, for runs of pixels.
constexpr float kPart[17] = {
    0.f,      1.f,      1.f / 2,  1.f / 3,  1.f / 4,  1.f / 5,
    1.f / 6,  1.f / 7,  1.f / 8,  1.f / 9,  1.f / 10, 1.f / 11,
    1.f / 12, 1.f / 13, 1.f / 14, 1.f / 15, 1.f / 16};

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
    vertexCount = 0;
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

void Batch::growVertices() {
    const std::size_t more = std::min(kMaxVertices, std::max<std::size_t>(1024, vertexCapacity * 2));
    std::unique_ptr<Point[]> morePoints(new Point[more]);
    std::unique_ptr<Shade[]> moreShades(new Shade[more]);
    std::copy(points.get(), points.get() + vertexCount, morePoints.get());
    std::copy(shades.get(), shades.get() + vertexCount, moreShades.get());
    points = std::move(morePoints);
    shades = std::move(moreShades);
    vertexCapacity = more;
}

void Batch::setState(const State& st) {
    WaitingState s;
    s.st = st;
    facing = float(st.facing);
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
              (st.depthWrite || st.blend != Blend::None) && !st.alphaOnly;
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

struct Rasterizer::LitPalettes {
    static constexpr unsigned kEntries = 4;
    static constexpr uint32_t kOpaque = 256;
    struct Key {
        const uint32_t* palette;
        uint32_t light;  ///< r, g and b, 10 bits each
        uint32_t fog;    ///< how much, then its r, g and b, 8 bits each
        uint32_t alpha;  ///< 0 to 255, or kOpaque
        bool operator==(const Key& o) const {
            return light == o.light && palette == o.palette && fog == o.fog &&
                   alpha == o.alpha;
        }
    };
    Key keys[kEntries];
    /// For each colour of the palette the RGB565 colour on the screen, and
    /// above it how much of it, 1 to 32. 0: not drawn.
    uint32_t lit[kEntries][256];
    unsigned next;

    void light(unsigned entry, int colours);

    void clear() {
        for (Key& key : keys) key = {};
        next = 0;
    }
};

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

void Rasterizer::clearRows(const uint16_t* rowColours, int coveredRows) {
    std::copy(rowColours, rowColours + h, clearColours.begin());
    clearWaiting = true;
    // At once, not with the bands: maybeVisible() may come first.
    std::fill(blocks.begin(), blocks.end(), Block{});
    covered = coveredRows;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const int top = int(i) / blocksPerBand * kBandRows;
        if (std::min(h, top + kBandRows) <= covered || top >= h - covered) {
            blocks[i].farthest = kCovered;
        }
    }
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
    // The bands with the most triangles first: the core that takes the
    // last one then waits less for the other.
    const int bands = (h + kBandRows - 1) / kBandRows;
    bandOrder.resize(size_t(bands));
    bandWork.resize(size_t(bands));
    for (int band = 0; band < bands; ++band) {
        uint32_t work = 0;
        for (const Batch* batch : drawing) work += uint32_t(batch->bins[size_t(band)].size());
        bandWork[size_t(band)] = work;
        // Insertion, stable: std::stable_sort would allocate.
        int at = band;
        for (; at > 0 && bandWork[bandOrder[size_t(at - 1)]] < work; --at) {
            bandOrder[size_t(at)] = bandOrder[size_t(at - 1)];
        }
        bandOrder[size_t(at)] = uint8_t(band);
    }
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
    // Static for the same reason as nextBand. No more than two cores draw.
    static LitPalettes palettes[2];
    LitPalettes& own = palettes[nextPalettes.fetch_add(1) & 1];
    own.clear();  // a palette may have changed since the last picture
    uint32_t drawn = 0;
    for (;;) {
        const int next = nextBand.fetch_add(1);
        if (next >= int(bandOrder.size())) break;
        drawn += uint32_t(drawBand(bandOrder[size_t(next)], own));
    }
    pixelsDrawn += drawn;
}

RW_ALWAYS_INLINE inline int Rasterizer::blockAt(float x) const {
    // Between 0 and the last pixel: no sign to divide, no test for the last
    // block. Gives what x <= 0 ? 0 : min(blocks - 1, int(min(x, w)) / kBlock)
    // gives.
    return int(unsigned(int(most(least(x, float(w - 1)), 0.f))) / unsigned(kBlock));
}

// The farthest depth in a block, or a value at or below `enough` as soon as
// one is found.
float Rasterizer::farthestOf(int block, int band, float enough) const {
    const int x0 = block * kBlock, x1 = std::min(w, x0 + kBlock);
    const int y0 = band * kBandRows, y1 = std::min(h, y0 + kBandRows);
    float farthest = 1e30f;
    for (int y = y0; y < y1; ++y) {
        const float* z = zb.data() + size_t(y) * w + x0;
        const float* const end = z + (x1 - x0);
        for (; z + 4 <= end; z += 4) {
            farthest = least(farthest, least(least(z[0], z[1]), least(z[2], z[3])));
        }
        for (; z < end; ++z) {
            farthest = least(farthest, *z);
        }
        if (farthest <= enough) break;
    }
    return farthest;
}

RW_ALWAYS_INLINE inline bool Rasterizer::blockHidden(Block& block, int b, int band,
                                                     float nearest) const {
    if (nearest <= block.farthest) {
        return true;
    }
    return block.changed >= kBlock * kBandRows / 8 && rescanHides(block, b, band, nearest);
}

bool Rasterizer::rescanHides(Block& block, int b, int band, float nearest) const {
    block.changed = 0;
    const float farthest = farthestOf(b, band, nearest);
    if (farthest <= nearest) {  // the scan stops at `nearest` too
        return false;
    }
    block.farthest = farthest;
    return true;
}

RW_ALWAYS_INLINE inline bool Rasterizer::bandHidden(const Point& a, const Point& b,
                                                    const Point& c, int band, int b0,
                                                    int b1) const {
    // None of the triangle is nearer than its nearest corner. A little
    // nearer, for the rounding in the rows.
    const float nearest = most(a.invW, b.invW, c.invW) * 1.001f;
    for (int b = b0; b <= b1; ++b) {
        if (!blockHidden(blocks[size_t(band * blocksPerBand + b)], b, band, nearest)) {
            return false;
        }
    }
    return true;
}

uint64_t Rasterizer::drawBand(int band, LitPalettes& palettes) const {
    const int top = band * kBandRows, bottom = std::min(h, top + kBandRows);
    if (clearWaiting) {
        for (int y = top; y < bottom; ++y) {
            fillRow(fb.data() + size_t(y) * w, w, clearColours[size_t(y)]);
        }
        std::fill_n(zb.begin() + size_t(top) * w, size_t(bottom - top) * w, 0.f);
        for (int y = top; y < bottom; ++y) {
            if (y < covered || y >= h - covered) {
                std::fill_n(zb.begin() + size_t(y) * w, w, kCovered);
            }
        }
    }
    uint64_t drawn = 0;
    for (const Batch* batch : drawing) {
        int current = -1;
        WaitingState state;
        const Point* const points = batch->points.get();
        for (const uint16_t i : batch->bins[size_t(band)]) {
            const Waiting& waiting = batch->waiting[i];
            const Point &a = points[waiting.a], &b = points[waiting.b], &c = points[waiting.c];
            const int b0 = blockAt(least(a.x, b.x, c.x));
            const int b1 = blockAt(most(a.x, b.x, c.x));
            if (waiting.state != current) {
                current = waiting.state;
                state = batch->states[waiting.state];
                state.st.texture = &state.texture;
            }
            if (state.st.depthTest && bandHidden(a, b, c, band, b0, b1)) {
                continue;
            }
            const Corners t{a, b, c, waiting, batch->shades.get()};
            Triangle triangle(t);
            int yStart = std::max(top, firstRow(a.y));
            const int yEnd = std::min(bottom, firstRow(c.y));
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
            const uint64_t n = rows(state, triangle, yStart, yEnd, palettes);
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

bool Rasterizer::bandHidden(const Triangle& t, int band, int b0, int b1) const {
    const Point &a = t.corners.a, &b = t.corners.b, &c = t.corners.c;
    const float corners = most(a.invW, b.invW, c.invW);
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

bool Batch::mayCover(const Point& v0, const Point& v1, const Point& v2) const {
    const float top = least(v0.y, v1.y, v2.y);
    const float bottom = most(v0.y, v1.y, v2.y);
    if (firstRow(top) >= firstRow(bottom) || bottom <= 0.5f || top > float(h) - 0.5f) {
        return false;
    }
    const float left = least(v0.x, v1.x, v2.x);
    const float right = most(v0.x, v1.x, v2.x);
    if (ceilInt(left - 0.5f) >= ceilInt(right - 0.5f) || right <= 0.f ||
        left >= float(w)) {
        return false;
    }
    const float area =
        (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    return std::fabs(area) >= 1e-6f && area * facing >= 0.f;
}

void Batch::add(uint16_t v0, uint16_t v1, uint16_t v2) {
    uint16_t a = v0, b = v1, c = v2;
    float ay = points[a].y, by = points[b].y, cy = points[c].y;
    if (ay > by) std::swap(a, b), std::swap(ay, by);
    if (by > cy) std::swap(b, c), std::swap(by, cy);
    if (ay > by) std::swap(a, b), std::swap(ay, by);

    // Rows whose centre lies in [a.y, c.y).
    const int yStart = std::max(0, firstRow(ay));
    const int yEnd = std::min(h, firstRow(cy));
    if (count == capacity) grow();

    const uint16_t index = uint16_t(count++);
    Waiting& t = waiting[index];
    t.a = a, t.b = b, t.c = c;
    t.state = uint16_t(states.size() - 1);
    const float alpha = shades[a].a;
    t.alpha = alpha == shades[b].a && alpha == shades[c].a ? int16_t(clampByte(alpha)) : int16_t(-1);

    for (int band = yStart / kBandRows; band <= (yEnd - 1) / kBandRows; ++band) {
        bins[size_t(band)].push_back(index);
    }
}

// Works out light and fog, and when it can the texture coordinates, as integer
// planes. Float: the state, or the light, needs more than integerRows() does.
Rasterizer::Planes Rasterizer::integerPlanes(Triangle& t,
                                             const WaitingState& s) const {
    const int alpha = t.corners.alpha();
    if (!s.plain || (s.st.blend == Blend::None ? alpha != 255 : alpha < 0)) {
        return Planes::Float;
    }
    const Point &v0 = t.corners.a, &v1 = t.corners.b, &v2 = t.corners.c;
    const Shade &s0 = t.corners.shadeA(), &s1 = t.corners.shadeB(), &s2 = t.corners.shadeC();
    const float inv = t.inv;
    const float highest =
        most(most(s0.r, s0.g, s0.b), most(s1.r, s1.g, s1.b), most(s2.r, s2.g, s2.b));
    const float change =
        most(most(std::fabs(s1.r - s0.r), std::fabs(s1.g - s0.g), std::fabs(s1.b - s0.b)),
             most(std::fabs(s2.r - s0.r), std::fabs(s2.g - s0.g), std::fabs(s2.b - s0.b)));
    const float fogMost = most(s0.fog, s1.fog, s2.fog);
    const float fogChange = fogMost - least(s0.fog, s1.fog, s2.fog);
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
    auto plane = [&](int slot, float c0, float c1, float c2, float steepest) RW_ALWAYS_INLINE {
        const float d1 = c1 - c0, d2 = c2 - c0;
        const float gx = (d1 * y2 - d2 * y1) * inv;
        const float gy = (d2 * x1 - d1 * x2) * inv;
        const float first = c0 + gx * toX + gy * toY;
        // Not for slivers: their planes are too steep for integers.
        if (!(most(std::fabs(gx), std::fabs(gy)) < steepest && std::fabs(first) < 2e9f)) {
            return false;
        }
        t.i0[slot] = int32_t(first);
        t.didx[slot] = int32_t(gx);
        t.didy[slot] = int32_t(gy);
        return true;
    };

    constexpr float kOne = float(1 << 20);
    const float clear0 = (1.f - s0.fog) * (kOne / 255.f);
    const float clear1 = (1.f - s1.fog) * (kOne / 255.f);
    const float clear2 = (1.f - s2.fog) * (kOne / 255.f);
    constexpr float kSteep = float(1 << 26);
    // A little up: rounding must not take a factor below 0.
    if (!plane(3, s0.r * clear0 + 1024.f, s1.r * clear1 + 1024.f, s2.r * clear2 + 1024.f, kSteep) ||
        !plane(4, s0.g * clear0 + 1024.f, s1.g * clear1 + 1024.f, s2.g * clear2 + 1024.f, kSteep) ||
        !plane(5, s0.b * clear0 + 1024.f, s1.b * clear1 + 1024.f, s2.b * clear2 + 1024.f, kSteep) ||
        !plane(7, s0.fog * kOne, s1.fog * kOne, s2.fog * kOne, kSteep)) {
        return Planes::Float;
    }
    t.i0[6] = int32_t(255.f * (1.f - fogMost) * kOne);
    // Light and fog stand still for a run of pixels, as long as that makes a
    // step of less than half a level of RGB565's 32.
    const int32_t steepest =
        std::max(std::max(std::abs(t.didx[3]), std::abs(t.didx[4])),
                 std::max(std::abs(t.didx[5]), std::abs(t.didx[7])));
    constexpr int32_t kStep = (1 << 20) / 64;
    t.lightRun = steepest * 16 <= kStep ? 16 : steepest * 8 <= kStep ? 8 : 4;

    // Texture coordinates may be linear on the screen when the triangle is
    // small, or its corners are about as far away.
    const float nearest = most(v0.invW, v1.invW, v2.invW);
    const float farthest = least(v0.invW, v1.invW, v2.invW);
    if (!(farthest > 1e-9f) || nearest > farthest * 2.f) {
        return Planes::Light;
    }
    const float w0 = 1.f / v0.invW, w1 = 1.f / v1.invW, w2 = 1.f / v2.invW;
    auto texture = [&](int slot, float c0, float c1, float c2, float side) RW_ALWAYS_INLINE {
        const float lowest = least(c0, c1, c2);
        const float extent = (most(c0, c1, c2) - lowest) * side;
        // Halfway between two corners, linear is off by a quarter of this.
        if (!(extent * (nearest - farthest) <= 3.f * farthest) || extent > 4096.f) {
            return false;
        }
        const float whole = std::floor(lowest);  // whole repeats of the texture
        const float scale = side * 65536.f;
        return plane(slot, (c0 - whole) * scale, (c1 - whole) * scale, (c2 - whole) * scale,
                     float(1 << 29));
    };
    if (!texture(1, s0.uOverW * w0, s1.uOverW * w1, s2.uOverW * w2, float(s.texture.width)) ||
        !texture(2, s0.vOverW * w0, s1.vOverW * w1, s2.vOverW * w2, float(s.texture.height))) {
        return Planes::Light;
    }
    return Planes::All;
}

void Rasterizer::setUp(Triangle& t, const WaitingState& state) const {
    t.planes = integerPlanes(t, state);
    if (t.planes == Planes::All) {
        return;
    }
    const Point &a = t.corners.a, &b = t.corners.b, &c = t.corners.c;
    const Shade &sa = t.corners.shadeA(), &sb = t.corners.shadeB(), &sc = t.corners.shadeC();
    const float x1 = b.x - a.x, y1 = b.y - a.y, x2 = c.x - a.x, y2 = c.y - a.y;
    float f1[kAttributes], f2[kAttributes];
    int planes = kAttributes;
    if (t.planes == Planes::Float) {
        attributes(a, sa, t.f0);
        attributes(b, sb, f1);
        attributes(c, sc, f2);
    } else {
        t.f0[1] = sa.uOverW, f1[1] = sb.uOverW, f2[1] = sc.uOverW;
        t.f0[2] = sa.vOverW, f1[2] = sb.vOverW, f2[2] = sc.vOverW;
        planes = 3;
    }
    for (int i = 1; i < planes; ++i) {
        const float d1 = f1[i] - t.f0[i];
        const float d2 = f2[i] - t.f0[i];
        t.dfdx[i] = (d1 * y2 - d2 * y1) * t.inv;
        t.dfdy[i] = (d2 * x1 - d1 * x2) * t.inv;
    }
}

Rasterizer::Triangle::Triangle(const Corners& t) : corners(t) {
    const Point &a = t.a, &b = t.b, &c = t.c;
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
RW_ALWAYS_INLINE inline void Rasterizer::eachRow(const Triangle& t, int yStart, int yEnd, Row&& row) const {
    const Point &a = t.corners.a, &b = t.corners.b;
    // Corner b, and with it both short edges, is on one side of the long one.
    const bool longLeft = a.x + t.longSlope * (b.y - a.y) < b.x;
    const float limit = float(w);
    float py = float(yStart) + 0.5f;
    for (int y = yStart; y < yEnd; ++y, py += 1.f) {
        const float down = py - a.y;
        const float xLong = a.x + t.longSlope * down;
        const float xShort = py < b.y ? a.x + t.topSlope * down
                                      : b.x + t.bottomSlope * (py - b.y);
        const float left = longLeft ? xLong : xShort;
        const float right = longLeft ? xShort : xLong;
        const int xStart = ceilInt(most(left - 0.5f, 0.f));
        const int xEnd = ceilInt(least(right - 0.5f, limit));
        if (xStart < xEnd && !row(y, xStart, xEnd)) {
            return;
        }
    }
}

int Rasterizer::firstVisibleRow(const Triangle& t, int yStart, int yEnd) const {
    const Point& a = t.corners.a;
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
// and fog as integers from the triangle's planes:
//   min(texel * (colour * (1 - fog)), limit) + fog colour * fog
// The values may wrap on the way: at a pixel of the triangle they are right
// again. A row is drawn in runs of at most kRun pixels. Light and fog stand
// still in a run, with their value at its middle: stepping them took six more
// registers than there are, so each pixel spent half its time on loads and
// stores. Texture coordinates are the planes' too, or else exact (u/w divided
// by 1/w) at the ends of a run and linear in between. Blended pixels are mixed
// in RGB565, with 33 steps of alpha.
template <bool Paletted, bool Blended, bool Bright>
uint64_t Rasterizer::integerRows(const WaitingState& state, const Triangle& t,
                                 int yStart, int yEnd) const {
    const Texture& tex = state.texture;
    const uint32_t* const texels = Paletted ? tex.palette : tex.texels;
    const uint8_t* const indices = tex.indices;
    const uint32_t shiftV = uint32_t(16 - state.shiftW);
    const uint32_t maskU = uint32_t(tex.width - 1);
    const uint32_t maskV = uint32_t(tex.height - 1) << state.shiftW;
    const float scaleU = float(tex.width) * 65536.f;
    const float scaleV = float(tex.height) * 65536.f;
    const bool exact = t.planes != Planes::All;
    uint32_t alpha = uint32_t(t.corners.alpha());
    alpha += alpha >> 7;  // 0..256
    const float originX = t.corners.a.x, originY = t.corners.a.y;
    const int pixelX = t.pixelX;
    const float dz = t.dfdx[0];
    const int run = t.lightRun;
    const bool depthWrite = state.st.depthWrite;
    const uint32_t limit = uint32_t(t.i0[6]);
    const uint32_t fogR = uint32_t(clampByte(state.st.fogR)),
                   fogG = uint32_t(clampByte(state.st.fogG)),
                   fogB = uint32_t(clampByte(state.st.fogB));
    const uint32_t dmr = uint32_t(t.didx[3]), dmg = uint32_t(t.didx[4]),
                   dmb = uint32_t(t.didx[5]), dfog = uint32_t(t.didx[7]);
    uint32_t drawn = 0;

    eachRow(t, yStart, yEnd, [&](int y, int xStart, int xEnd) RW_ALWAYS_INLINE {
        const float dy = float(y) + 0.5f - originY;
        float z = t.f0[0] + dz * (float(xStart) + 0.5f - originX) + t.dfdy[0] * dy;
        float* d = zb.data() + size_t(y) * w + xStart;
        float* const rowEnd = d + (xEnd - xStart);
        while (!(z > *d)) {
            z += dz;
            if (++d == rowEnd) {
                return true;  // all hidden
            }
        }
        int left = int(rowEnd - d);
        const int x = xEnd - left;
        uint16_t* c = fb.data() + size_t(y) * w + x;

        // The values at the first visible pixel.
        const uint32_t right = uint32_t(x - pixelX), down = uint32_t(y - t.pixelY);
        auto at = [&](int i) RW_ALWAYS_INLINE {
            return uint32_t(t.i0[i]) + uint32_t(t.didx[i]) * right +
                   uint32_t(t.didy[i]) * down;
        };
        uint32_t lightR = at(3), lightG = at(4), lightB = at(5), fog = at(7);
        uint32_t u = 0, v = 0, du = 0, dv = 0;
        float uw = 0.f, vw = 0.f;
        if (exact) {
            const float dx = float(x) + 0.5f - originX;
            uw = t.f0[1] + t.dfdx[1] * dx + t.dfdy[1] * dy;
            vw = t.f0[2] + t.dfdx[2] * dx + t.dfdy[2] * dy;
        } else {
            u = at(1), v = at(2);
            du = uint32_t(t.didx[1]), dv = uint32_t(t.didx[2]);
        }
        do {
            const int n = left < run ? left : run;
            if (exact) {
                // One division for both ends of the run.
                const float zNext = z + dz * float(n);
                const float zEnd = zNext > 1e-9f ? zNext : z;
                const float both = 1.f / (z * zEnd);
                const float wStart = both * zEnd, wEnd = both * z;
                float u0 = uw * wStart, v0 = vw * wStart;
                uw += t.dfdx[1] * float(n);
                vw += t.dfdx[2] * float(n);
                du = uint32_t(int32_t((uw * wEnd - u0) * kPart[n] * scaleU));
                dv = uint32_t(int32_t((vw * wEnd - v0) * kPart[n] * scaleV));
                // Keep the 16.16 values small: drop whole texture repeats.
                u0 -= float(int(u0));
                v0 -= float(int(v0));
                u = uint32_t(int32_t(u0 * scaleU));
                v = uint32_t(int32_t(v0 * scaleV));
            }
            // Half a run on, rounded down, for the light in the middle.
            const uint32_t middle = uint32_t(n - 1) >> 1;
            const uint32_t mr = lightR + dmr * middle, mg = lightG + dmg * middle,
                           mb = lightB + dmb * middle;
            // A quarter of a step up: rounding must not take a channel below 0.
            constexpr uint32_t kUp = 1u << 18;
            const uint32_t f = fog + dfog * middle;
            const uint32_t kr = fogR * f + kUp, kg = fogG * f + kUp, kb = fogB * f + kUp;
            float* const dEnd = d + n;
            uint32_t missed = 0;
            do {
                if (z > *d) {
                    const uint32_t i = ((v >> shiftV) & maskV) | ((u >> 16) & maskU);
                    const uint32_t p = texels[Paletted ? indices[i] : i];
                    const uint32_t a = Blended ? ((p >> 24) * alpha) >> 8 : 0;
                    // The shader drops alpha <= 1/255.
                    if (Blended ? a >= 2 : p >= 2u << 24) {
                        uint32_t r = (p & 0xFF) * mr, g = ((p >> 8) & 0xFF) * mg,
                                 b = ((p >> 16) & 0xFF) * mb;
                        if (Bright) {
                            r = r > limit ? limit : r;
                            g = g > limit ? limit : g;
                            b = b > limit ? limit : b;
                        }
                        uint32_t colour = (((r + kr) >> 23) << 11) |
                                          (((g + kg) >> 22) << 5) |
                                          ((b + kb) >> 23);
                        if (Blended && a < 252) {
                            colour = mix565(colour, *c, (a + 4) >> 3);
                        }
                        *c = uint16_t(colour);
                        if (!Blended || depthWrite) {
                            *d = z;
                        }
                    } else {
                        ++missed;
                    }
                } else {
                    ++missed;
                }
                z += dz;
                u += du;
                v += dv;
                ++c;
            } while (++d != dEnd);
            drawn += uint32_t(n) - missed;
            left -= n;
            lightR += dmr * uint32_t(n);
            lightG += dmg * uint32_t(n);
            lightB += dmb * uint32_t(n);
            fog += dfog * uint32_t(n);
        } while (left);
        return true;
    });
    return drawn;
}

void Rasterizer::LitPalettes::light(unsigned entry, int colours) {
    const Key key = keys[entry];
    const uint32_t mr = key.light >> 20, mg = key.light >> 10 & 1023, mb = key.light & 1023;
    const uint32_t fog = key.fog >> 24;
    // 255 is kLightOne * 255 here, and a little more than that still fits.
    const uint32_t limit = 255 * (kLightOne - fog);
    const uint32_t kr = (key.fog >> 16 & 255) * fog, kg = (key.fog >> 8 & 255) * fog,
                   kb = (key.fog & 255) * fog;
    constexpr int kTo8 = 20 - kLightStep;
    const uint32_t alpha = key.alpha + (key.alpha >> 7);  // 0..256
    uint32_t* const out = lit[entry];
    for (int i = 0; i < colours; ++i) {
        const uint32_t p = key.palette[i];
        // The shader drops alpha <= 1/255.
        uint32_t part = p >= 2u << 24 ? 32 : 0;
        if (key.alpha != kOpaque) {
            const uint32_t a = ((p >> 24) * alpha) >> 8;
            part = a < 2 ? 0 : (a + 4) >> 3;
        }
        if (part == 0) {
            out[i] = 0;
            continue;
        }
        uint32_t r = (p & 0xFF) * mr, g = (p >> 8 & 0xFF) * mg, b = (p >> 16 & 0xFF) * mb;
        r = r > limit ? limit : r;
        g = g > limit ? limit : g;
        b = b > limit ? limit : b;
        out[i] = part << 16 | (r + kr) >> (kTo8 + 3) << 11 | (g + kg) >> (kTo8 + 2) << 5 |
                 (b + kb) >> (kTo8 + 3);
    }
}

// lit: from LitPalettes.
template <bool Exact, bool Blended>
uint64_t Rasterizer::litRows(const WaitingState& state, const Triangle& t,
                             const uint32_t* lit, int yStart, int yEnd) const {
    constexpr int kRun = 16;
    const Texture& tex = state.texture;
    const uint8_t* const indices = tex.indices;
    const uint32_t shiftV = uint32_t(16 - state.shiftW);
    const uint32_t maskU = uint32_t(tex.width - 1);
    const uint32_t maskV = uint32_t(tex.height - 1) << state.shiftW;
    const float scaleU = float(tex.width) * 65536.f;
    const float scaleV = float(tex.height) * 65536.f;
    const float originX = t.corners.a.x, originY = t.corners.a.y;
    const float dz = t.dfdx[0];
    const bool depthWrite = state.st.depthWrite;
    uint32_t drawn = 0;

    eachRow(t, yStart, yEnd, [&](int y, int xStart, int xEnd) RW_ALWAYS_INLINE {
        const float dy = float(y) + 0.5f - originY;
        float z = t.f0[0] + dz * (float(xStart) + 0.5f - originX) + t.dfdy[0] * dy;
        float* d = zb.data() + size_t(y) * w + xStart;
        float* const rowEnd = d + (xEnd - xStart);
        while (!(z > *d)) {
            z += dz;
            if (++d == rowEnd) {
                return true;  // all hidden
            }
        }
        int left = int(rowEnd - d);
        const int x = xEnd - left;
        uint16_t* c = fb.data() + size_t(y) * w + x;

        uint32_t u, v, du, dv;
        float uw, vw;
        if (Exact) {
            const float dx = float(x) + 0.5f - originX;
            uw = t.f0[1] + t.dfdx[1] * dx + t.dfdy[1] * dy;
            vw = t.f0[2] + t.dfdx[2] * dx + t.dfdy[2] * dy;
        } else {
            const uint32_t right = uint32_t(x - t.pixelX), down = uint32_t(y - t.pixelY);
            du = uint32_t(t.didx[1]), dv = uint32_t(t.didx[2]);
            u = uint32_t(t.i0[1]) + du * right + uint32_t(t.didy[1]) * down;
            v = uint32_t(t.i0[2]) + dv * right + uint32_t(t.didy[2]) * down;
        }
        do {
            const int n = Exact && left > kRun ? kRun : left;
            if (Exact) {
                // As in integerRows().
                const float zNext = z + dz * float(n);
                const float zEnd = zNext > 1e-9f ? zNext : z;
                const float both = 1.f / (z * zEnd);
                const float wStart = both * zEnd, wEnd = both * z;
                float u0 = uw * wStart, v0 = vw * wStart;
                uw += t.dfdx[1] * float(n);
                vw += t.dfdx[2] * float(n);
                du = uint32_t(int32_t((uw * wEnd - u0) * kPart[n] * scaleU));
                dv = uint32_t(int32_t((vw * wEnd - v0) * kPart[n] * scaleV));
                u0 -= float(int(u0));
                v0 -= float(int(v0));
                u = uint32_t(int32_t(u0 * scaleU));
                v = uint32_t(int32_t(v0 * scaleV));
            }
            float* const dEnd = d + n;
            uint32_t missed = 0;
            do {
                if (z > *d) {
                    const uint32_t e = lit[indices[((v >> shiftV) & maskV) | ((u >> 16) & maskU)]];
                    if (e) {
                        uint32_t colour = e;
                        if (Blended && e < (32u << 16)) {
                            colour = mix565(e & 0xFFFF, *c, e >> 16);
                        }
                        *c = uint16_t(colour);
                        if (!Blended || depthWrite) {
                            *d = z;
                        }
                    } else {
                        ++missed;
                    }
                } else {
                    ++missed;
                }
                z += dz;
                u += du;
                v += dv;
                ++c;
            } while (++d != dEnd);
            drawn += uint32_t(n) - missed;
            left -= n;
        } while (Exact && left);
        return true;
    });
    return drawn;
}

bool Rasterizer::flatRows(const WaitingState& state, const Triangle& t, int yStart,
                          int yEnd, LitPalettes& palettes, uint64_t& drawn) const {
    const Point &a = t.corners.a, &b = t.corners.b, &c = t.corners.c;
    const float x0 = most(least(a.x, b.x, c.x), 0.f);
    const float x1 = least(most(a.x, b.x, c.x), float(w));
    const float wide = x1 - x0, high = float(yEnd - yStart);
    const int colours = state.texture.colours;
    // A triangle fills half of the box around it. Small ones cannot make up for
    // the colours that are lit for them. Whether they are lit already must not
    // count: that depends on which core draws what.
    if (!state.texture.indices || colours > 256 || wide * high < float(colours) * 0.5f) {
        return false;
    }
    // From the middle of the box to its sides.
    for (const int i : {3, 4, 5, 7}) {
        if (std::fabs(float(t.didx[i])) * wide + std::fabs(float(t.didy[i])) * high > kFlat) {
            return false;
        }
    }
    const int right = int((x0 + x1) * 0.5f) - t.pixelX;
    const int down = (yStart + yEnd) / 2 - t.pixelY;
    auto at = [&](int i) {
        const uint32_t value = uint32_t(t.i0[i]) + uint32_t(t.didx[i]) * uint32_t(right) +
                               uint32_t(t.didy[i]) * uint32_t(down);
        // The middle may lie outside of the triangle, a little below 0.
        const int32_t steps = (int32_t(value) + (1 << (kLightStep - 1))) >> kLightStep;
        return uint32_t(std::clamp<int32_t>(steps, 0, 1023));
    };
    const uint32_t mr = at(3), mg = at(4), mb = at(5), fog = std::min(at(7), kLightOne);
    const bool blended = state.st.blend != Blend::None;
    const uint32_t fogR = uint32_t(clampByte(state.st.fogR)),
                   fogG = uint32_t(clampByte(state.st.fogG)),
                   fogB = uint32_t(clampByte(state.st.fogB));
    const LitPalettes::Key key = {state.texture.palette, mr << 20 | mg << 10 | mb,
                                  fog << 24 | fogR << 16 | fogG << 8 | fogB,
                                  blended ? uint32_t(t.corners.alpha()) : LitPalettes::kOpaque};
    unsigned entry = 0;
    while (entry < LitPalettes::kEntries && !(palettes.keys[entry] == key)) ++entry;
    if (entry == LitPalettes::kEntries) {
        entry = palettes.next;
        palettes.next = (entry + 1) % LitPalettes::kEntries;
        palettes.keys[entry] = key;
        palettes.light(entry, colours);
    }
    const uint32_t* const lit = palettes.lit[entry];
    const bool exact = t.planes != Planes::All;
    drawn = blended ? (exact ? litRows<true, true>(state, t, lit, yStart, yEnd)
                             : litRows<false, true>(state, t, lit, yStart, yEnd))
                    : (exact ? litRows<true, false>(state, t, lit, yStart, yEnd)
                             : litRows<false, false>(state, t, lit, yStart, yEnd));
    return true;
}

// The rows yStart to yEnd (not included) of one triangle.
uint64_t Rasterizer::rows(const WaitingState& state, const Triangle& t,
                          int yStart, int yEnd, LitPalettes& palettes) const {
    if (t.planes != Planes::Float) {
        uint64_t n = 0;
        if (flatRows(state, t, yStart, yEnd, palettes, n)) {
            return n;
        }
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

    // One colour, nothing under it counts: the bars of a cutscene, menus.
    const Shade &a = t.corners.shadeA(), &b = t.corners.shadeB(), &c = t.corners.shadeC();
    auto same = [&](float Shade::*m) { return a.*m == b.*m && a.*m == c.*m; };
    if (!textured && st.blend == Blend::None && !st.depthTest && !st.depthWrite &&
        t.corners.alpha() > 1 && a.fog <= 0.f && same(&Shade::fog) && same(&Shade::r) &&
        same(&Shade::g) && same(&Shade::b)) {
        const uint16_t colour = pack565(clampByte(a.r), clampByte(a.g), clampByte(a.b));
        eachRow(t, yStart, yEnd, [&](int y, int xStart, int xEnd) RW_ALWAYS_INLINE {
            fillRow(fb.data() + size_t(y) * w + xStart, xEnd - xStart, colour);
            drawn += uint64_t(xEnd - xStart);
            return true;
        });
        return drawn;
    }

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
