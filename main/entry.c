// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The app's entry point, ahead of ESP-IDF's call_start_cpu0. After
// tanmatsu-halflife main/entry.c (dd04b68).
//
// Before it starts an app, the AppFS bootloader maps the app's file at
// 0x40000000 to read the segment headers, then maps the segments where they
// belong (badgeteam/appfs 2.1.0, mmap_and_start_app). The cache lines it
// read through that first mapping can stay valid. In OpenRW's first badge
// build the headers sat at file offsets 0x18, 0x806a0, 0x80730, 0x8f018 and
// 0x90018: after the remap those addresses hold the app's own code (IROM
// starts at 0x40000020). The build panicked right after "flash io: qio",
// and its panic handler failed too, in a loop.
//
// Here every cached line of the flash window is dropped before ESP-IDF
// starts. Lines of flash are never dirty, so nothing is lost.
#include <stdint.h>

#include "esp32p4/rom/cache.h"
#include "esp_attr.h"
#include "soc/soc.h"

// The window the bootloader and the app map flash into: the app's file
// (2.3 MB) and its code and read-only data (2.2 MB) are both below 4 MB.
#define RW_FLASH_WINDOW (4u * 1024u * 1024u)

extern void call_start_cpu0(void);

#if RW_ENTRY_WAIT_MS
#include "esp_rom_sys.h"
#endif

void IRAM_ATTR __attribute__((noreturn)) rw_call_start_cpu0(void) {
    Cache_Invalidate_Addr(CACHE_MAP_MASK, SOC_IROM_LOW, RW_FLASH_WINDOW);
#if RW_ENTRY_WAIT_MS
    // Debug builds only (make ENTRY_WAIT=<ms>): time for OpenOCD to attach.
    esp_rom_printf("rw: entry waits %d ms for a debugger\n", RW_ENTRY_WAIT_MS);
    for (int i = 0; i < RW_ENTRY_WAIT_MS; i++) {
        esp_rom_delay_us(1000);
    }
#endif
    call_start_cpu0();
    __builtin_unreachable();
}
