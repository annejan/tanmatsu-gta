#!/bin/sh
# Run the host build against the Steam data. Extra arguments go to rwgame.
# GTA3_DATA overrides the data folder.
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DATA=${GTA3_DATA:-$HOME/.local/share/Steam/steamapps/common/Grand Theft Auto 3}
mkdir -p "$ROOT/build/xdg"
XDG_CONFIG_HOME="$ROOT/build/xdg" exec "$ROOT/build/host/rwgame/rwgame" --noconfig \
    --gamedata "$DATA" -w 800 -h 480 "$@"
