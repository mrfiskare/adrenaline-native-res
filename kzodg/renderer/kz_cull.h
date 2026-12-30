// SPDX-License-Identifier: GPL-3.0-or-later
/* Triangles the PSP leaves out. Its screen has 4096 x 4096 places, the picture is a
 * window in it: a triangle with a corner outside is not drawn at all. Without
 * clipping the same goes for a corner outside the depths 0..65535; with it, the near
 * plane cuts first, and the new corners count. Games rely on it for what is behind
 * or beside the camera. */
#pragma once

#include "kz_state.h"

typedef struct { uint32_t groups, looked, left_out, known, scanned; } KzCull; /* looked: triangles; known: groups their box was enough for */

/* The boxes of the meshes a game draws again and again: most are inside the limits
 * as a whole, or outside, and need no look at their triangles. A box is made anew when
 * one of three of its vertices has moved, and every KZ_BOX_AGE pictures. */
enum { KZ_BOXES = 2048 /* a power of 2 */, KZ_BOX_TRIES = 8, KZ_BOX_AGE = 32 };
typedef struct {
    uint32_t base, mesh, vtype, made, used;
    uint32_t first, count, step;
    uint32_t at[3], hash;     /* the vertices looked at each time */
    float middle[3], half[3]; /* of the model's positions, scaled */
    uint8_t usable;           /* no index out of memory, weights that make a whole */
} KzBox;
typedef struct { KzBox box[KZ_BOXES]; uint32_t picture; } KzBoxes;

typedef struct { float x, y, z, w, near; } KzCullCorner; /* the screen's x, y and depth times w; near: below 0 is behind the near plane */

typedef struct {
    float row[5][4];         /* x, y, z, w, near of a model position */
    float bone[8][3][4];
    KzFormat f;
    uint32_t vtype, bones;
    float scale, weigh;
} KzCullView;

static inline float kz_cull_number(const uint8_t *p, uint32_t type) { /* 1: 8, 2: 16 bits, 3: float */
    if (type == 1u) return (float)*(const int8_t *)p;
    if (type == 2u) { int16_t v; memcpy(&v, p, 2); return (float)v; }
    float v; memcpy(&v, p, 4); return v;
}
static inline float kz_cull_part(const uint8_t *p, uint32_t type) {
    if (type == 1u) return (float)*p / 128.0f;
    if (type == 2u) { uint16_t v; memcpy(&v, p, 2); return (float)v / 32768.0f; }
    float v; memcpy(&v, p, 4); return v;
}

static inline void kz_cull_view(const uint32_t *r, const uint32_t *m, const uint32_t *bone, uint32_t vtype, KzCullView *v) {
    static const float weigh[4] = { 0.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    float world[3][4], view[3][4], vw[3][4], proj[4][4], all[5][4];
    for (unsigned a = 0; a < 4u; ++a) for (unsigned c = 0; c < 4u; ++c) proj[a][c] = kz_f24(m[24u + 4u * c + a]);
    for (unsigned c = 0; c < 4u; ++c) {
        for (unsigned a = 0; a < 3u; ++a) all[a][c] = kz_f24(r[0x42u + a]) * proj[a][c] + kz_f24(r[0x45u + a]) * proj[3][c];
        all[3][c] = proj[3][c];
        all[4][c] = proj[2][c] + proj[3][c];
    }
    kz_rows3(world, m); kz_rows3(view, m + 12);
    kz_rows(vw, (const float (*)[4])view, 3u, (const float (*)[4])world);
    kz_rows(v->row, (const float (*)[4])all, 5u, (const float (*)[4])vw);
    kz_format(vtype, &v->f);
    v->vtype = vtype;
    v->scale = weigh[vtype >> 7 & 3u];
    v->bones = v->f.weight == 0xffffu ? 0u : (vtype >> 14 & 7u) + 1u;
    for (uint32_t b = 0; b < v->bones; ++b) kz_rows3(v->bone[b], bone + 12u * b);
}

static inline KzCullCorner kz_cull_corner(const KzCullView *v, const uint8_t *vertex) {
    const uint32_t pt = v->vtype >> 7 & 3u;
    float p[3], q[3];
    for (unsigned i = 0; i < 3u; ++i) p[i] = kz_cull_number(vertex + v->f.position + i * v->f.unit[3], pt) * v->scale;
    if (v->bones) {
        q[0] = q[1] = q[2] = 0.0f;
        for (uint32_t b = 0; b < v->bones; ++b) {
            const float w = kz_cull_part(vertex + v->f.weight + b * v->f.unit[0], v->vtype >> 9 & 3u);
            for (unsigned i = 0; i < 3u; ++i) q[i] += w * (v->bone[b][i][0] * p[0] + v->bone[b][i][1] * p[1] + v->bone[b][i][2] * p[2] + v->bone[b][i][3]);
        }
        memcpy(p, q, sizeof p);
    }
    float o[5];
    for (unsigned i = 0; i < 5u; ++i) o[i] = v->row[i][0] * p[0] + v->row[i][1] * p[1] + v->row[i][2] * p[2] + v->row[i][3];
    return (KzCullCorner){ o[0], o[1], o[2], o[3], o[4] };
}
static inline int kz_cull_out(const KzCullCorner *c, int clips) {
    const float o = 1.0f / c->w, x = c->x * o, y = c->y * o, z = c->z * o;
    return !(x >= 0.0f && y >= 0.0f && x < 4096.0f && y < 4096.0f && (clips || (z >= 0.0f && z < 65536.0f)));
}
static inline int kz_cull_triangle(const KzCullCorner c[3], int clips) {
    int behind = 0;
    if (clips) for (int i = 0; i < 3; ++i) behind |= (c[i].near < 0.0f) << i;
    if (behind == 7) return 1;
    for (int i = 0; i < 3; ++i) {
        const int j = (i + 1) % 3, a = behind >> i & 1, b = behind >> j & 1;
        if (!a && kz_cull_out(&c[i], clips)) return 1;
        if (a == b) continue;
        const float t = c[i].near / (c[i].near - c[j].near);
        const KzCullCorner n = { c[i].x + t * (c[j].x - c[i].x), c[i].y + t * (c[j].y - c[i].y), c[i].z + t * (c[j].z - c[i].z), c[i].w + t * (c[j].w - c[i].w), 0.0f };
        if (kz_cull_out(&n, clips)) return 1;
    }
    return 0;
}

/* The few vertices that tell whether a mesh has moved. */
static inline uint32_t kz_box_hash(const KzCullView *v, const uint8_t *base, const uint32_t at[3]) {
    uint32_t h = 0, w[3];
    const uint32_t bytes = 3u * v->f.unit[3];
    for (unsigned i = 0; i < 3u; ++i) {
        w[0] = w[1] = w[2] = 0;
        memcpy(w, base + at[i] + v->f.position, bytes);
        for (unsigned k = 0; k < 3u; ++k) h = (h ^ w[k]) * 0x9e3779b1u ^ h >> 15;
    }
    return h;
}
static inline void kz_box_make(KzBox *b, const KzGroup *g, const KzCullView *v, const uint8_t *base, uint32_t room, const uint16_t *index) {
    float low[3] = { 1e30f, 1e30f, 1e30f }, high[3] = { -1e30f, -1e30f, -1e30f };
    uint32_t seen[64];
    memset(seen, 255, sizeof seen);
    b->usable = 0;
    b->at[0] = b->at[1] = b->at[2] = 0;
    for (uint32_t k = 0; k < g->count; ++k) {
        const uint32_t id = index[k], slot = (id ^ id >> 6) & 63u;
        if (seen[slot] == id) continue;
        seen[slot] = id;
        const uint32_t at = id * g->step;
        if (at + g->size > room) return;
        const uint8_t *p = base + at;
        for (unsigned i = 0; i < 3u; ++i) {
            const float x = kz_cull_number(p + v->f.position + i * v->f.unit[3], v->vtype >> 7 & 3u) * v->scale;
            if (!(x > -1e20f && x < 1e20f)) return;
            if (x < low[i]) low[i] = x;
            if (x > high[i]) high[i] = x;
        }
        float all = v->bones ? 0.0f : 1.0f;
        for (uint32_t w = 0; w < v->bones; ++w) {
            const float part = kz_cull_part(p + v->f.weight + w * v->f.unit[0], v->vtype >> 9 & 3u);
            if (!(part >= 0.0f)) return;
            all += part;
        }
        if (!(all > 0.99f && all < 1.01f)) return;
    }
    if (g->count) { b->at[0] = index[0] * (uint32_t)g->step; b->at[1] = index[g->count / 2u] * (uint32_t)g->step; b->at[2] = index[g->count - 1u] * (uint32_t)g->step; }
    for (unsigned i = 0; i < 3u; ++i) { b->middle[i] = (low[i] + high[i]) * 0.5f; b->half[i] = (high[i] - low[i]) * 0.5f + 1e-6f * (fabsf(low[i]) + fabsf(high[i])); }
    b->hash = kz_box_hash(v, base, b->at);
    b->usable = 1;
}
static inline KzBox *kz_box(KzBoxes *all, const KzGroup *g, const KzCullView *v, const uint8_t *base, uint32_t room, const uint16_t *index, KzCull *c) {
    uint32_t at = ((g->base ^ g->mesh * 0x9e3779b1u ^ g->vtype * 0x85ebca6bu) * 0xc2b2ae35u) >> 21 & (KZ_BOXES - 1u), old = at;
    for (uint32_t i = 0; i < KZ_BOX_TRIES; ++i, at = (at + 1u) & (KZ_BOXES - 1u)) {
        KzBox *b = &all->box[at];
        if (b->base == g->base && b->mesh == g->mesh && b->vtype == g->vtype && b->count == g->count && b->step == g->step) {
            const int young = all->picture - b->made < KZ_BOX_AGE + (at & 7u); /* not all in one picture */
            b->used = all->picture;
            if (young && (!b->usable || kz_box_hash(v, base, b->at) == b->hash)) return b;
            old = at;
            break;
        }
        if (!b->base) { old = at; break; }
        if (all->picture - b->used > all->picture - all->box[old].used) old = at;
    }
    KzBox *b = &all->box[old];
    *b = (KzBox){ .base = g->base, .mesh = g->mesh, .vtype = g->vtype, .count = g->count, .step = g->step, .made = all->picture, .used = all->picture };
    kz_box_make(b, g, v, base, room, index);
    ++c->scanned;
    return b;
}
/* What is linear in a position has its least and most in the box's corners.
 * 1: every triangle stays, -1: none does, 0: look at each. */
static inline int kz_box_fits(const KzBox *b, const KzCullView *v, int clips) {
    const float edge = 1.0f / 16.0f; /* of a PSP pixel: rounding decides nothing here */
    int stay = 1, near = 1, in_front = 1, beyond[7];
    for (int k = 0; k < 7; ++k) beyond[k] = 1;
    for (uint32_t bone = 0; bone < (v->bones ? v->bones : 1u); ++bone) {
        float row[5][4];
        if (v->bones) kz_rows(row, (const float (*)[4])v->row, 5u, (const float (*)[4])v->bone[bone]);
        else memcpy(row, v->row, sizeof row);
        const float side[7][3] = { /* x, y, z or near, w and what is added per w: at least 0 is inside */
            { 0, 1, -edge }, { 0, -1, 4096.0f - edge }, { 1, 1, -edge }, { 1, -1, 4096.0f - edge }, { 4, 1, 0 }, { 2, 1, -edge }, { 2, -1, 65536.0f - edge },
        };
        float w_middle = row[3][3], w_half = 0;
        for (int i = 0; i < 3; ++i) { w_middle += row[3][i] * b->middle[i]; w_half += fabsf(row[3][i]) * b->half[i]; }
        if (v->bones) w_half += 0.01f * (fabsf(w_middle) + w_half + fabsf(v->row[3][3])); /* weights are not quite a whole */
        if (!(w_middle - w_half > 1e-4f * (fabsf(w_middle) + w_half))) in_front = stay = 0;
        for (int k = 0; k < (clips ? 5 : 7); ++k) {
            if (!clips && k == 4) continue;
            const int from = (int)side[k][0];
            const float *a = row[from], sign = side[k][1], add = side[k][2];
            float middle = sign * a[3] + add * row[3][3], half = 0;
            for (int i = 0; i < 3; ++i) { const float f = sign * a[i] + add * row[3][i]; middle += f * b->middle[i]; half += fabsf(f) * b->half[i]; }
            if (v->bones) half += 0.01f * (fabsf(middle) + half + fabsf(sign * v->row[from][3] + add * v->row[3][3]));
            const float slack = 1e-5f * (fabsf(middle) + half);
            if (!(middle - half > slack)) { stay = 0; if (k == 4) near = 0; }
            const float out = k == 4 ? 0.0f : 2.0f * edge; /* this side of the limit's other side */
            if (!(middle + half + out * (w_middle + w_half) < -slack)) beyond[k] = 0;
        }
    }
    if (stay) return 1;
    if (clips && beyond[4]) return -1; /* all behind the near plane */
    if (in_front && near) for (int k = 0; k < (clips ? 4 : 7); ++k) if (k != 4 && beyond[k]) return -1;
    return 0;
}

/* Takes them out of the groups' indices. `boxes`: kept from picture to picture, zeros at first; NULL: look at each triangle. */
static inline void kz_cull(const KzOut *out, const KzStats *stats, const uint8_t *ram, uint32_t ram_bytes, uint32_t ram_base, KzBoxes *boxes, KzCull *c) {
    if (boxes) ++boxes->picture;
    for (uint32_t i = 0; i < stats->groups; ++i) {
        KzGroup *g = &out->groups[i];
        if (!g->count || (g->vtype >> 23 & 1u)) continue;
        if (g->kind == KZ_TRIANGLES && (g->base < ram_base || g->base - ram_base >= ram_bytes)) continue;
        const uint8_t *base = g->kind == KZ_TRIANGLES ? ram + (g->base - ram_base) : out->corner + g->base;
        const uint32_t room = g->kind == KZ_TRIANGLES ? ram_bytes - (g->base - ram_base) : out->corner_cap - g->base;
        const uint32_t *r = out->pool + g->state;
        const int clips = (int)(r[0x1c] & 1u);
        KzCullView v;
        kz_cull_view(r, out->pool + g->matrices, out->pool + g->bone, g->vtype, &v);
        KzCullCorner kept[64];
        uint32_t name[64];
        memset(name, 255, sizeof name);
        uint16_t *index = out->index + g->first;
        uint32_t n = 0;
        ++c->groups;
        if (boxes && g->kind == KZ_TRIANGLES) {
            const KzBox *b = kz_box(boxes, g, &v, base, room, index, c);
            const int fits = b->usable ? kz_box_fits(b, &v, clips) : 0;
            if (fits) {
                ++c->known;
                if (fits < 0) { c->left_out += g->count / 3u; g->count = 0; }
                continue;
            }
        }
        c->looked += g->count / 3u;
        if (g->kind == KZ_SPRITES || g->kind == KZ_LINES) { /* two corners the game gave: the first and the last */
            for (uint32_t k = 0; k + 6u <= g->count; k += 6u) {
                const KzCullCorner a = kz_cull_corner(&v, base + (uint32_t)index[k] * g->step), b = kz_cull_corner(&v, base + (uint32_t)index[k + 5u] * g->step);
                const KzCullCorner t[3] = { a, b, b };
                if (g->kind == KZ_SPRITES ? kz_cull_out(&a, clips) || kz_cull_out(&b, clips) : kz_cull_triangle(t, clips)) { ++c->left_out; continue; }
                if (n != k) memmove(index + n, index + k, 12);
                n += 6u;
            }
            g->count = n;
            continue;
        }
        for (uint32_t k = 0; k + 3u <= g->count; k += 3u) {
            KzCullCorner t[3];
            for (uint32_t j = 0; j < 3u; ++j) {
                const uint32_t id = index[k + j], at = id * g->step, slot = (id ^ id >> 6) & 63u;
                if (name[slot] != id) {
                    if (at + g->size > room) { kept[slot] = (KzCullCorner){ 0, 0, 0, 0, 0 }; }
                    else kept[slot] = kz_cull_corner(&v, base + at);
                    name[slot] = id;
                }
                t[j] = kept[slot];
            }
            if (kz_cull_triangle(t, clips)) { ++c->left_out; continue; }
            if (n != k) memmove(index + n, index + k, 6);
            n += 3u;
        }
        g->count = n;
    }
}
