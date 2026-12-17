// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A measuring build (make PERF=1): what the two cores do while they draw.
// Every 5 seconds, for the vertices and for the pixels: time, and per core
// the busy cycles and instructions; and from the chip's cache counters the
// lines that came from the L2 cache and from PSRAM or flash.

#include "rw_perf.h"

#ifdef RW_PERF

#include <cinttypes>

#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "riscv/csr.h"
#include "soc/cache_reg.h"
#include "soc/soc.h"

namespace {

struct Core {
    uint64_t cycles, instructions;
};
struct Phase {
    void (*job)(void*);
    uint32_t calls;
    int64_t us;
    Core core[2];
    uint64_t cache[12];
};
Phase gPhase[2];
int64_t gLast = 0;

const char* const kName[12] = {"L1 code 0", "L1 code 1", "L1 data 0", "L1 data 1",
                               "written 0", "written 1", "L2 code 0", "L2 code 1",
                               "L2 data 0", "L2 data 1", "PSRAM written 0", "PSRAM written 1"};
const uint32_t kReg[12] = {
    CACHE_L1_IBUS0_ACS_NXTLVL_RD_CNT_REG, CACHE_L1_IBUS1_ACS_NXTLVL_RD_CNT_REG,
    CACHE_L1_DBUS0_ACS_NXTLVL_RD_CNT_REG, CACHE_L1_DBUS1_ACS_NXTLVL_RD_CNT_REG,
    CACHE_L1_DBUS0_ACS_NXTLVL_WR_CNT_REG, CACHE_L1_DBUS1_ACS_NXTLVL_WR_CNT_REG,
    CACHE_L2_IBUS0_ACS_NXTLVL_RD_CNT_REG, CACHE_L2_IBUS1_ACS_NXTLVL_RD_CNT_REG,
    CACHE_L2_DBUS0_ACS_NXTLVL_RD_CNT_REG, CACHE_L2_DBUS1_ACS_NXTLVL_RD_CNT_REG,
    CACHE_L2_DBUS0_ACS_NXTLVL_WR_CNT_REG, CACHE_L2_DBUS1_ACS_NXTLVL_WR_CNT_REG};

uint32_t gBefore[12];
int64_t gStart;

Phase& phaseOf(void (*job)(void*)) {
    for (Phase& p : gPhase) {
        if (!p.job) p.job = job;
        if (p.job == job) return p;
    }
    return gPhase[1];
}

}  // namespace

void rw_perf_begin() {
    if (!gLast) {
        REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, 0xFF);
        REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, 0xFFFF);
        gLast = esp_timer_get_time();
    }
    for (int i = 0; i < 12; ++i) gBefore[i] = REG_READ(kReg[i]);
    gStart = esp_timer_get_time();
}

void rw_perf_run(void (*job)(void*), void* arg) {
    Core& core = phaseOf(job).core[esp_cpu_get_core_id()];
    const uint32_t c0 = RV_READ_CSR(mcycle), i0 = RV_READ_CSR(minstret);
    job(arg);
    core.cycles += uint32_t(RV_READ_CSR(mcycle)) - c0;
    core.instructions += uint32_t(RV_READ_CSR(minstret)) - i0;
}

void rw_perf_end(void (*job)(void*)) {
    const int64_t now = esp_timer_get_time();
    Phase& p = phaseOf(job);
    p.calls++;
    p.us += now - gStart;
    for (int i = 0; i < 12; ++i) p.cache[i] += REG_READ(kReg[i]) - gBefore[i];
    if (now - gLast < 5000000) return;
    gLast = now;
    for (Phase& q : gPhase) {
        ESP_LOGI("perf", "phase %d (%p): %" PRIu32 " calls %" PRId64 " ms; kcycles %" PRIu32 " %" PRIu32
                 " kinstructions %" PRIu32 " %" PRIu32, int(&q - gPhase), reinterpret_cast<void*>(q.job), q.calls, q.us / 1000,
                 uint32_t(q.core[0].cycles / 1000), uint32_t(q.core[1].cycles / 1000),
                 uint32_t(q.core[0].instructions / 1000), uint32_t(q.core[1].instructions / 1000));
        for (int i = 0; i < 12; i += 4) {
            ESP_LOGI("perf", "phase %d: lines %s %" PRIu32 ", %s %" PRIu32 ", %s %" PRIu32 ", %s %" PRIu32,
                     int(&q - gPhase), kName[i], uint32_t(q.cache[i]), kName[i + 1],
                     uint32_t(q.cache[i + 1]), kName[i + 2], uint32_t(q.cache[i + 2]),
                     kName[i + 3], uint32_t(q.cache[i + 3]));
        }
        void (*job)(void*) = q.job;
        q = {};
        q.job = job;
    }
}

#endif
