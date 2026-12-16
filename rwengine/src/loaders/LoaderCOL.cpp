#include "loaders/LoaderCOL.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>

#include <glm/glm.hpp>

#include <rw/debug.hpp>

#include "data/CollisionModel.hpp"

constexpr uint32_t kCollMagic = 0x4C4C4F43;

struct ColHeader {
    uint32_t ident;
    uint32_t size;
    char name[22];
    uint16_t modelid;
};

namespace {
/// Sphere and box that come before the shapes.
constexpr size_t kBoundsSize = 10 * sizeof(float);

/// Reads values one after the other; throws at the end of the data.
class Reader {
public:
    Reader(const char* data, size_t size) : d(data), end(data + size) {
    }

    template <class T>
    T read() {
        if (static_cast<size_t>(end - d) < sizeof(T)) {
            throw std::runtime_error("Collision data ends too early");
        }
        T value;
        std::memcpy(&value, d, sizeof(T));
        d += sizeof(T);
        return value;
    }

    glm::vec3 readVec3() {
        const auto x = read<float>();
        const auto y = read<float>();
        const auto z = read<float>();
        return glm::vec3(x, y, z);
    }

    CollisionModel::Surface readSurface() {
        return read<CollisionModel::Surface>();
    }

    /// A count of records of recordSize bytes that must still follow.
    uint32_t readCount(size_t recordSize) {
        const auto count = read<uint32_t>();
        if (count > static_cast<size_t>(end - d) / recordSize) {
            throw std::runtime_error("Collision data ends too early");
        }
        return count;
    }

private:
    const char* d;
    const char* end;
};

void readShapes(Reader& in, CollisionModel::Shapes& shapes) {
    shapes.spheres.resize(in.readCount(20));
    for (auto& sphere : shapes.spheres) {
        sphere.radius = in.read<float>();
        sphere.center = in.readVec3();
        sphere.surface = in.readSurface();
    }

    // Ignore lines, we don't support them
    if (in.read<uint32_t>() > 0) {
        throw std::runtime_error("Unsupported line type");
    }

    shapes.boxes.resize(in.readCount(28));
    for (auto& box : shapes.boxes) {
        box.min = in.readVec3();
        box.max = in.readVec3();
        box.surface = in.readSurface();
    }

    // Read mesh
    const auto numvertices = in.readCount(12);
    shapes.vertices.resize(numvertices);
    for (auto& v : shapes.vertices) {
        v = in.readVec3();
    }

    const auto numtriangles = in.readCount(16);
    shapes.faces.reserve(numtriangles);
    for (uint32_t i = 0; i < numtriangles; ++i) {
        const auto a = in.read<uint32_t>();
        const auto b = in.read<uint32_t>();
        const auto c = in.read<uint32_t>();
        const auto surface = in.readSurface();
        // 16-bit indices: see CollisionModel::Triangle.
        const uint32_t limit = std::min<uint32_t>(numvertices, 65536u);
        if (a >= limit || b >= limit || c >= limit) {
            continue;
        }
        CollisionModel::Triangle t;
        t.tri[0] = static_cast<uint16_t>(a);
        t.tri[1] = static_cast<uint16_t>(b);
        t.tri[2] = static_cast<uint16_t>(c);
        t.surface = surface;
        shapes.faces.push_back(t);
    }
}
}  // namespace

std::shared_ptr<CollisionModel::Shapes> CollisionModel::acquireShapes() {
    if (auto held = shapes.lock()) {
        return held;
    }
    auto loaded = std::make_shared<Shapes>();
    shapes = loaded;
    if (!file) {
        return loaded;
    }

    // Models near each other come from the same few files: keep the last one
    // open. Only the game thread creates physics bodies.
    static std::shared_ptr<const std::string> openName;
    static std::ifstream openFile;
    if (openName != file || !openFile) {
        openFile.close();
        openFile.clear();
        openFile.open(file->c_str(), std::ios_base::binary);
        openName = file;
    }

    std::vector<char> buffer(shapesSize);
    openFile.seekg(shapesOffset);
    openFile.read(buffer.data(), buffer.size());
    try {
        if (!openFile) {
            throw std::runtime_error("can't read " + *file);
        }
        Reader in(buffer.data(), buffer.size());
        readShapes(in, *loaded);
    } catch (const std::runtime_error& e) {
        RW_ERROR("Collision of " << name << ": " << e.what());
        *loaded = Shapes{};
    }
    return loaded;
}

bool LoaderCOL::load(const std::string& path) {
    std::ifstream file(path.c_str(), std::ios_base::binary);
    if (!file.is_open()) {
        return false;
    }

    file.seekg(0, std::ios_base::end);
    size_t length = file.tellg();
    file.seekg(0);

    std::vector<char> buffer(length);
    file.read(buffer.data(), length);

    const auto name = std::make_shared<const std::string>(path);
    size_t offset = 0;
    while (offset < length) {
        Reader in(buffer.data() + offset, length - offset);
        const auto head = in.read<ColHeader>();
        if (head.ident != kCollMagic) {
            throw std::runtime_error("Bad magic " + std::to_string(head.ident) +
                                     " in " + path);
        }
        // The size counts from the name on.
        const size_t next = offset + offsetof(ColHeader, name) + head.size;
        const size_t shapesOffset = offset + sizeof(ColHeader) + kBoundsSize;
        if (next < shapesOffset || next > length) {
            throw std::runtime_error("Bad collision size in " + path);
        }

        auto model = std::make_unique<CollisionModel>();
        model->name = head.name;
        model->modelid = head.modelid;

        model->boundingSphere.radius = in.read<float>();
        model->boundingSphere.center = in.readVec3();
        model->boundingBox.min = in.readVec3();
        model->boundingBox.max = in.readVec3();

        model->file = name;
        model->shapesOffset = static_cast<uint32_t>(shapesOffset);
        model->shapesSize = static_cast<uint32_t>(next - shapesOffset);

        collisions.emplace_back(std::move(model));
        offset = next;
    }

    return true;
}
