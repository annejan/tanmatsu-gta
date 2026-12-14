#ifndef _LIBRW_TEXTUREDATA_HPP_
#define _LIBRW_TEXTUREDATA_HPP_

#include <gl/gl_core_3_3.h>
#include <glm/vec2.hpp>

#include <cstdint>
#include <memory>
#include <vector>
#include <string>
#include <unordered_map>

/**
 * Stores a handle and metadata about a loaded texture.
 */
class TextureData {
public:
    TextureData(GLuint name, const glm::ivec2& dims, bool alpha)
        : texName(name), size(dims), hasAlpha(alpha) {
        if (texName != 0) {
            registry()[texName] = this;
        }
    }

    ~TextureData() {
        if (texName != 0) {
            auto& r = registry();
            auto it = r.find(texName);
            if (it != r.end() && it->second == this) {
                r.erase(it);
            }
        }
        glDeleteTextures(1, &texName);
    }

    GLuint getName() const {
        return texName;
    }

    const glm::ivec2& getSize() const {
        return size;
    }

    bool isTransparent() const {
        return hasAlpha;
    }

    static auto create(GLuint name, const glm::ivec2& size,
                         bool transparent) {
        return std::make_unique<TextureData>(name, size, transparent);
    }

    /// CPU copy of the texels, R G B A bytes per texel (the software
    /// renderer's input). Empty for textures made without one.
    std::vector<uint32_t> pixels;

    /// The TextureData that owns a GL texture name, or null.
    static TextureData* lookup(GLuint name) {
        auto& r = registry();
        auto it = r.find(name);
        return it == r.end() ? nullptr : it->second;
    }

private:
    static std::unordered_map<GLuint, TextureData*>& registry() {
        static std::unordered_map<GLuint, TextureData*> r;
        return r;
    }

    GLuint texName;
    glm::ivec2 size;
    bool hasAlpha;
};
using TextureArchive = std::unordered_map<std::string, std::unique_ptr<TextureData>>;

#endif
