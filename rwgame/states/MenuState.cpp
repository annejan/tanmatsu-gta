#include "MenuState.hpp"

#include "AutoPlay.hpp"
#include "IngameState.hpp"
#include "RWGame.hpp"
#include "StateManager.hpp"
#include "MenuSystem.hpp"
#include "game.hpp"

#include <engine/SaveGame.hpp>
#include <rw/debug.hpp>

#include <cstdio>
#include <filesystem>

MenuState::MenuState(RWGame* game) : State(game) {
    enterMainMenu();
}

void MenuState::enterMainMenu() {
    auto& t = game->getGameData().texts;

    Menu menu{
        {{t.text(MenuDefaults::kStartGameId),
          [=] { game->getStateManager().enter<IngameState>(game); }},
         {t.text(MenuDefaults::kLoadGameId), [=] { enterLoadMenu(); }},
#ifndef RW_TANMATSU
         {t.text(MenuDefaults::kDebugId),
          [=] { game->getStateManager().enter<IngameState>(game, true, "test"); }},
         {t.text(MenuDefaults::kOptionsId),
          [] { RW_UNIMPLEMENTED("Options Menu"); }},
#endif
         {t.text(MenuDefaults::kQuitGameId),
          [=] { game->getStateManager().clear(); }}},
        glm::vec2(200.f, 200.f)};

    // With a save there, the player most likely wants to go on.
    menu.activeEntry = SaveGame::getAllSaveGameInfo().empty() ? 0 : 1;
    setNextMenu(std::move(menu));
}

void MenuState::enterLoadMenu() {
    auto& t = game->getGameData().texts;
    Menu menu{{{t.text("FEDS_TB"), [=] { enterMainMenu(); }}},
              glm::vec2(60.f, 110.f)};

    auto saves = SaveGame::getAllSaveGameInfo();
    for (SaveGameInfo& save : saves) {
        if (save.valid) {
            // The number in the name of the file: the slot.
            const auto stem = std::filesystem::path(save.savePath).stem().string();
            auto name = GameStringUtil::fromString(
                stem.substr(stem.find_last_not_of("0123456789") + 1) + "  ",
                FONT_PRICEDOWN);
            save.basicState.saveName[std::size(save.basicState.saveName) - 1] = 0;
            name += save.basicState.saveName;
            const auto& time = save.basicState.saveTime;
            char date[32];
            std::snprintf(date, sizeof(date), "  %u-%02u-%02u %02u:%02u",
                          time.year, time.month, time.day, time.hour, time.minute);
            name += GameStringUtil::fromString(date, FONT_PRICEDOWN);
            auto loadsave = [=] {
                game->getStateManager().enter<IngameState>(game, false);
                game->loadGame(save.savePath);
            };
            menu.lambda(name, loadsave);
        } else {
            menu.lambda(t.text("FEC_SLC"), [=] {});
        }
    }
    menu.activeEntry = saves.empty() ? 0 : 1;

    setNextMenu(std::move(menu));
    if (auto play = AutoPlay::get()) {
        play->confirmMenu();
    }
}

void MenuState::enter() {
    getWindow().showCursor();
    if (auto play = AutoPlay::get()) {
        play->confirmMenu();
    }
}

void MenuState::exit() {
}

void MenuState::tick(float dt) {
    RW_UNUSED(dt);
}

void MenuState::handleEvent(const SDL_Event& e) {
    switch (e.type) {
        case SDL_KEYUP:
            switch (e.key.keysym.sym) {
                case SDLK_ESCAPE:
                    done();
                default:
                    break;
            }
            break;
        default:
            break;
    }
    State::handleEvent(e);
}
