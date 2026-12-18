#include "RWGame.hpp"

#include "AutoPlay.hpp"

#include <gl/DrawBuffer.hpp>
#include <gl/TextureData.hpp>

#include <glm/gtx/norm.hpp>

#include "RWImGui.hpp"
#include "GameInput.hpp"
#include "State.hpp"
#include "StateManager.hpp"
#include "states/BenchmarkState.hpp"
#include "states/IngameState.hpp"
#include "states/LoadingState.hpp"
#include "states/MenuState.hpp"
#include "states/SaveMenuState.hpp"

#include <core/Profiler.hpp>
#include <render/SoftCompare.hpp>
#include <render/SoftCrew.hpp>

#include <engine/Payphone.hpp>
#include <engine/SaveGame.hpp>
#include <objects/GameObject.hpp>

#include <script/SCMFile.hpp>

#include <ai/AIGraphNode.hpp>
#include <ai/PlayerController.hpp>
#include <core/Logger.hpp>
#include <objects/CharacterObject.hpp>
#include <objects/VehicleObject.hpp>

#include <chrono>
#include <functional>
#include <iomanip>
#include <iostream>

#ifdef _MSC_VER
#pragma warning(disable : 4305 5033)
#endif
// FIXME: should be in rwengine, deeply hidden
#include <BulletDynamics/Dynamics/btDiscreteDynamicsWorld.h>
#ifdef _MSC_VER
#pragma warning(default : 4305 5033)
#endif

namespace {
static constexpr std::array<
    std::tuple<GameRenderer::SpecialModel, char const*, char const*>, 3>
    kSpecialModels{{{GameRenderer::ZoneCylinderA, "zonecyla.dff", "particle"},
                    {GameRenderer::ZoneCylinderB, "zonecylb.dff", "particle"},
                    {GameRenderer::Arrow, "arrow.dff", ""}}};

constexpr float kMaxPhysicsSubSteps = 2;

#ifdef RW_NO_GL
/// Where the time goes: a log line every 5 seconds, for the badge's SD log.
struct FrameSplit {
    using Clock = std::chrono::steady_clock;
    enum Part { Stream, Physics, State, Objects, Render, Wait, Present, Count };
    float ms[Count]{};
    float listMs = 0.f, pixelMs = 0.f;  ///< parts of drawing, maybe in other parts' time
    float worst = 0.f;
    int frames = 0;
    int ticks = 0;
    Clock::time_point since = Clock::now();
    Clock::time_point mark = since;

    void start() {
        mark = Clock::now();
    }
    void stop(Part part) {
        const auto now = Clock::now();
        ms[part] += std::chrono::duration<float, std::milli>(now - mark).count();
        mark = now;
    }
    void frame(Logger& log, float seconds, unsigned triangles) {
        ++frames;
        worst = std::max(worst, seconds * 1000.f);
        const auto now = Clock::now();
        const float total =
            std::chrono::duration<float, std::milli>(now - since).count();
        if (total < 5000.f) return;
        const float n = static_cast<float>(frames);
        const float t = static_cast<float>(std::max(ticks, 1));
        // The first core's time in the crew without a job, and the second's
        // waiting for it at the end of a job.
        float helperIdle = 0.f, leaderWait = 0.f;
        soft::Crew::takeIdle(helperIdle, leaderWait);
        char line[340];
        std::snprintf(line, sizeof(line),
                      "%.1f fps, worst %.0f ms, %.1f physics steps a frame of "
                      "%.1f ms; a frame: stream %.1f state %.1f objects %.1f "
                      "render %.1f wait %.1f (list %.1f pixels %.1f idle %.1f/%.1f) "
                      "present %.1f ms, %u triangles",
                      n * 1000.f / total, worst, ticks / n, ms[Physics] / t,
                      ms[Stream] / n, ms[State] / n, ms[Objects] / n,
                      ms[Render] / n, ms[Wait] / n, listMs / n, pixelMs / n,
                      helperIdle / n, leaderWait / n, ms[Present] / n, triangles);
        log.info("Frame", line);
        auto& s = StreamTimes::get();
        std::snprintf(line, sizeof(line),
                      "in all: scan %.0f free %.0f read %.0f texture %.0f model %.0f "
                      "body %.0f wait %.0f ms, worst %.0f; %d reads of %zu KB, %d instances",
                      s.ms[StreamTimes::Scan], s.ms[StreamTimes::Free], s.ms[StreamTimes::Read],
                      s.ms[StreamTimes::Texture], s.ms[StreamTimes::Model],
                      s.ms[StreamTimes::Body], s.ms[StreamTimes::Wait], s.worst, s.loads,
                      s.bytes >> 10, s.bodies);
        log.info("Stream", line);
        s.clear();
        *this = FrameSplit{};
    }
};
FrameSplit gSplit;

// Two ways to do something, by turns of 16 frames in one run, so both see
// the same scene. The first frames of a turn still have the other way in
// them and do not count.
struct CompareFrames {
    float seconds[2]{};
    int frames[2]{};
    int frame = 0;

    /// Which way this frame goes; lastFrame: how long the one before took.
    bool next(Logger& log, float lastFrame) {
        const int way = (frame / 16) & 1;
        if (frame % 16 > 2 && lastFrame < 1.f) {
            seconds[way] += lastFrame;
            ++frames[way];
        }
        if (++frame % 256 == 0) {
            char line[96];
            std::snprintf(line, sizeof(line), "way 0: %.1f ms a frame, way 1: %.1f ms",
                          seconds[0] * 1000.f / frames[0], seconds[1] * 1000.f / frames[1]);
            log.info("Compare", line);
            *this = CompareFrames{};
        }
        return (frame / 16) & 1;
    }
};
CompareFrames gCompare;
#define RW_SPLIT_START() gSplit.start()
#define RW_SPLIT(part) gSplit.stop(FrameSplit::part)
#else
#define RW_SPLIT_START() ((void)0)
#define RW_SPLIT(part) ((void)0)
#endif
}  // namespace

#define MOUSE_SENSITIVITY_SCALE 2.5f

RWGame::RWGame(Logger& log, const std::optional<RWArgConfigLayer> &args)
    : GameBase(log, args)
    , data(&log, config.gamedataPath())
    , renderer(&log, &data)
    , imgui(*this) {
    RW_PROFILE_THREAD("Main");
    RW_TIMELINE_ENTER("Startup", MP_YELLOW);

    auto loadTimeStart = std::chrono::steady_clock::now();
    bool newgame = false;
    bool test = false;
    std::optional<std::string> startSave;
    std::optional<std::string> benchFile;
    if (args.has_value()) {
        newgame = args->newGame;
        test = args->test;
        startSave = args->loadGamePath;
        benchFile = args->benchmarkPath;
    }

    imgui.init();

    log.info("Game", "Game directory: " + config.gamedataPath());
    if (!data.load()) {
        throw std::runtime_error("Invalid game directory path: " +
                                 config.gamedataPath());
    }

    for (const auto& [specialModel, fileName, name] : kSpecialModels) {
        auto model = data.loadClump(fileName, name);
        renderer.setSpecialModel(specialModel, model);
    }

    // Set up text renderer
    renderer.text.setFontTexture(FONT_PAGER, "pager");
    renderer.text.setFontTexture(FONT_PRICEDOWN, "font1");
    renderer.text.setFontTexture(FONT_ARIAL, "font2");

    hudDrawer.applyHUDScale(config.hudScale());
    renderer.map.scaleHUD(config.hudScale());

    debug.setDebugMode(btIDebugDraw::DBG_DrawWireframe |
                       btIDebugDraw::DBG_DrawConstraints |
                       btIDebugDraw::DBG_DrawConstraintLimits);
    debug.setShaderProgram(renderer.worldProg.get());

    data.loadDynamicObjects((std::filesystem::path{config.gamedataPath()} / "data/object.dat")
                                .string());  // FIXME: use path

    data.loadGXT("text/" + config.gameLanguage() + ".gxt");

    getRenderer().water.setWaterTable(data.waterHeights, 48, data.realWater,
                                      128 * 128);

    for (int m = 0; m < MAP_BLOCK_SIZE; ++m) {
        std::ostringstream oss;
        oss << "radar" << std::setw(2) << std::setfill('0') << m << ".txd";
        data.loadTXD(oss.str());
    }

    stateManager.enter<LoadingState>(this, [=]() {
        if (benchFile.has_value()) {
            stateManager.enter<BenchmarkState>(this, *benchFile);
        } else if (test) {
            stateManager.enter<IngameState>(this, true, "test");
        } else if (newgame) {
            stateManager.enter<IngameState>(this, true);
        } else if (startSave.has_value()) {
            stateManager.enter<IngameState>(this, true, *startSave);
        } else {
            stateManager.enter<MenuState>(this);
        }
    });

    auto loadTimeEnd = std::chrono::steady_clock::now();
    auto loadTime =
        std::chrono::duration_cast<std::chrono::milliseconds>(loadTimeEnd - loadTimeStart);
    log.info("Game", "Loading took " + std::to_string(loadTime.count()) + " ms");

    log.info("Game", "Started");
    RW_TIMELINE_LEAVE("Startup");
}

RWGame::~RWGame() {
    log.info("Game", "Beginning cleanup");
}

void RWGame::newGame() {
    // Get a fresh state
    state = GameState();

    // Destroy the current world and start over
    world = std::make_unique<GameWorld>(&log, &data);
    world->dynamicsWorld->setDebugDrawer(&debug);

    // Associate the new world with the new state and vice versa
    state.world = world.get();
    world->state = &state;

    for (auto ipl : world->data->iplLocations) {
        world->data->loadZone(ipl.second);
        world->placeItems(ipl.second);
    }
    const auto& instances = world->instancePool.objects;
    world->lastMapInstance = instances.empty() ? 0 : instances.rbegin()->first;
}

bool RWGame::hitWorldRay(glm::vec3 &hit, glm::vec3 &normal, GameObject **object) {
    auto vc = currentCam;
    glm::vec3 from(vc.position.x, vc.position.y, vc.position.z);
    glm::vec3 tmp = vc.rotation * glm::vec3(1000.f, 0.f, 0.f);

    return hitWorldRay(from, tmp, hit, normal, object);
}

bool RWGame::hitWorldRay(const glm::vec3 &start, const glm::vec3 &direction, glm::vec3 &hit, glm::vec3 &normal, GameObject **object) {
    auto from = btVector3(start.x, start.y, start.z);
    auto to = btVector3(start.x + direction.x, start.y + direction.y,
                        start.z + direction.z);
    btCollisionWorld::ClosestRayResultCallback ray(from, to);

    world->dynamicsWorld->rayTest(from, to, ray);
    if (ray.hasHit()) {
        hit = glm::vec3(ray.m_hitPointWorld.x(), ray.m_hitPointWorld.y(),
                        ray.m_hitPointWorld.z());
        normal =
                glm::vec3(ray.m_hitNormalWorld.x(), ray.m_hitNormalWorld.y(),
                          ray.m_hitNormalWorld.z());
        if (object) {
            *object = static_cast<GameObject*>(
                        ray.m_collisionObject->getUserPointer());
        }
        return true;
    }
    return false;
}

bool RWGame::saveGame(const std::string& savename) {
    // As the game says at the first hideout: "this will advance time six
    // hours".
    world->offsetGameTime(6 * 60);
    const bool isSaved = SaveGame::writeGame(state, savename);
    if (isSaved) {
        log.info("Game", "Saved " + savename);
    } else {
        world->offsetGameTime(-6 * 60);
        log.error("Game", "Could not save " + savename);
    }
    return isSaved;
}

void RWGame::loadGame(const std::string& savename) {
    log.info("Game", "Loading game " + savename);

    // The menu has a new world behind it already. Another one takes time,
    // and for a moment the memory of two.
    if (vm) {
        newGame();
    }
    startScript("data/main.scm");

    if (!SaveGame::loadGame(state, savename)) {
        log.error("Game", "Failed to load game " + savename);
        // Half of it may be there: start a new game instead.
        newGame();
        startScript("data/main.scm");
        vm->startThread(0);
        return;
    }
    log.info("Game",
             "Loaded: " + std::to_string(vm->getThreads().size()) +
                 " script threads, " +
                 std::to_string(world->pickupPool.objects.size()) +
                 " pickups, " +
                 std::to_string(world->vehiclePool.objects.size()) +
                 " cars, " + std::to_string(world->garages.size()) +
                 " garages, " + std::to_string(state.radarBlips.size()) +
                 " blips");

    // RW_RESAVE=path: write it again at once. The two files must be the same,
    // but for the time in the first 0xC0 bytes and the checksum at the end.
    if (const char* again = std::getenv("RW_RESAVE")) {
        SaveGame::writeGame(state, again);
    }
    if (state.currentSplash.empty()) {
        state.currentSplash = "splash1";
    }
    data.loadSplash(std::string(state.currentSplash));

    if (auto play = AutoPlay::get()) {
        play->skipIntro();
    }

    auto audioCityPath = data.index.findFilePath("audio/City.wav");
    world->sound.playBackground(audioCityPath.string());
}

void RWGame::startScript(const std::string& name) {
    script = data.loadSCM(name);
    if (script) {
        vm = std::make_unique<ScriptMachine>(&state, script, &opcodes);
        state.script = vm.get();
    } else {
        log.error("Game", "Failed to load SCM: " + name);
    }
}

// Modifiers for GTA3 we try to recreate
#define RW_GAME_VERSION 1100
#define RW_GAME_GTA3_GERMAN 0
#define RW_GAME_GTA3_ANNIVERSARY 0

void RWGame::handleCheatInput(char symbol) {
    cheatInputWindow = cheatInputWindow.substr(1) + symbol;

    // Helper to check for cheats
    auto checkForCheat = [this](const std::string& cheat,
                                std::function<void()> action) {
        RW_CHECK(cheatInputWindow.length() >= cheat.length(), "Cheat too long");
        size_t offset = cheatInputWindow.length() - cheat.length();
        if (cheat == cheatInputWindow.substr(offset)) {
            log.info("Game", "Cheat triggered: '" + cheat + "'");
            if (action) {
                action();
            }
        }
    };

    // Player related cheats
    {
        auto player = getWorld()->getPlayer()->getCharacter();

#ifdef RW_GAME_GTA3_GERMAN  // Germans got their own cheat
        std::string health_cheat = "GESUNDHEIT";
#else
        std::string health_cheat = "HEALTH";
#endif
        checkForCheat(health_cheat, [&] {
            player->getCurrentState().health = 100.f;
            state.showHelpMessage("CHEAT3"); // III / VC: Inputting health cheat.
        });

#if RW_GAME_VERSION >= 1100  // Changed cheat name in version 1.1
        std::string armor_cheat = "TORTOISE";
#else
        std::string armor_cheat = "TURTOISE";
#endif
        checkForCheat(armor_cheat, [&] {
            player->getCurrentState().armour = 100.f;
            state.showHelpMessage("CHEAT4"); // III / VC: Inputting armor cheat.
        });

        checkForCheat("GUNSGUNSGUNS", [&] {
            static constexpr std::array<int, 11> ammo = {{
                1,  //baseball bat
                100,//pistol
                100,//uzi
                20, //shotgun
                5,  //grenade
                5,  //molotov
                5,  //rocket launcher
                20, //flamethrower
                200,//ak47
                200,//m16
                5   //sniper rifle
            }};
            for (auto i = 0u; i < ammo.size(); i++)
                player->addToInventory(static_cast<int>(i+1),ammo[i]);
            state.showHelpMessage("CHEAT2"); // III / VC: Inputting weapon cheats.
        });

        checkForCheat("IFIWEREARICHMAN", [&] {
            state.playerInfo.money += 250000;
            state.showHelpMessage("CHEAT6"); // III: Inputting money cheat.
        });

        checkForCheat("MOREPOLICEPLEASE", [&] {
            // @todo raise to next wanted level
            state.showHelpMessage("CHEAT5"); // III / VC: Inputting wanted level cheats.
        });

        checkForCheat("NOPOLICEPLEASE", [&] {
            // @todo lower to next lower wanted level
            state.showHelpMessage("CHEAT5"); // III / VC: Inputting wanted level cheats.
        });
    }

    // Misc cheats.
    {
        checkForCheat("BANGBANGBANG", [&] {
            // @todo Explode nearby vehicles
            // @todo What radius?
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("GIVEUSATANK", [&] {
// The iPod / Android version of the game (10th year anniversary) spawns random
// (?) vehicles instead of always rhino
#if RW_GAME_GTA3_ANNIVERSARY != 0
         uint16_t vehicleModel = 110;  // @todo Which cars are spawned?!
#else
         uint16_t vehicleModel = 122;
#endif
            const auto ch = getWorld()->getPlayer()->getCharacter();// @todo Change spawn place to be more like in original game
            const auto playerRot = ch->getRotation();
            const auto spawnPos = ch->getPosition() + playerRot * glm::vec3(0.f, 3.f, 0.f);
            const auto spawnRot = glm::quat(
                    glm::vec3(0.f, 0.f, glm::roll(playerRot) + glm::half_pi<float>()));
            getWorld()->createVehicle(vehicleModel, spawnPos, spawnRot);
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("CORNERSLIKEMAD", [&] {
            // @todo Weird car handling
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("ANICESETOFWHEELS", [&] {
            // @todo Hide car bodies
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("CHITTYCHITTYBB", [&] {
            // @todo Cars can fly
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("NASTYLIMBCHEAT", [&] {
            // @todo Makes it possible to shoot limbs off, iirc?
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("ILIKEDRESSINGUP", [&] {
            // @todo Which skins will be chosen?
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });
    }

    // Pedestrian cheats
    {
        checkForCheat("WEAPONSFORALL", [&] {
            // @todo Give all pedestrians weapons.. this is also saved in the
            // savegame?!
            // @todo Which weapons do they get?
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("NOBODYLIKESME", [&] {
            // @todo Set all pedestrians hostile towards player.. this is also
            // saved in the savegame?!
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("ITSALLGOINGMAAAD", [&] {
            // @todo Set all pedestrians to fighting each other.. this is also
            // saved in the savegame?!
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        // Game speed cheats

        checkForCheat("TIMEFLIESWHENYOU", [&] {
            // @todo Set fast gamespeed
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });

        checkForCheat("BOOOOORING", [&] {
            // @todo Set slow gamespeed
            state.showHelpMessage("CHEAT1"); // III / VC: Inputting most cheats.
        });
    }

    // Weather cheats
    {
        checkForCheat("ILIKESCOTLAND", [&] {
            // @todo Set weather to cloudy
            state.showHelpMessage("CHEAT7"); // III / VC: Inputting weather cheats.
        });

        checkForCheat("SKINCANCERFORME", [&] {
            // @todo Set sunny / normal weather
            state.showHelpMessage("CHEAT7"); // III / VC: Inputting weather cheats.
        });

        checkForCheat("MADWEATHER", [&] {
            // @todo Set bad weather
            state.showHelpMessage("CHEAT7"); // III / VC: Inputting weather cheats.
        });

        checkForCheat("ILOVESCOTLAND", [&] {
            // @todo Set weather to rainy
            state.showHelpMessage("CHEAT7"); // III / VC: Inputting weather cheats.
        });

        checkForCheat("PEASOUP", [&] {
            // @todo Set weather to foggy
            state.showHelpMessage("CHEAT7"); // III / VC: Inputting weather cheats.
        });
    }
}

int RWGame::run() {
    namespace chrono = std::chrono;

    auto lastFrame = chrono::steady_clock::now();
    const float deltaTime = GAME_TIMESTEP;
    float accumulatedTime = 0.0f;
    float realTime = 0.0f;

    // Loop until we run out of states.
    bool running = true;
    while (stateManager.currentState() && running) {
        RW_PROFILE_FRAME_BOUNDARY();
        RW_PROFILE_SCOPE("Main Loop");

        running = updateInput();

        auto currentFrame = chrono::steady_clock::now();
        auto frameTime =
            chrono::duration<float>(currentFrame - lastFrame).count();
        lastFrame = currentFrame;
        const float frameTime0 = frameTime;
        // RW_FRAMETIME=seconds: every frame lasts this long for the world,
        // to run the game like a slow machine does, but at full speed.
        static const char* fixedTime = std::getenv("RW_FRAMETIME");
        if (fixedTime) frameTime = std::strtof(fixedTime, nullptr);
        // RW_FRAMES=number: stop after so many frames, to compare builds.
        static const char* frames = std::getenv("RW_FRAMES");
        static long frameCount = 0;
        if (frames && ++frameCount > std::strtol(frames, nullptr, 10)) break;

        if (!world->isPaused()) {
            // Clamp frameTime, so we won't freeze completely. Before the sum:
            // else the world catches up on every second of a long load, with
            // no picture until it is done, and never on a slow machine.
            realTime += std::min(frameTime, 1.f);
            if (frameTime > 0.1f) {
                frameTime = 0.1f;
            }
            accumulatedTime += frameTime;

            accumulatedTime = tickWorld(deltaTime, accumulatedTime, realTime);
        }

        RW_SPLIT_START();
#ifdef RW_NO_GL
        // The second core draws the world while this one ticks: the picture
        // is the world of one tick ago, with the HUD of now. RW_AHEAD=0: tick,
        // then draw on both cores. RW_AHEAD=ab: by turns, to compare them.
        // RW_COMPARE=1: soft::compareWay by turns, for a test in the renderer.
        static const bool compareSoft = std::getenv("RW_COMPARE") != nullptr;
        if (compareSoft) soft::compareWay = gCompare.next(log, frameTime0);
        static const char* ahead = std::getenv("RW_AHEAD");
        static const bool compare = ahead && ahead[0] == 'a';
        const bool drawAhead =
            compare ? gCompare.next(log, frameTime0) : !(ahead && ahead[0] == '0');
        auto& queued = getRenderer().softRenderer;
        if (drawAhead) {
            queueWorld(1);  // while the second core still draws the last one
            RW_SPLIT(Render);
            queued->finish();
            RW_SPLIT(Wait);
            renderOverlay();
        } else
#endif
        {
            render(1, frameTime);
        }
#ifdef RW_NO_GL
        if (auto& soft = getRenderer().softRenderer) {
            // What is left of Render is mostly the vertices.
            soft->raster().flush();
            gSplit.listMs += static_cast<float>(soft->stats.listUs) * 1e-3f;
            gSplit.pixelMs +=
                static_cast<float>(soft->raster().stats.flushUs) * 1e-3f;
        }
#endif
        RW_SPLIT(Render);

#ifdef RW_NO_GL
        if (auto& soft = getRenderer().softRenderer) {
            auto& raster = soft->raster();
            getWindow().present(raster.colour(), raster.width(), raster.height());
            // RW_SHOTS=dir: the frame as a PPM every 2 seconds (with
            // RW_FRAMETIME: every 20 frames, to compare builds), to look at
            // menus and the HUD without a person at the window.
            static const char* shots = std::getenv("RW_SHOTS");
            static auto lastShot = chrono::steady_clock::now();
            static int shot = 0;
            static unsigned shotFrames = 0;
            if (shots && (std::getenv("RW_FRAMETIME")
                              ? ++shotFrames % 20 == 0
                              : currentFrame - lastShot > chrono::seconds(2))) {
                lastShot = currentFrame;
                char path[512];
                std::snprintf(path, sizeof(path), "%s/shot%03d.ppm", shots, shot++);
                if (FILE* f = std::fopen(path, "wb")) {
                    std::fprintf(f, "P6\n%d %d\n255\n", raster.width(), raster.height());
                    const uint16_t* px = raster.colour();
                    for (int i = 0; i < raster.width() * raster.height(); ++i) {
                        const uint16_t c = px[i];
                        const unsigned char rgb[3] = {
                            static_cast<unsigned char>((c >> 11) << 3),
                            static_cast<unsigned char>(((c >> 5) & 63) << 2),
                            static_cast<unsigned char>((c & 31) << 3)};
                        std::fwrite(rgb, 1, 3, f);
                    }
                    std::fclose(f);
                }
            }
        }
#endif
        getWindow().swap();
        RW_SPLIT(Present);
#ifdef RW_NO_GL
        gSplit.frame(log,
                     chrono::duration<float>(chrono::steady_clock::now() -
                                             currentFrame).count(),
                     getRenderer().softRenderer
                         ? static_cast<unsigned>(getRenderer()
                                   .softRenderer->raster().stats.triangles)
                         : 0);
#endif

        // Make sure the topmost state is the correct state
        stateManager.updateStack();

#ifdef RW_NO_GL
        if (drawAhead && stateManager.currentState()) {
            RW_SPLIT_START();
            // At the first frame, or when something it needs has gone.
            if (!queued->queued()) queueWorld(1);
            queued->start();
            RW_SPLIT(Render);
        }
#endif
    }
#ifdef RW_NO_GL
    if (auto& soft = getRenderer().softRenderer) soft->finish();
#endif

    stateManager.clear();

    return 0;
}

float RWGame::tickWorld(const float deltaTime, float accumulatedTime,
                        float& realTime) {
    RW_PROFILE_SCOPEC(__func__, MP_GREEN);
    int steps = 0;
    while (accumulatedTime >= deltaTime) {
        accumulatedTime -= deltaTime;
        ++steps;
    }
    if (steps == 0) {
        return accumulatedTime;
    }

    float logicTime = static_cast<float>(steps) * deltaTime;
    if (state.currentCutscene && state.cutsceneStartTime >= 0.f) {
        // At a few frames a second a scene in steps of at most 0.1 s would
        // take twice as long as its sound.
        steps = 1;
        logicTime = realTime;
        static const bool fixedTime = std::getenv("RW_FRAMETIME") != nullptr;
        const float music =
            fixedTime ? -1.f : world->sound.musicTime(world->cutsceneAudio);
        if (music >= 0.f) {
            const float scene = world->getGameTime() - state.cutsceneStartTime;
            const float off = music - (scene + logicTime);
            logicTime += std::abs(off) > 0.25f ? off : off * 0.1f;
        }
        logicTime = std::clamp(logicTime, 0.f, 1.f);
    }
    realTime = 0.f;
    logicTime *= world->state->basic.timeScale;

    if (stateManager.currentState()) {
        RW_SPLIT_START();
        if (world->streamer) {
            RW_PROFILE_SCOPEC("streamer", MP_DARKORANGE1);
            // Around the player when there is one, so the ground is there
            // before the first physics step; else, and in a cutscene (its
            // camera is far from the player), around the camera.
            glm::vec3 focus = currentCam.position;
            auto player = world->getPlayer();
            if (world->state->currentCutscene) player = nullptr;
            if (player) {
                if (auto character = player->getCharacter()) {
                    focus = character->getPosition();
                }
            }
            world->streamer->update(focus);

            static float statsTime = 0.f;
            statsTime += logicTime;
            if (statsTime >= 5.f) {
                statsTime = 0.f;
                const auto& s = world->streamer->getStats();
                log.info("Streamer",
                         "resident " + std::to_string(s.resident) + "/" +
                             std::to_string(s.registered) + " models " +
                             std::to_string(s.modelsLoaded) + " slots " +
                             std::to_string(s.slotsLoaded) + " pending " +
                             std::to_string(s.pendingLoads) + " loads " +
                             std::to_string(s.modelLoadsTotal) + " unloads " +
                             std::to_string(s.modelUnloadsTotal) +
                             " texels " +
                             std::to_string(TextureData::cpuBytesTotal() >> 10) +
                             "K vertices " +
                             std::to_string(DrawBuffer::SoftMesh::total() >> 10) +
                             "K");
                if (std::getenv("RW_SLOTDUMP")) {
                    std::vector<std::pair<std::size_t, std::string>> v;
                    for (const auto& kv : data.textureSlots) {
                        std::size_t n = 0, pal = 0, rgba = 0;
                        for (const auto& t : kv.second) {
                            const auto& c = t.second->cpu;
                            n += c.indices.size() + (c.palette.size() + c.pixels.size()) * 4;
                            pal += c.palette.size() * 4; rgba += c.pixels.size() * 4;
                        }
                        v.emplace_back(n, kv.first + " (" + std::to_string(kv.second.size()) + " tex, pal " + std::to_string(pal >> 10) + "K rgba " + std::to_string(rgba >> 10) + "K)");
                    }
                    std::sort(v.rbegin(), v.rend());
                    for (std::size_t i = 0; i < v.size() && i < 20; ++i)
                        std::fprintf(stderr, "SLOT %6zuK %s\n", v[i].first >> 10, v[i].second.c_str());
                    std::fprintf(stderr, "SLOTS %zu\n", v.size());
                }
            }
        }

        RW_SPLIT(Stream);
        {
            RW_PROFILE_SCOPEC("stepSimulation", MP_DARKORANGE1);
            ++world->physicsFrame;
            world->eye = currentCam.position;
            for (int i = 0; i < steps; ++i) {
                world->firstStepOfFrame = i == 0;
                world->lastStepOfFrame = i + 1 == steps;
                world->dynamicsWorld->stepSimulation(
                        deltaTime * world->state->basic.timeScale,
                        kMaxPhysicsSubSteps, deltaTime);
            }
        }

        RW_SPLIT(Physics);

        stateManager.tick(logicTime);
        RW_SPLIT(State);

        tick(logicTime);
        RW_SPLIT(Objects);
#ifdef RW_NO_GL
        gSplit.ticks += steps;
#endif

        getState()->swapInputState();
        if (auto autoPlay = AutoPlay::get()) {
            autoPlay->tick(*world);
        }
    }
    return accumulatedTime;
}

bool RWGame::updateInput() {
    RW_PROFILE_SCOPE(__func__);
    SDL_Event event;
    auto autoPlay = AutoPlay::get();
    while (SDL_PollEvent(&event) || (autoPlay && autoPlay->poll(event))) {
        if (imgui.processEvent(event)) {
            continue;
        }
        switch (event.type) {
            case SDL_QUIT:
                return false;

            case SDL_WINDOWEVENT:
                switch (event.window.event) {
                    case SDL_WINDOWEVENT_FOCUS_GAINED:
                        inFocus = true;
                        break;

                    case SDL_WINDOWEVENT_FOCUS_LOST:
                        inFocus = false;
                        break;
                }
                break;

            case SDL_KEYDOWN:
                globalKeyEvent(event);
                break;

            case SDL_MOUSEMOTION:
                event.motion.xrel *= MOUSE_SENSITIVITY_SCALE;
                event.motion.yrel *= MOUSE_SENSITIVITY_SCALE;
                break;
        }

        GameInput::updateGameInputState(&getState()->input[0], event);

        if (stateManager.currentState()) {
            RW_PROFILE_SCOPE("State");
            stateManager.currentState()->handleEvent(event);
        }
    }
    return true;
}

void RWGame::tick(float dt) {
    RW_PROFILE_SCOPE(__func__);
    State* currState = stateManager.states.back().get();

    static float clockAccumulator = 0.f;
    static float scriptTimerAccumulator = 0.f;
    static ScriptInt beepTime = std::numeric_limits<ScriptInt>::max();
    if (currState->shouldWorldUpdate()) {
        world->chase.update(dt);

        // Clear out any per-tick state.
        world->clearTickData();

        state.gameTime += dt;

        clockAccumulator += dt;
        while (clockAccumulator >= 1.f) {
            state.basic.gameMinute++;
            while (state.basic.gameMinute >= 60) {
                state.basic.gameMinute = 0;
                state.basic.gameHour++;
                while (state.basic.gameHour >= 24) {
                    state.basic.gameHour = 0;
                }
            }
            clockAccumulator -= 1.f;
        }

        constexpr float timerClockRate = 1.f / 30.f;

        if (state.scriptTimerVariable && !state.scriptTimerPaused) {
            scriptTimerAccumulator += dt;
            while (scriptTimerAccumulator >= timerClockRate) {
                // Original game uses milliseconds
                (*state.scriptTimerVariable) -= timerClockRate * 1000;

                //                                11 seconds
                if (*state.scriptTimerVariable <= 11000 &&
                    beepTime - *state.scriptTimerVariable >= 1000) {
                    beepTime = *state.scriptTimerVariable;

                    // @todo beep
                }

                if (*state.scriptTimerVariable <= 0) {
                    (*state.scriptTimerVariable) = 0;
                    state.scriptTimerVariable = nullptr;
                }

                scriptTimerAccumulator -= timerClockRate;
            }
        }

        tickObjects(dt);

        state.text.tick(dt);

        if (vm) {
            try {
                vm->execute(dt);
                if (state.isSaveRequested) {
                    stateManager.enter<SaveMenuState>(this);
                }
            } catch (SCMException& ex) {
                std::cerr << ex.what() << '\n';
                log.error("Script", ex.what());
                throw;
            }
        }

        /// @todo this doesn't make sense as the condition
        if (state.playerObject) {
            currentCam.frustum.update(currentCam.frustum.projection() *
                                      currentCam.getView());
            // Use the current camera position to spawn pedestrians.
            world->cleanupTraffic(currentCam);
            // Only create new traffic outside cutscenes
            if (!state.currentCutscene) {
                world->createTraffic(currentCam);
            }
        }
    }
}

void RWGame::tickObjects(float dt) const {
    RW_PROFILE_SCOPEC(__func__, MP_MAGENTA1);
    world->updateEffects();

    {
        RW_PROFILE_SCOPEC("allObjects", MP_HOTPINK1);
        RW_PROFILE_COUNTER_SET("tickObjects/dynamicObjects", world->dynamicObjects.size());
        // An InstanceObject's tick() does nothing. A tick can add objects (a
        // shot adds a projectile): they get their first tick next time.
        auto& objects = world->dynamicObjects;
        const std::size_t count = objects.size();
        for (std::size_t i = 0; i < count && i < objects.size(); ++i) {
            objects[i]->tick(dt);
        }
    }

    {
        RW_PROFILE_SCOPEC("garages", MP_HOTPINK2);
        for (auto &g : world->garages) {
            g->tick(dt);
        }
    }

    {
        RW_PROFILE_SCOPEC("payphones", MP_HOTPINK3);
        for (auto &p : world->payphones) {
            p->tick(dt);
        }
    }

    world->destroyQueuedObjects();
}

void RWGame::render(float alpha, float time) {
    RW_PROFILE_SCOPEC(__func__, MP_CORNFLOWERBLUE);
    RW_UNUSED(time);

    queueWorld(alpha);
    if (auto& soft = renderer.softRenderer) {
        soft->finish();
        if (soft->queued()) soft->finish();  // that was the one before
#ifndef RW_NO_GL
        renderer.presentSoft();
#endif
    }
    renderOverlay();
}

void RWGame::queueWorld(float alpha) {
    lastDraws = getRenderer().getRenderer().getDrawCount();

    getRenderer().getRenderer().swap();

    // Update the camera
    if (!stateManager.states.empty()) {
        currentCam = stateManager.states.back()->getCamera(alpha);
    }

    glm::ivec2 windowSize = getWindow().getSize();
    renderer.setViewport(windowSize.x, windowSize.y);

    viewCam = currentCam;

    viewCam.frustum.aspectRatio =
        windowSize.x / static_cast<float>(windowSize.y);

    if (state.isCinematic) {
        viewCam.frustum.fov *= viewCam.frustum.aspectRatio;
    }

    world->sound.updateListenerTransform(viewCam);

    glEnable(GL_DEPTH_TEST);
    glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);

    renderer.getRenderer().pushDebugGroup("World");

    renderer.queueWorld(world.get(), viewCam, alpha);

    renderer.getRenderer().popDebugGroup();
}

void RWGame::renderOverlay() {
    imgui.startFrame();

    renderer.renderOverlay(world.get());

    renderDebugView();

    if (!world->isPaused()) hudDrawer.drawOnScreenText(world.get(), renderer);

    if (stateManager.currentState()) {
        RW_PROFILE_SCOPE("state");
        stateManager.draw(renderer);
    }

    imgui.endFrame(viewCam);
}

void RWGame::renderDebugView() {
    RW_PROFILE_SCOPE(__func__);
    switch (debugview_) {
        case DebugViewMode::Physics:
            world->dynamicsWorld->debugDrawWorld();
            debug.flush(renderer);
            break;
        case DebugViewMode::Navigation:
            renderDebugPaths();
            break;
        default:
            break;
    }
}

void RWGame::renderDebugPaths() {
    btVector3 roadColour(1.f, 0.f, 0.f);
    btVector3 pedColour(0.f, 0.f, 1.f);

    for (const auto& n : world->aigraph.nodes) {
        btVector3 p(n->position.x, n->position.y, n->position.z);
        auto& col = n->type == ai::NodeType::Pedestrian ? pedColour : roadColour;
        debug.drawLine(p - btVector3(0.f, 0.f, 1.f),
                       p + btVector3(0.f, 0.f, 1.f), col);
        debug.drawLine(p - btVector3(1.f, 0.f, 0.f),
                       p + btVector3(1.f, 0.f, 0.f), col);
        debug.drawLine(p - btVector3(0.f, 1.f, 0.f),
                       p + btVector3(0.f, 1.f, 0.f), col);

        for (const auto& c : n->connections) {
            btVector3 f(c->position.x, c->position.y, c->position.z);
            debug.drawLine(p, f, col);
        }
    }

    // Draw Garage bounds
    for (const auto& garage : world->garages) {
        btVector3 minColor(1.f, 0.f, 0.f);
        btVector3 maxColor(0.f, 1.f, 0.f);
        btVector3 min(garage->min.x, garage->min.y, garage->min.z);
        btVector3 max(garage->max.x, garage->max.y, garage->max.z);
        debug.drawLine(min, min + btVector3(0.5f, 0.f, 0.f), minColor);
        debug.drawLine(min, min + btVector3(0.f, 0.5f, 0.f), minColor);
        debug.drawLine(min, min + btVector3(0.f, 0.f, 0.5f), minColor);

        debug.drawLine(max, max - btVector3(0.5f, 0.f, 0.f), maxColor);
        debug.drawLine(max, max - btVector3(0.f, 0.5f, 0.f), maxColor);
        debug.drawLine(max, max - btVector3(0.f, 0.f, 0.5f), maxColor);
    }

    // Draw vehicle generators
    for (const auto& generator : state.vehicleGenerators) {
        btVector3 color(1.f, 0.f, 0.f);
        btVector3 position(generator.position.x, generator.position.y,
                           generator.position.z);
        float heading = glm::radians(generator.heading);
        auto back =
            btVector3(0.f, -1.f, 0.f).rotate(btVector3(0.f, 0.f, 1.f), heading);
        auto right = btVector3(0.15f, -0.15f, 0.f)
                         .rotate(btVector3(0.f, 0.f, 1.f), heading);
        auto left = btVector3(-0.15f, -0.15f, 0.f)
                        .rotate(btVector3(0.f, 0.f, 1.f), heading);
        debug.drawLine(position, position + back, color);
        debug.drawLine(position, position + right, color);
        debug.drawLine(position, position + left, color);
    }

    // Draw the targetNode if a character is driving a vehicle
    for (auto& p : world->pedestrianPool.objects) {
        auto v = static_cast<CharacterObject*>(p.second.get());

        static const glm::vec3 color(1.f, 1.f, 0.f);

        if (auto vehicle = v->getCurrentVehicle(); vehicle)
        {
            if (v->controller->targetNode) {
                debug.drawLine(v->getPosition(), v->controller->targetNode->position, color);
            }

            auto [center, halfSize] = vehicle->obstacleCheckVolume();
            std::array<glm::vec3, 8> corners { {
                    glm::vec3{- halfSize.x, - halfSize.y, - halfSize.z},
                    glm::vec3{+ halfSize.x, - halfSize.y, - halfSize.z},
                    glm::vec3{- halfSize.x, - halfSize.y, + halfSize.z},
                    glm::vec3{+ halfSize.x, - halfSize.y, + halfSize.z},
                    glm::vec3{- halfSize.x, + halfSize.y, - halfSize.z},
                    glm::vec3{+ halfSize.x, + halfSize.y, - halfSize.z},
                    glm::vec3{- halfSize.x, + halfSize.y, + halfSize.z},
                    glm::vec3{+ halfSize.x, + halfSize.y, + halfSize.z},
                }
            };
            const auto iRotation = (vehicle->getRotation());
            const auto rCenter = iRotation * center;
            std::transform(corners.begin(), corners.end(), corners.begin(),
                           [&](const auto& p) -> glm::vec3 {
                               return vehicle->getPosition() + rCenter + iRotation * p;
                           });

            static const glm::vec3 color2(1.f, 0.f, 0.f);
            debug.drawLine(corners[0], corners[1], color2);
            debug.drawLine(corners[0], corners[2], color2);
            debug.drawLine(corners[3], corners[1], color2);
            debug.drawLine(corners[3], corners[2], color2);

            debug.drawLine(corners[0], corners[4], color2);
            debug.drawLine(corners[1], corners[5], color2);
            debug.drawLine(corners[2], corners[6], color2);
            debug.drawLine(corners[3], corners[7], color2);

            debug.drawLine(corners[4], corners[5], color2);
            debug.drawLine(corners[4], corners[6], color2);
            debug.drawLine(corners[7], corners[5], color2);
            debug.drawLine(corners[7], corners[6], color2);
        }
    }

    debug.flush(renderer);
}

void RWGame::globalKeyEvent(const SDL_Event& event) {
    const auto toggle_debug = [&](DebugViewMode m) {
        debugview_ = debugview_ == m ? DebugViewMode::Disabled : m;
    };

    switch (event.key.keysym.sym) {
        case SDLK_LEFTBRACKET:
            world->offsetGameTime(-30);
            break;
        case SDLK_RIGHTBRACKET:
            world->offsetGameTime(30);
            break;
        case SDLK_9:
            world->state->basic.timeScale *= 0.5f;
            break;
        case SDLK_0:
            world->state->basic.timeScale *= 2.0f;
            break;
        case SDLK_F1:
            toggle_debug(DebugViewMode::General);
            break;
        case SDLK_F2:
            toggle_debug(DebugViewMode::Navigation);
            break;
        case SDLK_F3:
            toggle_debug(DebugViewMode::Physics);
            break;
        case SDLK_F4:
            toggle_debug(DebugViewMode::Objects);
            break;
        default:
            break;
    }

    std::string keyName = SDL_GetKeyName(event.key.keysym.sym);
    if (getWorld()->getPlayer() && keyName.length() == 1) {
        char symbol = keyName[0];
        handleCheatInput(symbol);
    }
}
