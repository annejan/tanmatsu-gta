#include "render/SoftCrew.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#ifndef RW_TANMATSU
#include <thread>
#endif

#include "render/SoftRasterizer.hpp"

namespace soft {

void (*Crew::perform)(Job, void*) = nullptr;

namespace {
void (*startSecond)(Crew::Job, void*) = nullptr;
void (*waitSecond)() = nullptr;

// The job that the leader offers. state: kOpen while it may be entered, the
// number of helpers inside in the low bits, above them a count of the offers,
// so a helper enters each only once.
constexpr uint32_t kInside = 0xFF, kOpen = 0x100, kOffer = 0x200;
std::atomic<uint32_t> state{0};
Crew::Job offered = nullptr;
void* offeredArg = nullptr;

std::atomic<bool> leading{false}, finished{false};
using Clock = std::chrono::steady_clock;
std::atomic<int64_t> helperIdleUs{0}, leaderWaitUs{0};
int64_t since(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
}
Crew::Job leaderJob = nullptr;
void* leaderArg = nullptr;

void perform(Crew::Job job, void* arg) {
    if (Crew::perform) {
        Crew::perform(job, arg);
    } else {
        job(arg);
    }
}

void pause() {
#ifndef RW_TANMATSU
    std::this_thread::yield();
#else
    __asm__ volatile("nop; nop; nop; nop; nop; nop; nop; nop");
#endif
}
}  // namespace

void Crew::install(void (*start)(Job, void*), void (*wait)()) {
    startSecond = start;
    waitSecond = wait;
    Rasterizer::parallel = run;
}

bool Crew::hasSecond() {
    return startSecond != nullptr;
}

void Crew::run(Job job, void* arg) {
    if (!leading.load(std::memory_order_relaxed)) {
        startSecond(job, arg);
        soft::perform(job, arg);
        waitSecond();
        return;
    }
    offered = job;
    offeredArg = arg;
    const uint32_t offer = (state.load(std::memory_order_relaxed) & ~(kInside | kOpen)) + kOffer;
    state.store(offer | kOpen, std::memory_order_release);
    soft::perform(job, arg);
    state.fetch_and(~kOpen, std::memory_order_relaxed);
    if (state.load(std::memory_order_acquire) & kInside) {
        const auto start = Clock::now();
        while (state.load(std::memory_order_acquire) & kInside) {
            pause();
        }
        leaderWaitUs.fetch_add(since(start), std::memory_order_relaxed);
    }
}

void Crew::takeIdle(float& helperMs, float& leaderMs) {
    helperMs = float(helperIdleUs.exchange(0)) * 1e-3f;
    leaderMs = float(leaderWaitUs.exchange(0)) * 1e-3f;
}

void Crew::lead(Job job, void* arg) {
    leaderJob = job;
    leaderArg = arg;
    finished.store(false, std::memory_order_relaxed);
    leading.store(true, std::memory_order_relaxed);
    startSecond(
        [](void*) {
            leaderJob(leaderArg);
            finished.store(true, std::memory_order_release);
        },
        nullptr);
}

void Crew::join() {
    uint32_t last = 0;
    const auto start = Clock::now();
    int64_t working = 0;
    while (!finished.load(std::memory_order_acquire)) {
        uint32_t s = state.load(std::memory_order_relaxed);
        if ((s & kOpen) && (s & ~(kInside | kOpen)) != last &&
            state.compare_exchange_strong(s, s + 1, std::memory_order_acquire)) {
            last = s & ~(kInside | kOpen);
            const auto jobStart = Clock::now();
            soft::perform(offered, offeredArg);
            working += since(jobStart);
            state.fetch_sub(1, std::memory_order_release);
        } else {
            pause();
        }
    }
    helperIdleUs.fetch_add(since(start) - working, std::memory_order_relaxed);
    waitSecond();
    leading.store(false, std::memory_order_relaxed);
}

}  // namespace soft
