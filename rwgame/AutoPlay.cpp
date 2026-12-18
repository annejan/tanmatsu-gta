#include "AutoPlay.hpp"

#include <cstdio>
#include <cstdlib>

#include <glm/geometric.hpp>

#include <ai/PlayerController.hpp>
#include <core/Logger.hpp>
#include <engine/GameState.hpp>
#include <engine/GameWorld.hpp>
#include <objects/CharacterObject.hpp>
#include <objects/VehicleObject.hpp>
#include <script/ScriptMachine.hpp>

const AutoPlay::Key AutoPlay::kRoute[] = {
    {3.f, SDLK_f, true},     // into the car
    {3.4f, SDLK_f, false},
    {10.f, SDLK_w, true},    // off the bridge
    {16.f, SDLK_a, true},
    {17.f, SDLK_a, false},
    {60.f, SDLK_a, true},
    {61.f, SDLK_a, false},
    {100.f, SDLK_d, true},
    {102.f, SDLK_d, false},
};
namespace {
constexpr unsigned kRouteKeys = 9;
/// The keys of the route before roam() takes over.
constexpr unsigned kStartKeys = 5;
}  // namespace

AutoPlay* AutoPlay::get() {
    static AutoPlay* instance = [] {
        const char* mode = std::getenv("RW_AUTOPLAY");
        auto play = mode ? new AutoPlay : nullptr;
        if (play) {
            play->isRoaming = mode[0] == '2' || mode[0] == '3';
            play->isSaving = mode[0] == '3';
            play->seed = unsigned(std::atoi(mode));
        }
        return play;
    }();
    return instance;
}

bool AutoPlay::poll(SDL_Event& event) {
    if (ready.empty()) {
        // Once a frame, also while the world stands still.
        if (framesToConfirm > 0 && --framesToConfirm == 0) {
            ready.push_back({0.f, SDLK_RETURN, true});
            ready.push_back({0.f, SDLK_RETURN, false});
        }
        return false;
    }
    const Key k = ready.front();
    ready.pop_front();
    event = {};
    event.type = k.down ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.keysym.sym = k.key;
    event.key.state = k.down ? SDL_PRESSED : SDL_RELEASED;
    return true;
}

float AutoPlay::random(float least, float most) {
    seed = seed * 1103515245u + 12345u;
    return least + (most - least) * float((seed >> 16) & 0x7fff) / 32767.f;
}

void AutoPlay::hold(SDL_Keycode key, float from, float to) {
    planned.push_back({from, key, true});
    planned.push_back({to, key, false});
}

void AutoPlay::roam(float t, const glm::vec3& position, bool isDriving) {
    if (glm::distance(position, lastPlace) > 3.f) {
        lastPlace = position;
        lastMove = t;
        timesStuck = 0;
    }
    if (planned.empty()) {
        const bool isLeft = random(0.f, 1.f) < 0.5f;
        const auto side = isLeft ? SDLK_a : SDLK_d;
        const auto other = isLeft ? SDLK_d : SDLK_a;
        if (t - lastMove > 3.f && isDriving && ++timesStuck > 2) {
            // Out of the car, and away from it.
            planned.push_back({t, SDLK_w, false});
            hold(SDLK_f, t + 0.1f, t + 0.4f);
            planned.push_back({t + 4.f, SDLK_w, true});
            hold(side, t + 4.f, t + 4.f + random(0.5f, 3.f));
            lastMove = t + 8.f;
            nextTurn = t + random(12.f, 25.f);
        } else if (t - lastMove > 3.f) {
            const float back = isDriving ? random(1.5f, 3.f) : random(2.f, 6.f);
            planned.push_back({t, SDLK_w, false});
            planned.push_back({t, SDLK_s, true});
            hold(side, t, t + back);
            planned.push_back({t + back, SDLK_s, false});
            planned.push_back({t + back, SDLK_w, true});
            hold(other, t + back, t + back + 1.f);
            lastMove = t + back + 1.f;
        } else if (t >= nextTurn && isDriving) {
            hold(side, t, t + random(0.2f, 1.f));
        } else if (t >= nextTurn) {
            // Into the nearest car. Walking on would call that off.
            planned.push_back({t, SDLK_w, false});
            hold(SDLK_f, t + 0.1f, t + 0.4f);
            planned.push_back({t + 6.f, SDLK_w, true});
            hold(side, t + 6.f, t + 6.f + random(0.5f, 3.f));
            lastMove = t + 9.f;
        }
        if (t >= nextTurn) {
            nextTurn = t + random(3.f, 9.f);
        }
    }
    while (!planned.empty() && t >= planned.front().time) {
        ready.push_back(planned.front());
        planned.pop_front();
    }
}

void AutoPlay::skipIntro() {
    cutsceneSeen = true;
    isSaving = false;
    due = kStartKeys;  // the car of the route is not there
    nextTurn = 22.f;
}

void AutoPlay::walkToSave(float t, GameWorld& world) {
    auto& state = *world.state;
    auto character = world.getPlayer()->getCharacter();
    // This variable of main.scm says that the first mission was passed.
    // Without it, it starts again at once, and there is no saving during one.
    constexpr std::size_t kIsFirstMissionDone = 984;
    auto& globals = state.script->getGlobalData();
    if (globals.size() <= kIsFirstMissionDone) return;
    if (hasDied) {
        *reinterpret_cast<ScriptInt*>(&globals[kIsFirstMissionDone]) = 1;
    }
    if (!hasDied) {
        if (t > 3.f) {
            world.logger->info("AutoPlay", "ending the mission");
            character->Die();
            hasDied = true;
        }
    } else if (character->isAlive() && state.scriptOnMissionFlag &&
               *state.scriptOnMissionFlag == 0 && t > 20.f) {
        world.logger->info("AutoPlay", "to the first hideout");
        character->setPosition({895.2f, -306.5f, 9.f});
        // A car in its garage, to see that it is there after the save.
        for (const auto& garage : world.garages) {
            if (garage->type != GarageType::Hideout1) continue;
            const auto middle = (garage->min + garage->max) * 0.5f;
            world.createVehicle(90, {middle.x, middle.y, garage->min.z + 1.5f});
        }
        isSaving = false;
        due = kStartKeys;  // the car of the route is far away
        start = world.getGameTime();
        nextTurn = 30.f;
    }
}

void AutoPlay::tick(GameWorld& world) {
    auto& state = *world.state;
    const float now = world.getGameTime();
    if (state.currentCutscene) {
        if (due == 0) start = -1.f;  // the intro goes on
        if (!inCutscene && state.cutsceneStartTime >= 0.f &&
            now - state.cutsceneStartTime > 2.f) {
            inCutscene = true;
            cutsceneSeen = true;
            state.skipCutscene = true;
        }
        return;
    }
    inCutscene = false;
    auto player = world.getPlayer();
    if (isSaving && hasDied && player) {
        walkToSave(now - start, world);
        return;
    }
    if (!cutsceneSeen || !player || !player->getCharacter() ||
        !player->isInputEnabled()) {
        if (due == 0) start = -1.f;
        return;
    }
    if (start < 0.f) start = now;
    const float t = now - start;
    if (isSaving) {
        walkToSave(t, world);
        return;
    }
    const unsigned keys = isRoaming ? kStartKeys : kRouteKeys;
    while (due < keys && t >= kRoute[due].time) {
        ready.push_back(kRoute[due++]);
    }
    if (isRoaming && t > 20.f) {
        auto character = player->getCharacter();
        roam(t, character->getPosition(),
             character->getCurrentVehicle() != nullptr);
    }
    if (now >= nextLog) {
        nextLog = now + 5.f;
        auto character = player->getCharacter();
        const auto p = character->getPosition();
        const auto vehicle = character->getCurrentVehicle();
        char line[160];
        int n = std::snprintf(line, sizeof(line), "%.0f s: at %.0f %.0f %.0f, %s %.1f m/s",
                              double(t), double(p.x), double(p.y), double(p.z),
                              vehicle ? "driving" : "on foot",
                              vehicle ? double(vehicle->getVelocity()) : 0.0);
        if (isRoaming && vehicle) {
            std::snprintf(line + n, sizeof(line) - n, ", throttle %.1f, health %.0f%s",
                          double(vehicle->getThrottle()), double(vehicle->getHealth()),
                          vehicle->isFlipped() ? ", on its roof"
                          : vehicle->isUpright() ? "" : ", on its side");
        }
        world.logger->info("AutoPlay", line);
    }
}
