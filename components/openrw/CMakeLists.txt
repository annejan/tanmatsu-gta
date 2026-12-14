# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
#
# OpenRW (engine/openrw, branch tanmatsu) as an ESP-IDF component: rwcore,
# rwengine and rwgame, built as on the host with RW_NO_GL, RW_SOFT_AUDIO and
# RW_NO_BOOST (host/build.sh nogl), plus ImGui's core.
#
# The platform under rwgame is SDL 2: shim/ has SDL 2.26.1's headers, and
# port/ implements the few SDL functions rwgame calls on the badge's
# display, keyboard and codec.

set(RW ${CMAKE_CURRENT_LIST_DIR}/../../engine/openrw)
set(GLM ${CMAKE_CURRENT_LIST_DIR}/../../engine/glm)
if(NOT EXISTS ${RW}/rwgame/RWGame.cpp OR NOT EXISTS ${RW}/external/imgui/imgui/imgui.cpp)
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

set(imgui_srcs
    ${RW}/external/imgui/imgui/imgui.cpp
    ${RW}/external/imgui/imgui/imgui_draw.cpp
    ${RW}/external/imgui/imgui/imgui_widgets.cpp
    ${RW}/external/imgui/imgui/imgui_demo.cpp)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(GIT_SHA1 "tanmatsu")
execute_process(COMMAND git -C ${RW} rev-parse --short HEAD
    OUTPUT_VARIABLE GIT_SHA1 OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
configure_file(${RW}/rwgame/GitSHA1.cpp.in ${GEN}/GitSHA1.cpp @ONLY)

set(port_srcs
    port/rw_tanmatsu.cpp
    port/sdl2_rw.cpp)

idf_component_register(
    SRCS ${rwcore_srcs} ${rwengine_srcs} ${rwgame_srcs} ${imgui_srcs}
         ${GEN}/GitSHA1.cpp ${port_srcs}
    INCLUDE_DIRS port
    PRIV_INCLUDE_DIRS
        shim
        ${RW}/rwcore
        ${RW}/rwengine/src
        ${RW}/rwgame
        ${RW}/external/imgui/imgui
        ${RW}/external/minimp3
        ${GLM}
    REQUIRES badge-bsp
    PRIV_REQUIRES bullet tpk_display tpk_audio tpk_sdlog tpk_crashlog esp_timer
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    RW_NO_GL RW_SOFT_AUDIO RW_NO_BOOST RW_IMGUI RW_TANMATSU
    RW_FAILED_CHECK_ACTION=0
    GLM_FORCE_PURE GLM_FORCE_RADIANS GLM_ENABLE_EXPERIMENTAL
    "IMGUI_USER_CONFIG=\"${RW}/external/imgui/rw_imconfig.h\"")

# rwgame's main() runs on the game task (port/rw_tanmatsu.cpp).
set_property(SOURCE ${RW}/rwgame/main.cpp APPEND PROPERTY COMPILE_DEFINITIONS main=rwgame_main)
set_property(SOURCE ${rwcore_srcs} ${rwengine_srcs} ${rwgame_srcs} ${imgui_srcs}
    ${GEN}/GitSHA1.cpp APPEND PROPERTY COMPILE_OPTIONS -w)
target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17> -O2)
