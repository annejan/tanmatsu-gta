#include "GameBase.hpp"

#include <core/Logger.hpp>
#include <rw/debug.hpp>
#include "GitSHA1.h"

#include <SDL.h>

#ifdef RW_SOFT_AUDIO
#include <audio/SoftAudio.hpp>

namespace {
SDL_AudioDeviceID gAudioDevice = 0;
FILE* gAudioDump = nullptr;  // RW_AUDIODUMP=file: raw s16le stereo copy

void softAudioCallback(void*, Uint8* stream, int len) {
    softaudio::mix(reinterpret_cast<int16_t*>(stream),
                   static_cast<size_t>(len) / (2 * sizeof(int16_t)));
    if (gAudioDump) std::fwrite(stream, 1, static_cast<size_t>(len), gAudioDump);
}

/// On the host the soft mixer plays through SDL; the badge pulls it itself.
void openSoftAudio(Logger& log) {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
        log.error("Game", std::string("No audio: ") + SDL_GetError());
        return;
    }
    SDL_AudioSpec want{}, have{};
    want.freq = 44100;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = softAudioCallback;
    gAudioDevice = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (gAudioDevice == 0) {
        log.error("Game", std::string("No audio: ") + SDL_GetError());
        return;
    }
    softaudio::setOutputRate(static_cast<uint32_t>(have.freq));
    if (const char* dump = std::getenv("RW_AUDIODUMP")) {
        gAudioDump = std::fopen(dump, "wb");
    }
    log.info("Game", "Soft audio: " + std::to_string(have.freq) + " Hz, " +
                         std::to_string(have.samples) + " frames a callback");
    SDL_PauseAudioDevice(gAudioDevice, 0);
}
}  // namespace
#endif

#include <cstdio>
#include <cstdlib>
#include <iostream>

// Use first 8 chars of git hash as the build string
const std::string kBuildStr(kGitSHA1Hash, 8);
const std::string kWindowTitle = "RWGame";

GameBase::GameBase(Logger &inlog, const std::optional<RWArgConfigLayer> &args) :
        log(inlog),
        config(buildConfig(args)) {
    log.info("Game", "Build: " + kBuildStr);

    bool fullscreen = config.fullscreen();
    size_t w = config.width(), h = config.height();

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0)
        throw std::runtime_error("Failed to initialize SDL2!");

    window.create(kWindowTitle + " [" + kBuildStr + "]", w, h, fullscreen);

#ifdef RW_SOFT_AUDIO
    openSoftAudio(log);
#endif

    SET_RW_ABORT_CB([this]() {window.showCursor();},
            [this]() {window.hideCursor();});
}

RWConfig GameBase::buildConfig(const std::optional<RWArgConfigLayer> &args) {
    RWConfig config;
    if (args.has_value()) {
        config.setLayer(RWConfig::LAYER_ARGUMENT, *args);
    }
    auto defaultLayer = buildDefaultConfigLayer();
    config.setLayer(RWConfig::LAYER_DEFAULT, defaultLayer);

    std::filesystem::path configPath;
    if (args.has_value() && args->configPath.has_value()) {
        configPath = *args->configPath;
    } else {
        configPath = RWConfigParser::getDefaultConfigPath() / "openrw.ini";
    }

    if ((!args) || (args && !args->noconfig)) {
        RWConfigParser configParser{};
        auto [configLayer, parseResult] = configParser.loadFile(configPath);

        if (!parseResult.isValid()) {
            log.error("Config", "Could not read configuation file at " + configPath.string());
            throw std::runtime_error(parseResult.what());
        }
        config.unknown = parseResult.getUnknownData();
        config.setLayer(RWConfig::LAYER_CONFIGFILE, configLayer);
    }

    auto missingKeys = config.missingKeys();
    if (!missingKeys.empty()) {
        std::ostringstream oss;
        oss << "Configuration is incomplete. The following configuration parameters are missing:";
        for (const auto &missingKey : missingKeys) {
            oss << "\n- " << missingKey << '\n';
        }
        defaultLayer.gamedataPath = "/path/to/gta3/data";
        RWConfigParser configParser{};
        auto [default_ini_string, parseResult] = configParser.layerToString(defaultLayer);
        log.error("Config", "Configuration is incomplete. INI file at \"" + configPath.string() + "\"");
        if (parseResult.isValid()) {
            log.error("Config", "Adapt the following default INI to your configuration.");
            log.error("Config", default_ini_string);
        } else {
            log.error("Config", "Default INI creation failed.");
            oss << "\n On top, an internal error occured while creating the default INI string.";
        }

        throw std::runtime_error(oss.str());
    }
    return config;
}

GameBase::~GameBase() {
    window.close();

#ifdef RW_SOFT_AUDIO
    if (gAudioDevice) SDL_CloseAudioDevice(gAudioDevice);
    if (gAudioDump) std::fclose(gAudioDump);
#endif
    SDL_Quit();

    log.info("Game", "Done cleaning up");
}
