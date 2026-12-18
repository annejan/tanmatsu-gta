#ifndef _RWENGINE_SAVEGAME_HPP_
#define _RWENGINE_SAVEGAME_HPP_

#include <string>
#include <vector>

#include <engine/GameState.hpp>

struct SaveGameInfo {
    std::string savePath;
    bool valid;
    BasicState basicState;
};

/**
 * Reads and Writes GameStates to disk, restoring the required state information
 */
class SaveGame {
public:
    static constexpr int kSlots = 8;

    /**
     * Writes the game state (see SaveState), under the name of the last
     * mission and the time of now.
     * @return false if it was not written; an older file is still there then.
     */
    static bool writeGame(GameState& state, const std::string& file);

    /**
     * Loads an entire Game State from a file that writeGame() made, or from
     * one of GTA III. From the latter not all is restored yet.
     *
     * It assumes that the state already has a world and script that have been
     * initalized to the same state as the game being loaded.
     * @return status, false if failure occured.
     */
    static bool loadGame(GameState& state, const std::string& file);

    /**
     * The folder of the saves: RW_SAVEDIR, or that of GTA III in the home
     * folder. Empty if there is none.
     */
    static std::string getSaveDirectory();

    static std::string getSlotPath(int slot);

    /**
     * What a menu shows for a slot: the name of the save or that it is free
     */
    static GameString getSlotName(int slot, const GameTexts& texts);

    static bool getSaveInfo(const std::string& file, BasicState* outState);

    /**
     * Returns save game information for all found saves
     */
    static std::vector<SaveGameInfo> getAllSaveGameInfo();
};

#endif
