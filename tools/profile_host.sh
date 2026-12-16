#!/bin/sh
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Callgrind of the host build (host/build.sh nogl) with the badge's cache
# sizes: instructions and misses of a world tick and of a frame, then the
# functions that cost most.
# Usage: tools/profile_host.sh OUTFILE SECONDS [rwgame arguments, e.g. -t]
# GTA3_DATA: the game folder (default: the Steam install).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DATA=${GTA3_DATA:-$HOME/.local/share/Steam/steamapps/common/Grand Theft Auto 3}
out=$1; seconds=$2; shift 2
rm -f "$out"
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
export RW_DRAWSCALE=${RW_DRAWSCALE:-0.4} RW_TEXHALF=${RW_TEXHALF:-1} RW_SOFT=1
export XDG_CONFIG_HOME=${XDG_CONFIG_HOME:-$ROOT/build/xdg}
cd "$ROOT/engine/openrw"
timeout -s INT "$seconds" nice valgrind --tool=callgrind \
    --callgrind-out-file="$out" --cache-sim=yes \
    --I1=32768,4,64 --D1=65536,2,64 --LL=262144,8,64 \
    --toggle-collect='RWGame::tickWorld*' \
    --toggle-collect='RWGame::render(float, float)' \
    "$ROOT/build/host-nogl/rwgame/rwgame" --noconfig --gamedata "$DATA" \
    -w 800 -h 480 "$@" > "$out.log" 2>&1 || true
python3 -I - "$out" <<'P'
import re, sys
names = {}; cur = fn = None
def name(line, key):
    m = re.match(key + r'=\((\d+)\)(?: (.*))?', line)
    if m.group(2): names[m.group(1)] = m.group(2).strip()
    return names.get(m.group(1), '')
FRAME, TICK, WORLD = ('RWGame::render(float, float)', 'RWGame::tick(float)',
                      'RWGame::tickWorld(float, float)')
inclusive = {}; calls = {}; own = {}; call_cost = False
for l in open(sys.argv[1], errors='replace'):
    if l.startswith('cfn='): cur = name(l, 'cfn')
    elif l.startswith('fn='): fn = name(l, 'fn')
    elif l.startswith('calls='):
        call_cost = True
        calls[cur] = calls.get(cur, 0) + int(l.split()[0][6:])
    elif l[:1] in '0123456789+-*' and l.strip():
        v = [int(x) for x in l.split()[1:]]; v += [0] * (9 - len(v))
        if call_cost:
            a = inclusive.setdefault(cur, [0] * 9); call_cost = False
        else:
            a = own.setdefault(fn, [0] * 9)
        for i in range(9): a[i] += v[i]
frames = calls[FRAME]; ticks = calls.get(TICK, 1)
def show(what, v, n):
    print(f"{what}: {v[0]/n/1e6:.2f}M instructions, {(v[7]+v[8])/n:.0f} LL data misses")
print(f"{frames} frames, {ticks} ticks")
show("a frame", inclusive[FRAME], frames)
if WORLD in inclusive: show("a tick", inclusive[WORLD], ticks)
print("own cost per frame (ticks included):")
for f, v in sorted(own.items(), key=lambda kv: -kv[1][0] - 60 * (kv[1][7] + kv[1][8]))[:30]:
    print(f"  {v[0]/frames/1e6:7.2f}M {(v[7]+v[8])/frames:8.0f}  {f[:110]}")
P
