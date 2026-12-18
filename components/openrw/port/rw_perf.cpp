// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A measuring build (make PERF=1): what each core does in the jobs it draws
// with. Every 5 seconds each core logs, for every job (vertices, pixels):
// time, busy cycles and instructions, and from the chip's cache counters the
// lines it got from the L2 cache and from PSRAM or flash. Per core, because
// the other one may tick the world meanwhile.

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

constexpr int kLines = 6;
struct Phase {
    void (*job)(void*);
    uint32_t calls;
    int64_t us;
    uint64_t cycles, instructions;
    uint64_t lines[kLines];
};
// Only its own core touches a row.
Phase gPhase[2][8];
int64_t gLast[2];

const char* const kName[kLines] = {"L1 code", "L1 data", "written",
                                   "L2 code", "L2 data", "PSRAM written"};
const uint32_t kReg[2][kLines] = {
    {CACHE_L1_IBUS0_ACS_NXTLVL_RD_CNT_REG, CACHE_L1_DBUS0_ACS_NXTLVL_RD_CNT_REG,
     CACHE_L1_DBUS0_ACS_NXTLVL_WR_CNT_REG, CACHE_L2_IBUS0_ACS_NXTLVL_RD_CNT_REG,
     CACHE_L2_DBUS0_ACS_NXTLVL_RD_CNT_REG, CACHE_L2_DBUS0_ACS_NXTLVL_WR_CNT_REG},
    {CACHE_L1_IBUS1_ACS_NXTLVL_RD_CNT_REG, CACHE_L1_DBUS1_ACS_NXTLVL_RD_CNT_REG,
     CACHE_L1_DBUS1_ACS_NXTLVL_WR_CNT_REG, CACHE_L2_IBUS1_ACS_NXTLVL_RD_CNT_REG,
     CACHE_L2_DBUS1_ACS_NXTLVL_RD_CNT_REG, CACHE_L2_DBUS1_ACS_NXTLVL_WR_CNT_REG}};

Phase& phaseOf(int core, void (*job)(void*)) {
    for (Phase& p : gPhase[core]) {
        if (!p.job) p.job = job;
        if (p.job == job) return p;
    }
    return gPhase[core][7];
}

void report(int core) {
    for (Phase& p : gPhase[core]) {
        if (!p.calls) continue;
        ESP_LOGI("perf", "core %d job %p: %" PRIu32 " calls %" PRId64 " ms; kcycles %" PRIu32
                 " kinstructions %" PRIu32, core, reinterpret_cast<void*>(p.job), p.calls,
                 p.us / 1000, uint32_t(p.cycles / 1000), uint32_t(p.instructions / 1000));
        ESP_LOGI("perf", "core %d job %p: lines %s %" PRIu32 ", %s %" PRIu32 ", %s %" PRIu32
                 ", %s %" PRIu32 ", %s %" PRIu32 ", %s %" PRIu32, core,
                 reinterpret_cast<void*>(p.job),
                 kName[0], uint32_t(p.lines[0]), kName[1], uint32_t(p.lines[1]),
                 kName[2], uint32_t(p.lines[2]), kName[3], uint32_t(p.lines[3]),
                 kName[4], uint32_t(p.lines[4]), kName[5], uint32_t(p.lines[5]));
        void (*job)(void*) = p.job;
        p = {};
        p.job = job;
    }
}

}  // namespace

void rw_perf_start() {
    REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, 0xFF);
    REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, 0xFFFF);
}

void rw_perf_run(void (*job)(void*), void* arg) {
    const int core = esp_cpu_get_core_id();
    Phase& p = phaseOf(core, job);
    uint32_t before[kLines];
    for (int i = 0; i < kLines; ++i) before[i] = REG_READ(kReg[core][i]);
    const int64_t start = esp_timer_get_time();
    const uint32_t c0 = RV_READ_CSR(mcycle), i0 = RV_READ_CSR(minstret);
    job(arg);
    p.cycles += uint32_t(RV_READ_CSR(mcycle)) - c0;
    p.instructions += uint32_t(RV_READ_CSR(minstret)) - i0;
    const int64_t now = esp_timer_get_time();
    p.us += now - start;
    p.calls++;
    for (int i = 0; i < kLines; ++i) p.lines[i] += REG_READ(kReg[core][i]) - before[i];
    if (now - gLast[core] >= 5000000) {
        gLast[core] = now;
        report(core);
    }
}

#endif
