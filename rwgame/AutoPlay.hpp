#ifndef RWGAME_AUTOPLAY_HPP
#define RWGAME_AUTOPLAY_HPP

#include <SDL_events.h>

class GameWorld;

/**
 * Plays the start of a new game without a person, to measure and compare
 * builds (RW_AUTOPLAY=1): skips the cutscenes, gets into the car of the
 * first mission and drives off, always with the same keys at the same time.
 * Logs the player's position every five seconds.
 */
class AutoPlay {
public:
    /// The world's AutoPlay when RW_AUTOPLAY is set, else null.
    static AutoPlay* get();

    /// After each step of the game's logic.
    void tick(GameWorld& world);

    /// The next key that it presses or releases; false when there is none.
    bool poll(SDL_Event& event);

private:
    bool cutsceneSeen = false;
    bool inCutscene = false;
    float start = -1.f;
    float nextLog = 0.f;
    unsigned due = 0;   ///< keys whose time has come
    unsigned sent = 0;  ///< keys that poll() gave
};

#endif
