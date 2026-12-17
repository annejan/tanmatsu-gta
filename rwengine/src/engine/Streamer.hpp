#ifndef _RWENGINE_STREAMER_HPP_
#define _RWENGINE_STREAMER_HPP_

#include <cstddef>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <cstdint>

#include <gl/TextureData.hpp>
#include <rw/forward.hpp>

class GameWorld;
class InstanceObject;
class BaseModelInfo;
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

    /// A registered instance is somewhere else now.
    void moved(int index, const glm::vec3& position) {
        auto& p = places[static_cast<std::size_t>(index)];
        p = glm::vec4(position, p.w);
    }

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
    /// Read files in the background before they are needed, and let what is
    /// not near wait for them (RW_STREAMAHEAD=0: load all in range at once).
    bool ahead = true;
    /// With ahead: no more new instances in an update after this many ms,
    /// except near ones.
    float timeBudget = 8.f;

private:
    struct Entry {
        InstanceObject* instance;
        SimpleModelInfo* model;
        bool resident = false;
    };

    /// What went out of range while the second core may still draw it.
    struct Discarded {
        uint32_t lastPicture;  ///< the last one that may show it
        ClumpPtr model;
        TextureArchive textures;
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
    void destroyDiscarded();
    void scan(const glm::vec3& focus);
    /// Make all that is wanted resident, or the most urgent and those that
    /// are ready.
    void loadAll();
    void loadSome(const glm::vec3& focus, bool isNew);
    /// All files for it are in memory; asks for those that are not.
    bool filesReady(const Entry& e) const;

    GameWorld* world;
    std::vector<Entry> entries;
    /// Where each entry is, and within which distance it streams in, below
    /// zero while it is resident. Apart from the entries: a scan goes through
    /// all of them, and the memory of the instances is slow to reach.
    std::vector<glm::vec4> places;
    std::vector<Discarded> discarded;
    /// In range and not resident at the last scan, nearest first (distance as
    /// a part of the radius, entry).
    std::vector<std::pair<float, std::size_t>> wanted;
    /// A little farther: they come in range soon.
    std::vector<std::pair<float, std::size_t>> soon;
    unsigned updates = 0;
    bool needsScan = false;  ///< entries changed: wanted is out of date
    /// All models that take their textures from a slot.
    std::unordered_map<std::string, std::vector<BaseModelInfo*>> slotUsers;
    std::unordered_map<SimpleModelInfo*, ModelState> models;
    std::unordered_map<std::string, int> slotModels;  ///< loaded models per slot
    std::unordered_map<std::string, bool> slotOwned;
    glm::vec3 lastFocus{1e9f};
    Stats stats;
};

#endif
