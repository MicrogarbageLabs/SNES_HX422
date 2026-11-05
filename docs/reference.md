# Reference

Every public call, generated from the headers by `make-reference.ps1`. The comments above each
group in the header say how the calls fit together; [api.md](api.md) is the place to start.

## The runtime: boot, pads, vblank, files, actors, multiplier, text

`hx422.h`

| Call | |
|---|---|
| `void hx_init(void);` | run by crt0 before main |
| `extern u8 hx_sig_ok;` | 1 when the signature matched |
| `extern u8 hx_core_rev;` | signature byte 6: core revision |
| `extern u8 hx_cmd_status;` |  |
| `u16 hx_open(u16 slot, const char *path, u16 mode);` |  |
| `u16 hx_write(u16 slot, u32 offset, u32 src, u32 len);` | PSRAM -> file |
| `u16 hx_close(u16 slot);` | flushes |
| `u16 hx_sd_unlock(void);` | the card may be written, until hx_sd_lock |
| `u16 hx_sd_lock(void);` | blocks until what was being written is on the card |
| `u32 hx_size(void);` | file size after the last file op |
| `extern u32 hx_file_done;` | bytes the last file op moved |
| `void hx_wait_vblank(void);` | waits until the next vblank has been handled |
| `void hx_nmi_set(void (*fn)(void));` | the game's vblank callback, outside releases; 0 = none |
| `extern u16 hx_frames, hx_lag_frames;` | waited frames, and vblanks the game missed |
| `void hx_vblank_extend(u16 lines, u16 brightness);` |  |
| `extern u16 hx_pad_held[4], hx_pad_new[4];` | HX_PAD_*: held now, and pressed since the last frame |
| `extern s16 hx_mouse_dx[2], hx_mouse_dy[2];` |  |
| `extern u16 hx_mouse_buttons[2], hx_mouse_present[2];` | HX_MOUSE_* |
| `extern u8  hx_oam[544];` | uploaded at every waited vblank |
| `extern u16 hx_palette[256];` | CGRAM's shadow, BGR555: see hx_pal_bytes |
| `extern u16 hx_pal_bytes;` |  |
| `u32  hx_ticks(void);` | microseconds: the counter's low 32 bits |
| `void hx_ticks64(u32 *hi, u32 *lo);` |  |
| `extern u32 hx_vblank_ticks;` | the count at the latest vblank |
| `void hx_ae_init(u16 obsel, u16 opts);` | every slot inactive, camera 0, then CLEAR |
| `void hx_ae_oam(u16 on);` | 1: vblanks upload the engine's OAM; 0: hx_oam |
| `void hx_time_poll(void);` |  |
| `extern u8  hx_time_valid;` | 0 when the RTC has never been set |
| `extern u16 hx_time_year;` |  |
| `extern u8  hx_time_month, hx_time_day, hx_time_wday;` |  |
| `extern u8  hx_time_hour, hx_time_min, hx_time_sec;` |  |
| `void hx_vram(u16 vaddr, u32 src, u16 len);` | to VRAM word address vaddr |
| `void hx_vram_zero(u16 vaddr, u16 len);` | len bytes of zero, by DMA, in forced blank |
| `void hx_cgram(u16 index, u32 src, u16 len);` | to the palette at colour index |
| `u16  hx_vq_begin(void);` | 0, or 1: the last list is still waiting |
| `u16  hx_vq_add(u16 vaddr, u32 src, u16 len, u16 vmain);` | 0, or 1: its group is full, or len is 0 |
| `void hx_vq_scroll(u16 bg1h, u16 bg1v, u16 bg2h, u16 bg2v);` |  |
| `void hx_vq_arm(void);` | last: the list goes at the next waited vblank |
| `u16  hx_vq_end_line(void);` | the scanline the last list finished on |
| `void hx_text_init(void);` | mode 0 + the font + a clear map; call in forced blank |
| `void hx_text_screen_on(void);` | BG1 on the main screen, full brightness |
| `void hx_text_print(u16 x, u16 y, const char *s);` |  |
| `void hx_text_hex8(u16 x, u16 y, u16 value);` | two hex digits |
| `void hx_text_hex16(u16 x, u16 y, u16 value);` | four hex digits |
| `void hx_text_dec2(u16 x, u16 y, u16 value);` | two decimal digits, zero padded |
| `void hx_text_shadow_on(void);` |  |
| `void hx_fail(const char *what, u16 status);` |  |

## Loading, and PSRAM placement

`hx_cmd.h`

| Call | |
|---|---|
| `u16  hx_cmd_busy(void);` | 1 while the last command runs; 0 once it's done |
| `u16  hx_cmd_wait(void);` | wait for it; its status (HX_OK if none ran) |
| `u16  hx_wav_info(const char *path, hx_wav *w);` | blocks |
| `u16  hx_asset_load(const char *path, u32 psram, u32 len);` | the file's start; blocks |
| `u16  hx_asset_load_at(const char *path, u32 file_off, u32 psram, u32 len);` | from any offset (a pack file); blocks |
| `u16  hx_load_vram(const char *path, u16 vaddr);` | to VRAM word address vaddr |
| `u16  hx_load_cgram(const char *path, u16 index);` | to the palette at colour index |
| `u32  hx_psram_alloc(u16 arena, u32 len);` | 0 when it doesn't fit |
| `u32  hx_psram_free(u16 arena);` | bytes left (a bank skip may take some) |
| `u32  hx_psram_mark(u16 arena);` | the top, to release back to |
| `void hx_psram_release(u16 arena, u32 mark);` |  |
| `void hx_psram_reset(void);` | both stacks empty |
| `u8  *hx_psram_ptr(u32 psram);` | the 65816's address for it |
| `u32  hx_psram_addr(const void *p);` | and back, through the selected window: for hx_write of a C global in cart RAM |

## Start-up

`hx_audio.h`

| Call | |
|---|---|
| `u16 hx_boot(u16 flags);` | HX_OK, or HX_ST_CORE: no HX-422 core, or one older than rev 0.30 |

## Sound effects

`hx_sfx.h`

| Call | |
|---|---|
| `u16  hx_sfx_load(const char *path, hx_sfx *s);` | WAV info + bank load; blocks |
| `u16  hx_sfx_load_kept(const char *path, u32 psram_dst, hx_sfx *s);` | through PSRAM, kept; blocks |
| `extern const u16 hx_semitone_tab[49];` |  |
| `void hx_steer_list(const hx_steer *list, u16 n);` |  |
| `u16  hx_voices_active(void);` | bit n: voice n is playing |
| `void hx_master(u16 vol);` | 0-256; the mixer ramps to it, so it's also the fade |
| `u16  hx_mixer_overruns(void);` | passes that didn't finish in time: must stay 0 |
| `void hx_sfx_set(u16 handle, const hx_sfx *s, u16 vol, s16 pan);` | into a handle, with its defaults |
| `hx_sfx_play_at(h, v, p)` | a macro |
| `void hx_sfx_set_env(u16 handle, u32 vol_env, u32 pitch_env);` | rev 0.46; 0 = none |
| `void hx_sfx_set_loop(u16 handle, const hx_sfx *s, u16 vol, s16 pan,` |  |
| `u16  hx_sfx_voice(void);` | the voice the last HX_SFX_PLAY got, or HX_NO_VOICE |
| `u16  hx_sfx_dropped(void);` | plays with no voice free (saturating at $FF) |
| `void hx_sfx_dropped_clear(void);` |  |

## The sound bank

`hx_bank.h`

| Call | |
|---|---|
| `void hx_bank_reset(void);` | empty: everything goes |
| `u32  hx_bank_mark(void);` | the top, to release back to |
| `void hx_bank_release(u32 mark);` | drop everything loaded since mark |
| `u32  hx_bank_free(void);` | bytes left |
| `u16  hx_bank_keep(u32 psram_src, u32 sram_dst, u32 len);` | 0 if the list is full |
| `void hx_bank_restore(void);` | every kept copy, now (blocks: one release) |
| `u32  hx_bank_kept_top(void);` | the end of the highest kept copy (HX_BANK_BASE if none) |

## Music and voice lines

`hx_stream.h`

| Call | |
|---|---|
| `u16  hx_music_load(const char *path);` | the head, looping as the WAV says; blocks |
| `u16  hx_music_load_at(const char *path, u32 loop_frame, u32 track);` | a loop in code; track: another soundtrack in the file, at that offset (0 = its own) |
| `u16  hx_music_play(void);` | from the head, at once; the open runs on |
| `u16  hx_music_cue(void);` | hx_music_play without the key-on |
| `u16  hx_music_keys(void);` | the voices to key on after hx_music_cue |
| `void hx_music_stop(void);` |  |
| `void hx_music_volume(u16 vol);` | 0-511 |
| `u16  hx_music_playing(void);` |  |
| `u16  hx_music_underruns(void);` | saturating at $FF: must stay 0 |
| `u16  hx_line_prepare(const char *path, u32 from_frame);` | WAV info blocks; the fill doesn't |
| `u16  hx_line_ready(void);` | 1 when hx_line_play would start it |
| `u16  hx_line_play(void);` | HX_OK, or HX_ST_NOTREADY |
| `u16  hx_line_update(void);` | once a frame: the state |
| `u32  hx_line_pos(void);` | the file frame being heard |
| `u32  hx_line_frames(void);` | the file's length in frames |
| `void hx_line_stop(void);` |  |
| `void hx_line_volume(u16 vol, s16 pan);` |  |
| `u16  hx_line_error(void);` |  |
| `u16  hx_line_underruns(void);` | saturating at $FF: must stay 0 |

## Echo and reverb

`hx_fx.h`

| Call | |
|---|---|
| `void hx_fx_reset(void);` | both off, a plain FIR (hx_boot calls it) |
| `void hx_echo_on(u32 at, u16 frames, u16 flags);` | (re)starts it: silent until the line fills |
| `void hx_echo_mix(s16 feedback, s16 vol_l, s16 vol_r, u16 flags);` |  |
| `void hx_echo_fir(u32 taps0_3, u32 taps4_7);` | HX_FIR4 each |
| `void hx_echo_off(void);` |  |
| `void hx_reverb_on(u32 at, u16 flags);` | (re)starts it, likewise |
| `void hx_reverb_mix(u16 room, u16 damp, u16 gain, s16 vol_l, s16 vol_r);` |  |
| `void hx_reverb_off(void);` |  |
| `void hx_sfx_set_send(u16 handle, u16 vol, u16 echo, u16 reverb);` | after hx_sfx_set: H2 holds both |
| `void hx_music_send(u16 echo, u16 reverb);` | both music voices, now: after hx_music_play |
| `void hx_line_send(u16 echo, u16 reverb);` | the voice line's, now: after hx_line_play |

## The frame, the data region and collision

`hx_frame.h`

| Call | |
|---|---|
| `u16  hx_frame_begin(void);` | HX_FB_* |
| `hx_frame_end()` | a macro |
| `void hx_ae_start(void);` | first GO, waits for it, and OAM comes from the engine from then on |
| `void hx_frame_budget(u16 bytes);` | copy bytes per hx_frame_begin; 0 = the default |
| `void hx_apu_cmd(u16 port, u16 val);` |  |
| `u16  hx_data_load(const char *path, u32 file_off, u32 len, u32 sram_dst);` | SD -> SRAM now (LOAD2, no release) |
| `u16  hx_data_copy(u32 psram_src, u32 sram_dst, u16 len);` | queued for hx_frame_begin; 0 = the queue is full |
| `u16  hx_data_pending(void);` | copies not done yet |
| `void hx_data_flush(void);` | every queued copy now, in one longer release (a level load) |
| `void hx_data_reset(void);` | the queue dropped, the stack back to the kept copies' end (the FMV players call it) |
| `u32  hx_data_alloc(u32 len);` | the stack: 4-byte aligned; 0 when it doesn't fit |
| `hx_data_mark()` | a macro |
| `hx_data_release(m)` | a macro |
| `hx_data_free()` | a macro |
| `void hx_collide(u16 on);` | 0: GO only draws (core rev 0.39, $3C21 bit 2) |
| `hx_actor_mask(a, at)` | a macro |

## Video

`hx_fmv.h`

| Call | |
|---|---|
| `u16 hx_fmv_play(const char *path, u16 sub, u16 audio);` | HX_OK, or why it couldn't play |
| `u16 hx_fmv_info(const char *path);` |  |
| `u16  hx_fmv_start(const char *path, u16 sub, u16 audio);` | HX_OK, or why it couldn't start |
| `u16  hx_fmv_running(void);` | 1 while it plays |
| `void hx_fmv_stop(void);` | after the end, or to cut it short |
| `void hx_fmv_set_audio(u16 track);` | another soundtrack, from the same moment |
| `void hx_fmv_set_sub(u16 track);` | 192hq: another subtitle track, or HX_FMV_SUBS_OFF |
| `void hx_fmv_set_box(u16 on);` | 192hq: the subtitle box on (the default) or off; live, or for the next play |
| `extern u16 hx_fmv_sprites;` | 200: sprites uploaded a frame, set before the start (0 = all 128) |
| `extern u16 hx_fmv_mode;` | HX_FMV_200 or HX_FMV_192HQ |
| `extern u16 hx_fmv_nsub;` | subtitle tracks: 0 in the 200 mode, else 1-8 |
| `extern u16 hx_fmv_naudio;` | soundtracks: 1-8 |
| `extern u16 hx_fmv_frames;` | frames in the clip |
| `extern u16 hx_fmv_aud;` | the soundtrack it ended on (Up/Down change it while it plays) |
| `extern u16 hx_fmv_shown;` | frames flipped |
| `extern u16 hx_fmv_skipped;` | frames skipped to keep up with the sound |
| `extern u16 hx_fmv_quit;` | 1 = START ended it |

## Overhead maps

`hx_map.h`

| Call | |
|---|---|
| `u16  hx_map_load(const char *path, u16 bank);` | forced blank; HX_OK or a status; the PPU set up for it |
| `u16  hx_map_enter(u16 bank);` | the same, for a map already in memory: no card, so a window switch |
| `u16  hx_map_enter_at(u16 bank, u16 at);` | its header at bank:at, its offsets from the bank: a zone of a .hxa |
| `void hx_map_goto(u16 x1, u16 y1, u16 x2, u16 y2);` | forced blank: fills the tilemaps around (x2, y2) |
| `extern u16 hx_cam_l, hx_cam_t, hx_cam_r, hx_cam_b, hx_cam_fx, hx_cam_fy;` |  |
| `void hx_map_bounds(u16 left, u16 top, u16 right, u16 bottom);` | in pixels: right and bottom are just outside |
| `u16  hx_map_rooms(void);` | how many |
| `u16  hx_map_room(u16 n);` | its bounds; HX_OK, or HX_ST_RANGE |
| `u16  hx_map_frame(u16 x1, u16 y1, u16 x2, u16 y2);` |  |
| `void hx_map_char(u16 n, u32 src);` | character 0-31's new 192-byte frame, on its group's turn |
| `void hx_map_char_now(u16 n, u32 src);` | at the next vblank, for the player: one a frame |
| `void hx_map_phases(u16 n);` | 1, 2 or 4 groups of 8 characters take turns |
| `void hx_map_pages(u16 n);` | 2 or 4: two pages of 16 characters, a flip at most every n frames. 0 off |
| `void hx_map_page_char(u16 n, u32 src);` | character 0-15's new frame, on the hidden page |
| `void hx_map_flip(u16 first, u16 count);` | those actors go to the hidden page when it's all up, between frame and end |
| `u16  hx_map_flip_waiting(void);` | 1 until that's happened |
| `u16  hx_map_page(void);` | 0 or 128: add to a character's tile you write yourself |
| `void hx_map_set(u16 x, u16 y, u16 m);` | gives a cell metatile m, between frame and end |
| `void hx_map_end(void);` | last: the list goes at the next waited vblank |
| `u16  hx_map_bodies_load(const char *path, u16 bank);` | bodies.tab, in forced blank, before any radius. It uses this bank and the next |
| `void hx_map_radius(u16 n, u16 r);` | its radius against other bodies; 0, the default: none |
| `void hx_map_body_tables(u16 bank);` | inside hx_map_bodies_load |
| `void hx_map_regions_clear(void);` | inside hx_map_enter |
| `void hx_map_body(u16 n, u16 x, u16 y);` | puts it there, in whole pixels |
| `void hx_map_move(u16 n, s16 vx, s16 vy);` | moves it, sliding around the map's shapes |
| `u16  hx_map_x(u16 n);` | where it is, in whole pixels |
| `u16  hx_map_y(u16 n);` |  |
| `void hx_map_place(u16 n, u16 slot);` | writes it to actors slot and slot + 1: a character |
| `void hx_map_place3(u16 n, u16 slot);` | and to slot + 2: a character that wades |
| `extern u16 hx_map_bx[16], hx_map_by[16];` |  |
| `void hx_char_actor(u16 slot, u16 n, u16 attr, u16 group, u32 frame);` |  |
| `void hx_map_route(u16 n, const hx_route *r);` | body n follows r, from its start |
| `u16  hx_map_route_step(u16 n);` | a frame of it: 0 if it waited, or the step's tag + 1 |
| `void hx_map_liquid_hold(u16 palette, u16 on);` | 1: the game has it; 0: its timeline does |
| `void hx_box_init(u16 top, u16 bottom, u16 text, u16 shadow);` | forced blank, after hx_map_load |
| `void hx_box_font(u16 bank);` | a .hxf, loaded at a 64 KB boundary |
| `void hx_box_text(u32 at);` | a .hxt, loaded at at |
| `void hx_box_slots(u16 first);` | the faces' actors: left first to first + 8, right to + 17. 0 unless told |
| `u16  hx_box_say(u16 entry);` | a new page with that entry: the seats it wants a face loaded in |
| `u16  hx_box_wants(u16 seat);` | the face the entry wants in HX_BOX_LEFT or RIGHT, if not there: 0 if none |
| `void hx_box_face(u16 seat, u16 face, u32 src);` | a .face into a seat, at this vblank; it stays till replaced |
| `void hx_box_show(u16 y, u16 lines);` | its top line, and how many of its 64 show: 0 hides it |
| `u16  hx_box_run(u16 glyphs);` | this frame's typing and scrolling: HX_BOX_* |
| `void hx_box_next(void);` | past a pause |
| `void hx_map_cgram(u16 index, u32 src, u16 len);` | colours to CGRAM at this vblank: one a frame |
| `u16  hx_map_meta(u16 x, u16 y);` | its metatile |
| `u16  hx_map_cell(u16 layer, u16 x, u16 y);` | what a layer draws there: a tilemap entry |
| `u16  hx_map_attr(u16 x, u16 y);` | its attribute: its tiles' attr bits, or'd |
| `u16  hx_map_action(u16 x, u16 y);` | its action: in an area, an exit's hook |
| `u16  hx_map_shape_at(u16 x, u16 y);` | its collision type, 0 = nothing solid |
| `u16  hx_map_size(u16 which);` | 0 width, 1 height, in cells |
| `u16  hx_map_setup(u16 bank, u16 at);` | inside hx_map_load |
| `void hx_map_seed(u16 l, u16 t);` | inside hx_map_goto |

## Areas

`hx_area.h`

| Call | |
|---|---|
| `u16  hx_area_load(const char *path);` | selects it, from the card if it isn't kept; HX_OK or a status |
| `u16  hx_area_pin(const char *path);` | that, and it's never evicted |
| `void hx_area_unpin(const char *path);` |  |
| `u16  hx_area_cached(const char *path);` | 1: hx_area_load needs no card |
| `u16  hx_area_window(void);` | HX_WIN_* of the selected area |
| `u16  hx_area_zones(void);` | how many, in the selected area |
| `u32  hx_zone_header(u16 n);` | its map's header, for the 65816 |
| `u16  hx_zone_enter(u16 n);` | forced blank: hx_map_enter on it; HX_OK or a status |
| `u16  hx_zone_now(void);` | the zone entered, or 0xFFFF |
| `u16  hx_area_files(void);` | area.txt's file lines |
| `u32  hx_area_file(u16 n);` | its address, for the 65816 and DMA |
| `u32  hx_area_file_len(u16 n);` |  |
| `extern u16 hx_exit_px, hx_exit_py;` |  |
| `u16  hx_room_exit(u16 x, u16 y);` | a hook, on reaching its exit; else 0. Use HX_ROOM_EXIT |
| `u16  hx_area_hooks(void);` | how many, in the selected area |
| `u16  hx_hook_go(u16 n);` | ends in forced blank; HX_OK or a status |
| `void hx_hook_show(void);` | the screen back, after hx_hook_go and redrawing |
| `extern u16 hx_hook_x, hx_hook_y;` | where it arrives, in pixels |
| `extern u16 hx_hook_face;` | 0 down, 1 up, 2 right, 3 left |
