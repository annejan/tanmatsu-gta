#include "data/Chase.hpp"

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <fstream>
#include <utility>

#include <rw/debug.hpp>

#include <glm/gtc/quaternion.hpp>

#include "engine/GameWorld.hpp"
#include "objects/GameObject.hpp"

#define KEYFRAMES_PER_SECOND 30

namespace {
struct ChaseEntryRecord {
    int16_t velocity[3];
    int8_t right[3];
    int8_t up[3];
    uint8_t steering;
    uint8_t driving;
    uint8_t braking;
    uint8_t handbrake;
    glm::vec3 position{};
};

static_assert(sizeof(ChaseEntryRecord) == 28,
              "ChaseEntryRecord is not 28 bytes");

constexpr size_t kWindowFrames = 256;

size_t recordCount(std::ifstream &chaseFile) {
    chaseFile.seekg(0, std::ios_base::end);
    size_t fileLength = chaseFile.tellg();
    RW_CHECK(fileLength % sizeof(ChaseEntryRecord) == 0,
             "File is not a mulitple of 28 byte");
    return fileLength / sizeof(ChaseEntryRecord);
}
}  // namespace

size_t ChaseKeyframe::count(const std::string &filePath) {
    std::ifstream chaseFile(filePath, std::ios_base::binary);
    return chaseFile.is_open() ? recordCount(chaseFile) : 0;
}

bool ChaseKeyframe::load(const std::string &filePath,
                         std::vector<ChaseKeyframe> &frames, size_t first,
                         size_t maxFrames) {
    std::ifstream chaseFile(filePath, std::ios_base::binary);
    RW_CHECK(chaseFile.is_open(), "Failed to open chase file");
    if (!chaseFile.is_open()) {
        return false;
    }

    const size_t total = recordCount(chaseFile);
    first = std::min(first, total);
    std::vector<ChaseEntryRecord> records(std::min(maxFrames, total - first));
    chaseFile.seekg(first * sizeof(ChaseEntryRecord));
    chaseFile.read(reinterpret_cast<char *>(records.data()),
                   records.size() * sizeof(ChaseEntryRecord));
    if (!chaseFile) {
        return false;
    }

    frames.reserve(frames.size() + records.size());
    for (const ChaseEntryRecord &rec : records) {
        glm::vec3 velocity{
            rec.velocity[0] / 16383.5f,
            rec.velocity[1] / 16383.5f,
            rec.velocity[2] / 16383.5f,
        };
        glm::vec3 right{
            rec.right[0] / 127.5f,
            rec.right[1] / 127.5f,
            rec.right[2] / 127.5f,
        };
        glm::vec3 up{
            rec.up[0] / 127.5f,
            rec.up[1] / 127.5f,
            rec.up[2] / 127.5f,
        };
        glm::mat3 rotation(right, up, glm::cross(right, up));
        frames.emplace_back(velocity, rec.steering, rec.driving, rec.braking,
                            !!rec.handbrake, rec.position,
                            glm::quat_cast(rotation));
    }

    return true;
}

bool ChaseCoordinator::addChaseVehicle(GameObject *vehicle, int index,
                                       const std::string &pathFile) {
    // The first windows differ in length, so that the vehicles don't all
    // read their file in the same frame later on.
    const size_t firstWindow =
        kWindowFrames / 2 + (static_cast<size_t>(index) % 16) * 8;
    std::vector<ChaseKeyframe> window;
    bool result = ChaseKeyframe::load(pathFile, window, 0, firstWindow);
    RW_CHECK(result, "Failed to load chase keyframes: " + pathFile);
    chaseVehicles[index] = {pathFile, ChaseKeyframe::count(pathFile), 0,
                            std::move(window), vehicle};
    return result;
}

GameObject *ChaseCoordinator::getChaseVehicle(int index) {
    return chaseVehicles.at(index).object;
}

void ChaseCoordinator::removeChaseVehicle(int index) {
    auto it = chaseVehicles.find(index);
    RW_CHECK(it != chaseVehicles.end(), "Vehicle not in chase");
    if (it != chaseVehicles.end()) {
        chaseVehicles.erase(it);
    }
}

void ChaseCoordinator::start() {
    chaseTime = 0.f;
}

void ChaseCoordinator::update(float dt) {
    chaseTime += dt;
    if (chaseTime < 0.f) return;
    auto frameNum = static_cast<size_t>(chaseTime * KEYFRAMES_PER_SECOND);
    for (auto &[index, chase] : chaseVehicles) {
        RW_CHECK(frameNum < chase.frameCount,
                 "Vehicle out of chase keyframes");
        if (frameNum >= chase.frameCount) continue;

        if (frameNum < chase.windowStart ||
            frameNum >= chase.windowStart + chase.window.size()) {
            chase.window.clear();
            chase.windowStart = frameNum;
            if (!ChaseKeyframe::load(chase.pathFile, chase.window, frameNum,
                                     kWindowFrames)) {
                continue;
            }
        }

        const ChaseKeyframe &kf = chase.window[frameNum - chase.windowStart];
        chase.object->setPosition(kf.position);
        chase.object->setRotation(kf.rotation);
    }
}

void ChaseCoordinator::reserve(size_t nr) {
    chaseVehicles.reserve(nr);
}

void ChaseCoordinator::cleanup() {
    for (auto &[index, chase] : chaseVehicles) {
        chase.object->engine->destroyObject(chase.object);
    }
    chaseVehicles.clear();
}
