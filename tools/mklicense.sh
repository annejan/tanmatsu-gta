#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Writes metadata/LICENSE, which goes into the app repository with the binary:
# the licence of the app, then the notice of each part that is linked in.
# Run it after a build (managed_components/): tools/mklicense.sh IDF_PATH
set -euo pipefail
cd "$(dirname "$0")/.."
idf=$1
mc=managed_components
part() {
    printf '\n\n==============================================================================\n%s\n==============================================================================\n\n' "$1"
}
{
    cat <<'T'
GTA III (OpenRW) for Tanmatsu

The app, with OpenRW and the port, is under the GNU General Public License,
version 3 or later: the first text below. Its source code is at
https://github.com/annejan/tanmatsu-gta

The app contains other software, under the licences after that text: Bullet,
SDL's headers, glm, minimp3, tanmatsu-port-kit, the badge support package and
its drivers, PAX graphics, ESP-IDF with FreeRTOS and FatFs, and the C and C++
libraries of the compiler.
T
    part "OpenRW and the port: GPL-3.0-or-later"
    cat engine/openrw/COPYING
    part "Bullet Physics: Zlib"
    cat engine/bullet3/LICENSE.txt
    part "SDL 2, the headers: Zlib"
    cat components/openrw/shim/SDL-LICENSE.txt
    part "OpenGL Mathematics (glm), used under the MIT License"
    sed -n '/^The MIT License/,$p' engine/glm/copying.txt
    part "minimp3: CC0-1.0"
    sed -n '4,8p' engine/openrw/external/minimp3/minimp3.h
    part "tanmatsu-port-kit, the display, audio, log and profiler parts: BSD-2-Clause (Copyright (c) 2026 Anne Jan Brouwer), GPL-3.0-or-later and MIT"
    cat port-kit/LICENSES/BSD-2-Clause.txt
    part "Badge support package, coprocessor and MIPI DSI parts: MIT"
    cat $mc/badgeteam__badge-bsp/LICENSE
    part "ES8156 driver: MIT"
    cat $mc/nicolaielectronics__es8156/LICENSE
    part "PAX graphics: MIT"
    cat $mc/robotman2412__pax-gfx/LICENSE
    part "BMI270 driver: BSD-3-Clause"
    cat $mc/nicolaielectronics__bmi270/LICENSE
    part "FreeRTOS: MIT"
    cat "$idf/components/freertos/FreeRTOS-Kernel/LICENSE.md"
    part "FatFs"
    sed -n '2,20p' "$idf/components/fatfs/src/ff.h"
    part "picolibc (BSD-3-Clause and similar) and GCC's libraries (GPL-3.0-or-later with the GCC Runtime Library Exception)"
    cat <<'T'
picolibc's notices: https://github.com/picolibc/picolibc/blob/main/COPYING.picolibc
GCC's exception:    https://www.gnu.org/licenses/gcc-exception-3.1.html
T
    part "ESP-IDF, Mbed TLS and the ST7701 driver: Apache-2.0"
    cat "$idf/LICENSE"
} > metadata/LICENSE
