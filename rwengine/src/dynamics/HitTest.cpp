#include "HitTest.hpp"
#include <objects/GameObject.hpp>

#include <utility>

#ifdef _MSC_VER
#pragma warning(disable : 4305 5033)
#endif
#include <btBulletDynamicsCommon.h>

#ifdef _MSC_VER
#pragma warning(default : 4305 5033)
#endif

namespace {

// Asks the broadphase directly. A ghost object put into the world and taken
// out again finds the same ones, but changes the tree and the pairs twice:
// every driver does this on every tick.
HitTest::TestResult HitTestWithShape(btDiscreteDynamicsWorld& world, btCollisionShape& shape,
        const glm::vec3& center, const glm::quat& rotation) {
    struct Collect final : public btBroadphaseAabbCallback {
        HitTest::TestResult result;

        bool process(const btBroadphaseProxy* proxy) override {
            // The filters of an object that is added without any.
            constexpr int kGroup = btBroadphaseProxy::StaticFilter;
            constexpr int kMask =
                btBroadphaseProxy::AllFilter ^ btBroadphaseProxy::StaticFilter;
            if ((proxy->m_collisionFilterGroup & kMask) != 0 &&
                (proxy->m_collisionFilterMask & kGroup) != 0) {
                auto body = static_cast<btCollisionObject*>(proxy->m_clientObject);
                result.push_back(
                    {body, static_cast<GameObject*>(body->getUserPointer())});
            }
            return true;
        }
    } collect;

    btTransform xform{};
    xform.setOrigin({center.x, center.y, center.z});
    xform.setRotation({rotation.x, rotation.y, rotation.z, rotation.w});
    btVector3 low, high;
    shape.getAabb(xform, low, high);
    world.getBroadphase()->aabbTest(low, high, collect);
    return std::move(collect.result);
}

} // namespace

HitTest::TestResult HitTest::sphereTest(const glm::vec3& center, float radius) {
    btSphereShape sphere {radius};
    return HitTestWithShape(_world, sphere, center, {});
}

HitTest::TestResult HitTest::boxTest(const glm::vec3 &center, const glm::vec3 &size, const glm::quat& rotation) {
    btBoxShape box {{size.x, size.y, size.z}};
    return HitTestWithShape(_world, box, center, rotation);
}
