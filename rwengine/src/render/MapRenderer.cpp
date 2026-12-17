#include "render/MapRenderer.hpp"

#include <cstdint>
#include <cmath>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <gl/gl_core_3_3.h>
#include <gl/TextureData.hpp>

#include "engine/GameData.hpp"
#include "engine/GameState.hpp"
#include "engine/GameWorld.hpp"
#include "objects/GameObject.hpp"
#include "render/SoftRenderer.hpp"

namespace {
constexpr char const* MapVertexShader = R"(
#version 330

layout(location = 0) in vec2 position;
out vec2 TexCoord;

uniform mat4 proj;
uniform mat4 view;
uniform mat4 model;

void main() {
    gl_Position = proj * view * model * vec4(position, 0.0, 1.0);
    // UI space is top to bottom, so flip Y.
    TexCoord = position + vec2( 0.5 );
})";

constexpr char const* MapFragmentShader = R"(
#version 330

in vec2 TexCoord;
uniform vec4 colour;
uniform sampler2D spriteTexture;
out vec4 outColour;

void main() {
    vec4 c = texture(spriteTexture, TexCoord*0.99);
    outColour = vec4(colour.rgb + c.rgb, colour.a * c.a);
})";
}  // namespace

MapRenderer::MapRenderer(Renderer &renderer, GameData* _data)
    : data(_data), renderer(renderer) {
    rectGeom.uploadVertices<VertexP2>(
        {{-.5f, -.5f}, {.5f, -.5f}, {.5f, .5f}, {-.5f, .5f}});
    rect.addGeometry(&rectGeom);
    rect.setFaceType(GL_TRIANGLE_FAN);

    std::vector<VertexP2> circleVerts;
    circleVerts.emplace_back(0.f, 0.f);
    for (int v = 0; v < 181; ++v) {
        circleVerts.emplace_back(
             0.5f * glm::cos(2 * (v / 180.f) * glm::pi<float>()),
             0.5f * glm::sin(2 * (v / 180.f) * glm::pi<float>()));
    }
    circleGeom.uploadVertices(circleVerts);
    circle.addGeometry(&circleGeom);
    circle.setFaceType(GL_TRIANGLE_FAN);

    rectProg = renderer.createShader(MapVertexShader, MapFragmentShader);

    renderer.setUniform(rectProg.get(), "colour", glm::vec4(1.f));
}

#define GAME_MAP_SIZE 4000

void MapRenderer::draw(GameWorld* world, const MapInfo& mi) {
    if (soft) {
        drawSoft(world, mi);
        return;
    }
    renderer.pushDebugGroup("Map");
    renderer.useProgram(rectProg.get());

    Renderer::DrawParameters dp { };
    dp.start = 0;
    dp.blendMode = BlendMode::BLEND_ALPHA;
    dp.depthWrite = false;

    // World out the number of units per tile
    glm::vec2 worldSize(GAME_MAP_SIZE);
    const int mapBlockLine = 8;
    glm::vec2 tileSize = worldSize / static_cast<float>(mapBlockLine);
    // Determine the scale to show the right number of world units on the screen
    float worldScale = mi.screenSize / mi.worldSize;

    auto proj = renderer.get2DProjection();
    glm::mat4 view{1.0f}, model{1.0f};
    renderer.setUniform(rectProg.get(), "proj", proj);
    renderer.setUniform(rectProg.get(), "model", glm::mat4(1.0f));
    renderer.setUniform(rectProg.get(), "colour", glm::vec4(0.f, 0.f, 0.f, 1.f));

    view = glm::translate(view, glm::vec3(mi.screenPosition, 0.f));

    if (mi.clipToSize) {
        glm::mat4 circleView = glm::scale(view, glm::vec3(mi.screenSize));
        renderer.setUniform(rectProg.get(), "view", circleView);
        dp.count = 182;
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_ALWAYS, 1, 0xFF);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        glStencilMask(0xFF);
        glColorMask(0x00, 0x00, 0x00, 0x00);
        renderer.drawArrays(glm::mat4(1.0f), &circle, dp);
        glColorMask(0xFF, 0xFF, 0xFF, 0xFF);
        glStencilFunc(GL_EQUAL, 1, 0xFF);
    }

    view = glm::scale(view, glm::vec3(worldScale));
    view = glm::rotate(view, mi.rotation, glm::vec3(0.f, 0.f, 1.f));
    view = glm::translate(
        view, glm::vec3(glm::vec2(-1.f, 1.f) * mi.worldCenter, 0.f));
    renderer.setUniform(rectProg.get(), "view", view);

    // radar00 = -x, +y
    // incrementing in X, then Y

    int initX = -(mapBlockLine / 2);
    int initY = -(mapBlockLine / 2);

    for (int m = 0; m < MAP_BLOCK_SIZE; ++m) {
        std::string num = (m < 10 ? "0" : "");
        std::string name = "radar" + num + std::to_string(m);
        auto texturePtr = world->data->findSlotTexture(name, name);
        dp.textures = {{texturePtr->getName()}};

        dp.count = 4;

        int mX = initX + (m % mapBlockLine);
        int mY = initY + (m / mapBlockLine);

        auto tc = glm::vec2(mX, mY) * tileSize + glm::vec2(tileSize / 2.f);

        glm::mat4 tilemodel = model;
        tilemodel = glm::translate(tilemodel, glm::vec3(tc, 0.f));
        tilemodel = glm::scale(tilemodel, glm::vec3(tileSize, 1.f));

        renderer.setUniform(rectProg.get(), "model", tilemodel);

        renderer.drawArrays(glm::mat4(1.0f), &rect, dp);
    }

    // From here on out we will work in screenspace
    renderer.setUniform(rectProg.get(), "view", glm::mat4(1.0f));

    if (mi.clipToSize) {
        glDisable(GL_STENCIL_TEST);
        // We only need the outer ring if we're clipping.
        glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ONE, GL_ZERO);
        auto radarDiscTexPtr = data->findSlotTexture("hud", "radardisc");
        dp.textures = {{radarDiscTexPtr->getName()}};

        glm::mat4 model{1.0f};
        model = glm::translate(model, glm::vec3(mi.screenPosition, 0.0f));
        model = glm::scale(model, glm::vec3(mi.screenSize * 1.07f));
        renderer.setUniform(rectProg.get(), "model", model);
        renderer.drawArrays(glm::mat4(1.0f), &rect, dp);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                            GL_ZERO);
    }

    // Draw the player blip
    auto player = world->pedestrianPool.find(world->state->playerObject);
    if (player) {
        glm::vec2 plyblip(player->getPosition());
        float hdg = glm::roll(player->getRotation());
        drawBlip(plyblip, view, mi, "radar_centre",
                 glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), defaultBlipSize, mi.rotation - hdg);
    }

    drawBlip(mi.worldCenter + glm::vec2(0.f, mi.worldSize), view, mi,
             "radar_north", glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), radarNorthBlipSize);

    for (auto& radarBlip : world->state->radarBlips) {
        const auto& blip = radarBlip.second;

        auto dm = blip.display;
        if (dm == BlipData::Hide || dm == BlipData::MarkerOnly) {
            continue;
        }

        glm::vec2 blippos(blip.coord);
        if (blip.target > 0) {
            GameObject* object = world->getBlipTarget(blip);
            if (object) {
                blippos = glm::vec2(object->getPosition());
            }
        }

        const auto& texture = blip.texture;
        if (!texture.empty()) {
            drawBlip(blippos, view, mi, texture,
                     glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), defaultBlipSize);
        } else {
            const glm::vec4 colour = blipColour(blip);

            drawBlip(blippos, view, mi, colour, blip.size * hudScale * 2.0f);
        }
    }

    /// @TODO migrate to using the renderer
    renderer.invalidate();
    renderer.popDebugGroup();
}

glm::vec4 MapRenderer::blipColour(const BlipData& blip) const {
    // Colours from http://www.gtamodding.com/wiki/0165 (colors not
    // specific to that opcode!)
    uint32_t rgbaValue;
    switch (blip.colour) {
        case 0:  // RED
            rgbaValue = blip.dimmed ? 0x7F0000FF : 0x712B49FF;
            break;
        case 1:  // GREEN
            rgbaValue = blip.dimmed ? 0x007F00FF : 0x5FA06AFF;
            break;
        case 2:  // BLUE
            rgbaValue = blip.dimmed ? 0x00007FFF : 0x80A7F3FF;
            break;
        case 3:  // WHITE
            rgbaValue = blip.dimmed ? 0x7F7F7FFF : 0xE1E1E1FF;
            break;
        case 4:  // YELLOW
            rgbaValue = blip.dimmed ? 0x7F7F00FF : 0xFFFF00FF;
            break;
        case 5:  // PURPLE
            rgbaValue = blip.dimmed ? 0x7F007FFF : 0xFF00FFFF;
            break;
        case 6:  // CYAN
            rgbaValue = blip.dimmed ? 0x007F7FFF : 0x00FFFFFF;
            break;
        default:  // Extended mode (Dimming ignored)
            rgbaValue = blip.colour;
            break;
    }

    return glm::vec4((rgbaValue >> 24) / 255.0f,
                     ((rgbaValue >> 16) & 0xFF) / 255.0f,
                     ((rgbaValue >> 8) & 0xFF) / 255.0f,
                     1.0f  // Note: Alpha is not controlled by blip
                     );
}

void MapRenderer::prepareBlip(const glm::vec2& coord, const glm::mat4& view,
                              const MapInfo& mi, const std::string& texture,
                              glm::vec4 colour, float size, float heading) {
    glm::vec2 adjustedCoord = coord;
    if (mi.clipToSize) {
        float maxDist = mi.worldSize / 2.f;
        float centerDist = glm::distance(coord, mi.worldCenter);
        if (centerDist > maxDist) {
            adjustedCoord = mi.worldCenter +
                            ((coord - mi.worldCenter) / centerDist) * maxDist;
        }
    }

    glm::vec3 viewPos(
        view * glm::vec4(glm::vec2(1.f, -1.f) * adjustedCoord, 0.f, 1.f));
    glm::mat4 model{1.0f};
    model = glm::translate(model, viewPos);
    model = glm::scale(model, glm::vec3(size));
    model = glm::rotate(model, heading, glm::vec3(0.f, 0.f, 1.f));
    renderer.setUniform(rectProg.get(), "model", model);

    GLuint tex = 0;
    if (!texture.empty()) {
        auto spriteTexPtr = data->findSlotTexture("hud", texture);
        tex = spriteTexPtr->getName();
    }
    renderer.setUniform(rectProg.get(), "colour", colour);

    glBindTexture(GL_TEXTURE_2D, tex);

    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
}

void MapRenderer::drawBlip(const glm::vec2& coord, const glm::mat4& view,
                           const MapInfo& mi, const std::string& texture,
                           glm::vec4 colour, float size, float heading) {
    prepareBlip(coord, view, mi, texture, colour, size, heading);
    glBindVertexArray(rect.getVAOName());
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
}

void MapRenderer::drawBlip(const glm::vec2& coord, const glm::mat4& view,
                           const MapInfo& mi, glm::vec4 colour, float size) {
    drawBlip(coord, view, mi, "", colour, size);
    // Draw outline
    renderer.setUniform(rectProg.get(), "colour", glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
    glDrawArrays(GL_LINE_LOOP, 0, 4);
}

void MapRenderer::scaleHUD(const float scale) {
    defaultBlipSize *= scale;
    radarNorthBlipSize *= scale;
    hudScale = scale;
}

// The radar and the map without GL: the same transforms as the GL path,
// but the tiles drawn by mapping each raster pixel back to the map, so the
// circle clip is a test per pixel instead of a stencil.
void MapRenderer::drawSoft(GameWorld* world, const MapInfo& mi) {
    soft->setWindowSize(renderer.getViewport().x, renderer.getViewport().y);
    soft::Rasterizer& raster = soft->raster();
    const int rw = raster.width(), rh = raster.height();
    const float sx = float(rw) / float(soft->windowWidth());
    const float sy = float(rh) / float(soft->windowHeight());
    uint16_t* fb = raster.colour();

    const float tileSize = GAME_MAP_SIZE / 8.f;
    const float worldScale = mi.screenSize / mi.worldSize;

    glm::mat4 view{1.0f};
    view = glm::translate(view, glm::vec3(mi.screenPosition, 0.f));
    view = glm::scale(view, glm::vec3(worldScale));
    view = glm::rotate(view, mi.rotation, glm::vec3(0.f, 0.f, 1.f));
    view = glm::translate(
        view, glm::vec3(glm::vec2(-1.f, 1.f) * mi.worldCenter, 0.f));
    const glm::mat4 inverse = glm::inverse(view);

    // A colour spread so that its three channels can be scaled at once.
    constexpr uint32_t kSpread = 0x07E0F81F;
    auto spread = [](uint32_t c) { return (c | (c << 16)) & kSpread; };
    auto joined = [](uint32_t s) { return uint16_t(s | (s >> 16)); };

    // A tile never changes, so the last ones stay ready: four for the radar,
    // which never shows more, and two rows of them for the whole map.
    const size_t slots = mi.clipToSize ? 4 : 16;
    if (readyTiles.size() != slots) {
        readyTiles.clear();
        readyTiles.resize(slots);
        readyTiles.shrink_to_fit();
    }
    auto tileAt = [&](int tx, int ty) -> const ReadyTile& {
        const int index = tx + ty * 8;
        ReadyTile& tile = readyTiles[mi.clipToSize ? size_t((tx & 1) + (ty & 1) * 2)
                                                   : size_t(tx + (ty & 1) * 8)];
        if (tile.index == index) return tile;
        const std::string name = std::string("radar") + (index < 10 ? "0" : "") +
                                 std::to_string(index);
        soft::Texture t;
        tile.index = -1;
        tile.width = tile.height = 0;
        if (!SoftRenderer::toSoftTexture(world->data->findSlotTexture(name, name), t)) {
            return tile;
        }
        tile.index = index;
        tile.width = t.width;
        tile.height = t.height;
        tile.texels.resize(size_t(t.width) * size_t(t.height));
        for (size_t i = 0; i < tile.texels.size(); ++i) {
            const uint32_t c = t.at(i);
            const uint32_t a = ((c >> 24) * 32 + 127) / 255;
            const uint16_t colour = soft::Rasterizer::pack565(
                int(c & 0xFF), int((c >> 8) & 0xFF), int((c >> 16) & 0xFF));
            tile.texels[i] = joined(((spread(colour) * a) >> 5) & kSpread) |
                             (32 - a) << 16;
        }
        return tile;
    };

    // The pixels to cover: the circle, or the whole screen for the map.
    int x0 = 0, y0 = 0, x1 = rw, y1 = rh;
    const float radius = mi.screenSize * 0.5f;
    if (mi.clipToSize) {
        x0 = std::max(0, int(std::floor((mi.screenPosition.x - radius) * sx)));
        x1 = std::min(rw, int(std::ceil((mi.screenPosition.x + radius) * sx)));
        y0 = std::max(0, int(std::floor((mi.screenPosition.y - radius) * sy)));
        y1 = std::min(rh, int(std::ceil((mi.screenPosition.y + radius) * sy)));
    }
    // The map is flat, so a step to the next pixel is the same step over it
    // everywhere. In tiles, from the corner of the map, with 16 bits below
    // the point.
    const float stepX = inverse[0].x / (tileSize * sx), stepY = inverse[0].y / (tileSize * sx);
    const int32_t fixedStepX = int32_t(std::lround(stepX * 65536.f));
    const int32_t fixedStepY = int32_t(std::lround(stepY * 65536.f));
    for (int y = y0; y < y1; ++y) {
        const float wy = (float(y) + .5f) / sy;
        int from = x0, to = x1;
        if (mi.clipToSize) {
            const float dy = wy - mi.screenPosition.y;
            const float half2 = radius * radius - dy * dy;
            if (half2 < 0.f) continue;
            const float half = std::sqrt(half2);
            from = std::max(x0, int(std::ceil((mi.screenPosition.x - half) * sx - .5f)));
            to = std::min(x1, int(std::floor((mi.screenPosition.x + half) * sx - .5f)) + 1);
        }
        const glm::vec4 start = inverse * glm::vec4(.5f / sx, wy, 0.f, 1.f);
        int32_t mapX = int32_t((start.x / tileSize + 4.f + float(from) * stepX) * 65536.f);
        int32_t mapY = int32_t((start.y / tileSize + 4.f + float(from) * stepY) * 65536.f);
        uint16_t* row = fb + size_t(y) * size_t(rw);
        int currentX = -1, currentY = -1;
        const ReadyTile* tile = nullptr;
        uint32_t across = 0, down = 0;
        for (int x = from; x < to; ++x, mapX += fixedStepX, mapY += fixedStepY) {
            const int tx = mapX >> 16, ty = mapY >> 16;
            if (tx != currentX || ty != currentY) {
                currentX = tx;
                currentY = ty;
                const bool isOnMap = tx >= 0 && tx < 8 && ty >= 0 && ty < 8 &&
                                     tx + ty * 8 < MAP_BLOCK_SIZE;
                tile = isOnMap ? &tileAt(tx, ty) : nullptr;
                if (tile && !tile->width) tile = nullptr;
                if (tile) {
                    // GL samples at TexCoord * 0.99, so never past the last
                    // texel.
                    across = uint32_t(0.99f * 64.f * float(tile->width));
                    down = uint32_t(0.99f * 64.f * float(tile->height));
                }
            }
            if (!tile) continue;
            const uint32_t u = ((uint32_t(mapX) & 0xFFFF) * across) >> 22;
            const uint32_t v = ((uint32_t(mapY) & 0xFFFF) * down) >> 22;
            const uint32_t texel = tile->texels[size_t(v) * size_t(tile->width) + u];
            const uint32_t rest = texel >> 16;
            uint32_t colour = texel & 0xFFFF;
            if (rest) colour += joined(((spread(row[x]) * rest) >> 5) & kSpread);
            row[x] = uint16_t(colour);
        }
    }

    if (mi.clipToSize) {
        // The ring: GL multiplies the frame by the disc texture, which is
        // grey. The pixels that it darkens stay the same from frame to frame.
        soft::Texture disc;
        if (SoftRenderer::toSoftTexture(data->findSlotTexture("hud", "radardisc"), disc)) {
            const std::array<float, 8> wanted{
                float(rw), float(rh), sx, sy, mi.screenPosition.x,
                mi.screenPosition.y, mi.screenSize, float(disc.width)};
            if (ringFor != wanted) {
                ringFor = wanted;
                ring.clear();
                const float half = mi.screenSize * 1.07f * 0.5f;
                const int dx0 = std::max(0, int(std::floor((mi.screenPosition.x - half) * sx)));
                const int dx1 = std::min(rw, int(std::ceil((mi.screenPosition.x + half) * sx)));
                const int dy0 = std::max(0, int(std::floor((mi.screenPosition.y - half) * sy)));
                const int dy1 = std::min(rh, int(std::ceil((mi.screenPosition.y + half) * sy)));
                for (int y = dy0; y < dy1; ++y) {
                    const float fy = ((float(y) + .5f) / sy - mi.screenPosition.y) / (2.f * half) + .5f;
                    if (fy < 0.f || fy >= 1.f) continue;
                    const int v = std::min(disc.height - 1, int(fy * 0.99f * float(disc.height)));
                    for (int x = dx0; x < dx1; ++x) {
                        const float fx = ((float(x) + .5f) / sx - mi.screenPosition.x) / (2.f * half) + .5f;
                        if (fx < 0.f || fx >= 1.f) continue;
                        const int u = int(fx * 0.99f * float(disc.width));
                        const uint32_t c = disc.at(size_t(v) * size_t(disc.width) + size_t(u));
                        const uint32_t light = (((c >> 8) & 0xFF) * 32 + 127) / 255;
                        if (light == 32) continue;
                        ring.push_back(uint32_t(y * rw + x) << 6 | light);
                    }
                }
            }
            for (const uint32_t pixel : ring) {
                uint16_t& d = fb[pixel >> 6];
                d = joined(((spread(d) * (pixel & 63)) >> 5) & kSpread);
            }
        }
    }

    auto clipped = [&](glm::vec2 coord) {
        if (mi.clipToSize) {
            const float maxDist = mi.worldSize / 2.f;
            const float centerDist = glm::distance(coord, mi.worldCenter);
            if (centerDist > maxDist) {
                coord = mi.worldCenter + ((coord - mi.worldCenter) / centerDist) * maxDist;
            }
        }
        return glm::vec2(view * glm::vec4(glm::vec2(1.f, -1.f) * coord, 0.f, 1.f));
    };
    const glm::vec4 white(1.f);
    auto sprite = [&](glm::vec2 coord, const std::string& texture, float size, float heading) {
        soft->quadRotated2D(clipped(coord), size, heading,
                            data->findSlotTexture("hud", texture), white);
    };

    auto player = world->pedestrianPool.find(world->state->playerObject);
    if (player) {
        const float hdg = glm::roll(player->getRotation());
        sprite(glm::vec2(player->getPosition()), "radar_centre", defaultBlipSize,
               mi.rotation - hdg);
    }
    sprite(mi.worldCenter + glm::vec2(0.f, mi.worldSize), "radar_north",
           radarNorthBlipSize, 0.f);

    for (auto& radarBlip : world->state->radarBlips) {
        const auto& blip = radarBlip.second;
        if (blip.display == BlipData::Hide || blip.display == BlipData::MarkerOnly) {
            continue;
        }
        glm::vec2 blippos(blip.coord);
        if (blip.target > 0) {
            if (GameObject* object = world->getBlipTarget(blip)) {
                blippos = glm::vec2(object->getPosition());
            }
        }
        if (!blip.texture.empty()) {
            sprite(blippos, blip.texture, defaultBlipSize, 0.f);
        } else {
            const float size = blip.size * hudScale * 2.0f;
            const glm::vec2 at = clipped(blippos);
            // The GL path outlines the square in black.
            soft->quadRotated2D(at, size + 2.f, 0.f, nullptr, glm::vec4(0.f, 0.f, 0.f, 1.f));
            soft->quadRotated2D(at, size, 0.f, nullptr, blipColour(blip));
        }
    }
}
