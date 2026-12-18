#include "engine/SaveState.hpp"

#include <algorithm>
#include <cstring>
#include <type_traits>

#include "ai/AIGraphNode.hpp"
#include "ai/PlayerController.hpp"
#include "core/Logger.hpp"
#include "data/ModelData.hpp"
#include "data/ZoneData.hpp"
#include "engine/Garage.hpp"
#include "engine/GameData.hpp"
#include "engine/GameState.hpp"
#include "engine/GameWorld.hpp"
#include "engine/Payphone.hpp"
#include "engine/Streamer.hpp"
#include "objects/CharacterObject.hpp"
#include "objects/InstanceObject.hpp"
#include "objects/PickupObject.hpp"
#include "objects/VehicleObject.hpp"
#include "script/SCMFile.hpp"
#include "script/ScriptMachine.hpp"

namespace {
constexpr std::uint32_t kMagic = 0x5357524f;  // "ORWS"
/// Raise it when the contents change: an older file is then refused.
constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kHeader = 4 + sizeof(BasicState) + 4 + 4;
static_assert(sizeof(BasicState) == 0xBC, "BasicState is not the right size");

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = ~0u;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/// No script has a handle to a car that the player left in a hideout, but it
/// is still there after a save.
bool isInHideout(const GameWorld& world, GameObject* vehicle) {
    return std::any_of(
        world.garages.begin(), world.garages.end(), [&](const auto& garage) {
            return (garage->type == GarageType::Hideout1 ||
                    garage->type == GarageType::Hideout2 ||
                    garage->type == GarageType::Hideout3) &&
                   garage->isObjectInsideGarage(vehicle);
        });
}
}  // namespace

/// Reads or writes, in the byte order of the PC and the badge. Sizes are the
/// same on both: no size_t, long or pointer goes in here.
class SaveState::Archive {
public:
    /// Writes to the end of the file.
    explicit Archive(std::vector<std::uint8_t>& file)
        : isWriting(true), out(&file) {
    }
    /// Reads from begin to end.
    Archive(const std::uint8_t* begin, const std::uint8_t* end)
        : isWriting(false), in(begin), end(end) {
    }

    const bool isWriting;

    bool isGood() const {
        return good;
    }
    void fail() {
        good = false;
    }
    bool isAtEnd() const {
        return in == end;
    }

    void bytes(void* data, std::size_t size) {
        if (isWriting) {
            const auto from = static_cast<const std::uint8_t*>(data);
            out->insert(out->end(), from, from + size);
        } else if (good && size <= std::size_t(end - in)) {
            std::memcpy(data, in, size);
            in += size;
        } else {
            good = false;
            std::memset(data, 0, size);
        }
    }

    template <class T>
    void operator()(T& value) {
        static_assert(std::is_trivially_copyable_v<T> &&
                          !std::is_pointer_v<T> &&
                          (sizeof(std::size_t) == 4 ||
                           !std::is_same_v<T, std::size_t>),
                      "give it a type that is as large on the PC as on the badge");
        bytes(&value, sizeof(T));
    }
    void operator()(std::string& text) {
        text.resize(count(text.size()));
        bytes(text.data(), text.size());
    }
    template <class A, class B, class... More>
    void operator()(A& a, B& b, More&... more) {
        (*this)(a);
        (*this)(b, more...);
    }

    /// A value that has another type or place in the game.
    template <class T>
    T value(T now) {
        (*this)(now);
        return now;
    }

    /// The number of things that follow. Each takes a byte or more, so a
    /// number beyond the rest of the file is wrong.
    std::uint32_t count(std::size_t now) {
        const auto n = value(std::uint32_t(now));
        if (!isWriting && n > std::size_t(end - in)) {
            good = false;
            return 0;
        }
        return n;
    }

    /// Something that has to be the same when the save is read.
    void same(std::uint32_t now) {
        if (value(now) != now) good = false;
    }

private:
    bool good = true;
    std::vector<std::uint8_t>* out = nullptr;
    const std::uint8_t* in = nullptr;
    const std::uint8_t* end = nullptr;
};

namespace {
/// The place in the script's globals that a pointer points to.
template <class Archive>
void global(Archive& a, ScriptMachine& vm, ScriptInt*& pointer) {
    const auto size = vm.getGlobalData().size();
    const auto offset =
        a.value(pointer ? vm.getGlobalOffset(*pointer) : ~std::uint32_t(0));
    if (a.isWriting) return;
    pointer = offset <= size - sizeof(ScriptInt)
                  ? reinterpret_cast<ScriptInt*>(vm.getGlobals() + offset)
                  : nullptr;
}

template <class Archive, class Map>
void names(Archive& a, Map& map) {
    auto n = a.count(map.size());
    if (a.isWriting) {
        for (auto& [index, name] : map) {
            a.value(index);
            a(name);
        }
        return;
    }
    while (n-- > 0 && a.isGood()) {
        const auto index = a.value(typename Map::key_type{});
        a(map[index]);
    }
}
}  // namespace

void SaveState::serializeScript(Archive& a, GameState& state) {
    auto& vm = *state.script;
    auto& globals = vm.getGlobalData();
    // Another main.scm has its variables and instructions in other places.
    a.same(std::uint32_t(globals.size()));
    a.same(vm.getFile().getMainSize());
    if (!a.isGood()) return;
    a.bytes(globals.data(), globals.size());
    global(a, vm, state.scriptOnMissionFlag);
    global(a, vm, state.scriptTimerVariable);
    a(state.scriptTimerPaused);

    auto& threads = vm.getThreads();
    auto n = a.count(threads.size());
    auto thread = threads.begin();
    while (n-- > 0 && a.isGood()) {
        if (!a.isWriting) {
            vm.startThread(0);
            thread = std::prev(threads.end());
        }
        auto& t = *thread++;
        a(t.name, t.baseAddress, t.programCounter, t.conditionCount,
          t.conditionResult, t.conditionMask, t.conditionAND, t.wakeCounter,
          t.isMission, t.finished, t.stackDepth, t.calls, t.deathOrArrestCheck,
          t.wastedOrBusted, t.allowWaitSkip);
        // Only the first few of the 256 variables are ever used.
        std::size_t used = t.locals.size();
        while (used > 0 && t.locals[used - 1] == 0) --used;
        used = a.count(used);
        if (used > t.locals.size() || t.stackDepth > t.calls.size() ||
            t.programCounter >= vm.getFile().getMainSize()) {
            a.fail();
            return;
        }
        a.bytes(t.locals.data(), used);
        t.name[sizeof(t.name) - 1] = 0;
    }
}

void SaveState::serializeState(Archive& a, GameState& state) {
    a(state.gameTime, state.currentProgress, state.maxProgress,
      state.maxWantedLevel);

    auto& player = state.playerInfo;
    a(player.money, player.displayedMoney, player.hiddenPackagesCollected,
      player.hiddenPackageCount, player.neverTired, player.fastReload,
      player.thaneOfLibertyCity, player.singlePayerHealthcare);
    a(state.gameStats);

    a(state.overrideNextRestart, state.nextRestartLocation,
      state.hospitalIslandOverride, state.policeIslandOverride);
    for (auto restarts : {&state.hospitalRestarts, &state.policeRestarts}) {
        restarts->resize(a.count(restarts->size()));
        for (auto& restart : *restarts) a(restart);
    }

    a(state.fadeIn, state.fadeStart, state.fadeTime, state.fadeSound,
      state.fadeColour, state.currentSplash, state.isIntroPlaying,
      state.isCinematic, state.hudFlash, state.lastMissionName);
    a(state.bigNVeinyPickupsCollected, state.cameraNear, state.cameraFixed,
      state.cameraPosition, state.cameraRotation);
    a(state.scriptContacts);

    for (auto list : {&state.importExportPortland, &state.importExportShoreside,
                      &state.importExportUnused}) {
        *list = a.value(std::uint32_t(list->to_ulong()));
    }

    names(a, state.specialCharacters);
    names(a, state.specialModels);
    if (!a.isWriting) {
        // The models of these numbers are to be loaded from other files.
        for (const auto& [index, name] : decltype(state.specialCharacters)(
                 state.specialCharacters)) {
            state.world->loadSpecialCharacter(index, name);
        }
        for (const auto& [index, name] :
             decltype(state.specialModels)(state.specialModels)) {
            state.world->loadSpecialModel(index, name);
        }
    }

    auto n = a.count(state.radarBlips.size());
    auto next = state.radarBlips.begin();
    while (n-- > 0 && a.isGood()) {
        BlipData read;
        auto& blip = a.isWriting ? (next++)->second : read;
        a(blip.id, blip.type, blip.target, blip.coord, blip.texture,
          blip.colour, blip.dimmed, blip.size, blip.brightness, blip.display);
        if (!a.isWriting) state.radarBlips[blip.id] = blip;
    }

    auto& generators = state.vehicleGenerators;
    if (const auto count = a.count(generators.size()); !a.isWriting) {
        generators.clear();
        for (std::uint32_t i = 0; i < count; ++i) {
            generators.emplace_back(i, glm::vec3(), 0.f, 0, 0, 0, false, 0, 0,
                                    0, 0, 0, 0);
        }
    }
    for (auto& g : generators) {
        a(g.position, g.heading, g.vehicleID, g.colourFG, g.colourBG,
          g.alwaysSpawn, g.alarmThreshold, g.lockedThreshold, g.minDelay,
          g.maxDelay, g.lastSpawnTime, g.remainingSpawns);
    }
}

void SaveState::serializeZones(Archive& a, GameState& state) {
    auto& zones = state.world->data->gamezones;
    a.same(std::uint32_t(zones.size()));
    for (auto& zone : zones) {
        if (!a.isGood()) return;
        a(zone.gangDensityDay, zone.gangDensityNight, zone.gangCarDensityDay,
          zone.gangCarDensityNight, zone.pedGroupDay, zone.pedGroupNight);
    }

    // The roads and pavements that the script has closed.
    auto& nodes = state.world->aigraph.nodes;
    a.same(std::uint32_t(nodes.size()));
    if (!a.isGood()) return;
    for (std::size_t i = 0; i < nodes.size(); i += 8) {
        const auto last = std::min(nodes.size(), i + 8);
        std::uint8_t closed = 0;
        for (std::size_t k = i; k < last; ++k) {
            closed |= std::uint8_t(nodes[k]->disabled << (k - i));
        }
        a(closed);
        for (std::size_t k = i; k < last; ++k) {
            nodes[k]->disabled = (closed >> (k - i)) & 1;
        }
    }
}

void SaveState::serializePlaces(Archive& a, GameState& state) {
    auto& world = *state.world;

    // Garages look for their doors among the objects of the map: read them
    // while these are all that there is.
    auto n = a.count(world.garages.size());
    for (std::uint32_t i = 0; i < n && a.isGood(); ++i) {
        glm::vec3 min{}, max{};
        GarageType type{};
        if (a.isWriting) {
            const auto& g = *world.garages[i];
            min = g.min;
            max = g.max;
            type = g.type;
        }
        a(min, max, type);
        auto& g = a.isWriting ? *world.garages[i]
                              : *world.createGarage(min, max, type);
        a(g.active, g.garageTimer, g.swingType, g.needsToUpdate, g.fraction,
          g.step, g.doorHeight, g.targetModel, g.state, g.resprayDone);
        if (!a.isWriting && g.doorObject) g.updateDoor();
    }

    n = a.count(world.payphones.size());
    for (std::uint32_t i = 0; i < n && a.isGood(); ++i) {
        const auto coord =
            a.value(a.isWriting ? world.payphones[i]->coord : glm::vec2());
        auto& p =
            a.isWriting ? *world.payphones[i] : *world.createPayphone(coord);
        a(p.state, p.callTimer, p.message);
    }
}

void SaveState::serializeInstances(Archive& a, GameState& state) {
    auto& world = *state.world;
    auto& pool = world.instancePool;
    // The map's own objects get the same numbers in every new game. With
    // another map the script's handles would point to something else.
    a.same(world.lastMapInstance);
    if (!a.isGood()) return;

    const auto modelOf = [](const InstanceObject& object) {
        const auto info = object.getModelInfo<BaseModelInfo>();
        return info ? info->id() : ModelID(0);
    };

    // What the script has changed on the map.
    auto n = a.count(world.changedInstances.size());
    auto changed = world.changedInstances.begin();
    while (n-- > 0 && a.isGood()) {
        const auto id = a.value(a.isWriting ? *changed++ : GameObjectID(0));
        auto object = static_cast<InstanceObject*>(pool.find(id));
        if (!object) {
            a.fail();
            return;
        }
        const auto model = a.value(modelOf(*object));
        const auto isVisible = a.value(object->isVisible());
        if (a.isWriting) continue;
        world.changedInstances.insert(id);
        object->setVisible(isVisible);
        if (model != modelOf(*object)) {
            world.changeInstanceModel(
                object, world.data->findModelInfo<SimpleModelInfo>(model));
        }
    }

    // What the script has put there.
    auto next = pool.objects.upper_bound(world.lastMapInstance);
    n = a.count(std::distance(next, pool.objects.end()));
    while (n-- > 0 && a.isGood()) {
        GameObjectID id = 0;
        ModelID model = 0;
        glm::vec3 position{};
        glm::quat rotation{1.f, 0.f, 0.f, 0.f};
        bool isVisible = false, isStatic = false;
        if (a.isWriting) {
            const auto& object = static_cast<InstanceObject&>(*next->second);
            id = next++->first;
            model = modelOf(object);
            position = object.getPosition();
            rotation = object.getRotation();
            isVisible = object.isVisible();
            isStatic = object.isStatic();
        }
        a(id, model, position, rotation, isVisible, isStatic);
        if (a.isWriting || !a.isGood()) continue;
        auto object = world.createInstance(model, position, rotation, false, id);
        if (!object) {
            a.fail();
            return;
        }
        object->setStatic(isStatic);
        object->setVisible(isVisible);
    }
}

void SaveState::serializePickups(Archive& a, GameState& state) {
    auto& world = *state.world;
    auto n = a.count(world.pickupPool.objects.size());
    auto next = world.pickupPool.objects.begin();
    while (n-- > 0 && a.isGood()) {
        PickupObject* p = nullptr;
        GameObjectID id = 0;
        std::int32_t model = 0, type = 0;
        glm::vec3 position{};
        if (a.isWriting) {
            p = static_cast<PickupObject*>(next->second.get());
            id = next++->first;
            model = p->getModelInfo<BaseModelInfo>()->id();
            type = p->getPickupType();
            position = p->getPosition();
        }
        a(id, model, type, position);
        if (!a.isWriting) {
            if (a.isGood() && world.data->modelinfo.count(model) > 0) {
                p = world.createPickup(position, model, type, id);
            }
            if (!p) {
                a.fail();
                return;
            }
        }
        const auto isEnabled = a.value(p->isEnabled());
        if (!a.isWriting) p->setEnabled(isEnabled);
        a(p->m_enableTimer, p->m_collected, p->respawn, p->respawnTime,
          p->behaviourFlags);
        std::uint32_t money = 0;
        const auto cash = dynamic_cast<MoneyPickup*>(p);
        if (cash) money = cash->getMoney();
        a(money);
        if (cash) cash->setMoney(money);
    }
}

void SaveState::serializeVehicles(Archive& a, GameState& state) {
    auto& world = *state.world;
    std::vector<VehicleObject*> vehicles;
    if (a.isWriting) {
        for (const auto& [id, object] : world.vehiclePool.objects) {
            auto vehicle = static_cast<VehicleObject*>(object.get());
            if (!vehicle->isWrecked() &&
                (vehicle->getLifetime() == GameObject::MissionLifetime ||
                 isInHideout(world, vehicle))) {
                vehicles.push_back(vehicle);
            }
        }
    }
    auto n = a.count(vehicles.size());
    for (std::uint32_t i = 0; i < n && a.isGood(); ++i) {
        VehicleObject* v = a.isWriting ? vehicles[i] : nullptr;
        const auto id = a.value(v ? v->getGameObjectID() : GameObjectID(0));
        const auto model =
            a.value(v ? v->getModelInfo<BaseModelInfo>()->id() : ModelID(0));
        const auto position = a.value(v ? v->getPosition() : glm::vec3());
        const auto rotation =
            a.value(v ? v->getRotation() : glm::quat{1.f, 0.f, 0.f, 0.f});
        const auto lifetime =
            a.value(v ? v->getLifetime() : GameObject::UnknownLifetime);
        if (!v && a.isGood()) {
            v = world.createVehicle(model, position, rotation, id);
        }
        if (!v) {
            a.fail();
            return;
        }
        a(v->colourPrimary, v->colourSecondary, v->health, v->mHasSpecial);
        v->setLifetime(lifetime);
    }
}

void SaveState::serializeCharacters(Archive& a, GameState& state) {
    auto& world = *state.world;
    std::vector<CharacterObject*> characters;
    if (a.isWriting) {
        for (const auto& [id, object] : world.pedestrianPool.objects) {
            auto character = static_cast<CharacterObject*>(object.get());
            if (character->isPlayer() ||
                (character->isAlive() &&
                 character->getLifetime() == GameObject::MissionLifetime)) {
                characters.push_back(character);
            }
        }
    }
    a(state.playerObject);
    auto n = a.count(characters.size());
    for (std::uint32_t i = 0; i < n && a.isGood(); ++i) {
        CharacterObject* c = a.isWriting ? characters[i] : nullptr;
        const auto isPlayer = a.value(c && c->isPlayer());
        const auto id = a.value(c ? c->getGameObjectID() : GameObjectID(0));
        const auto model =
            a.value(c ? c->getModelInfo<BaseModelInfo>()->id() : ModelID(0));
        const auto position = a.value(c ? c->getPosition() : glm::vec3());
        const auto rotation =
            a.value(c ? c->getRotation() : glm::quat{1.f, 0.f, 0.f, 0.f});
        const auto lifetime =
            a.value(c ? c->getLifetime() : GameObject::UnknownLifetime);
        if (!c && a.isGood()) {
            if (isPlayer && world.streamer) {
                // The ground first, so that nobody falls.
                world.streamer->update(position, true);
            }
            c = isPlayer ? world.createPlayer(position, rotation, id)
                         : world.createPedestrian(model, position, rotation, id);
        }
        if (!c) {
            a.fail();
            return;
        }
        c->setLifetime(lifetime);
        auto skin = c->getSkin();
        a(skin);
        if (!a.isWriting && !skin.empty()) c->changeCharacterModel(skin);

        auto& s = c->getCurrentState();
        a(s.health, s.armour, s.weapons, s.currentWeapon, s.lastFireTimeMS);
        auto look = c->getLook();
        a(look);
        c->setLook(look);
        if (isPlayer) {
            auto player = static_cast<ai::PlayerController*>(c->controller);
            player->setInputEnabled(a.value(player->isInputEnabled()));
        }
    }
}

void SaveState::serialize(Archive& a, GameState& state) {
    // The order matters: garages before the script's objects (their doors),
    // the player before the cars (the ground below them).
    constexpr void (*kParts[])(Archive&, GameState&) = {
        serializeScript,  serializeState,      serializeZones,
        serializePlaces,  serializeInstances,  serializePickups,
        serializeCharacters, serializeVehicles};
    std::uint32_t mark = 0;
    for (auto part : kParts) {
        if (!a.isGood()) return;
        part(a, state);
        // A part that reads more or less than was written shows here.
        a.same(0x50415254 + mark++);
    }
}

std::vector<std::uint8_t> SaveState::write(GameState& state) {
    std::vector<std::uint8_t> file;
    file.reserve(96 * 1024);
    Archive a(file);
    a.value(std::uint32_t(sizeof(BasicState)));
    a(state.basic);
    a.value(kMagic);
    a.value(kVersion);
    serialize(a, state);
    if (!a.isGood()) return {};
    a.value(crc32(file.data(), file.size()));
    return file;
}

bool SaveState::isValid(const std::vector<std::uint8_t>& file) {
    if (file.size() < kHeader + 4) return false;
    Archive a(file.data() + 4 + sizeof(BasicState), file.data() + file.size());
    if (a.value(0u) != kMagic || a.value(0u) != kVersion) return false;
    std::uint32_t crc;
    std::memcpy(&crc, file.data() + file.size() - 4, 4);
    return crc == crc32(file.data(), file.size() - 4);
}

bool SaveState::read(GameState& state, const std::vector<std::uint8_t>& file) {
    if (!isValid(file)) return false;
    std::memcpy(&state.basic, file.data() + 4, sizeof(BasicState));
    Archive a(file.data() + kHeader, file.data() + file.size() - 4);
    serialize(a, state);
    return a.isGood() && a.isAtEnd();
}
