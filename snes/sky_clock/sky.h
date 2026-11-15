/* sky.h -- the sun and the moon on the 65816 (snes/sky_clock/sky.c).
 *
 *   sky_init()            once, at start: copies the tables (sky_tables.h) into WRAM.
 *   sky_frame(yaw, pitch) once a frame, with the camera's yaw and pitch (1024ths, as the core has them).
 *
 * Each frame it advances the clock and sends, through the command block:
 *   op 5   the sun's azimuth and elevation (arg 0; x = az, z = el, 1024ths)   -- the lighting, as before
 *   op 6   the moon's azimuth and elevation                                    -- likewise
 *   op 12  the sun's screen position (x, z = y): arg bit 0 = hidden (then x, y are 0)
 *   op 13  the moon's screen position, arg bits 0-2 = the phase (0 new, 4 full), bit 3 = hidden
 * The screen positions are the core's integer projection (sky.c, body): the reference renderer's body_screen_tbl
 * (fpga/hx422_3d/ref/r3d_ref.c) computes the same numbers, bit for bit.
 *
 * Public domain (CC0). No warranty. */

#ifndef SKY_H
#define SKY_H

#include "sky_types.h"

void sky_init(void);
void sky_frame(u16 yaw, u16 pitch);

/* the test's sweep (sky_check.c and the sky_clock ROM run the same one): the camera's yaw and pitch for frame f */
u16 sky_test_yaw(u16 f);
u16 sky_test_pitch(u16 f);

#endif /* SKY_H */
