// SPDX-License-Identifier: GPL-3.0-or-later
/* The GE's curved surfaces, op 5 (Bezier) and 6 (B-spline), as triangles: a grid of
 * control points, 4 x 4 of them to a patch, each patch cut into divisions[0] x
 * divisions[1] pieces. Included by kz_group.h. */
#pragma once

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

enum { KZ_CURVE_SIDE = 1024, KZ_CURVE_POINTS = 1024 }; /* most rows or columns of corners; most control points */

typedef struct { uint16_t at; float w[4], d[4], u; } KzBasis; /* the first of its four control points, their shares, those of the slope, the place in patches */
typedef struct { float uv[2], color[4], place[3]; } KzControl;
typedef struct { KzBasis across[KZ_CURVE_SIDE + 1], down[KZ_CURVE_SIDE + 1]; KzControl point[KZ_CURVE_POINTS];
    float seen[KZ_CURVE_POINTS][4];  /* the control points: x, y on the screen from its middle, times w; w; z + w */
    uint32_t held[52]; float m[4][4];  /* for these registers and matrices */
} KzCurve;

/* open: 1 the first edge reaches its control points, 2 the last does. */
static inline float kz_knot(int i, int patches, uint32_t open) {
    if ((open & 1u) && i < 0) return 0.0f;
    if ((open & 2u) && i > patches) return (float)patches;
    return (float)i;
}
/* Returns the number of samples along one side: patches * division + 1. 0: not a surface. */
static inline uint32_t kz_basis(KzBasis *b, uint32_t points, uint32_t division, int spline, uint32_t open) {
    const uint32_t patches = points < 4u ? 0u : spline ? points - 3u : (points - 1u) / 3u;
    if (!division) division = 1u;
    if (!patches || patches * division > KZ_CURVE_SIDE) return 0;
    for (uint32_t i = 0; i <= patches * division; ++i, ++b) {
        uint32_t p = i / division;
        if (p == patches) --p;
        const float t = (float)(i - p * division) / (float)division, s = 1.0f - t;
        b->u = (float)p + t;
        if (!spline) {
            b->at = (uint16_t)(3u * p);
            b->w[0] = s * s * s; b->w[1] = 3.0f * t * s * s; b->w[2] = 3.0f * t * t * s; b->w[3] = t * t * t;
            b->d[0] = -3.0f * s * s; b->d[1] = 3.0f * s * s - 6.0f * t * s; b->d[2] = 6.0f * t * s - 3.0f * t * t; b->d[3] = 3.0f * t * t;
            continue;
        }
        b->at = (uint16_t)p;
        float n[4] = { 1.0f, 0.0f, 0.0f, 0.0f }, left[4], right[4], lower[3] = { 0 };
        for (int k = 1; k < 4; ++k) {
            left[k] = b->u - kz_knot((int)p + 1 - k, (int)patches, open);
            right[k] = kz_knot((int)p + k, (int)patches, open) - b->u;
            if (k == 3) memcpy(lower, n, sizeof lower);
            float saved = 0.0f;
            for (int r = 0; r < k; ++r) {
                const float over = right[r + 1] + left[k - r], part = over != 0.0f ? n[r] / over : 0.0f;
                n[r] = saved + right[r + 1] * part;
                saved = left[k - r] * part;
            }
            n[k] = saved;
        }
        memcpy(b->w, n, sizeof n);
        float before = 0.0f;
        for (int r = 0; r < 4; ++r) {
            float next = 0.0f;
            if (r < 3) { const float over = right[r + 1] + left[3 - r]; next = over != 0.0f ? 3.0f * lower[r] / over : 0.0f; }
            b->d[r] = before - next;
            before = next;
        }
    }
    return patches * division + 1u;
}

/* The format its corners get: floats, no weights; a normal if light needs it, coordinates if a texture does. */
static inline uint32_t kz_curve_type(uint32_t vt, const uint32_t *r) {
    uint32_t to = kz_mixed_type(vt) & ~(3u << 9 | 7u << 14 | 3u << 11);
    if (r[0x17] & 1u) to |= 3u << 5;
    if (r[0x1e] & 1u) to |= 3u;
    return to;
}

/* vertices: the game's; index: 0, or its indices of 1 or 2 bytes. Writes across * down corners. */
static inline void kz_curve_control(KzControl *c, uint32_t n, uint32_t vt, uint32_t given, const uint32_t *r, const uint32_t *bone, const uint8_t *vertices, const uint8_t *index, uint32_t it) {
    static const uint32_t whole = 0x3f8000u; /* 1.0 */
    const uint32_t cvt = kz_mixed_type(vt), bones = vt >> 9 & 3u ? (vt >> 14 & 7u) + 1u : 0u;
    KzFormat f;
    kz_format(cvt, &f);
    for (uint32_t k = 0; k < n; ++k, ++c) {
        const uint32_t i = it == 0u ? k : it == 1u ? index[k] : (uint32_t)(index[2u * k] | index[2u * k + 1u] << 8);
        uint8_t one[128];
        kz_mix(vt, given, vt >> 18 & 7u ? r + 0x2c : &whole, vertices + i * given, one);
        memset(c, 0, sizeof *c);
        if (f.texcoord != 0xffffu) memcpy(c->uv, one + f.texcoord, 8);
        if (f.color != 0xffffu) for (int j = 0; j < 4; ++j) c->color[j] = one[f.color + j];
        float p[3];
        memcpy(p, one + f.position, 12);
        if (bones) {
            float w[8];
            memcpy(w, one, bones * 4u);
            for (uint32_t b = 0; b < bones; ++b) for (int a = 0; a < 3; ++a) {
                float m[4];
                for (int j = 0; j < 4; ++j) { const uint32_t u = bone[12u * b + 3u * (uint32_t)j + (uint32_t)a] << 8; memcpy(&m[j], &u, 4); }
                c->place[a] += w[b] * (m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3]);
            }
        } else memcpy(c->place, p, 12);
    }
}
static inline void kz_curve_corners(const KzCurve *s, uint32_t points_across, uint32_t across, uint32_t down, uint32_t vt, uint32_t to_vt, uint32_t size, int inside_out, uint8_t *to) {
    KzFormat f;
    kz_format(to_vt, &f);
    KzControl row[256];
    float slope[256][3];
    for (uint32_t y = 0; y < down; ++y) {
        const KzBasis *v = &s->down[y];
        for (uint32_t x = 0; x < points_across; ++x) {
            const KzControl *p = &s->point[v->at * points_across + x];
            float *o = (float *)&row[x];
#ifdef __ARM_NEON
            float32x4_t uv_color = vdupq_n_f32(0.0f), color_place = vdupq_n_f32(0.0f);
            float place2 = 0.0f;
            slope[x][0] = slope[x][1] = slope[x][2] = 0.0f;
            for (uint32_t j = 0; j < 4u; ++j, p += points_across) {
                const float *in = (const float *)p;
                uv_color = vmlaq_n_f32(uv_color, vld1q_f32(in), v->w[j]);
                color_place = vmlaq_n_f32(color_place, vld1q_f32(in + 4), v->w[j]);
                place2 += v->w[j] * in[8];
                for (int k = 0; k < 3; ++k) slope[x][k] += v->d[j] * p->place[k];
            }
            vst1q_f32(o, uv_color); vst1q_f32(o + 4, color_place); o[8] = place2;
#else
            for (int k = 0; k < 9; ++k) o[k] = 0.0f;
            slope[x][0] = slope[x][1] = slope[x][2] = 0.0f;
            for (uint32_t j = 0; j < 4u; ++j, p += points_across) {
                const float *in = (const float *)p;
                for (int k = 0; k < 9; ++k) o[k] += v->w[j] * in[k];
                for (int k = 0; k < 3; ++k) slope[x][k] += v->d[j] * p->place[k];
            }
#endif
        }
        for (uint32_t x = 0; x < across; ++x, to += size) {
            const KzBasis *u = &s->across[x];
            float o[9] = { 0 };
#ifdef __ARM_NEON
            float32x4_t uv_color = vdupq_n_f32(0.0f), color_place = vdupq_n_f32(0.0f);
            float place2 = 0.0f;
            for (uint32_t j = 0; j < 4u; ++j) {
                const float *in = (const float *)&row[u->at + j];
                uv_color = vmlaq_n_f32(uv_color, vld1q_f32(in), u->w[j]);
                color_place = vmlaq_n_f32(color_place, vld1q_f32(in + 4), u->w[j]);
                place2 += u->w[j] * in[8];
            }
            vst1q_f32(o, uv_color); vst1q_f32(o + 4, color_place); o[8] = place2;
#else
            for (uint32_t j = 0; j < 4u; ++j) { const float *in = (const float *)&row[u->at + j]; for (int k = 0; k < 9; ++k) o[k] += u->w[j] * in[k]; }
#endif
            if (!(vt & 3u)) { o[0] = u->u; o[1] = v->u; }
            if (f.texcoord != 0xffffu) memcpy(to + f.texcoord, o, 8);
            if (f.color != 0xffffu) for (int k = 0; k < 4; ++k) to[f.color + k] = (uint8_t)(o[2 + k] <= 0.0f ? 0.0f : o[2 + k] >= 255.0f ? 255.0f : o[2 + k] + 0.5f);
            memcpy(to + f.position, o + 6, 12);
            if (f.normal == 0xffffu) continue;
            float a[3] = { 0 }, b[3] = { 0 };
            for (uint32_t j = 0; j < 4u; ++j) for (int k = 0; k < 3; ++k) { a[k] += u->d[j] * row[u->at + j].place[k]; b[k] += u->w[j] * slope[u->at + j][k]; }
            float n[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
            const float l = n[0] * n[0] + n[1] * n[1] + n[2] * n[2], over = l > 0.0f ? (inside_out ? -1.0f : 1.0f) / sqrtf(l) : 0.0f;
            for (int k = 0; k < 3; ++k) n[k] *= over;
            memcpy(to + f.normal, n, 12);
        }
    }
}

static inline float kz_curve_f24(uint32_t v) { float f; v <<= 8; memcpy(&f, &v, 4); return f; }

/* How finely the surface has to be cut, at most as the game says: no edge may stray
 * from the curve by more than a quarter of a PSP pixel, nor its texture by more than
 * half a texel. A cubic's distance from a chord over 1 / n of it is at most
 * 6 / 8 / n^2 of the largest second difference of its control points.
 * Returns 0 where nothing of it can be on the screen: it lies within its control points. */
static inline uint32_t kz_curve_cuts(KzCurve *s, const uint32_t *r, const uint32_t *world, const uint32_t *view, const uint32_t *proj, uint32_t vt, uint32_t across, uint32_t down, int lit, uint32_t *cut) {
    uint32_t held[52];
    const uint32_t through = vt >> 23 & 1u;
    if (through) { /* its points are on the screen already */
        static const float same[4][4] = { { 1, 0, 0, -240 }, { 0, 1, 0, -136 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 } };
        memcpy(s->m, same, sizeof same);
        memset(s->held, 255, sizeof s->held);
        lit = 0;
    }
    memcpy(held, world, 48); memcpy(held + 12, view, 48); memcpy(held + 24, proj, 64);
    held[40] = r[0x42]; held[41] = r[0x43]; held[42] = r[0x45]; held[43] = r[0x46]; held[44] = r[0x4c]; held[45] = r[0x4d];
    memset(held + 46, 0, 24);
    if (!through && memcmp(held, s->held, sizeof held)) {
        memcpy(s->held, held, sizeof held);
        float a[4][4], b[4][4], c[4][4], ab[4][4], all[4][4];
        for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) {
            a[i][j] = kz_curve_f24(proj[4 * j + i]);
            b[i][j] = i < 3 ? kz_curve_f24(view[3 * j + i]) : j == 3 ? 1.0f : 0.0f;
            c[i][j] = i < 3 ? kz_curve_f24(world[3 * j + i]) : j == 3 ? 1.0f : 0.0f;
        }
        for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) { ab[i][j] = 0.0f; for (int k = 0; k < 4; ++k) ab[i][j] += a[i][k] * b[k][j]; }
        for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) { all[i][j] = 0.0f; for (int k = 0; k < 4; ++k) all[i][j] += ab[i][k] * c[k][j]; }
        const float sx = kz_curve_f24(r[0x42]), sy = kz_curve_f24(r[0x43]);
        const float cx = kz_curve_f24(r[0x45]) - (float)(r[0x4c] & 0xffffu) / 16.0f - 240.0f, cy = kz_curve_f24(r[0x46]) - (float)(r[0x4d] & 0xffffu) / 16.0f - 136.0f;
        for (int j = 0; j < 4; ++j) { s->m[0][j] = sx * all[0][j] + cx * all[3][j]; s->m[1][j] = sy * all[1][j] + cy * all[3][j]; s->m[2][j] = all[3][j]; s->m[3][j] = all[2][j] + all[3][j]; }
    }
    uint32_t left = 1, right = 1, above = 1, below = 1, behind = 1, near = 0;
    for (uint32_t i = 0; i < across * down; ++i) {
        const float *p = s->point[i].place;
        float *o = s->seen[i];
        for (int k = 0; k < 4; ++k) o[k] = s->m[k][0] * p[0] + s->m[k][1] * p[1] + s->m[k][2] * p[2] + s->m[k][3];
        /* The room beyond the edges is for games that draw larger than the screen. */
        left &= o[0] < -240.0f * o[2]; right &= o[0] > 784.0f * o[2]; above &= o[1] < -136.0f * o[2]; below &= o[1] > 408.0f * o[2];
        behind &= o[3] < 0.0f; near |= o[3] < 0.0f || o[2] <= 0.0f;
    }
    if (left | right | above | below | behind) return 0;
    if (near) return 1;
    for (uint32_t i = 0; i < across * down; ++i) { s->seen[i][0] /= s->seen[i][2]; s->seen[i][1] /= s->seen[i][2]; }
    const float tw = through ? 1.0f : (float)(1u << (r[0xb8] & 15u)) * kz_curve_f24(r[0x48]), th = through ? 1.0f : (float)(1u << (r[0xb8] >> 8 & 15u)) * kz_curve_f24(r[0x49]);
    const int texture = (vt & 3u) && (r[0x1e] & 1u), color = (vt >> 2 & 7u) != 0u;
    for (int side = 0; side < 2; ++side) {
        const uint32_t next = side ? across : 1u, n = side ? down : across, lines = side ? across : down;
        float most = 0.0f;
        for (uint32_t l = 0; l < lines; ++l) for (uint32_t k = 0; k + 2u < n; ++k) {
            const uint32_t at = side ? k * across + l : l * across + k;
            const KzControl *a = &s->point[at], *b = a + next, *c = b + next;
            const float *p = s->seen[at], *q = s->seen[at + next], *t = s->seen[at + 2u * next];
            /* In quarter pixels: places, then coordinates, and colors by 4 of 255. */
            float d = 4.0f * (fabsf(p[0] - 2.0f * q[0] + t[0]) + fabsf(p[1] - 2.0f * q[1] + t[1]));
            if (texture) d += 2.0f * (fabsf((a->uv[0] - 2.0f * b->uv[0] + c->uv[0]) * tw) + fabsf((a->uv[1] - 2.0f * b->uv[1] + c->uv[1]) * th));
            if (color) d += 0.25f * (fabsf(a->color[0] - 2.0f * b->color[0] + c->color[0]) + fabsf(a->color[1] - 2.0f * b->color[1] + c->color[1]) + fabsf(a->color[2] - 2.0f * b->color[2] + c->color[2]) + fabsf(a->color[3] - 2.0f * b->color[3] + c->color[3]));
            if (d > most) most = d;
        }
        const float need = sqrtf(0.75f * most);
        uint32_t want = need < 126.0f ? (uint32_t)need + 1u : 127u;
        if (lit && want < 4u) want = 4u;
        if (want < cut[side]) cut[side] = want;
    }
    return 1;
}
