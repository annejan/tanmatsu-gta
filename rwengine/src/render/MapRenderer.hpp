#ifndef _RWENGINE_MAPRENDERER_HPP_
#define _RWENGINE_MAPRENDERER_HPP_

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gl/DrawBuffer.hpp>
#include <gl/GeometryBuffer.hpp>

#include "render/OpenGLRenderer.hpp"

class GameData;
class GameWorld;

#define MAP_BLOCK_SIZE 63

/**
 * Utility class for rendering the world map, in the menu and radar.
 */
class SoftRenderer;
struct BlipData;

class MapRenderer {
public:
    struct MapInfo {
        /// World coordinate center
        glm::vec2 worldCenter{};
        /// World units to fit on the map
        float worldSize;

        /// yaw of the map
        float rotation = 0.f;

        glm::vec2 screenPosition{};
        float screenSize;
        /// Make the map circular, or don't.
        bool clipToSize = true;
    };

    MapRenderer(Renderer& renderer, GameData* data);

    void draw(GameWorld* world, const MapInfo& mi);

    /// Set when the software renderer draws the 2D parts (RW_NO_GL).
    SoftRenderer* soft = nullptr;
    void scaleHUD(const float scale);

private:
    void drawSoft(GameWorld* world, const MapInfo& mi);

    /// A map tile, ready to mix: in each texel the RGB565 colour times its
    /// alpha, and above it what is left of the pixel below, 0 to 32.
    struct ReadyTile {
        int index = -1;
        int width = 0, height = 0;
        std::vector<uint32_t> texels;
    };
    std::vector<ReadyTile> readyTiles;

    /// The pixels that the ring darkens: place << 6 | 0 to 32.
    std::vector<uint32_t> ring;
    std::array<float, 8> ringFor{};  ///< the sizes it was made for
    glm::vec4 blipColour(const BlipData& blip) const;

    GameData* data;
    Renderer& renderer;

    GeometryBuffer rectGeom;
    DrawBuffer rect;

    GeometryBuffer circleGeom;
    DrawBuffer circle;

    float radarNorthBlipSize = 24.f;
    float defaultBlipSize = 18.f;
    float hudScale = 1.f;

    std::unique_ptr<Renderer::ShaderProgram> rectProg;

    void prepareBlip(const glm::vec2& coord, const glm::mat4& view,
                     const MapInfo& mi, const std::string& texture,
                     glm::vec4 colour, float size, float heading);
    void drawBlip(const glm::vec2& coord, const glm::mat4& view,
                  const MapInfo& mi, const std::string& texture,
                  glm::vec4 colour, float size, float heading = 0.0f);
    void drawBlip(const glm::vec2& coord, const glm::mat4& view,
                  const MapInfo& mi, glm::vec4 colour, float size);
};

#endif
