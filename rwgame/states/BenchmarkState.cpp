#include <algorithm>
#include <vector>
#include <render/OpenGLRenderer.hpp>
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

void BenchmarkState::draw(GameRenderer& r) {
    frameCounter++;
    statTris.push_back(g_statTris); statDraws.push_back(g_statDraws); statObj.push_back(g_statObjTris); g_statObjTris = 0;
    g_statTris = 0; g_statDraws = 0;
    State::draw(r);
}

void BenchmarkState::handleEvent(const SDL_Event& e) {
    State::handleEvent(e);
}

const ViewCamera& BenchmarkState::getCamera(float) {
    return trackCam;
}
