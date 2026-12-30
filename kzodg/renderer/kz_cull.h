// SPDX-License-Identifier: GPL-3.0-or-later
/* Triangles the PSP leaves out. Its screen has 4096 x 4096 places, the picture is a
 * window in it: a triangle with a corner outside is not drawn at all. Without
 * clipping the same goes for a corner outside the depths 0..65535; with it, the near
 * plane cuts first, and the new corners count. Games rely on it for what is behind
 * or beside the camera. */
#pragma once

#include "kz_state.h"

typedef struct { float x, y, z, w, near, far; } KzCullCorner; /* the screen's x, y and depth times w; near: below 0 is behind the near plane, far: beyond the far one */

typedef struct {
    float row[6][4];         /* x, y, z, w, near, far of a model position */
    float bone[8][3][4];
    KzFormat f;
    uint32_t vtype, bones;
    float scale, weigh;
} KzCullView;

#define KZ_FAR 1.00001f /* what lies on the far plane itself, like many skies, stays */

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
    float world[3][4], view[3][4], vw[3][4], proj[4][4], all[6][4];
    for (unsigned a = 0; a < 4u; ++a) for (unsigned c = 0; c < 4u; ++c) proj[a][c] = kz_f24(m[24u + 4u * c + a]);
    for (unsigned c = 0; c < 4u; ++c) {
        for (unsigned a = 0; a < 3u; ++a) all[a][c] = kz_f24(r[0x42u + a]) * proj[a][c] + kz_f24(r[0x45u + a]) * proj[3][c];
        all[3][c] = proj[3][c];
        all[4][c] = proj[2][c] + proj[3][c];
        all[5][c] = proj[3][c] * KZ_FAR - proj[2][c];
    }
    kz_rows3(world, m); kz_rows3(view, m + 12);
    kz_rows(vw, (const float (*)[4])view, 3u, (const float (*)[4])world);
    kz_rows(v->row, (const float (*)[4])all, 6u, (const float (*)[4])vw);
    kz_format(vtype, &v->f);
    v->vtype = vtype;
    v->scale = weigh[vtype >> 7 & 3u];
    v->bones = v->f.weight == 0xffffu ? 0u : (vtype >> 14 & 7u) + 1u;
    for (uint32_t b = 0; b < v->bones; ++b) kz_rows3(v->bone[b], bone + 12u * b);
}

/* `from`: the position, scaled, then the weights, as a KzPart keeps them. */
static inline KzCullCorner kz_cull_place(const KzCullView *v, const float *from) {
    float p[3] = { from[0], from[1], from[2] }, q[3];
    if (v->bones) {
        q[0] = q[1] = q[2] = 0.0f;
        for (uint32_t b = 0; b < v->bones; ++b) {
            const float w = from[3u + b];
            for (unsigned i = 0; i < 3u; ++i) q[i] += w * (v->bone[b][i][0] * p[0] + v->bone[b][i][1] * p[1] + v->bone[b][i][2] * p[2] + v->bone[b][i][3]);
        }
        memcpy(p, q, sizeof p);
    }
    float o[6];
    for (unsigned i = 0; i < 6u; ++i) o[i] = v->row[i][0] * p[0] + v->row[i][1] * p[1] + v->row[i][2] * p[2] + v->row[i][3];
    return (KzCullCorner){ o[0], o[1], o[2], o[3], o[4], o[5] };
}
static inline KzCullCorner kz_cull_corner(const KzCullView *v, const uint8_t *vertex) {
    const uint32_t pt = v->vtype >> 7 & 3u;
    float p[3 + 8];
    for (unsigned i = 0; i < 3u; ++i) p[i] = kz_cull_number(vertex + v->f.position + i * v->f.unit[3], pt) * v->scale;
    for (uint32_t b = 0; b < v->bones; ++b) p[3u + b] = kz_cull_part(vertex + v->f.weight + b * v->f.unit[0], v->vtype >> 9 & 3u);
    return kz_cull_place(v, p);
}
static inline int kz_cull_out(const KzCullCorner *c, int clips) {
    float x = c->x, y = c->y, z = c->z, w = c->w;
    if (w < 0.0f) { x = -x; y = -y; z = -z; w = -w; } /* no division: x / w in 0..4096 */
    return !(w > 0.0f && x >= 0.0f && y >= 0.0f && x < 4096.0f * w && y < 4096.0f * w && (clips || (z >= 0.0f && z < 65536.0f * w)));
}
/* Where the near plane cuts the side from a, in front of it, to b. */
static inline int kz_cull_cut(const KzCullCorner *a, const KzCullCorner *b, int clips) {
    const float t = a->near / (a->near - b->near);
    const KzCullCorner n = { a->x + t * (b->x - a->x), a->y + t * (b->y - a->y), a->z + t * (b->z - a->z), a->w + t * (b->w - a->w), 0.0f, 0.0f };
    return kz_cull_out(&n, clips);
}
static inline int kz_cull_triangle(const KzCullCorner c[3], int clips) {
    int behind = 0;
    if (clips) for (int i = 0; i < 3; ++i) behind |= (c[i].near < 0.0f) << i;
    if (behind == 7 || (clips && c[0].far < 0.0f && c[1].far < 0.0f && c[2].far < 0.0f)) return 1;
    if (!behind) return kz_cull_out(&c[0], clips) || kz_cull_out(&c[1], clips) || kz_cull_out(&c[2], clips);
    if (behind & (behind - 1)) { /* two of them: one piece is left */
        const int i = behind == 6 ? 0 : behind == 5 ? 1 : 2;
        return kz_cull_out(&c[i], clips) || kz_cull_cut(&c[i], &c[(i + 1) % 3], clips) || kz_cull_cut(&c[i], &c[(i + 2) % 3], clips);
    }
    /* One: two pieces are left, and the PSP looks at each by itself. Where only one of them
     * stays the whole is drawn here: the other half is too much, but no hole is in the ground. */
    const int o = behind >> 1, n = (o + 1) % 3, p = (o + 2) % 3;
    if (kz_cull_out(&c[p], clips) || kz_cull_cut(&c[n], &c[o], clips)) return 1; /* both have these */
    return kz_cull_cut(&c[p], &c[o], clips) && kz_cull_out(&c[n], clips);
}


/* The triangle at index n may be cut by the near plane. Only those are drawn the other way
 * (kz_render.c): a surface drawn once more, in part, has to come out the same both times. */
static inline int kz_near(const KzCullCorner *t) {
    for (int i = 0; i < 3; ++i) if (t[i].near < 0.0f || !(t[i].w > 0.0f)) return 1;
    return 0;
}
static inline void kz_near_add(KzGroup *g, KzClears *all, uint32_t *near, uint32_t *near_end, uint32_t n) {
    if (*near == ~0u) { *near = n; g->clears = 0; g->clear = all ? (uint16_t)all->used : 0u; }
    else if (n > *near_end && all && g->clears < KZ_CLEAR && all->used < KZ_CLEARS && n / 3u <= 65535u) {
        uint16_t *const run = all->run[all->used++];
        run[0] = (uint16_t)(*near_end / 3u); run[1] = (uint16_t)(n / 3u);
        ++g->clears;
    }
    *near_end = n + 3u;
}
/* Is the triangle at index n drawn as one the near plane cuts? */
static inline int kz_near_drawn(const KzGroup *g, const KzClears *all, uint32_t n) {
    if (n < g->near || n >= g->near_end) return 0;
    for (uint32_t k = 0; k < g->clears; ++k) if (n / 3u >= all->run[g->clear + k][0] && n / 3u < all->run[g->clear + k][1]) return 0;
    return 1;
}

typedef struct { uint32_t groups, looked, left_out, known, scanned, near; } KzCull; /* looked: triangles; known: groups their box was enough for; near: triangles the near plane may cut */

/* ---- four floats at a time ---- */
#ifdef __ARM_NEON
#include <arm_neon.h>
typedef float32x4_t KzFour;
/* GCC 14 and newer make four comparisons on the other unit of vcgeq_f32(), as NEON takes the
 * smallest numbers for 0, and each of those waits for its flags. */
static inline uint32x4_t kz4_from(KzFour a, KzFour b) { uint32x4_t to; __asm__("vcge.f32 %q0, %q1, %q2" : "=w"(to) : "w"(a), "w"(b)); return to; } /* a >= b */
static inline uint32x4_t kz4_above(KzFour a, KzFour b) { uint32x4_t to; __asm__("vcgt.f32 %q0, %q1, %q2" : "=w"(to) : "w"(a), "w"(b)); return to; } /* a > b */
static inline KzFour kz4(const float *p) { return vld1q_f32(p); }
static inline KzFour kz4_times(KzFour a, float b) { return vmulq_n_f32(a, b); }
static inline KzFour kz4_add(KzFour a, KzFour b) { return vaddq_f32(a, b); }
static inline KzFour kz4_more(KzFour sum, KzFour a, float b) { return vmlaq_n_f32(sum, a, b); }
static inline KzFour kz4_abs(KzFour a) { return vabsq_f32(a); }
static inline void kz4_store(float *p, KzFour a) { vst1q_f32(p, a); }
#else
typedef struct { float f[4]; } KzFour;
static inline KzFour kz4(const float *p) { KzFour r; memcpy(&r, p, 16); return r; }
static inline KzFour kz4_times(KzFour a, float b) { for (int i = 0; i < 4; ++i) a.f[i] *= b; return a; }
static inline KzFour kz4_add(KzFour a, KzFour b) { for (int i = 0; i < 4; ++i) a.f[i] += b.f[i]; return a; }
static inline KzFour kz4_more(KzFour sum, KzFour a, float b) { for (int i = 0; i < 4; ++i) { const float p = a.f[i] * b; sum.f[i] += p; } return sum; }
static inline KzFour kz4_abs(KzFour a) { for (int i = 0; i < 4; ++i) a.f[i] = fabsf(a.f[i]); return a; }
static inline void kz4_store(float *p, KzFour a) { memcpy(p, &a, 16); }
#endif
/* kz_rows3 */
static inline void kz4_rows3(float (*to)[4], const uint32_t *m) {
#ifdef __ARM_NEON
    const uint32x4x3_t a = vld3q_u32(m);
    for (unsigned r = 0; r < 3u; ++r) vst1q_f32(to[r], vreinterpretq_f32_u32(vshlq_n_u32(a.val[r], 8)));
#else
    kz_rows3(to, m);
#endif
}
/* What a group's view is made of, on its way while an earlier one is looked at: another core wrote it. */
static inline void kz_cull_ahead(const KzOut *out, const KzGroup *g) {
    const uint32_t *const r = out->pool + g->state, *const m = out->pool + g->matrices, *const b = out->pool + g->bone;
    __builtin_prefetch(r + 0x1c); __builtin_prefetch(r + 0x42); __builtin_prefetch(r + 0x4c); __builtin_prefetch(r + 0xd4);
    __builtin_prefetch(m); __builtin_prefetch(m + 8); __builtin_prefetch(m + 16); __builtin_prefetch(m + 24); __builtin_prefetch(m + 32); __builtin_prefetch(m + 39);
    for (uint32_t k = 0; k < g->bones * 12u; k += 8u) __builtin_prefetch(b + k);
}
static inline void kz4_rows(float (*to)[4], const float (*a)[4], unsigned n, const float (*b)[4]) { /* kz_rows */
    const KzFour b0 = kz4(b[0]), b1 = kz4(b[1]), b2 = kz4(b[2]);
    for (unsigned i = 0; i < n; ++i) {
        KzFour r = kz4_times(b0, a[i][0]);
        r = kz4_more(r, b1, a[i][1]);
        r = kz4_more(r, b2, a[i][2]);
        const float last = a[i][3];
        kz4_store(to[i], r);
        to[i][3] += last;
    }
}

/* ---- meshes ---- */
/* Memory the GPU also reads is not cached for the CPU, which waits for each word of it.
 * So what is needed of the meshes a game draws again and again is kept: a box around each,
 * which lies within the limits as a whole, or outside, or beside the picture, most of the
 * time. Those that cross a limit are kept in parts of KZ_PART triangles with a box each,
 * so that few triangles are left to be looked at. A mesh is read anew when one of its
 * vertices has moved (one of three is looked at each picture), and every KZ_MESH_AGE
 * pictures. */
enum { KZ_MESHES = 2048 /* a power of 2 */, KZ_MESH_TRIES = 8, KZ_MESH_AGE = 64, KZ_MESH_WORDS = 384 * 1024, KZ_NO_PLACE = 0xffffffff, KZ_PART = 24 };
typedef struct { float middle[4], half[4]; } KzBox; /* of the model's positions, scaled; [3]: 1, 0 */
typedef struct {
    KzBox box;
    uint32_t vertices, words; /* and all of this part's */
    uint8_t corner[KZ_PART * 3];
    /* x, y, z and weights of each vertex follow */
} KzPart;
typedef struct {
    uint32_t base, mesh, vtype, count, step;
    uint32_t made, used;
    uint32_t at[3], sample[3]; /* the vertices looked at, and what they were */
    KzBox box;
    uint32_t round, parts;     /* in KzMeshes.words, as long as `round` is the same */
    uint8_t usable;            /* no index out of memory, weights that make a whole */
} KzMesh;
typedef struct {
    KzMesh mesh[KZ_MESHES];
    uint32_t picture, round, used;
    uint32_t words[KZ_MESH_WORDS];
    uint8_t name[65536];       /* while reading a part: which vertex an index is, from 1 */
} KzMeshes;

static inline uint32_t kz_mesh_sample(const KzCullView *v, const uint8_t *vertex) {
    uint32_t w[3] = { 0, 0, 0 };
    memcpy(w, vertex + v->f.position, 3u * v->f.unit[3]);
    return ((w[0] * 0x9e3779b1u ^ w[1]) * 0x85ebca6bu ^ w[2]) * 0xc2b2ae35u;
}
static inline void kz_box(const float low[3], const float high[3], KzBox *b) {
    for (unsigned i = 0; i < 3u; ++i) {
        b->middle[i] = (low[i] + high[i]) * 0.5f;
        b->half[i] = (high[i] - low[i]) * 0.5f + 1e-6f * (fabsf(low[i]) + fabsf(high[i]));
    }
    b->middle[3] = 1.0f; b->half[3] = 0.0f;
}
/* Vertices are read three numbers at once, and may be read past their end: this much. */
enum { KZ_VERTEX_ROOM = 112, KZ_MESH_WINDOW = 16 * 1024 };
static inline void kz_index_range(const uint16_t *index, uint32_t count, uint32_t *lowest, uint32_t *highest) {
    uint32_t low = 65535u, high = 0u, k = 0;
#ifdef __ARM_NEON
    if (count >= 8u) {
        uint16x8_t a = vld1q_u16(index), b = a;
        for (k = 8; k + 8u <= count; k += 8u) { const uint16x8_t x = vld1q_u16(index + k); a = vminq_u16(a, x); b = vmaxq_u16(b, x); }
        uint16x4_t c = vpmin_u16(vget_low_u16(a), vget_high_u16(a)), d = vpmax_u16(vget_low_u16(b), vget_high_u16(b));
        c = vpmin_u16(c, c); c = vpmin_u16(c, c); d = vpmax_u16(d, d); d = vpmax_u16(d, d);
        low = vget_lane_u16(c, 0); high = vget_lane_u16(d, 0);
    }
#endif
    for (; k < count; ++k) { const uint32_t id = index[k]; if (id < low) low = id; if (id > high) high = id; }
    *lowest = low; *highest = high;
}
/* The least weight, and the least and the largest sum of a vertex's: looked at once per mesh,
 * as each look makes the A9 wait. What is not a number stays one, in all three. */
#ifdef __ARM_NEON
typedef struct { float32x2_t least, low, high; } KzWatch;
static inline KzFour kz4_all(float a) { return vdupq_n_f32(a); }
static inline KzFour kz4_least(KzFour a, KzFour b) { return vminq_f32(a, b); }
static inline KzFour kz4_most(KzFour a, KzFour b) { return vmaxq_f32(a, b); }
static inline KzFour kz4_numbers(const uint8_t *p, uint32_t type) { /* kz_cull_number: 3, and one that means nothing */
    if (type == 3u) return vreinterpretq_f32_u8(vld1q_u8(p));
    if (type == 2u) return vcvtq_f32_s32(vmovl_s16(vreinterpret_s16_u8(vld1_u8(p))));
    return vcvtq_f32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u8(vld1_u8(p))))));
}
static inline KzWatch kz_watch(void) { return (KzWatch){ vdup_n_f32(1.0f), vdup_n_f32(1.0f), vdup_n_f32(1.0f) }; }
static inline void kz_watch_weights(KzWatch *w, float *to, const uint8_t *p, uint32_t type, uint32_t n) {
    float32x4_t two[2];
    if (type == 3u) { two[0] = vreinterpretq_f32_u8(vld1q_u8(p)); two[1] = vreinterpretq_f32_u8(vld1q_u8(p + 16)); }
    else {
        const uint16x8_t x = type == 2u ? vreinterpretq_u16_u8(vld1q_u8(p)) : vmovl_u8(vld1_u8(p));
        const float unit = type == 2u ? 1.0f / 32768.0f : 1.0f / 128.0f;
        two[0] = vmulq_n_f32(vcvtq_f32_u32(vmovl_u16(vget_low_u16(x))), unit); two[1] = vmulq_n_f32(vcvtq_f32_u32(vmovl_u16(vget_high_u16(x))), unit);
    }
    float all[8];
    vst1q_f32(all, two[0]); vst1q_f32(all + 4, two[1]);
    float32x2_t sum = vdup_n_f32(0.0f);
    for (uint32_t i = 0; i < n; ++i) {
        const float32x2_t share = vld1_dup_f32(all + i);
        vst1_lane_f32(to + i, share, 0);
        w->least = vmin_f32(w->least, share); sum = vadd_f32(sum, share);
    }
    w->low = vmin_f32(w->low, sum); w->high = vmax_f32(w->high, sum);
}
static inline int kz_watch_good(const KzWatch *w) { return vget_lane_f32(w->least, 0) >= 0.0f && vget_lane_f32(w->low, 0) > 0.99f && vget_lane_f32(w->high, 0) < 1.01f; }
#else
typedef struct { int bad; } KzWatch;
static inline KzFour kz4_all(float a) { return (KzFour){ { a, a, a, a } }; }
static inline KzFour kz4_least(KzFour a, KzFour b) { for (int i = 0; i < 4; ++i) if (!(a.f[i] < b.f[i])) a.f[i] = a.f[i] != a.f[i] ? a.f[i] : b.f[i]; return a; }
static inline KzFour kz4_most(KzFour a, KzFour b) { for (int i = 0; i < 4; ++i) if (!(a.f[i] > b.f[i])) a.f[i] = a.f[i] != a.f[i] ? a.f[i] : b.f[i]; return a; }
static inline KzFour kz4_numbers(const uint8_t *p, uint32_t type) {
    const uint32_t unit = type == 3u ? 4u : type;
    return (KzFour){ { kz_cull_number(p, type), kz_cull_number(p + unit, type), kz_cull_number(p + 2u * unit, type), 0.0f } };
}
static inline KzWatch kz_watch(void) { return (KzWatch){ 0 }; }
static inline void kz_watch_weights(KzWatch *w, float *to, const uint8_t *p, uint32_t type, uint32_t n) {
    float sum = 0.0f;
    for (uint32_t i = 0; i < n; ++i) { to[i] = kz_cull_part(p + i * (type == 3u ? 4u : type), type); if (!(to[i] >= 0.0f)) w->bad = 1; sum += to[i]; }
    if (!(sum > 0.99f && sum < 1.01f)) w->bad = 1;
}
static inline int kz_watch_good(const KzWatch *w) { return !w->bad; }
#endif
/* Reads a mesh, in parts, which are kept. Returns 0 for one that has to be looked at the slow way. */
static inline int kz_mesh_read(KzMeshes *all, KzMesh *m, const KzGroup *g, const KzCullView *v, const uint8_t *base, uint32_t room, const uint16_t *index) {
    const uint32_t step = g->step, stride = 3u + v->bones, pt = v->vtype >> 7 & 3u, unit = v->f.unit[3];
    const uint32_t head = (uint32_t)sizeof(KzPart) / 4u, count = g->count - g->count % 3u;
    /* At most: no vertex shared. */
    const uint32_t most = (count / (KZ_PART * 3u) + 1u) * head + count * stride;
    float low[3] = { 1e30f, 1e30f, 1e30f }, high[3] = { -1e30f, -1e30f, -1e30f };
    int good = count && most + KZ_MESH_WINDOW / 4u <= KZ_MESH_WORDS;
    KZ_PHASE(KZ_AT_CULL, g->base < KZ_OWN_BASE ? 3 : 6);
    m->usable = 0; m->round = KZ_NO_PLACE;
    if (!good) return 0;
    /* Its vertices in bursts, a window of them at a time, to the end of the parts' memory for as long
     * as this takes. Of those that lie far apart only a part's own, or one by one. */
    uint32_t lowest, highest;
    kz_index_range(index, count, &lowest, &highest);
    const uint32_t end = highest * step + g->size < room ? highest * step + g->size : room, spare = KZ_MESH_WINDOW / 4u;
    if (all->used + most + spare > KZ_MESH_WORDS) { ++all->round; all->used = 0; }
    uint8_t *const window = (uint8_t *)(((uintptr_t)(all->words + KZ_MESH_WORDS - spare) + 7u) & ~(uintptr_t)7u);
    const uint8_t *seen = NULL; /* where `base` would be, in the window */
    uint32_t seen_from = 0, seen_to = 0, fetched = 0;
    uint32_t at_word = all->used;
    KzWatch watch = kz_watch();
    for (uint32_t k = 0; good && k < count; k += KZ_PART * 3u) {
        KzPart *const part = (KzPart *)(void *)(all->words + at_word);
        const uint32_t corners = count - k < KZ_PART * 3u ? count - k : KZ_PART * 3u;
        float *to = (float *)(void *)(part + 1), a[4], b[4];
        KzFour least = kz4_all(1e30f), most_of = kz4_all(-1e30f);
        uint16_t mine[KZ_PART * 3];
        uint32_t n = 0, first, last;
        kz_index_range(index + k, corners, &first, &last);
        const uint32_t from = first * step, to_byte = last * step + g->size < room ? last * step + g->size : room;
        if ((from < seen_from || to_byte > seen_to) && from < to_byte && to_byte - from <= KZ_MESH_WINDOW - 16u && to_byte - from <= 4u * corners * step + g->size) {
            const uint32_t ahead = end - from < KZ_MESH_WINDOW - 16u ? end - from : KZ_MESH_WINDOW - 16u;
            const uint32_t bytes = from >= seen_from && fetched + ahead <= 2u * count * step ? ahead : to_byte - from;
            seen = kz_near_copy(window, KZ_MESH_WINDOW - 8u, base + from, bytes) - from;
            seen_from = from; seen_to = from + bytes; fetched += bytes;
        }
        const int near = seen && from >= seen_from && to_byte <= seen_to;
        for (uint32_t j = 0; j < corners; ++j) {
            const uint32_t id = index[k + j], at = id * step;
            if (all->name[id]) { part->corner[j] = (uint8_t)(all->name[id] - 1u); continue; }
            if (at + g->size > room) { good = 0; break; }
            uint8_t raw[KZ_VERTEX_ROOM] __attribute__((aligned(8)));
            const uint8_t *p = (near ? seen : base) + at;
            if (!near || at + KZ_VERTEX_ROOM > seen_to) { /* only what is needed of it */
                memcpy(raw + v->f.position, p + v->f.position, 3u * unit);
                if (v->bones) memcpy(raw + v->f.weight, p + v->f.weight, v->bones * v->f.unit[0]);
                p = raw;
            }
            part->corner[j] = (uint8_t)n;
            mine[n] = (uint16_t)id;
            all->name[id] = (uint8_t)++n;
            const KzFour x = kz4_times(kz4_numbers(p + v->f.position, pt), v->scale);
            least = kz4_least(least, x); most_of = kz4_most(most_of, x);
            kz4_store(to, x); /* the fourth is written over, and there is room behind the last */
            if (v->bones) kz_watch_weights(&watch, to + 3, p + v->f.weight, v->vtype >> 9 & 3u, v->bones);
            to += stride;
        }
        for (uint32_t j = 0; j < n; ++j) all->name[mine[j]] = 0;
        part->vertices = n; part->words = head + n * stride;
        at_word += part->words;
        kz4_store(a, least); kz4_store(b, most_of);
        for (unsigned i = 0; i < 3u; ++i) {
            if (!(a[i] > -1e20f && b[i] < 1e20f)) good = 0;
            if (a[i] < low[i]) low[i] = a[i];
            if (b[i] > high[i]) high[i] = b[i];
        }
        kz_box(a, b, &part->box);
    }
    if (v->bones && !kz_watch_good(&watch)) good = 0;
    if (!good) return 0;
    kz_box(low, high, &m->box);
    m->round = all->round; m->parts = all->used; m->usable = 1;
    all->used = at_word;
    m->at[0] = index[0] * step; m->at[1] = index[count / 2u] * step; m->at[2] = index[count - 1u] * step;
    for (unsigned i = 0; i < 3u; ++i) m->sample[i] = kz_mesh_sample(v, base + m->at[i]);
    return 1;
}
static inline KzMesh *kz_mesh(KzMeshes *all, const KzGroup *g, const KzCullView *v, const uint8_t *base, uint32_t room, const uint16_t *index, KzCull *c) {
    uint32_t at = ((g->base ^ g->mesh * 0x9e3779b1u ^ g->vtype * 0x85ebca6bu) * 0xc2b2ae35u) >> 21 & (KZ_MESHES - 1u), old = at;
    for (uint32_t i = 0; i < KZ_MESH_TRIES; ++i, at = (at + 1u) & (KZ_MESHES - 1u)) {
        KzMesh *m = &all->mesh[at];
        if (m->base == g->base && m->mesh == g->mesh && m->vtype == g->vtype && m->count == g->count && m->step == g->step) {
            const uint32_t look = all->picture % 3u;
            if (m->used == all->picture) return m; /* drawn again elsewhere */
            m->used = all->picture;
            if (all->picture - m->made < KZ_MESH_AGE + (at & 31u) && (!m->usable || kz_mesh_sample(v, base + m->at[look]) == m->sample[look])) return m;
            old = at;
            break;
        }
        if (!m->base) { old = at; break; }
        if (all->picture - m->used > all->picture - all->mesh[old].used) old = at;
    }
    KzMesh *m = &all->mesh[old];
    memset(m, 0, sizeof *m);
    m->base = g->base; m->mesh = g->mesh; m->vtype = g->vtype; m->count = g->count; m->step = g->step;
    m->made = m->used = all->picture;
    kz_mesh_read(all, m, g, v, base, room, index);
    ++c->scanned;
    return m;
}

/* What a position is moved by, by columns. `a`: x, y, w and near (or the depth), and `b`
 * what is left to the other limits, 4096 w - x, 4096 w - y, w, and 65536 w - depth (with clipping: what is left to the far plane);
 * at least 0 is inside. `c`: the same for the part of the screen that is drawn to. */
typedef struct { KzFour a[4], b[4], c[4]; } KzSides;
static inline void kz_sides(const float (*row)[4], int clips, const float edge[4], KzSides *s) {
    const float *const d = row[clips ? 4 : 2], *const w = row[3];
#ifdef __ARM_NEON
    /* The limits one by one, then turned: a limit's four numbers go to the four columns. */
    const float32x4_t x = vld1q_f32(row[0]), y = vld1q_f32(row[1]), wide = vld1q_f32(w), deep = vld1q_f32(d), all = vmulq_n_f32(wide, 4096.0f);
    const float32x4_t rows[3][4] = { { x, y, wide, deep },
        { vsubq_f32(all, x), vsubq_f32(all, y), wide, clips ? vld1q_f32(row[5]) : vsubq_f32(vmulq_n_f32(wide, 65536.0f), deep) },
        { vmlsq_n_f32(x, wide, edge[0]), vmlsq_n_f32(y, wide, edge[1]), vsubq_f32(vmulq_n_f32(wide, edge[2]), x), vsubq_f32(vmulq_n_f32(wide, edge[3]), y) } };
    KzFour *const to[3] = { s->a, s->b, s->c };
    for (unsigned k = 0; k < 3u; ++k) {
        const float32x4x2_t p = vtrnq_f32(rows[k][0], rows[k][1]), q = vtrnq_f32(rows[k][2], rows[k][3]);
        to[k][0] = vcombine_f32(vget_low_f32(p.val[0]), vget_low_f32(q.val[0])); to[k][1] = vcombine_f32(vget_low_f32(p.val[1]), vget_low_f32(q.val[1]));
        to[k][2] = vcombine_f32(vget_high_f32(p.val[0]), vget_high_f32(q.val[0])); to[k][3] = vcombine_f32(vget_high_f32(p.val[1]), vget_high_f32(q.val[1]));
    }
#else
    for (unsigned c = 0; c < 4u; ++c) {
        const float a[4] = { row[0][c], row[1][c], w[c], d[c] }, b[4] = { 4096.0f * w[c] - row[0][c], 4096.0f * w[c] - row[1][c], w[c], clips ? row[5][c] : 65536.0f * w[c] - d[c] };
        const float e[4] = { row[0][c] - edge[0] * w[c], row[1][c] - edge[1] * w[c], edge[2] * w[c] - row[0][c], edge[3] * w[c] - row[1][c] };
        s->a[c] = kz4(a); s->b[c] = kz4(b); s->c[c] = kz4(e);
    }
#endif
}
/* The same for places a matrix of the list moves first: what is linear in a place stays so, and
 * nothing has to be turned or read back. `m`: 12 numbers by columns, and one more that may be read. */
static inline void kz_sides_moved(const KzSides *from, const uint32_t *m, KzSides *to) {
    const KzFour *const in[3] = { from->a, from->b, from->c };
    KzFour *const out[3] = { to->a, to->b, to->c };
#ifdef __ARM_NEON
    float32x4_t by[4];
    for (unsigned c = 0; c < 4u; ++c) by[c] = vreinterpretq_f32_u32(vshlq_n_u32(vld1q_u32(m + 3u * c), 8));
    for (unsigned k = 0; k < 3u; ++k) {
        const float32x4_t x = in[k][0], y = in[k][1], z = in[k][2], one = in[k][3];
        float32x4_t r0 = vmulq_lane_f32(x, vget_low_f32(by[0]), 0), r1 = vmulq_lane_f32(x, vget_low_f32(by[1]), 0), r2 = vmulq_lane_f32(x, vget_low_f32(by[2]), 0), r3 = vmulq_lane_f32(x, vget_low_f32(by[3]), 0);
        r0 = vmlaq_lane_f32(r0, y, vget_low_f32(by[0]), 1); r1 = vmlaq_lane_f32(r1, y, vget_low_f32(by[1]), 1); r2 = vmlaq_lane_f32(r2, y, vget_low_f32(by[2]), 1); r3 = vmlaq_lane_f32(r3, y, vget_low_f32(by[3]), 1);
        r0 = vmlaq_lane_f32(r0, z, vget_high_f32(by[0]), 0); r1 = vmlaq_lane_f32(r1, z, vget_high_f32(by[1]), 0); r2 = vmlaq_lane_f32(r2, z, vget_high_f32(by[2]), 0); r3 = vmlaq_lane_f32(r3, z, vget_high_f32(by[3]), 0);
        out[k][0] = r0; out[k][1] = r1; out[k][2] = r2; out[k][3] = vaddq_f32(r3, one);
    }
#else
    for (unsigned k = 0; k < 3u; ++k) for (unsigned c = 0; c < 4u; ++c) {
        const KzFour r = kz4_more(kz4_more(kz4_times(in[k][0], kz_f24(m[3u * c])), in[k][1], kz_f24(m[3u * c + 1u])), in[k][2], kz_f24(m[3u * c + 2u]));
        out[k][c] = c == 3u ? kz4_add(r, in[k][3]) : r;
    }
#endif
}
/* `p`: a place, and another number behind it that may be read. */
#ifdef __ARM_NEON
static inline KzFour kz_sides_at(const KzFour c[4], const float *p) {
    const float32x4_t x = vld1q_f32(p);
    return vaddq_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(c[0], vget_low_f32(x), 0), c[1], vget_low_f32(x), 1), c[2], vget_high_f32(x), 0), c[3]);
}
#else
static inline KzFour kz_sides_at(const KzFour c[4], const float *p) { return kz4_add(kz4_more(kz4_more(kz4_times(c[0], p[0]), c[1], p[1]), c[2], p[2]), c[3]); }
#endif

/* What is linear in a position has its least and most in the box's corners. For each of
 * the 12 limits a bit: all of the box is outside (0..11), all of it is inside (16..27).
 * `add`: rounding, and weights that are not quite a whole. */
#ifdef __ARM_NEON
typedef uint32x4_t KzLimits;
static inline KzLimits kz_limits_all(KzLimits a, KzLimits b) { return vandq_u32(a, b); }
static inline uint32_t kz_limits(KzLimits a) { /* no bit twice: a sum is an or. The CPU waits here for all NEON has to do */
    const uint32x2_t two = vorr_u32(vget_low_u32(a), vget_high_u32(a));
    return vget_lane_u32(vpadd_u32(two, two), 0);
}
#else
typedef uint32_t KzLimits;
static inline KzLimits kz_limits_all(KzLimits a, KzLimits b) { return a & b; }
static inline uint32_t kz_limits(KzLimits a) { return a; }
#endif
static inline KzLimits kz_box_sides(const KzBox *m, const KzSides *side, float add) {
#ifdef __ARM_NEON
    static const uint32_t one[4] = { 1, 2, 4, 8 };
    const uint32x4_t bit = vld1q_u32(one);
    const float32x4_t half = vld1q_f32(m->half), little = vdupq_n_f32(0.01f);
    const float32x4_t *const all[3] = { side->a, side->b, side->c };
    uint32x4_t to = vdupq_n_u32(0);
    #define KZ_SIDE(k) do { \
        const float32x4_t *const c = all[k]; \
        const float32x4_t mid = kz_sides_at(c, m->middle); \
        const float32x4_t wide = vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(vabsq_f32(c[0]), vget_low_f32(half), 0), vabsq_f32(c[1]), vget_low_f32(half), 1), vabsq_f32(c[2]), vget_high_f32(half), 0); \
        const float32x4_t room = vmlaq_n_f32(vaddq_f32(wide, little), vaddq_f32(vabsq_f32(mid), wide), add); \
        const uint32x4_t out = vandq_u32(kz4_above(vdupq_n_f32(0.0f), vaddq_f32(mid, room)), bit), in = vandq_u32(kz4_above(mid, room), bit); \
        to = vorrq_u32(to, vorrq_u32(vshlq_n_u32(out, 4 * k), vshlq_n_u32(in, 16 + 4 * k))); \
    } while (0)
    KZ_SIDE(0); KZ_SIDE(1); KZ_SIDE(2);
    #undef KZ_SIDE
    return to;
#else
    const KzFour *const all[3] = { side->a, side->b, side->c };
    uint32_t to = 0;
    for (unsigned k = 0; k < 3u; ++k) {
        const KzFour *const c = all[k], mid = kz_sides_at(c, m->middle), wide = kz4_more(kz4_more(kz4_times(kz4_abs(c[0]), m->half[0]), kz4_abs(c[1]), m->half[1]), kz4_abs(c[2]), m->half[2]);
        for (unsigned i = 0; i < 4u; ++i) {
            const float room = wide.f[i] + 0.01f + (fabsf(mid.f[i]) + wide.f[i]) * add;
            if (mid.f[i] + room < 0.0f) to |= 1u << (4u * k + i);
            if (mid.f[i] > room) to |= 0x10000u << (4u * k + i);
        }
    }
    return to;
#endif
}
/* 1: every triangle stays, -1: none does or none can be seen, 0: look closer. */
static inline int kz_box_fits(const KzBox *m, const KzSides *side, uint32_t n, float add, int clips) {
    KzLimits each = kz_box_sides(m, side, add);
    for (uint32_t bone = 1; bone < n; ++bone) each = kz_limits_all(each, kz_box_sides(m, &side[bone], add));
    const uint32_t all = kz_limits(each);
    const uint32_t out = all & 0xfffu, in = all >> 16;
    if (clips && (out & 8u)) return -1; /* all behind the near plane */
    /* Beside what is drawn to. Behind the camera left is right: only what is in front
     * counts, and with clipping nothing else is left. */
    if ((out & 0xf00u) && (clips || (in & 4u))) return -1;
    if ((in & 0xffu) == 0xffu) return 1;
    return (in & 4u) && (out & (clips ? 0xb3u : 0xbbu)) ? -1 : 0; /* all in front, and beyond the same limit */
}
/* 1: in front and outside, 2: behind the near plane, 4: neither can be said, 8: only beyond the
 * far plane: the PSP leaves out a triangle that is there with all corners. */
static inline uint8_t kz_code(uint64_t bits, int clips) {
    const uint32_t low = (uint32_t)bits, high = (uint32_t)(bits >> 32);
    if ((low & high) == ~0u) return 0;
    if (clips && !(low >> 24)) return 2;
    if (!(high >> 16 & 255u)) return 4;
    return clips && low == ~0u && (high & 0xffffffu) == 0xffffffu ? 8 : 1;
}
/* What kz_code() looks at, a byte for each limit: noted for a whole part first, as the CPU waits
 * for NEON's whole queue whenever it wants something from it at once. */
static inline void kz_code_note(uint64_t *to, KzFour a, KzFour b) {
#ifdef __ARM_NEON
    const uint32x4_t in = kz4_from(a, vdupq_n_f32(0.0f)), more = kz4_above(b, vdupq_n_f32(0.0f));
    vst1_u64(to, vreinterpret_u64_u8(vmovn_u16(vcombine_u16(vmovn_u32(in), vmovn_u32(more)))));
#else
    uint64_t bits = 0;
    for (int i = 0; i < 4; ++i) { if (a.f[i] >= 0.0f) bits |= (uint64_t)255u << (8 * i); if (b.f[i] > 0.0f) bits |= (uint64_t)255u << (32 + 8 * i); }
    *to = bits;
#endif
}

/* What kz_cull_place() needs, `seen`: from the world to the limits. */
static inline void kz_cull_rows(KzCullView *v, float seen[6][4], const uint32_t *m, const uint32_t *bone) {
    float world[3][4];
    kz4_rows3(world, m);
    kz4_rows(v->row, (const float (*)[4])seen, 6u, (const float (*)[4])world);
    for (uint32_t b = 0; b < v->bones; ++b) kz4_rows3(v->bone[b], bone + 12u * b);
}

/* Takes them out of the indices of the groups from `from` to before `to`. The indices should
 * be in cached memory. `meshes`: kept from picture to picture, zeros at first; `picture` in
 * it has to change with each one; NULL: look at each triangle the plain way. */
static inline void kz_cull_part_of(const KzOut *out, uint32_t from, uint32_t to, const uint8_t *ram, uint32_t ram_bytes, uint32_t ram_base, KzMeshes *meshes, KzCull *c) {
    static const float weigh[4] = { 0.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    KzCullView v;
    KzSides scene, model, side[8]; /* of the world's places, the model's, and those a bone moves */
    uint32_t placed = ~0u;         /* the group v.row and v.bone are of: few need them */
    uint32_t last_matrices = ~0u, last_screen[11] = { ~0u }, last_vtype = ~0u, last_bone = ~0u;
    float edge[4] = { 0 }, seen[6][4] = { { 0 } };
    uint32_t last_view[28] = { 0 };
    int again = 0;
    memset(&v, 0, sizeof v);
    if (!from && out->clears) out->clears->used = 0;
    for (uint32_t i = from; i < to; ++i) {
        KzGroup *g = &out->groups[i];
        if (!g->count || (g->vtype >> 23 & 1u)) continue;
        uint32_t room = out->corner_cap - g->base;
        const uint8_t *base = g->kind == KZ_TRIANGLES ? kz_there(out, ram, ram_bytes, ram_base, g->base, &room) : out->corner + g->base;
        if (!base) continue;
        const uint32_t *r = out->pool + g->state;
        const int clips = (int)(r[0x1c] & 1u);
        uint16_t *index = out->index + g->first;
        KZ_PHASE(KZ_AT_CULL, 1);
        uint32_t n = 0;
        ++c->groups;
        if (!meshes || g->kind == KZ_SPRITES || g->kind == KZ_LINES) {
            kz_cull_view(r, out->pool + g->matrices, out->pool + g->bone, g->vtype, &v);
            last_matrices = last_vtype = last_bone = ~0u;
        }
        if (g->kind == KZ_SPRITES || g->kind == KZ_LINES) { /* two corners the game gave: the first and the last */
            c->looked += g->count / 3u;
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
        if (meshes) {
            /* The view, where it is new. */
            const uint32_t *const m = out->pool + g->matrices;
            if (i + 2u < to) kz_cull_ahead(out, g + 2);
            const uint32_t screen[11] = { r[0x42], r[0x43], r[0x44], r[0x45], r[0x46], r[0x47], (uint32_t)clips, r[0x4c], r[0x4d], r[0xd4], r[0xd5] };
            if (g->vtype != last_vtype) {
                kz_format(g->vtype, &v.f);
                v.vtype = g->vtype; v.scale = weigh[g->vtype >> 7 & 3u];
                v.bones = v.f.weight == 0xffffu ? 0u : (g->vtype >> 14 & 7u) + 1u;
                last_vtype = g->vtype; last_bone = ~0u;
            }
            if (g->matrices != last_matrices || kz_other(screen, last_screen, 11u)) {
                /* The way from the world to the screen is the same for most models of a scene. */
                const int moved = kz_other(screen, last_screen, 7u), other = moved || kz_other(m + 12, last_view, 28u);
                if (other) {
                    float view[3][4], all[6][4];
                    for (unsigned k = 0; k < 4u; ++k) {
                        const float p2 = kz_f24(m[24u + 4u * k + 2u]), p3 = kz_f24(m[24u + 4u * k + 3u]);
                        all[0][k] = kz_f24(r[0x42]) * kz_f24(m[24u + 4u * k]) + kz_f24(r[0x45]) * p3;
                        all[1][k] = kz_f24(r[0x43]) * kz_f24(m[24u + 4u * k + 1u]) + kz_f24(r[0x46]) * p3;
                        all[2][k] = kz_f24(r[0x44]) * p2 + kz_f24(r[0x47]) * p3;
                        all[3][k] = p3;
                        all[4][k] = p2 + p3;
                        all[5][k] = p3 * KZ_FAR - p2;
                    }
                    kz4_rows3(view, m + 12);
                    kz4_rows(seen, (const float (*)[4])all, 6u, (const float (*)[4])view);
                    memcpy(last_view, m + 12, sizeof last_view);
                }
                const int edges = kz_other(screen, last_screen, 11u);
                if (edges) {
                    const float left = (float)(r[0x4c] & 0xffffu) / 16.0f, top = (float)(r[0x4d] & 0xffffu) / 16.0f; /* and a pixel to spare */
                    edge[0] = left + (float)(r[0xd4] & 1023u) - 1.0f; edge[2] = left + (float)(r[0xd5] & 1023u) + 2.0f;
                    edge[1] = top + (float)(r[0xd4] >> 10 & 1023u) - 1.0f; edge[3] = top + (float)(r[0xd5] >> 10 & 1023u) + 2.0f;
                    memcpy(last_screen, screen, sizeof screen);
                }
                if (other || edges) kz_sides((const float (*)[4])seen, clips, edge, &scene);
                kz_sides_moved(&scene, m, &model);
                last_matrices = g->matrices; last_bone = ~0u;
            }
            const uint32_t place = v.bones ? g->bone : 0u;
            if (place != last_bone) {
                for (uint32_t b = 0; b < v.bones; ++b) kz_sides_moved(&model, out->pool + g->bone + 12u * b, &side[b]);
                last_bone = place;
            }
            const KzSides *const limits = v.bones ? side : &model;
            const uint32_t bones = v.bones ? v.bones : 1u;
            const uint32_t used = meshes->used;
            const float add = v.bones ? 0.03001f : 1e-5f;
            KzMesh made = { 0 }, *mesh = &made; /* triangles made for this picture alone are not kept */
            KZ_PHASE(KZ_AT_CULL, 2);
            if (g->kind == KZ_TRIANGLES && g->base < KZ_OWN_BASE) mesh = kz_mesh(meshes, g, &v, base, room, index, c);
            else if (kz_mesh_read(meshes, &made, g, &v, base, room, index) && meshes->used >= used) meshes->used = made.parts;
            KZ_PHASE(KZ_AT_CULL, 1);
            int fits = 0;
            if (mesh->usable && (fits = kz_box_fits(&mesh->box, limits, bones, add, clips)) != 0) {
                ++c->known;
                g->near = g->near_end = 0u;
                if (fits < 0) { c->left_out += g->count / 3u; g->count = 0; }
                continue;
            }
            if (mesh->usable && mesh->round != meshes->round) kz_mesh_read(meshes, mesh, g, &v, base, room, index); /* its parts are gone */
            KZ_PHASE(KZ_AT_CULL, 4);
            if (mesh->usable) {
                const uint32_t stride = 3u + v.bones;
                uint8_t code[KZ_PART * 3];
                uint64_t bits[KZ_PART * 3];
                const KzFour plus_a = model.a[3], plus_b = model.b[3]; /* what is added once, however many bones */
                const uint32_t *next = meshes->words + mesh->parts;
                uint32_t near = ~0u, near_end = 0u;
                for (uint32_t first = 0; first + 3u <= g->count; first += KZ_PART * 3u) {
                    const KzPart *const part = (const KzPart *)(const void *)next;
                    const uint32_t end = first + KZ_PART * 3u < g->count ? first + KZ_PART * 3u : g->count - g->count % 3u;
                    next += part->words;
                    __builtin_prefetch(next); /* the next one's box, while this one is tested */
                    fits = kz_box_fits(&part->box, limits, bones, add, clips);
                    if (fits < 0) { c->left_out += (end - first) / 3u; continue; }
                    if (fits) {
                        if (n != first) memmove(index + n, index + first, (end - first) * 2u);
                        n += end - first;
                        continue;
                    }
                    const float *const places = (const float *)(const void *)(part + 1);
                    KZ_PHASE(KZ_AT_CULL, 9);
                    if (!v.bones) {
                        const KzFour a[4] = { model.a[0], model.a[1], model.a[2], model.a[3] }, b[4] = { model.b[0], model.b[1], model.b[2], model.b[3] };
                        const float *p = places;
                        for (uint32_t k = 0, all = part->vertices; k < all; ++k, p += 3) {
                            __builtin_prefetch(p + 32);
                            kz_code_note(&bits[k], kz_sides_at(a, p), kz_sides_at(b, p));
                        }
                    } else for (uint32_t k = 0; k < part->vertices; ++k) {
                        const float *const p = places + k * stride;
                        __builtin_prefetch(p + 32);
                        KzFour a = kz4_times(kz_sides_at(side[0].a, p), p[3]), b = kz4_times(kz_sides_at(side[0].b, p), p[3]);
                        float sum = p[3];
                        for (uint32_t w = 1; w < v.bones; ++w) {
                            if (p[3u + w] == 0.0f) continue;
                            a = kz4_more(a, kz_sides_at(side[w].a, p), p[3u + w]); b = kz4_more(b, kz_sides_at(side[w].b, p), p[3u + w]);
                            sum += p[3u + w];
                        }
                        a = kz4_more(a, plus_a, 1.0f - sum); b = kz4_more(b, plus_b, 1.0f - sum);
                        kz_code_note(&bits[k], a, b);
                    }
                    for (uint32_t k = 0; k < part->vertices; ++k) code[k] = kz_code(bits[k], clips);
                    c->looked += (end - first) / 3u;
                    for (uint32_t k = first; k < end; k += 3u) {
                        const uint8_t *const corner = part->corner + (k - first);
                        const uint32_t c0 = code[corner[0]], c1 = code[corner[1]], c2 = code[corner[2]], any = c0 | c1 | c2;
                        if (any) {
                            int near_too = 0, gone = ((any & 1u) && !(any & 6u)) || (c0 & c1 & c2 & 10u); /* not so simple where it is cut: one of two pieces may stay */
                            if (!gone && (any & 7u)) { /* the near plane cuts it: rare */
                                KzCullCorner t[3];
                                KZ_PHASE(KZ_AT_CULL, 8);
                                if (placed != i) { kz_cull_rows(&v, seen, m, out->pool + g->bone); placed = i; }
                                for (uint32_t j = 0; j < 3u; ++j) t[j] = kz_cull_place(&v, places + corner[j] * stride);
                                gone = kz_cull_triangle(t, clips);
                                near_too = kz_near(t);
                                ++again;
                                KZ_PHASE(KZ_AT_CULL, 9);
                            }
                            if (gone) { ++c->left_out; continue; }
                            if (near_too) kz_near_add(g, out->clears, &near, &near_end, n);
                        }
                        if (n != k) { index[n] = index[k]; index[n + 1u] = index[k + 1u]; index[n + 2u] = index[k + 2u]; }
                        n += 3u;
                    }
                    KZ_PHASE(KZ_AT_CULL, 4);
                }
                g->count = n;
                g->near = near == ~0u ? 0u : near; g->near_end = near_end;
                KZ_PHASE(KZ_AT_CULL, 1);
                continue;
            }
            kz_cull_rows(&v, seen, m, out->pool + g->bone);
        }
        KZ_PHASE(KZ_AT_CULL, 7);
        KzCullCorner kept[64];
        uint32_t name[64];
        memset(name, 255, sizeof name);
        uint32_t near = ~0u, near_end = 0u;
        c->looked += g->count / 3u;
        for (uint32_t k = 0; k + 3u <= g->count; k += 3u) {
            KzCullCorner t[3];
            for (uint32_t j = 0; j < 3u; ++j) {
                const uint32_t id = index[k + j], at = id * g->step, slot = (id ^ id >> 6) & 63u;
                if (name[slot] != id) {
                    if (at + g->size > room) { kept[slot] = (KzCullCorner){ 0, 0, 0, 0, 0, 0 }; }
                    else kept[slot] = kz_cull_corner(&v, base + at);
                    name[slot] = id;
                }
                t[j] = kept[slot];
            }
            if (kz_cull_triangle(t, clips)) { ++c->left_out; continue; }
            if (n != k) memmove(index + n, index + k, 6);
            if (kz_near(t)) kz_near_add(g, out->clears, &near, &near_end, n);
            n += 3u;
        }
        g->count = n;
        g->near = near == ~0u ? 0u : near; g->near_end = near_end;
    }
    c->near += (uint32_t)again;
}
static inline void kz_cull(const KzOut *out, const KzStats *stats, const uint8_t *ram, uint32_t ram_bytes, uint32_t ram_base, KzMeshes *meshes, KzCull *c) {
    if (meshes) ++meshes->picture;
    kz_cull_part_of(out, 0, stats->groups, ram, ram_bytes, ram_base, meshes, c);
}
