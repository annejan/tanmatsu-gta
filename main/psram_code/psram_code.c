// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The game's code runs from PSRAM. A line of code that is not in the L2
// cache costs 1305 cycles from flash and 187 from PSRAM (measured in
// tanmatsu-halflife, NOTES.md, "What code in flash costs"). The launcher's
// bootloader loads nothing to PSRAM, so the bytes are in flash, in
// rw_psram_image (fill_image.py), and the app's first constructor copies
// them. Nothing in the section may run before it: not even the C++
// library's own constructors, which have priority 90. The linker takes inline
// functions such as ctype<char>::do_widen() from OpenRW's objects, and
// cin's constructor calls that one through a vtable (build 15 died there).
#include <stdint.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_log.h"
#include "esp_system.h"

extern const uint8_t rw_psram_image[];
extern uint8_t       _rw_psram_end[];

EXT_RAM_BSS_ATTR __attribute__((aligned(128))) uint8_t rw_psram_area[RW_PSRAM_CODE_KB * 1024];

void rw_psram_load(void) {
    const size_t size = (size_t)(_rw_psram_end - rw_psram_area);
    memcpy(rw_psram_area, rw_psram_image, size);
    // The code went in through the data cache: write it to PSRAM, and drop
    // what the instruction cache holds of that range.
    if (esp_cache_msync(rw_psram_area, size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA) != ESP_OK ||
        esp_cache_msync(rw_psram_area, size, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST) != ESP_OK) {
        esp_system_abort("psram_code: cache sync failed");
    }
    ESP_EARLY_LOGI("rw", "%u bytes of code to PSRAM", (unsigned)size);
}

// Before the priorities 0 to 100, which the compiler keeps for the library.
static void (*const s_load)(void) __attribute__((section(".init_array.00010"), used)) = rw_psram_load;
