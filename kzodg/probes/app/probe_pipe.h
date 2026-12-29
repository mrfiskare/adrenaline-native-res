/* SPDX-License-Identifier: GPL-3.0-or-later */
/* M0.7: groups the PRIMs of one target into draws and writes their indices, in
 * pure C11 (shared between the PC host tests and the Vita). Its output is what
 * probe_pipe.c issues, so both CPU times belong to the same draws.
 *
 * What M0.6's kzodg_cpu_b2_group() did not do:
 *  - A register written with the value it already has splits nothing, nor does
 *    one that is back at the group's value when the next PRIM comes.
 *  - Only PRIMs into the given target count.
 *  - Small step: games start each strip at a multiple of 16 bytes, which is
 *    seldom a multiple of the vertex size, so strips that lie one after the
 *    other could not share a vertex stream. Here the stream's stride is
 *    gcd(vertex size, 16) and an index counts such steps: vertex i of a strip
 *    is `start + i * (size / step)`. No vertex is copied or converted. */
#ifndef KZODG_PROBE_PIPE_H
#define KZODG_PROBE_PIPE_H

#include "probe_cpu.h"

enum { KZP_WORLD = 1, KZP_VIEW = 2, KZP_PROJ = 4, KZP_TGEN = 8, KZP_BONE = 16, KZP_STATE = 32 };
enum { KZP_TRIANGLES = 0, KZP_SPRITES, KZP_OTHER };
enum {
    KZP_POOL_STATE = 0xf4, /* registers up to 0xf3 are kept with a group */
    KZP_MAX_CHANGED = 48,
};

/* The matrices as the list has them: 24 bit floats, not shifted yet. */
typedef struct {
    uint32_t world[12], view[12], proj[16], tgen[12], bone[96];
} KzpMatrices;

typedef struct {
    uint32_t first, count;  /* indices */
    uint32_t base;          /* guest address of the vertex stream */
    uint32_t vtype;
    uint16_t size, step;    /* bytes of a vertex, and of the stream's stride */
    uint16_t kind, bones;   /* KZP_TRIANGLES...; bones the format has weights for */
    uint32_t changed;       /* KZP_*: differs from the group before */
    uint32_t state;         /* place of its registers in the pool, in words */
    uint32_t matrices;      /* place of its matrices in the pool */
    uint32_t bone;          /* place of its bones in the pool, 12 words each */
} KzpGroup;

typedef struct {
    uint32_t prims, groups, indices, tris, sprites, other;
    uint32_t split_state, split_matrix, split_vertex, split_barrier;
    uint32_t vertex_only;   /* splits the vertices' place alone is to blame for */
    uint32_t matrix_sets, bone_sets, state_sets;
    uint32_t pool_words, bad_index, overflow;
} KzpStats;

typedef struct {
    KzpGroup *groups; uint32_t group_cap;
    uint16_t *index;  uint32_t index_cap;
    uint32_t *pool;   uint32_t pool_cap;
} KzpOut;

typedef struct {
    KzodgCpuState st;
    KzpMatrices held;            /* the open group's */
    uint32_t held_regs[256];
    uint8_t is_changed[256];
    uint8_t changed[KZP_MAX_CHANGED];
} KzpWork;

static inline uint32_t kzodg_fb_target(const uint32_t *regs) { return regs[0x9c] & 0x1ffff0u; }

static inline uint32_t kzp_gcd(uint32_t a, uint32_t b) {
    while (b) { uint32_t t = a % b; a = b; b = t; }
    return a;
}

/* Registers a draw depends on. Matrices and vertex addresses are compared by
 * themselves, transfers are barriers. */
static inline int kzp_affects(uint32_t op) {
    if (op == 0x13u || op == 0x14u) return 0;                 /* OFFSET, ORIGIN: in the address */
    if (op >= 0x2au && op <= 0x2bu) return 0;                 /* bones */
    if (op >= 0x3au && op <= 0x41u) return 0;                 /* world, view, projection, texture */
    if (op == 0xcbu || op == 0xccu) return 0;                 /* TFLUSH, TSYNC */
    if ((op >= 0xb2u && op <= 0xb5u) || (op >= 0xeau && op <= 0xeeu)) return 0; /* transfers */
    return op < KZP_POOL_STATE && kzodg_cpu_reg_affects_draw(op);
}

static inline void kzp_matrix(uint32_t *m, uint32_t *at, uint32_t n, uint32_t val, uint32_t bit, uint32_t *dirty) {
    if (*at < n) {
        if (m[*at] != val) { m[*at] = val; *dirty |= bit; }
        ++*at;
    }
}

static inline void kzp_group(const uint32_t *list, uint32_t words, const uint8_t *mem, uint32_t mem_len,
                             uint32_t ram_base, uint32_t target, int small_step,
                             KzpWork *work, const KzpOut *out, KzpStats *stats) {
    KzodgCpuState *st = &work->st;
    memset(work, 0, sizeof(*work));
    memset(stats, 0, sizeof(*stats));
    uint8_t affects[256];
    for (uint32_t i = 0; i < 256u; ++i) affects[i] = (uint8_t)kzp_affects(i);

    KzpGroup *g = NULL;
    uint32_t n_changed = 0, many_changed = 0, matrix_dirty = 0, barrier = 0, pool = 0, indices = 0;
    uint32_t last_kind = 0;
    int in_target = 0;
    target &= 0x1fffffu;

    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t w = list[i], op = w >> 24, val = w & 0xffffffu;
        if (op != 0x04u) {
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
            case 0x2bu: kzp_matrix(st->bone, &st->bone_idx, 96u, val, KZP_BONE, &matrix_dirty); continue;
            case 0x3bu: kzp_matrix(st->world, &st->world_idx, 12u, val, KZP_WORLD, &matrix_dirty); continue;
            case 0x3du: kzp_matrix(st->view, &st->view_idx, 12u, val, KZP_VIEW, &matrix_dirty); continue;
            case 0x3fu: kzp_matrix(st->proj, &st->proj_idx, 16u, val, KZP_PROJ, &matrix_dirty); continue;
            case 0x41u: kzp_matrix(st->tgen, &st->tgen_idx, 12u, val, KZP_TGEN, &matrix_dirty); continue;
            case 0xeau: barrier = 1; continue; /* a transfer may change what later draws read */
            default: break;
            }
            if (st->regs[op] == val) continue;
            st->regs[op] = val;
            if (op == 0x9cu || op == 0x9du) in_target = kzodg_fb_target(st->regs) == target;
            if (affects[op] && !work->is_changed[op]) {
                if (n_changed < KZP_MAX_CHANGED) { work->is_changed[op] = 1; work->changed[n_changed++] = (uint8_t)op; }
                else many_changed = 1;
            }
            continue;
        }

        const uint32_t type = (val >> 16) & 7u, cnt = val & 0xffffu, vt = st->regs[0x12];
        uint32_t it = 0;
        const uint32_t size = kzodg_cpu_vtype_size(vt, &it), vaddr = st->vaddr, iaddr = st->iaddr;
        if (it == 0u) st->vaddr += cnt * size;
        else st->iaddr += cnt * (it == 1u ? 1u : 2u);
        if (!in_target) { barrier = 1; continue; }
        stats->prims++;
        if (!size || !cnt) continue;

        const uint32_t kind = type >= 3u && type <= 5u ? KZP_TRIANGLES : type == 6u ? KZP_SPRITES : KZP_OTHER;
        const uint32_t step = small_step ? kzp_gcd(size, 16u) : size, times = size / step;

        /* The game's indices and the highest of them. */
        const uint8_t *ip = NULL;
        uint32_t most = cnt - 1u;
        if (it) {
            const uint32_t bytes = cnt * (it == 1u ? 1u : 2u), off = iaddr - ram_base;
            if (it == 3u || iaddr < ram_base || off > mem_len || bytes > mem_len - off || (it == 2u && (off & 1u))) { stats->bad_index++; continue; }
            ip = mem + off;
            most = 0;
            if (it == 1u) { for (uint32_t k = 0; k < cnt; ++k) if (ip[k] > most) most = ip[k]; }
            else { const uint16_t *p = (const uint16_t *)(const void *)ip; for (uint32_t k = 0; k < cnt; ++k) if (p[k] > most) most = p[k]; }
        }

        /* Does it go on with the open group? */
        uint32_t why_state = 0, why_matrix = 0, why_vertex = 0, start = 0;
        if (g) {
            why_state = many_changed;
            for (uint32_t k = 0; k < n_changed && !why_state; ++k)
                why_state = st->regs[work->changed[k]] != work->held_regs[work->changed[k]];
            const uint32_t bones = (vt >> 9) & 3u ? ((vt >> 14) & 7u) + 1u : 0u;
            if (matrix_dirty) {
                if ((matrix_dirty & KZP_WORLD) && memcmp(st->world, work->held.world, sizeof st->world)) why_matrix |= KZP_WORLD;
                if ((matrix_dirty & KZP_VIEW) && memcmp(st->view, work->held.view, sizeof st->view)) why_matrix |= KZP_VIEW;
                if ((matrix_dirty & KZP_PROJ) && memcmp(st->proj, work->held.proj, sizeof st->proj)) why_matrix |= KZP_PROJ;
                if ((matrix_dirty & KZP_TGEN) && memcmp(st->tgen, work->held.tgen, sizeof st->tgen)) why_matrix |= KZP_TGEN;
                if ((matrix_dirty & KZP_BONE) && bones && memcmp(st->bone, work->held.bone, bones * 48u)) why_matrix |= KZP_BONE;
            }
            const uint32_t gap = vaddr - g->base;
            start = gap / step;
            why_vertex = kind != last_kind || size != g->size || vaddr < g->base || gap % step != 0u
                || start > 65535u || most * times > 65535u - start;
        }
        if (!g || why_state || why_matrix || why_vertex || barrier) {
            if (g) {
                stats->split_state += why_state;
                stats->split_matrix += why_matrix != 0u;
                stats->split_vertex += why_vertex;
                stats->split_barrier += barrier;
                stats->vertex_only += why_vertex && !why_state && !why_matrix && !barrier;
            }
            if (most * times > 65535u) { stats->overflow = 1; continue; }
            if (stats->groups >= out->group_cap || pool + KZP_POOL_STATE + 52u + 96u > out->pool_cap) { stats->overflow = 1; break; }
            KzpGroup *n = &out->groups[stats->groups++];
            const int first = g == NULL;
            const uint32_t bones = (vt >> 9) & 3u ? ((vt >> 14) & 7u) + 1u : 0u;
            n->first = indices; n->count = 0;
            n->base = vaddr; n->vtype = vt;
            n->size = (uint16_t)size; n->step = (uint16_t)step;
            n->kind = (uint16_t)kind; n->bones = (uint16_t)bones;
            n->changed = first ? 63u : why_matrix | (why_state ? KZP_STATE : 0u);
            if (first || why_state) {
                n->state = pool;
                memcpy(out->pool + pool, st->regs, KZP_POOL_STATE * 4u);
                memcpy(work->held_regs, st->regs, KZP_POOL_STATE * 4u);
                pool += KZP_POOL_STATE;
                stats->state_sets++;
            } else n->state = g->state;
            if (first || (why_matrix & ~(uint32_t)KZP_BONE)) {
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
            if (bones && (first || (why_matrix & KZP_BONE) || (matrix_dirty & KZP_BONE) || bones > g->bones)) {
                n->bone = pool;
                n->changed |= KZP_BONE;
                memcpy(out->pool + pool, st->bone, bones * 48u);
                memcpy(work->held.bone, st->bone, sizeof st->bone);
                pool += bones * 12u;
                stats->bone_sets++;
            } else n->bone = g ? g->bone : 0u;
            for (uint32_t k = 0; k < n_changed; ++k) work->is_changed[work->changed[k]] = 0;
            n_changed = many_changed = barrier = 0;
            matrix_dirty &= bones ? 0u : (uint32_t)KZP_BONE;
            g = n;
            last_kind = kind;
            start = 0;
        }

        /* Its corners. */
        const uint32_t tris = type == 3u ? cnt / 3u : type == 4u || type == 5u ? (cnt > 2u ? cnt - 2u : 0u) : type == 6u ? cnt / 2u * 2u : 0u;
        if (kind == KZP_SPRITES) stats->sprites += cnt / 2u;
        if (kind == KZP_OTHER) { stats->other++; continue; }
        if (indices + tris * 3u > out->index_cap) { stats->overflow = 1; break; }
        uint16_t *to = out->index + indices;
        const uint16_t *ip16 = (const uint16_t *)(const void *)ip;
#define KZP_AT(k) (uint16_t)(start + times * (it == 0u ? (k) : it == 1u ? ip[k] : ip16[k]))
        if (it == 0u && type == 4u) { /* nearly all there is: no multiplication for each corner */
            uint32_t a = start, b = start + times, c = b + times;
            for (uint32_t k = 0; k < tris; ++k, to += 3) {
                to[0] = (uint16_t)a;
                to[1] = (uint16_t)(k & 1u ? c : b);
                to[2] = (uint16_t)(k & 1u ? b : c);
                a = b; b = c; c += times;
            }
        } else if (type == 3u) {
            for (uint32_t k = 0; k < tris * 3u; ++k) *to++ = KZP_AT(k);
        } else if (type == 4u) {
            for (uint32_t k = 0; k < tris; ++k, to += 3) { to[0] = KZP_AT(k); to[1] = KZP_AT(k + 1u + (k & 1u)); to[2] = KZP_AT(k + 2u - (k & 1u)); }
        } else if (type == 5u) {
            for (uint32_t k = 0; k < tris; ++k, to += 3) { to[0] = KZP_AT(0u); to[1] = KZP_AT(k + 1u); to[2] = KZP_AT(k + 2u); }
        } else {
            /* COST ONLY: a sprite's other two corners need a second stream. */
            for (uint32_t k = 0; k + 1u < cnt; k += 2u, to += 6) {
                const uint16_t a = KZP_AT(k), b = KZP_AT(k + 1u);
                to[0] = a; to[1] = b; to[2] = b; to[3] = a; to[4] = b; to[5] = a;
            }
        }
#undef KZP_AT
        indices += tris * 3u;
        g->count += tris * 3u;
        stats->tris += tris;
    }
    stats->indices = indices;
    stats->pool_words = pool;
}

#endif
