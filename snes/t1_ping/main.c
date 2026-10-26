/* ============================================================
 *  hx422_t1_ping — T1 gate ROM.
 *
 *  Shows the core signature, pings the ARM through the command window
 *  and displays the clock the ARM publishes. Built with PVSnesLib's
 *  compiler on our own start-up code: no PVSnesLib runtime, no NMI.
 *
 *  Pass: SIG reads 48 58 34 32 32 00 02 A5, the reply matches what was
 *  sent, FAIL stays at 0, and the clock ticks.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx422_int.h"

#define REG_HVBJOY (*(volatile u8 *)0x004212)

u16 ping_sent;
u16 ping_ok;
u16 ping_fail;
u16 frame_count;

static void wait_frame(void) {
    while (REG_HVBJOY & 0x80) ;       /* leave any vblank we are already in */
    while (!(REG_HVBJOY & 0x80)) ;    /* wait for the next one */
}

/* The ARM returns the payload with its bytes swapped and inverted, so a
 * stuck or echoed-back value can't pass for a real reply. */
static u16 expected_reply(u16 payload) {
    u16 inv = (u16)~payload;
    return (u16)((inv >> 8) | (inv << 8));
}

int main(void) {
    u16 i, payload, reply;

    tm_setup();
    tm_print(1, 1, "HX422 T1 PING");

    tm_print(1, 3, "SIG");
    for (i = 0; i < 8; i++) tm_hex8(5 + i * 3, 3, hx_sig[i]);

    if (hx_sig_ok) {
        tm_print(1, 4, "LEAN CORE REV");
        tm_dec2(15, 4, hx_core_rev);
    } else {
        tm_print(1, 4, "NOT THE HX422 CORE STOPPED");
    }

    tm_print(1, 6, "PING");
    tm_print(1, 7, "SENT");
    tm_print(1, 8, "OK");
    tm_print(1, 9, "FAIL");
    tm_print(1, 11, "CLOCK");
    tm_screen_on();

    if (!hx_sig_ok) for (;;) wait_frame();

    payload = 0x1234;
    for (;;) {
        wait_frame();
        frame_count++;

        if ((frame_count & 31) == 0) {
            payload += 0x1111;
            reply = hx_ping(payload);
            ping_sent++;
            if (hx_cmd_status == 0 && reply == expected_reply(payload)) ping_ok++;
            else ping_fail++;

            tm_hex16(7, 6, payload);
            tm_hex16(13, 6, reply);
            tm_hex8(19, 6, hx_cmd_status);
            tm_hex16(7, 7, ping_sent);
            tm_hex16(7, 8, ping_ok);
            tm_hex16(7, 9, ping_fail);
        }

        if ((frame_count & 15) == 0) {
            hx_time_poll();
            if (hx_time_valid) {
                tm_dec2(7, 11, hx_time_hour);
                tm_dec2(10, 11, hx_time_min);
                tm_dec2(13, 11, hx_time_sec);
                tm_dec2(17, 11, hx_time_day);
                tm_dec2(20, 11, hx_time_month);
            } else {
                tm_print(7, 11, "NOT SET");
            }
        }
    }
    return 0;
}
