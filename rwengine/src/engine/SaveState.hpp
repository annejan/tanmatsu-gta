#ifndef _RWENGINE_SAVESTATE_HPP_
#define _RWENGINE_SAVESTATE_HPP_

#include <cstdint>
#include <string>
#include <vector>

class GameState;

/**
 * Our own save file.
 *
 * It begins as a save of GTA III does (a block size and the BasicState), so
 * the menu can list both kinds. After that it holds what the game's script
 * has made of the world, with the handles that the script keeps to it: a
 * script goes on at the instruction after the one that asked for the save.
 *
 * One function, serialize(), both writes and reads each part, so the two
 * cannot grow apart.
 */
class SaveState {
public:
    /// The whole file, made in memory. Not during a mission: what belongs to
    /// a mission is not in it. Empty if it could not be made.
    static std::vector<std::uint8_t> write(GameState& state);

    /// True if the bytes are a save of this kind, of this version, whole.
    static bool isValid(const std::vector<std::uint8_t>& file);

    /// The state must have a new world and a script without threads.
    static bool read(GameState& state, const std::vector<std::uint8_t>& file);

private:
    class Archive;

    static void serialize(Archive& a, GameState& state);
    static void serializeScript(Archive& a, GameState& state);
    static void serializeState(Archive& a, GameState& state);
    static void serializeZones(Archive& a, GameState& state);
    static void serializePlaces(Archive& a, GameState& state);
    static void serializeInstances(Archive& a, GameState& state);
    static void serializePickups(Archive& a, GameState& state);
    static void serializeVehicles(Archive& a, GameState& state);
    static void serializeCharacters(Archive& a, GameState& state);
};

#endif
