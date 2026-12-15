# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
	SRCS
		"main.c"
		"entry.c"
	PRIV_REQUIRES
		esp_app_format
		fatfs
		nvs_flash
		badge-bsp
		pax-gfx
		openrw
		tpk_sdlog
		tpk_crashlog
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
