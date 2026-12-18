// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// OpenRW on the Tanmatsu: runs rwgame's main() (renamed rwgame_main in the
// component's CMakeLists.txt) on a task with a large stack in PSRAM, with a
// heartbeat line in the log every 5 seconds.

#include "rw_tanmatsu.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <sys/stat.h>

#include "bsp/device.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tpk_audio.h"
#include "tpk_display.h"
#include "tpk_profiler.h"
#include "tpk_sdlog.h"

#include "engine/SaveGame.hpp"
#include "render/SoftCrew.hpp"
#include "rw_perf.h"

int rwgame_main(int argc, const char* argv[]);

namespace {

const char TAG[] = "rw";

std::string gGameDir;
rw_fatal_cb_t gFatal = nullptr;
esp_timer_handle_t gHeartbeat = nullptr;

// Bytes of the drawing task's stack that were never used.
unsigned raster_stack_left();

void heartbeat(void*) {
    tpk_display_stats_t ds{};
    tpk_display_get_stats(&ds);
    // Not the largest free block: that walks the whole heap with interrupts
    // off, the panel misses a refresh and blinks light blue.
    ESP_LOGI(TAG, "heartbeat: PSRAM free %u, internal free %u, shown %lu replaced %lu, raster stack left %u",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned long>(ds.presented), static_cast<unsigned long>(ds.replaced),
             raster_stack_left());
}

// A failed allocation says how big it was and what was left. The largest
// free block walks the heap, which only a failure may pay for: after a
// few levels a PSRAM can have megabytes free and no block of the size
// asked (tanmatsu-unreal).
void failed_alloc(size_t size, uint32_t caps, const char* function) {
    ESP_LOGE(TAG, "malloc failed: %u bytes, caps 0x%lx, in %s; PSRAM free %u (largest %u), internal free %u (largest %u)",
             static_cast<unsigned>(size), static_cast<unsigned long>(caps), function ? function : "?",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

// The rasteriser's second core. The game runs on core 0; this task draws on
// core 1, below audio (10) and present (8), so they still interrupt it. It
// draws the world by itself while the game ticks, and the game helps it when
// it is done (soft::Crew).
struct SecondCore {
    SemaphoreHandle_t go = nullptr, done = nullptr;
    void (*job)(void*) = nullptr;
    void* arg = nullptr;
};
SecondCore gSecond;
TaskHandle_t gRasterTask = nullptr;

unsigned raster_stack_left() {
    return gRasterTask ? static_cast<unsigned>(uxTaskGetStackHighWaterMark(gRasterTask)) : 0;
}

void raster_task(void*) {
    for (;;) {
        xSemaphoreTake(gSecond.go, portMAX_DELAY);
        gSecond.job(gSecond.arg);
        xSemaphoreGive(gSecond.done);
    }
}

void second_start(void (*job)(void*), void* arg) {
    gSecond.job = job;
    gSecond.arg = arg;
    xSemaphoreGive(gSecond.go);
}

void second_wait() {
    xSemaphoreTake(gSecond.done, portMAX_DELAY);
}

void start_second_core() {
    gSecond.go = xSemaphoreCreateBinary();
    gSecond.done = xSemaphoreCreateBinary();
    if (!gSecond.go || !gSecond.done ||
        xTaskCreatePinnedToCore(raster_task, "rw-raster", 8192, nullptr, 4,
                                &gRasterTask, 1) != pdPASS) {
        ESP_LOGW(TAG, "no second core for drawing: not enough internal RAM");
        return;
    }
#ifdef RW_PERF
    rw_perf_start();
    soft::Crew::perform = rw_perf_run;
#endif
    soft::Crew::install(second_start, second_wait);
}

// RW_PROFILE=<seconds> in the autoplay file: that long after the start, the
// drawing task on the second core is sampled at every tick for 55 seconds,
// into /sd/openrw/profile.bin (port-kit tools/profile_report.py). With
// RW_PROFILE_CORE=0 it is the game task on the first core instead.
void start_profile() {
    const char* setting = std::getenv("RW_PROFILE");
    if (!setting || !gRasterTask) return;
    static int wait;
    static int core;
    static TaskHandle_t task;
    wait = std::atoi(setting);
    const char* which = std::getenv("RW_PROFILE_CORE");
    core = which && std::atoi(which) == 0 ? 0 : 1;
    task = core == 0 ? xTaskGetCurrentTaskHandle() : gRasterTask;
    auto profile = [](void*) {
        vTaskDelay(pdMS_TO_TICKS(1000 * wait));
        ESP_LOGI(TAG, "profile: sampling core %d", core);
        tpk_profiler_start(task, core);
        vTaskDelay(pdMS_TO_TICKS(55 * 1000));
        tpk_profiler_stop("/sd/openrw/profile.bin");
        vTaskDelete(nullptr);
    };
    xTaskCreatePinnedToCore(profile, "rw-profile", 6144, nullptr, 3, nullptr, 0);
}

void game_task(void*) {
    start_second_core();

    // The settings the host measured (NOTES.md, host builds 3, 7 and 9):
    // a short draw distance with fog, half-size textures.
    setenv("RW_DRAWSCALE", "0.4", 0);
    setenv("RW_TEXHALF", "1", 0);
    setenv("RW_SOFT", "1", 0);
    setenv("RW_SOFTSIZE", "320x192", 0);  // the panel shows it 2.5 times as large
    // Objects smaller than about a pixel are left out: 13% fewer triangles
    // into the vertex stage, a few pixels of a picture change (NOTES build 42).
    setenv("RW_MINSIZE", "0.003", 0);

    // A file "autoplay" in the folder of the logs: the game plays its start
    // itself, to measure a build with nobody at the badge.
    if (FILE* f = std::fopen("/sd/openrw/autoplay", "rb")) {
        // Lines NAME=value in it are settings for that run (RW_AHEAD=ab).
        char line[96];
        while (std::fgets(line, sizeof(line), f)) {
            line[std::strcspn(line, "\r\n")] = 0;
            char* value = std::strchr(line, '=');
            if (!value || std::strncmp(line, "RW_", 3) != 0) continue;
            *value++ = 0;
            setenv(line, value, 1);
            ESP_LOGI(TAG, "setting %s=%s", line, value);
        }
        std::fclose(f);
        setenv("RW_AUTOPLAY", "1", 0);
        // Never over the player's own saves.
        setenv("RW_SAVEDIR", "/sd/openrw/robot", 0);
        ESP_LOGI(TAG, "autoplay");
    }
    setenv("RW_SAVEDIR", "/sd/openrw/saves", 0);
    mkdir("/sd/openrw", 0777);
    mkdir(std::getenv("RW_SAVEDIR"), 0777);
    start_profile();

    // With a save on the card the game opens with its menu, else with the
    // intro. The robot starts a new game unless RW_MENU is set.
    const bool hasMenu = std::getenv("RW_AUTOPLAY")
                             ? std::getenv("RW_MENU") != nullptr
                             : !SaveGame::getAllSaveGameInfo().empty();

    const char* argv[] = {
        "rwgame", "--noconfig", "--gamedata", gGameDir.c_str(),
        "-w", "800", "-h", "480", "-n",
    };
    const int argc = int(sizeof(argv) / sizeof(argv[0])) - (hasMenu ? 1 : 0);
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
    heap_caps_register_failed_alloc_callback(failed_alloc);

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
