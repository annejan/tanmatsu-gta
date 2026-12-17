// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// The SDL 2 functions rwgame calls, on the badge: a window that is the
// panel (tpk_display), events from the badge's keyboard, and an audio device
// that tpk_audio pulls. The key table and the input drain task are
// tanmatsu-fallout's (components/fallout_port/port/sdl2_events.c, MIT).
//
// The keys, for GTA III's controls in rwgame/GameInput.cpp:
//   W A S D, arrows   walk, drive (S: back on foot; arrow down brakes)
//   left space        fire (left ctrl)
//   middle space      jump, handbrake (space)
//   right space       get in or out of a car (F)
//   Shift             sprint, horn
//   volume keys       speaker volume; the power button leaves.

#include <SDL.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "bsp/input.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "rw_tanmatsu.h"
#include "tpk_audio.h"
#include "tpk_crashlog.h"
#include "tpk_display.h"

namespace {

const char TAG[] = "sdl";
char gError[128] = "";

// ------------------------------------------------------------------ video

struct Window {
    int w = 0;
    int h = 0;
    SDL_Surface surface{};
};
Window gWindow;

// The last frame blitted to the window surface, and the pictures the
// present task shows. Three: one on the panel, one waiting, one to fill.
const uint16_t* gFrame = nullptr;
int gFrameW = 0, gFrameH = 0, gFramePitch = 0;
uint16_t* gPictures[3] = {};
int gPictureW = 0, gPictureH = 0;
int gNextPicture = 0;

bool ensure_pictures(int w, int h) {
    if (gPictureW == w && gPictureH == h && gPictures[0]) return true;
    if (gPictures[0]) {
        tpk_display_present_wait();
        for (auto& p : gPictures) {
            heap_caps_free(p);
            p = nullptr;
        }
        if (tpk_display_set_picture_size(w, h) != ESP_OK) return false;
    } else if (tpk_display_init(w, h) != ESP_OK) {
        ESP_LOGE(TAG, "tpk_display_init(%d, %d) failed", w, h);
        return false;
    }
    for (auto& p : gPictures) {
        p = tpk_display_alloc_buffer(w, h);
        if (!p) return false;
    }
    gPictureW = w;
    gPictureH = h;
    ESP_LOGI(TAG, "display: %dx%d pictures", w, h);
    return true;
}

// ------------------------------------------------------------------ events

struct ScancodeMap {
    uint16_t pc;
    uint16_t sc;
};

const ScancodeMap kScancodes[] = {
    {BSP_INPUT_SCANCODE_ESC, SDL_SCANCODE_ESCAPE},
    {BSP_INPUT_SCANCODE_1, SDL_SCANCODE_1},
    {BSP_INPUT_SCANCODE_2, SDL_SCANCODE_2},
    {BSP_INPUT_SCANCODE_3, SDL_SCANCODE_3},
    {BSP_INPUT_SCANCODE_4, SDL_SCANCODE_4},
    {BSP_INPUT_SCANCODE_5, SDL_SCANCODE_5},
    {BSP_INPUT_SCANCODE_6, SDL_SCANCODE_6},
    {BSP_INPUT_SCANCODE_7, SDL_SCANCODE_7},
    {BSP_INPUT_SCANCODE_8, SDL_SCANCODE_8},
    {BSP_INPUT_SCANCODE_9, SDL_SCANCODE_9},
    {BSP_INPUT_SCANCODE_0, SDL_SCANCODE_0},
    {BSP_INPUT_SCANCODE_MINUS, SDL_SCANCODE_MINUS},
    {BSP_INPUT_SCANCODE_EQUAL, SDL_SCANCODE_EQUALS},
    {BSP_INPUT_SCANCODE_BACKSPACE, SDL_SCANCODE_BACKSPACE},
    {BSP_INPUT_SCANCODE_TAB, SDL_SCANCODE_TAB},
    {BSP_INPUT_SCANCODE_Q, SDL_SCANCODE_Q},
    {BSP_INPUT_SCANCODE_W, SDL_SCANCODE_W},
    {BSP_INPUT_SCANCODE_E, SDL_SCANCODE_E},
    {BSP_INPUT_SCANCODE_R, SDL_SCANCODE_R},
    {BSP_INPUT_SCANCODE_T, SDL_SCANCODE_T},
    {BSP_INPUT_SCANCODE_Y, SDL_SCANCODE_Y},
    {BSP_INPUT_SCANCODE_U, SDL_SCANCODE_U},
    {BSP_INPUT_SCANCODE_I, SDL_SCANCODE_I},
    {BSP_INPUT_SCANCODE_O, SDL_SCANCODE_O},
    {BSP_INPUT_SCANCODE_P, SDL_SCANCODE_P},
    {BSP_INPUT_SCANCODE_LEFTBRACE, SDL_SCANCODE_LEFTBRACKET},
    {BSP_INPUT_SCANCODE_RIGHTBRACE, SDL_SCANCODE_RIGHTBRACKET},
    {BSP_INPUT_SCANCODE_ENTER, SDL_SCANCODE_RETURN},
    {BSP_INPUT_SCANCODE_LEFTCTRL, SDL_SCANCODE_LCTRL},
    {BSP_INPUT_SCANCODE_A, SDL_SCANCODE_A},
    {BSP_INPUT_SCANCODE_S, SDL_SCANCODE_S},
    {BSP_INPUT_SCANCODE_D, SDL_SCANCODE_D},
    {BSP_INPUT_SCANCODE_F, SDL_SCANCODE_F},
    {BSP_INPUT_SCANCODE_G, SDL_SCANCODE_G},
    {BSP_INPUT_SCANCODE_H, SDL_SCANCODE_H},
    {BSP_INPUT_SCANCODE_J, SDL_SCANCODE_J},
    {BSP_INPUT_SCANCODE_K, SDL_SCANCODE_K},
    {BSP_INPUT_SCANCODE_L, SDL_SCANCODE_L},
    {BSP_INPUT_SCANCODE_SEMICOLON, SDL_SCANCODE_SEMICOLON},
    {BSP_INPUT_SCANCODE_APOSTROPHE, SDL_SCANCODE_APOSTROPHE},
    {BSP_INPUT_SCANCODE_GRAVE, SDL_SCANCODE_GRAVE},
    {BSP_INPUT_SCANCODE_LEFTSHIFT, SDL_SCANCODE_LSHIFT},
    {BSP_INPUT_SCANCODE_BACKSLASH, SDL_SCANCODE_BACKSLASH},
    {BSP_INPUT_SCANCODE_Z, SDL_SCANCODE_Z},
    {BSP_INPUT_SCANCODE_X, SDL_SCANCODE_X},
    {BSP_INPUT_SCANCODE_C, SDL_SCANCODE_C},
    {BSP_INPUT_SCANCODE_V, SDL_SCANCODE_V},
    {BSP_INPUT_SCANCODE_B, SDL_SCANCODE_B},
    {BSP_INPUT_SCANCODE_N, SDL_SCANCODE_N},
    {BSP_INPUT_SCANCODE_M, SDL_SCANCODE_M},
    {BSP_INPUT_SCANCODE_COMMA, SDL_SCANCODE_COMMA},
    {BSP_INPUT_SCANCODE_DOT, SDL_SCANCODE_PERIOD},
    {BSP_INPUT_SCANCODE_SLASH, SDL_SCANCODE_SLASH},
    {BSP_INPUT_SCANCODE_RIGHTSHIFT, SDL_SCANCODE_RSHIFT},
    {BSP_INPUT_SCANCODE_LEFTALT, SDL_SCANCODE_LALT},
    {BSP_INPUT_SCANCODE_CAPSLOCK, SDL_SCANCODE_CAPSLOCK},
    {BSP_INPUT_SCANCODE_F1, SDL_SCANCODE_F1},
    {BSP_INPUT_SCANCODE_F2, SDL_SCANCODE_F2},
    {BSP_INPUT_SCANCODE_F3, SDL_SCANCODE_F3},
    {BSP_INPUT_SCANCODE_F4, SDL_SCANCODE_F4},
    {BSP_INPUT_SCANCODE_F5, SDL_SCANCODE_F5},
    {BSP_INPUT_SCANCODE_F6, SDL_SCANCODE_F6},
    {BSP_INPUT_SCANCODE_ESCAPED_RCTRL, SDL_SCANCODE_RCTRL},
    {BSP_INPUT_SCANCODE_ESCAPED_RALT, SDL_SCANCODE_RALT},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_HOME, SDL_SCANCODE_HOME},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_PGUP, SDL_SCANCODE_PAGEUP},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_END, SDL_SCANCODE_END},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_PGDN, SDL_SCANCODE_PAGEDOWN},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_INSERT, SDL_SCANCODE_INSERT},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_DEL, SDL_SCANCODE_DELETE},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_LEFT, SDL_SCANCODE_LEFT},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_RIGHT, SDL_SCANCODE_RIGHT},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_UP, SDL_SCANCODE_UP},
    {BSP_INPUT_SCANCODE_ESCAPED_GREY_DOWN, SDL_SCANCODE_DOWN},
};

SDL_Scancode to_scancode(uint32_t pc) {
    for (const auto& m : kScancodes) {
        if (m.pc == pc) return static_cast<SDL_Scancode>(m.sc);
    }
    return SDL_SCANCODE_UNKNOWN;
}

constexpr int kQueueSize = 128;
SDL_Event gQueue[kQueueSize];
int gQueueHead = 0, gQueueCount = 0;
SDL_Keymod gMods = KMOD_NONE;

void push(const SDL_Event& ev) {
    if (gQueueCount == kQueueSize) return;
    gQueue[(gQueueHead + gQueueCount) % kQueueSize] = ev;
    gQueueCount++;
}

SDL_Keymod mod_of(SDL_Scancode sc) {
    switch (sc) {
        case SDL_SCANCODE_LSHIFT: return KMOD_LSHIFT;
        case SDL_SCANCODE_RSHIFT: return KMOD_RSHIFT;
        case SDL_SCANCODE_LCTRL: return KMOD_LCTRL;
        case SDL_SCANCODE_RCTRL: return KMOD_RCTRL;
        case SDL_SCANCODE_LALT: return KMOD_LALT;
        case SDL_SCANCODE_RALT: return KMOD_RALT;
        default: return KMOD_NONE;
    }
}

// The letter and digit keys: SDL's keycode is the character, not
// SDL_SCANCODE_TO_KEYCODE (that is for keys without a character).
void push_char_key(SDL_Scancode sc, bool pressed) {
    SDL_Keycode sym = SDL_SCANCODE_TO_KEYCODE(sc);
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        sym = 'a' + (sc - SDL_SCANCODE_A);
    } else if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) {
        sym = '1' + (sc - SDL_SCANCODE_1);
    } else if (sc == SDL_SCANCODE_0) {
        sym = '0';
    } else {
        switch (sc) {
            case SDL_SCANCODE_RETURN: sym = SDLK_RETURN; break;
            case SDL_SCANCODE_ESCAPE: sym = SDLK_ESCAPE; break;
            case SDL_SCANCODE_BACKSPACE: sym = SDLK_BACKSPACE; break;
            case SDL_SCANCODE_TAB: sym = SDLK_TAB; break;
            case SDL_SCANCODE_SPACE: sym = SDLK_SPACE; break;
            case SDL_SCANCODE_MINUS: sym = SDLK_MINUS; break;
            case SDL_SCANCODE_EQUALS: sym = SDLK_EQUALS; break;
            case SDL_SCANCODE_LEFTBRACKET: sym = SDLK_LEFTBRACKET; break;
            case SDL_SCANCODE_RIGHTBRACKET: sym = SDLK_RIGHTBRACKET; break;
            case SDL_SCANCODE_BACKSLASH: sym = SDLK_BACKSLASH; break;
            case SDL_SCANCODE_SEMICOLON: sym = SDLK_SEMICOLON; break;
            case SDL_SCANCODE_APOSTROPHE: sym = SDLK_QUOTE; break;
            case SDL_SCANCODE_GRAVE: sym = SDLK_BACKQUOTE; break;
            case SDL_SCANCODE_COMMA: sym = SDLK_COMMA; break;
            case SDL_SCANCODE_PERIOD: sym = SDLK_PERIOD; break;
            case SDL_SCANCODE_SLASH: sym = SDLK_SLASH; break;
            case SDL_SCANCODE_DELETE: sym = SDLK_DELETE; break;
            default: break;
        }
    }
    if (sc == SDL_SCANCODE_UNKNOWN) return;
    SDL_Keymod mod = mod_of(sc);
    if (mod != KMOD_NONE) {
        gMods = static_cast<SDL_Keymod>(pressed ? (gMods | mod) : (gMods & ~mod));
    }
    SDL_Event ev;
    std::memset(&ev, 0, sizeof(ev));
    ev.type = pressed ? SDL_KEYDOWN : SDL_KEYUP;
    ev.key.state = pressed ? SDL_PRESSED : SDL_RELEASED;
    ev.key.keysym.scancode = sc;
    ev.key.keysym.sym = sym;
    ev.key.keysym.mod = static_cast<Uint16>(gMods);
    push(ev);
}

void handle_scancode(uint32_t code) {
    const bool release = (code & BSP_INPUT_SCANCODE_RELEASE_MODIFIER) != 0;
    code &= ~static_cast<uint32_t>(BSP_INPUT_SCANCODE_RELEASE_MODIFIER);
    if (code == BSP_INPUT_SCANCODE_SPACE) return;  // as navigation events
    push_char_key(to_scancode(code), !release);
}

void handle_navigation(const bsp_input_event_args_navigation_t& nav) {
    switch (nav.key) {
        case BSP_INPUT_NAVIGATION_KEY_SPACE_L: push_char_key(SDL_SCANCODE_LCTRL, nav.state); break;
        case BSP_INPUT_NAVIGATION_KEY_SPACE_M: push_char_key(SDL_SCANCODE_SPACE, nav.state); break;
        case BSP_INPUT_NAVIGATION_KEY_SPACE_R: push_char_key(SDL_SCANCODE_F, nav.state); break;
        case BSP_INPUT_NAVIGATION_KEY_VOLUME_UP:
        case BSP_INPUT_NAVIGATION_KEY_VOLUME_DOWN:
            if (nav.state) {
                tpk_audio_set_volume(tpk_audio_get_volume() +
                                     (nav.key == BSP_INPUT_NAVIGATION_KEY_VOLUME_UP ? 5 : -5));
            }
            break;
        default: break;
    }
}

// The BSP's input queue has 32 places, and what does not fit is lost. A
// task takes the events from it at once into a queue with more room.
QueueHandle_t gBspQueue = nullptr, gGameQueue = nullptr;

void drain_task(void*) {
    bsp_input_event_t event;
    for (;;) {
        if (xQueueReceive(gBspQueue, &event, portMAX_DELAY) != pdTRUE) continue;
        bool wanted = false;
        switch (event.type) {
            case INPUT_EVENT_TYPE_SCANCODE: wanted = true; break;
            case INPUT_EVENT_TYPE_ACTION:
                wanted = true;
                // A second press of the power button leaves a game that did
                // not stop on the first.
                if (event.args_action.type == BSP_INPUT_ACTION_TYPE_POWER_BUTTON &&
                    event.args_action.state) {
                    static int presses;
                    if (++presses > 1) rw_tanmatsu_leave();
                }
                break;
            case INPUT_EVENT_TYPE_NAVIGATION:
                switch (event.args_navigation.key) {
                    case BSP_INPUT_NAVIGATION_KEY_SPACE_L:
                    case BSP_INPUT_NAVIGATION_KEY_SPACE_M:
                    case BSP_INPUT_NAVIGATION_KEY_SPACE_R:
                    case BSP_INPUT_NAVIGATION_KEY_VOLUME_UP:
                    case BSP_INPUT_NAVIGATION_KEY_VOLUME_DOWN: wanted = true; break;
                    default: break;
                }
                break;
            default: break;
        }
        if (wanted) xQueueSend(gGameQueue, &event, 0);
    }
}

void start_drain() {
    if (bsp_input_get_queue(&gBspQueue) != ESP_OK || gBspQueue == nullptr) return;
    gGameQueue = xQueueCreate(256, sizeof(bsp_input_event_t));
    if (gGameQueue == nullptr) {
        gGameQueue = gBspQueue;
        return;
    }
    if (xTaskCreatePinnedToCore(drain_task, "rw-input", 3072, nullptr, 6, nullptr, 1) != pdPASS) {
        vQueueDelete(gGameQueue);
        gGameQueue = gBspQueue;
    }
}

// ------------------------------------------------------------------ audio

SDL_AudioCallback gAudioCallback = nullptr;
void* gAudioUserdata = nullptr;
bool gAudioPaused = true;

void audio_fill(int16_t* samples, int frames) {
    if (gAudioPaused || !gAudioCallback) {
        std::memset(samples, 0, static_cast<size_t>(frames) * 4);
        return;
    }
    gAudioCallback(gAudioUserdata, reinterpret_cast<Uint8*>(samples), frames * 4);
}

}  // namespace

extern "C" {

// ------------------------------------------------------------------ core

int SDL_Init(Uint32) { return 0; }
int SDL_InitSubSystem(Uint32) { return 0; }
void SDL_Quit(void) {}
void SDL_SetMainReady(void) {}

const char* SDL_GetError(void) { return gError; }

void SDL_Log(SDL_PRINTF_FORMAT_STRING const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    esp_log_writev(ESP_LOG_INFO, TAG, fmt, ap);
    va_end(ap);
}

int SDL_ShowSimpleMessageBox(Uint32, const char* title, const char* message, SDL_Window*) {
    ESP_LOGE(TAG, "%s: %s", title ? title : "", message ? message : "");
    rw_tanmatsu_fatal(message ? message : "Fatal error");
    return 0;
}

// ------------------------------------------------------------------ video

SDL_Window* SDL_CreateWindow(const char*, int, int, int w, int h, Uint32) {
    gWindow.w = w;
    gWindow.h = h;
    gWindow.surface.w = w;
    gWindow.surface.h = h;
    gWindow.surface.pitch = w * 2;
    return reinterpret_cast<SDL_Window*>(&gWindow);
}

void SDL_DestroyWindow(SDL_Window*) {}
void SDL_ShowWindow(SDL_Window*) {}
void SDL_SetWindowIcon(SDL_Window*, SDL_Surface*) {}

void SDL_GetWindowSize(SDL_Window*, int* w, int* h) {
    if (w) *w = gWindow.w;
    if (h) *h = gWindow.h;
}

SDL_Surface* SDL_GetWindowSurface(SDL_Window*) { return &gWindow.surface; }

SDL_Surface* SDL_CreateRGBSurfaceWithFormatFrom(void* pixels, int width, int height, int, int pitch, Uint32) {
    auto* s = static_cast<SDL_Surface*>(std::calloc(1, sizeof(SDL_Surface)));
    if (!s) return nullptr;
    s->w = width;
    s->h = height;
    s->pitch = pitch;
    s->pixels = pixels;
    return s;
}

SDL_Surface* SDL_CreateRGBSurfaceFrom(void* pixels, int width, int height, int depth, int pitch, Uint32, Uint32,
                                      Uint32, Uint32) {
    return SDL_CreateRGBSurfaceWithFormatFrom(pixels, width, height, depth, pitch, 0);
}

void SDL_FreeSurface(SDL_Surface* s) {
    if (s && s != &gWindow.surface) std::free(s);
}

// Only the one blit rwgame makes: its RGB565 frame onto the window.
int SDL_UpperBlitScaled(SDL_Surface* src, const SDL_Rect*, SDL_Surface* dst, SDL_Rect*) {
    if (!src || dst != &gWindow.surface) return -1;
    gFrame = static_cast<const uint16_t*>(src->pixels);
    gFrameW = src->w;
    gFrameH = src->h;
    gFramePitch = src->pitch;
    return 0;
}

int SDL_UpdateWindowSurface(SDL_Window*) {
    if (!gFrame || !ensure_pictures(gFrameW, gFrameH)) return -1;
    // Wait for a picture the panel is done with; with three, rarely.
    uint16_t* pic = gPictures[gNextPicture];
    while (tpk_display_picture_busy(pic)) vTaskDelay(1);
    for (int y = 0; y < gFrameH; ++y) {
        std::memcpy(pic + y * gFrameW,
                    reinterpret_cast<const uint8_t*>(gFrame) + y * gFramePitch,
                    static_cast<size_t>(gFrameW) * 2);
    }
    tpk_display_present_async(pic);
    gNextPicture = (gNextPicture + 1) % 3;
    gFrame = nullptr;
    return 0;
}

int SDL_SetRelativeMouseMode(SDL_bool) { return 0; }

const char* SDL_GetKeyName(SDL_Keycode key) {
    static char name[16];
    if (key >= 32 && key < 127) {
        name[0] = static_cast<char>(key >= 'a' && key <= 'z' ? key - 32 : key);
        name[1] = 0;
    } else {
        std::snprintf(name, sizeof(name), "key %ld", static_cast<long>(key));
    }
    return name;
}

// ------------------------------------------------------------------ events

void SDL_PumpEvents(void) {
    tpk_crashlog_progress();
    if (gGameQueue == nullptr) start_drain();
    bsp_input_event_t event;
    while (gGameQueue && gQueueCount < kQueueSize - 4 &&
           xQueueReceive(gGameQueue, &event, 0) == pdTRUE) {
        switch (event.type) {
            case INPUT_EVENT_TYPE_SCANCODE: handle_scancode(event.args_scancode.scancode); break;
            case INPUT_EVENT_TYPE_NAVIGATION: handle_navigation(event.args_navigation); break;
            case INPUT_EVENT_TYPE_ACTION:
                if (event.args_action.type == BSP_INPUT_ACTION_TYPE_POWER_BUTTON &&
                    event.args_action.state) {
                    SDL_Event quit;
                    std::memset(&quit, 0, sizeof(quit));
                    quit.type = SDL_QUIT;
                    push(quit);
                }
                break;
            default: break;
        }
    }
}

int SDL_PollEvent(SDL_Event* event) {
    SDL_PumpEvents();
    if (gQueueCount == 0) return 0;
    if (event) {
        *event = gQueue[gQueueHead];
        gQueueHead = (gQueueHead + 1) % kQueueSize;
        gQueueCount--;
    }
    return 1;
}

// ------------------------------------------------------------------ audio

SDL_AudioDeviceID SDL_OpenAudioDevice(const char*, int, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained,
                                      int) {
    if (!desired || desired->channels != 2 || desired->format != AUDIO_S16SYS) {
        std::snprintf(gError, sizeof(gError), "only 16-bit stereo");
        return 0;
    }
    gAudioCallback = desired->callback;
    gAudioUserdata = desired->userdata;
    if (obtained) {
        *obtained = *desired;
        obtained->freq = TPK_AUDIO_SAMPLE_RATE;
    }
    // RW_VOLUME in the file "autoplay": a soft test run.
    const char* volume = std::getenv("RW_VOLUME");
    tpk_audio_set_volume(volume ? std::atoi(volume) : 40);
    if (tpk_audio_start(audio_fill) != ESP_OK) {
        std::snprintf(gError, sizeof(gError), "tpk_audio_start failed");
        return 0;
    }
    return 1;
}

void SDL_PauseAudioDevice(SDL_AudioDeviceID, int pause_on) { gAudioPaused = pause_on != 0; }

void SDL_CloseAudioDevice(SDL_AudioDeviceID) {
    gAudioPaused = true;
    tpk_audio_stop();
}

}  // extern "C"
