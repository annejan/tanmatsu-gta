#ifndef _RWENGINE_COLLISIONMODEL_HPP_
#define _RWENGINE_COLLISIONMODEL_HPP_

#include <glm/vec3.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

/**
 * @class CollisionModel
 * Collision shapes data container.
 */
struct CollisionModel {
    struct Surface {
        uint8_t material;
        uint8_t flag;
        uint8_t brightness;
        uint8_t light;
    };

    /// @todo give shapes surface data
    struct Sphere {
        glm::vec3 center{};
        float radius;
        Surface surface;
    };

    struct Box {
        glm::vec3 min{};
        glm::vec3 max{};
        Surface surface;
    };

    /// 16-bit vertex indices: GTA III's largest collision mesh has 879
    /// vertices. 10 bytes a triangle instead of 16 saves 1.5 MB.
    struct Triangle {
        uint16_t tri[3];
        Surface surface;
    };

    /// Model name
    std::string name;
    uint16_t modelid;

    Sphere boundingSphere;
    Box boundingBox;

    struct Shapes {
        std::vector<Sphere> spheres;
        std::vector<Box> boxes;
        std::vector<glm::vec3> vertices;
        std::vector<Triangle> faces;

        /// Bullet triangle mesh built from vertices and faces, shared by
        /// every instance of this model. Built on first use by
        /// CollisionInstance. One BVH per model, not per instance: the city
        /// has 8689 instances of 2909 models.
        std::shared_ptr<void> sharedMeshData;
        std::shared_ptr<void> sharedMeshShape;
    };

    /// Where the shapes are: their bytes in a COL file.
    std::shared_ptr<const std::string> file;
    uint32_t shapesOffset = 0;
    uint32_t shapesSize = 0;

    /// The shapes, read from the COL file unless someone holds them already.
    /// They are freed with the last pointer: the shapes of the whole map take
    /// about 3 MB, and only the ones near the player are in use.
    /// Never null; empty if the file can't be read.
    std::shared_ptr<Shapes> acquireShapes();
    /// Read them in the background; true when acquireShapes() has not to wait
    /// for the file any more.
    bool readShapesAhead() const;

private:
    std::weak_ptr<Shapes> shapes;
};

#endif
