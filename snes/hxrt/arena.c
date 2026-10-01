/* ============================================================
 *  arena.c -- bump arenas in PSRAM, owned by the 65816.
 *
 *  The ARM holds no memory state: it copies where it is told and nothing
 *  else. So the game decides the layout, and a bump arena is the whole of
 *  what that needs -- a pointer that only goes up, and a mark to wind it
 *  back to when a scene ends.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "hx422.h"

void hx_arena_init(hx_arena *a, u32 base, u32 size) {
    a->base = base;
    a->next = base;
    a->end  = base + size;
}

u32 hx_arena_alloc(hx_arena *a, u32 bytes) {
    u32 at = a->next;

    /*  Even, always. PSRAM is 16 bits wide, the copy engine rounds lengths
     *  down to even, and an audio sample is two bytes -- an odd address
     *  would hand the mixer every sample split across two words.  */
    bytes = (bytes + 1) & ~((u32)1);

    if (bytes > (a->end - at)) return 0;     /* 0 is never a valid arena address */
    a->next = at + bytes;
    return at;
}

u32 hx_arena_mark(hx_arena *a)            { return a->next; }
void hx_arena_release(hx_arena *a, u32 m) { a->next = m; }
u32 hx_arena_used(hx_arena *a)            { return a->next - a->base; }
u32 hx_arena_left(hx_arena *a)            { return a->end - a->next; }

/*  Load a whole file to the top of the arena, without knowing its size
 *  first.
 *
 *  The obvious way is OPEN, ask the size, allocate, READ, CLOSE -- and
 *  that is three bus releases, each of which parks the 65816. A bump
 *  arena can do better, because trimming an allocation is just moving a
 *  pointer back: offer the file ALL the room that is left, let it land,
 *  then set the pointer to what actually arrived. One release.
 *
 *  LOAD's length is exact rather than a maximum, so asking for more than
 *  the file holds returns 0x20 (short) having moved the whole file. That
 *  is the normal case here and is not an error. Status 0 means the file
 *  exactly filled everything on offer, which more likely means it did not
 *  fit: *len_out is then the room, not the file, and the caller is told
 *  by HX_ARENA_MAYBE_TRUNCATED.
 */
u16 hx_arena_load(hx_arena *a, const char *path, u32 *addr_out, u32 *len_out) {
    u32 room = a->end - a->next;
    u32 at   = a->next;
    u16 st;

    if (room == 0) return HX_ARENA_FULL;

    st = hx_load(path, at, room);
    if (st != 0 && st != 0x20) return st;    /* a real file error */

    a->next = at + ((hx_file_done + 1) & ~((u32)1));
    if (addr_out) *addr_out = at;
    if (len_out)  *len_out  = hx_file_done;

    return (st == 0) ? HX_ARENA_MAYBE_TRUNCATED : 0;
}
