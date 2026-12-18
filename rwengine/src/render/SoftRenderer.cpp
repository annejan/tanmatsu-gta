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

// Static, so it sits in internal RAM on the badge.
SoftRenderer::VertexCache SoftRenderer::vertexCache[2];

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
    const Turn* const first = world.order.data();
    drawList(first, first + world.opaque);
    drawWater(world.waterHeights, world.waterTiles, world.waterTexture);
    drawList(first + world.opaque, first + world.order.size());
    rasterizer.flush();
}

// The lambdas of draw() that run for each vertex or triangle: GCC left them
// as functions, so each call loaded the matrix again from the closure.
#if defined(__GNUC__)
#define RW_LAMBDA_INLINE __attribute__((always_inline))
#else
#define RW_LAMBDA_INLINE
#endif

namespace {
// One instruction each on the badge, where std::max() of a list goes through
// memory and branches.
inline float least3(float a, float b, float c) {
#if defined(__riscv_flen)
    return __builtin_fminf(__builtin_fminf(a, b), c);
#else
    return std::min(std::min(a, b), c);
#endif
}
inline float most3(float a, float b, float c) {
#if defined(__riscv_flen)
    return __builtin_fmaxf(__builtin_fmaxf(a, b), c);
#else
    return std::max(std::max(a, b), c);
#endif
}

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
        out.colours = int(c.palette.size());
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
    // As many rows as quad2D() fills. Black already: if the bars are gone when
    // this picture is shown, they were there in the one before.
    const int covered = int(float(h) * world.bars + 0.5f);
    std::fill_n(skyRows.begin(), covered, uint16_t(0));
    std::fill_n(skyRows.end() - covered, covered, uint16_t(0));
    rasterizer.clearRows(skyRows.data(), covered);
}

void SoftRenderer::drawList(const Turn* next, const Turn* end) {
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
                indices += next->indices;
                ++next;
            } while (next != end &&
                     indices + next->indices <= kPartTriangles);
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
        stats.parts += worker.stats.parts;
        stats.partsLeftOut += worker.stats.partsLeftOut;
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
        for (const Turn* turn = parts[i].first; turn != parts[i].last; ++turn) {
            const Renderer::RenderInstruction& ri = world.list[turn->index];
            if (hidden(ri)) {
                worker.stats.hidden++;
                continue;
            }
            draw(worker, ri.model, ri.dbuff, ri.drawInfo);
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
    VertexCache& cache = vertexCache[&worker - workers];
    stats.draws++;

    if (++worker.drawNumber == 1u << 10) {
        for (Placed& m : cache.placed) m.key = 0;
        worker.drawNumber = 1;
    }
    const uint32_t drawKey = worker.drawNumber << 22;
    constexpr uint32_t kOutside = 63u << 16;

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
    if (p.oneSided) {
        // Seen from the front, the corners go round with a negative area on
        // the screen, y down. A mirrored model turns them round.
        static const int facing = std::getenv("RW_FACING") ? std::atoi(std::getenv("RW_FACING")) : -1;
        st.facing = int8_t(glm::determinant(glm::mat3(model)) < 0.f ? -facing : facing);
    }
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

    auto toScreen = [&](uint32_t i) {
        const DrawBuffer::SoftVertex& v = vertices[i];
        const float vx = v.x, vy = v.y, vz = v.z;
        auto row = [&](int r) {
            return toClip[0][r] * vx + toClip[1][r] * vy + toClip[2][r] * vz + toClip[3][r];
        };
        return glm::vec4(row(0), row(1), row(2), row(3));
    };
    auto place = [&](uint32_t i) RW_LAMBDA_INLINE -> const Placed& {
        const uint32_t slot = i % VertexCache::kSize;
        Placed& m = cache.placed[slot];
        if ((m.key & ~kOutside) == (drawKey | i)) {
            return m;
        }
        const glm::vec4 clip = toScreen(i);
        const float x = clip.x, y = clip.y, z = clip.z, w = clip.w;
        const uint32_t outside = (x > w ? kRight : kIn) | (-x > w ? kLeft : kIn) |
                                 (y > w ? kTop : kIn) | (-y > w ? kBottom : kIn) |
                                 (z > w ? kFar : kIn) | (z + w >= 0.f ? kIn : kNear);
        m.key = drawKey | outside << 16 | i;
        cache.inBatch[slot] = kNotYet;
        if (!(outside & kNear)) {
            const float invW = 1.f / w;
            m.screen.x = x * invW * halfW + halfW;
            m.screen.y = halfH - y * invW * halfH;
            m.screen.invW = invW;
        }
        return m;
    };
    auto shade = [&](soft::Shade& out, float invW, uint32_t i) RW_LAMBDA_INLINE {
        const DrawBuffer::SoftVertex& v = vertices[i];
        out.uOverW = float(v.u) * mesh.uvScale * invW;
        out.vOverW = float(v.v) * mesh.uvScale * invW;
        out.r = (float(v.r) + light.x) * material.x;
        out.g = (float(v.g) + light.y) * material.y;
        out.b = (float(v.b) + light.z) * material.z;
        out.a = float(v.a) * material.w;
        const float vx = v.x, vy = v.y, vz = v.z;
        float square = 0.f;
        for (int r = 0; r < 3; ++r) {
            const float d = fromCamera[0][r] * vx + fromCamera[1][r] * vy +
                            fromCamera[2][r] * vz + fromCamera[3][r];
            square += d * d;
        }
        const float fog = 1.f - (scene.fogEnd - std::sqrt(square)) * perFog;
        out.fog = fog < 0.f ? 0.f : (fog > 1.f ? 1.f : fog);
    };
    auto addVertex = [&](const Placed& m) RW_LAMBDA_INLINE {
        soft::Shade* look;
        const uint16_t index = worker.out->vertex(m.screen, look);
        shade(*look, m.screen.invW, m.key & 0xFFFF);
        return index;
    };
    auto inBatch = [&](const Placed& m) RW_LAMBDA_INLINE {
        uint16_t& index = cache.inBatch[&m - cache.placed];
        if (index == kNotYet) {
            index = addVertex(m);
        }
        return index;
    };
    // For a triangle that the near plane cuts.
    auto clipVertex = [&](uint32_t i) {
        soft::Shade v;
        shade(v, 1.f, i);  // u and v are not divided
        ClipVertex c;
        c.clip = toScreen(i);
        c.uv = {v.uOverW, v.vOverW};
        c.colour = {v.r, v.g, v.b, v.a};
        c.fog = v.fog;
        return c;
    };
    // Behind what the earlier parts of the list drew.
    auto behind = [&](const soft::Point& a, const soft::Point& b, const soft::Point& c) {
        return !rasterizer.maybeVisible(
            int(least3(a.x, b.x, c.x)), int(least3(a.y, b.y, c.y)),
            int(most3(a.x, b.x, c.x)) + 1, int(most3(a.y, b.y, c.y)) + 1,
            most3(a.invW, b.invW, c.invW));
    };
    // True when the triangle itself is to be added.
    auto isSeen = [&](const Placed& a, const Placed& b, const Placed& c) RW_LAMBDA_INLINE {
        if (a.key & b.key & c.key & kOutside) {
            return false;
        }
        if ((a.key | b.key | c.key) & kNear << 16) {
            triangle(*worker.out, stats, clipVertex(a.key & 0xFFFF),
                     clipVertex(b.key & 0xFFFF), clipVertex(c.key & 0xFFFF));
            return false;
        }
        return worker.out->mayCover(a.screen, b.screen, c.screen) &&
               (!st.depthTest || !behind(a.screen, b.screen, c.screen)) &&
               worker.out->hasRoom();
    };
    auto draw = [&](uint32_t i0, uint32_t i1, uint32_t i2) {
        stats.trianglesIn++;
        auto apart = [](uint32_t i, uint32_t j) { return (i ^ j) % VertexCache::kSize != 0; };
        if (apart(i0, i1) && apart(i1, i2) && apart(i0, i2)) {
            const Placed &a = place(i0), &b = place(i1), &c = place(i2);
            if (isSeen(a, b, c)) {
                stats.trianglesDrawn++;
                const uint16_t v0 = inBatch(a), v1 = inBatch(b), v2 = inBatch(c);
                worker.out->add(v0, v1, v2);
            }
            return;
        }
        // Two of them have the same place in the cache.
        const Placed a = place(i0), b = place(i1), c = place(i2);
        if (isSeen(a, b, c)) {
            stats.trianglesDrawn++;
            const uint16_t v0 = addVertex(a), v1 = addVertex(b), v2 = addVertex(c);
            worker.out->add(v0, v1, v2);
        }
    };
    // The planes of the screen, in the mesh's units: a point is outside where
    // one is below 0.
    glm::vec4 planes[6];
    for (int i = 0; i < 4; ++i) {
        const float px = toClip[i][0], py = toClip[i][1], pz = toClip[i][2], pw = toClip[i][3];
        planes[0][i] = pw - px, planes[1][i] = pw + px;
        planes[2][i] = pw - py, planes[3][i] = pw + py;
        planes[4][i] = pw + pz, planes[5][i] = pw - pz;
    }
    auto isOutside = [&](const DrawBuffer::SoftPart& part) {
        const float x = part.centre[0], y = part.centre[1], z = part.centre[2];
        const float hx = part.half[0], hy = part.half[1], hz = part.half[2];
        for (const glm::vec4& n : planes) {
            if (n.x * x + n.y * y + n.z * z + n.w + std::fabs(n.x) * hx +
                    std::fabs(n.y) * hy + std::fabs(n.z) * hz < 0.f) {
                return true;
            }
        }
        return false;
    };
    // Behind what the earlier parts of the list drew.
    auto isHidden = [&](const DrawBuffer::SoftPart& part) {
        const float x = part.centre[0], y = part.centre[1], z = part.centre[2];
        const float hx = part.half[0], hy = part.half[1], hz = part.half[2];
        auto middle = [&](int r) {
            return toClip[0][r] * x + toClip[1][r] * y + toClip[2][r] * z + toClip[3][r];
        };
        auto around = [&](int r) {
            return std::fabs(toClip[0][r]) * hx + std::fabs(toClip[1][r]) * hy +
                   std::fabs(toClip[2][r]) * hz;
        };
        const float w = middle(3), dw = around(3);
        const float nearW = w - dw, farW = w + dw;
        if (nearW < 0.1f) {
            return false;
        }
        const float nearInv = 1.f / nearW, farInv = 1.f / farW;
        const float cx = middle(0), dx = around(0), cy = middle(1), dy = around(1);
        auto low = [&](float v) { return v * (v < 0.f ? nearInv : farInv); };
        auto high = [&](float v) { return v * (v > 0.f ? nearInv : farInv); };
        auto pixel = [](float v, float most) {
            return int(v < 0.f ? 0.f : (v > most ? most : v));
        };
        const float width = halfW * 2.f, height = halfH * 2.f;
        return !rasterizer.maybeVisible(
            pixel(low(cx - dx) * halfW + halfW, width),
            pixel(halfH - high(cy + dy) * halfH, height),
            pixel(high(cx + dx) * halfW + halfW + 1.f, width),
            pixel(halfH - low(cy - dy) * halfH + 1.f, height), nearInv);
    };

    const uint16_t* idx = mesh.indices.data() + p.start;
    const bool strip = dbuff->getFaceType() == GL_TRIANGLE_STRIP;
    auto drawTriangles = [&](size_t i, size_t end) {
        if (strip) {
            for (; i < end; ++i) {
                uint32_t i0 = idx[i], i1 = idx[i + 1], i2 = idx[i + 2];
                if (i0 == i1 || i1 == i2 || i0 == i2) continue;
                if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) continue;
                if (i & 1) std::swap(i1, i2);
                draw(i0, i1, i2);
            }
        } else {
            for (; i < end; ++i) {
                const uint32_t i0 = idx[i * 3], i1 = idx[i * 3 + 1], i2 = idx[i * 3 + 2];
                if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) continue;
                draw(i0, i1, i2);
            }
        }
    };
    const size_t triangles = strip ? p.count - std::min<size_t>(p.count, 2) : p.count / 3;
    const DrawBuffer::SoftPart* part = mesh.partsOf(p.start);
    if (!part) {
        drawTriangles(0, triangles);
        return;
    }
    for (size_t i = 0; i < triangles; i += DrawBuffer::kPartTriangles, ++part) {
        stats.parts++;
        if (isOutside(*part) || (st.depthTest && isHidden(*part))) {
            stats.partsLeftOut++;
            continue;
        }
        drawTriangles(i, std::min(triangles, i + DrawBuffer::kPartTriangles));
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
