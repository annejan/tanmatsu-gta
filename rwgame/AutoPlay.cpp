#include "AutoPlay.hpp"

#include <cstdio>
#include <cstdlib>

#include <ai/PlayerController.hpp>
#include <core/Logger.hpp>
#include <engine/GameState.hpp>
#include <engine/GameWorld.hpp>
#include <objects/CharacterObject.hpp>
#include <objects/VehicleObject.hpp>

namespace {
/// Seconds after the player got control.
struct Key {
    float time;
    SDL_Keycode key;
    bool down;
};
constexpr Key kKeys[] = {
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
constexpr unsigned kKeyCount = sizeof(kKeys) / sizeof(kKeys[0]);
}  // namespace

AutoPlay* AutoPlay::get() {
    static AutoPlay* instance =
        std::getenv("RW_AUTOPLAY") ? new AutoPlay : nullptr;
    return instance;
}

bool AutoPlay::poll(SDL_Event& event) {
    if (sent == due) return false;
    const Key& k = kKeys[sent++];
    event = {};
    event.type = k.down ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.keysym.sym = k.key;
    event.key.state = k.down ? SDL_PRESSED : SDL_RELEASED;
    return true;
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
    if (!cutsceneSeen || !player || !player->getCharacter() ||
        !player->isInputEnabled()) {
        if (due == 0) start = -1.f;
        return;
    }
    if (start < 0.f) start = now;
    const float t = now - start;
    while (due < kKeyCount && t >= kKeys[due].time) {
        ++due;
    }
    if (now >= nextLog) {
        nextLog = now + 5.f;
        auto character = player->getCharacter();
        const auto p = character->getPosition();
        const auto vehicle = character->getCurrentVehicle();
        char line[96];
        std::snprintf(line, sizeof(line), "%.0f s: at %.0f %.0f %.0f, %s %.1f m/s",
                      double(t), double(p.x), double(p.y), double(p.z),
                      vehicle ? "driving" : "on foot",
                      vehicle ? double(vehicle->getVelocity()) : 0.0);
        world.logger->info("AutoPlay", line);
    }
}
