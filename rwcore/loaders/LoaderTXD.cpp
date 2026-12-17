#include "loaders/LoaderTXD.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "gl/gl_core_3_3.h"
#include "loaders/RWBinaryStream.hpp"
#include "platform/FileHandle.hpp"
#include "rw/debug.hpp"

namespace {
constexpr GLuint gErrorTextureData[] = {0xFFFF00FF, 0xFF000000, 0xFF000000, 0xFFFF00FF};
constexpr GLuint gDebugTextureData[] = {0xFF0000FF, 0xFF00FF00};
constexpr GLuint gTextureRed[] = {0xFF0000FF};
constexpr GLuint gTextureGreen[] = {0xFF00FF00};
constexpr GLuint gTextureBlue[] = {0xFFFF0000};
}  // namespace

static
std::unique_ptr<TextureData> getErrorTexture() {
    GLuint errTexName = 0;
    std::unique_ptr<TextureData> tex = nullptr;
    if (errTexName == 0) {
        glGenTextures(1, &errTexName);
        glBindTexture(GL_TEXTURE_2D, errTexName);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, gErrorTextureData);
        glGenerateMipmap(GL_TEXTURE_2D);

        tex = TextureData::create(errTexName, {2, 2}, false);
    }
    return tex;
}

const size_t paletteSize = 1024;

// RW_TEXHALF=1: keep every other texel of the CPU copy of textures of
// 64x64 and up, for a quarter of the memory.
static bool halveCpuTexels() {
    static const bool half = [] {
        const char* s = std::getenv("RW_TEXHALF");
        return s && s[0] == '1';
    }();
    return half;
}

/// 2 when only every other texel of each row and column is kept, else 1. Makes
/// w and h the size of what is kept.
static int texelStep(int& w, int& h) {
    if (!halveCpuTexels() || w < 64 || h < 64) {
        return 1;
    }
    w /= 2;
    h /= 2;
    return 2;
}

#ifndef RW_NO_GL
static
void processPalette(uint32_t* fullColor, RW::BinaryStreamSection& rootSection) {
    uint8_t* dataBase = reinterpret_cast<uint8_t*>(
        rootSection.raw() + sizeof(RW::BSSectionHeader) +
        sizeof(RW::BSTextureNative) - 4);

    uint8_t* coldata = (dataBase + paletteSize + sizeof(uint32_t));
    uint32_t raster_size = *reinterpret_cast<uint32_t*>(dataBase + paletteSize);
    uint32_t* palette = reinterpret_cast<uint32_t*>(dataBase);

    for (size_t j = 0; j < raster_size; ++j) {
        *(fullColor++) = palette[coldata[j]];
    }
}
#endif

static TextureData::Alpha alphaOf(const TextureData::CpuTexels& cpu) {
    bool holes = false, graded = false;
    auto look = [&](uint32_t colour) {
        // Less than 2 is not drawn, and 252 is all there for the renderer.
        const uint32_t alpha = colour >> 24;
        holes |= alpha < 2;
        graded |= alpha >= 2 && alpha < 252;
    };
    if (!cpu.indices.empty()) {
        std::array<bool, 256> used{};
        for (const uint8_t i : cpu.indices) used[i] = true;
        for (size_t i = 0; i < cpu.palette.size(); ++i) {
            if (used[i]) look(cpu.palette[i]);
        }
    } else {
        for (const uint32_t colour : cpu.pixels) look(colour);
    }
    return graded ? TextureData::Alpha::Graded
                  : holes ? TextureData::Alpha::Holes : TextureData::Alpha::Solid;
}

static std::unique_ptr<TextureData> createTexture(
    RW::BSTextureNative& texNative, RW::BinaryStreamSection& rootSection) {
    // TODO: Exception handling.
    if (texNative.platform != 8) {
        RW_ERROR("Unsupported texture platform " << std::dec
                  << texNative.platform);
        return getErrorTexture();
    }

    bool isPal8 =
        (texNative.rasterformat & RW::BSTextureNative::FORMAT_EXT_PAL8) ==
        RW::BSTextureNative::FORMAT_EXT_PAL8;
    bool isFulc = texNative.rasterformat == RW::BSTextureNative::FORMAT_1555 ||
                  texNative.rasterformat == RW::BSTextureNative::FORMAT_8888 ||
                  texNative.rasterformat == RW::BSTextureNative::FORMAT_888;
    // Export this value
    bool transparent =
        !((texNative.rasterformat & RW::BSTextureNative::FORMAT_888) ==
          RW::BSTextureNative::FORMAT_888);

    if (!(isPal8 || isFulc)) {
        RW_ERROR("Unsupported raster format " << std::dec
                  << texNative.rasterformat);
        return getErrorTexture();
    }

    GLuint textureName = 0;
    TextureData::CpuTexels cpu;
    cpu.width = texNative.width;
    cpu.height = texNative.height;

    if (isPal8) {
        glGenTextures(1, &textureName);
#ifndef RW_NO_GL
        std::vector<uint32_t> fullColor(texNative.width * texNative.height);

        processPalette(fullColor.data(), rootSection);

        glBindTexture(GL_TEXTURE_2D, textureName);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, texNative.width,
                     texNative.height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     fullColor.data());
#endif

        // The software renderer keeps the indices and the palette.
        const uint8_t* dataBase = reinterpret_cast<const uint8_t*>(
            rootSection.raw() + sizeof(RW::BSSectionHeader) +
            sizeof(RW::BSTextureNative) - 4);
        const uint32_t* palette = reinterpret_cast<const uint32_t*>(dataBase);
        const uint8_t* indices = dataBase + paletteSize + sizeof(uint32_t);
        const int step = texelStep(cpu.width, cpu.height);
        cpu.indices.resize(size_t(cpu.width) * cpu.height);
        // Most textures use 16 colours or fewer: keep only the entries up
        // to the highest index used.
        uint8_t top = 0;
        uint8_t* out = cpu.indices.data();
        for (int y = 0; y < cpu.height; ++y) {
            const uint8_t* row = indices + size_t(y) * step * texNative.width;
            for (int x = 0; x < cpu.width; ++x) {
                const uint8_t index = row[x * step];
                top = std::max(top, index);
                *out++ = index;
            }
        }
        cpu.palette.assign(palette, palette + top + 1);
    } else if (isFulc) {
        auto coldata = rootSection.raw() + sizeof(RW::BSTextureNative);
        coldata += sizeof(uint32_t);

        GLenum type = GL_UNSIGNED_BYTE, format = GL_RGBA;
        switch (texNative.rasterformat) {
            case RW::BSTextureNative::FORMAT_1555:
                format = GL_RGBA;
                type = GL_UNSIGNED_SHORT_1_5_5_5_REV;
                break;
            case RW::BSTextureNative::FORMAT_8888:
                format = GL_BGRA;
                // type = GL_UNSIGNED_INT_8_8_8_8_REV;
                coldata += 8;
                type = GL_UNSIGNED_BYTE;
                break;
            case RW::BSTextureNative::FORMAT_888:
                format = GL_BGRA;
                type = GL_UNSIGNED_BYTE;
                break;
            default:
                break;
        }

        glGenTextures(1, &textureName);
        glBindTexture(GL_TEXTURE_2D, textureName);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, texNative.width,
                     texNative.height, 0, format, type, coldata);

        // The same texels as GL gets, as R G B A bytes.
        const int step = texelStep(cpu.width, cpu.height);
        cpu.pixels.resize(size_t(cpu.width) * cpu.height);
        uint32_t* out = cpu.pixels.data();
        const auto* src = reinterpret_cast<const uint8_t*>(coldata);
        for (int y = 0; y < cpu.height; ++y) {
            const size_t row = size_t(y) * step * texNative.width;
            if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) {
                for (int x = 0; x < cpu.width; ++x) {
                    const uint8_t* q = src + (row + size_t(x) * step) * 2;
                    const uint16_t p = uint16_t(q[0] | (q[1] << 8));
                    const uint32_t r = (p & 0x1F) * 255 / 31;
                    const uint32_t g = ((p >> 5) & 0x1F) * 255 / 31;
                    const uint32_t b = ((p >> 10) & 0x1F) * 255 / 31;
                    const uint32_t a = (p & 0x8000) ? 255 : 0;
                    *out++ = r | (g << 8) | (b << 16) | (a << 24);
                }
            } else {  // BGRA bytes
                for (int x = 0; x < cpu.width; ++x) {
                    const uint8_t* p = src + (row + size_t(x) * step) * 4;
                    *out++ = uint32_t(p[2]) | (uint32_t(p[1]) << 8) |
                             (uint32_t(p[0]) << 16) | (uint32_t(p[3]) << 24);
                }
            }
        }
    } else {
        return getErrorTexture();
    }

    GLenum texFilter = GL_LINEAR;
    switch (texNative.filterflags & 0xFF) {
        default:
        case RW::BSTextureNative::FILTER_LINEAR:
            texFilter = GL_LINEAR;
            break;
        case RW::BSTextureNative::FILTER_NEAREST:
            texFilter = GL_NEAREST;
            break;
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, texFilter);

    GLenum texwrap = GL_REPEAT;
    switch (texNative.wrapU) {
        default:
        case RW::BSTextureNative::WRAP_WRAP:
            texwrap = GL_REPEAT;
            break;
        case RW::BSTextureNative::WRAP_CLAMP:
            texwrap = GL_CLAMP_TO_EDGE;
            break;
        case RW::BSTextureNative::WRAP_MIRROR:
            texwrap = GL_MIRRORED_REPEAT;
            break;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, texwrap);

    switch (texNative.wrapV) {
        default:
        case RW::BSTextureNative::WRAP_WRAP:
            texwrap = GL_REPEAT;
            break;
        case RW::BSTextureNative::WRAP_CLAMP:
            texwrap = GL_CLAMP_TO_EDGE;
            break;
        case RW::BSTextureNative::WRAP_MIRROR:
            texwrap = GL_MIRRORED_REPEAT;
            break;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, texwrap);

    glGenerateMipmap(GL_TEXTURE_2D);

    auto texture = TextureData::create(
        textureName, {texNative.width, texNative.height}, transparent);
    texture->cpu = std::move(cpu);
    texture->alpha = alphaOf(texture->cpu);
    return texture;
}

bool TextureLoader::loadFromMemory(const FileContentsInfo& file,
                                   TextureArchive& inTextures) {
    auto data = file.data.get();
    RW::BinaryStreamSection root(data);
    /*auto texDict =*/root.readStructure<RW::BSTextureDictionary>();

    size_t rootI = 0;
    while (root.hasMoreData(rootI)) {
        auto rootSection = root.getNextChildSection(rootI);

        if (rootSection.header.id != RW::SID_TextureNative) continue;

        RW::BSTextureNative texNative =
            rootSection.readStructure<RW::BSTextureNative>();
        std::string name = std::string(texNative.diffuseName);
        std::string alpha = std::string(texNative.alphaName);
        std::transform(name.begin(), name.end(), name.begin(), ::tolower);
        std::transform(alpha.begin(), alpha.end(), alpha.begin(), ::tolower);

        inTextures[name] = createTexture(texNative, rootSection);
    }

    return true;
}
