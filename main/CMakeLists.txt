# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
	SRCS
		"main.c"
		"entry.c"
		"psram_code/psram_code.c"
		"psram_code/psram_image.c"
	PRIV_REQUIRES
		esp_app_format
		fatfs
		nvs_flash
		badge-bsp
		pax-gfx
		openrw
		tpk_sdlog
		tpk_crashlog
		esp_mm
	INCLUDE_DIRS
		"."
)
if(RW_TANMATSU_RELEASE)
	target_compile_definitions(${COMPONENT_LIB} PRIVATE RW_TANMATSU_RELEASE=1)
endif()
if(RW_ENTRY_WAIT_MS)
	target_compile_definitions(${COMPONENT_LIB} PRIVATE RW_ENTRY_WAIT_MS=${RW_ENTRY_WAIT_MS})
endif()
# Our own entry point drops stale flash cache lines left by the AppFS
# bootloader, then calls call_start_cpu0 (entry.c). -e on the command line
# takes precedence over ENTRY() in ESP-IDF's linker script.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-e,rw_call_start_cpu0" "-Wl,-u,rw_call_start_cpu0")

# The game's code runs from PSRAM (psram_code/). The main project's
# CMakeLists.txt adds the linker script to the app's link, ahead of
# ESP-IDF's own, and runs psram_code/fill_image.py after it. The room for the
# code in flash; fill_image.py prints how much of it is unused:
set(RW_PSRAM_CODE_KB 1088)
target_compile_definitions(${COMPONENT_LIB} PRIVATE RW_PSRAM_CODE_KB=${RW_PSRAM_CODE_KB})
configure_file(psram_code/psram_code.ld.in ${CMAKE_CURRENT_BINARY_DIR}/psram_code.ld @ONLY)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,rw_psram_load" "-Wl,-u,rw_psram_image")
set_property(GLOBAL PROPERTY RW_PSRAM_SCRIPT ${CMAKE_CURRENT_BINARY_DIR}/psram_code.ld)
set_property(GLOBAL PROPERTY RW_PSRAM_FILL ${CMAKE_CURRENT_LIST_DIR}/psram_code/fill_image.py)
