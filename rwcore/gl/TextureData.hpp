#ifndef _LIBRW_TEXTUREDATA_HPP_
#define _LIBRW_TEXTUREDATA_HPP_

#include <gl/SoftInUse.hpp>
#include <gl/gl_core_3_3.h>
#include <glm/vec2.hpp>

#include <atomic>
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
        if (texName == 0) {
            return;
        }
        if (Place* place = find(texName, 0)) {
            place->texture.store(this, std::memory_order_relaxed);
            place->name.store(texName, std::memory_order_release);
        } else {
            SoftInUse::wait();
            registry()[texName] = this;
        }
    }

    ~TextureData() {
        SoftInUse::wait();
        Place* place = texName != 0 ? find(texName, texName) : nullptr;
        if (place) {
            if (place->texture.load(std::memory_order_relaxed) == this) {
                place->name.store(0, std::memory_order_relaxed);
            }
        } else if (texName != 0) {
            SoftInUse::waitAlways();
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

    /// What the alpha of the CPU texels comes to. Many textures that have room
    /// for alpha are solid; others only have holes.
    enum class Alpha : uint8_t { Solid, Holes, Graded };
    Alpha alpha = Alpha::Graded;

    static auto create(GLuint name, const glm::ivec2& size,
                         bool transparent) {
        return std::make_unique<TextureData>(name, size, transparent);
    }

    /// CPU copy of the texels for the software renderer: 8-bit indices
    /// into a 256-entry palette when the source is paletted, else R G B A
    /// bytes per texel. May be smaller than getSize() (RW_TEXHALF). Empty
    /// for textures made without one.
    struct CpuTexels {
        int width = 0;
        int height = 0;
        std::vector<uint8_t> indices;
        std::vector<uint32_t> palette;  ///< R G B A bytes, up to the highest index used
        std::vector<uint32_t> pixels;   ///< R G B A bytes, when not paletted
        bool empty() const {
            return indices.empty() && pixels.empty();
        }
    };
    CpuTexels cpu;

    /// Bytes held by the CPU texel copies of all live textures.
    static std::size_t cpuBytesTotal() {
        std::size_t n = 0;
        auto add = [&n](const TextureData& t) {
            const auto& c = t.cpu;
            n += c.indices.size() + (c.palette.size() + c.pixels.size()) * 4;
        };
        for (GLuint i = 0; i < kTable; ++i) {
            const Place& place = table()[i];
            if (place.name.load(std::memory_order_relaxed)) {
                add(*place.texture.load(std::memory_order_relaxed));
            }
        }
        for (const auto& kv : registry()) {
            add(*kv.second);
        }
        return n;
    }

    /// The TextureData that owns a GL texture name, or null.
    static TextureData* lookup(GLuint name) {
        if (name == 0) {
            return nullptr;
        }
        if (const Place* place = find(name, name)) {
            return place->texture.load(std::memory_order_relaxed);
        }
        auto& r = registry();
        auto it = r.find(name);
        return it == r.end() ? nullptr : it->second;
    }

private:
    /// By name, for the drawing core to read while the game adds textures. The
    /// names count up, so a place is taken only when a texture outlives some
    /// thousands of others. Then it gets one of a few more, far from the first:
    /// those that stay were loaded one after the other. Without a free one it
    /// goes to the registry.
    struct Place {
        std::atomic<GLuint> name{0};
        std::atomic<TextureData*> texture{nullptr};
    };
    static constexpr GLuint kTable = 4096;
    static Place* table() {
        static const auto places = std::make_unique<Place[]>(kTable);
        return places.get();
    }
    /// Of the places where a texture of this name may be, the one that holds
    /// this now (0: a free one).
    static Place* find(GLuint name, GLuint holds) {
        for (GLuint i = 0; i < 16; ++i) {
            Place& place = table()[(name + i * 1021) % kTable];
            if (place.name.load(std::memory_order_acquire) == holds) {
                return &place;
            }
        }
        return nullptr;
    }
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
