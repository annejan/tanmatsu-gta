#include <cstdio>
#include <cstdlib>
#include <gl/gl_core_3_3.h>
#include <algorithm>
#include <vector>
#include <render/GameRenderer.hpp>
#include <render/OpenGLRenderer.hpp>
#include <render/SoftRenderer.hpp>
#include "BenchmarkState.hpp"
#include <engine/GameState.hpp>
#include "RWGame.hpp"

#include <glm/gtc/quaternion.hpp>

#include <fstream>
#include <iostream>

BenchmarkState::BenchmarkState(RWGame* game, const std::string& benchfile)
    : State(game), benchfile(benchfile) {
}

void BenchmarkState::enter() {
    getWindow().hideCursor();

    std::ifstream benchstream(benchfile);

    unsigned int clockHour;
    unsigned int clockMinute;
    benchstream >> clockHour;
    benchstream.seekg(1, std::ios_base::cur);
    benchstream >> clockMinute;

    game->getWorld()->state->basic.gameHour = clockHour;
    game->getWorld()->state->basic.gameMinute = clockMinute;

    float time = 0.f;
    glm::vec3 tmpPos{};
    while (benchstream) {
        TrackPoint point;
        benchstream >> point.time;
        if (!benchstream) break;
        benchstream >> point.position.x;
        if (!benchstream) break;
        benchstream >> point.position.y;
        if (!benchstream) break;
        benchstream >> point.position.z;
        if (!benchstream) break;
        benchstream >> point.angle.x;
        if (!benchstream) break;
        benchstream >> point.angle.y;
        if (!benchstream) break;
        benchstream >> point.angle.z;
        if (!benchstream) break;
        benchstream >> point.angle.w;
        if (!benchstream) break;
        if (track.empty()) {
            tmpPos = point.position;
        }
        float pointDist = glm::distance(tmpPos, point.position);
        tmpPos = point.position;
        point.time = time + pointDist / 50.f;
        time = point.time;
        duration = std::max(duration, point.time);
        track.push_back(point);
    }

    std::cout << "Loaded " << track.size() << " points" << '\n';
}

void BenchmarkState::exit() {
    auto pct = [](std::vector<size_t> v, double q) { std::sort(v.begin(), v.end()); return v.empty() ? 0 : v[size_t(q * (v.size() - 1))]; };
    std::cout << "TRIS p50 " << pct(statTris, .5) << " p90 " << pct(statTris, .9) << " max " << pct(statTris, 1) << "  DRAWS p50 " << pct(statDraws, .5) << " p90 " << pct(statDraws, .9) << " max " << pct(statDraws, 1) << "  OBJTRIS p50 " << pct(statObj, .5) << " p90 " << pct(statObj, .9) << "\n";
    std::cout << "Results =============\n"
              << "Benchmark: " << benchfile << "\n"
              << "Frames: " << frameCounter << "\n"
              << "Duration: " << duration << " seconds\n"
              << "Avg frametime: " << std::setprecision(3)
              << (duration / frameCounter) << " (" << (frameCounter / duration)
              << " fps)" << '\n';
}

void BenchmarkState::tick(float dt) {
    if (!track.empty()) {
        TrackPoint& a = track.front();
        TrackPoint& b = track.back();
        for (TrackPoint& p : track) {
            if (benchmarkTime < p.time) {
                b = p;
                break;
            }
            a = p;
        }
        if (benchmarkTime > duration) {
            done();
        }
        if (b.time != a.time) {
            float alpha = (benchmarkTime - a.time) / (b.time - a.time);
            trackCam.position = glm::mix(a.position, b.position, alpha);
            trackCam.rotation = glm::slerp(a.angle, b.angle, alpha);
        }
        benchmarkTime += dt;
    }
}

static void dumpFramebuffer(const std::string& path, GameRenderer& r) {
#ifdef RW_NO_GL
    // The software frame itself.
    if (!r.softRenderer) return;
    auto& raster = r.softRenderer->raster();
    FILE* sf = std::fopen(path.c_str(), "wb");
    if (!sf) return;
    std::fprintf(sf, "P6\n%d %d\n255\n", raster.width(), raster.height());
    const uint16_t* c = raster.colour();
    for (int i = 0; i < raster.width() * raster.height(); ++i) {
        const unsigned char rgb[3] = {
            static_cast<unsigned char>(((c[i] >> 11) & 0x1F) * 255 / 31),
            static_cast<unsigned char>(((c[i] >> 5) & 0x3F) * 255 / 63),
            static_cast<unsigned char>((c[i] & 0x1F) * 255 / 31)};
        std::fwrite(rgb, 1, 3, sf);
    }
    std::fclose(sf);
    return;
#else
    (void)r;
#endif
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    std::vector<unsigned char> px(size_t(vp[2]) * vp[3] * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(vp[0], vp[1], vp[2], vp[3], GL_RGB, GL_UNSIGNED_BYTE, px.data());
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", vp[2], vp[3]);
    for (int y = vp[3] - 1; y >= 0; --y)
        std::fwrite(px.data() + size_t(y) * vp[2] * 3, 1, size_t(vp[2]) * 3, f);
    std::fclose(f);
}

void BenchmarkState::draw(GameRenderer& r) {
    frameCounter++;
    statTris.push_back(g_statTris); statDraws.push_back(g_statDraws); statObj.push_back(g_statObjTris); g_statObjTris = 0;
    g_statTris = 0; g_statDraws = 0;
    State::draw(r);
    // RW_DUMP=dir: screenshots at 3, 8, 13, 18 and 23 s of the flight.
    if (const char* dir = std::getenv("RW_DUMP")) {
        static int next = 0;
        static const float times[] = {3.f, 8.f, 13.f, 18.f, 23.f};
        if (next < 5 && benchmarkTime >= times[next]) {
            dumpFramebuffer(std::string(dir) + "/shot" + std::to_string(next) + ".ppm", r);
            next++;
        }
    }
}

void BenchmarkState::handleEvent(const SDL_Event& e) {
    State::handleEvent(e);
}

const ViewCamera& BenchmarkState::getCamera(float) {
    return trackCam;
}
