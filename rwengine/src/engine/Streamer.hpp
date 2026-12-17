#ifndef _RWENGINE_STREAMER_HPP_
#define _RWENGINE_STREAMER_HPP_

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/vec3.hpp>

class GameWorld;
class InstanceObject;
class SimpleModelInfo;

/**
 * @brief Streams map instances in and out around a focus point.
 *
 * Map instances from the IPL files are registered here instead of loading
 * their model at once. Each update, the instances whose draw distance (or
 * physics radius, for instances with collision) reaches the focus are made
 * resident: model loaded, atomic and collision body created. Instances that
 * fall out of range by more than a margin are released, and a model or
 * texture slot that no resident instance uses any more is unloaded.
 *
 * Models and texture slots that something else loaded (a script object, a
 * vehicle, the start-up TXDs) are never unloaded here.
 */
class Streamer {
public:
    explicit Streamer(GameWorld* world);

    /// Register a map instance. Its model is not loaded until it is in range.
    void add(InstanceObject* instance);

    /**
     * @brief Give a registered instance another model (the script's
     * building swap). Returns false if the instance is not streamed.
     */
    bool changeModel(InstanceObject* instance, SimpleModelInfo* model);

    /// Unregister an instance that is being destroyed.
    void remove(InstanceObject* instance);

    /**
     * @brief Bring instances in range in and release those out of range.
     * @param focus the camera or player position.
     * @param force rescan even if the focus moved less than kRescanDistance.
     */
    void update(const glm::vec3& focus, bool force = false);

    /// Within 300 m of the focus: farther than any small object is drawn.
    bool isNear(const glm::vec3& position) const {
        const glm::vec3 d = position - lastFocus;
        return glm::dot(d, d) < 300.f * 300.f;
    }

    struct Stats {
        std::size_t registered = 0;
        std::size_t resident = 0;
        std::size_t modelsLoaded = 0;   ///< models the streamer loaded
        std::size_t slotsLoaded = 0;    ///< texture slots the streamer loaded
        std::size_t loadsThisUpdate = 0;
        std::size_t pendingLoads = 0;   ///< in range, not yet resident
        std::size_t modelLoadsTotal = 0;
        std::size_t modelUnloadsTotal = 0;
    };
    const Stats& getStats() const {
        return stats;
    }

    /// Scale applied to every stream radius (RW_STREAMSCALE, default 1).
    float radiusScale = 1.f;
    /// Instances with collision stay resident within this many metres.
    float physicsRadius = 60.f;
    /// Models made resident per update, nearest first; 0 means no limit.
    std::size_t loadBudget = 0;

private:
    struct Entry {
        InstanceObject* instance;
        SimpleModelInfo* model;
        float radius;  ///< stream in within this distance
        bool resident = false;
    };

    struct ModelState {
        int residentInstances = 0;  ///< resident streamed instances
        int streamedInstances = 0;  ///< registered streamed instances
        bool ownedByStreamer = false;
        bool failed = false;  ///< loaded no atomic: never retried
    };

    float streamRadius(SimpleModelInfo* model) const;
    void makeResident(Entry& e);
    void release(Entry& e);
    void acquireModel(SimpleModelInfo* model);
    void releaseModel(SimpleModelInfo* model);
    void releaseSlotIfUnused(const std::string& slot);

    GameWorld* world;
    std::vector<Entry> entries;
    std::unordered_map<InstanceObject*, std::size_t> index;
    std::unordered_map<SimpleModelInfo*, ModelState> models;
    std::unordered_map<std::string, int> slotModels;  ///< loaded models per slot
    std::unordered_map<std::string, bool> slotOwned;
    glm::vec3 lastFocus{1e9f};
    Stats stats;
};

#endif
