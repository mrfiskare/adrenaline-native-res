/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reads a frame that the plugin wrote on the Vita (kz_live_dump) and looks for what went wrong
 * there: groups it once more here and compares, then looks at every triangle the Vita was to
 * draw. Prints numbers only. With a second name it also writes the frame as a recording for
 * the test app. A dump holds a game's own data: it stays where it was made.
 * gcc -std=gnu11 -O1 -I. dump_check.c -o dump_check -lm; dump_check frame0.bin [frame0.kzm] */
#include "kz_state.h"
#include "kz_cull.h"
#include <stdio.h>
#include <stdlib.h>

enum { RAM = 64 * 1024 * 1024, ROOM = 1 << 20 };
static uint8_t *ram, *kept, *vram;
static uint32_t h[16];
static KzGroup *theirs, mine[16384];
static uint32_t *list, *their_pool, my_pool[1u << 22];
static uint16_t *their_index, my_index[ROOM];
static uint8_t *their_corner, my_corner[ROOM];
static KzWork work;
static KzTransfer transfers[4096];
static KzPlan plan;
static KzUploads uploads;

static void *part(FILE *f, uint32_t bytes) {
    void *p = calloc(1, bytes + 64u);
    if (!p || fread(p, 1, bytes, f) != bytes) { printf("the file is too short\n"); exit(1); }
    return p;
}
static void recording(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { printf("can't write %s\n", path); return; }
    const uint32_t memory = h[1] > 0x480000u ? h[1] : 0x480000u;
    const uint32_t head[8] = { 0x314d5a4bu, memory, 272u, h[2] + 2u, 0, 0, h[3], h[3] };
    uint8_t *m = calloc(1, memory);
    uint32_t *const l = (uint32_t *)(void *)m;
    uint32_t own = 0;
    memcpy(m, ram, h[1]); memcpy(m, list, h[2] * 4u); l[h[2]] = 0x0f000000u; l[h[2] + 1u] = 0x0c000000u; memcpy(m + 0x400000u, kept, h[8]);
    for (uint32_t i = 0; i < h[2]; ++i) {
        const uint32_t op = l[i] >> 24;
        if (op == 0x10u) { own = (l[i] >> 16 & 15u) == 12u; if (own) l[i] = 0x10080000u; }
        else if ((op == 1u || op == 2u) && own) l[i] |= 0x400000u;
    }
    static uint32_t black[480 * 272];
    fwrite(head, sizeof head, 1, f); fwrite(m, 1, memory, f); fwrite(vram, 1, h[15], f); fwrite(black, sizeof black, 1, f);
    fclose(f); free(m);
}

int main(int n, char **a) {
    FILE *f = n > 1 ? fopen(a[1], "rb") : NULL;
    if (!f || fread(h, sizeof h, 1, f) != 1 || h[0] != 0x31445a4bu || h[1] > RAM || h[11] != sizeof(KzGroup)) { printf("not a frame of this build\n"); return 1; }
    ram = calloc(1, RAM);
    const uint32_t *const marks = part(f, h[13]);
    for (uint32_t p = 0; p < h[13] * 8u; ++p) if ((marks[p >> 5] >> (p & 31u) & 1u) && fread(ram + p * h[12], 1, h[12], f) != h[12]) { printf("the file is too short\n"); return 1; }
    list = part(f, h[2] * 4u); theirs = part(f, h[4] * h[11]); their_pool = part(f, h[5] * 4u);
    their_index = part(f, h[6] * 2u); their_corner = part(f, h[7]); kept = part(f, h[8]); vram = part(f, h[15]);
    printf("frame %u: list %u, groups %u, pool %u, indices %u, corners %u, pages %u\n", h[14], h[2], h[4], h[5], h[6], h[7], h[9]);
    if (n > 2) recording(a[2]);

    KzOut o = { transfers, 4096, mine, 16384, my_index, ROOM, my_pool, 1u << 22, my_corner, ROOM, NULL, kept, h[8], &plan };
    KzStats s;
    KzCull c = { 0 };
    const KzVertices memory = { ram, kept, h[10], h[1], KZ_OWN_BASE, h[8] };
    kz_plan(&plan, &uploads, list, h[2], h[3], &memory);
    kz_group(list, h[2], ram, h[1], h[10], h[3], 1, &work, &o, &s);
    uint32_t given[16384];
    for (uint32_t i = 0; i < s.groups; ++i) given[i] = mine[i].count;
    kz_cull(&o, &s, ram, h[1], h[10], calloc(1, sizeof(KzMeshes)), &c); /* as the Vita does, but with nothing kept from earlier frames */
    printf("here: groups %u, pool %u, indices %u, corners %u; left out %u of %u\n", s.groups, s.pool_words, s.indices, s.corner_bytes, c.left_out, c.looked);

    uint32_t differ = 0, listed = 0;
    for (uint32_t i = 0; i < s.groups && i < h[4]; ++i) {
        const KzGroup *x = &theirs[i], *y = &mine[i];
        const int layout = x->first != y->first || x->base != y->base || x->vtype != y->vtype || x->step != y->step || x->kind != y->kind || x->at != y->at;
        const int state = !layout && (memcmp(their_pool + x->state, my_pool + y->state, KZ_POOL_STATE * 4u) || memcmp(their_pool + x->matrices, my_pool + y->matrices, 208u));
        const int cut = x->near != y->near || x->near_end != y->near_end;
        if (layout || state || cut || x->count != y->count) {
            ++differ;
            if (listed++ < 40u) printf("DIFFERS group %u at %u kind %u/%u vtype %06x/%06x base %08x/%08x step %u/%u first %u/%u count %u/%u of %u near %u-%u/%u-%u state %d\n", i, x->at, x->kind, y->kind, x->vtype, y->vtype, x->base, y->base,
                x->step, y->step, x->first, y->first, x->count, y->count, given[i], x->near, x->near_end, y->near, y->near_end, state);
        }
    }
    printf("groups that differ: %u\n", differ);

    /* How the picture is put together: each run of draws into one place, and what it reads. */
    printf("COPY words %u..%u\n", plan.copy, plan.copy_end);
    for (uint32_t i = 0; i < plan.passes; ++i) {
        const KzPass *p = &plan.pass[i];
        printf("PASS %u words %u..%u into %06x width %u format %u reach %ux%u deep %u main %u wanted %u canvas %u x %u keeps %u early %u:", i, p->begin, p->end, p->target, p->stride, p->psm, p->w, p->h, p->deep, p->main, p->wanted, p->canvas, p->x, p->keeps, p->early);
        for (uint32_t k = 0; k < p->reads; ++k) printf(" %06x format %u width %u across %u from %u,", p->read[k].address, p->read[k].format, p->read[k].width, p->read[k].across, p->read[k].from);
        printf("\n");
    }
    for (uint32_t i = 0, shown = 0, last = ~0u; i < s.groups; ++i) { /* every draw with a picture in video memory as its texture, and the first two after it */
        const uint32_t *r = my_pool + mine[i].state;
        int reads = 0; /* a picture of this frame, not one the game has brought there */
        for (uint32_t k = 0; k < plan.passes && (r[0x1e] & 1u) && !(r[0xd3] & 1u) && (r[0xa8] & 0x0f0000u) == 0x040000u; ++k)
            reads |= (r[0xa0] & 0x1ffff0u) - plan.pass[k].target < plan.pass[k].stride * kz_pass_wide(plan.pass[k].psm) * plan.pass[k].h;
        if (reads) last = i;
        if (last == ~0u || i - last > 2u || shown++ > 60u) continue;
        printf("STATE group %u at %u kind %u vtype %06x count %u of %u aux %u:", i, mine[i].at, mine[i].kind, mine[i].vtype, mine[i].count, given[i], mine[i].aux);
        static const uint8_t names[] = { 0x1e, 0xa0, 0xa8, 0xb8, 0xc0, 0xc2, 0xc3, 0xc6, 0xc7, 0xc9, 0xca, 0x55, 0x58, 0x21, 0xdf, 0xe0, 0xe1, 0x22, 0xdb, 0x23, 0xde, 0xe7, 0x24, 0xdc, 0xdd, 0x1f, 0x9c, 0x9d, 0xd2, 0xd4, 0xd5, 0xd3, 0xe8, 0xe9 };
        for (uint32_t k = 0; k < sizeof names; ++k) printf(" %02x=%06x", names[k], r[names[k]]);
        printf("\n");
        if (mine[i].kind == KZ_TRIANGLES) continue;
        KzFormat f1; kz_format(mine[i].vtype, &f1);
        for (uint32_t k = 0; k < 6u && k < given[i]; ++k) {
            const uint8_t *q = my_corner + mine[i].base + my_index[mine[i].first + k] * mine[i].step;
            printf("   ");
            for (uint32_t b = 0; b < mine[i].size; ++b) printf("%02x", q[b]);
            printf("\n");
        }
    }
    /* The list around the first draws of each vertex type: the commands, without the matrices' numbers. */
    {
        uint32_t vt = ~0u, seen[64], kinds = 0;
        for (uint32_t i = 0; i < h[2]; ++i) {
            const uint32_t op = list[i] >> 24;
            if (op == 0x12u) vt = list[i] & 0xffffffu;
            if (op < 4u || op > 6u) continue;
            uint32_t q = 0;
            while (q < kinds && seen[q] != vt) ++q;
            if (q < kinds || kinds == 64u) continue;
            seen[kinds++] = vt;
            printf("LIST %06x at %u:", vt, i);
            for (uint32_t k = i > 120u ? i - 120u : 0u; k < i + 24u && k < h[2]; ++k) printf(" %08x", list[k]);
            printf("\n");
        }
    }

    /* What the Vita was to draw, with its own numbers. `flat`: drawn as if all corners were in front. */
    KzOut t = o;
    t.groups = theirs; t.index = their_index; t.pool = their_pool; t.corner = their_corner; t.corner_cap = h[7];
    /* What lies over the picture: every flat draw that spans most of it, and the frame's last draws. */
    for (uint32_t i = 0; i < h[4]; ++i) {
        const KzGroup *g = &theirs[i];
        const uint32_t *const r = their_pool + g->state;
        float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f }, depth = 0;
        uint32_t color = 0, room = h[7] - g->base;
        if ((g->vtype >> 23 & 1u) && g->count) {
            const uint8_t *const base = g->kind == KZ_TRIANGLES ? kz_there(&t, ram, h[1], h[10], g->base, &room) : their_corner + g->base;
            KzFormat f; kz_format(g->vtype, &f);
            for (uint32_t k = 0; base && k < g->count; ++k) {
                const uint32_t at = (uint32_t)their_index[g->first + k] * g->step;
                if (at + g->size > room) break;
                for (uint32_t j = 0; j < 3u; ++j) {
                    float v = 0;
                    if (f.unit[3] == 4u) memcpy(&v, base + at + f.position + j * 4u, 4);
                    else if (f.unit[3] == 2u) { int16_t n1; memcpy(&n1, base + at + f.position + j * 2u, 2); v = j == 2u ? (float)(uint16_t)n1 : n1; }
                    if (j == 2u) depth = v; else { if (v < lo[j]) lo[j] = v; if (v > hi[j]) hi[j] = v; }
                }
                if (f.color != 0xffffu) memcpy(&color, base + at + f.color, (g->vtype >> 2 & 7u) == 7u ? 4 : 2);
            }
        }
        const int big = hi[0] - lo[0] >= 240.0f && hi[1] - lo[1] >= 136.0f;
        if (!big && i + 24u < h[4]) continue;
        printf("OVER group %u of %u at %u kind %u vtype %06x count %u aux %u from %.0f,%.0f to %.0f,%.0f depth %.0f color %08x:", i, h[4], g->at, g->kind, g->vtype, g->count, g->aux, lo[0], lo[1], hi[0], hi[1], depth, color);
        static const uint8_t names[] = { 0xd3, 0x1e, 0xa0, 0xa8, 0xc3, 0xc9, 0x55, 0x58, 0x21, 0xdf, 0xe0, 0xe1, 0x22, 0xdb, 0x23, 0xde, 0xe7, 0x24, 0xdc, 0x1f, 0x9c, 0xd2, 0xd4, 0xd5, 0xe8, 0xe9 };
        for (uint32_t k = 0; k < sizeof names; ++k) printf(" %02x=%06x", names[k], r[names[k]]);
        printf("\n");
    }
    uint32_t bad = 0, near = 0, wide = 0;
    listed = 0;
    for (uint32_t i = 0; i < h[4]; ++i) {
        const KzGroup *g = &theirs[i];
        if (!g->count || (g->vtype >> 23 & 1u) || g->kind == KZ_LINES || g->kind == KZ_SPRITES) continue;
        uint32_t room = h[7] - g->base;
        const uint8_t *const base = g->kind == KZ_TRIANGLES ? kz_there(&t, ram, h[1], h[10], g->base, &room) : their_corner + g->base;
        const uint32_t *const r = their_pool + g->state;
        KzCullView v;
        kz_cull_view(r, their_pool + g->matrices, their_pool + g->bone, g->vtype, &v);
        uint32_t here_bad = 0, here_near = 0, here_wide = 0, first_bad = 0;
        for (uint32_t k = 0; base && k + 3u <= g->count; k += 3u) {
            KzCullCorner q[3];
            int out = 0;
            for (uint32_t j = 0; j < 3u; ++j) {
                const uint32_t at = (uint32_t)their_index[g->first + k + j] * g->step;
                if (at + g->size > room) { out = 1; break; }
                q[j] = kz_cull_corner(&v, base + at);
            }
            if (out) { if (!here_bad++) first_bad = k; continue; }
            int cut = k >= g->near && k < g->near_end;
            for (uint32_t e = 0; e < KZ_CLEAR && g->clear[2u * e + 1u]; ++e) if (k / 3u >= g->clear[2u * e] && k / 3u < g->clear[2u * e + 1u]) cut = 0;
            const int behind = kz_near(q);
            here_near += (uint32_t)(behind != 0);
            if (behind && !cut) { if (!here_bad++) first_bad = k; }
            if (!behind) {
                float low = 1e30f, high = -1e30f;
                for (uint32_t j = 0; j < 3u; ++j) { const float x = q[j].x / q[j].w; if (x < low) low = x; if (x > high) high = x; }
                here_wide += high - low > 480.0f;
            }
        }
        bad += here_bad; near += here_near; wide += here_wide;
        static uint32_t seen[64], kinds;
        uint32_t q = 0;
        while (q < kinds && seen[q] != g->vtype) ++q;
        if (q == kinds && kinds < 64u) { /* one group of each vertex type closely */
            seen[kinds++] = g->vtype;
            const uint32_t *const m = their_pool + g->matrices, *const b = their_pool + g->bone;
            printf("FORMAT %06x group %u at %u base %08x size %u step %u kind %u bones %u count %u offsets w%d t%d c%d n%d p%d\n", g->vtype, i, g->at, g->base, g->size, g->step, g->kind, g->bones, g->count,
                (int)(int16_t)v.f.weight, (int)(int16_t)v.f.texcoord, (int)(int16_t)v.f.color, (int)(int16_t)v.f.normal, (int)(int16_t)v.f.position);
            static const struct { const char *name; uint32_t at, n; } part[3] = { { "world", 0, 12 }, { "view", 12, 12 }, { "projection", 24, 16 } };
            for (uint32_t k = 0; k < 3u; ++k) { printf("   %s", part[k].name); for (uint32_t j = 0; j < part[k].n; ++j) printf(" %.5g", kz_f24(m[part[k].at + j])); printf("\n"); }
            for (uint32_t k = 0; k < g->bones; ++k) { printf("   bone %u", k); for (uint32_t j = 0; j < 12u; ++j) printf(" %.5g", kz_f24(b[12u * k + j])); printf("\n"); }
            for (uint32_t k = 0; k < 6u && k < g->count; ++k) {
                const uint32_t id = their_index[g->first + k], at = id * g->step;
                if (at + g->size > room) { printf("   corner %u: index %u outside\n", k, id); continue; }
                const KzCullCorner q = kz_cull_corner(&v, base + at);
                printf("   corner %u: index %u position %g %g %g", k, id, kz_cull_number(base + at + v.f.position, g->vtype >> 7 & 3u), kz_cull_number(base + at + v.f.position + v.f.unit[3], g->vtype >> 7 & 3u), kz_cull_number(base + at + v.f.position + 2u * v.f.unit[3], g->vtype >> 7 & 3u));
                for (uint32_t w = 0; w < g->bones; ++w) printf(" weight %g", kz_cull_part(base + at + v.f.weight + w * v.f.unit[0], g->vtype >> 9 & 3u));
                printf(" -> screen %.1f %.1f w %g\n", q.x / q.w - 1808.0f, q.y / q.w - 1912.0f, q.w);
            }
        }
        if ((here_bad || here_near || here_wide) && listed++ < 60u) {
            printf("group %u at %u kind %u vtype %06x count %u step %u near %u-%u clips %u func %u write %u tex %u:%u map %u light %u bones %u: cut %u, wrong %u (first %u), wide %u\n", i, g->at, g->kind, g->vtype, g->count, g->step, g->near, g->near_end,
                r[0x1c] & 1u, r[0xde] & 7u, r[0xe7] & 1u, r[0x1e] & 1u, r[0xc3] & 15u, r[0xc0] & 3u, r[0x17] & 1u, g->bones, here_near, here_bad, first_bad, here_wide);
            for (uint32_t j = 0; j < 3u && here_bad; ++j) {
                const uint32_t at = (uint32_t)their_index[g->first + first_bad + j] * g->step;
                if (at + g->size > room) { printf("   corner %u lies outside the memory\n", j); continue; }
                const KzCullCorner q = kz_cull_corner(&v, base + at);
                printf("   corner %u: x %g y %g z %g w %g near %g far %g\n", j, q.x, q.y, q.z, q.w, q.near, q.far);
            }
        }
    }
    printf("triangles the near plane cuts: %u, of them NOT marked so: %u, wider than the screen: %u\n", near, bad, wide);
    const uint32_t *const p = h[4] ? their_pool + theirs[h[4] / 2u].state : NULL;
    if (p) printf("viewport %06x %06x %06x %06x %06x %06x offset %06x %06x depths %06x %06x\n", p[0x42], p[0x43], p[0x44], p[0x45], p[0x46], p[0x47], p[0x4c], p[0x4d], p[0xd6], p[0xd7]);
    return 0;
}
