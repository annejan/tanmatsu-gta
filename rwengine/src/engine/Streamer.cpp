#include "engine/Streamer.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>

#include <glm/glm.hpp>

#include <platform/ReadAhead.hpp>
#include <rw/StreamTimes.hpp>

#include "core/Logger.hpp"
#include "data/CollisionModel.hpp"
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
/// A focus that moved farther than this between two updates is elsewhere.
constexpr float kJumpDistance = 30.f;
/// What has to be there at once: bodies within this distance, and all within
/// this part of their radius.
constexpr float kNearBody = 35.f;
constexpr float kNearPart = 0.7f;
/// Files to read in the background while one is made into a model.
constexpr std::size_t kReadBefore = 12;
/// Files that are not there yet, before an update stops looking.
constexpr std::size_t kMostNotReady = 12;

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
    if (const char* s = std::getenv("RW_STREAMAHEAD")) {
        ahead = std::atoi(s) != 0;
    }
}

void Streamer::add(InstanceObject* instance) {
    auto model = instance->getModelInfo<SimpleModelInfo>();
    if (!model) {
        return;
    }
    instance->streamIndex_ = static_cast<int>(entries.size());
    entries.push_back({instance, model});
    places.emplace_back(instance->getPosition(), streamRadius(model));
    needsScan = true;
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
    if (instance->streamIndex_ < 0 || !model) {
        return false;
    }
    const auto i = static_cast<std::size_t>(instance->streamIndex_);
    auto& e = entries[i];
    const bool wasResident = e.resident;
    if (wasResident) {
        release(e);
    }
    models[e.model].streamedInstances--;
    instance->setModelInfoDeferred(model);
    e.model = model;
    places[i].w = streamRadius(model);
    needsScan = true;
    models[model].streamedInstances++;
    if (wasResident) {
        makeResident(e);
    }
    return true;
}

void Streamer::remove(InstanceObject* instance) {
    if (instance->streamIndex_ < 0) {
        return;
    }
    const auto i = static_cast<std::size_t>(instance->streamIndex_);
    if (entries[i].resident) {
        release(entries[i]);
    }
    models[entries[i].model].streamedInstances--;
    instance->streamIndex_ = -1;
    if (i != entries.size() - 1) {
        entries[i] = entries.back();
        places[i] = places.back();
        entries[i].instance->streamIndex_ = static_cast<int>(i);
    }
    entries.pop_back();
    places.pop_back();
    needsScan = true;
    stats.registered = entries.size();
}

void Streamer::update(const glm::vec3& focus, bool force) {
    stats.loadsThisUpdate = 0;
    if (!discarded.empty()) {
        destroyDiscarded();
    }
    const float movedBy = glm::distance(focus, lastFocus);
    const bool rescan = force || needsScan || movedBy >= kRescanDistance;
    if (!rescan && wanted.empty()) {
        return;
    }
    auto& times = StreamTimes::get();
    times.begin();
    if (rescan) {
        scan(focus);
    }
    // At a new place all must be there at once.
    if (!ahead || force || movedBy > kJumpDistance) {
        loadAll();
    } else {
        loadSome(focus, rescan);
    }
    stats.pendingLoads = wanted.size();
    times.end();
}

void Streamer::scan(const glm::vec3& focus) {
    lastFocus = focus;
    needsScan = false;
    wanted.clear();
    soon.clear();

    // Release first, so memory is free before the loads.
    for (std::size_t i = 0; i < places.size(); ++i) {
        const glm::vec4& p = places[i];
        glm::vec3 to = glm::vec3(p) - focus;
        if (p.w > 0.f) {
            const float d2 = glm::dot(to, to);
            const float far = p.w * kReleaseFactor + kReleaseMargin;
            if (d2 < p.w * p.w) {
                wanted.emplace_back(std::sqrt(d2) / p.w, i);
            } else if (ahead && d2 < far * far) {
                soon.emplace_back(std::sqrt(d2) / p.w, i);
            }
        } else if (p.w < 0.f) {
            auto& e = entries[i];
            if (e.instance->dynamics) {  // the physics may have moved it
                to = e.instance->getPosition() - focus;
            }
            const float leave = -p.w * kReleaseFactor + kReleaseMargin;
            if (glm::dot(to, to) > leave * leave) {
                release(e);
            }
        }
    }
    // Nearest (relative to its own radius) first.
    std::sort(wanted.begin(), wanted.end());
    std::sort(soon.begin(), soon.end());
}

void Streamer::loadAll() {
    std::size_t n = wanted.size();
    if (loadBudget != 0) {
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
    // The next ones are read while this one is made.
    std::size_t asked = 0;
    for (std::size_t k = 0; k < n; ++k) {
        if (ahead) {
            for (asked = std::max(asked, k); asked < std::min(n, k + kReadBefore); ++asked) {
                filesReady(entries[wanted[asked].second]);
            }
        }
        makeResident(entries[wanted[k].second]);
    }
    wanted.erase(wanted.begin(), wanted.begin() + static_cast<std::ptrdiff_t>(n));
}

void Streamer::loadSome(const glm::vec3& focus, bool isNew) {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    bool hasTime = true;
    std::size_t left = 0, notReady = 0;
    for (const auto& w : wanted) {
        auto& e = entries[w.second];
        const glm::vec4& p = places[w.second];
        const glm::vec3 to = glm::vec3(p) - focus;
        const float d2 = glm::dot(to, to);
        // Ground and walls close by, and what is well inside its distance.
        const bool isUrgent = (e.model->getCollision() && d2 < kNearBody * kNearBody) ||
                              d2 < p.w * p.w * kNearPart * kNearPart;
        // Without time left there is no need to know; and the first few that
        // are not there tell enough, the files come in this order.
        if (isUrgent || (hasTime && notReady < kMostNotReady &&
                         (filesReady(e) || (++notReady, false)))) {
            makeResident(e);
            hasTime = std::chrono::duration<float, std::milli>(Clock::now() - start).count() <
                      timeBudget;
        } else {
            wanted[left++] = w;
        }
    }
    wanted.resize(left);
    // Asking costs time too: when the list is new, and now and then for what
    // had no room.
    if (isNew || ++updates % 4 == 0) {
        for (const auto& w : soon) {
            filesReady(entries[w.second]);
        }
        ReadAhead::get().tick();
    }
}

bool Streamer::filesReady(const Entry& e) const {
    auto& index = world->data->index;
    bool all = true;
    if (!e.model->isLoaded()) {
        const auto failed = models.find(e.model);
        if (failed != models.end() && failed->second.failed) {
            return true;
        }
        const auto slot = lower(e.model->textureslot);
        if (world->data->textureSlots.count(slot) == 0) {
            all = index.readAhead(slot + ".txd");
        }
        all = index.readAhead(e.model->name + ".dff") && all;
    }
    if (auto collision = e.model->getCollision()) {
        all = collision->readShapesAhead() && all;
    }
    return all;
}

void Streamer::makeResident(Entry& e) {
    acquireModel(e.model);
    if (!e.model->isLoaded()) {
        return;  // load failed: try again on the next scan
    }
    {
        StreamTimes::Scope time(StreamTimes::Body);
        ++StreamTimes::get().bodies;
        e.instance->streamIn();
    }
    e.resident = true;
    auto& radius = places[static_cast<std::size_t>(e.instance->streamIndex_)].w;
    radius = -std::abs(radius);
    models[e.model].residentInstances++;
    stats.resident++;
}

void Streamer::release(Entry& e) {
    StreamTimes::Scope time(StreamTimes::Free);
    e.instance->streamOut();
    e.resident = false;
    places[static_cast<std::size_t>(e.instance->streamIndex_)] = glm::vec4(
        e.instance->getPosition(),
        std::abs(places[static_cast<std::size_t>(e.instance->streamIndex_)].w));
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
    discarded.push_back({SoftInUse::lastQueued(), model->getModel(), {}});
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
    if (slotUsers.empty()) {
        for (auto& [id, info] : world->data->modelinfo) {
            slotUsers[lower(info->textureslot)].push_back(info.get());
        }
    }
    for (auto info : slotUsers[slot]) {
        if (info->isLoaded()) {
            return;
        }
    }
    auto textures = world->data->textureSlots.find(slot);
    if (textures != world->data->textureSlots.end()) {
        discarded.push_back({SoftInUse::lastQueued(), nullptr, std::move(textures->second)});
        world->data->textureSlots.erase(textures);
    }
    slotOwned.erase(owned);
    stats.slotsLoaded--;
}

void Streamer::destroyDiscarded() {
    // In the order they came, so the first that must wait ends it.
    std::size_t n = 0;
    while (n < discarded.size() && SoftInUse::isOver(discarded[n].lastPicture)) {
        ++n;
    }
    SoftInUse::Safe noPictureUsesThem;
    discarded.erase(discarded.begin(), discarded.begin() + static_cast<std::ptrdiff_t>(n));
}
