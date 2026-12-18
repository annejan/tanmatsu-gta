#include "engine/Animator.hpp"

#include <cmath>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <data/Clump.hpp>

#include "loaders/LoaderIFP.hpp"

#include <algorithm>
#include <cmath>

Animator::Animator(const ClumpPtr& _model) : model(_model) {
}

void Animator::advance(float dt) {
    if (model == nullptr) {
        return;
    }

    for (AnimationState& state : animations) {
        if (state.animation == nullptr) continue;

        state.time = state.time + dt;
        state.poseTime =
            state.repeat ? std::fmod(state.time, state.animation->duration)
                         : std::min(state.time, state.animation->duration);
        state.isDue = true;
    }
}

bool Animator::isPoseDue() const {
    return std::any_of(animations.begin(), animations.end(),
                       [](const AnimationState& s) { return s.isDue; });
}

void Animator::pose() {
    for (AnimationState& state : animations) {
        if (!state.isDue) continue;
        state.isDue = false;

        if (state.boneInstances.empty()) {
            state.boneInstances.reserve(state.animation->bones.size());
            for (auto& [name, bone] : state.animation->bones) {
                auto frame = model->findFrame(name);
                if (!frame || bone.empty()) {
                    continue;
                }
                state.boneInstances.emplace_back(&bone, frame);
            }
        }

        for (auto& [bone, frame] : state.boneInstances) {
            auto kf = bone->getInterpolatedKeyframe(state.poseTime);

            glm::vec3 translation{};
            if (bone->type != AnimationBone::R00) {
                translation = kf.position;
            }
            frame->setTranslation(frame->getDefaultTranslation() + translation);
            frame->setRotation(glm::mat3_cast(kf.rotation));
        }
    }
}

bool Animator::isCompleted(unsigned int slot) const {
    if (slot < animations.size()) {
        return animations[slot].animation
                   ? animations[slot].time >=
                         animations[slot].animation->duration
                   : true;
    }
    return false;
}

float Animator::getAnimationTime(unsigned int slot) const {
    if (slot < animations.size()) {
        return animations[slot].time;
    }
    return 0.f;
}

void Animator::setAnimationTime(unsigned int slot, float time) {
    if (slot < animations.size()) {
        animations[slot].time = time;
    }
}
