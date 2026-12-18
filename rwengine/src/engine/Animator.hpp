#ifndef _RWENGINE_ANIMATOR_HPP_
#define _RWENGINE_ANIMATOR_HPP_

#include <rw/debug.hpp>
#include <rw/forward.hpp>

#include <utility>
#include <vector>

struct AnimationBone;
class ModelFrame;

/**
 * @brief calculates animation frame matrices, as well as procedural frame
 * animation.
 *
 * Animations are played using the playAnimation() interface, this will add
 * the animation to the animator. This sets the configuration to use for the
 * animation, such as it's speed and time.
 *
 * The Animator will blend all active animations together.
 */
class Animator {
    /**
     * @brief The AnimationState struct stores information about playing
     * animations
     */
    struct AnimationState {
        AnimationPtr animation;
        /// Timestamp of the last frame
        float time;
        /// Speed multiplier
        float speed;
        /// Automatically restart
        bool repeat;
        std::vector<std::pair<AnimationBone*, ModelFrame*>> boneInstances;
        /// The bones are still to be set to poseTime, by pose().
        bool isDue = false;
        float poseTime = 0.f;
    };

    /**
     * @brief model The model being animated.
     */
    ClumpPtr model;

    /**
     * @brief Currently playing animations
     */
    std::vector<AnimationState> animations;

public:
    Animator(const ClumpPtr& _model);

    AnimationPtr getAnimation(unsigned int slot) {
        if (slot < animations.size()) {
            return animations[slot].animation;
        }
        return nullptr;
    }

    void playAnimation(unsigned int slot, const AnimationPtr& anim, float speed,
                       bool repeat) {
        if (slot >= animations.size()) {
            animations.resize(slot + 1);
        }
        AnimationState& state = animations[slot];
        if (state.animation == anim) {
            // From the start again, as a driver's is on every tick. The bones
            // are the same.
            state.time = 0.f;
            state.speed = speed;
            state.repeat = repeat;
            return;
        }
        pose();  // the bones that only the old one moves stay as they are
        state = {anim, 0.f, speed, repeat, {}};
    }

    void setAnimationSpeed(unsigned int slot, float speed) {
        RW_CHECK(slot < animations.size(), "Slot out of range");
        if (slot < animations.size()) {
            animations[slot].speed = speed;
        }
    }

    /**
     * @brief tick Update animation paramters for server-side data.
     * @param dt
     */
    void tick(float dt) {
        advance(dt);
        pose();
    }

    /**
     * The two halves of tick(): move the time on, and set the bones for the
     * time of the last advance(). The second costs far more, and only who
     * looks at the bones needs it.
     */
    void advance(float dt);
    void pose();
    bool isPoseDue() const;

    /**
     * Returns true if the animation has finished playing.
     */
    bool isCompleted(unsigned int slot) const;
    float getAnimationTime(unsigned int slot) const;
    void setAnimationTime(unsigned int slot, float time);
};

#endif
