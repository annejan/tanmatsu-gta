#ifndef _RWENGINE_INSTANCEOBJECT_HPP_
#define _RWENGINE_INSTANCEOBJECT_HPP_

#include "objects/GameObject.hpp"

#include <rw/forward.hpp>

#include <memory>

class BaseModelInfo;
class CollisionInstance;
class GameWorld;

/**
 * @struct InstanceObject
 *  A simple object instance
 */
class InstanceObject final : public GameObject {
    float health = 100.f;
    bool visible =true;
    bool floating = false;
    bool static_ = false;
    bool usePhysics = false;
    bool active_ = false;  // in GameWorld::activeInstances
    bool ticked_ = false;  // in GameWorld::tickedInstances
    int changeAtomic = -1;
    int streamIndex_ = -1;  // in the Streamer's table
    friend class Streamer;

    /**
     * The Atomic instance for this object
     */
    AtomicPtr atomic_;

    /// Keep GameWorld::activeInstances right after atomic_ or body changed.
    void updateActive();

    /// True while tickPhysics() has something to do.
    bool needsTick() const;
    /// Keep GameWorld::tickedInstances right after that changed.
    void updateTicked();

public:
    glm::vec3 scale;
    std::unique_ptr<CollisionInstance> body;
    DynamicObjectData* dynamics;

    InstanceObject(GameWorld* engine, const glm::vec3& pos,
                   const glm::quat& rot, const glm::vec3& scale,
                   BaseModelInfo* modelinfo,
                   DynamicObjectData* dyn, bool deferModel = false);

    /// Load the model if needed, create the atomic and the collision body.
    /// For instances created with deferModel (see Streamer).
    void streamIn();
    /// Drop the atomic and the collision body; the model may be unloaded.
    void streamOut();
    /// Change the model info only; the Streamer loads the model.
    void setModelInfoDeferred(BaseModelInfo* next) {
        changeModelInfo(next);
    }
    bool isStreamedIn() const {
        return atomic_ != nullptr;
    }
    ~InstanceObject() override;

    Type type() const override {
        return Instance;
    }

    const AtomicPtr& getAtomic() const {
        return atomic_;
    }

    void tick(float dt) override;

    void tickPhysics(float dt);

    void changeModel(BaseModelInfo* incoming, int atomicNumber = 0);

    void setPosition(const glm::vec3& pos) override;

    void setRotation(const glm::quat& r) override;

    bool takeDamage(const DamageInfo& damage) override;

    void setSolid(bool s);

    void setStatic(bool s);

    bool isStatic() const {
        return static_;
    }

    void setVisible(bool v) {
        visible = v;
    }

    bool isVisible() const {
        return visible;
    }

    void setFloating(bool f) {
        floating = f;
        updateTicked();
    }

    bool isFloating() const {
        return floating;
    }

    float getHealth() const {
        return health;
    }
};

#endif
