#include "render/SoftRenderer.hpp"

#include <cmath>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <data/Clump.hpp>
#include <gl/DrawBuffer.hpp>
#include <gl/GeometryBuffer.hpp>
#include <gl/TextureData.hpp>
#include <rw/types.hpp>

#include "render/SoftCrew.hpp"

SoftRenderer::SoftRenderer(int width, int height) : rasterizer(width, height) {
}

SoftRenderer::~SoftRenderer() {
    release();
}

namespace {
SoftRenderer* inUse = nullptr;
}

void SoftRenderer::queue(World&& newWorld) {
    next = std::move(newWorld);
    nextNumber = ++SoftInUse::lastQueued();
    hasNext = true;
    inUse = this;
    SoftInUse::finish() = [] { inUse->release(); };
    SoftInUse::busy().store(true, std::memory_order_release);
}

void SoftRenderer::start() {
    if (!hasNext || isStarted) {
        return;
    }
    std::swap(world, next);
    number = nextNumber;
    hasNext = false;
    if (!soft::Crew::hasSecond()) {
        drawWorld();
        isDrawn = true;
        SoftInUse::lastDone() = number;
        return;
    }
    isStarted = true;
    soft::Crew::lead([](void* self) { static_cast<SoftRenderer*>(self)->drawWorld(); }, this);
}

void SoftRenderer::join() {
    if (isStarted) {
        soft::Crew::join();
        isStarted = false;
        isDrawn = true;
        SoftInUse::lastDone() = number;
    }
}

void SoftRenderer::release() {
    join();
    hasNext = false;
    SoftInUse::lastDone() = SoftInUse::lastQueued();
    SoftInUse::busy().store(false, std::memory_order_release);
}

void SoftRenderer::finish() {
    join();
    if (!isDrawn) {
        if (!hasNext) {
            return;
        }
        std::swap(world, next);
        hasNext = false;
        drawWorld();
        SoftInUse::lastDone() = nextNumber;
    }
    isDrawn = false;
    static const bool print = std::getenv("RW_SOFTSTATS") != nullptr;
    static int frame = 0;
    if (print && ++frame % 60 == 0) {
        std::fprintf(stderr, "SOFT list %zu hidden %llu draws %llu tris in %llu drawn %llu pixels %llu\n",
                     world.list.size(), (unsigned long long)stats.hidden,
                     (unsigned long long)stats.draws, (unsigned long long)stats.trianglesIn,
                     (unsigned long long)stats.trianglesDrawn,
                     (unsigned long long)rasterizer.stats.pixels);
    }
}

void SoftRenderer::drawWorld() {
    beginFrame(world.scene, world.skyTop, world.skyBottom);
    stats.listUs = world.listUs;
    const auto* const first = world.list.data();
    drawList(first, first + world.opaque);
    drawWater(world.waterHeights, world.waterTiles, world.waterTexture);
    drawList(first + world.opaque, first + world.list.size());
    rasterizer.flush();
}

namespace {
// What drawParts() hands out. Static, so they sit in internal RAM on the
// badge; only one drawList() runs at a time.
std::atomic<unsigned> nextPart;
std::atomic<unsigned> nextWorker;

bool softTexture(const TextureData* td, soft::Texture& out) {
    if (!td || td->cpu.empty()) {
        return false;
    }
    const auto& c = td->cpu;
    out.width = c.width;
    out.height = c.height;
    if (!c.indices.empty()) {
        out.indices = c.indices.data();
        out.palette = c.palette.data();
    } else {
        out.texels = c.pixels.data();
    }
    return true;
}
}  // namespace

void SoftRenderer::beginFrame(const Renderer::SceneUniformData& sceneData,
                              const glm::vec3& skyTop,
                              const glm::vec3& skyBottom) {
    scene = sceneData;
    viewProjection = scene.projection * scene.view;
    stats = {};
    rasterizer.stats = {};
    // The sky like OpenRW's sky dome shader: mix(bottom, top, clamp(z)),
    // with z the height of the view ray through the middle of each row.
    const glm::mat4 rotationOnly = scene.projection * glm::mat4(glm::mat3(scene.view));
    const glm::mat4 inverse = glm::inverse(rotationOnly);
    const int h = rasterizer.height();
    skyRows.resize(size_t(h));
    for (int y = 0; y < h; ++y) {
        const float ndcY = 1.f - 2.f * (float(y) + 0.5f) / float(h);
        glm::vec4 p = inverse * glm::vec4(0.f, ndcY, 1.f, 1.f);
        const glm::vec3 dir = glm::normalize(glm::vec3(p) / p.w);
        const glm::vec3 c =
            glm::mix(skyBottom, skyTop, glm::clamp(dir.z, 0.f, 1.f)) * 255.f;
        skyRows[size_t(y)] = soft::Rasterizer::pack565(
            int(glm::clamp(c.r, 0.f, 255.f)), int(glm::clamp(c.g, 0.f, 255.f)),
            int(glm::clamp(c.b, 0.f, 255.f)));
    }
    rasterizer.clearRows(skyRows.data());
}

void SoftRenderer::drawList(const Renderer::RenderInstruction* next,
                            const Renderer::RenderInstruction* end) {
    while (next != end) {
        partCount = 0;
        while (next != end && partCount < kParts) {
            Part& part = parts[partCount++];
            if (!part.batch) {
                part.batch = std::make_unique<soft::Batch>(rasterizer.width(),
                                                           rasterizer.height());
            }
            part.first = next;
            // Strips have about one triangle per index; lists a third.
            std::size_t indices = 0;
            do {
                indices += next->drawInfo.count;
                ++next;
            } while (next != end &&
                     indices + next->drawInfo.count <= kPartTriangles);
            part.last = next;
        }
        nextPart = 0;
        nextWorker = 0;
        auto job = [](void* self) { static_cast<SoftRenderer*>(self)->drawParts(); };
        if (soft::Rasterizer::parallel) {
            soft::Rasterizer::parallel(job, this);
        } else {
            job(this);
        }
        soft::Batch* batches[kParts];
        for (std::size_t i = 0; i < partCount; ++i) {
            batches[i] = parts[i].batch.get();
        }
        rasterizer.draw(batches, partCount);
    }
    for (Worker& worker : workers) {
        stats.draws += worker.stats.draws;
        stats.trianglesIn += worker.stats.trianglesIn;
        stats.trianglesDrawn += worker.stats.trianglesDrawn;
        stats.hidden += worker.stats.hidden;
        worker.stats = {};
    }
}

void SoftRenderer::drawParts() {
    const unsigned me = nextWorker.fetch_add(1);
    if (me >= sizeof(workers) / sizeof(workers[0])) {
        return;
    }
    Worker& worker = workers[me];
    for (;;) {
        const unsigned i = nextPart.fetch_add(1);
        if (i >= partCount) break;
        worker.out = parts[i].batch.get();
        for (auto ri = parts[i].first; ri != parts[i].last; ++ri) {
            if (hidden(*ri)) {
                worker.stats.hidden++;
                continue;
            }
            draw(worker, ri->model, ri->dbuff, ri->drawInfo);
        }
    }
}

// True when the object's bounding sphere lies behind what the earlier parts
// of the list drew. The list is sorted near to far.
bool SoftRenderer::hidden(const Renderer::RenderInstruction& ri) const {
    const float radius = ri.bounds.w;
    if (radius < 0.f || ri.drawInfo.depthMode == DepthMode::OFF) {
        return false;
    }
    const glm::vec4 c = scene.view * glm::vec4(glm::vec3(ri.bounds), 1.f);
    const float nearW = -c.z - radius, farW = -c.z + radius;
    if (nearW < 0.1f) {
        return false;
    }
    // The box around the sphere, along the view's axes.
    const float px = scene.projection[0][0], py = scene.projection[1][1];
    auto low = [&](float v) { return v / (v < 0.f ? nearW : farW); };
    auto high = [&](float v) { return v / (v > 0.f ? nearW : farW); };
    const float w = float(rasterizer.width()), h = float(rasterizer.height());
    const float x0 = (low(c.x - radius) * px * 0.5f + 0.5f) * w;
    const float x1 = (high(c.x + radius) * px * 0.5f + 0.5f) * w;
    const float y0 = (0.5f - high(c.y + radius) * py * 0.5f) * h;
    const float y1 = (0.5f - low(c.y - radius) * py * 0.5f) * h;
    auto pixel = [](float v, float most) {
        return int(v < 0.f ? 0.f : (v > most ? most : v));
    };
    return !rasterizer.maybeVisible(pixel(x0, w), pixel(y0, h),
                                    pixel(x1 + 1.f, w), pixel(y1 + 1.f, h),
                                    1.f / nearW);
}

void SoftRenderer::draw(Worker& worker, const glm::mat4& model,
                        DrawBuffer* dbuff,
                        const Renderer::DrawParameters& p) const {
    if (!dbuff || dbuff->soft.indices.empty()) {
        return;  // not a world mesh (sky, particles, 2D)
    }
    const auto& mesh = dbuff->soft;
    const auto* vertices = mesh.vertices.data();
    const auto vertexCount = mesh.vertices.size();
    if (p.start + p.count > mesh.indices.size()) {
        return;
    }
    Stats& stats = worker.stats;
    auto& cache = worker.cache;
    auto& cacheStamp = worker.cacheStamp;
    uint32_t& stamp = worker.stamp;
    stats.draws++;

    if (cache.size() < vertexCount) {
        cache.resize(vertexCount);
        cacheStamp.resize(vertexCount, 0);
    }
    if (++stamp == 0) {
        std::fill(cacheStamp.begin(), cacheStamp.end(), 0);
        stamp = 1;
    }

    soft::Texture texture;
    soft::State st;
    if (softTexture(TextureData::lookup(p.textures[0]), texture)) {
        st.texture = &texture;
    }
    switch (p.blendMode) {
        case BlendMode::BLEND_ALPHA:
            st.blend = soft::Blend::Alpha;
            break;
        case BlendMode::BLEND_ADDITIVE:
            st.blend = soft::Blend::Additive;
            break;
        default:
            st.blend = soft::Blend::None;
            break;
    }
    st.depthTest = p.depthMode != DepthMode::OFF;
    st.depthWrite = p.depthWrite;
    st.fogR = scene.fogColour.r * 255.f;
    st.fogG = scene.fogColour.g * 255.f;
    st.fogB = scene.fogColour.b * 255.f;

    worker.out->setState(st);

    // The vertices are integers: scale and origin go into the matrices.
    const float scale = mesh.posScale;
    auto forMesh = [&](glm::mat4 m) {
        m[3] += m[0] * mesh.origin[0] + m[1] * mesh.origin[1] + m[2] * mesh.origin[2];
        m[0] *= scale, m[1] *= scale, m[2] *= scale;
        return m;
    };
    const glm::mat4 toClip = forMesh(viewProjection * model);
    glm::mat4 fromCamera = forMesh(model);
    fromCamera[3] -= glm::vec4(glm::vec3(scene.campos), 0.f);
    const glm::vec4 material = glm::vec4(p.colour) * (1.f / 255.f);
    const glm::vec3 light = glm::vec3(scene.ambient) * p.ambient * 255.f;
    const float perFog = 1.f / std::max(scene.fogEnd - scene.fogStart, 1e-3f);
    const float halfW = float(rasterizer.width()) * 0.5f;
    const float halfH = float(rasterizer.height()) * 0.5f;

    auto place = [&](uint32_t i) -> MeshVertex& {
        MeshVertex& m = cache[i];
        if (cacheStamp[i] == stamp) {
            return m;
        }
        cacheStamp[i] = stamp;
        const DrawBuffer::SoftVertex& v = vertices[i];
        const float vx = v.x, vy = v.y, vz = v.z;
        auto row = [&](int r) {
            return toClip[0][r] * vx + toClip[1][r] * vy + toClip[2][r] * vz + toClip[3][r];
        };
        const float x = row(0), y = row(1), z = row(2), w = row(3);
        m.clip = {x, y, z, w};
        m.lit = false;
        m.outside = uint8_t((x > w ? kRight : 0) | (-x > w ? kLeft : 0) |
                            (y > w ? kTop : 0) | (-y > w ? kBottom : 0) |
                            (z > w ? kFar : 0) | (z + w >= 0.f ? 0 : kNear));
        if (!(m.outside & kNear)) {
            const float invW = 1.f / w;
            m.screen.x = x * invW * halfW + halfW;
            m.screen.y = halfH - y * invW * halfH;
            m.screen.invW = invW;
        }
        return m;
    };
    auto shade = [&](MeshVertex& m) {
        if (m.lit) {
            return;
        }
        m.lit = true;
        const DrawBuffer::SoftVertex& v = vertices[&m - cache.data()];
        m.screen.uOverW = float(v.u) * mesh.uvScale * m.screen.invW;
        m.screen.vOverW = float(v.v) * mesh.uvScale * m.screen.invW;
        m.screen.r = (float(v.r) + light.x) * material.x;
        m.screen.g = (float(v.g) + light.y) * material.y;
        m.screen.b = (float(v.b) + light.z) * material.z;
        m.screen.a = float(v.a) * material.w;
        const float vx = v.x, vy = v.y, vz = v.z;
        float square = 0.f;
        for (int r = 0; r < 3; ++r) {
            const float d = fromCamera[0][r] * vx + fromCamera[1][r] * vy +
                            fromCamera[2][r] * vz + fromCamera[3][r];
            square += d * d;
        }
        const float fog = 1.f - (scene.fogEnd - std::sqrt(square)) * perFog;
        m.screen.fog = fog < 0.f ? 0.f : (fog > 1.f ? 1.f : fog);
    };
    // For a triangle that the near plane cuts.
    auto clipVertex = [&](MeshVertex& m) {
        m.screen.invW = 1.f;  // for u and v that are not divided
        m.lit = false;
        shade(m);
        m.lit = false;
        ClipVertex c;
        c.clip = m.clip;
        c.uv = {m.screen.uOverW, m.screen.vOverW};
        c.colour = {m.screen.r, m.screen.g, m.screen.b, m.screen.a};
        c.fog = m.screen.fog;
        if (!(m.outside & kNear)) {
            m.screen.invW = 1.f / m.clip.w;
        }
        return c;
    };
    // Behind what the earlier parts of the list drew.
    auto behind = [&](const soft::Vertex& a, const soft::Vertex& b,
                      const soft::Vertex& c) {
        return !rasterizer.maybeVisible(
            int(std::min({a.x, b.x, c.x})), int(std::min({a.y, b.y, c.y})),
            int(std::max({a.x, b.x, c.x})) + 1, int(std::max({a.y, b.y, c.y})) + 1,
            std::max({a.invW, b.invW, c.invW}));
    };
    auto draw = [&](uint32_t i0, uint32_t i1, uint32_t i2) {
        stats.trianglesIn++;
        MeshVertex &a = place(i0), &b = place(i1), &c = place(i2);
        if (a.outside & b.outside & c.outside) {
            return;
        }
        if ((a.outside | b.outside | c.outside) & kNear) {
            triangle(*worker.out, stats, clipVertex(a), clipVertex(b), clipVertex(c));
            return;
        }
        if (worker.out->mayCover(a.screen, b.screen, c.screen) &&
            (!st.depthTest || !behind(a.screen, b.screen, c.screen))) {
            stats.trianglesDrawn++;
            shade(a), shade(b), shade(c);
            worker.out->add(a.screen, b.screen, c.screen);
        }
    };

    const uint16_t* idx = mesh.indices.data() + p.start;
    const bool strip = dbuff->getFaceType() == GL_TRIANGLE_STRIP;
    if (strip) {
        for (size_t i = 0; i + 2 < p.count; ++i) {
            uint32_t i0 = idx[i], i1 = idx[i + 1], i2 = idx[i + 2];
            if (i0 == i1 || i1 == i2 || i0 == i2) continue;
            if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) continue;
            if (i & 1) std::swap(i1, i2);
            draw(i0, i1, i2);
        }
    } else {
        for (size_t i = 0; i + 2 < p.count; i += 3) {
            const uint32_t i0 = idx[i], i1 = idx[i + 1], i2 = idx[i + 2];
            if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) continue;
            draw(i0, i1, i2);
        }
    }
}

soft::Vertex SoftRenderer::project(const ClipVertex& v) const {
    const float invW = 1.f / v.clip.w;
    soft::Vertex out;
    out.x = (v.clip.x * invW * 0.5f + 0.5f) * float(rasterizer.width());
    out.y = (0.5f - v.clip.y * invW * 0.5f) * float(rasterizer.height());
    out.invW = invW;
    out.uOverW = v.uv.x * invW;
    out.vOverW = v.uv.y * invW;
    out.r = v.colour.r;
    out.g = v.colour.g;
    out.b = v.colour.b;
    out.a = v.colour.a;
    out.fog = v.fog;
    return out;
}

template <class Out>
void SoftRenderer::triangle(Out& out, Stats& stats, const ClipVertex& a,
                            const ClipVertex& b, const ClipVertex& c) const {
    // Trivial rejects against the side, top, bottom and far planes.
    auto outside = [&](int axis, float sign) {
        return sign * a.clip[axis] > a.clip.w && sign * b.clip[axis] > b.clip.w &&
               sign * c.clip[axis] > c.clip.w;
    };
    if (outside(0, 1.f) || outside(0, -1.f) || outside(1, 1.f) ||
        outside(1, -1.f) || outside(2, 1.f)) {
        return;
    }

    // Clip against the near plane, z >= -w (GL clip space).
    const ClipVertex* in[3] = {&a, &b, &c};
    float d[3];
    int insideCount = 0;
    for (int i = 0; i < 3; ++i) {
        d[i] = in[i]->clip.z + in[i]->clip.w;
        if (d[i] >= 0.f) insideCount++;
    }
    if (insideCount == 0) {
        return;
    }
    if (insideCount == 3) {
        stats.trianglesDrawn++;
        out.triangle(project(a), project(b), project(c));
        return;
    }

    ClipVertex poly[4];
    int n = 0;
    for (int i = 0; i < 3; ++i) {
        const int j = (i + 1) % 3;
        const ClipVertex& p = *in[i];
        const ClipVertex& q = *in[j];
        if (d[i] >= 0.f) {
            poly[n++] = p;
        }
        if ((d[i] >= 0.f) != (d[j] >= 0.f)) {
            const float t = d[i] / (d[i] - d[j]);
            ClipVertex& r = poly[n++];
            r.clip = p.clip + (q.clip - p.clip) * t;
            r.uv = p.uv + (q.uv - p.uv) * t;
            r.colour = p.colour + (q.colour - p.colour) * t;
            r.fog = p.fog + (q.fog - p.fog) * t;
        }
    }
    const soft::Vertex v0 = project(poly[0]);
    for (int i = 1; i + 1 < n; ++i) {
        stats.trianglesDrawn++;
        out.triangle(v0, project(poly[i]), project(poly[i + 1]));
    }
}

void SoftRenderer::drawWater(const float* heights, const uint8_t* tiles,
                             const TextureData* td) {
    soft::Texture texture;
    if (!heights || !tiles || !softTexture(td, texture)) {
        return;
    }
    soft::State st;
    st.texture = &texture;
    st.fogR = scene.fogColour.r * 255.f;
    st.fogG = scene.fogColour.g * 255.f;
    st.fogB = scene.fogColour.b * 255.f;

    rasterizer.setState(st);

    constexpr int edge = WATER_HQ_DATA_SIZE;
    constexpr float tile = WATER_WORLD_SIZE / edge;
    constexpr float origin = -WATER_WORLD_SIZE / 2.f;
    const glm::vec3 campos = glm::vec3(scene.campos);
    const float fogRange = std::max(scene.fogEnd - scene.fogStart, 1e-3f);
    const float radius = scene.fogEnd + tile;
    auto cell = [&](float w) {
        return std::clamp(int(std::floor((w - origin) / tile)), 0, edge - 1);
    };
    const int x0 = cell(campos.x - radius), x1 = cell(campos.x + radius);
    const int y0 = cell(campos.y - radius), y1 = cell(campos.y + radius);

    auto corner = [&](float x, float y, float z) {
        ClipVertex v;
        const glm::vec4 pos(x, y, z, 1.f);
        v.clip = viewProjection * pos;
        v.uv = glm::vec2(x, y) * (1.f / 5.f);  // as the GL water shader
        v.colour = glm::vec4(255.f);
        const float dist = glm::length(glm::vec3(pos) - campos);
        v.fog = 1.f - glm::clamp((scene.fogEnd - dist) / fogRange, 0.f, 1.f);
        return v;
    };

    // 1/w, u/w and v/w times the same small number: the texture stays in
    // place, and the depth is farther than any object's.
    struct Behind {
        soft::Rasterizer& raster;
        static soft::Vertex back(soft::Vertex v) {
            constexpr float k = 1e-5f;
            v.invW *= k, v.uOverW *= k, v.vOverW *= k;
            return v;
        }
        void triangle(const soft::Vertex& a, const soft::Vertex& b,
                      const soft::Vertex& c) {
            raster.triangle(back(a), back(b), back(c));
        }
    } behind{rasterizer};

    for (int x = x0; x <= x1; ++x) {
        for (int y = y0; y <= y1; ++y) {
            const uint8_t i = tiles[x * WATER_HQ_DATA_SIZE + y];
            if (i >= NO_WATER_INDEX) continue;
            const float ax = origin + x * tile, ay = origin + y * tile;
            // Nearest point of the tile to the camera, in the plane.
            const float nx = std::clamp(campos.x, ax, ax + tile);
            const float ny = std::clamp(campos.y, ay, ay + tile);
            if (glm::length(glm::vec2(nx - campos.x, ny - campos.y)) > scene.fogEnd) {
                continue;
            }
            const float h = heights[i];
            const ClipVertex c00 = corner(ax, ay, h);
            const ClipVertex c10 = corner(ax + tile, ay, h);
            const ClipVertex c11 = corner(ax + tile, ay + tile, h);
            const ClipVertex c01 = corner(ax, ay + tile, h);
            stats.trianglesIn += 2;
            triangle(behind, stats, c00, c10, c11);
            triangle(behind, stats, c00, c11, c01);
        }
    }
}

void SoftRenderer::quad2D(float x0, float y0, float x1, float y1, float u0,
                          float v0, float u1, float v1,
                          const TextureData* texture, const glm::vec4& colour,
                          bool blend, bool alphaOnly) {
    const float sx = float(rasterizer.width()) / float(windowW ? windowW : rasterizer.width());
    const float sy = float(rasterizer.height()) / float(windowH ? windowH : rasterizer.height());
    soft::Texture tex;
    soft::State st;
    st.texture = softTexture(texture, tex) ? &tex : nullptr;
    st.blend = blend ? soft::Blend::Alpha : soft::Blend::None;
    st.depthTest = false;
    st.depthWrite = false;
    st.alphaOnly = alphaOnly;
    const float r = colour.r * 255.f, g = colour.g * 255.f,
                b = colour.b * 255.f, a = colour.a * 255.f;
    auto v = [&](float x, float y, float u, float vv) {
        return soft::Vertex{x * sx, y * sy, 1.f, u, vv, r, g, b, a, 0.f};
    };
    const soft::Vertex tl = v(x0, y0, u0, v0), tr = v(x1, y0, u1, v0),
                       bl = v(x0, y1, u0, v1), br = v(x1, y1, u1, v1);
    rasterizer.setState(st);
    rasterizer.triangle(tl, tr, bl);
    rasterizer.triangle(tr, br, bl);
}

bool SoftRenderer::toSoftTexture(const TextureData* td, soft::Texture& out) {
    return softTexture(td, out);
}

void SoftRenderer::quadRotated2D(const glm::vec2& centre, float size,
                                 float angle, const TextureData* texture,
                                 const glm::vec4& colour) {
    const float sx = float(rasterizer.width()) / float(windowWidth());
    const float sy = float(rasterizer.height()) / float(windowHeight());
    soft::Texture tex;
    soft::State st;
    st.texture = softTexture(texture, tex) ? &tex : nullptr;
    st.blend = soft::Blend::Alpha;
    st.depthTest = false;
    st.depthWrite = false;
    const float c = std::cos(angle), s = std::sin(angle);
    auto v = [&](float px, float py) {
        // As MapRenderer's GL path: corner = centre + size * R(angle) * p,
        // texture coordinate = p + 0.5, for p in [-0.5, 0.5].
        const float x = centre.x + size * (c * px - s * py);
        const float y = centre.y + size * (s * px + c * py);
        return soft::Vertex{x * sx, y * sy, 1.f, px + .5f, py + .5f,
                            colour.r * 255.f, colour.g * 255.f,
                            colour.b * 255.f, colour.a * 255.f, 0.f};
    };
    const soft::Vertex a = v(-.5f, -.5f), b = v(.5f, -.5f), cc = v(.5f, .5f),
                       d = v(-.5f, .5f);
    rasterizer.setState(st);
    rasterizer.triangle(a, b, cc);
    rasterizer.triangle(a, cc, d);
}
