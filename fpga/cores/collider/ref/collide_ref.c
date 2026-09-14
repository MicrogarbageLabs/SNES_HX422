/* ============================================================
 *  collide_ref.c -- golden model of the HX-422 actor collider engine.
 *  See collide_ref.h for the data formats.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include <string.h>
#include "collide_ref.h"
#include "hx421_mask.h"

typedef struct {
    int      active;
    int      x, y;           /* box top-left: position + offset, 16-bit wrapped */
    unsigned layer, cmask;
    Hx421Mask m;
} RefActor;

/* A box-only frame collides as a solid mask. Row width is masked by w in
 * hx421_mask.c, so all-ones is exactly "the whole box". */
static uint8_t ones[8u * HX421_MASK_MAX_H];

static uint8_t rd8(const uint8_t *mem, uint32_t size, uint32_t a) {
    a &= 0xFFFFFFu;
    return a < size ? mem[a] : 0;
}

unsigned hx422_collide_ref(const uint8_t *mem, uint32_t mem_size, uint32_t table,
                           unsigned n, uint8_t res[HX422_COLL_RES_BYTES]) {
    RefActor a[HX422_COLL_MAX_ACTORS];
    memset(ones, 0xFF, sizeof ones);
    memset(res, 0, HX422_COLL_RES_BYTES);
    if (n > HX422_COLL_MAX_ACTORS) n = HX422_COLL_MAX_ACTORS;

    for (unsigned i = 0; i < n; ++i) {
        const uint32_t e = table + 16u * i;
        const int16_t  x = (int16_t)(rd8(mem, mem_size, e) | (rd8(mem, mem_size, e + 1) << 8));
        const int16_t  y = (int16_t)(rd8(mem, mem_size, e + 2) | (rd8(mem, mem_size, e + 3) << 8));
        const uint32_t fp = rd8(mem, mem_size, e + 4) | ((uint32_t)rd8(mem, mem_size, e + 5) << 8)
                          | ((uint32_t)rd8(mem, mem_size, e + 6) << 16);
        a[i].active = (rd8(mem, mem_size, e + 7) >> 7) & 1;
        a[i].layer  = rd8(mem, mem_size, e + 8) & 7u;
        a[i].cmask  = rd8(mem, mem_size, e + 9);
        if (!a[i].active) continue;

        const uint8_t w = rd8(mem, mem_size, fp), h = rd8(mem, mem_size, fp + 1);
        const uint8_t stride = rd8(mem, mem_size, fp + 2);
        const int8_t  ox = (int8_t)rd8(mem, mem_size, fp + 3), oy = (int8_t)rd8(mem, mem_size, fp + 4);
        a[i].x = (int16_t)(x + ox);
        a[i].y = (int16_t)(y + oy);
        a[i].m.w = w;
        a[i].m.h = h;
        if (stride == 0) {
            a[i].m.stride = (uint8_t)((w + 7u) / 8u);
            a[i].m.bits   = ones;
        } else {
            a[i].m.stride = stride;
            a[i].m.bits   = mem + ((fp + 5u) & 0xFFFFFFu);
        }
    }

    unsigned count = 0, ovf = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (!a[i].active) continue;
        for (unsigned j = i + 1; j < n; ++j) {
            if (!a[j].active) continue;
            if (!((a[i].cmask >> a[j].layer) & 1u)) continue;
            if (!((a[j].cmask >> a[i].layer) & 1u)) continue;
            Hx421MaskHit hit;
            if (!hx421_mask_overlap(&a[i].m, a[i].x, a[i].y, &a[j].m, a[j].x, a[j].y,
                                    HX421_SCAN_TOPLEFT, &hit))
                continue;
            if (count == HX422_COLL_MAX_CONTACTS) { ovf = 1; goto done; }
            uint8_t *r = res + 2 + 6 * count;
            r[0] = (uint8_t)i;
            r[1] = (uint8_t)j;
            r[2] = (uint8_t)(hit.x & 0xFF);
            r[3] = (uint8_t)((uint16_t)hit.x >> 8);
            r[4] = (uint8_t)(hit.y & 0xFF);
            r[5] = (uint8_t)((uint16_t)hit.y >> 8);
            ++count;
        }
    }
done:
    res[0] = (uint8_t)count;
    res[1] = (uint8_t)ovf;
    return 2u + 6u * count;
}
