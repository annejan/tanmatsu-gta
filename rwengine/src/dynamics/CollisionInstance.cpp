#include "dynamics/CollisionInstance.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>

#ifdef _MSC_VER
#pragma warning(disable : 4305)
#endif
#include <btBulletDynamicsCommon.h>
#ifdef _MSC_VER
#pragma warning(default : 4305)
#endif

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "data/CollisionModel.hpp"
#include "data/ModelData.hpp"
#include "engine/GameWorld.hpp"
#include "objects/GameObject.hpp"
#include "objects/VehicleInfo.hpp"

void GameObjectMotionState::getWorldTransform(btTransform& tform) const {
    auto& position = m_object->getPosition();
    auto& rotation = m_object->getRotation();
    tform.setOrigin(btVector3(position.x, position.y, position.z));
    tform.setRotation(
        btQuaternion(rotation.x, rotation.y, rotation.z, rotation.w));
}

void GameObjectMotionState::setWorldTransform(const btTransform& tform) {
    auto& o = tform.getOrigin();
    auto r = tform.getRotation();
    glm::vec3 position(o.x(), o.y(), o.z());
    glm::quat rotation(r.w(), r.x(), r.y(), r.z());
    m_object->updateTransform(position, rotation);
}

CollisionInstance::~CollisionInstance() {
    if (m_body) {
        auto object = static_cast<GameObject*>(m_body->getUserPointer());
        object->engine->dynamicsWorld->removeRigidBody(m_body.get());
    }
}

bool CollisionInstance::createPhysicsBody(GameObject* object,
                                          CollisionModel* collision,
                                          DynamicObjectData* dynamics,
                                          VehicleHandlingInfo* handling) {
    cmpShape = std::make_unique<btCompoundShape>();
    const auto shapes = collision->acquireShapes();
    m_sharedShapes = shapes;

    m_motionState = std::make_unique<GameObjectMotionState>(object);
    btRigidBody::btRigidBodyConstructionInfo info(0.f, m_motionState.get(),
                                                  cmpShape.get());

    float colMin = std::numeric_limits<float>::max(),
          colMax = std::numeric_limits<float>::lowest();

    btTransform t;
    t.setIdentity();

    // Boxes
    for (const auto &box : shapes->boxes) {
        auto size = (box.max - box.min) / 2.f;
        auto mid = (box.min + box.max) / 2.f;
        auto bshape = std::make_unique<btBoxShape>(
            btVector3(size.x, size.y, size.z));
        t.setOrigin(btVector3(mid.x, mid.y, mid.z));
        cmpShape->addChildShape(t, bshape.get());

        colMin = std::min(colMin, mid.z - size.z);
        colMax = std::max(colMax, mid.z + size.z);

        m_shapes.push_back(std::move(bshape));
    }

    // Spheres
    for (const auto &sphere : shapes->spheres) {
        auto sshape = std::make_unique<btSphereShape>(sphere.radius);
        t.setOrigin(
            btVector3(sphere.center.x, sphere.center.y, sphere.center.z));
        cmpShape->addChildShape(t, sshape.get());

        colMin = std::min(colMin, sphere.center.z - sphere.radius);
        colMax = std::max(colMax, sphere.center.z + sphere.radius);

        m_shapes.push_back(std::move(sshape));
    }

    t.setIdentity();
    auto& verts = shapes->vertices;
    auto& faces = shapes->faces;
    if (!verts.empty() && !faces.empty()) {
        if (!shapes->sharedMeshShape) {
            auto vertArray = std::make_shared<btTriangleIndexVertexArray>();
            btIndexedMesh mesh;
            mesh.m_numTriangles = static_cast<int>(faces.size());
            mesh.m_triangleIndexBase =
                reinterpret_cast<const unsigned char*>(faces.data());
            mesh.m_triangleIndexStride =
                static_cast<int>(sizeof(CollisionModel::Triangle));
            mesh.m_numVertices = static_cast<int>(verts.size());
            mesh.m_vertexBase =
                reinterpret_cast<const unsigned char*>(verts.data());
            mesh.m_vertexStride = static_cast<int>(sizeof(glm::vec3));
            mesh.m_indexType = PHY_SHORT;
            mesh.m_vertexType = PHY_FLOAT;
            vertArray->addIndexedMesh(mesh, PHY_SHORT);
            auto trishape =
                std::make_shared<btBvhTriangleMeshShape>(vertArray.get(), true);
            trishape->setMargin(0.05f);
            shapes->sharedMeshData = vertArray;
            shapes->sharedMeshShape = trishape;
        }
        cmpShape->addChildShape(t, static_cast<btBvhTriangleMeshShape*>(
                                       shapes->sharedMeshShape.get()));
    }

    m_collisionHeight = colMax - colMin;

    if (dynamics) {
        if (dynamics->uprootForce > 0.f) {
            info.m_mass = 0.f;
        } else {
            btVector3 inert;
            cmpShape->calculateLocalInertia(dynamics->mass, inert);
            info.m_mass = dynamics->mass;
            info.m_localInertia = inert;
        }
    } else if (handling) {
        btVector3 inert;
        cmpShape->calculateLocalInertia(handling->mass, inert);
        info.m_mass = handling->mass;
        info.m_localInertia = inert;
    }

    m_body = std::make_unique<btRigidBody>(info);
    m_body->setUserPointer(object);
    object->engine->dynamicsWorld->addRigidBody(m_body.get());

    return true;
}

void CollisionInstance::changeMass(float newMass) {
    auto object = static_cast<GameObject*>(m_body->getUserPointer());
    auto& dynamicsWorld = object->engine->dynamicsWorld;
    dynamicsWorld->removeRigidBody(m_body.get());
    btVector3 inert;
    m_body->getCollisionShape()->calculateLocalInertia(newMass, inert);
    m_body->setMassProps(newMass, inert);
    dynamicsWorld->addRigidBody(m_body.get());
}
