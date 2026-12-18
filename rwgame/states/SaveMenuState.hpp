#ifndef SAVEMENUSTATE_HPP
#define SAVEMENUSTATE_HPP

#include "State.hpp"

#include <render/ViewCamera.hpp>

/**
 * The player chooses a slot at a save point. The world and the script wait.
 */
class SaveMenuState final : public State {
public:
    SaveMenuState(RWGame* game);

    void enter() override;

    void exit() override;

    void tick(float dt) override;

    void draw(GameRenderer& r) override;

    void handleEvent(const SDL_Event& event) override;

    const ViewCamera& getCamera(float) override {
        return camera;
    }

private:
    void save(int slot);

    ViewCamera camera;  ///< where the script has put it
    GameString title;
};

#endif  // SAVEMENUSTATE_HPP
