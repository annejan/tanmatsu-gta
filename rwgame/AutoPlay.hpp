#ifndef RWGAME_AUTOPLAY_HPP
#define RWGAME_AUTOPLAY_HPP

#include <deque>

#include <SDL_events.h>
#include <glm/vec3.hpp>

class GameWorld;

/**
 * Plays the start of a new game without a person, to measure and compare
 * builds (RW_AUTOPLAY=1): skips the cutscenes, gets into the car of the
 * first mission and drives off, always with the same keys at the same time.
 * Logs the player's position every five seconds.
 *
 * RW_AUTOPLAY=2 roams instead after the first street, to test a build for as
 * long as it runs: it turns now and then, backs out when it is stuck and
 * looks for another car when it is on foot. Any number that begins with 2 is
 * another way through the city.
 *
 * RW_AUTOPLAY=3 first saves the game at the first hideout (slot 1), then it
 * roams. The same with -l and that save begins where it left off.
 */
class AutoPlay {
public:
    /// The world's AutoPlay when RW_AUTOPLAY is set, else null.
    static AutoPlay* get();

    /// After each step of the game's logic.
    void tick(GameWorld& world);

    /// The next key that it presses or releases; false when there is none.
    bool poll(SDL_Event& event);

    /// A menu is open: takes the entry that it begins with, after 40 frames.
    void confirmMenu() {
        framesToConfirm = 40;
    }

    /// The game starts from a save.
    void skipIntro();

private:
    void walkToSave(float t, GameWorld& world);
    /// Seconds after the player got control.
    struct Key {
        float time;
        SDL_Keycode key;
        bool down;
    };
    static const Key kRoute[];

    void roam(float t, const glm::vec3& position, bool isDriving);
    /// Holds a key from `from` to `to`, later than all planned before it.
    void hold(SDL_Keycode key, float from, float to);
    float random(float least, float most);

    bool isRoaming = false;
    bool isSaving = false;  ///< on the way to the first save point
    bool hasDied = false;
    int framesToConfirm = 0;
    std::deque<Key> planned;  ///< keys of roam(), in order of time
    glm::vec3 lastPlace{};
    float lastMove = 0.f;
    float nextTurn = 0.f;
    int timesStuck = 0;
    unsigned seed = 1;

    bool cutsceneSeen = false;
    bool inCutscene = false;
    float start = -1.f;
    float nextLog = 0.f;
    unsigned due = 0;   ///< keys of the route whose time has come
    std::deque<Key> ready;  ///< for poll()
};

#endif
