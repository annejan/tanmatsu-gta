// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// OpenRW (GTA III) for the Tanmatsu: brings up the badge, reports a crash of
// the previous run, finds the game data on the SD card and hands over to the
// game (components/openrw). After tanmatsu-dethrace's main/main.c (e25862f).
//
// The order is the port kit's (examples/minimal/main/main.c): the crash
// record first, then the SD log, the build stamp and the report. A run after
// a crash only reports it and goes back to the launcher. The screens are
// tanmatsu-shadowwarrior's (main/main.c, 11e5f4c): a message closes on a key
// press only.

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bsp/device.h"
#include "bsp/display.h"
#include "bsp/input.h"
#include "bsp/storage.h"
#include "rw_tanmatsu.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "pax_fonts.h"
#include "pax_gfx.h"
#include "pax_text.h"
#include "esp_heap_caps.h"
#include "tpk_crashlog.h"
#include "tpk_sdlog.h"

static const char TAG[] = "main";

// The GTA III folder (the Steam install's contents) and the port's own files.
#define RW_SD_MOUNT  "/sd"
#define RW_FOLDER    "/gta3"
#define RW_GAME_DIR  RW_SD_MOUNT RW_FOLDER
#define RW_DATA_DIR  RW_SD_MOUNT "/openrw"

// A picture as large as the panel, turned the way the panel is, with the
// title on it. Only before the game owns the display.
static bool screen_begin(pax_buf_t* fb, size_t* h_res, size_t* v_res) {
    bsp_display_color_format_t format = 0;
    bsp_display_endianness_t   endian = 0;
    if (bsp_display_get_parameters(h_res, v_res, &format, &endian) != ESP_OK) {
        return false;
    }
    pax_buf_init(fb, NULL, *h_res, *v_res, PAX_BUF_16_565RGB);
    pax_buf_reversed(fb, endian == BSP_DISPLAY_ENDIAN_BIG);
    switch (bsp_display_get_default_rotation()) {
        case BSP_DISPLAY_ROTATION_90:
            pax_buf_set_orientation(fb, PAX_O_ROT_CCW);
            break;
        case BSP_DISPLAY_ROTATION_180:
            pax_buf_set_orientation(fb, PAX_O_ROT_HALF);
            break;
        case BSP_DISPLAY_ROTATION_270:
            pax_buf_set_orientation(fb, PAX_O_ROT_CW);
            break;
        default:
            break;
    }
    pax_background(fb, 0xFF000000);
    pax_draw_text(fb, 0xFFE03020, pax_font_sky_mono, 24, 48, 40, "OpenRW (GTA III)");
    return true;
}

static void screen_end(pax_buf_t* fb, size_t h_res, size_t v_res, const char* footer) {
    pax_draw_text(fb, 0xFFA0A0A0, pax_font_sky_mono, 16, 48, pax_buf_get_height(fb) - 56, footer);
    bsp_display_blit(0, 0, h_res, v_res, pax_buf_get_pixels(fb));
    bsp_display_wait(UINT32_MAX);
    pax_buf_destroy(fb);
}

static void show_screen(const char* message, const char* footer) {
    pax_buf_t fb    = {0};
    size_t    h_res = 0, v_res = 0;
    if (screen_begin(&fb, &h_res, &v_res)) {
        pax_draw_text(&fb, 0xFFFFFFFF, pax_font_sky_mono, 16, 48, 80, message);
        screen_end(&fb, h_res, v_res, footer);
    }
}

// Shows a message until a key goes down, or for at most two minutes with
// nobody at the badge, then returns to the launcher.
static void fatal_message(const char* message) {
    ESP_LOGE(TAG, "%s", message);
    tpk_sdlog_flush();
    show_screen(message, "Press any key to return to the launcher");
    QueueHandle_t queue = NULL;
    if (bsp_input_get_queue(&queue) == ESP_OK) {
        // A key that was down when the game stopped is released about now:
        // that is not an answer. A mouse sends no scancodes.
        vTaskDelay(pdMS_TO_TICKS(500));
        xQueueReset(queue);
        bsp_input_event_t event;
        while (xQueueReceive(queue, &event, pdMS_TO_TICKS(120000)) == pdTRUE) {
            if (event.type == INPUT_EVENT_TYPE_SCANCODE &&
                (event.args_scancode.scancode & BSP_INPUT_SCANCODE_RELEASE_MODIFIER) == 0) {
                break;
            }
        }
    }
    tpk_sdlog_stop();
    bsp_device_restart_to_launcher();
}

// The BSP owns the SD card. A card that was busy in the launcher a moment ago
// can need a second try.
static esp_err_t mount_sd_card(void) {
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3; attempt++) {
        // The game keeps up to 7 files open to stream from, besides its archive,
        // its sound and the log: more than the 10 of bsp_storage_mount().
        err = bsp_storage_mount_advanced(BSP_STORAGE_TYPE_SDCARD, RW_SD_MOUNT, 18, false);
        if (err == ESP_OK) {
            return ESP_OK;
        }
        ESP_LOGW(TAG, "SD mount attempt %d failed: %s", attempt + 1, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    return err;
}

static bool exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

void app_main(void) {
    const bool crashed = tpk_crashlog_pending();

    esp_err_t res = nvs_flash_init();
    if (res == ESP_ERR_NVS_NO_FREE_PAGES || res == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    const bsp_configuration_t bsp_configuration = {
        .display =
            {
                .requested_color_format = BSP_DISPLAY_COLOR_FORMAT_16_565RGB,
                .num_fbs                = 2,  // the PPA draws into one while the other is on screen
            },
    };
    res = bsp_device_initialize(&bsp_configuration);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize the BSP: %s", esp_err_to_name(res));
        return;
    }

    if (mount_sd_card() != ESP_OK) {
        if (crashed) {
            bsp_device_restart_to_launcher();
        }
        fatal_message("No SD card found.\n\nCopy the contents of your GTA III folder\n(Steam: Grand Theft Auto 3) to the folder\n" RW_FOLDER " on the SD card.");
        return;
    }

    mkdir(RW_DATA_DIR, 0777);
#ifndef RW_TANMATSU_RELEASE
    // No serial console on the Tanmatsu: the log goes to the card.
    tpk_sdlog_start(RW_DATA_DIR "/log.txt", RW_DATA_DIR "/log.old.txt");
    // The game's own messages (stdout, stderr) to a file of their own. With
    // picolibc stderr shares one stream with stdout and freopen() on it does
    // not take: point both at a new stream (tanmatsu-shadowwarrior).
    // The crash restart opens it again: keep the crashed run's text.
    remove(RW_DATA_DIR "/stdout.old.txt");
    rename(RW_DATA_DIR "/stdout.txt", RW_DATA_DIR "/stdout.old.txt");
    FILE* game_log = fopen(RW_DATA_DIR "/stdout.txt", "w");
    if (game_log != NULL) {
        setvbuf(game_log, NULL, _IOLBF, 512);
        stderr = game_log;
        stdout = game_log;
    }
#endif
    // What the static constructors left of internal RAM (build 5 ran out).
    ESP_LOGI(TAG, "start: internal free %u (largest %u), PSRAM free %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    esp_log_level_set("BADGE_HID_HOST", ESP_LOG_WARN);

    // The build stamp changes at every link: it names the build of this log.
    const esp_app_desc_t* app = esp_app_get_description();
    char                  elf[17];
    esp_app_get_elf_sha256(elf, sizeof(elf));
    ESP_LOGI(TAG, "OpenRW (GTA III) for Tanmatsu %s, ELF %s", app->version, elf);

    // A crash early in start-up must not take its own report with it.
    tpk_crashlog_report();
    tpk_crashlog_report_stall();
    tpk_sdlog_flush();
    if (crashed) {
        // This run only reports the crash of the previous one.
        tpk_sdlog_stop();
        bsp_device_restart_to_launcher();
        return;
    }

    if (!exists(RW_GAME_DIR "/data/gta3.dat") || !exists(RW_GAME_DIR "/models/gta3.img")) {
        fatal_message("Game data not found.\n\n"
                      "Copy the contents of your GTA III folder\n"
                      "(Steam: Grand Theft Auto 3) to the folder\n"
                      RW_FOLDER " on the SD card: data, models,\n"
                      "anim, audio, txd, text and the rest.");
        return;
    }

    show_screen("Loading...", "Power button: leave the game");
    tpk_sdlog_flush();
    rw_tanmatsu_start(RW_GAME_DIR, fatal_message);
}
