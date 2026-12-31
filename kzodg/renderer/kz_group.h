/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Groups the PRIMs of one target into draws and writes their indices: the first
 * half of the renderer's CPU work, in pure C11 (PC tests and Vita). From the
 * probe's probe_pipe.h (M0.7), which stays as it was measured. New here: the
 * lights' places count as state, a loaded palette is remembered as it was
 * loaded, sprites get their own corners, and a group knows its place in the list.
 *
 *  - A register written with the value it already has splits nothing, nor does
 *    one that is back at the group's value when the next PRIM comes.
 *  - Only PRIMs into the given target count.
 *  - Small step: games start each strip at a multiple of 16 bytes, which is
 *    seldom a multiple of the vertex size, so strips that lie one after the
 *    other could not share a vertex stream. Here the stream's stride is
 *    gcd(vertex size, 16) and an index counts such steps: vertex i of a strip
 *    is `start + i * (size / step)`. No vertex is copied or converted. */
#ifndef KZODG_GROUP_H
#define KZODG_GROUP_H

#include <math.h>
#include <stddef.h>
#include "../probes/app/probe_cpu.h"
#include "kz_pass.h"
#include "kz_phase.h"

enum { KZ_WORLD = 1, KZ_VIEW = 2, KZ_PROJ = 4, KZ_TGEN = 8, KZ_BONE = 16, KZ_STATE = 32,
    KZ_PIXEL = 64, KZ_TEXTURE = 128, KZ_VERTEX = 256, KZ_LIGHT = 512 /* KZ_STATE's parts, by who reads them */ };
enum { KZ_ASKS_VRAM = 1 /* a texture in video memory */, KZ_ASKS_ALPHA = 2 /* blending by the stored alpha */ };
enum { KZ_CLEARS = 4095, KZ_CLEAR = 256 /* of one group */ };
enum { KZ_OWN_BASE = 0x0c000000 /* no PSP has memory there: KzOut.kept */ };
enum { KZ_TRIANGLES = 0, KZ_SPRITES, KZ_LINES /* and points */, KZ_OWN /* triangles whose vertices had to be made */ };
enum {
    KZ_POOL_STATE = 0xf4, /* registers up to 0xf3 are kept with a group */
    KZ_MAX_CHANGED = 48,
    KZ_CLUT_LOW = 0xf0, KZ_CLUT_HIGH = 0xf1, /* where the palette was loaded from; the GE has no such registers */
};

/* The matrices as the list has them: 24 bit floats, not shifted yet. */
typedef struct {
    uint32_t world[12], view[12], proj[16], tgen[12], bone[96];
} KzMatrices;

typedef struct {
    uint32_t first, count;  /* indices */
    uint32_t base;          /* guest address of the vertex stream; all but KZ_TRIANGLES: place in KzOut.corner */
    uint32_t vtype;
    uint16_t size, step;    /* bytes of a vertex, and of the stream's stride */
    uint16_t kind, bones;   /* KZ_TRIANGLES...; bones the format has weights for */
    uint32_t changed;       /* KZ_*: differs from the group before */
    uint32_t state;         /* place of its registers in the pool, in words */
    uint32_t matrices;      /* place of its matrices in the pool */
    uint32_t bone;          /* place of its bones in the pool, 12 words each */
    uint32_t at;            /* its first PRIM, in words of the list */
    uint32_t asks;          /* KZ_ASKS_*: what its state may read of the picture itself */
    uint32_t mesh;          /* KZ_TRIANGLES: a hash of which vertices and indices its draws take */
    uint32_t aux;           /* 1 + the place of its pass in KzOut.plan, 0 without one */
    uint32_t near, near_end; /* which of its indices may have a corner behind the near plane: all, until kz_cull() looked */
    uint16_t clear, clears;  /* runs in there that have none: place of the first in KzOut.clears, and how many */
} KzGroup;
/* From and to, in triangles. A frame's, as kz_cull() finds them. */
typedef struct { uint32_t used; uint16_t run[KZ_CLEARS][2]; } KzClears;

typedef struct {
    uint32_t prims, groups, indices, tris, sprites, other;
    uint32_t split_state, split_matrix, split_vertex, split_barrier;
    uint32_t vertex_only;   /* splits the vertices' place alone is to blame for */
    uint32_t matrix_sets, bone_sets, state_sets;
    uint32_t pool_words, bad_index, overflow, corner_bytes, transfers;
} KzStats;

/* A copy the list has the GE make, often how a game brings a texture from RAM. */
typedef struct {
    uint32_t at;                  /* place in the list, in words */
    uint32_t from, to;            /* guest addresses of the first byte */
    uint32_t row, rows;           /* bytes, rows */
    uint32_t from_pitch, to_pitch;
} KzTransfer;

typedef struct {
    KzTransfer *transfers; uint32_t transfer_cap;
    KzGroup *groups; uint32_t group_cap;
    uint16_t *index;  uint32_t index_cap;
    uint32_t *pool;   uint32_t pool_cap;
    uint8_t *corner;  uint32_t corner_cap; /* the vertices of sprites, lines and KZ_OWN */
    uint32_t *done; /* or NULL. For another core that goes on with the groups meanwhile: how many are finished, and KZ_ALL_DONE once it is all */
    const uint8_t *kept; uint32_t kept_bytes; /* vertices and indices taken before the game wrote others there (kz_keep.h), at KZ_OWN_BASE */
    const KzPlan *plan;     /* or NULL: only the main picture is drawn */
    KzClears *clears;       /* or NULL: all between KzGroup.near and near_end is taken to have such a corner */
} KzOut;
#define KZ_ALL_DONE 0x80000000u


static inline uint32_t kzodg_fb_target(const uint32_t *regs) { return regs[0x9c] & 0x1ffff0u; }

/* This CPU cannot divide: gcd(size, 16) is the lowest bit set. */
static inline uint32_t kz_small_step(uint32_t size) { const uint32_t low = size & (0u - size); return low < 16u ? low : 16u; }
#define KZ_WINDOW 32768u /* steps between the places vertex streams start at */
static inline uint32_t kz_shift(uint32_t power) { return (uint32_t)__builtin_ctz(power); }

/* Registers a draw depends on. Matrices and vertex addresses are compared by
 * themselves, transfers are barriers. */
static inline int kz_affects(uint32_t op) {
    if (op == 0x13u || op == 0x14u) return 0;                 /* OFFSET, ORIGIN: in the address */
    if (op >= 0x2au && op <= 0x2bu) return 0;                 /* bones */
    if (op >= 0x3au && op <= 0x41u) return 0;                 /* world, view, projection, texture */
    if (op == 0xcbu || op == 0xccu) return 0;                 /* TFLUSH, TSYNC */
    if (op >= 0xb0u && op <= 0xb1u) return 0;                 /* CLUT address: counts when loaded */
    if (op >= 0x63u && op <= 0x7fu) return 1;                 /* where the lights are */
    if (op >= 0xf0u && op <= 0xf1u) return 1;                 /* KZ_CLUT_LOW, KZ_CLUT_HIGH */
    if ((op >= 0xb2u && op <= 0xb5u) || (op >= 0xeau && op <= 0xeeu)) return 0; /* transfers */
    return op < KZ_POOL_STATE && kzodg_cpu_reg_affects_draw(op);
}

/* Which halves of a state a register is part of: what kz_pixel, the texture
 * and kz_vertex read (test_host.c proves that they read nothing else). */
static inline uint32_t kz_part(uint32_t op) {
    uint32_t part = 0;
    if ((op >= 0x17u && op <= 0x1bu) || (op >= 0x1du && op <= 0x24u && op != 0x20u) || op == 0x27u || op == 0x28u || op == 0x50u
        || (op >= 0x5eu && op <= 0x62u) || op == 0x91u || op == 0x94u || op == 0x97u || op == 0x9au || op == 0x9bu || op == 0xc0u
        || (op >= 0xc8u && op <= 0xcau) || op == 0xd0u || (op >= 0xd2u && op <= 0xd5u) || (op >= 0xd8u && op <= 0xe1u) || op == 0xc1u || (op >= 0xe6u && op <= 0xe9u)) part |= KZ_PIXEL;
    if ((op >= 0xa0u && op <= 0xafu) || (op >= 0xb8u && op <= 0xbfu) || (op >= 0xc2u && op <= 0xc8u) || op == KZ_CLUT_LOW || op == KZ_CLUT_HIGH) part |= KZ_TEXTURE;
    if ((op >= 0x17u && op <= 0x1cu) || op == 0x1eu || op == 0x1fu || (op >= 0x42u && op <= 0x4du) || op == 0x51u || (op >= 0x53u && op <= 0x9au)
        || op == 0xc0u || op == 0xc1u || (op >= 0xd4u && op <= 0xd7u) || op == 0xc9u || (op >= 0xcdu && op <= 0xcfu) || op == 0xd3u) part |= KZ_VERTEX;
    if (op == 0x12u) part = KZ_PIXEL | KZ_TEXTURE | KZ_VERTEX;
    if ((op >= 0x17u && op <= 0x1bu) || op == 0x51u || (op >= 0x53u && op <= 0x9au)) part |= KZ_LIGHT;
    return part;
}

/* Where the parts of a vertex are, 0xffff for one it lacks. */
typedef struct { uint16_t weight, texcoord, color, normal, position; uint8_t unit[4]; } KzFormat; /* unit: bytes of a number: weight, texcoord, normal, position */

static inline void kz_format(uint32_t vt, KzFormat *f) {
    static const uint8_t bytes[4] = { 0, 1, 2, 4 };
    const uint32_t tt = vt & 3u, ct = vt >> 2 & 7u, nt = vt >> 5 & 3u, pt = vt >> 7 & 3u, wt = vt >> 9 & 3u;
    uint32_t at = wt ? bytes[wt] * ((vt >> 14 & 7u) + 1u) : 0u;
    f->weight = wt ? 0u : 0xffffu;
    f->texcoord = f->color = f->normal = f->position = 0xffffu;
    if (tt) { at = kzodg_cpu_align(at, bytes[tt]); f->texcoord = (uint16_t)at; at += 2u * bytes[tt]; }
    if (ct) { at = kzodg_cpu_align(at, ct == 7u ? 4u : 2u); f->color = (uint16_t)at; at += ct == 7u ? 4u : 2u; }
    if (nt) { at = kzodg_cpu_align(at, bytes[nt]); f->normal = (uint16_t)at; at += 3u * bytes[nt]; }
    if (pt) { at = kzodg_cpu_align(at, bytes[pt]); f->position = (uint16_t)at; }
    f->unit[0] = bytes[wt]; f->unit[1] = bytes[tt]; f->unit[2] = bytes[nt]; f->unit[3] = bytes[pt];
}

static inline float kz_number(const uint8_t *p, uint32_t unit) {
    int16_t s; float f;
    if (unit == 1u) return (float)(int8_t)*p;
    if (unit == 2u) { memcpy(&s, p, 2); return (float)s; }
    memcpy(&f, p, 4);
    return f;
}

/* A sprite's four corners. Its color and depth are the second vertex's; one
 * drawn against exactly one axis of the screen has its texture turned (as in PPSSPP). */
static inline void kz_sprite(const KzFormat *f, uint32_t vt, uint32_t size, const uint8_t *a, const uint8_t *b, uint8_t *to) {
    for (uint32_t c = 0; c < 4u; ++c) memcpy(to + c * size, b, size);
    if (f->position == 0xffffu) return;
    const uint32_t p = f->unit[3], t = f->unit[1];
    memcpy(to + f->position, a + f->position, (vt >> 23 & 1u ? 2u : 3u) * p); /* 0: x0 y0; in 3D z too: kz_sprites_3d moves it */
    memcpy(to + size + f->position + p, a + f->position + p, p);             /* 1: x1 y0 */
    memcpy(to + 2u * size + f->position, a + f->position, p);                /* 2: x0 y1 */
    if (f->texcoord == 0xffffu) return;
    const int turned = (vt >> 23 & 1u) && (kz_number(b + f->position, p) < kz_number(a + f->position, p))
        != (kz_number(b + f->position + p, p) < kz_number(a + f->position + p, p));
    memcpy(to + f->texcoord, a + f->texcoord, 2u * t);
    memcpy(to + (turned ? 2u : 1u) * size + f->texcoord + t, a + f->texcoord + t, t);
    memcpy(to + (turned ? 1u : 2u) * size + f->texcoord, a + f->texcoord, t);
}

/* The format of a vertex mixed from the `morph` ones a game gave: floats, a color of 32 bits. */
static inline uint32_t kz_mixed_type(uint32_t vt) {
    uint32_t to = vt & ~(7u << 18);
    if (vt & 3u) to |= 3u;
    if (vt >> 2 & 7u) to |= 7u << 2;
    if (vt >> 5 & 3u) to |= 3u << 5;
    if (vt >> 7 & 3u) to |= 3u << 7;
    if (vt >> 9 & 3u) to |= 3u << 9;
    return to;
}
/* weights: registers 0x2c.., one for each of the vertices that lie behind one another. */
static inline void kz_mix(uint32_t vt, uint32_t size, const uint32_t *weights, const uint8_t *from, uint8_t *to) {
    const uint32_t n = (vt >> 18 & 7u) + 1u, to_vt = kz_mixed_type(vt), through = vt >> 23 & 1u, ct = vt >> 2 & 7u, bones = vt >> 9 & 3u ? (vt >> 14 & 7u) + 1u : 0u;
    static const float weigh[5] = { 0.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 0.0f, 1.0f };
    KzFormat f, g;
    kz_format(vt, &f); kz_format(to_vt, &g);
    float weight[8], uv[2] = { 0 }, normal[3] = { 0 }, place[3] = { 0 }, bone[8] = { 0 }, color[4] = { 0 };
    for (uint32_t m = 0; m < n; ++m) { const uint32_t u = weights[m] << 8; memcpy(&weight[m], &u, 4); }
    size /= n;
    for (uint32_t m = 0; m < n; ++m, from += size) {
        const float w = weight[m];
        for (uint32_t k = 0; k < bones; ++k) { const uint8_t *p = from + k * f.unit[0]; bone[k] += w * (f.unit[0] == 1u ? (float)*p / 128.0f : f.unit[0] == 2u ? (float)(p[0] | p[1] << 8) / 32768.0f : kz_number(p, 4u)); }
        if (f.texcoord != 0xffffu) for (uint32_t k = 0; k < 2u; ++k) {
            const uint8_t *p = from + f.texcoord + k * f.unit[1];
            const float v = f.unit[1] == 1u ? (float)*p : f.unit[1] == 2u ? (float)(p[0] | p[1] << 8) : kz_number(p, 4u);
            uv[k] += w * v * (through ? 1.0f : weigh[f.unit[1]]);
        }
        if (f.normal != 0xffffu) for (uint32_t k = 0; k < 3u; ++k) normal[k] += w * kz_number(from + f.normal + k * f.unit[2], f.unit[2]) * weigh[f.unit[2]];
        if (f.position != 0xffffu) for (uint32_t k = 0; k < 3u; ++k) {
            float v = kz_number(from + f.position + k * f.unit[3], f.unit[3]);
            if (through && k == 2u && f.unit[3] == 2u && v < 0.0f) v += 65536.0f; /* a depth */
            place[k] += w * v * (through ? 1.0f : weigh[f.unit[3]]);
        }
        if (ct) {
            const uint8_t *p = from + f.color;
            const uint32_t c = p[0] | (uint32_t)p[1] << 8;
            float v[4];
            if (ct == 7u) for (uint32_t k = 0; k < 4u; ++k) v[k] = p[k];
            else if (ct == 6u) for (uint32_t k = 0; k < 4u; ++k) v[k] = (float)((c >> 4u * k & 15u) * 17u);
            else if (ct == 5u) { for (uint32_t k = 0; k < 3u; ++k) v[k] = (float)(c >> 5u * k & 31u) * (255.0f / 31.0f); v[3] = c >> 15 ? 255.0f : 0.0f; }
            else { v[0] = (float)(c & 31u) * (255.0f / 31.0f); v[1] = (float)(c >> 5 & 63u) * (255.0f / 63.0f); v[2] = (float)(c >> 11) * (255.0f / 31.0f); v[3] = 255.0f; }
            for (uint32_t k = 0; k < 4u; ++k) color[k] += w * v[k];
        }
    }
    if (bones) memcpy(to, bone, bones * 4u);
    if (g.texcoord != 0xffffu) memcpy(to + g.texcoord, uv, 8);
    if (g.normal != 0xffffu) memcpy(to + g.normal, normal, 12);
    if (g.position != 0xffffu) memcpy(to + g.position, place, 12);
    if (ct) for (uint32_t k = 0; k < 4u; ++k) to[g.color + k] = (uint8_t)(color[k] <= 0.0f ? 0.0f : color[k] >= 255.0f ? 255.0f : color[k] + 0.5f);
}

#include "kz_curve.h"

/* The numbers of a matrix come in a row, twelve at a time mostly, and are a third of many lists.
 * `i`: the first of them; gives the last one that was taken. */
static inline uint32_t kz_matrix_row(const uint32_t *list, uint32_t i, uint32_t words, uint32_t *m, uint32_t *at, uint32_t n, uint32_t bit, uint32_t *dirty) {
    const uint32_t op = list[i] >> 24;
    uint32_t k = *at, differs = 0;
#ifdef __ARM_NEON
    const uint32x4_t wanted = vdupq_n_u32(op << 24), number = vdupq_n_u32(0xffffffu);
    while (k + 12u <= n && i + 12u <= words) {
        __builtin_prefetch(list + i + KZ_LIST_AHEAD); __builtin_prefetch(list + i + KZ_LIST_AHEAD + 8u);
        const uint32x4_t a = veorq_u32(vld1q_u32(list + i), wanted), b = veorq_u32(vld1q_u32(list + i + 4u), wanted), c = veorq_u32(vld1q_u32(list + i + 8u), wanted);
        const uint32x4_t others = vbicq_u32(vorrq_u32(vorrq_u32(a, b), c), number);
        const uint32x4_t change = vorrq_u32(vorrq_u32(veorq_u32(a, vld1q_u32(m + k)), veorq_u32(b, vld1q_u32(m + k + 4u))), veorq_u32(c, vld1q_u32(m + k + 8u)));
        const uint32x2_t o = vorr_u32(vget_low_u32(others), vget_high_u32(others)), d = vorr_u32(vget_low_u32(change), vget_high_u32(change));
        const uint64_t both = vget_lane_u64(vreinterpret_u64_u32(vpmax_u32(o, d)), 0); /* fetched once: that takes its time */
        if ((uint32_t)both) break; /* fewer than twelve */
        if (both >> 32) { differs = 1; vst1q_u32(m + k, a); vst1q_u32(m + k + 4u, b); vst1q_u32(m + k + 8u, c); }
        k += 12u; i += 12u;
    }
    if (i == words || list[i] >> 24 != op) { *at = k; if (differs) *dirty |= bit; return i - 1u; }
#endif
    do {
        if (!(i & 7u)) __builtin_prefetch(list + i + KZ_LIST_AHEAD);
        const uint32_t val = list[i] & 0xffffffu;
        if (k < n) { differs |= m[k] != val; m[k++] = val; }
        ++i;
    } while (i < words && list[i] >> 24 == op);
    *at = k;
    if (differs) *dirty |= bit;
    return i - 1u;
}

/* A picture's states come again and again: half of them, in some games four of five. Each is
 * written once, a KiB that three cores read; the later groups point to it. */
enum { KZ_STATES = 1024 };
typedef struct { uint32_t hash, at; } KzStateAt;
static inline uint32_t kz_state_word(uint32_t op, uint32_t val) { const uint32_t h = (val ^ op << 24) * 0x9e3779b1u; return (h ^ h >> 15) * 0x85ebca6bu; }
static inline int kz_state_same(const uint32_t *a, const uint32_t *b) {
#ifdef __ARM_NEON
    for (uint32_t i = 0; i + 16u <= KZ_POOL_STATE; i += 16u) {
        __builtin_prefetch(b + i + 48u);
        const uint32x4_t d = vorrq_u32(vorrq_u32(veorq_u32(vld1q_u32(a + i), vld1q_u32(b + i)), veorq_u32(vld1q_u32(a + i + 4u), vld1q_u32(b + i + 4u))),
            vorrq_u32(veorq_u32(vld1q_u32(a + i + 8u), vld1q_u32(b + i + 8u)), veorq_u32(vld1q_u32(a + i + 12u), vld1q_u32(b + i + 12u))));
        const uint32x2_t e = vorr_u32(vget_low_u32(d), vget_high_u32(d));
        if (vget_lane_u64(vreinterpret_u64_u32(e), 0)) return 0;
    }
    return !kz_other(a + (KZ_POOL_STATE & ~15u), b + (KZ_POOL_STATE & ~15u), KZ_POOL_STATE & 15u);
#else
    return !memcmp(a, b, KZ_POOL_STATE * 4u);
#endif
}

typedef struct {
    KzodgCpuState st;
    KzMatrices held;            /* the open group's */
    uint32_t held_regs[256];
    uint8_t is_changed[256];
    uint8_t changed[KZ_MAX_CHANGED];
    KzStateAt states[KZ_STATES]; /* hash: 0 where there is none */
    KzCurve curve;
    uint8_t index[16384 + 8] __attribute__((aligned(8))), vertices[65536 + 8] __attribute__((aligned(8))); /* the game's, for this CPU: see kz_near_copy() */
} KzWork;

/* The PSP's memory is not cached for this CPU, and a byte of it costs as much as a burst. */
static inline void kz_fetch(uint8_t *to, const uint8_t *from, uint32_t bytes) {
#ifdef __arm__
    if (!(((uintptr_t)to | (uintptr_t)from) & 7u)) for (; bytes >= 64u; bytes -= 64u)
        __asm__ volatile("vldmia %0!, {d0-d7}\n\tvstmia %1!, {d0-d7}" : "+r"(from), "+r"(to) : : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "memory");
#endif
    memcpy(to, from, bytes);
}
/* What will be read piece by piece, brought near at once. As it is where it doesn't fit. */
static inline const uint8_t *kz_near_copy(uint8_t *room, uint32_t room_bytes, const uint8_t *from, uint32_t bytes) {
    const uint32_t lead = (uint32_t)((uintptr_t)from & 7u); /* both 8 bytes aligned; before it lies more of the same memory */
    if (bytes > room_bytes - 8u) return from;
    kz_fetch(room, from - lead, bytes + lead);
    return room + lead;
}

/* Vertices and indices from guest address `a` on, and how much memory is left there. */
static inline const uint8_t *kz_there(const KzOut *out, const uint8_t *ram, uint32_t ram_bytes, uint32_t ram_base, uint32_t a, uint32_t *left) {
    const uint8_t *from = ram;
    uint32_t off = a - ram_base, bytes = ram_bytes;
    if (a >= KZ_OWN_BASE) { from = out->kept; off = a - KZ_OWN_BASE; bytes = out->kept_bytes; }
    else if (a < ram_base) return NULL;
    if (off >= bytes) return NULL;
    *left = bytes - off;
    return from + off;
}

/* The triangles of a strip whose corners lie `times` apart, from index `start` on. */
static inline void kz_strip(uint16_t *to, uint32_t start, uint32_t tris, uint32_t times) {
#ifdef __ARM_NEON
    /* Four triangles preserve the alternating winding and fit a single
     * interleaving store. The scalar tail starts on an even triangle. */
    uint32_t pairs = tris & ~3u;
    if (pairs) {
        static const uint16_t order[3][4] = { {0, 1, 2, 3}, {1, 3, 3, 5}, {2, 2, 4, 4} };
        const uint16x4_t base = vdup_n_u16((uint16_t)start), delta = vdup_n_u16((uint16_t)(4u * times));
        uint16x4x3_t row;
        for (uint32_t j = 0; j < 3u; ++j) row.val[j] = vadd_u16(base, vmul_n_u16(vld1_u16(order[j]), (uint16_t)times));
        for (uint32_t k = 0; k < pairs; k += 4u, to += 12u) {
            vst3_u16(to, row);
            for (uint32_t j = 0; j < 3u; ++j) row.val[j] = vadd_u16(row.val[j], delta);
        }
    }
#else
    const uint32_t pairs = 0;
#endif
    uint32_t a = start + pairs * times, b = a + times, c = b + times;
    for (uint32_t k = pairs; k < tris; ++k, to += 3) {
        to[0] = (uint16_t)a;
        to[1] = (uint16_t)(k & 1u ? c : b);
        to[2] = (uint16_t)(k & 1u ? b : c);
        a = b; b = c; c += times;
    }
}

static inline void kz_group(const uint32_t *list, uint32_t words, const uint8_t *mem, uint32_t mem_len,
                             uint32_t ram_base, uint32_t target, int small_step,
                             KzWork *work, const KzOut *out, KzStats *stats) {
    KzodgCpuState *st = &work->st;
    memset(work, 0, offsetof(KzWork, curve));
    memset(work->curve.held, 255, sizeof work->curve.held);
    memset(stats, 0, sizeof(*stats));
    uint8_t affects[256];
    uint16_t parts[256];
    for (uint32_t i = 0; i < 256u; ++i) { affects[i] = (uint8_t)kz_affects(i); parts[i] = (uint16_t)kz_part(i); }
    /* Registers that are only kept: 1, or 2 where a draw depends on them. Nearly the whole list. */
    static const uint8_t special[] = { 0x01, 0x02, 0x04, 0x05, 0x06, 0x10, 0x13, 0x2a, 0x2b, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x9c, 0x9d, 0xc4, 0xea, 0xf0, 0xf1 };
    uint8_t plain[256];
    for (uint32_t i = 0; i < 256u; ++i) plain[i] = affects[i] ? 2u : 1u;
    for (uint32_t i = 0; i < sizeof special; ++i) plain[special[i]] = 0;
    uint32_t last_vt = ~0u, last_size = 0, last_it = 0;

    KzGroup *g = NULL;
    uint32_t corner = 0, n_changed = 0, many_changed = 0, matrix_dirty = 0, barrier = 0, pool = 0, indices = 0;
    uint32_t last_kind = 0, cleared = 256u, state_hash = 0; /* of the registers a draw depends on, as they were for the open group */
    int in_target = 0;
    /* Set after a strip of the open group: the next one goes on with it unless something changed. */
    uint32_t quick = 0, quick_end = 0, quick_shift = 0, quick_times = 0;
    target &= 0x1fffffu;
    const KzPlan *const plan = out->plan && out->plan->passes ? out->plan : NULL;
    uint32_t pass = 0, aux = 0;

    for (uint32_t i = 0; i < words; ++i) {
        if (!(i & 7u)) __builtin_prefetch(list + i + KZ_LIST_AHEAD);
        const uint32_t w = list[i], op = w >> 24, val = w & 0xffffffu;
        if (plain[op]) {
            if (st->regs[op] == val) continue;
            st->regs[op] = val; quick = 0;
            if (plain[op] == 1u || work->is_changed[op]) continue;
            if (n_changed < KZ_MAX_CHANGED) { work->is_changed[op] = 1; work->changed[n_changed++] = (uint8_t)op; }
            else many_changed = 1;
            continue;
        }
        if (op < 0x04u || op > 0x06u) {
            switch (op) {
            case 0x01u: st->vaddr = (st->base | val) + st->offset; continue;
            case 0x02u: st->iaddr = (st->base | val) + st->offset; continue;
            case 0x10u: st->base = (val & 0x0f0000u) << 8; continue;
            case 0x13u: st->offset = val << 8; continue;
            case 0x2au: st->bone_idx = val & 127u; continue;
            case 0x3au: st->world_idx = val & 15u; continue;
            case 0x3cu: st->view_idx = val & 15u; continue;
            case 0x3eu: st->proj_idx = val & 31u; continue;
            case 0x40u: st->tgen_idx = val & 15u; continue;
            case 0x2bu: i = kz_matrix_row(list, i, words, st->bone, &st->bone_idx, 96u, KZ_BONE, &matrix_dirty); continue;
            case 0x3bu: i = kz_matrix_row(list, i, words, st->world, &st->world_idx, 12u, KZ_WORLD, &matrix_dirty); continue;
            case 0x3du: i = kz_matrix_row(list, i, words, st->view, &st->view_idx, 12u, KZ_VIEW, &matrix_dirty); continue;
            case 0x3fu: i = kz_matrix_row(list, i, words, st->proj, &st->proj_idx, 16u, KZ_PROJ, &matrix_dirty); continue;
            case 0x41u: i = kz_matrix_row(list, i, words, st->tgen, &st->tgen_idx, 12u, KZ_TGEN, &matrix_dirty); continue;
            case 0xeau: { /* it may change what later draws read */
                const uint32_t *r = st->regs, bytes = val & 1u ? 4u : 2u;
                if (stats->transfers == out->transfer_cap) { stats->overflow = 1; return; }
                KzTransfer *t = &out->transfers[stats->transfers++];
                t->at = i;
                t->from_pitch = (r[0xb3] & 0x7ffu) * bytes; t->to_pitch = (r[0xb5] & 0x7ffu) * bytes;
                t->row = ((r[0xee] & 0x3ffu) + 1u) * bytes; t->rows = (r[0xee] >> 10 & 0x3ffu) + 1u;
                t->from = ((r[0xb2] & 0xfffff0u) | (r[0xb3] & 0xff0000u) << 8) + (r[0xeb] >> 10 & 0x3ffu) * t->from_pitch + (r[0xeb] & 0x3ffu) * bytes;
                t->to = ((r[0xb4] & 0xfffff0u) | (r[0xb5] & 0xff0000u) << 8) + (r[0xec] >> 10 & 0x3ffu) * t->to_pitch + (r[0xec] & 0x3ffu) * bytes;
                barrier = 1;
                continue;
            }
            case 0xf0u: case 0xf1u: continue;
            case 0xc4u:
                for (uint32_t k = 0; k < 2u; ++k) if (st->regs[KZ_CLUT_LOW + k] != st->regs[0xb0u + k]) {
                    st->regs[KZ_CLUT_LOW + k] = st->regs[0xb0u + k];
                    if (!work->is_changed[KZ_CLUT_LOW + k]) {
                        if (n_changed < KZ_MAX_CHANGED) { work->is_changed[KZ_CLUT_LOW + k] = 1; work->changed[n_changed++] = (uint8_t)(KZ_CLUT_LOW + k); }
                        else many_changed = 1;
                    }
                }
                break;
            default: break;
            }
            if (st->regs[op] == val) continue;
            st->regs[op] = val; quick = 0;
            if (op == 0x9cu || op == 0x9du) in_target = kzodg_fb_target(st->regs) == target;
            if (affects[op] && !work->is_changed[op]) {
                if (n_changed < KZ_MAX_CHANGED) { work->is_changed[op] = 1; work->changed[n_changed++] = (uint8_t)op; }
                else many_changed = 1;
            }
            continue;
        }

        if (quick && val >> 16 == 4u && i < quick_end && !(n_changed | many_changed | matrix_dirty | barrier)) {
            /* Models are thousands of short strips, and nothing between most of them. */
            const uint32_t cnt = val & 0xffffu, at = st->vaddr, gap = at - g->base, start = gap >> quick_shift;
            if (at >= g->base && start << quick_shift == gap && start + cnt * quick_times <= 65535u && indices + cnt * 3u <= out->index_cap) {
                st->vaddr += cnt * last_size;
                stats->prims++;
                if (cnt < 3u) continue;
                kz_strip(out->index + indices, start, cnt - 2u, quick_times);
                g->mesh = ((g->mesh ^ start) * 0x9e3779b1u + (cnt << 3 | 4u)) * 0x85ebca6bu;
                indices += (cnt - 2u) * 3u; g->count += (cnt - 2u) * 3u; stats->tris += cnt - 2u;
                continue;
            }
        }
        const uint32_t curve = op != 0x04u, points_across = val & 255u, points_down = val >> 8 & 255u;
        const uint32_t type = curve ? 8u : (val >> 16) & 7u, cnt = curve ? points_across * points_down : val & 0xffffu, vt = st->regs[0x12];
        if (vt != last_vt) { last_it = 0; last_size = kzodg_cpu_vtype_size(vt, &last_it); last_vt = vt; }
        const uint32_t it = last_it, given = last_size, vaddr = st->vaddr, iaddr = st->iaddr;
        if (it == 0u) st->vaddr += cnt * given;
        else st->iaddr += cnt * (it == 1u ? 1u : 2u);
        if (plan) {
            while (pass + 1u < plan->passes && i >= plan->pass[pass].end) ++pass;
            const KzPass *const q = &plan->pass[pass];
            const uint32_t now = pass + 1u;
            in_target = q->wanted && !(i >= plan->copy && i < plan->copy_end);
            if (now != aux) { barrier = 1; aux = now; }
        }
        if (!in_target) { barrier = 1; continue; }
        stats->prims++;
        if (!given || !cnt) continue;
        if (type == 7u) { stats->other++; continue; }
        uint32_t across = 0, down = 0;
        /* The game's indices and the highest of them. */
        const uint8_t *ip = NULL;
        uint32_t most = cnt - 1u;
        if (it) {
            const uint32_t bytes = cnt * (it == 1u ? 1u : 2u);
            uint32_t left = 0;
            const uint8_t *const from = it == 3u ? NULL : kz_there(out, mem, mem_len, ram_base, iaddr, &left);
            if (!from || bytes > left || (it == 2u && (iaddr & 1u))) { stats->bad_index++; continue; }
            ip = kz_near_copy(work->index, sizeof work->index, from, bytes);
            most = 0;
            if (it == 1u) { for (uint32_t k = 0; k < cnt; ++k) if (ip[k] > most) most = ip[k]; }
            else { const uint16_t *p = (const uint16_t *)(const void *)ip; for (uint32_t k = 0; k < cnt; ++k) if (p[k] > most) most = p[k]; }
        }

        /* Most triangles are drawn from where the game has them. Mixed vertices are not there,
         * nor are those of flat triangles, which take their last corner's color. */
        const uint32_t mixed = vt >> 18 & 7u, own_vt = curve ? kz_curve_type(vt, st->regs) : mixed ? kz_mixed_type(vt) : vt, size = mixed || curve ? kzodg_cpu_vtype_size(own_vt, NULL) : given;
        const uint8_t *vertices = NULL;
        uint32_t flat = 0;
        if (type >= 3u && type <= 5u && !(st->regs[0x50] & 1u) && ((vt >> 2 & 7u) || ((vt >> 5 & 3u) && (st->regs[0x17] & 1u) && !(vt >> 23 & 1u)))) flat = 1;
        if (mixed || flat || type < 3u || type == 6u || curve) {
            uint32_t left = 0;
            const uint8_t *const from = kz_there(out, mem, mem_len, ram_base, vaddr, &left);
            if (!from || (most + 1u) * given > left) { stats->bad_index++; continue; }
            vertices = (most + 1u) >> 3 <= cnt ? kz_near_copy(work->vertices, sizeof work->vertices, from, (most + 1u) * given) : from;
        }
#define KZ_INDEX(k) (it == 0u ? (k) : it == 1u ? (uint32_t)ip[k] : (uint32_t)((const uint16_t *)(const void *)ip)[k])
        KzFormat f = { 0 };
        if (vertices) kz_format(own_vt, &f);
        const uint32_t hue = (vt >> 2 & 7u) == 7u ? 4u : 2u;
        if (flat && !mixed && f.color != 0xffffu) { /* one color all over is no different */
            const uint8_t *const c = vertices + f.color;
            uint32_t k = 1;
            while (k < cnt && !memcmp(c + KZ_INDEX(k) * size, c + KZ_INDEX(0u) * size, hue)) ++k;
            flat = k < cnt;
        }
        if (curve) {
            uint32_t cut[2] = { st->regs[0x36] & 127u, st->regs[0x36] >> 8 & 127u };
            const uint32_t open = op == 0x06u ? val >> 16 : 0u;
            if (cnt > KZ_CURVE_POINTS || points_across < 4u || points_down < 4u || !(vt >> 7 & 3u) || (st->regs[0x37] & 3u)) { stats->other++; continue; }
            kz_curve_control(work->curve.point, cnt, vt, given, st->regs, st->bone, vertices, ip, it);
            if (!kz_curve_cuts(&work->curve, st->regs, st->world, st->view, st->proj, vt, points_across, points_down, (int)(st->regs[0x17] & 1u), cut)) continue;
            across = kz_basis(work->curve.across, points_across, cut[0], op == 0x06u, open & 3u);
            down = kz_basis(work->curve.down, points_down, cut[1], op == 0x06u, open >> 2 & 3u);
            if (!across || !down || across * down > 65535u) { stats->other++; continue; }
        }
        const uint32_t kind = type == 6u ? KZ_SPRITES : type < 3u ? KZ_LINES : mixed || flat || curve ? KZ_OWN : KZ_TRIANGLES;
        const int fine = small_step && kind == KZ_TRIANGLES;
        const uint32_t small = fine ? kz_small_step(size) : size, smalls = fine ? size >> kz_shift(small) : 1u;
        const uint32_t step = most * smalls > 65535u ? size : small, times = step == size ? 1u : smalls; /* a long strip needs whole steps */
        const uint32_t tris = curve ? (across - 1u) * (down - 1u) * 2u : type == 3u ? cnt / 3u : type == 4u || type == 5u ? (cnt > 2u ? cnt - 2u : 0u) : type == 6u ? cnt / 2u * 2u
            : type == 0u ? cnt * 2u : type == 1u ? cnt / 2u * 2u : (cnt - 1u) * 2u;
        const uint32_t made = kind == KZ_TRIANGLES ? 0u : kind != KZ_OWN ? tris * 2u : curve ? across * down : flat ? tris * 3u : most + 1u; /* vertices */
        if (!tris) continue;
        if (made > 65535u) { stats->overflow = 1; continue; }

        /* A clear leaves its vertices' alpha in the stencil, and a group has room for one value. */
        if ((st->regs[0xd3] & 0x201u) == 0x201u && (vt >> 2 & 7u)) {
            uint32_t alpha = 256u;
            if (vertices && !mixed && f.color != 0xffffu) alpha = vertices[KZ_INDEX(type == 6u ? 1u : 0u) * given + f.color + hue - 1u];
            if (alpha != cleared || alpha > 255u) barrier = 1;
            cleared = alpha;
        }

        /* Does it go on with the open group? */
        uint32_t why_state = 0, why_matrix = 0, why_vertex = 0, start = 0, part = 0;
        if (g) {
            why_state = many_changed;
            part = many_changed ? KZ_PIXEL | KZ_TEXTURE | KZ_VERTEX | KZ_LIGHT : 0u;
            for (uint32_t k = 0; k < n_changed; ++k) {
                const uint32_t c = work->changed[k];
                if (st->regs[c] == work->held_regs[c]) continue;
                why_state = 1;
                part |= parts[c];
                if (c == 0xb8u && vt >> 23 & 1u) part |= KZ_VERTEX; /* the texture's size scales its coordinates */
            }
            const uint32_t bones = !curve && (vt >> 9) & 3u ? ((vt >> 14) & 7u) + 1u : 0u;
            if (matrix_dirty) {
                if ((matrix_dirty & KZ_WORLD) && kz_other(st->world, work->held.world, sizeof st->world / 4u)) why_matrix |= KZ_WORLD;
                if ((matrix_dirty & KZ_VIEW) && kz_other(st->view, work->held.view, sizeof st->view / 4u)) why_matrix |= KZ_VIEW;
                if ((matrix_dirty & KZ_PROJ) && kz_other(st->proj, work->held.proj, sizeof st->proj / 4u)) why_matrix |= KZ_PROJ;
                if ((matrix_dirty & KZ_TGEN) && kz_other(st->tgen, work->held.tgen, sizeof st->tgen / 4u)) why_matrix |= KZ_TGEN;
                if ((matrix_dirty & KZ_BONE) && bones && kz_other(st->bone, work->held.bone, bones * 12u)) why_matrix |= KZ_BONE;
            }
            if (kind != KZ_TRIANGLES) {
                start = (corner - g->base) / size;
                why_vertex = kind != last_kind || size != g->size || start > 65535u || made > 65535u - start;
            } else {
                const uint32_t gap = vaddr - g->base;
                const int even = !(step & (step - 1u));
                start = even ? gap >> kz_shift(step) : vaddr < g->base ? 0u : gap / step;
                why_vertex = kind != last_kind || size != g->size || step != g->step || vaddr < g->base || (even ? gap & (step - 1u) : gap - start * step) != 0u
                    || start > 65535u || most * times > 65535u - start;
            }
        }
        if (!g || why_state || why_matrix || why_vertex || barrier) {
            if (g) {
                stats->split_state += why_state;
                stats->split_matrix += why_matrix != 0u;
                stats->split_vertex += why_vertex;
                stats->split_barrier += barrier;
                stats->vertex_only += why_vertex && !why_state && !why_matrix && !barrier;
            }
            if (kind != KZ_TRIANGLES) corner = kzodg_cpu_align(corner, 16u);
            if (most * times > 65535u) { stats->overflow = 1; continue; }
            if (stats->groups >= out->group_cap || pool + KZ_POOL_STATE + 52u + 96u > out->pool_cap) { stats->overflow = 1; break; }
            if (out->done) __atomic_store_n(out->done, stats->groups, __ATOMIC_RELEASE);
            KzGroup *n = &out->groups[stats->groups++];
            n->near = 0u; n->near_end = ~0u; n->aux = aux;
            n->clear = n->clears = 0u;
            const int first = g == NULL;
            const uint32_t bones = !curve && (vt >> 9) & 3u ? ((vt >> 14) & 7u) + 1u : 0u;
            n->first = indices; n->count = 0; n->at = i; n->mesh = 0;
            n->base = kind != KZ_TRIANGLES ? corner : vaddr; n->vtype = own_vt;
            n->size = (uint16_t)size; n->step = (uint16_t)step;
            n->kind = (uint16_t)kind; n->bones = (uint16_t)bones;
            n->changed = (uint16_t)(first ? 0xffffu : why_matrix | (why_state ? KZ_STATE : 0u) | part);
            if (first || why_state) {
                if (first || many_changed) {
                    memcpy(work->held_regs, st->regs, KZ_POOL_STATE * 4u);
                    state_hash = 0;
                    for (uint32_t k = 0; k < KZ_POOL_STATE; ++k) if (affects[k]) state_hash += kz_state_word(k, st->regs[k]);
                } else for (uint32_t k = 0; k < n_changed; ++k) {
                    const uint32_t c = work->changed[k];
                    state_hash += kz_state_word(c, st->regs[c]) - kz_state_word(c, work->held_regs[c]);
                    work->held_regs[c] = st->regs[c];
                }
                const uint32_t apart = aux && !plan->pass[pass].main, hash = (state_hash + kz_state_word(0u, own_vt)) | 1u, given_vt = st->regs[0x12];
                KzStateAt *const known = &work->states[hash >> 22];
                st->regs[0x12] = own_vt;
                const int again = !apart && known->hash == hash && kz_state_same(st->regs, out->pool + known->at);
                n->state = again ? known->at : pool;
                if (!again) memcpy(out->pool + pool, st->regs, KZ_POOL_STATE * 4u);
                if (!again && !apart) { known->hash = hash; known->at = pool; }
                st->regs[0x12] = given_vt;
                if (apart) { /* the main picture as its texture: asked for as the main picture's own draws do */
                    const uint32_t a = st->regs[0xa0] & 0x1ffff0u;
                    const KzPass *m = NULL;
                    for (uint32_t k = 0; k < plan->pass[pass].reads; ++k) if (plan->pass[pass].read[k].from == KZ_FROM_MAIN && plan->pass[pass].read[k].address == a)
                        for (uint32_t j = 0; j < pass; ++j) if (plan->pass[j].main) m = &plan->pass[j];
                    if (m) { out->pool[pool + 0x9cu] = m->target; out->pool[pool + 0x9du] = m->stride | 0x040000u; out->pool[pool + 0xd2u] = m->psm; }
                }
                const uint32_t *const q = st->regs, from = q[0xdf] & 15u, by = q[0xdf] >> 4 & 15u;
                n->asks = ((q[0x1e] & 1u) && !(q[0xd3] & 1u) && (q[0xa8] & 0x0f0000u) == 0x040000u ? KZ_ASKS_VRAM : 0u)
                    | ((q[0x21] & 1u) && (from == 4u || from == 5u || from == 8u || from == 9u || by == 4u || by == 5u || by == 8u || by == 9u) ? KZ_ASKS_ALPHA : 0u);
                if (!again) { pool += KZ_POOL_STATE; stats->state_sets++; }
            } else { n->state = g->state; n->asks = g->asks; }
            if (first || (why_matrix & ~(uint32_t)KZ_BONE)) {
                n->matrices = pool;
                memcpy(out->pool + pool, st->world, 48u);
                memcpy(out->pool + pool + 12u, st->view, 48u);
                memcpy(out->pool + pool + 24u, st->proj, 64u);
                memcpy(out->pool + pool + 40u, st->tgen, 48u);
                memcpy(work->held.world, st->world, 48u); memcpy(work->held.view, st->view, 48u);
                memcpy(work->held.proj, st->proj, 64u); memcpy(work->held.tgen, st->tgen, 48u);
                pool += 52u;
                stats->matrix_sets++;
            } else n->matrices = g->matrices;
            /* A format with more weights reads bones the last one did not. */
            if (bones && (first || (why_matrix & KZ_BONE) || (matrix_dirty & KZ_BONE) || bones > g->bones)) {
                n->bone = pool;
                n->changed |= KZ_BONE;
                memcpy(out->pool + pool, st->bone, bones * 48u);
                memcpy(work->held.bone, st->bone, sizeof st->bone);
                pool += bones * 12u;
                stats->bone_sets++;
            } else n->bone = g ? g->bone : 0u;
            for (uint32_t k = 0; k < n_changed; ++k) work->is_changed[work->changed[k]] = 0;
            n_changed = many_changed = barrier = 0;
            matrix_dirty &= bones ? 0u : (uint32_t)KZ_BONE;
            g = n;
            last_kind = kind;
            start = 0;
            if (fine && !(step & (step - 1u))) {
                /* From the start of a window of its own size in memory, not from its first vertex:
                 * most neighbours then share a stream, and a stream is most of what a draw costs. */
                const uint32_t k = vaddr >> kz_shift(step) & (KZ_WINDOW - 1u), back = k << kz_shift(step);
                if (vaddr - (vaddr >= KZ_OWN_BASE ? (uint32_t)KZ_OWN_BASE : ram_base) >= back && k + most * times <= 65535u) { start = k; n->base = vaddr - back; }
            }
        }

        /* Its corners. */
        if (kind == KZ_SPRITES) stats->sprites += cnt / 2u;
        if (indices + tris * 3u > out->index_cap) { stats->overflow = 1; break; }
        uint16_t *to = out->index + indices;
        const uint16_t *ip16 = (const uint16_t *)(const void *)ip;
#define KZ_AT(k) (uint16_t)(start + times * (it == 0u ? (k) : it == 1u ? ip[k] : ip16[k]))
        if (kind != KZ_TRIANGLES) {
            if (corner + made * size > out->corner_cap) { stats->overflow = 1; break; }
            uint8_t mix[3][96];
            const uint8_t *from[3];
#define KZ_FROM(n, k) do { const uint8_t *q = vertices + KZ_INDEX(k) * given; if (mixed) { kz_mix(vt, given, st->regs + 0x2c, q, mix[n]); q = mix[n]; } from[n] = q; } while (0)
            uint8_t *v = out->corner + corner;
            if (curve) {
                kz_curve_corners(&work->curve, points_across, across, down, vt, own_vt, size, (int)(st->regs[0x38] & 1u), v);
                for (uint32_t y = 0; y + 1u < down; ++y) for (uint32_t x = 0; x + 1u < across; ++x, to += 6) {
                    const uint32_t a = start + y * across + x, b = a + across;
                    to[0] = (uint16_t)a; to[1] = (uint16_t)b; to[2] = (uint16_t)(a + 1u);
                    to[3] = (uint16_t)(a + 1u); to[4] = (uint16_t)b; to[5] = (uint16_t)(b + 1u);
                }
            } else if (kind == KZ_OWN && !flat) {
                for (uint32_t k = 0; k < made; ++k) kz_mix(vt, given, st->regs + 0x2c, vertices + k * given, v + k * size);
                for (uint32_t k = 0; k < tris; ++k, to += 3) {
                    const uint32_t odd = type == 4u && (k & 1u), first = type == 3u ? 3u * k : type == 4u ? k : 0u, second = type == 5u ? k + 1u : first + 1u;
                    to[0] = (uint16_t)(start + KZ_INDEX(first)); to[1] = (uint16_t)(start + KZ_INDEX(second + odd)); to[2] = (uint16_t)(start + KZ_INDEX(second + 1u - odd));
                }
            } else if (kind == KZ_OWN) {
                const int turn = f.normal != 0xffffu && (st->regs[0x17] & 1u) && !(st->regs[0xc0] & 3u);
                for (uint32_t k = 0; k < tris; ++k, to += 3, start += 3u) {
                    const uint32_t first = type == 3u ? 3u * k : type == 4u ? k : 0u, second = type == 5u ? k + 1u : first + 1u;
                    KZ_FROM(0, first); KZ_FROM(1, second); KZ_FROM(2, second + 1u);
                    for (uint32_t c = 0; c < 3u; ++c, v += size) {
                        memcpy(v, from[c], size);
                        if (f.color != 0xffffu) memcpy(v + f.color, from[2] + f.color, mixed ? 4u : hue);
                        if (turn) memcpy(v + f.normal, from[2] + f.normal, 3u * f.unit[2]);
                    }
                    const uint32_t odd = type == 4u && (k & 1u);
                    to[0] = (uint16_t)start; to[1] = (uint16_t)(start + 1u + odd); to[2] = (uint16_t)(start + 2u - odd);
                }
            } else for (uint32_t k = 0; k < tris / 2u; ++k, to += 6, start += 4u, v += 4u * size) {
                const uint32_t first = type == 0u || type == 2u ? k : 2u * k, second = type == 0u ? k : first + 1u;
                KZ_FROM(0, first); KZ_FROM(1, second);
                if (kind == KZ_SPRITES) kz_sprite(&f, own_vt, size, from[0], from[1], v);
                else {
                    for (uint32_t c = 0; c < 4u; ++c) memcpy(v + c * size, from[c >> 1], size);
                    if (!(st->regs[0x50] & 1u) && f.color != 0xffffu) for (uint32_t c = 0; c < 2u; ++c) memcpy(v + c * size + f.color, from[1] + f.color, mixed ? 4u : hue);
                }
                to[0] = (uint16_t)start; to[1] = (uint16_t)(start + 1u); to[2] = (uint16_t)(start + 2u);
                to[3] = to[2]; to[4] = to[1]; to[5] = (uint16_t)(start + 3u);
            }
#undef KZ_FROM
            corner += made * size;
        } else if (it == 0u && type == 4u) { /* nearly all there is: no multiplication for each corner */
            kz_strip(to, start, tris, times);
        } else if (type == 3u) {
            for (uint32_t k = 0; k < tris * 3u; ++k) *to++ = KZ_AT(k);
        } else if (type == 4u) {
            for (uint32_t k = 0; k < tris; ++k, to += 3) { to[0] = KZ_AT(k); to[1] = KZ_AT(k + 1u + (k & 1u)); to[2] = KZ_AT(k + 2u - (k & 1u)); }
        } else for (uint32_t k = 0; k < tris; ++k, to += 3) { to[0] = KZ_AT(0u); to[1] = KZ_AT(k + 1u); to[2] = KZ_AT(k + 2u); }
#undef KZ_INDEX
#undef KZ_AT
        if (kind == KZ_TRIANGLES) {
            uint32_t which = it ? iaddr : 0u;
            /* Indices in a copy: the next frame has others at that place. */
            if (it && iaddr >= KZ_OWN_BASE) { const uint32_t bytes = cnt * it; which = bytes; for (uint32_t k = 0; k < bytes; ++k) which = (which ^ ip[k]) * 0x01000193u; }
            g->mesh = ((g->mesh ^ start) * 0x9e3779b1u + (cnt << 3 | type)) * 0x85ebca6bu + which;
        }
        indices += tris * 3u;
        g->count += tris * 3u;
        stats->tris += tris;
        quick = kind == KZ_TRIANGLES && it == 0u && fine && step == small && !(step & (step - 1u)) && !vertices && (st->regs[0xd3] & 0x201u) != 0x201u;
        if (quick) { quick_end = plan ? plan->pass[pass].end : words; quick_shift = kz_shift(step); quick_times = times; }
    }
    stats->indices = indices;
    stats->pool_words = pool;
    stats->corner_bytes = corner;
    if (out->done) __atomic_store_n(out->done, stats->groups | KZ_ALL_DONE, __ATOMIC_RELEASE);
}

#endif
