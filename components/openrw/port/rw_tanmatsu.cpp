// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// OpenRW on the Tanmatsu: runs rwgame's main() (renamed rwgame_main in the
// component's CMakeLists.txt) on a task with a large stack in PSRAM, with a
// heartbeat line in the log every 5 seconds.

#include "rw_tanmatsu.h"

#include <cstdio>
#include <cstdlib>
#include <string>

#include "bsp/device.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tpk_audio.h"
#include "tpk_display.h"
#include "tpk_sdlog.h"

int rwgame_main(int argc, const char* argv[]);

namespace {

const char TAG[] = "rw";

std::string gGameDir;
rw_fatal_cb_t gFatal = nullptr;
esp_timer_handle_t gHeartbeat = nullptr;

void heartbeat(void*) {
    tpk_display_stats_t ds{};
    tpk_display_get_stats(&ds);
    ESP_LOGI(TAG, "heartbeat: PSRAM free %u (largest %u), internal free %u (largest %u), shown %lu replaced %lu",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned long>(ds.presented), static_cast<unsigned long>(ds.replaced));
}

void game_task(void*) {
    // The settings the host measured (NOTES.md, host builds 3, 7 and 9):
    // a short draw distance with fog, half-size textures.
    setenv("RW_DRAWSCALE", "0.4", 0);
    setenv("RW_TEXHALF", "1", 0);
    setenv("RW_SOFT", "1", 0);

    const char* argv[] = {
        "rwgame", "--noconfig", "--gamedata", gGameDir.c_str(),
        "-w", "800", "-h", "480", "-n",
    };
    const int argc = sizeof(argv) / sizeof(argv[0]);
    ESP_LOGI(TAG, "rwgame_main: game data in %s", gGameDir.c_str());
    tpk_sdlog_flush();
    int rc = rwgame_main(argc, argv);
    ESP_LOGI(TAG, "rwgame_main returned %d", rc);
    rw_tanmatsu_leave();
}

}  // namespace

extern "C" void rw_tanmatsu_fatal(const char* message) {
    if (gFatal) {
        tpk_audio_stop();
        tpk_display_present_wait_ms(500);
        gFatal(message);
    }
}

extern "C" void rw_tanmatsu_leave(void) {
    ESP_LOGI(TAG, "leaving the game");
    tpk_audio_stop();
    tpk_display_present_wait_ms(500);
    tpk_sdlog_stop();
    bsp_device_restart_to_launcher();
}

extern "C" void rw_tanmatsu_start(const char* gamedir, rw_fatal_cb_t fatal) {
    gGameDir = gamedir;
    gFatal = fatal;

    const esp_timer_create_args_t args = {
        .callback = heartbeat,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "rw-heartbeat",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&args, &gHeartbeat) == ESP_OK) {
        esp_timer_start_periodic(gHeartbeat, 5 * 1000 * 1000);
    }

    // OpenRW's loaders and script machine recurse: a large stack, in PSRAM
    // (CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY).
    constexpr uint32_t kStack = 256 * 1024;
    if (xTaskCreatePinnedToCoreWithCaps(game_task, "rwgame", kStack, nullptr, 5,
                                        nullptr, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        rw_tanmatsu_fatal("Could not start the game task:\nnot enough memory.");
    }
}
