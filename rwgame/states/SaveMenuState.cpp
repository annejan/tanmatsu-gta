#include "SaveMenuState.hpp"

#include "AutoPlay.hpp"
#include "RWGame.hpp"

#include <engine/SaveGame.hpp>

SaveMenuState::SaveMenuState(RWGame* game)
    : State(game), camera(game->getCamera()) {
    auto& t = game->getGameData().texts;
    title = t.text("FES_SCG");

    Menu menu{{{t.text("FEDS_TB"), [=] { done(); }}}, glm::vec2(60.f, 110.f)};
    for (int slot = 1; slot <= SaveGame::kSlots; ++slot) {
        menu.lambda(SaveGame::getSlotName(slot, t), [=] { save(slot); });
    }
    menu.activeEntry = 1;
    setNextMenu(std::move(menu));
}

void SaveMenuState::save(int slot) {
    if (game->saveGame(SaveGame::getSlotPath(slot))) {
        done();
    } else {
        title = game->getGameData().texts.text("FEC_SVU");
    }
}

void SaveMenuState::enter() {
    getWorld()->setPaused(true);
    getWindow().showCursor();
    if (auto play = AutoPlay::get()) {
        play->confirmMenu();
    }
}

void SaveMenuState::exit() {
    getWorld()->setPaused(false);
    // The script goes on, saved or not.
    getWorld()->state->isSaveRequested = false;
}

void SaveMenuState::tick(float dt) {
    RW_UNUSED(dt);
}

void SaveMenuState::draw(GameRenderer& r) {
    TextRenderer::TextInfo ti;
    ti.font = FONT_PRICEDOWN;
    ti.screenPosition = glm::vec2(60.f, 50.f);
    ti.text = title;
    ti.size = 30.f;
    ti.baseColour = glm::u8vec3(255);
    r.text.renderText(ti);
    State::draw(r);
}

void SaveMenuState::handleEvent(const SDL_Event& e) {
    if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) {
        done();
    }
    State::handleEvent(e);
}
