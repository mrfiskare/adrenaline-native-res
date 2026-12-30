/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pictures a game draws beside its main one and then uses as textures (shadows, glows):
 * which of them the main picture needs, and where we keep them. The PSP draws them into
 * video memory it uses several times a frame, so what is there at the frame's end is no
 * use: we draw them ourselves, in the list's order, at the PSP's size. */
#ifndef KZODG_PASS_H
#define KZODG_PASS_H

#include <stdint.h>
#include <string.h>

enum { KZ_PASSES = 64, KZ_READS = 12, KZ_CANVASES = 3, KZ_CANVAS_W = 512, KZ_CANVAS_H = 272, KZ_UPLOADS = 1024, KZ_FROM_MAIN = 0xfe, KZ_FROM_NONE = 0xff };

typedef struct { uint32_t at, address, width, format, across; uint8_t from; } KzRead; /* from: a pass, or KZ_FROM_* */
typedef struct {
    uint32_t begin, end;        /* its draws, in words of the list */
    uint32_t target, stride, psm;
    KzRead read[KZ_READS]; uint32_t reads;
    uint16_t x;                 /* where its own column 0 lies in the canvas */
    uint8_t main, wanted, canvas, keeps; /* keeps: the canvas holds something already */
} KzPass;
typedef struct {
    KzPass pass[KZ_PASSES]; uint32_t passes;
    uint32_t more;              /* passes that had no canvas */
} KzPlan;
typedef struct { struct { uint32_t at, from, to; } upload[KZ_UPLOADS]; uint32_t uploads; } KzUploads; /* only while planning */

static inline uint32_t kz_pass_wide(uint32_t psm) { return psm == 3u ? 4u : 2u; }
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
    if (r->address < j->target || r->format != j->psm || r->width != j->stride || off >= j->stride * wide) return -1;
    return off / wide < KZ_CANVAS_W ? (int)(off / wide) : -1;
}

static inline void kz_plan(KzPlan *p, KzUploads *u, const uint32_t *list, uint32_t words, uint32_t target) {
    uint32_t r[256];
    memset(r, 0, sizeof r);
    memset(p, 0, sizeof *p); u->uploads = 0;
    target &= 0x1fffffu;
    KzPass *now = NULL;
    int new_target = 1, new_texture = 1;
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t op = list[i] >> 24, val = list[i] & 0xffffffu;
        if (op < 4u || op > 6u) {
            if (op == 0xeau) {
                const uint32_t bytes = val & 1u ? 4u : 2u, pitch = (r[0xb5] & 0x7ffu) * bytes, row = ((r[0xee] & 1023u) + 1u) * bytes, rows = (r[0xee] >> 10 & 1023u) + 1u;
                if ((r[0xb5] & 0x0f0000u) != 0x040000u) continue;
                if (u->uploads == KZ_UPLOADS) { p->passes = 0; return; }
                const uint32_t to = ((r[0xb4] & 0x1ffff0u) + (r[0xec] >> 10 & 1023u) * pitch + (r[0xec] & 1023u) * bytes) & 0x1fffffu;
                u->upload[u->uploads].at = i; u->upload[u->uploads].from = to; u->upload[u->uploads++].to = to + pitch * (rows - 1u) + row;
                continue;
            }
            if (r[op] == val) continue;
            r[op] = val;
            if (op == 0x9cu || op == 0x9du || op == 0xd2u) new_target = 1;
            if (op == 0x1eu || op == 0xd3u || op == 0xa0u || op == 0xa8u || op == 0xc3u || op == 0xb8u) new_texture = 1;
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
        now->end = i + 1u; /* what comes between two passes is before the second */
        if (new_texture) {
            new_texture = 0;
            if (!(r[0x1e] & 1u) || (r[0xd3] & 1u) || (r[0xa8] & 0x0f0000u) != 0x040000u || (r[0xc2] & 1u)) continue;
            const uint32_t a = r[0xa0] & 0x1ffff0u, width = r[0xa8] & 0x7ffu, format = r[0xc3] & 15u, across = 1u << (r[0xb8] & 15u);
            uint32_t k = 0;
            while (k < now->reads && !(now->read[k].address == a && now->read[k].width == width && now->read[k].format == format)) ++k;
            if (k == KZ_READS) continue;
            if (k == now->reads) { now->read[k] = (KzRead){ i, a, width, format, across, KZ_FROM_NONE }; ++now->reads; }
            else if (across > now->read[k].across) now->read[k].across = across;
        }
    }
    if (!now) return;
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
                if (!o->main && o->psm == w->psm && o->stride == w->stride && o->target >= low && o->target < q->read[k].address + q->read[k].across * wide) o->wanted = 1;
            }
        }
    }
    /* Their canvases, in the list's order. */
    struct { uint32_t base, stride, psm, last; int32_t until; } canvas[KZ_CANVASES];
    for (uint32_t c = 0; c < KZ_CANVASES; ++c) { memset(&canvas[c], 0, sizeof canvas[c]); canvas[c].until = -1; canvas[c].base = ~0u; }
    for (uint32_t i = 0; i < p->passes; ++i) {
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
            if (use == KZ_CANVASES || p->pass[canvas[c].last].target == q->target || canvas[c].last > canvas[use].last) { use = c; q->x = (uint16_t)off; q->keeps = 1; }
        }
        if (use == KZ_CANVASES) for (uint32_t c = 0; c < KZ_CANVASES && use == KZ_CANVASES; ++c) if (canvas[c].until < (int32_t)i) use = c;
        if (use == KZ_CANVASES) { ++p->more; q->wanted = 0; continue; }
        if (!q->keeps) { canvas[use].base = q->target; canvas[use].stride = q->stride; canvas[use].psm = q->psm; canvas[use].until = -1; q->x = 0; }
        canvas[use].last = i;
        q->canvas = (uint8_t)use;
        if (canvas[use].until < (int32_t)i) canvas[use].until = (int32_t)i;
        for (uint32_t j = i + 1u; j < p->passes; ++j) for (uint32_t k = 0; k < p->pass[j].reads; ++k)
            if (p->pass[j].wanted && p->pass[j].read[k].from == i && canvas[use].until < (int32_t)j) canvas[use].until = (int32_t)j;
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
