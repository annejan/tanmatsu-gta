#!/bin/sh
# Build OpenRW for the host (Linux), with Bullet and glm from source.
# Usage: host/build.sh            (configure if needed, then build)
#        host/build.sh nogl       (build/host-nogl: RW_NO_GL, RW_SOFT_AUDIO, RW_NO_BOOST: no OpenGL, OpenAL, FFmpeg or Boost)
#        host/build.sh asan       (build/host-asan: nogl with AddressSanitizer and UBSan; run with ASAN_OPTIONS=detect_leaks=0)
#        host/build.sh tsan       (build/host-tsan: nogl with ThreadSanitizer)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEPS="$ROOT/build/host-deps"
SRC="$DEPS/src"
mkdir -p "$SRC"

if [ ! -f "$DEPS/lib/libBulletDynamics.a" ]; then
    [ -d "$SRC/bullet3" ] || git clone -q --depth 1 --branch 3.25 https://github.com/bulletphysics/bullet3 "$SRC/bullet3"
    cmake -S "$SRC/bullet3" -B "$SRC/bullet-build" -G Ninja -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$DEPS" -DBUILD_SHARED_LIBS=OFF \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_BULLET2_DEMOS=OFF -DBUILD_CPU_DEMOS=OFF \
        -DBUILD_OPENGL3_DEMOS=OFF -DBUILD_EXTRAS=OFF -DBUILD_UNIT_TESTS=OFF -DBUILD_PYBULLET=OFF \
        -DINSTALL_LIBS=ON >/dev/null
    ninja -C "$SRC/bullet-build" install >/dev/null
fi
if [ ! -d "$DEPS/include/glm" ]; then
    [ -d "$SRC/glm" ] || git clone -q --depth 1 --branch 1.0.1 https://github.com/g-truc/glm "$SRC/glm"
    cmake -S "$SRC/glm" -B "$SRC/glm-build" -G Ninja -DCMAKE_INSTALL_PREFIX="$DEPS" -DGLM_BUILD_TESTS=OFF >/dev/null
    ninja -C "$SRC/glm-build" install >/dev/null
fi

B="$ROOT/build/host"
EXTRA=""
FLAGS=""
case "${1:-}" in
nogl|asan|tsan)
    B="$ROOT/build/host-$1"
    EXTRA="-DRW_NO_GL=ON -DRW_SOFT_AUDIO=ON -DRW_NO_BOOST=ON"
    ;;
esac
case "${1:-}" in
asan) FLAGS="-fsanitize=address,undefined -fno-sanitize=vptr,alignment -fno-omit-frame-pointer -g1" ;;
tsan) FLAGS="-fsanitize=thread -fno-omit-frame-pointer -g1" ;;
esac
# Configure every time, so a new option in EXTRA reaches an old build folder.
if true; then
    cmake -S "$ROOT/engine/openrw" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_PREFIX_PATH="$DEPS" -DBULLET_ROOT="$DEPS" -DBUILD_VIEWER=OFF -DBUILD_TESTS=OFF $EXTRA \
        -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" -DCMAKE_EXE_LINKER_FLAGS="$FLAGS" >/dev/null
fi
ninja -C "$B"
