#include <BulletCollision/CollisionShapes/btCapsuleShape.h>
#include <BulletCollision/CollisionShapes/btTriangleShape.h>
#include <BulletCollision/NarrowPhaseCollision/btContinuousConvexCollision.h>
#include <BulletCollision/NarrowPhaseCollision/btGjkEpaPenetrationDepthSolver.h>
#include <BulletCollision/NarrowPhaseCollision/btRaycastCallback.h>
#include <BulletCollision/NarrowPhaseCollision/btVoronoiSimplexSolver.h>

// A character's step sweeps its capsule against every triangle of the street
// whose box the sweep touches, and Bullet works out the time of impact of each
// with several rounds of GJK. Most are never touched. This leaves out the
// triangles that a plane keeps apart from the capsule all the way, up to the
// nearest hit so far: the plane of the triangle, or one through an edge and at
// right angles to it. What is left out could not have been a nearer hit, so
// the result stays the same.
//
// Bullet does not shorten the sweep after a hit; this does. The linker puts it
// in place of Bullet's own function (--wrap), so Bullet needs no change.

extern "C" void __wrap__ZN28btTriangleConvexcastCallback15processTriangleEP9btVector3ii(
    btTriangleConvexcastCallback* self, btVector3* triangle, int partId,
    int triangleIndex);

namespace {

bool staysApart(const btTriangleConvexcastCallback& cast,
                const btVector3* triangle) {
    if (cast.m_convexShape->getShapeType() != CAPSULE_SHAPE_PROXYTYPE) {
        return false;
    }
    const auto& capsule = *static_cast<const btCapsuleShape*>(cast.m_convexShape);
    const int up = capsule.getUpAxis();
    const btVector3 axis = cast.m_convexShapeFrom.getBasis().getColumn(up);
    if ((cast.m_convexShapeTo.getBasis().getColumn(up) - axis).length2() > 1e-8f) {
        return false;  // it turns on the way
    }

    // The middle of the capsule at the start and at the nearest hit so far, and
    // its half axis, where the triangle is.
    const btMatrix3x3& basis = cast.m_triangleToWorld.getBasis();
    const btVector3& origin = cast.m_triangleToWorld.getOrigin();
    const btVector3& start = cast.m_convexShapeFrom.getOrigin();
    const btVector3 end = start + (cast.m_convexShapeTo.getOrigin() - start) *
                                      cast.m_hitFraction;
    const btVector3 from = (start - origin) * basis;
    const btVector3 to = (end - origin) * basis;
    const btVector3 half = (axis * basis) * capsule.getHalfHeight();
    // More than the distance at which Bullet calls it a hit (0.001).
    constexpr btScalar kSlack = 0.01f;
    const btScalar reach =
        capsule.getRadius() + cast.m_triangleCollisionMargin + kSlack;

    const btVector3 edges[3] = {triangle[1] - triangle[0],
                                triangle[2] - triangle[1],
                                triangle[0] - triangle[2]};
    const btVector3 normal = edges[0].cross(edges[1]);
    const btScalar size2 = normal.length2();
    if (size2 < 1e-10f) {
        return false;
    }
    // `apart` is how far the axis of the capsule stays from the plane, times
    // the length of its normal.
    auto isFar = [reach](btScalar apart, btScalar length2) {
        return apart > 0.f && apart * apart > reach * reach * length2;
    };

    const btScalar a = normal.dot(from - triangle[0]);
    const btScalar b = normal.dot(to - triangle[0]);
    const btScalar lean = btFabs(normal.dot(half));
    if (isFar(btMin(a, b) - lean, size2) || isFar(-btMax(a, b) - lean, size2)) {
        return true;
    }
    for (int i = 0; i < 3; ++i) {
        const btVector3 out = edges[i].cross(normal);
        const btScalar apart = btMin(out.dot(from - triangle[i]),
                                     out.dot(to - triangle[i])) -
                               btFabs(out.dot(half));
        if (isFar(apart, out.length2())) {
            return true;
        }
    }
    return false;
}

}  // namespace

/// Bullet's processTriangle(), but for staysApart() and the last two lines.
extern "C" void __wrap__ZN28btTriangleConvexcastCallback15processTriangleEP9btVector3ii(
    btTriangleConvexcastCallback* self, btVector3* triangle, int partId,
    int triangleIndex) {
    if (staysApart(*self, triangle)) {
        return;
    }
    btTriangleShape shape(triangle[0], triangle[1], triangle[2]);
    shape.setMargin(self->m_triangleCollisionMargin);
    btVoronoiSimplexSolver simplex;
    btGjkEpaPenetrationDepthSolver penetration;
    btContinuousConvexCollision caster(self->m_convexShape, &shape, &simplex,
                                       &penetration);
    btConvexCast::CastResult result;
    result.m_fraction = 1.f;
    result.m_allowedPenetration = self->m_allowedPenetration;
    if (!caster.calcTimeOfImpact(self->m_convexShapeFrom, self->m_convexShapeTo,
                                 self->m_triangleToWorld,
                                 self->m_triangleToWorld, result) ||
        result.m_normal.length2() <= 0.0001f ||
        result.m_fraction >= self->m_hitFraction) {
        return;
    }
    result.m_normal.normalize();
    const btScalar nearest =
        self->reportHit(result.m_normal, result.m_hitPoint, result.m_fraction,
                        partId, triangleIndex);
    // 1 when the hit does not count. A little more than the hit, so that the
    // last of several at the same distance still wins.
    self->m_hitFraction = btMin(self->m_hitFraction, nearest * 1.0001f + 1e-6f);
}
