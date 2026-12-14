/*
  SDL_config.h for the Tanmatsu shim (components/fallout_port): ESP-IDF
  has a full C library, so SDL_stdinc.h may include its headers, as on a
  Unix desktop. Fallout CE relies on that (<string.h> through <SDL.h>).
  No SDL subsystem is built from these headers: port/sdl2_*.c implement
  what the game calls.
*/
#ifndef SDL_config_h_
#define SDL_config_h_

#include "SDL_platform.h"

#define HAVE_LIBC 1
#define STDC_HEADERS 1
#define HAVE_STDARG_H 1
#define HAVE_STDDEF_H 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STRINGS_H 1
#define HAVE_CTYPE_H 1
#define HAVE_MATH_H 1
#define HAVE_LIMITS_H 1
#define HAVE_MALLOC 1
#define HAVE_FLOAT_H 1

#endif /* SDL_config_h_ */
