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

    hx_text_init();
    hx_text_print(1, 1, "HX422 T1 PING");

    hx_text_print(1, 3, "SIG");
    for (i = 0; i < 8; i++) hx_text_hex8(5 + i * 3, 3, hx_sig[i]);

    if (hx_sig_ok) {
        hx_text_print(1, 4, "LEAN CORE REV");
        hx_text_dec2(15, 4, hx_core_rev);
    } else {
        hx_text_print(1, 4, "NOT THE HX422 CORE STOPPED");
    }

    hx_text_print(1, 6, "PING");
    hx_text_print(1, 7, "SENT");
    hx_text_print(1, 8, "OK");
    hx_text_print(1, 9, "FAIL");
    hx_text_print(1, 11, "CLOCK");
    hx_text_screen_on();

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

            hx_text_hex16(7, 6, payload);
            hx_text_hex16(13, 6, reply);
            hx_text_hex8(19, 6, hx_cmd_status);
            hx_text_hex16(7, 7, ping_sent);
            hx_text_hex16(7, 8, ping_ok);
            hx_text_hex16(7, 9, ping_fail);
        }

        if ((frame_count & 15) == 0) {
            hx_time_poll();
            if (hx_time_valid) {
                hx_text_dec2(7, 11, hx_time_hour);
                hx_text_dec2(10, 11, hx_time_min);
                hx_text_dec2(13, 11, hx_time_sec);
                hx_text_dec2(17, 11, hx_time_day);
                hx_text_dec2(20, 11, hx_time_month);
            } else {
                hx_text_print(7, 11, "NOT SET");
            }
        }
    }
    return 0;
}
