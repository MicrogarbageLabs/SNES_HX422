/* sky_types.h -- the integer types of the sky module. On the SNES they come from hx422.h; the host check
 * (sky_check.c) builds the same module with SKY_HOST defined and standard types. */
#ifndef SKY_TYPES_H
#define SKY_TYPES_H

#ifdef SKY_HOST
#include <stdint.h>
typedef uint8_t  u8;
typedef uint16_t u16;
typedef int16_t  s16;
typedef int32_t  s32;
#define HX_WRAM                                /* (the SNES's placement; nothing on the host) */
#else
#include "hx422.h"
#endif

#endif /* SKY_TYPES_H */
