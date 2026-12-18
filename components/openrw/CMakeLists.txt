# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
#
# OpenRW (engine/openrw, branch tanmatsu) as an ESP-IDF component: rwcore,
# rwengine and rwgame, built as on the host with RW_NO_GL, RW_SOFT_AUDIO and
# RW_NO_BOOST (host/build.sh nogl). RW_NO_GL also leaves ImGui out.
#
# The platform under rwgame is SDL 2: shim/ has SDL 2.26.1's headers, and
# port/ implements the few SDL functions rwgame calls on the badge's
# display, keyboard and codec.

set(RW ${CMAKE_CURRENT_LIST_DIR}/../../engine/openrw)
set(GLM ${CMAKE_CURRENT_LIST_DIR}/../../engine/glm)
if(NOT EXISTS ${RW}/rwgame/RWGame.cpp)
    message(FATAL_ERROR "OpenRW is missing. Run: git submodule update --init --recursive")
endif()
if(NOT EXISTS ${GLM}/glm/glm.hpp)
    message(FATAL_ERROR "glm is missing. Run: git submodule update --init engine/glm")
endif()

file(GLOB_RECURSE rwcore_srcs ${RW}/rwcore/*.cpp)
list(FILTER rwcore_srcs EXCLUDE REGEX "RWWindows\\.cpp$")
list(APPEND rwcore_srcs ${RW}/rwcore/gl/gl_stub.c)

file(GLOB_RECURSE rwengine_srcs ${RW}/rwengine/src/*.cpp)
# OpenAL and FFmpeg versions of the sound classes: SoftAudio.cpp replaces them.
list(FILTER rwengine_srcs EXCLUDE REGEX "audio/(alCheck|SoundBuffer|SoundBufferStreamed|SoundSource)\\.cpp$")

file(GLOB rwgame_srcs ${RW}/rwgame/*.cpp ${RW}/rwgame/states/*.cpp)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(GIT_SHA1 "tanmatsu")
execute_process(COMMAND git -C ${RW} rev-parse --short HEAD
    OUTPUT_VARIABLE GIT_SHA1 OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
configure_file(${RW}/rwgame/GitSHA1.cpp.in ${GEN}/GitSHA1.cpp @ONLY)

set(port_srcs
    port/rw_perf.cpp
    port/rw_tanmatsu.cpp
    port/sdl2_rw.cpp)

idf_component_register(
    SRCS ${rwcore_srcs} ${rwengine_srcs} ${rwgame_srcs}
         ${GEN}/GitSHA1.cpp ${port_srcs}
    INCLUDE_DIRS port
    PRIV_INCLUDE_DIRS
        shim
        ${RW}/rwcore
        ${RW}/rwengine/src
        ${RW}/rwgame
        ${RW}/external/minimp3
        ${GLM}
    REQUIRES badge-bsp
    PRIV_REQUIRES pthread bullet tpk_display tpk_audio tpk_sdlog tpk_crashlog tpk_profiler esp_timer
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    RW_NO_GL RW_SOFT_AUDIO RW_NO_BOOST RW_TANMATSU RW_TICK_HZ=30
    RW_FAILED_CHECK_ACTION=0
    GLM_FORCE_PURE GLM_FORCE_RADIANS GLM_ENABLE_EXPERIMENTAL)

if(RW_PERF)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RW_PERF=1)
endif()

# rwgame's main() runs on the game task (port/rw_tanmatsu.cpp).
set_property(SOURCE ${RW}/rwgame/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=rwgame_main)
set_property(SOURCE ${rwcore_srcs} ${rwengine_srcs} ${rwgame_srcs}
    ${GEN}/GitSHA1.cpp APPEND PROPERTY COMPILE_OPTIONS -w)
target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17> -O2)

# ESP-IDF 6.0.2's libstdc++ gives every shared_ptr control block a pthread
# mutex, made on first use in internal RAM. OpenRW has thousands: build 7 ran
# out of internal RAM and crashed in xQueueSemaphoreTake. The atomic policy
# uses the RISC-V atomics and no mutex.
target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-D_GLIBCXX_HAVE_ATOMIC_LOCK_POLICY>)
# The directory iterators share a control block with libstdc++ itself, which
# was built with mutexes: this file keeps the library's policy.
set_property(SOURCE ${RW}/rwcore/platform/DirectoryList.cpp
    APPEND PROPERTY COMPILE_OPTIONS -U_GLIBCXX_HAVE_ATOMIC_LOCK_POLICY)

# Small instead of fast for code that does not run every frame in a loop: an
# app slot is a whole number of 64 KB pages. Source options come after the
# target's -O2, so -Os wins.
set(cold_srcs ${rwgame_srcs})
list(FILTER cold_srcs INCLUDE REGEX "/states/|RWConfig|/main\\.cpp$")
list(APPEND cold_srcs
    ${RW}/rwengine/src/script/modules/GTA3Module.cpp
    ${RW}/rwengine/src/engine/SaveGame.cpp
    ${RW}/rwengine/src/engine/SaveState.cpp
    ${RW}/rwengine/src/loaders/LoaderIDE.cpp
    ${RW}/rwengine/src/loaders/LoaderIPL.cpp)
foreach(src ${cold_srcs})
    if(NOT EXISTS ${src})
        message(FATAL_ERROR "cold_srcs: ${src} does not exist")
    endif()
endforeach()
set_property(SOURCE ${cold_srcs} APPEND PROPERTY COMPILE_OPTIONS -Os)

# rwengine/src/dynamics/TriangleSweep.cpp takes the place of this function of
# Bullet (OpenRW's own CMakeLists.txt does the same for the PC).
set(TRIANGLE_SWEEP "_ZN28btTriangleConvexcastCallback15processTriangleEP9btVector3ii")
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=${TRIANGLE_SWEEP}" "-Wl,-u,__wrap_${TRIANGLE_SWEEP}")
