#include "engine/Streamer.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include <glm/glm.hpp>

#include "core/Logger.hpp"
#include "data/ModelData.hpp"
#include "engine/GameData.hpp"
#include "engine/GameWorld.hpp"
#include "objects/InstanceObject.hpp"
#include "render/ObjectRenderer.hpp"

namespace {
/// Rescan only after the focus moved this far, unless loads are pending.
constexpr float kRescanDistance = 4.f;
/// An instance is released beyond radius * kReleaseFactor + kReleaseMargin.
constexpr float kReleaseFactor = 1.1f;
constexpr float kReleaseMargin = 10.f;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    return s;
}
}  // namespace

Streamer::Streamer(GameWorld* world) : world(world) {
    if (const char* s = std::getenv("RW_STREAMSCALE")) {
        radiusScale = static_cast<float>(std::atof(s));
    }
    if (const char* s = std::getenv("RW_STREAMBUDGET")) {
        loadBudget = static_cast<std::size_t>(std::atoi(s));
    }
}

void Streamer::add(InstanceObject* instance) {
    auto model = instance->getModelInfo<SimpleModelInfo>();
    if (!model) {
        return;
    }
    index[instance] = entries.size();
    entries.push_back({instance, model, streamRadius(model)});
    models[model].streamedInstances++;
    stats.registered = entries.size();
}

float Streamer::streamRadius(SimpleModelInfo* model) const {
    float radius = model->getLargestLodDistance() *
                   ObjectRenderer::drawDistanceFactor() * radiusScale;
    if (model->getCollision()) {
        radius = std::max(radius, physicsRadius);
    }
    return radius;
}

bool Streamer::changeModel(InstanceObject* instance, SimpleModelInfo* model) {
    auto it = index.find(instance);
    if (it == index.end() || !model) {
        return false;
    }
    auto& e = entries[it->second];
    const bool wasResident = e.resident;
    if (wasResident) {
        release(e);
    }
    models[e.model].streamedInstances--;
    instance->setModelInfoDeferred(model);
    e.model = model;
    e.radius = streamRadius(model);
    models[model].streamedInstances++;
    if (wasResident) {
        makeResident(e);
    }
    return true;
}

void Streamer::remove(InstanceObject* instance) {
    auto it = index.find(instance);
    if (it == index.end()) {
        return;
    }
    const std::size_t i = it->second;
    if (entries[i].resident) {
        release(entries[i]);
    }
    models[entries[i].model].streamedInstances--;
    index.erase(it);
    if (i != entries.size() - 1) {
        entries[i] = entries.back();
        index[entries[i].instance] = i;
    }
    entries.pop_back();
    stats.registered = entries.size();
}

void Streamer::update(const glm::vec3& focus, bool force) {
    stats.loadsThisUpdate = 0;
    if (!force && stats.pendingLoads == 0 &&
        glm::distance(focus, lastFocus) < kRescanDistance) {
        return;
    }
    lastFocus = focus;

    // Release first, so memory is free before the loads.
    std::vector<std::pair<float, std::size_t>> wanted;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        auto& e = entries[i];
        const float d = glm::distance(focus, e.instance->getPosition());
        if (e.resident) {
            if (d > e.radius * kReleaseFactor + kReleaseMargin) {
                release(e);
            }
        } else if (d < e.radius) {
            wanted.emplace_back(d / e.radius, i);
        }
    }

    // Nearest (relative to its own radius) first.
    std::sort(wanted.begin(), wanted.end());
    std::size_t n = wanted.size();
    if (loadBudget != 0 && !force) {
        // The budget counts model loads; instances of loaded models are free.
        std::size_t loads = 0;
        for (std::size_t k = 0; k < wanted.size(); ++k) {
            if (!entries[wanted[k].second].model->isLoaded() &&
                ++loads > loadBudget) {
                n = k;
                break;
            }
        }
    }
    for (std::size_t k = 0; k < n; ++k) {
        makeResident(entries[wanted[k].second]);
    }
    stats.pendingLoads = wanted.size() - n;
}

void Streamer::makeResident(Entry& e) {
    acquireModel(e.model);
    if (!e.model->isLoaded()) {
        return;  // load failed: try again on the next scan
    }
    e.instance->streamIn();
    e.resident = true;
    models[e.model].residentInstances++;
    stats.resident++;
}

void Streamer::release(Entry& e) {
    e.instance->streamOut();
    e.resident = false;
    stats.resident--;
    auto& ms = models[e.model];
    if (--ms.residentInstances == 0) {
        releaseModel(e.model);
    }
}

void Streamer::acquireModel(SimpleModelInfo* model) {
    auto& ms = models[model];
    if (model->isLoaded() || ms.failed) {
        return;
    }
    auto& data = *world->data;
    const auto slot = lower(model->textureslot);
    const bool slotWasLoaded = data.textureSlots.count(slot) != 0;
    if (!data.loadModel(model->id()) || !model->isLoaded()) {
        // Some models (LODcommyland) load no atomic: do not retry them on
        // every scan.
        ms.failed = true;
        world->logger->warning("Streamer", "model not streamable: " + model->name);
        if (!slotWasLoaded && data.textureSlots.count(slot) != 0) {
            slotOwned[slot] = true;
            stats.slotsLoaded++;
            releaseSlotIfUnused(slot);
        }
        return;
    }
    if (!slotWasLoaded && data.textureSlots.count(slot) != 0) {
        slotOwned[slot] = true;
        stats.slotsLoaded++;
    }
    slotModels[slot]++;
    ms.ownedByStreamer = true;
    stats.modelsLoaded++;
    stats.modelLoadsTotal++;
    stats.loadsThisUpdate++;
}

void Streamer::releaseModel(SimpleModelInfo* model) {
    auto& ms = models[model];
    if (!ms.ownedByStreamer || !model->isLoaded()) {
        return;
    }
    // Objects other than streamed instances (script objects) hold a
    // reference to the model info: then the model must stay.
    if (model->getReferenceCount() > ms.streamedInstances) {
        return;
    }
    model->unload();
    ms.ownedByStreamer = false;
    stats.modelsLoaded--;
    stats.modelUnloadsTotal++;

    const auto slot = lower(model->textureslot);
    if (--slotModels[slot] <= 0) {
        slotModels.erase(slot);
        releaseSlotIfUnused(slot);
    }
}

void Streamer::releaseSlotIfUnused(const std::string& slot) {
    auto owned = slotOwned.find(slot);
    if (owned == slotOwned.end()) {
        return;
    }
    // Materials point into the slot: keep it while any loaded model,
    // streamed or not, takes its textures from it.
    for (auto& [id, info] : world->data->modelinfo) {
        if (info->isLoaded() && lower(info->textureslot) == slot) {
            return;
        }
    }
    world->data->textureSlots.erase(slot);
    slotOwned.erase(owned);
    stats.slotsLoaded--;
}
