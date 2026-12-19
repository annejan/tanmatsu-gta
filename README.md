# GTA III for Tanmatsu

Grand Theft Auto III on the Tanmatsu badge (ESP32-P4) from Nicolai
Electronics and Badge.Team. The game runs on
[OpenRW](https://github.com/rwengine/openrw), an open engine for GTA III,
with a software renderer written for this port: the badge has no GPU.

> **Status: work in progress.** The start of the game plays on the Tanmatsu,
> with sound: the first cutscenes at about 10 to 20 frames per second, and
> walking and driving at about 12 to 15. Expect pauses when a new game starts,
> things that appear late, and the missing features of OpenRW itself. Later
> missions are not tested.

The app is on the [releases page](https://github.com/annejan/tanmatsu-gta/releases).

## Game data

This repository and the app do not include game data. You need your own copy
of GTA III for the PC. Copy the contents of its folder (Steam:
`steamapps/common/Grand Theft Auto 3`) to `/gta3` on the SD card, so that
`/gta3/data/gta3.dat` and `/gta3/models/gta3.img` exist. The `.exe` and `.dll`
files are not needed.

## Controls

| Key | On foot | In a car |
|---|---|---|
| Arrow keys, or W A S D | Walk | Steer, accelerate, brake |
| F or Enter | Get in | Get out |
| Space bar | Jump | Handbrake |
| Left Shift | Run | Horn |
| Left Ctrl | Fire | Fire |
| C | Change the camera | Change the camera |
| R | | Change the radio station |
| Esc | Menu | Menu |

## Saving

Walk through the door of your hideout, as in the original game. It opens once
the first mission is done, and not during a mission. Choose one of eight slots
with the arrow keys and Enter; Esc leaves without saving. With a saved game on
the card, the app starts with a menu to load it.

The saves are in `/openrw/saves` on the SD card. They have a format of their
own: the PC game cannot read them, nor the other way round.

## Build

You need ESP-IDF 6. Clone with submodules:

```
git clone --recursive https://github.com/annejan/tanmatsu-gta
cd tanmatsu-gta
make build DEVICE=tanmatsu
```

`make badgelink` fetches the tool that puts the app on the badge, and
`make install DEVICE=tanmatsu` installs it. The app needs about
2.3 MB of AppFS.

`host/build.sh nogl` builds the same game for Linux, with the same software
renderer, and `host/run.sh` starts it.

## What is where

- `engine/openrw`: OpenRW with the changes for this port, on the branch
  `openrw` of this repository. `patches/` holds the same changes one by one.
- `components/openrw/port`: the badge's side: display, sound, input, second
  core.
- `tools/rvsim`: counts the instructions of the rasteriser, built with the
  badge's compiler, on a PC.
- `NOTES.md`: the log of every build, with measurements, and the lessons.

## Licence

The port and OpenRW are under the GNU General Public License, version 3 or
later. Bullet, glm, SDL's headers and minimp3 have their own licences; see
their folders.

This is a fan project. It has no connection with Rockstar Games or Take-Two
Interactive. Grand Theft Auto is their trademark.
