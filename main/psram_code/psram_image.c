// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Room in flash for the code that runs from PSRAM (psram_code.c). Filled
// after the link (fill_image.py), so in a file of its own: no code may see
// that it is empty here.
#include <stdint.h>

extern const uint8_t rw_psram_image[];
const uint8_t __attribute__((aligned(16))) rw_psram_image[RW_PSRAM_CODE_KB * 1024] = {0};
