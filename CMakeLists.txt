# SPDX-FileCopyrightText: 2024 Nicolai Electronics
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: CC0-1.0
cmake_minimum_required(VERSION 3.10)
# The port kit's components, from the submodule at port-kit/.
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/port-kit/components)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(application)

# The game's code, linked to run from PSRAM (main/psram_code/). Its bytes go
# into the app's read-only data right after the link, before the app's image
# is made.
get_property(rw_psram_script GLOBAL PROPERTY RW_PSRAM_SCRIPT)
get_property(rw_psram_fill GLOBAL PROPERTY RW_PSRAM_FILL)
idf_build_get_property(exe EXECUTABLE)
idf_build_get_property(python PYTHON)
target_link_options(${exe} PRIVATE "-T" "${rw_psram_script}")
set_property(TARGET ${exe} APPEND PROPERTY LINK_DEPENDS ${rw_psram_script} ${rw_psram_fill})
add_custom_command(TARGET ${exe} POST_BUILD
    COMMAND ${python} ${rw_psram_fill} $<TARGET_FILE:${exe}>
    VERBATIM)
