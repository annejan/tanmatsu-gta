# Tanmatsu GTA: notes

## Human's answers

- 2026-12-14: Start with GTA 3 on OpenRW (https://github.com/rwengine/openrw). GTA 1 and 2 come later.
- GTA 3 data: the user's own Steam install, `~/.local/share/Steam/steamapps/common/Grand Theft Auto 3`.
- GTA 1, London 1969, London 1961 and GTA 2: later, with data that the user supplies.
- Never commit game data.

## Decisions

- Engine for GTA 3: OpenRW, commit 5c5f266b (2025-06-18).
- Host builds go in the scratchpad: Bullet 3.25 and glm 1.0.1 are built from source into a local prefix, because the system has no `libbullet-devel` or `glm-devel`.

## Host baseline (2026-12-14, OpenRW 5c5f266b, Steam data)

- Build: Bullet and glm from source, then `cmake -DBUILD_VIEWER=OFF -DBUILD_TESTS=OFF`. It compiled with no errors on GCC 16.2.1.
- `rwgame -n` (new game): data loaded in 990 ms, the mission script runs and spawns cars, and there was no crash in 45 s. Two errors: `Failed to load cutscene anim: cat` and `col1`.
- The human played the heaptrack run: walked around a bit, then quit from the game. It is playable on the host.
- `rwgame -t` (test location), heaptrack, 59 s: the heap peak is 138.5 MB. The GL driver accounts for only 2.7 MB; the engine itself uses 135.8 MB:

  | MB | Where |
  |---|---|
  | 44.5 | Bullet (`btAlignedAllocDefault`): collision for the whole map |
  | 29.8 | `GameData::loadModel` |
  | 27.2 | `GameData::loadTextureArchive` |
  | 17.7 | unattributed |
  | 6.2 | `GameWorld::placeItems` |
  | 4.3 | animation tables |
  | 3.4 | OpenAL |

- Cause: `RWGame::newGame` calls `GameWorld::placeItems`, which calls `createInstance` and then `loadModel` for every IPL instance. OpenRW loads the whole city up front and does not stream it. The PS2 game streamed by sector in 32 MB.

## Badge protocol

(not yet: no badge work so far)

## Builds

(none for the badge yet)

## Lessons for the skill

- OpenRW loads every map instance, model, texture and Bullet collision mesh at new game: 136 MB of engine heap. Getting under 32 MB of PSRAM needs a streamer, which is an engine change, not platform glue. Source: rwengine/GameWorld.cpp `placeItems`, heaptrack 2026-12-14. Badge: no. Belongs: choosing.md.
- Mesa's own heap is only about 3 MB of a GL game's peak. RSS (250 MB here) overstates the engine; use heaptrack's peak with the driver frames filtered out. Badge: no. Belongs: storage-memory.md.
