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
            if (state.st.depthTest && bandHidden(t, band)) {
                continue;
            }
            const uint64_t n = rows(state, t, std::max(top, firstRow(t.ay)),
                                    std::min(bottom, firstRow(t.cy)));
            drawn += n;
            if (n && state.st.depthWrite) {
                // Which blocks got how many is not known: share them out.
                const int b0 = blockAt(std::min({t.ax, t.bx, t.cx}));
                const int b1 = blockAt(std::max({t.ax, t.bx, t.cx}));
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

// True when no pixel of the triangle in this band can pass the depth test.
bool Rasterizer::bandHidden(const Waiting& t, int band) const {
    // 1/w at the three corners, from its plane: none of the triangle is
    // nearer than the nearest corner.
    const float originX = t.origin == 0 ? t.ax : (t.origin == 1 ? t.bx : t.cx);
    const float originY = t.origin == 0 ? t.ay : (t.origin == 1 ? t.by : t.cy);
    const float dzdx = t.dfdx[0], dzdy = t.dfdy[0];
    auto at = [&](float x, float y) {
        return t.f0[0] + dzdx * (x - originX) + dzdy * (y - originY);
    };
    const float corners =
        std::max({at(t.ax, t.ay), at(t.bx, t.by), at(t.cx, t.cy)});
    // And none is nearer than the plane at the block's nearest corner.
    const float top = std::max(t.ay, float(band * kBandRows));
    const float bottom = std::min(t.cy, float((band + 1) * kBandRows));
    const float nearY = dzdy > 0.f ? bottom : top;
    const int b0 = blockAt(std::min({t.ax, t.bx, t.cx}));
    const int b1 = blockAt(std::max({t.ax, t.bx, t.cx}));
    for (int b = b0; b <= b1; ++b) {
        const float nearX = float(dzdx > 0.f ? (b + 1) * kBlock : b * kBlock);
        // A little nearer, for the rounding in the spans.
        const float nearest = std::min(corners, at(nearX, nearY)) * 1.001f;
        Block& block = blocks[size_t(band * blocksPerBand + b)];
        if (nearest <= block.farthest) {
            continue;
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

// The world's normal case. It draws what span() draws, but colour and fog are
// joined at both ends of each run and linear in between, so a pixel costs one
// multiplication and one addition per channel, and nothing is clamped:
//   texture * (colour * (1 - fog)) + fog colour * fog
// Only where the light is above 255 does a pixel limit texture * colour
// first. The depth test comes first; nothing but the depth is worked out for
// a run with no visible pixel. Blended pixels are mixed in RGB565, with 33
// steps of alpha.
template <bool Paletted, bool Blended>
uint64_t Rasterizer::plainSpan(const WaitingState& state, const Waiting& t,
                               float dy, float originX, int xStart, int xEnd,
                               uint16_t* crow, float* zrow) {
    constexpr int kSpan = 16;
    static constexpr float kPart[kSpan + 1] = {
        0.f,      1.f,      1.f / 2,  1.f / 3,  1.f / 4,  1.f / 5,
        1.f / 6,  1.f / 7,  1.f / 8,  1.f / 9,  1.f / 10, 1.f / 11,
        1.f / 12, 1.f / 13, 1.f / 14, 1.f / 15, 1.f / 16};
    const float* dfdx = t.dfdx;
    const float dz = dfdx[0];
    // An attribute at pixel x of this row.
    auto at = [&](int i, int x) {
        return t.f0[i] + dfdx[i] * (float(x) + 0.5f - originX) + t.dfdy[i] * dy;
    };

    const Texture& tex = state.texture;
    const uint32_t* texels = tex.texels;
    const uint8_t* indices = tex.indices;
    const uint32_t* palette = tex.palette;
    const int shiftW = state.shiftW;
    const uint32_t maskU = uint32_t(tex.width - 1);
    const uint32_t maskV = uint32_t(tex.height - 1) << shiftW;
    // u in 16.16; v the same, moved up by the row length.
    const float scaleU = float(tex.width) * 65536.f;
    const float scaleV = float(tex.height) * 65536.f;
    const uint32_t alpha = uint32_t(t.alpha) + (uint32_t(t.alpha) >> 7);  // 0..256
    uint64_t drawn = 0;

    float zStart = at(0, xStart);
    for (int x = xStart; x < xEnd;) {
        const int n = std::min(kSpan, xEnd - x);
        const float zNext = zStart + dz * float(n);
        uint16_t* c = crow + x;
        float* d = zrow + x;
        float* const dEnd = d + n;
        float z = zStart;
        while (d < dEnd && !(z > *d)) {
            z += dz;
            ++d;
        }
        if (d == dEnd) {
            x += n;
            zStart = zNext;
            continue;
        }
        const int skip = int(d - (zrow + x));
        c += skip;

        const float part = kPart[n];
        // One division for both ends of the run.
        const float zEnd = zNext > 1e-9f ? zNext : zStart;
        const float both = 1.f / (zStart * zEnd);
        const float wStart = both * zEnd, wEnd = both * zStart;
        const float uw = at(1, x), vw = at(2, x);
        float u0 = uw * wStart, v0 = vw * wStart;
        const float u1 = (uw + dfdx[1] * float(n)) * wEnd;
        const float v1 = (vw + dfdx[2] * float(n)) * wEnd;
        const int32_t du = int32_t((u1 - u0) * part * scaleU);
        const int32_t dv = int32_t((v1 - v0) * part * scaleV);
        // Keep the 16.16 values small: drop whole texture repeats.
        u0 -= float(int(u0));
        v0 -= float(int(v0));
        uint32_t u = uint32_t(int32_t(u0 * scaleU)) + uint32_t(du) * uint32_t(skip);
        uint32_t v = uint32_t(int32_t(v0 * scaleV)) + uint32_t(dv) * uint32_t(skip);

        // Colour 0..511 and fog 0..1 at both ends.
        const float nf = float(n);
        float c0[3], c1[3];
        float highest = 0.f;
        for (int i = 0; i < 3; ++i) {
            const float s = at(3 + i, x), e = s + dfdx[3 + i] * nf;
            c0[i] = s < 0.f ? 0.f : (s > 511.f ? 511.f : s);
            c1[i] = e < 0.f ? 0.f : (e > 511.f ? 511.f : e);
            highest = std::max(highest, std::max(c0[i], c1[i]));
        }
        float fog0 = at(7, x), fog1 = fog0 + dfdx[7] * nf;
        fog0 = fog0 < 0.f ? 0.f : (fog0 > 1.f ? 1.f : fog0);
        fog1 = fog1 < 0.f ? 0.f : (fog1 > 1.f ? 1.f : fog1);
        const float clear0 = 1.f - fog0, clear1 = 1.f - fog1;

        // 16.16, where a texel of 255 times a full colour gives 255.0.
        constexpr float kOne = 65536.f;
        auto step = [&](float from, float to) {
            return int32_t((to - from) * part * kOne);
        };
        const float fogColour[3] = {state.st.fogR, state.st.fogG, state.st.fogB};
        int32_t k[3], dk[3];  // the fog's share
        for (int i = 0; i < 3; ++i) {
            dk[i] = step(fogColour[i] * fog0, fogColour[i] * fog1);
            k[i] = int32_t(fogColour[i] * fog0 * kOne) + dk[i] * skip;
        }
        int32_t kr = k[0], kg = k[1], kb = k[2];
        const int32_t dkr = dk[0], dkg = dk[1], dkb = dk[2];
        int32_t m[3], dm[3];  // the texel's factor
        const bool bright = highest > 255.f;
        for (int i = 0; i < 3; ++i) {
            const float s = c0[i] * (1.f / 255.f) * (bright ? 1.f : clear0);
            const float e = c1[i] * (1.f / 255.f) * (bright ? 1.f : clear1);
            dm[i] = step(s, e);
            m[i] = int32_t(s * kOne) + dm[i] * skip;
        }
        int32_t mr = m[0], mg = m[1], mb = m[2];
        const int32_t dmr = dm[0], dmg = dm[1], dmb = dm[2];

        auto texel = [&]() {
            const uint32_t i = ((v >> (16 - shiftW)) & maskV) | ((u >> 16) & maskU);
            return Paletted ? palette[indices[i]] : texels[i];
        };
        // Draws one texel, unless the shader would drop it (alpha <= 1/255).
        auto put = [&](uint32_t p, uint16_t colour) {
            if (Blended) {
                const uint32_t a = ((p >> 24) * alpha) >> 8;
                if (a < 2) return;
                if (a < 252) {
                    constexpr uint32_t kMask = 0x07E0F81Fu;  // g, r and b apart
                    const uint32_t over = (colour | uint32_t(colour) << 16) & kMask;
                    const uint32_t under = (*c | uint32_t(*c) << 16) & kMask;
                    const uint32_t part = (a + 4) >> 3;
                    const uint32_t mix =
                        ((over * part + under * (32 - part)) >> 5) & kMask;
                    colour = uint16_t(mix | mix >> 16);
                }
            }
            *c = colour;
            *d = z;
            ++drawn;
        };
        auto pack = [](int32_t r, int32_t g, int32_t b) {
            return uint16_t(((uint32_t(r) >> 8) & 0xF800u) |
                            ((uint32_t(g) >> 13) & 0x07E0u) | (uint32_t(b) >> 19));
        };
        if (!bright) {
            do {
                if (z > *d) {
                    const uint32_t p = texel();
                    if (p >= 0x02000000u) {  // the shader drops alpha <= 1/255
                        put(p, pack(int32_t(p & 0xFF) * mr + kr,
                                    int32_t((p >> 8) & 0xFF) * mg + kg,
                                    int32_t((p >> 16) & 0xFF) * mb + kb));
                    }
                }
                z += dz;
                u += uint32_t(du);
                v += uint32_t(dv);
                mr += dmr;
                mg += dmg;
                mb += dmb;
                kr += dkr;
                kg += dkg;
                kb += dkb;
                ++c;
            } while (++d < dEnd);
        } else {
            const int32_t dclear = step(clear0, clear1) >> 4;
            int32_t clear = (int32_t(clear0 * kOne) >> 4) + dclear * skip;  // 4.12
            constexpr int32_t kFull = 255 << 16;
            auto lit = [&](uint32_t value, int32_t factor, int32_t fogShare) {
                const int32_t l = std::min(int32_t(value) * factor, kFull);
                return (l >> 12) * clear + fogShare;
            };
            do {
                if (z > *d) {
                    const uint32_t p = texel();
                    if (p >= 0x02000000u) {
                        put(p, pack(lit(p & 0xFF, mr, kr),
                                    lit((p >> 8) & 0xFF, mg, kg),
                                    lit((p >> 16) & 0xFF, mb, kb)));
                    }
                }
                z += dz;
                u += uint32_t(du);
                v += uint32_t(dv);
                mr += dmr;
                mg += dmg;
                mb += dmb;
                kr += dkr;
                kg += dkg;
                kb += dkb;
                clear += dclear;
                ++c;
            } while (++d < dEnd);
        }
        x += n;
        zStart = zNext;
    }
    return drawn;
}

void Batch::triangle(const Vertex& v0, const Vertex& v1, const Vertex& v2) {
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
    if (count >= capacity) {
        if (count >= kMaxTriangles) {
            return;  // the caller keeps batches far below this
        }
        grow();
    }

    const uint16_t index = uint16_t(count++);
    Waiting& t = waiting[index];
    t.state = uint16_t(states.size() - 1);
    t.ax = a->x, t.ay = a->y, t.bx = b->x, t.by = b->y, t.cx = c->x, t.cy = c->y;
    t.origin = a == &v0 ? 0 : (b == &v0 ? 1 : 2);
    t.alpha = v0.a == v1.a && v0.a == v2.a ? int16_t(clampByte(v0.a)) : int16_t(-1);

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

    // The edges as slopes. Two triangles that share an edge have the same
    // corners in the same order here, so there is no gap between them.
    auto slope = [](float ax, float ay, float bx, float by) {
        const float dy = by - ay;
        return dy == 0.f ? 0.f : (bx - ax) / dy;
    };
    const float longSlope = slope(t.ax, t.ay, t.cx, t.cy);
    const float topSlope = slope(t.ax, t.ay, t.bx, t.by);
    const float bottomSlope = slope(t.bx, t.by, t.cx, t.cy);
    const bool blended = st.blend != Blend::None;
    const bool plain = state.plain && (blended ? t.alpha >= 0 : t.alpha == 255);

    for (int y = yStart; y < yEnd; ++y) {
        const float py = float(y) + 0.5f;
        const float xLong = t.ax + longSlope * (py - t.ay);
        const float xShort = py < t.by ? t.ax + topSlope * (py - t.ay)
                                       : t.bx + bottomSlope * (py - t.by);
        const float left = std::min(xLong, xShort);
        const float right = std::max(xLong, xShort);
        const int xStart = std::max(0, int(std::ceil(left - 0.5f)));
        const int xEnd = std::min(w, int(std::ceil(right - 0.5f)));
        if (xStart >= xEnd) {
            continue;
        }
        uint16_t* crow = fb.data() + size_t(y) * w;
        float* zrow = zb.data() + size_t(y) * w;
        if (plain) {
            const auto row =
                blended ? (tex->indices ? &Rasterizer::plainSpan<true, true>
                                        : &Rasterizer::plainSpan<false, true>)
                        : (tex->indices ? &Rasterizer::plainSpan<true, false>
                                        : &Rasterizer::plainSpan<false, false>);
            drawn += row(state, t, py - originY, originX, xStart, xEnd, crow, zrow);
            continue;
        }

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
