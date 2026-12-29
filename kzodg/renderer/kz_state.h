/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Turns a group's GE registers and matrices (kz_group.h) into what the
 * programs and GXM take: the uniforms of kz_vertex.cg and kz_fragment.cg, and
 * blending, depth, culling, stencil and scissor. Pure C11, without GXM, so
 * that a PC can test it. What this version can't do yet is said in `missing`,
 * never guessed silently. */
#ifndef KZODG_STATE_H
#define KZODG_STATE_H

#include "kz_group.h"
#include "kz_tex.h"
#include <math.h>

enum { /* blend factors; the GXM side has a table */
    KZ_F_ZERO, KZ_F_ONE, KZ_F_SRC_COLOR, KZ_F_INV_SRC_COLOR, KZ_F_SRC_ALPHA, KZ_F_INV_SRC_ALPHA,
    KZ_F_DST_COLOR, KZ_F_INV_DST_COLOR, KZ_F_DST_ALPHA, KZ_F_INV_DST_ALPHA,
};
enum { KZ_OP_NONE, KZ_OP_ADD, KZ_OP_SUBTRACT, KZ_OP_REVERSE, KZ_OP_MIN, KZ_OP_MAX };
enum {
    KZ_MISS_SHADE_MAP = 1, KZ_MISS_DST_ALPHA = 2, KZ_MISS_FIX_COLOR = 4, KZ_MISS_BLEND_OP = 8, KZ_MISS_SCISSOR = 16,
    KZ_MISS_MASK = 32, KZ_MISS_LOGIC = 64, KZ_MISS_COLOR_TEST = 128, KZ_MISS_FLAT = 256, KZ_MISS_MORPH = 512,
    KZ_MISS_SPRITE_3D = 1024, KZ_MISS_STENCIL_STEP = 2048, KZ_MISS_BLEND_MIX = 4096, KZ_MISS_LOD = 8192, KZ_MISS_COUNT = 14,
};

typedef struct {
    uint8_t func, tcc, fog, test, fix, lod;   /* the fragment program */
    uint8_t op, src, dst;                /* blending */
    uint8_t write_r, write_g, write_b;
    uint8_t depth_func, depth_write;     /* 0..7 as the GE counts them */
    uint8_t cull;                        /* 0 none, 1 or 2: which side goes */
    uint8_t stencil, s_func, s_ref, s_mask, s_write, s_fail, s_zfail, s_pass; /* ops as the GE counts them */
    uint8_t clear, clear_stencil;        /* clear_stencil: the vertex's alpha becomes the stencil */
    uint8_t textured, nothing;           /* nothing: draws nothing at all */
    uint16_t left, top, right, bottom;   /* PSP pixels, the last ones included */
    float uniform[5][4];                 /* test, env, fixColor, fixAlpha, lod */
    uint32_t missing;
} KzPixel;

typedef struct {
    uint8_t lights, bones, narrow, texgen; /* the vertex program */
    uint8_t draw_vectors, light_vectors;
    float draw[18][4], light[37][4];
} KzVertex;

static inline float kz_f24(uint32_t val) { uint32_t u = val << 8; float f; memcpy(&f, &u, 4); return f; }
static inline void kz_rgb(float *to, uint32_t c) { for (int i = 0; i < 3; ++i) to[i] = (float)(c >> (8 * i) & 255u) * (1.0f / 255.0f); }

static inline uint32_t kz_program_index(const KzPixel *p) { /* 0..167 */
    return (p->lod ? 80u : 0u) + (((p->func ? p->func * 2u - 1u + p->tcc : 0u) << 3) | (uint32_t)p->fog << 2 | (uint32_t)p->test << 1 | p->fix);
}

/* The part of one side's factor that GXM lacks. */
static inline uint8_t kz_factor(uint32_t f, int destination, uint32_t *missing) {
    static const uint8_t source[10] = { KZ_F_DST_COLOR, KZ_F_INV_DST_COLOR, KZ_F_SRC_ALPHA, KZ_F_INV_SRC_ALPHA, KZ_F_DST_ALPHA, KZ_F_INV_DST_ALPHA,
        KZ_F_SRC_ALPHA, KZ_F_INV_SRC_ALPHA, KZ_F_DST_ALPHA, KZ_F_INV_DST_ALPHA };
    if (f == 4u || f == 5u || f == 8u || f == 9u) *missing |= KZ_MISS_DST_ALPHA;
    if (destination && f < 2u) return f ? KZ_F_INV_SRC_COLOR : KZ_F_SRC_COLOR;
    return f < 10u ? source[f] : KZ_F_ONE;
}

static inline void kz_blend(uint32_t mode, uint32_t fix_a, uint32_t fix_b, KzPixel *p) {
    static const uint8_t ops[8] = { KZ_OP_ADD, KZ_OP_SUBTRACT, KZ_OP_REVERSE, KZ_OP_MIN, KZ_OP_MAX, KZ_OP_ADD, KZ_OP_ADD, KZ_OP_ADD };
    uint32_t src = mode & 15u, dst = mode >> 4 & 15u;
    const uint32_t op = mode >> 8 & 7u;
    float *color = p->uniform[2], *alpha = p->uniform[3];
    p->op = ops[op];
    if (op > 4u) p->missing |= KZ_MISS_BLEND_OP;
    if (op == 3u || op == 4u) { p->src = p->dst = KZ_F_ONE; return; }
    if (src > 10u) src = 10u;
    if (dst > 10u) dst = 10u;

    /* What the alpha that goes out has to be for the destination's factor. */
    int own_alpha = 0, dst_hw = -1;
    if (dst == 10u) {
        const uint32_t r = fix_b & 255u, g = fix_b >> 8 & 255u, b = fix_b >> 16 & 255u;
        if (!(fix_b & 0xffffffu)) dst_hw = KZ_F_ZERO;
        else if ((fix_b & 0xffffffu) == 0xffffffu) dst_hw = KZ_F_ONE;
        else {
            if (r != g || g != b) p->missing |= KZ_MISS_FIX_COLOR;
            own_alpha = 1; alpha[0] = 0.0f; alpha[1] = (float)(r + g + b) * (1.0f / 765.0f);
            dst_hw = KZ_F_SRC_ALPHA;
        }
    } else {
        dst_hw = kz_factor(dst, 1, &p->missing);
        if (dst == 6u || dst == 7u) { own_alpha = 1; alpha[0] = 2.0f; alpha[1] = 0.0f; }
    }
    /* The source's: by GXM if its alpha stays, else in the program. */
    int multiply = 0;
    uint8_t src_hw = KZ_F_ONE;
    color[0] = color[1] = color[2] = 1.0f; color[3] = 0.0f;
    if (src == 10u) {
        if (!(fix_a & 0xffffffu)) src_hw = KZ_F_ZERO;
        else if ((fix_a & 0xffffffu) != 0xffffffu) { kz_rgb(color, fix_a); multiply = 1; }
    } else if (src == 6u || src == 7u || ((src == 2u || src == 3u) && own_alpha)) {
        const float times = src >= 6u ? 2.0f : 1.0f;
        color[0] = color[1] = color[2] = src & 1u ? 1.0f : 0.0f;
        color[3] = src & 1u ? -times : times;
        multiply = 1;
    } else src_hw = kz_factor(src, 0, &p->missing);
    if (multiply && dst < 2u) p->missing |= KZ_MISS_BLEND_MIX; /* the destination wants the source's own color */
    if (!own_alpha) { alpha[0] = 1.0f; alpha[1] = 0.0f; }
    p->fix = (uint8_t)(multiply || own_alpha);
    p->src = src_hw; p->dst = (uint8_t)dst_hw;
    if (p->op == KZ_OP_ADD && src_hw == KZ_F_ONE && dst_hw == KZ_F_ZERO && !p->fix) p->op = KZ_OP_NONE;
}

/* The texture's own part of `missing`. */
static inline uint32_t kz_texture_missing(const uint32_t *r) {
    return (r[0xc6] & 4u) && (r[0xc2] >> 16 & 7u) && (r[0xc8] & 3u) == 3u ? KZ_MISS_LOD : 0u;
}

static inline void kz_pixel(const uint32_t *r, uint32_t kind, KzPixel *p) {
    memset(p, 0, sizeof *p);
    const uint32_t vt = r[0x12], through = vt >> 23 & 1u;
    p->left = (uint16_t)(r[0xd4] & 1023u); p->top = (uint16_t)(r[0xd4] >> 10 & 1023u);
    p->right = (uint16_t)(r[0xd5] & 1023u); p->bottom = (uint16_t)(r[0xd5] >> 10 & 1023u);
    if (p->right < p->left || p->bottom < p->top) p->nothing = 1;
    /* GXM cuts at tiles of 32 of its pixels: 16 PSP pixels. The screen's own end is no cut. */
    if ((p->left | p->top) & 15u || (p->right < 479u && (p->right + 1u) & 15u) || (p->bottom < 271u && (p->bottom + 1u) & 15u)) p->missing |= KZ_MISS_SCISSOR;
    if (vt >> 18 & 7u) p->missing |= KZ_MISS_MORPH;
    if (kind == KZ_SPRITES && !through && (vt >> 9 & 3u)) p->missing |= KZ_MISS_SPRITE_3D;
    p->uniform[1][3] = 1.0f;
    p->depth_func = 1u;
    if (r[0xd3] & 1u) {
        p->clear = 1;
        const uint8_t color = r[0xd3] >> 8 & 1u;
        p->write_r = p->write_g = p->write_b = color;
        p->clear_stencil = r[0xd3] >> 9 & 1u;
        p->depth_write = r[0xd3] >> 10 & 1u;
        if (!color && !p->clear_stencil && !p->depth_write) p->nothing = 1;
        return;
    }
    const uint32_t mask = r[0xe8] & 0xffffffu;
    p->write_r = (mask & 255u) != 255u; p->write_g = (mask >> 8 & 255u) != 255u; p->write_b = (mask >> 16 & 255u) != 255u;
    for (int i = 0; i < 24; i += 8) if ((mask >> i & 255u) && (mask >> i & 255u) != 255u) p->missing |= KZ_MISS_MASK;
    if ((r[0x28] & 1u) && (r[0xe6] & 15u) != 3u) p->missing |= KZ_MISS_LOGIC;
    if (r[0x27] & 1u) p->missing |= KZ_MISS_COLOR_TEST;
    if (!(r[0x50] & 1u) && kind == KZ_TRIANGLES && (vt >> 2 & 7u)) p->missing |= KZ_MISS_FLAT;

    p->textured = r[0x1e] & 1u;
    if (p->textured) {
        static const uint8_t funcs[8] = { 1, 2, 3, 4, 5, 5, 5, 5 };
        p->func = funcs[r[0xc9] & 7u];
        p->tcc = r[0xc9] >> 8 & 1u;
        kz_rgb(p->uniform[1], r[0xca]);
        p->uniform[1][3] = r[0xc9] >> 16 & 1u ? 2.0f : 1.0f;
        /* Which mip level: "auto" is GXM's own way. The others are the same for the whole
         * draw, or go by the distance: 1 + log2(slope * w), 1/16 levels with the GE's log2. */
        const float offset = (float)(int8_t)(r[0xc8] >> 16) / 16.0f;
        if ((r[0xc8] & 3u) == 1u && offset > 0.0f) { p->lod = 1; p->uniform[4][0] = offset; }
        if ((r[0xc8] & 3u) == 2u) { p->lod = 1; p->uniform[4][0] = 1.0f + (float)((int32_t)(r[0xd0] >> 11 & 0xfffu) - 127 * 16) / 16.0f + offset; p->uniform[4][1] = 1.0f; }
        if ((r[0xc0] & 3u) == 2u && !through) p->missing |= KZ_MISS_SHADE_MAP;
    }
    const uint32_t lit = !through && (r[0x17] & 1u);
    p->fog = (uint8_t)(!through && ((r[0x1f] & 1u) || (lit && (r[0x5e] & 1u))));
    if (p->fog && !(r[0x1f] & 1u)) { /* only for a separate specular color: is there one? */
        uint32_t any = 0;
        for (uint32_t i = 0; i < 4u; ++i) any |= (r[0x18 + i] & 1u) && (r[0x5f + i] & 3u) == 1u && (r[0x91 + 3u * i] & 0xffffffu);
        p->fog = any != 0u;
    }

    if (r[0x22] & 1u) {
        const uint32_t f = r[0xdb] & 7u;
        const float ref = (float)(r[0xdb] >> 8 & r[0xdb] >> 16 & 255u);
        float lo = -1.0f, hi = 256.0f, in = 1.0f;
        switch (f) {
        case 0: p->nothing = 1; break;
        case 1: break;
        case 2: lo = ref - 0.5f; hi = ref + 0.5f; break;
        case 3: lo = ref - 0.5f; hi = ref + 0.5f; in = -1.0f; break;
        case 4: hi = ref - 0.5f; break;
        case 5: hi = ref + 0.5f; break;
        case 6: lo = ref + 0.5f; break;
        default: lo = ref - 0.5f; break;
        }
        /* Nothing it could stop: the program without is cheaper. */
        p->test = f > 1u && !(f == 7u && ref == 0.0f) && !(f == 5u && ref == 255.0f);
        p->uniform[0][0] = lo; p->uniform[0][1] = hi; p->uniform[0][2] = in;
    }
    if (r[0x21] & 1u) kz_blend(r[0xdf], r[0xe0], r[0xe1], p);

    const uint32_t deep = r[0x23] & 1u;
    p->depth_func = deep ? r[0xde] & 7u : 1u;
    p->depth_write = deep && !(r[0xe7] & 1u);
    if (deep && p->depth_func == 0u) p->nothing = 1;
    if ((r[0x1d] & 1u) && !through && kind == KZ_TRIANGLES) p->cull = r[0x9b] & 1u ? 2u : 1u;

    if ((r[0x24] & 1u) && (r[0xd2] & 3u)) {
        p->s_func = r[0xdc] & 7u; p->s_ref = r[0xdc] >> 8 & 255u; p->s_mask = r[0xdc] >> 16 & 255u;
        p->s_fail = r[0xdd] & 7u; p->s_zfail = r[0xdd] >> 8 & 7u; p->s_pass = r[0xdd] >> 16 & 7u;
        p->s_write = (uint8_t)~(r[0xe9] & 255u);
        p->stencil = p->s_func != 1u || (p->s_write && (p->s_fail | p->s_zfail | p->s_pass));
        /* A step up or down is one of 8 bits here; 5551 and 4444 count coarser. */
        if (p->stencil && (r[0xd2] & 3u) != 3u && (p->s_fail > 3u || p->s_zfail > 3u || p->s_pass > 3u)) p->missing |= KZ_MISS_STENCIL_STEP;
    }
}

/* Rows of `a` times `b`; both as rows, `n` rows of a. The last row of a 3 row b is 0 0 0 1. */
static inline void kz_rows(float (*to)[4], const float (*a)[4], unsigned n, const float (*b)[4]) {
    for (unsigned i = 0; i < n; ++i) for (unsigned c = 0; c < 4u; ++c)
        to[i][c] = a[i][0] * b[0][c] + a[i][1] * b[1][c] + a[i][2] * b[2][c] + (c == 3u ? a[i][3] : 0.0f);
}
static inline void kz_rows3(float (*to)[4], const uint32_t *m) {
    for (unsigned r = 0; r < 3u; ++r) for (unsigned c = 0; c < 4u; ++c) to[r][c] = kz_f24(m[3u * c + r]);
}

/* m: the pool's matrices: world 12, view 12, projection 16, texture 12. */
static inline void kz_vertex(const uint32_t *r, const uint32_t *m, const KzPixel *p, KzVertex *v) {
    static const float weigh[4] = { 0.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    const uint32_t vt = r[0x12], through = vt >> 23 & 1u, bones = vt >> 9 & 3u ? (vt >> 14 & 7u) + 1u : 0u;
    const uint32_t ct = vt >> 2 & 7u, tt = vt & 3u;
    float (*d)[4] = v->draw;
    memset(d, 0, sizeof v->draw);
    v->texgen = p->textured && !through && (r[0xc0] & 3u) == 1u;
    v->bones = bones <= 1u ? 1u : bones <= 4u ? 4u : 8u;
    /* A texture matrix that only scales and moves the coordinates needs no program of its own. */
    int simple = 0;
    float t[3][4];
    if (v->texgen) {
        kz_rows3(t, m + 40);
        simple = (r[0xc0] >> 8 & 3u) == 1u && t[0][1] == 0.0f && t[1][0] == 0.0f && t[2][0] == 0.0f && t[2][1] == 0.0f && t[2][3] != 0.0f;
        if (simple) v->texgen = 0;
    }
    v->narrow = ct >= 4u && ct <= 6u;
    v->lights = 0;
    v->draw_vectors = v->texgen ? 18u : 14u;
    v->light_vectors = 0;

    float world[3][4], view[3][4], vw[3][4];
    if (through) {
        d[0][0] = 1.0f / 240.0f; d[0][3] = -1.0f;
        d[1][1] = -1.0f / 136.0f; d[1][3] = 1.0f;
        d[2][2] = 1.0f / 65535.0f; d[2][3] = -1.0f;
        d[3][3] = 1.0f;
        d[7][3] = 65536.0f;
    } else {
        float proj[4][4], screen[4][4], pv[4][4];
        const uint32_t *pm = m + 24;
        for (unsigned a = 0; a < 4u; ++a) for (unsigned c = 0; c < 4u; ++c) proj[a][c] = kz_f24(pm[4u * c + a]);
        /* The viewport goes into the matrix: GXM's own stays the whole picture. */
        const float sx = kz_f24(r[0x42]) / 240.0f, sy = -kz_f24(r[0x43]) / 136.0f, sz = kz_f24(r[0x44]) / 65535.0f;
        const float cx = (kz_f24(r[0x45]) - (float)(r[0x4c] & 0xffffu) / 16.0f) / 240.0f - 1.0f;
        const float cy = 1.0f - (kz_f24(r[0x46]) - (float)(r[0x4d] & 0xffffu) / 16.0f) / 136.0f;
        const float cz = kz_f24(r[0x47]) / 65535.0f - 1.0f;
        for (unsigned c = 0; c < 4u; ++c) {
            screen[0][c] = sx * proj[0][c] + cx * proj[3][c];
            screen[1][c] = sy * proj[1][c] + cy * proj[3][c];
            screen[2][c] = sz * proj[2][c] + cz * proj[3][c];
            screen[3][c] = proj[3][c];
        }
        kz_rows3(world, m); kz_rows3(view, m + 12);
        kz_rows(vw, (const float (*)[4])view, 3u, (const float (*)[4])world);
        for (unsigned a = 0; a < 4u; ++a) for (unsigned c = 0; c < 4u; ++c) pv[a][c] = screen[a][c];
        kz_rows(d, (const float (*)[4])pv, 4u, (const float (*)[4])vw);
    }
    d[4][3] = 1.0f;
    if (!through && (r[0x1f] & 1u)) {
        const float end = kz_f24(r[0xcd]), slope = kz_f24(r[0xce]);
        for (unsigned c = 0; c < 4u; ++c) d[4][c] = vw[2][c] * slope;
        d[4][3] += end * slope;
        kz_rgb(d[5], r[0xcf]);
    }
    d[5][3] = through ? 1.0f : weigh[vt >> 7 & 3u];
    if (p->textured) {
        const float scale = tt ? weigh[tt] : 0.0f;
        if (through) {
            const float w = (float)(1u << (r[0xb8] & 15u)), h = (float)(1u << (r[0xb8] >> 8 & 15u));
            d[6][0] = tt ? 1.0f / w : 0.0f; d[6][1] = tt ? 1.0f / h : 0.0f;
        } else if (simple) {
            const float o = 1.0f / t[2][3];
            d[6][0] = scale * t[0][0] * o; d[6][1] = scale * t[1][1] * o; d[6][2] = t[0][3] * o; d[6][3] = t[1][3] * o;
        } else if (v->texgen) d[6][0] = d[6][1] = scale;
        else {
            d[6][0] = scale * kz_f24(r[0x48]); d[6][1] = scale * kz_f24(r[0x49]);
            d[6][2] = kz_f24(r[0x4a]); d[6][3] = kz_f24(r[0x4b]);
        }
    }
    d[7][1] = bones ? weigh[vt >> 9 & 3u] : 0.0f;
    d[7][2] = bones ? 0.0f : 1.0f;
    if (!ct) { kz_rgb(d[8], r[0x55]); d[8][3] = (float)(r[0x58] & 255u) * (1.0f / 255.0f); }
    else if (ct == 7u) d[7][0] = 1.0f;
    else {
        static const float step[3][3] = { { 32, 64, 32 }, { 32, 32, 32 }, { 16, 16, 16 } };
        static const float times[3][4] = { { 1.0f/31, 1.0f/63, 1.0f/31, 0 }, { 1.0f/31, 1.0f/31, 1.0f/31, 1 }, { 1.0f/15, 1.0f/15, 1.0f/15, 1.0f/15 } };
        const uint32_t k = ct - 4u < 3u ? ct - 4u : 0u;
        for (unsigned i = 0; i < 3u; ++i) { d[11][i] = 1.0f / step[k][i]; d[12][i] = step[k][i]; }
        memcpy(d[13], times[k], 16);
        if (k == 0u) d[8][3] = 1.0f;
    }
    const float twice = p->func == 1u ? p->uniform[1][3] : 1.0f;
    d[9][0] = d[9][1] = d[9][2] = twice; d[9][3] = 1.0f;
    if (v->texgen) {
        memcpy(d[14], t, sizeof t);
        const uint32_t from = r[0xc0] >> 8 & 3u, nt = vt >> 5 & 3u;
        if (from == 0u) d[17][0] = 1.0f;
        else if (from == 1u) d[17][1] = 1.0f;
        else { d[17][2] = from == 2u ? 1.0f : weigh[nt]; d[17][3] = from == 2u ? 1.0f : 0.0f; }
    }

    if (through || !(r[0x17] & 1u) || p->clear) return;
    float (*l)[4] = v->light;
    memset(l, 0, sizeof v->light);
    memcpy(l, world, sizeof world);
    uint32_t kinds[4], far = 0;
    for (uint32_t i = 0; i < 4u; ++i) {
        kinds[i] = r[0x18 + i] & 1u ? r[0x5f + i] : ~0u;
        if (kinds[i] != ~0u && (kinds[i] >> 8 & 3u)) far = 1;
    }
    v->lights = far ? 2u : 1u;
    v->light_vectors = far ? 37u : 26u;
    kz_rgb(l[3], r[0x54]); l[3][3] = kz_f24(r[0x5b]);
    kz_rgb(l[4], r[0x5c]); l[4][3] = (float)(r[0x5d] & 255u) * (1.0f / 255.0f);
    kz_rgb(l[5], r[0x55]); l[5][3] = (float)(r[0x58] & 255u) * (1.0f / 255.0f);
    kz_rgb(l[6], r[0x56]); kz_rgb(l[7], r[0x57]); l[7][3] = p->uniform[1][3];
    if (ct) for (int i = 0; i < 3; ++i) l[8][i] = (float)(r[0x53] >> i & 1u);
    l[8][3] = (float)(r[0x5e] & 1u && p->textured);
    float eye[3] = { view[2][0], view[2][1], view[2][2] };
    const float long2 = eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2];
    if (long2 > 0.0f) { const float o = 1.0f / sqrtf(long2); for (int k = 0; k < 3; ++k) eye[k] *= o; } else { eye[0] = eye[1] = 0.0f; eye[2] = 1.0f; }
    memcpy(l[9], eye, 12); l[9][3] = r[0x51] & 1u ? -1.0f : 1.0f;
    static const uint8_t ambient_at[4] = { 14, 15, 34, 35 };
    for (uint32_t i = 0; i < 4u; ++i) {
        if (kinds[i] == ~0u) { if (far) { l[10 + i][2] = 1.0f; l[26 + i][0] = 1.0f; } continue; }
        const uint32_t type = kinds[i] >> 8 & 3u;
        float at[3];
        for (uint32_t k = 0; k < 3u; ++k) at[k] = kz_f24(r[0x63 + 3u * i + k]);
        float color[3];
        l[16][i] = (float)((kinds[i] & 3u) == 2u);
        l[17][i] = (float)((kinds[i] & 3u) == 1u);
        kz_rgb(l[18 + i], r[0x90 + 3u * i]);
        if (l[17][i] > 0.0f) kz_rgb(l[22 + i], r[0x91 + 3u * i]);
        if (l[22 + i][0] + l[22 + i][1] + l[22 + i][2] == 0.0f) l[17][i] = 0.0f;
        kz_rgb(color, r[0x8f + 3u * i]);
        if (!far) {
            float o = at[0] * at[0] + at[1] * at[1] + at[2] * at[2], h[3];
            o = o > 0.0f ? 1.0f / sqrtf(o) : 0.0f;
            for (uint32_t k = 0; k < 3u; ++k) { l[10 + k][i] = at[k] * o; h[k] = at[k] * o + eye[k]; }
            o = h[0] * h[0] + h[1] * h[1] + h[2] * h[2];
            o = o > 0.0f ? 1.0f / sqrtf(o) : 0.0f;
            for (uint32_t k = 0; k < 3u; ++k) l[13 + k][i] = h[k] * o;
            /* An ambient light is there wherever the vertex looks; one sum will do
             * when the material's ambient color multiplies it: it goes into uAmbient. */
            for (uint32_t k = 0; k < 3u; ++k) l[4][k] += color[k];
        } else {
            for (uint32_t k = 0; k < 3u; ++k) l[10 + i][k] = at[k];
            l[10 + i][3] = type ? 1.0f : 0.0f;
            if (type) for (uint32_t k = 0; k < 3u; ++k) l[26 + i][k] = kz_f24(r[0x7b + 3u * i + k]);
            else l[26 + i][0] = 1.0f;
            memcpy(l[ambient_at[i]], color, 12);
            if (type >= 2u) {
                float o = 0.0f;
                for (uint32_t k = 0; k < 3u; ++k) { l[30 + i][k] = kz_f24(r[0x6f + 3u * i + k]); o += l[30 + i][k] * l[30 + i][k]; }
                o = o > 0.0f ? 1.0f / sqrtf(o) : 0.0f;
                for (uint32_t k = 0; k < 3u; ++k) l[30 + i][k] *= o;
                l[30 + i][3] = kz_f24(r[0x8b + i]);
                l[ambient_at[i]][3] = kz_f24(r[0x87 + i]);
                l[36][i] = 1.0f;
            }
        }
    }
}

/* 3D sprites. The GE draws each as an upright rectangle on the screen between
 * its two moved corners, all of it as far away as the second. `corner` has four
 * vertices each (kz_sprite), `m` is KzVertex.draw. Each new corner is the place
 * in the game's space that `m` moves to the rectangle's: so the vertex program
 * lights, fogs and textures it like any other. The new vertices have float
 * positions: *to_vt, *to_size. A sprite that isn't in front of the eye is left
 * out as one point. Returns the bytes written, 0 when it can't be done. */
static inline uint32_t kz_sprites_3d(const float (*m)[4], uint32_t vt, uint32_t size, const uint8_t *corner, uint32_t sprites, uint8_t *to, uint32_t room, uint32_t *to_vt, uint32_t *to_size) {
    static const float weigh[4] = { 0.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    const float scale = weigh[vt >> 7 & 3u];
    KzFormat f, n;
    *to_vt = (vt & ~0x1c600u) | 3u << 7;
    kz_format(vt, &f); kz_format(*to_vt, &n);
    if (f.position == 0xffffu || (vt >> 9 & 3u)) return 0;
    *to_size = n.position + 12u;
    if (sprites * 4u * *to_size > room) return 0;
    double a[4][8];
    for (unsigned r = 0; r < 4u; ++r) for (unsigned c = 0; c < 8u; ++c) a[r][c] = c < 4u ? (double)m[r][c] : c - 4u == r ? 1.0 : 0.0;
    for (unsigned c = 0; c < 4u; ++c) {
        unsigned best = c;
        for (unsigned r = c + 1u; r < 4u; ++r) if (fabs(a[r][c]) > fabs(a[best][c])) best = r;
        if (!(fabs(a[best][c]) > 1e-30)) return 0;
        for (unsigned k = 0; k < 8u; ++k) { const double x = a[c][k]; a[c][k] = a[best][k]; a[best][k] = x; }
        const double over = 1.0 / a[c][c];
        for (unsigned k = 0; k < 8u; ++k) a[c][k] *= over;
        for (unsigned r = 0; r < 4u; ++r) if (r != c) { const double x = a[r][c]; for (unsigned k = 0; k < 8u; ++k) a[r][k] -= x * a[c][k]; }
    }
    const uint32_t unit = f.unit[3], t = f.unit[1];
    for (uint32_t s = 0; s < sprites; ++s, corner += 4u * size, to += 4u * *to_size) {
        double clip[2][4], place[4][3];
        float end[3];
        for (unsigned e = 0; e < 2u; ++e) {
            const uint8_t *from = corner + (e ? 3u * size : 0u) + f.position;
            float at[3];
            for (unsigned k = 0; k < 3u; ++k) at[k] = kz_number(from + k * unit, unit) * scale;
            if (e) memcpy(end, at, sizeof end);
            for (unsigned r = 0; r < 4u; ++r) clip[e][r] = (double)m[r][0] * at[0] + (double)m[r][1] * at[1] + (double)m[r][2] * at[2] + m[r][3];
        }
        const int seen = clip[0][3] > 0.0 && clip[1][3] > 0.0;
        const double w = clip[1][3], x[2] = { seen ? clip[0][0] / clip[0][3] * w : 0.0, clip[1][0] }, y[2] = { seen ? clip[0][1] / clip[0][3] * w : 0.0, clip[1][1] };
        for (unsigned c = 0; c < 4u; ++c) {
            const double want[4] = { x[c & 1u], y[c >> 1], clip[1][2], w };
            double got[4];
            for (unsigned r = 0; r < 4u; ++r) got[r] = a[r][4] * want[0] + a[r][5] * want[1] + a[r][6] * want[2] + a[r][7] * want[3];
            for (unsigned k = 0; k < 3u; ++k) place[c][k] = seen ? got[k] / got[3] : end[k];
        }
        /* Drawn against exactly one axis, seen on the screen: its texture is turned (as in PPSSPP). */
        const int turned = (x[1] < x[0]) != (y[1] > y[0]);
        for (uint32_t c = 0; c < 4u; ++c) {
            const uint8_t *from = corner + c * size, *uv = corner + (turned && (c == 1u || c == 2u) ? 3u - c : c) * size;
            uint8_t *v = to + c * *to_size;
            if (n.texcoord != 0xffffu) memcpy(v + n.texcoord, uv + f.texcoord, 2u * t);
            if (n.color != 0xffffu) memcpy(v + n.color, from + f.color, (vt >> 2 & 7u) == 7u ? 4u : 2u);
            if (n.normal != 0xffffu) memcpy(v + n.normal, from + f.normal, 3u * f.unit[2]);
            for (unsigned k = 0; k < 3u; ++k) { const float o = (float)place[c][k]; memcpy(v + n.position + 4u * k, &o, 4); }
        }
    }
    return sprites * 4u * *to_size;
}

/* The bones as uBones takes them, `n` of the program's. */
static inline void kz_bones(const uint32_t *b, uint32_t have, uint32_t n, float (*to)[4]) {
    memset(to, 0, n * 48u);
    if (!have) { to[0][0] = to[1][1] = to[2][2] = 1.0f; return; }
    for (uint32_t i = 0; i < have && i < n; ++i) kz_rows3(to + 3u * i, b + 12u * i);
}
#endif
