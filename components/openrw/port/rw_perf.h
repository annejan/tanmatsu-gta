// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifdef RW_PERF
/// Switches the cache counters on.
void rw_perf_start();
/// Runs the job and counts what this core does in it.
void rw_perf_run(void (*job)(void*), void* arg);
#endif
