/* ============================================================
 *  saves -- a save game: a file next to the ROM, written with the card
 *  unlocked for just that moment.
 *
 *    hx-new mygame -From saves
 *    hx-build mygame
 *
 *  The card is read-only to a game until it calls hx_sd_unlock, and the
 *  firmware holds that, so a crashed game can't damage the card. Every ROM
 *  load and RESET locks it again. hx_sd_lock doesn't return until the
 *  save is on the card: the game is halted, with the notice on the screen.
 *
 *  A save holds a check value, so a file cut short by a power cut reads as
 *  no save, not as a corrupt one. The struct is a C global, so it's in cart
 *  RAM, and hx_psram_addr gives hx_write its address. (That needs cart RAM,
 *  the default: built with -NoCartRam it would be in WRAM, where the ARM
 *  can't read it.)
 *
 *    A      add one to the count
 *    X      save
 *    Y      load
 *    B      erase the save
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"
#include "hx_audio.h"
#include "build_id.h"

#define SAVE_FILE   "save.dat"
#define SAVE_MAGIC  0x5848      /* change it when the struct changes */

typedef struct {
    u16 magic;
    u16 count;
    u16 plays;
    u16 check;                  /* last: what the fields above add up to */
} save_data;

save_data save;

static u16 save_check(void)
{
    return save.magic + save.count + save.plays + 0x1234;
}

static void show_status(const char *what, u16 st)
{
    hx_text_print(2, 12, "                            ");
    hx_text_print(2, 12, what);
    if (st) hx_text_hex8(24, 12, st);
}

static void show_save(void)
{
    hx_text_print(2, 6, "COUNT");
    hx_text_hex16(10, 6, save.count);
    hx_text_print(2, 7, "PLAYS");
    hx_text_hex16(10, 7, save.plays);
}

static void new_game(void)
{
    save.magic = SAVE_MAGIC;
    save.count = 0;
    save.plays = 0;
}

/* 1 if there was a good save. A game's first run has no file: status $44 */
static u16 load_game(void)
{
    u16 st;
    st = hx_asset_load(SAVE_FILE, hx_psram_addr(&save), (u32) sizeof(save));
    if (st == 0 && save.magic == SAVE_MAGIC && save.check == save_check()) return 1;
    new_game();
    return 0;
}

static void save_game(void)
{
    u16 st, st2;

    show_status("SAVING - DON'T POWER OFF", 0);
    hx_wait_vblank();           /* the notice up before the game halts */
    hx_wait_vblank();

    save.check = save_check();
    hx_sd_unlock();
    st = hx_open(0, SAVE_FILE, HX_TRUNC);
    if (!st) st = hx_write(0, 0UL, hx_psram_addr(&save), (u32) sizeof(save));
    if (!st) st = hx_close(0);
    st2 = hx_sd_lock();         /* always, even after a failure */
    if (!st) st = st2;

    if (st) show_status("SAVE FAILED, STATUS", st);
    else show_status("SAVED", 0);
}

static void erase_game(void)
{
    u16 st, st2;

    show_status("ERASING - DON'T POWER OFF", 0);
    hx_wait_vblank();
    hx_wait_vblank();

    new_game();
    hx_sd_unlock();
    st = hx_open(0, SAVE_FILE, HX_TRUNC);       /* an empty file reads as no save */
    if (!st) st = hx_close(0);
    st2 = hx_sd_lock();
    if (!st) st = st2;

    if (st) show_status("ERASE FAILED, STATUS", st);
    else show_status("ERASED", 0);
}

int main(void)
{
    u16 pressed;

    hx_text_init();
    if (hx_sig_ok) hx_text_shadow_on();
    hx_text_print(2, 2, "SAVES");
    hx_text_print(22, 2, HX_BUILD);
    hx_text_screen_on();
    if (!hx_sig_ok) hx_fail("NO HX-422 CORE", 0);

    if (load_game()) show_status("LOADED THE SAVE", 0);
    else show_status("NO SAVE YET", 0);
    save.plays++;
    show_save();
    hx_text_print(2, 20, "A COUNT   X SAVE");
    hx_text_print(2, 21, "Y LOAD    B ERASE");

    for (;;) {
        hx_wait_vblank();
        pressed = hx_pad_new[0];
        if (pressed & HX_PAD_A) save.count++;
        if (pressed & HX_PAD_X) save_game();
        if (pressed & HX_PAD_Y) {
            if (load_game()) show_status("LOADED THE SAVE", 0);
            else show_status("NO SAVE TO LOAD", 0);
        }
        if (pressed & HX_PAD_B) erase_game();
        show_save();
    }
    return 0;
}
