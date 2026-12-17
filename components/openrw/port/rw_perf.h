// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifdef RW_PERF
/// Around a job that both cores run, on the core that starts it.
void rw_perf_begin();
void rw_perf_end(void (*job)(void*));
/// Runs the job, on each core.
void rw_perf_run(void (*job)(void*), void* arg);
#else
inline void rw_perf_begin() {}
inline void rw_perf_end(void (*)(void*)) {}
inline void rw_perf_run(void (*job)(void*), void* arg) { job(arg); }
#endif
