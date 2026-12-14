// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// OpenRW on the Tanmatsu: the game task.

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/// Shows a message, waits for a key and returns to the launcher.
typedef void (*rw_fatal_cb_t)(const char* message);

/// Runs rwgame's main() with the game data in `gamedir` on a task of its own,
/// and returns at once. When the game ends, the badge returns to the
/// launcher; on a fatal error `fatal` shows the message first.
void rw_tanmatsu_start(const char* gamedir, rw_fatal_cb_t fatal);

/// Leaves the game: stops sound and returns to the launcher. From any task.
void rw_tanmatsu_leave(void);

/// Called by the SDL layer for SDL_ShowSimpleMessageBox().
void rw_tanmatsu_fatal(const char* message);

#ifdef __cplusplus
}
#endif
