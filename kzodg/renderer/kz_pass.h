/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pictures a game draws beside its main one and then uses as textures (shadows, glows):
 * which of them the main picture needs, and where we keep them. The PSP draws them into
 * video memory it uses several times a frame, so what is there at the frame's end is no
 * use: we draw them ourselves, in the list's order, at the PSP's size. */
#ifndef KZODG_PASS_H
#define KZODG_PASS_H

#include <stdint.h>
#include <string.h>

/* Whether `n` words differ: the plugin has no C library, and its memcmp() goes byte by byte. */
typedef uint32_t __attribute__((may_alias)) KzWord;
/* Another core wrote the list, and the Vita fetches nothing ahead by itself: a line that isn't near
 * costs as much as a hundred commands. In words. */
enum { KZ_LIST_AHEAD = 48 };
static inline int kz_other(const void *a, const void *b, uint32_t n) {
    const KzWord *p = (const KzWord *)a, *q = (const KzWord *)b;
    for (uint32_t i = 0; i < n; ++i) if (p[i] != q[i]) return 1;
    return 0;
}

enum { KZ_PASSES = 64, KZ_READS = 12, KZ_CANVASES = 3, KZ_CANVAS_W = 512, KZ_CANVAS_H = 272, KZ_UPLOADS = 1024, KZ_FROM_MAIN = 0xfe, KZ_FROM_NONE = 0xff };

typedef struct { uint32_t at, address, width, format, across; uint8_t from, looks; } KzRead; /* from: a pass, or KZ_FROM_*; looks: an indexed one that may be a channel of a picture of these formats */
typedef struct {
    uint32_t begin, end;        /* its draws, in words of the list */
    uint32_t target, stride, psm;
    KzRead read[KZ_READS]; uint32_t reads;
    uint16_t x;                 /* where its own column 0 lies in the canvas */
    uint16_t w, h;              /* how far its draws may reach */
    uint8_t deep;               /* some of them test depth or stencil */
    uint8_t main, wanted, canvas, keeps, early; /* keeps: the canvas holds something already; early: drawn before the main picture */
    uint8_t stencil, store_alpha; /* side pass writes stencil with alpha bits unmasked; a wanted reader expects alpha */
} KzPass;
typedef struct {
    KzPass pass[KZ_PASSES]; uint32_t passes;
    uint32_t more;              /* passes that had no canvas */
    uint32_t wide[KZ_CANVASES], high[KZ_CANVASES]; /* what is used of each */
    uint32_t copy, copy_end;    /* draws that are left out: they only put the finished picture on the screen */
} KzPlan;
typedef struct { const uint8_t *ram, *kept; uint32_t ram_base, ram_bytes, kept_base, kept_bytes; } KzVertices; /* where vertices are */
typedef struct { struct { uint32_t at, from, to; } upload[KZ_UPLOADS]; uint32_t uploads; } KzUploads; /* only while planning */

static inline uint32_t kz_pass_wide(uint32_t psm) { return psm == 3u ? 4u : 2u; }
/* Does the palette of an indexed texture take one channel of a picture of format `psm`, which it
 * lies on? `look` then picks that channel, for the place in the palette. */
static inline int kz_channel(uint32_t psm, const uint32_t *r, float *look) {
    const uint32_t format = r[0xc3] & 15u;
    if (format != (psm == 3u ? 7u : 6u)) return 0;
    static const uint8_t from[4][4] = { { 0, 5, 11, 16 }, { 0, 5, 10, 15 }, { 0, 4, 8, 12 }, { 0, 8, 16, 24 } };
    const uint32_t shift = r[0xc5] >> 2 & 31u, mask = r[0xc5] >> 8 & 255u;
    for (uint32_t k = 0; k < 3u; ++k) {
        const uint32_t end = from[psm][k + 1u], bits = end - from[psm][k];
        if (shift < from[psm][k] || shift >= end) continue;
        if (((mask + 1u) & mask) || mask + 1u < 1u << (end - shift) || (shift + 8u > end && mask >> (end - shift) && psm != 3u)) return 0;
        const float over = (float)(1u << (8u - bits + shift - from[psm][k])) * 256.0f;
        if (look) { look[0] = look[1] = look[2] = 0.0f; look[k] = 255.0f / over; look[3] = 0.5f / over; }
        return 1;
    }
    return 0;
}

static inline void kz_upper_byte(uint32_t psm, float *look) {
    const float top = psm == 0u ? 2.0f : 1.0f; /* 565: 8 blue + green / 8; 5551: 4 blue + green / 8, and a bit of the stencil, which is left out */
    if (look) { look[0] = 0.0f; look[1] = top * 3.98f / 256.0f; look[2] = top * 127.5f / 256.0f; look[3] = 0.0f; }
}
/* The same for a picture beside the main one, of `stride` and format `psm`, that is read as an
 * indexed texture `width` wide: 1 a channel, 2 the upper bytes, 0 neither. */
static inline int kz_beside_look(uint32_t psm, uint32_t stride, const uint32_t *r, float *look) {
    const uint32_t width = r[0xa8] & 0x7ffu;
    if (width == stride && kz_channel(psm, r, look)) return 1;
    if (psm > 1u || (r[0xc3] & 15u) != 5u || width != 2u * stride || (r[0xc5] >> 2 & 31u) || (r[0xc5] >> 8 & 255u) != 255u) return 0;
    kz_upper_byte(psm, look);
    return 2;
}

/* Was video memory from `a` on, `bytes` long, written by a transfer between two places of the list? */
static inline int kz_plan_covered(const KzUploads *p, uint32_t a, uint32_t bytes, uint32_t after, uint32_t before) {
    for (uint32_t i = p->uploads; i--; ) {
        if (p->upload[i].at >= before) continue;
        if (p->upload[i].at < after) return 0;
        if (a < p->upload[i].to && p->upload[i].from < a + bytes) return 1;
    }
    return 0;
}
/* The column of pass `j` where texture `r` begins; -1: it isn't one of its picture. */
static inline int kz_plan_column(const KzPass *j, const KzRead *r) {
    const uint32_t wide = kz_pass_wide(j->psm), off = r->address - j->target;
    if (r->address < j->target || (r->format == j->psm ? r->width != j->stride : !(r->looks >> j->psm & 1u) || r->width != j->stride << (r->format == 5u)) || off >= j->stride * wide) return -1;
    return off / wide < KZ_CANVAS_W ? (int)(off / wide) : -1;
}

/* Do two passes draw into the same texture? */
static inline int kz_plan_together(const KzPass *a, const KzPass *b) {
    const uint32_t off = a->target < b->target ? b->target - a->target : a->target - b->target;
    return a->psm == b->psm && a->stride == b->stride && off < a->stride * kz_pass_wide(a->psm);
}
/* Their canvases, in the order they are drawn in. */
static inline void kz_plan_place(KzPlan *p, const KzUploads *u) {
    uint8_t turn[KZ_PASSES], at[KZ_PASSES]; /* the pass that is drawn then, and when a pass is */
    uint32_t n = 0;
    for (uint32_t late = 0; late < 2u; ++late) for (uint32_t i = 0; i < p->passes; ++i) if ((p->pass[i].early ? 0u : 1u) == late) { at[i] = (uint8_t)n; turn[n++] = (uint8_t)i; }
    struct { uint32_t base, stride, psm, last; int32_t until, drawn; /* read, and drawn on, for the last time */ } canvas[KZ_CANVASES];
    for (uint32_t c = 0; c < KZ_CANVASES; ++c) { memset(&canvas[c], 0, sizeof canvas[c]); canvas[c].until = canvas[c].drawn = -1; canvas[c].base = ~0u; }
    for (uint32_t t = 0; t < p->passes; ++t) {
        const uint32_t i = turn[t];
        KzPass *q = &p->pass[i];
        if (q->main || !q->wanted) continue;
        const uint32_t wide = kz_pass_wide(q->psm);
        uint32_t use = KZ_CANVASES;
        for (uint32_t c = 0; c < KZ_CANVASES; ++c) {
            if (canvas[c].base == ~0u || canvas[c].stride != q->stride || canvas[c].psm != q->psm || q->target < canvas[c].base) continue;
            const uint32_t off = (q->target - canvas[c].base) / wide;
            if (off >= q->stride || off >= KZ_CANVAS_W || kz_plan_covered(u, q->target, 64u, p->pass[canvas[c].last].end, q->begin)) continue;
            int reads = 0;
            for (uint32_t k = 0; k < q->reads; ++k) reads |= q->read[k].from < KZ_PASSES && p->pass[q->read[k].from].canvas == c;
            if (reads) continue;
            /* The one that has this very target goes first: it may be drawn on. */
            if (use == KZ_CANVASES || p->pass[canvas[c].last].target == q->target || at[canvas[c].last] > at[canvas[use].last]) { use = c; q->x = (uint16_t)off; q->keeps = 1; }
        }
        /* A free one, if there is any that nobody draws on again either. */
        for (uint32_t any = 0; any < 2u && use == KZ_CANVASES; ++any)
            for (uint32_t c = 0; c < KZ_CANVASES && use == KZ_CANVASES; ++c) if (canvas[c].until < (int32_t)t && (any || canvas[c].drawn < (int32_t)t)) use = c;
        if (use == KZ_CANVASES) { ++p->more; q->wanted = 0; continue; }
        if (!q->keeps) { canvas[use].base = q->target; canvas[use].stride = q->stride; canvas[use].psm = q->psm; canvas[use].until = canvas[use].drawn = -1; q->x = 0; }
        canvas[use].last = i;
        q->canvas = (uint8_t)use;
        if (canvas[use].until < (int32_t)t) canvas[use].until = (int32_t)t;
        for (uint32_t j = 0; j < p->passes; ++j) {
            const KzPass *o = &p->pass[j];
            const int32_t then = at[j];
            if (!o->wanted || then <= (int32_t)t) continue;
            if (!o->main && o->target == q->target && o->stride == q->stride && o->psm == q->psm && canvas[use].drawn < then) canvas[use].drawn = then;
            for (uint32_t k = 0; k < o->reads; ++k) if (o->read[k].from == i && canvas[use].until < then) canvas[use].until = then;
        }
    }
}

/* Some games draw the whole picture beside the one on the screen and then copy it there, dot for
 * dot, before anything else. The picture beside it is the main one then: drawn there, it has all
 * our pixels, and the copy has nothing left to do. */
static inline int kz_plan_corner(const uint8_t *q, uint32_t vt, uint32_t uv, uint32_t xy, int32_t at[4]) {
    for (uint32_t k = 0; k < 4u; ++k) {
        const uint32_t kind = k < 2u ? vt & 3u : vt >> 7 & 3u, from = (k < 2u ? uv : xy) + (k & 1u) * (kind == 3u ? 4u : 2u);
        if (kind == 3u) {
            float f; memcpy(&f, q + from, 4);
            if (!(f >= -4096.0f && f <= 4096.0f)) return 0;
            at[k] = (int32_t)f;
            if ((float)at[k] != f) return 0;
        } else { int16_t v; memcpy(&v, q + from, 2); at[k] = v; }
    }
    return 1;
}
static inline void kz_plan_copied(KzPlan *p, const KzUploads *u, const uint32_t *list, uint32_t words, const KzVertices *mem) {
    uint32_t m = 0;
    while (m < p->passes && !p->pass[m].main) ++m;
    if (!m || m == p->passes) return;
    const KzPass *const to = &p->pass[m];
    if (!to->reads || to->read[0].at != to->begin) return; /* its first draw has a picture in video memory as its texture */
    const uint32_t from = to->read[0].address, width = to->read[0].width, format = to->read[0].format;
    int there = 0;
    for (uint32_t i = 0; i < m; ++i) there |= p->pass[i].target == from && p->pass[i].stride == width && p->pass[i].psm == format && p->pass[i].w >= 480u && p->pass[i].h >= 272u;
    if (!there || from == to->target) return;
    const uint32_t end = from + width * kz_pass_wide(format) * 272u;
    for (uint32_t i = 0; i < p->passes; ++i) { /* nothing else in its place */
        const KzPass *q = &p->pass[i];
        if (q->target >= from && q->target < end && (i > m || q->target != from || q->stride != width || q->psm != format)) return;
    }
    for (uint32_t i = 0; i < u->uploads; ++i) if (u->upload[i].from < end && from < u->upload[i].to) return;

    /* The state of that draw. */
    enum { NEED = 1, HAVE = 2 };
    static const uint8_t needs[] = { 0x10, 0x12, 0x13, 0x01, 0x1e, 0x21, 0x22, 0x23, 0x24, 0x27, 0x28, 0xb8, 0xc0, 0xc2, 0xc9, 0xd3, 0xd4, 0xd5, 0xe7, 0xe8, 0xe9 };
    uint8_t is[256] = { 0 };
    uint32_t r[256] = { 0 }, left = sizeof needs - 2u;
    for (uint32_t k = 0; k < sizeof needs; ++k) is[needs[k]] = NEED;
    is[0x10] = is[0x13] = 0; /* those of the address, so the ones before it */
    for (uint32_t i = to->begin; i-- && left; ) {
        const uint32_t op = list[i] >> 24;
        if (is[op] != NEED) continue;
        is[op] = HAVE; r[op] = list[i] & 0xffffffu; --left;
        if (op == 0x01u) { is[0x10] = is[0x13] = NEED; left += 2u; }
    }
    const uint32_t vt = r[0x12];
    if (is[0x01] != HAVE || (vt & 0x800000u) == 0 || (vt & 0x7ffe00u & ~0x1800u) || (vt >> 11 & 3u) || (vt & 3u) < 2u || (vt >> 7 & 3u) < 2u || (vt >> 5 & 3u)) return;
    if (!(r[0x1e] & 1u) || ((r[0x21] | r[0x22] | r[0x24] | r[0x27] | r[0x28] | r[0xd3] | r[0xc2]) & 1u) || (r[0xc0] & 3u) || (r[0xc9] & 7u) != 3u || (r[0xc9] >> 16 & 1u) || r[0xe8] || (r[0xe9] & 255u)) return;
    if ((r[0x23] & 1u) && !(r[0xe7] & 1u)) return; /* it sets the depth, or asks for it */
    if (r[0xd4] || (r[0xd5] & 1023u) < 479u || (r[0xd5] >> 10 & 1023u) < 271u) return;
    static const uint8_t color[8] = { 0, 0, 0, 0, 2, 2, 2, 4 };
    const uint32_t uv = 0, kind = vt >> 2 & 7u, c = color[kind], t = (vt & 3u) == 3u ? 4u : 2u, x = (vt >> 7 & 3u) == 3u ? 4u : 2u, most = t > x ? (t > c ? t : c) : (x > c ? x : c);
    if (kind && kind < 4u) return;
    const uint32_t xy = ((2u * t + (c ? c - 1u : 0u)) / (c ? c : 1u) * (c ? c : 1u) + c + x - 1u) / x * x, step = (xy + 3u * x + most - 1u) / most * most;

    uint32_t base = r[0x10], offset = r[0x13] << 8, a = (((base & 0x0f0000u) << 8) | r[0x01]) + offset, area = 0, i = to->begin;
    for (; i < to->end && area < 480u * 272u; ++i) {
        const uint32_t op = list[i] >> 24, val = list[i] & 0xffffffu;
        if (op == 0x01u) { a = (((base & 0x0f0000u) << 8) | val) + offset; continue; }
        if (op == 0x10u) { base = val; continue; }
        if (op == 0x13u) { offset = val << 8; continue; }
        if (op == 0u || op == 0xcbu || (is[op] == HAVE && r[op] == val)) continue;
        if (op != 4u || (val >> 16 & 7u) != 6u) return;
        const uint32_t count = val & 0xffffu;
        const uint8_t *q = mem->ram;
        uint32_t off = a - mem->ram_base, bytes = mem->ram_bytes;
        if (a >= mem->kept_base) { q = mem->kept; off = a - mem->kept_base; bytes = mem->kept_bytes; }
        if (count > 1024u || (count & 1u) || off >= bytes || bytes - off < count * step) return;
        for (uint32_t k = 0; k < count; k += 2u) {
            int32_t one[4], two[4];
            if (!kz_plan_corner(q + off + k * step, vt, uv, xy, one) || !kz_plan_corner(q + off + (k + 1u) * step, vt, uv, xy, two)) return;
            if (one[0] != one[2] || one[1] != one[3] || two[0] != two[2] || two[1] != two[3] || one[2] < 0 || one[3] < 0 || two[2] <= one[2] || two[3] <= one[3]) return;
            const int32_t right = two[2] < 480 ? two[2] : 480, low = two[3] < 272 ? two[3] : 272;
            if (right > one[2] && low > one[3]) area += (uint32_t)((right - one[2]) * (low - one[3]));
        }
        a += count * step;
    }
    if (area != 480u * 272u) return;
    /* It must not be a texture after that: what the game goes on to draw is in ours already. */
    int still = 1;
    for (uint32_t k = i; k < words; ++k) {
        const uint32_t op = list[k] >> 24, val = list[k] & 0xffffffu;
        if (op == 0xa0u) { still = 0; if ((val & 0x1ffff0u) >= from && (val & 0x1ffff0u) < end) return; }
        else if (op == 0x1eu && !(val & 1u)) still = 0;
        else if (still && op >= 4u && op <= 6u) return;
    }
    for (uint32_t k = 0; k < m; ++k) if (p->pass[k].target == from) p->pass[k].main = 1;
    p->copy = to->begin; p->copy_end = i;
}

static inline void kz_plan(KzPlan *p, KzUploads *u, const uint32_t *list, uint32_t words, uint32_t target, const KzVertices *mem) { /* mem: or NULL */
    /* Only these commands affect this scan. The separate grouping interpreter
     * still receives every word, and i is still the original word offset. */
    enum { TRACK = 1, TARGET = 2, TEXTURE = 4, DRAW = 8, UPLOAD = 16 };
    static const uint8_t uses[256] = {
        [4] = DRAW, [5] = DRAW, [6] = DRAW, [0xea] = UPLOAD,
        [0x9c] = TARGET, [0x9d] = TARGET, [0xd2] = TARGET,
        [0x1e] = TEXTURE, [0xd3] = TEXTURE, [0xa0] = TEXTURE,
        [0xa8] = TEXTURE, [0xc3] = TEXTURE, [0xb8] = TEXTURE, [0xc5] = TEXTURE,
        [0xb4] = TRACK, [0xb5] = TRACK, [0xee] = TRACK, [0xec] = TRACK,
        [0xd5] = TRACK, [0x24] = TRACK, [0x23] = TRACK, [0xde] = TRACK, [0xc2] = TRACK, [0xdd] = TRACK, [0xe9] = TRACK,
    };
    uint32_t r[256];
    memset(r, 0, sizeof r);
    memset(p, 0, sizeof *p); u->uploads = 0;
    target &= 0x1fffffu;
    KzPass *now = NULL;
    int new_target = 1, new_texture = 1;
    for (uint32_t i = 0; i < words; ++i) {
        if (!(i & 7u)) __builtin_prefetch(list + i + KZ_LIST_AHEAD);
        const uint32_t op = list[i] >> 24, val = list[i] & 0xffffffu;
        const uint32_t use = uses[op];
        if (!use) continue;
        if (use != DRAW) {
            if (use == UPLOAD) {
                const uint32_t bytes = val & 1u ? 4u : 2u, pitch = (r[0xb5] & 0x7ffu) * bytes, row = ((r[0xee] & 1023u) + 1u) * bytes, rows = (r[0xee] >> 10 & 1023u) + 1u;
                if ((r[0xb5] & 0x0f0000u) != 0x040000u) continue;
                if (u->uploads == KZ_UPLOADS) { p->passes = 0; return; }
                const uint32_t to = ((r[0xb4] & 0x1ffff0u) + (r[0xec] >> 10 & 1023u) * pitch + (r[0xec] & 1023u) * bytes) & 0x1fffffu;
                u->upload[u->uploads].at = i; u->upload[u->uploads].from = to; u->upload[u->uploads++].to = to + pitch * (rows - 1u) + row;
                continue;
            }
            if (r[op] == val) continue;
            r[op] = val;
            new_target |= use == TARGET;
            new_texture |= use == TEXTURE;
            continue;
        }
        if (new_target) {
            const uint32_t to = r[0x9c] & 0x1ffff0u, stride = r[0x9d] & 0x7fcu, psm = r[0xd2] & 3u;
            new_target = 0;
            if (!now || now->target != to || (to != target && (now->stride != stride || now->psm != psm))) {
                if (p->passes == KZ_PASSES) { p->passes = 0; return; }
                now = &p->pass[p->passes++];
                now->begin = i; now->target = to; now->stride = stride; now->psm = psm; now->main = to == target;
                now->canvas = KZ_CANVASES;
                new_texture = 1;
            }
        }
        {
            const uint32_t w = (r[0xd5] & 1023u) + 1u, h = (r[0xd5] >> 10 & 1023u) + 1u;
            if (w > now->w) now->w = (uint16_t)w;
            if (h > now->h) now->h = (uint16_t)h;
            if (!(r[0xd3] & 1u) && ((r[0x24] & 1u) || ((r[0x23] & 1u) && (r[0xde] & 7u) != 1u))) now->deep = 1;
            if (!now->main && now->psm && !(r[0xd3] & 1u) && (r[0x24] & 1u) && (r[0xdd] & 0x070707u) && (r[0xe9] & 255u) != 255u) now->stencil = 1;
        }
        now->end = i + 1u; /* what comes between two passes is before the second */
        if (new_texture) {
            new_texture = 0;
            if (!(r[0x1e] & 1u) || (r[0xd3] & 1u) || (r[0xa8] & 0x0f0000u) != 0x040000u || (r[0xc2] & 1u)) continue;
            const uint32_t a = r[0xa0] & 0x1ffff0u, width = r[0xa8] & 0x7ffu, format = r[0xc3] & 15u, across = 1u << (r[0xb8] & 15u);
            uint32_t k = 0, looks = 0;
            if (format >= 5u && format < 8u && !(r[0xc0] & 3u)) for (uint32_t psm = 0; psm < 4u; ++psm) looks |= (uint32_t)(kz_beside_look(psm, format == 5u ? width / 2u : width, r, NULL) != 0) << psm;
            while (k < now->reads && !(now->read[k].address == a && now->read[k].width == width && now->read[k].format == format)) ++k;
            if (k == KZ_READS) continue;
            if (k == now->reads) { now->read[k] = (KzRead){ i, a, width, format, across, KZ_FROM_NONE, (uint8_t)looks }; ++now->reads; }
            else {
                now->read[k].looks |= (uint8_t)looks;
                if (across > now->read[k].across) now->read[k].across = across;
            }
        }
    }
    if (!now) return;
    if (mem) kz_plan_copied(p, u, list, words, mem);
    /* Who made each texture: the newest that drew there, if no transfer came after it. */
    uint32_t mains = 0;
    for (uint32_t i = 0; i < p->passes; ++i) {
        KzPass *q = &p->pass[i];
        for (uint32_t k = 0; k < q->reads; ++k) {
            KzRead *d = &q->read[k];
            const uint32_t line = d->across * kz_pass_wide(d->format & 3u);
            for (uint32_t j = i; j--; ) {
                const KzPass *w = &p->pass[j];
                if (w->main) {
                    if (q->main || d->address < w->target || d->address - w->target >= w->stride * kz_pass_wide(w->psm) * 272u) continue;
                    d->from = KZ_FROM_MAIN;
                    break;
                }
                if (kz_plan_column(w, d) < 0) continue;
                if (!kz_plan_covered(u, d->address, line, w->end, d->at)) d->from = (uint8_t)j;
                break;
            }
        }
        mains += q->main;
    }
    if (!mains) { p->passes = 0; return; }
    /* What the main picture needs, and what that needs. */
    for (uint32_t i = p->passes; i--; ) {
        KzPass *q = &p->pass[i];
        if (q->main) q->wanted = 1;
        if (!q->wanted) continue;
        for (uint32_t k = 0; k < q->reads; ++k) if (q->read[k].from < KZ_PASSES) {
            const KzPass *w = &p->pass[q->read[k].from];
            for (uint32_t j = 0; j <= q->read[k].from; ++j) { /* and all it was drawn on, or beside it in the same texture */
                KzPass *o = &p->pass[j];
                const uint32_t wide = kz_pass_wide(w->psm), low = q->read[k].address < w->target ? q->read[k].address : w->target;
                if (!o->main && o->psm == w->psm && o->stride == w->stride && o->target >= low && o->target < q->read[k].address + q->read[k].across * wide) {
                    o->wanted = 1;
                    if (q->read[k].format && q->read[k].format < 4u && o->stencil) o->store_alpha = 1;
                }
            }
        }
    }
    /* Those that need nothing of the main picture are drawn before it: leaving that and going on
     * costs the GPU its color, depth and stencil once out and once in. */
    int any_early = 0;
    for (uint32_t i = 0; i < p->passes; ++i) {
        KzPass *q = &p->pass[i];
        int early = !q->main && q->wanted;
        for (uint32_t k = 0; k < q->reads && early; ++k) early = q->read[k].from == KZ_FROM_NONE || (q->read[k].from < KZ_PASSES && p->pass[q->read[k].from].early);
        for (uint32_t j = 0; j < i && early; ++j) {
            const KzPass *o = &p->pass[j];
            if (!o->wanted) continue;
            if (!o->main && !o->early && kz_plan_together(o, q)) early = 0; /* it was drawn on */
            for (uint32_t k = 0; k < o->reads && early && !o->early; ++k) early = o->read[k].from >= KZ_PASSES || !kz_plan_together(&p->pass[o->read[k].from], q); /* or read as it was */
        }
        q->early = (uint8_t)early; any_early |= early;
    }
    if (any_early) {
        uint64_t was = 0;
        for (uint32_t i = 0; i < p->passes; ++i) was |= (uint64_t)p->pass[i].wanted << i;
        kz_plan_place(p, u);
        if (p->more) { /* they need their canvases for too long that way */
            for (uint32_t i = 0; i < p->passes; ++i) { p->pass[i].wanted = was >> i & 1u; p->pass[i].early = p->pass[i].keeps = 0; p->pass[i].x = 0; p->pass[i].canvas = KZ_CANVASES; }
            p->more = 0;
            any_early = 0;
        }
    }
    if (!any_early) kz_plan_place(p, u);
    for (uint32_t i = 0; i < p->passes; ++i) if (p->pass[i].canvas < KZ_CANVASES) {
        const KzPass *q = &p->pass[i];
        uint32_t *w = &p->wide[q->canvas], *h = &p->high[q->canvas];
        if (q->x + q->w > *w) *w = q->x + q->w < KZ_CANVAS_W ? (uint32_t)q->x + q->w : KZ_CANVAS_W;
        if (q->h > *h) *h = q->h < KZ_CANVAS_H ? q->h : KZ_CANVAS_H;
    }
    for (uint32_t i = 0; i < p->passes; ++i) for (uint32_t k = 0; k < p->pass[i].reads; ++k) {
        KzRead *d = &p->pass[i].read[k];
        if (d->from < KZ_PASSES && p->pass[d->from].canvas == KZ_CANVASES) d->from = KZ_FROM_NONE;
    }
}
/* The canvas a texture of pass `i` comes from: its place there in `column`. NULL: from none. */
static inline const KzPass *kz_plan_canvas(const KzPlan *p, uint32_t i, const uint32_t *r, uint32_t *column) {
    const KzPass *q = &p->pass[i];
    if (!(r[0x1e] & 1u) || (r[0xd3] & 1u) || (r[0xa8] & 0x0f0000u) != 0x040000u || (r[0xc2] & 1u)) return NULL;
    for (uint32_t k = 0; k < q->reads; ++k) {
        const KzRead *d = &q->read[k];
        if (d->from >= KZ_PASSES || d->address != (r[0xa0] & 0x1ffff0u) || d->width != (r[0xa8] & 0x7ffu) || d->format != (r[0xc3] & 15u)) continue;
        *column = p->pass[d->from].x + (uint32_t)kz_plan_column(&p->pass[d->from], d);
        return &p->pass[d->from];
    }
    return NULL;
}
/* Does pass `i` read the main picture there? */
static inline int kz_plan_main(const KzPlan *p, uint32_t i, const uint32_t *r) {
    const KzPass *q = &p->pass[i];
    for (uint32_t k = 0; k < q->reads; ++k)
        if (q->read[k].from == KZ_FROM_MAIN && q->read[k].address == (r[0xa0] & 0x1ffff0u) && q->read[k].width == (r[0xa8] & 0x7ffu) && q->read[k].format == (r[0xc3] & 15u)) return 1;
    return 0;
}
#endif
