/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A recording for KZODG's replay app. That app draws the main picture only: what
 * other draws and copies leave in video memory is the PSP's own work, and has to
 * come with the recording. The list stays as it is. Before each draw into the main
 * picture that reads such a texture, its true bytes at that point become a write,
 * as the recorder's own ones are. Pure C, tested on the PC.
 *
 * The recorder writes a texture's bytes again before each draw that uses it, and
 * for one the PSP's chip has drawn these are old ones: such rows are left out. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { KZP_VRAM = 2 * 1024 * 1024, KZP_UNIT = 256, KZP_UNITS = KZP_VRAM / KZP_UNIT, KZP_CAPTURES = 4096 };
#define KZP_SPECIAL 0xfffffe00u /* ppplay.py: a fill, or a change of the address translation, has no bytes */

typedef struct { uint32_t at, to, size, pitch, rows, from; } KzpWrite; /* `at` in bytes of the list, `from` in the recording's data */
typedef struct { uint32_t word, to, bytes; } KzpCapture;
typedef struct {
    KzpCapture capture[KZP_CAPTURES];
    uint32_t captures, capture_bytes, copies, stale_rows, overflow;
    KzpWrite *write;      /* the recorder's that stay */
    uint32_t writes, write_cap;
    uint8_t touched[KZP_UNITS], fresh[KZP_UNITS]; /* drawn or copied by the PSP's chip; not captured since */
} KzpPlan;

static inline void kzp_mark(KzpPlan *p, uint32_t at, uint32_t bytes) {
    at &= KZP_VRAM - 1u;
    if (!bytes) return;
    uint32_t last = (at + bytes - 1u) / KZP_UNIT;
    if (last >= KZP_UNITS) last = KZP_UNITS - 1u;
    for (uint32_t u = at / KZP_UNIT; u <= last; ++u) p->touched[u] = p->fresh[u] = 1u;
}
/* What a draw is about to read. */
static inline void kzp_read(KzpPlan *p, uint32_t word, uint32_t at, uint32_t bytes) {
    at &= KZP_VRAM - 1u;
    if (!bytes) return;
    uint32_t last = (at + bytes - 1u) / KZP_UNIT;
    if (last >= KZP_UNITS) last = KZP_UNITS - 1u;
    uint32_t first = at / KZP_UNIT;
    while (first <= last && !p->fresh[first]) ++first;
    if (first > last) return;
    while (!p->fresh[last]) --last;
    memset(p->fresh + first, 0, last - first + 1u);
    if (p->captures == KZP_CAPTURES) { p->overflow = 1u; return; }
    p->capture[p->captures++] = (KzpCapture){ word, first * KZP_UNIT, (last - first + 1u) * KZP_UNIT }; /* in one piece: what lies between is true as well */
    p->capture_bytes += (last - first + 1u) * KZP_UNIT;
}
static inline int kzp_is_touched(const KzpPlan *p, uint32_t at, uint32_t bytes) {
    if (!bytes || at >= KZP_VRAM) return 0;
    for (uint32_t u = at / KZP_UNIT; u <= (at + bytes - 1u) / KZP_UNIT && u < KZP_UNITS; ++u) if (p->touched[u]) return 1;
    return 0;
}
static inline void kzp_recorded(KzpPlan *p, const KzpWrite *w) {
    for (uint32_t y = 0; y < w->rows;) {
        const uint32_t first = y;
        while (y < w->rows && !kzp_is_touched(p, (w->to & (KZP_VRAM - 1u)) + y * w->pitch, w->size)) ++y;
        if (y > first) {
            if (p->writes == p->write_cap) { p->overflow = 1u; return; }
            p->write[p->writes++] = (KzpWrite){ w->at, w->to + first * w->pitch, w->size, w->pitch, y - first, w->from >= KZP_SPECIAL ? w->from : w->from + first * w->pitch };
        }
        while (y < w->rows && kzp_is_touched(p, (w->to & (KZP_VRAM - 1u)) + y * w->pitch, w->size)) { ++y; ++p->stale_rows; }
    }
}

/* cmds: copies out of video memory are taken out of it (their results are captured).
 * writes: the recorder's, in the list's order. keep: room for them, more than they are,
 * as one may be split. Returns 0, or -1 if something did not fit. */
static inline int kzp_plan(uint32_t *cmds, uint32_t words, uint32_t main_fb, const KzpWrite *writes, uint32_t n, KzpWrite *keep, uint32_t keep_cap, KzpPlan *p) {
    memset(p, 0, sizeof *p);
    p->write = keep; p->write_cap = keep_cap;
    main_fb &= 0x1ffff0u;
    uint32_t r[256] = { 0 }, next = 0;
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t w = cmds[i], op = w >> 24;
        r[op] = w & 0xffffffu;
        while (next < n && writes[next].at / 4u <= i) kzp_recorded(p, &writes[next++]);
        if (op == 0xeau) {
            const uint32_t bytes = w & 1u ? 4u : 2u, from = (r[0xb3] >> 16 & 15u) == 4u, to = (r[0xb5] >> 16 & 15u) == 4u;
            const uint32_t pitch = (r[0xb5] & 0x7ffu) * bytes, row = ((r[0xee] & 0x3ffu) + 1u) * bytes, rows = (r[0xee] >> 10 & 0x3ffu) + 1u;
            const uint32_t at = (r[0xb4] & 0x1ffff0u) + (r[0xec] >> 10 & 0x3ffu) * pitch + (r[0xec] & 0x3ffu) * bytes;
            if (!from) {
                /* The replay app copies from RAM itself; what was drawn there is no more. */
                if (to) for (uint32_t y = 0; y < rows; ++y) if (kzp_is_touched(p, at + y * pitch, row)) kzp_mark(p, at + y * pitch, row);
                continue;
            }
            cmds[i] = 0; ++p->copies;
            if (to) for (uint32_t y = 0; y < rows; ++y) kzp_mark(p, at + y * pitch, row);
            continue;
        }
        if (op < 4u || op > 6u || !(w & 0xffffu)) continue;
        if ((r[0x9c] & 0x1ffff0u) != main_fb) {
            const uint32_t deep = (r[0xd2] & 3u) == 3u ? 4u : 2u, end = (r[0xd5] >> 10 & 1023u) + 1u;
            kzp_mark(p, r[0x9c] & 0x1ffff0u, end * (r[0x9d] & 0x7fcu) * deep);
            continue;
        }
        if (!(r[0x1e] & 1u) || (r[0xd3] & 1u)) continue;
        static const uint8_t bits[16] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8, 16, 16, 16, 16, 16 };
        const uint32_t format = r[0xc3] & 15u, levels = r[0xc6] & 4u ? r[0xc2] >> 16 & 7u : 0u;
        for (uint32_t l = 0; l <= levels; ++l) {
            if ((r[0xa8 + l] >> 16 & 15u) != 4u) continue;
            uint32_t rows = 1u << (r[0xb8 + l] >> 8 & 15u);
            if (rows > 1024u) rows = 1024u;
            if (rows < 8u) rows = 8u; /* swizzled ones come in blocks */
            kzp_read(p, i, r[0xa0 + l], rows * (r[0xa8 + l] & 0x7ffu) * bits[format] / 8u);
        }
        if (format >= 4u && format <= 7u && (r[0xb1] >> 16 & 15u) == 4u) kzp_read(p, i, r[0xb0], (r[0xc4] & 63u) * 32u);
    }
    while (next < n) kzp_recorded(p, &writes[next++]);
    return p->overflow ? -1 : 0;
}

/* Both kinds in the list's order; a capture comes after the recorder's at its place. Returns how many. */
static inline uint32_t kzp_merge(const KzpPlan *p, uint32_t blobs, KzpWrite *out) {
    uint32_t n = 0, k = 0, from = blobs;
    for (uint32_t c = 0; c < p->captures; ++c) {
        const KzpCapture *t = &p->capture[c];
        while (k < p->writes && p->write[k].at / 4u <= t->word) out[n++] = p->write[k++];
        out[n++] = (KzpWrite){ t->word * 4u, t->to, t->bytes, t->bytes, 1u, from };
        from += t->bytes;
    }
    while (k < p->writes) out[n++] = p->write[k++];
    return n;
}
