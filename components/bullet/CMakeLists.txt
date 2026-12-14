# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Bullet 3.25 (engine/bullet3, unchanged): LinearMath, BulletCollision and
# BulletDynamics, the three libraries OpenRW links on the host.
set(B ${CMAKE_CURRENT_LIST_DIR}/../../engine/bullet3/src)
if(NOT EXISTS ${B}/btBulletDynamicsCommon.h)
    message(FATAL_ERROR "Bullet is missing. Run: git submodule update --init engine/bullet3")
endif()
file(GLOB_RECURSE bullet_srcs
    ${B}/LinearMath/*.cpp
    ${B}/BulletCollision/*.cpp
    ${B}/BulletDynamics/*.cpp)
# The task scheduler needs threads; OpenRW runs Bullet on one.
list(FILTER bullet_srcs EXCLUDE REGEX "TaskScheduler/")
idf_component_register(SRCS ${bullet_srcs} INCLUDE_DIRS ${B})
target_compile_options(${COMPONENT_LIB} PRIVATE -w -O2)
