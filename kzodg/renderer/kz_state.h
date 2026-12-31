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
enum { KZ_UNIFORMS = 8, KZ_PROGRAMS = 268 };
enum {
    KZ_MISS_SHADE_MAP = 1, KZ_MISS_DST_ALPHA = 2, KZ_MISS_FIX_COLOR = 4, KZ_MISS_BLEND_OP = 8, KZ_MISS_SCISSOR = 16,
    KZ_MISS_MASK = 32, KZ_MISS_LOGIC = 64, KZ_MISS_COLOR_TEST = 128, KZ_MISS_FLAT = 256, KZ_MISS_MORPH = 512,
    KZ_MISS_SPRITE_3D = 1024, KZ_MISS_STENCIL_STEP = 2048, KZ_MISS_BLEND_MIX = 4096, KZ_MISS_LOD = 8192, KZ_MISS_OWN_PICTURE = 16384, KZ_MISS_COUNT = 15,
};

typedef struct {
    uint8_t func, tcc, fog, test, fix, lod, key; /* the fragment program */
    uint8_t op, src, dst;                /* blending */
    uint8_t write_r, write_g, write_b;
    uint8_t depth_func, depth_write;     /* 0..7 as the GE counts them */
    uint8_t cull;                        /* 0 none, 1 or 2: which side goes */
    uint8_t stencil, s_func, s_ref, s_mask, s_write, s_fail, s_zfail, s_pass; /* ops as the GE counts them */
    uint8_t clear, clear_stencil;        /* clear_stencil: the vertex's alpha becomes the stencil */
    uint8_t s_full, held;                /* the bits the picture's format has for it; held: a factor asks for its value */
    uint8_t textured, nothing;           /* nothing: draws nothing at all */
    uint8_t own;                         /* the texture is the picture so far: 1 as it is, 2 through a palette, 3 its depth through one */
    uint8_t material;                    /* the material's color is part of it, though no register of it is one of KZ_PIXEL */
    uint8_t under;                       /* `twice`, but the pass that multiplies comes after */
    uint8_t twice; float over[2];        /* 1: a pass before it multiplies what is there by over[0] * alpha + over[1] where that is above 1 */
    uint8_t apart;                       /* a factor: what is there is multiplied by it in a pass before, which leaves out the source; 0: none */
    uint8_t split; float part[3];        /* 1: a pass for each channel, whose factor of what is there is its own */
    uint8_t brighter; float more[3];     /* 1: a second pass multiplies by 1 + more * the color, which GXM's blending can't in one */
    uint8_t alpha;                       /* the caller's, for pictures whose alpha is the PSP's stored one: 1 leave it, 2 write it */
    uint8_t clip;                        /* a scissor that is off GXM's tiles: the vertex program cuts */
    uint16_t left, top, right, bottom;   /* PSP pixels, the last ones included */
    float uniform[KZ_UNIFORMS][4];       /* test, env, fixColor, fixAlpha, lod, key, keyWide, look */
    uint32_t missing;
} KzPixel;

typedef struct {
    uint8_t lights, bones, narrow, texgen, clip; /* the vertex program */
    uint8_t draw_vectors, light_vectors;
    float half[2];                       /* set before kz_vertex(): half the picture in PSP pixels, 0 for the screen's 480x272 */
    uint8_t turned;                      /* set before kz_vertex(): the frame's near plane is the depth 65535 */
    uint8_t cut;                         /* set before kz_vertex(): some triangle has a corner behind the near plane */
    float late;                          /* set before kz_vertex(), by kz_late() */
    uint8_t same_light;                  /* `light` is what the last kz_vertex() left */
    uint8_t keep_light;                  /* clear it when a register of KZ_LIGHT or the view matrix changed: kz_vertex() sets it once it has made `light` */
    float lit_by[2];                     /* the rest it was made of, but the world matrix */
    float depth[2];                      /* GXM's viewport: depth = depth[0] + depth[1] * z / w */
    float draw[20][4], light[37][4];
    /* From the viewport and the projection to GXM's: the same for most draws of a picture. */
    struct { uint32_t of[31]; float screen[4][4], range[2], depth[2], end; } eye;
} KzVertex;

static inline float kz_f24(uint32_t val) { uint32_t u = val << 8; float f; memcpy(&f, &u, 4); return f; }
static inline void kz_rgb(float *to, uint32_t c) { for (int i = 0; i < 3; ++i) to[i] = (float)(c >> (8 * i) & 255u) * (1.0f / 255.0f); }

static inline uint32_t kz_program_index(const KzPixel *p) { /* below KZ_PROGRAMS: 88, 80 with their own mip level, 44 and 40 with a color test, 16 through a palette */
    if (p->own >= 2u) return 252u + ((p->func == 4u ? 8u : 0u) | (uint32_t)p->tcc << 2 | (uint32_t)p->test << 1 | p->fix);
    if (p->key) return (p->lod ? 208u : 168u) + (((p->func ? p->func * 2u - 1u + p->tcc : 0u) << 2) | (uint32_t)p->fog << 1 | p->fix);
    return (p->lod ? 80u : 0u) + (((p->func ? p->func * 2u - 1u + p->tcc : 0u) << 3) | (uint32_t)p->fog << 2 | (uint32_t)p->test << 1 | p->fix);
}

/* The part of one side's factor that GXM lacks. */
static inline uint8_t kz_factor(uint32_t f, int destination) {
    static const uint8_t source[10] = { KZ_F_DST_COLOR, KZ_F_INV_DST_COLOR, KZ_F_SRC_ALPHA, KZ_F_INV_SRC_ALPHA, KZ_F_DST_ALPHA, KZ_F_INV_DST_ALPHA,
        KZ_F_SRC_ALPHA, KZ_F_INV_SRC_ALPHA, KZ_F_DST_ALPHA, KZ_F_INV_DST_ALPHA };
    if (destination && f < 2u) return f ? KZ_F_INV_SRC_COLOR : KZ_F_SRC_COLOR;
    return f < 10u ? source[f] : KZ_F_ONE;
}

/* A clear of the colors that may reach the whole screen: nothing from before the list is left. */
static inline int kz_clears_all(const uint32_t *r) {
    return (r[0xd3] & 0x101u) == 0x101u && !(r[0xd4] & 0xfffffu) && (r[0xd5] & 1023u) >= 479u && (r[0xd5] >> 10 & 1023u) >= 271u;
}
/* A factor out of the alpha that is stored: GXM can't take it from the stencil, so
 * the group is drawn once for each value, 0..1, and there it is a constant. */
static inline int kz_held_factor(uint32_t *f, uint32_t *fix, float held) {
    if (*f != 4u && *f != 5u && *f != 8u && *f != 9u) return 0;
    if (held < 0.0f) return 1;
    float a = *f >= 8u ? 2.0f * held : held;
    if (*f & 1u) a = 1.0f - a;
    *fix = (uint32_t)((a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a) * 255.0f + 0.5f) * 0x10101u;
    *f = 10u;
    return 1;
}

/* A constant factor f of 0..255 as the GE multiplies by it: (2c + 1)(2f + 1) / 1024, cut to
 * whole steps. On average that is c * (2f + 1) / 512 and f / 512 - 0.5 of a step. Glows made in
 * several rounds of thirds come out a few steps too bright where a product is rounded instead. */
static inline float kz_cut(uint32_t f) { return f ? (float)(2u * f + 1u) / 512.0f : 0.0f; }
static inline float kz_lost(uint32_t f) { return f ? (0.5f - (float)f / 512.0f) / 255.0f : 0.0f; }
static inline void kz_blend(uint32_t mode, uint32_t fix_a, uint32_t fix_b, float held, KzPixel *p) {
    static const uint8_t ops[8] = { KZ_OP_ADD, KZ_OP_SUBTRACT, KZ_OP_REVERSE, KZ_OP_MIN, KZ_OP_MAX, KZ_OP_ADD, KZ_OP_ADD, KZ_OP_ADD };
    uint32_t src = mode & 15u, dst = mode >> 4 & 15u;
    const uint32_t op = mode >> 8 & 7u;
    float *color = p->uniform[2], *alpha = p->uniform[3];
    p->op = ops[op];
    if (op > 4u) p->missing |= KZ_MISS_BLEND_OP;
    if (op == 3u || op == 4u) { p->src = p->dst = KZ_F_ONE; return; }
    if (src > 10u) src = 10u;
    if (dst > 10u) dst = 10u;

    /* The GE's doubled factors go up to 2, GXM's to 1. The rest of the destination's
     * is a pass of its own, before: only the shape and the alpha count in it. */
    float whole = 0.0f; /* a doubled factor out of the stored alpha, unless it's the source's too */
    if (dst == 8u && held > 0.5f) {
        if (src > 1u) { p->twice = 1; p->over[1] = 2.0f * held; } else if (!src) whole = 2.0f * held;
    } else if (dst == 6u && src > 1u) { p->twice = 1; p->over[0] = 2.0f; }
    p->held = (uint8_t)(kz_held_factor(&src, &fix_a, held) | kz_held_factor(&dst, &fix_b, held));

    /* What the alpha that goes out has to be for the destination's factor. */
    int own_alpha = 0, dst_hw = -1;
    float lost_src = 0.0f, lost_dst = 0.0f;
    if (dst == 10u) {
        const uint32_t r = fix_b & 255u, g = fix_b >> 8 & 255u, b = fix_b >> 16 & 255u;
        if (!(fix_b & 0xffffffu)) dst_hw = KZ_F_ZERO;
        else if ((fix_b & 0xffffffu) == 0xffffffu) dst_hw = KZ_F_ONE;
        else {
            if (r != g || g != b) {
                if (p->held) p->missing |= KZ_MISS_FIX_COLOR;
                else { p->split = 1; p->part[0] = kz_cut(r); p->part[1] = kz_cut(g); p->part[2] = kz_cut(b); }
            }
            own_alpha = 1; alpha[0] = 0.0f; alpha[1] = (kz_cut(r) + kz_cut(g) + kz_cut(b)) / 3.0f;
            lost_dst = (kz_lost(r) + kz_lost(g) + kz_lost(b)) / 3.0f;
            dst_hw = KZ_F_SRC_ALPHA;
        }
    } else {
        dst_hw = kz_factor(dst, 1);
        if (dst == 6u || dst == 7u) { own_alpha = 1; alpha[0] = 2.0f; alpha[1] = 0.0f; alpha[2] = dst == 6u && !src ? 1.0f : 0.0f; }
    }
    if (whole > 0.0f) { own_alpha = 1; alpha[0] = 0.0f; alpha[1] = whole; alpha[2] = 1.0f; dst_hw = KZ_F_SRC_ALPHA; }
    /* The source's: by GXM if its alpha stays, else in the program. */
    int multiply = 0;
    uint8_t src_hw = KZ_F_ONE;
    color[0] = color[1] = color[2] = 1.0f; color[3] = 0.0f;
    if (src == 10u) {
        if (!(fix_a & 0xffffffu)) src_hw = KZ_F_ZERO;
        else if ((fix_a & 0xffffffu) != 0xffffffu) {
            for (uint32_t i = 0; i < 3u; ++i) { const uint32_t f = fix_a >> 8u * i & 255u; color[i] = kz_cut(f); lost_src += kz_lost(f) / 3.0f; }
            multiply = 1;
        }
    } else if (src == 6u || src == 7u || ((src == 2u || src == 3u) && own_alpha)) {
        const float times = src >= 6u ? 2.0f : 1.0f;
        color[0] = color[1] = color[2] = src & 1u ? 1.0f : 0.0f;
        color[3] = src & 1u ? -times : times;
        multiply = 1;
    } else src_hw = kz_factor(src, 0);
    if (multiply && dst < 2u) { /* the destination wants the source's own color */
        if (op == 1u) p->missing |= KZ_MISS_BLEND_MIX;
        else { p->apart = (uint8_t)dst_hw; dst_hw = KZ_F_ONE; }
    }
    if (!own_alpha) { alpha[0] = 1.0f; alpha[1] = 0.0f; }
    p->fix = (uint8_t)(multiply || own_alpha);
    alpha[3] = lost_src + (op == 1u || op == 2u ? -lost_dst : lost_dst); /* what the destination loses, turned into less of the source */
    p->src = src_hw; p->dst = (uint8_t)dst_hw;
    if (p->op == KZ_OP_ADD && src_hw == KZ_F_ONE && dst_hw == KZ_F_ZERO && !p->fix) p->op = KZ_OP_NONE;
}

/* Logic operations the GPU's blending can do. `plain`: the draw's color is `color` all
 * over, which can be made white: white times one minus what is there inverts it. */
static inline void kz_logic(uint32_t op, uint32_t color, int plain, KzPixel *p) {
    if (op == 5u) { p->write_r = p->write_g = p->write_b = 0; return; } /* leaves what is there */
    if (op == 10u && plain && (color & 255u) && (color >> 8 & 255u) && (color >> 16 & 255u)) {
        for (int i = 0; i < 3; ++i) p->uniform[2][i] = 255.0f / (float)(color >> 8 * i & 255u);
        p->uniform[2][3] = 0.0f; p->uniform[3][0] = 1.0f; p->uniform[3][1] = p->uniform[3][2] = p->uniform[3][3] = 0.0f;
        p->fix = 1; p->op = KZ_OP_ADD; p->src = KZ_F_INV_DST_COLOR; p->dst = KZ_F_ZERO;
        return;
    }
    p->missing |= KZ_MISS_LOGIC;
}

/* Does a place in a picture of that stride lie right of the screen's 480 columns? Games keep
 * textures of their own there (SmackDown's crowd): nothing is drawn over them. */
static inline int kz_beside(uint32_t off, uint32_t stride, uint32_t wide) { return stride >= 512u && off / wide % stride >= 480u; }

/* Is the texture the depth of the picture, for a palette of 256 out of a run of its bits? */
static inline int kz_own_depth(const uint32_t *r) {
    const uint32_t stride = r[0x9f] & 0x7fcu, off = ((r[0xa0] & 0xfffff0u) - (r[0x9e] & 0x1ffff0u)) & 0x1fffffu;
    return stride && off < stride * 272u * 2u && !kz_beside(off, stride, 2u) && (r[0xa8] & 0x7ffu) == stride && (r[0xc3] & 15u) == 6u && !(r[0xc2] & 1u) && !(r[0xc0] & 3u)
        && (r[0xc5] >> 8 & 255u) == 255u && (r[0xc5] >> 2 & 31u) <= 8u && ((r[0x9e] ^ r[0x9c]) & 0x1ffff0u);
}

/* The bytes of a picture of 16 bits as an indexed texture of twice the width. Games take the
 * upper ones that way (one of two, by the coordinates): mostly blue, a little green under it. */
static inline int kz_own_bytes(const uint32_t *r) {
    const uint32_t stride = r[0x9d] & 0x7fcu, off = ((r[0xa0] & 0xfffff0u) - (r[0x9c] & 0x1ffff0u)) & 0x1fffffu;
    return (r[0xd2] & 3u) < 2u && (r[0xc3] & 15u) == 5u && stride && (r[0xa8] & 0x7ffu) == 2u * stride && !(r[0xc2] & 1u) && !(r[0xc0] & 3u)
        && off < stride * 272u * 2u && !kz_beside(off, stride, 2u) && (r[0xc5] >> 2 & 31u) == 0u && (r[0xc5] >> 8 & 255u) == 255u;
}

/* Is the texture the picture that is being drawn? 1: as it is, 2: a palette
 * takes a channel of it for the place of a color; `look` picks that channel.
 * 3: the same with its depth. */
static inline uint32_t kz_own_picture(const uint32_t *r, float *look) {
    if (!(r[0x1e] & 1u) || (r[0xd3] & 1u) || (r[0xa8] & 0x0f0000u) != 0x040000u) return 0;
    if (kz_own_depth(r)) {
        /* depth 0..1 to 256ths of the palette, which repeats; the caller adds what our buffer has the depth moved by. */
        if (look) { look[0] = 65535.0f / 256.0f / (float)(1u << (r[0xc5] >> 2 & 31u)); look[1] = look[2] = look[3] = 0.0f; }
        return 3;
    }
    if (kz_own_bytes(r)) {
        kz_upper_byte(r[0xd2] & 3u, look);
        return 2;
    }
    const uint32_t psm = r[0xd2] & 3u, format = r[0xc3] & 15u, stride = r[0x9d] & 0x7fcu;
    const uint32_t off = ((r[0xa0] & 0xfffff0u) - (r[0x9c] & 0x1ffff0u)) & 0x1fffffu;
    if ((r[0xc2] & 1u) || (r[0xa8] & 0x7ffu) != stride || off >= stride * 272u * (psm == 3u ? 4u : 2u) || kz_beside(off, stride, psm == 3u ? 4u : 2u) || (r[0xc0] & 3u)) return 0;
    if (format == psm) return 1;
    return kz_channel(psm, r, look) ? 2u : 0u;
}

/* Games name sizes up to 1024, and use them. */
static inline uint32_t kz_texture_log(uint32_t size) { return (size & 15u) > 10u ? 10u : size & 15u; }

/* The texture's own part of `missing`. */
static inline uint32_t kz_texture_missing(const uint32_t *r) {
    const uint32_t wide = (r[0xd2] & 3u) == 3u ? 4u : 2u, texture = (r[0xa0] & 0xfffff0u) | (r[0xa8] & 0xff0000u) << 8, from = r[0x9c] & 0x1ffff0u, at = texture & 0x1fffffu;
    /* A texture out of the picture that is being drawn: how the recordings came, it is not there. */
    const uint32_t own = (texture & 0x3f800000u) == 0x04000000u && at >= from && at < from + (r[0x9d] & 0x7fcu) * wide * 272u && !kz_beside(at - from, r[0x9d] & 0x7fcu, wide);
    return ((r[0xc6] & 4u) && (r[0xc2] >> 16 & 7u) && (r[0xc8] & 3u) == 3u ? KZ_MISS_LOD : 0u) | (own && !kz_own_picture(r, NULL) ? KZ_MISS_OWN_PICTURE : 0u);
}

static inline int kz_compare(uint32_t func, uint32_t a, uint32_t b) {
    switch (func & 7u) {
    case 0: return 0;
    case 1: return 1;
    case 2: return a == b;
    case 3: return a != b;
    case 4: return a < b;
    case 5: return a <= b;
    case 6: return a > b;
    default: return a >= b;
    }
}
/* What becomes of a stored value, by an op as the GE counts them. */
static inline uint32_t kz_stencil_after(const KzPixel *p, uint32_t op, uint32_t v) {
    uint32_t to = v;
    if (op == 1u) to = 0;
    if (op == 2u) to = p->s_ref;
    if (op == 3u) to = ~v;
    if (op == 4u && v < p->s_full) to = v + 1u;
    if (op == 5u && v) to = v - 1u;
    return ((to & p->s_write) | (v & ~(uint32_t)p->s_write)) & p->s_full;
}

/* A 5551 or 4444 picture keeps 1 or 4 bits of it. They are counted as such here, 0..1
 * or 0..15, so that a step up or down is one; the GE compares them spread to 8 bits. */
static inline void kz_stencil_coarse(uint32_t psm, KzPixel *p) {
    const uint32_t ref = p->s_ref, mask = p->s_mask;
    if (psm == 1u) {
        const int none = kz_compare(p->s_func, ref & mask, 0u), one = kz_compare(p->s_func, ref & mask, mask);
        uint8_t *const op[3] = { &p->s_fail, &p->s_zfail, &p->s_pass };
        for (int i = 0; i < 3; ++i) {
            if (*op[i] == 4u) *op[i] = 2u;
            else if (*op[i] == 5u || (*op[i] == 2u && ref < 128u)) *op[i] = 1u;
        }
        p->s_func = none ? (one ? 1u : 3u) : one ? 2u : 0u;
        p->s_ref = p->s_mask = p->s_full = 1u;
        p->s_write = p->s_write >> 7;
        return;
    }
    const int stores = p->s_fail == 2u || p->s_zfail == 2u || p->s_pass == 2u;
    p->s_ref = (uint8_t)(stores ? ref >> 4 : ref / 17u);
    if (!stores && ref % 17u && mask == 255u) {
        static const uint8_t between[8] = { 0, 1, 0, 1, 4, 4, 7, 7 };
        p->s_func = between[p->s_func];
    }
    p->s_mask = (mask >> 4 | mask) & 15u;
    p->s_write >>= 4;
    p->s_full = 15u;
}

/* Colors in the vertices are for the caller to look at: the same goes for one that is in all of them. */
static inline int kz_brightens(const uint32_t *r, const KzPixel *p) {
    return (r[0x21] & 1u) && (r[0xdf] & 255u) == 0x60u && p->uniform[3][2] > 0.0f && !p->textured && (!(r[0x17] & 1u) || (r[0x12] >> 23 & 1u)) && !p->held;
}
static inline void kz_brighter(uint32_t color, KzPixel *p) {
    const float a = 2.0f / 255.0f * (float)(color >> 24);
    for (int i = 0; i < 3; ++i) {
        const float c = (float)(color >> 8 * i & 255u) / 255.0f;
        p->more[i] = c + a > 2.0f ? ((c + a) * 0.5f - 1.0f) / c : 0.0f;
        p->brighter |= p->more[i] > 0.0f;
    }
}

/* The programs that hand a color out of a palette on as it is, with its alpha, get the first entry
 * everywhere (seen in Vita3K). The same color times one and plus nothing comes out right. */
static inline void kz_look(KzPixel *p) {
    if (p->own < 2u || !p->tcc || p->test || p->fix) return;
    p->fix = 1;
    p->uniform[2][0] = p->uniform[2][1] = p->uniform[2][2] = p->uniform[3][0] = 1.0f;
    p->uniform[2][3] = p->uniform[3][1] = p->uniform[3][2] = p->uniform[3][3] = 0.0f;
}
/* held: the stored alpha where it draws, 0..1, or -1: not known, p->held says if it matters. */
static inline void kz_pixel_held(const uint32_t *r, uint32_t kind, float held, KzPixel *p) {
    memset(p, 0, sizeof *p);
    const uint32_t vt = r[0x12], through = vt >> 23 & 1u;
    p->left = (uint16_t)(r[0xd4] & 1023u); p->top = (uint16_t)(r[0xd4] >> 10 & 1023u);
    p->right = (uint16_t)(r[0xd5] & 1023u); p->bottom = (uint16_t)(r[0xd5] >> 10 & 1023u);
    if (p->right < p->left || p->bottom < p->top) p->nothing = 1;
    /* GXM cuts at tiles of 32 of its pixels: 16 PSP pixels. The screen's own end is no cut. */
    p->s_full = 255u;
    if ((r[0xd2] & 3u) != 3u) p->s_full = (r[0xd2] & 3u) == 2u ? 15u : (r[0xd2] & 1u);
    p->clip = (p->left | p->top) & 15u || (p->right < 479u && (p->right + 1u) & 15u) || (p->bottom < 271u && (p->bottom + 1u) & 15u);
    if ((kind == KZ_SPRITES || kind == KZ_LINES) && !through && (vt >> 9 & 3u)) p->missing |= KZ_MISS_SPRITE_3D;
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
    if (r[0x27] & 1u) {
        const uint32_t f = r[0xd8] & 3u;
        if (f == 0u) p->nothing = 1;
        p->key = f > 1u;
        p->uniform[5][3] = f == 3u ? -1.0f : 1.0f;
        /* A mask of the upper bits asks for a range; others would need the bits. */
        for (uint32_t i = 0; p->key && i < 3u; ++i) {
            const uint32_t m = r[0xda] >> 8u * i & 255u, lo = r[0xd9] >> 8u * i & m, hi = lo | (~m & 255u);
            if ((~m & 255u) & ((~m & 255u) + 1u)) p->missing |= KZ_MISS_COLOR_TEST;
            p->uniform[5][i] = (float)(lo + hi) * (0.5f / 255.0f);
            p->uniform[6][i] = (float)(hi - lo + 1u) * (0.5f / 255.0f);
        }
    }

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
        p->own = (uint8_t)kz_own_picture(r, p->uniform[7]);
        /* Shade mapping goes by the light's direction, the same for the whole draw. */
        if ((r[0xc0] & 3u) == 2u && !through)
            for (uint32_t i = 0; i < 16u; i += 8u) if (r[0x5f + (r[0xc1] >> i & 3u)] >> 8 & 3u) p->missing |= KZ_MISS_SHADE_MAP;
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
        /* The mask applies to both sides. One that keeps the high bits rounds down to a
         * multiple of `step`, so the masked values that match are still one range. A mask
         * with gaps is not: it is tested as if it were whole. */
        const uint32_t mask = r[0xdb] >> 16 & 255u, low = 256u - mask;
        const float ref = (float)(r[0xdb] >> 8 & mask), step = low <= 128u && !(low & (low - 1u)) ? (float)low : 1.0f;
        float lo = -1.0f, hi = 256.0f, in = 1.0f;
        switch (f) {
        case 0: p->nothing = 1; break;
        case 1: break;
        case 2: lo = ref - 0.5f; hi = ref + step - 0.5f; break;
        case 3: lo = ref - 0.5f; hi = ref + step - 0.5f; in = -1.0f; break;
        case 4: hi = ref - 0.5f; break;
        case 5: hi = ref + step - 0.5f; break;
        case 6: lo = ref + step - 0.5f; break;
        default: lo = ref - 0.5f; break;
        }
        /* Nothing it could stop: the program without is cheaper. */
        p->test = f > 1u && !(f == 7u && ref == 0.0f) && !(f == 5u && ref + step == 256.0f);
        p->uniform[0][0] = lo; p->uniform[0][1] = hi; p->uniform[0][2] = in;
    }
    if (r[0x21] & 1u) kz_blend(r[0xdf], r[0xe0], r[0xe1], held, p);
    /* The GE's 1 - 2 * alpha goes below zero: less of what is there, then more contrast (Ford Bold
     * Moves). For an alpha that is the same all over; taken away first, so that nothing is cut at 1. */
    if ((r[0x21] & 1u) && (r[0xdf] & 0x7ffu) == 0x67u && (r[0x58] & 255u) > 127u && !(vt >> 2 & 7u) && (!(r[0x17] & 1u) || through) && !(p->textured && p->tcc)) {
        const float times = (float)(r[0x58] & 255u) * (2.0f / 255.0f);
        p->under = 1; p->op = KZ_OP_REVERSE; p->src = p->dst = KZ_F_ONE;
        p->uniform[2][0] = p->uniform[2][1] = p->uniform[2][2] = (times - 1.0f) / times; p->uniform[2][3] = 0.0f;
    }
    if ((r[0x28] & 1u) && (r[0xe6] & 15u) != 3u) kz_logic(r[0xe6] & 15u, r[0x55], !p->textured && !(vt >> 2 & 7u) && (!(r[0x17] & 1u) || through) && !(r[0x21] & 1u), p);
    /* Once the color itself, once twice the alpha: up to three times what is there. For
     * a color that is the same for the whole draw: games brighten their picture with it. */
    p->material = !(vt >> 2 & 7u) && (kz_brightens(r, p) || ((r[0x28] & 1u) && (r[0xe6] & 15u) == 10u));
    if (kz_brightens(r, p) && !(vt >> 2 & 7u)) kz_brighter((r[0x55] & 0xffffffu) | r[0x58] << 24, p);
    if (p->own >= 2u) {
        if ((p->func != 1u && p->func != 4u) || p->fog || p->key) { p->own = 0; p->missing |= KZ_MISS_OWN_PICTURE; }
        else p->lod = 0;
    }

    const uint32_t deep = r[0x23] & 1u;
    p->depth_func = deep ? r[0xde] & 7u : 1u;
    p->depth_write = deep && !(r[0xe7] & 1u);
    if (deep && p->depth_func == 0u) p->nothing = 1;
    if ((r[0x1d] & 1u) && !through && (kind == KZ_TRIANGLES || kind == KZ_OWN)) p->cull = r[0x9b] & 1u ? 2u : 1u;

    if ((r[0x24] & 1u) && (r[0xd2] & 3u)) {
        p->s_func = r[0xdc] & 7u; p->s_ref = r[0xdc] >> 8 & 255u; p->s_mask = r[0xdc] >> 16 & 255u;
        p->s_fail = r[0xdd] & 7u; p->s_zfail = r[0xdd] >> 8 & 7u; p->s_pass = r[0xdd] >> 16 & 7u;
        p->s_write = (uint8_t)~(r[0xe9] & 255u);
        if ((r[0xd2] & 3u) != 3u) kz_stencil_coarse(r[0xd2] & 3u, p);
        p->stencil = p->s_func != 1u || (p->s_write && (p->s_fail | p->s_zfail | p->s_pass));
    }
}

static inline void kz_pixel(const uint32_t *r, uint32_t kind, KzPixel *p) { kz_pixel_held(r, kind, -1.0f, p); }

/* Rows of `a` times `b`; both as rows, `n` rows of a. The last row of a 3 row b is 0 0 0 1. */
static inline void kz_rows(float (*to)[4], const float (*a)[4], unsigned n, const float (*b)[4]) {
#ifdef __ARM_NEON /* in the same order: every bit comes out as below */
    const float32x4_t b0 = vld1q_f32(b[0]), b1 = vld1q_f32(b[1]), b2 = vld1q_f32(b[2]), zero = vdupq_n_f32(0.0f);
    const uint32x4_t last = vsetq_lane_u32(~0u, vdupq_n_u32(0u), 3);
    for (unsigned i = 0; i < n; ++i) {
        const float32x4_t by = vld1q_f32(a[i]);
        const float32x4_t sum = vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(b0, vget_low_f32(by), 0), b1, vget_low_f32(by), 1), b2, vget_high_f32(by), 0);
        vst1q_f32(to[i], vaddq_f32(sum, vbslq_f32(last, by, zero)));
    }
    return;
#endif
    for (unsigned i = 0; i < n; ++i) for (unsigned c = 0; c < 4u; ++c)
        to[i][c] = a[i][0] * b[0][c] + a[i][1] * b[1][c] + a[i][2] * b[2][c] + (c == 3u ? a[i][3] : 0.0f);
}
static inline void kz_rows3(float (*to)[4], const uint32_t *m) {
#ifdef __ARM_NEON
    const uint32x4x3_t rows = vld3q_u32(m);
    for (unsigned r = 0; r < 3u; ++r) vst1q_f32(to[r], vreinterpretq_f32_u32(vshlq_n_u32(rows.val[r], 8)));
    return;
#endif
    for (unsigned r = 0; r < 3u; ++r) for (unsigned c = 0; c < 4u; ++c) to[r][c] = kz_f24(m[3u * c + r]);
}

/* What of the depth range is seen. GXM cuts at z / w = -1 and 1. The PSP cuts at its
 * near plane, drops pixels outside MINZ..MAXZ, and with clipping on it keeps what lies
 * beyond an end of 0..65535, at that end's depth; with it off, a triangle that reaches
 * beyond is left out, which is only cut here. A depth can't be held at the end without
 * tilting the triangle, so half the buffer is room beyond the far end: the PSP's 0..1 is
 * its 0.5..1 where the near plane is at 1 (`turned`, by the frame's first matrix), else
 * its 0..0.5, and what cleans the depth to the far end (kz_depth_end) goes all the way.
 * The near plane has to be an end of the buffer: Vita3K cuts there, not at z = -w.
 * `flat`, without perspective, whole layers may lie beyond, equal for the PSP: those are
 * held at the end after all, by the vertex.
 * scale, center: depth 0..1 = center + scale * z / w; range: the same for the clip space
 * made here, in the PSP's depths. */
/* All depths are two steps of the PSP's further from the near plane than said above: room for a
 * range that is a step wider and for the lead (kz_vertex). The viewport must not go past 0 or 1. */
static inline float kz_depth_place(int turned) { return turned ? 0.5f - 1.0f / 65535.0f : 1.0f / 65535.0f; }
#define KZ_FAR_OFF 1e10f /* a z / w that nothing reaches */
static inline void kz_depth(const uint32_t *r, float scale, float center, int flat, KzVertex *v, float *range) {
    const uint32_t min = r[0xd6] & 0xffffu, max = r[0xd7] & 0xffffu, keeps = r[0x1c] & 1u;
    const float near = center - scale; /* the depth of z = -w */
    float lo = (float)min / 65535.0f, hi = (float)max / 65535.0f;
    if (keeps && !min) lo = -0.99f;
    if (keeps && max == 65535u) hi = 1.99f;
    if (keeps && scale > 0.0f && near > lo) lo = near;
    if (keeps && scale < 0.0f && near < hi) hi = near;
    /* A step more at both ends: what lies flat on the near plane (many a HUD) would be cut by a
     * rounding error, or by its lead over what came before it (kz_vertex). */
    lo -= 1.0f / 65535.0f; hi += 1.0f / 65535.0f;
    /* The near plane is GXM's -1; the end that is kept lies on the other side. */
    const int turned = scale < 0.0f;
    range[0] = (lo + hi) * 0.5f;
    range[1] = (hi - lo) * (turned ? -0.5f : 0.5f);
    v->depth[0] = 0.5f * range[0] + kz_depth_place(v->turned); v->depth[1] = 0.5f * range[1];
    if (keeps && (turned ? !min : max == 65535u)) v->draw[12][3] = flat ? ((turned ? 0.0f : 1.0f) - range[0]) / range[1] : 1.0f - 1e-6f;
}

/* Does MINZ..MAXZ leave out some of what lies between the near and the far plane? */
static inline int kz_depth_cuts(const uint32_t *r) {
    const float min = (float)(r[0xd6] & 0xffffu), max = (float)(r[0xd7] & 0xffffu), scale = fabsf(kz_f24(r[0x44])), center = kz_f24(r[0x47]);
    const float low = center - scale > 0.0f ? center - scale : 0.0f, high = center + scale < 65535.0f ? center + scale : 65535.0f;
    return min > low + 2.0f || max < high - 2.0f;
}

/* Does a through mode group lie at an end of the range, where it cleans the depth or
 * asks for what was cleaned? 1: 0, 2: 65535. */
static inline uint32_t kz_depth_end(const uint32_t *r, const KzPixel *p, uint32_t vtype, const uint8_t *vertices, uint32_t step, const uint16_t *index, uint32_t n) {
    if (!(vtype >> 23 & 1u) || (vtype >> 7 & 3u) != 2u || (p->depth_func == 1u && !p->depth_write)) return 0;
    KzFormat f;
    kz_format(vtype, &f);
    uint16_t first = 0, z;
    if (!n) return 0;
    /* What the first corner alone rules out comes first: reading them all takes time. */
    memcpy(&first, vertices + (uint32_t)index[0] * step + f.position + 4u, 2);
    if (first && first != 65535u) return 0;
    /* What stays in the buffer may only be at the far end: at the near one nothing could be equal to it. */
    if (p->depth_write && (p->depth_func != 1u || (kz_f24(r[0x44]) < 0.0f) != (first == 0u))) return 0;
    const uint32_t end = p->depth_func == 1u || p->depth_func == 2u ? (first ? 2u : 1u)
        : first ? (p->depth_func >= 6u ? 2u : 0u) : p->depth_func == 4u || p->depth_func == 5u ? 1u : 0u;
    for (uint32_t i = 1; end && i < n; ++i) {
        memcpy(&z, vertices + (uint32_t)index[i] * step + f.position + 4u, 2);
        if (z != first) return 0;
    }
    return end;
}

/* "Equal" asks for the surface that is there already, drawn through another matrix
 * perhaps: here for one that isn't behind it. */
static inline uint32_t kz_depth_func(const uint32_t *r, const KzPixel *p, uint32_t vtype) {
    return p->depth_func != 2u || (vtype >> 23 & 1u) ? p->depth_func : kz_f24(r[0x44]) < 0.0f ? 7u : 5u;
}

/* KzVertex.late: how far into the frame, 0..1. */
static inline float kz_late(const uint32_t *r, const KzPixel *p, uint32_t vtype, uint32_t group, uint32_t groups) {
    return kz_depth_func(r, p, vtype) != p->depth_func ? 1.0f : (float)group / (float)groups;
}

/* The view direction in world space, at length 1. */
static inline void kz_eye(const float (*view)[4], float *eye) {
    for (int k = 0; k < 3; ++k) eye[k] = view[2][k];
    const float long2 = eye[0] * eye[0] + eye[1] * eye[1] + eye[2] * eye[2];
    if (long2 > 0.0f) { const float o = 1.0f / sqrtf(long2); for (int k = 0; k < 3; ++k) eye[k] *= o; } else { eye[0] = eye[1] = 0.0f; eye[2] = 1.0f; }
}

/* The program for lights that only have directions: 3 where none shines or has a power, a
 * far shorter one, else 1. */
static inline uint8_t kz_plain_light(const float (*l)[4]) {
    for (uint32_t i = 0; i < 4u; ++i) if (l[16][i] > 0.0f || l[17][i] > 0.0f) return 1u;
    return 3u;
}

/* m: the pool's matrices: world 12, view 12, projection 16, texture 12. */
static inline void kz_vertex(const uint32_t *r, const uint32_t *m, const KzPixel *p, KzVertex *v) {
    static const float weigh[4] = { 0.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    const uint32_t vt = r[0x12], through = vt >> 23 & 1u, bones = vt >> 9 & 3u ? (vt >> 14 & 7u) + 1u : 0u;
    const uint32_t ct = vt >> 2 & 7u, tt = vt & 3u;
    const float hx = v->half[0] > 0.0f ? v->half[0] : 240.0f, hy = v->half[1] > 0.0f ? v->half[1] : 136.0f;
    float (*d)[4] = v->draw;
    memset(d, 0, sizeof v->draw);
    const uint32_t shade = p->textured && !through && (r[0xc0] & 3u) == 2u;
    v->texgen = p->textured && !through && ((r[0xc0] & 3u) == 1u || shade);
    v->bones = bones <= 1u ? 1u : bones <= 4u ? 4u : 8u;
    /* A texture matrix that only scales and moves the coordinates needs no program of its own. */
    int simple = 0;
    float t[3][4];
    if (v->texgen && !shade) {
        kz_rows3(t, m + 40);
        simple = (r[0xc0] >> 8 & 3u) == 1u && t[0][1] == 0.0f && t[1][0] == 0.0f && t[2][0] == 0.0f && t[2][1] == 0.0f && t[2][3] != 0.0f;
        if (simple) v->texgen = 0;
    }
    v->narrow = ct >= 4u && ct <= 6u;
    v->lights = 0;
    v->clip = p->clip || (!through && (v->cut || kz_depth_cuts(r)));
    v->draw_vectors = v->texgen ? 20u : v->clip ? 19u : 14u;
    v->depth[0] = 0.25f + kz_depth_place(v->turned); v->depth[1] = 0.25f;
    d[12][3] = KZ_FAR_OFF; d[11][3] = -KZ_FAR_OFF; /* no end of the depth range within reach */
    v->same_light = 0;

    float world[3][4], view[3][4], vw[3][4];
    if (through) {
        d[0][0] = 1.0f / hx; d[0][3] = -1.0f;
        d[1][1] = -1.0f / hy; d[1][3] = 1.0f;
        d[2][2] = 2.0f / 65535.0f; d[2][3] = -1.0f;
        d[11][3] = -KZ_FAR_OFF; d[12][3] = 1.0f; /* floats may be anything */
        d[3][3] = 1.0f;
        d[7][3] = (vt >> 7 & 3u) == 3u ? 0.0f : 65536.0f;
        if ((vt >> 7 & 3u) == 3u) {
            /* Floats may lie outside 0..65535 (a HUD at -1), where the PSP still draws them. GXM cuts
             * at the ends of its depths, so these are kept to the middle half of them. */
            d[2][2] *= 0.5f; d[2][3] = -0.5f; d[12][3] = 0.5f; v->depth[1] *= 2.0f;
        }
    } else {
        const uint32_t *pm = m + 24;
        uint32_t of[31];
        memcpy(of, pm, 64); memcpy(of + 16, r + 0x42, 24); memcpy(of + 22, &hx, 4); memcpy(of + 23, &hy, 4);
        of[24] = r[0x4c]; of[25] = r[0x4d]; of[26] = r[0x1c]; of[27] = r[0xd6]; of[28] = r[0xd7]; of[29] = v->turned; of[30] = 1u;
        if (kz_other(of, v->eye.of, 31u)) {
            float proj[4][4];
            for (unsigned a = 0; a < 4u; ++a) for (unsigned c = 0; c < 4u; ++c) proj[a][c] = kz_f24(pm[4u * c + a]);
            /* The viewport goes into the matrix: GXM's own stays the whole picture. */
            const float sx = kz_f24(r[0x42]) / hx, sy = -kz_f24(r[0x43]) / hy;
            float sz = kz_f24(r[0x44]) / 65535.0f;
            const float cx = (kz_f24(r[0x45]) - (float)(r[0x4c] & 0xffffu) / 16.0f) / hx - 1.0f;
            const float cy = 1.0f - (kz_f24(r[0x46]) - (float)(r[0x4d] & 0xffffu) / 16.0f) / hy;
            float cz = kz_f24(r[0x47]) / 65535.0f;
            /* All there is between the near and the far plane lies beyond one end of the depths
             * (skies): with clipping on, the PSP holds all of it at that end. */
            if ((r[0x1c] & 1u) && fabsf(cz) >= fabsf(sz)) {
                if (cz - fabsf(sz) >= 1.0f) { cz = 1.0f; sz = 0.0f; } else if (cz + fabsf(sz) <= 0.0f) cz = sz = 0.0f;
            }
            kz_depth(r, sz, cz, proj[3][0] == 0.0f && proj[3][1] == 0.0f && proj[3][2] == 0.0f, v, v->eye.range);
            for (unsigned c = 0; c < 4u; ++c) {
                v->eye.screen[0][c] = sx * proj[0][c] + cx * proj[3][c];
                v->eye.screen[1][c] = sy * proj[1][c] + cy * proj[3][c];
                v->eye.screen[2][c] = (sz * proj[2][c] + (cz - v->eye.range[0]) * proj[3][c]) / v->eye.range[1];
                v->eye.screen[3][c] = proj[3][c];
            }
            memcpy(v->eye.depth, v->depth, sizeof v->depth); v->eye.end = d[12][3];
            memcpy(v->eye.of, of, sizeof of);
        }
        const float (*const screen)[4] = (const float (*)[4])v->eye.screen;
        v->depth[0] = v->eye.depth[0]; v->depth[1] = v->eye.depth[1]; d[12][3] = v->eye.end;
        kz_rows3(world, m); kz_rows3(view, m + 12);
        kz_rows(vw, (const float (*)[4])view, 3u, (const float (*)[4])world);
        kz_rows(d, screen, 4u, (const float (*)[4])vw);
    }
    /* The PSP compares 16 bit depths: a surface drawn once more, through another
     * matrix, is the same there. Ours would differ by its last bits, so what comes
     * later is ahead by up to half of one of the PSP's steps. In 32nds: less than
     * a depth buffer's bits would only be rounding, and set neighbours apart that are
     * exactly the same without it. "Equal" writes no depth of its own and is given the
     * whole half step (kz_late): its triangles may be the other kind near the eye (KzGroup.near). */
    const uint32_t func = kz_depth_func(r, p, vt);
    const float ahead = (float)(uint32_t)(v->late * 32.0f) / 32.0f; /* late: 0..1 */
    const float lead = func != 5u && func != 7u ? 0.0f : (func == 5u ? -1.0f : 1.0f) * ahead / 131070.0f;
    v->depth[0] += 0.5f * lead; /* not in the matrix: that would round every corner another way, by more than this */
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
            const float w = (float)(1u << kz_texture_log(r[0xb8])), h = (float)(1u << kz_texture_log(r[0xb8] >> 8));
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
    d[9][0] = twice; d[9][1] = 0.0f; d[9][3] = 1.0f; /* [1]: the caller's KZ_FLAT */
    if (v->clip) {
        d[18][0] = 1.0f - (float)p->left / hx; d[18][1] = (float)(p->right + 1u) / hx - 1.0f;
        d[18][2] = 1.0f - (float)p->top / hy; d[18][3] = (float)(p->bottom + 1u) / hy - 1.0f;
    }
    if (shade) {
        /* (1 + light . normal) / 2 for two of the lights; the normal has length 1 in the world, whose axes may be stretched. */
        const float turn = r[0x51] & 1u ? -0.5f : 0.5f;
        float eye[3];
        for (unsigned c = 0; c < 3u; ++c) d[19][c] = sqrtf(world[0][c] * world[0][c] + world[1][c] * world[1][c] + world[2][c] * world[2][c]);
        kz_eye((const float (*)[4])view, eye);
        for (uint32_t k = 0; k < 2u; ++k) {
            const uint32_t light = r[0xc1] >> 8u * k & 3u;
            float to[3];
            for (int turns = 0; turns < 2; ++turns) {
                if (!turns) for (uint32_t a = 0; a < 3u; ++a) to[a] = kz_f24(r[0x63 + 3u * light + a]);
                else if ((r[0x5f + light] & 3u) == 1u) for (uint32_t a = 0; a < 3u; ++a) to[a] += eye[a];
                float o = to[0] * to[0] + to[1] * to[1] + to[2] * to[2];
                o = o > 0.0f ? 1.0f / sqrtf(o) : 0.0f;
                for (uint32_t a = 0; a < 3u; ++a) to[a] *= o;
            }
            for (unsigned c = 0; c < 3u; ++c) d[14 + k][c] = turn * (to[0] * world[0][c] + to[1] * world[1][c] + to[2] * world[2][c]);
            d[14 + k][3] = 0.5f;
        }
        d[16][3] = 1.0f;
        d[17][2] = d[17][3] = 1.0f;
    } else if (v->texgen) {
        memcpy(d[14], t, sizeof t);
        d[19][0] = d[19][1] = d[19][2] = 1.0f;
        const uint32_t from = r[0xc0] >> 8 & 3u, nt = vt >> 5 & 3u;
        if (from == 0u) d[17][0] = 1.0f;
        else if (from == 1u) d[17][1] = 1.0f;
        else { d[17][2] = from == 2u ? 1.0f : weigh[nt]; d[17][3] = from == 2u ? 1.0f : 0.0f; }
    }

    if (through || !(r[0x17] & 1u) || p->clear) return;
    float (*l)[4] = v->light;
    /* Most draws only move the model, or its texture: the lights shine as they did. */
    const float by[2] = { (float)((uint32_t)(ct != 0u) | (uint32_t)p->textured << 1), p->uniform[1][3] };
    if (v->keep_light && by[0] == v->lit_by[0] && by[1] == v->lit_by[1]) {
        v->same_light = !kz_other(l, world, sizeof world / 4u);
        if (!v->same_light) memcpy(l, world, sizeof world);
        v->lights = v->light_vectors == 37u ? 2u : kz_plain_light(l);
        return;
    }
    memcpy(v->lit_by, by, sizeof by);
    v->keep_light = 1;
    memset(l, 0, sizeof v->light);
    memcpy(l, world, sizeof world);
    uint32_t kinds[4], far = 0;
    for (uint32_t i = 0; i < 4u; ++i) {
        kinds[i] = r[0x18 + i] & 1u ? r[0x5f + i] : ~0u;
        if (kinds[i] != ~0u && (kinds[i] >> 8 & 3u)) far = 1;
    }
    v->light_vectors = far ? 37u : 26u;
    kz_rgb(l[3], r[0x54]); l[3][3] = kz_f24(r[0x5b]);
    kz_rgb(l[4], r[0x5c]); l[4][3] = (float)(r[0x5d] & 255u) * (1.0f / 255.0f);
    kz_rgb(l[5], r[0x55]); l[5][3] = (float)(r[0x58] & 255u) * (1.0f / 255.0f);
    kz_rgb(l[6], r[0x56]); kz_rgb(l[7], r[0x57]); l[7][3] = p->uniform[1][3];
    if (ct) for (int i = 0; i < 3; ++i) l[8][i] = (float)(r[0x53] >> i & 1u);
    l[8][3] = (float)(r[0x5e] & 1u && p->textured);
    float eye[3];
    kz_eye((const float (*)[4])view, eye);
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
    v->lights = far ? 2u : kz_plain_light(l);
}

/* What a corner's place on the screen is in the model's own coordinates: `m`'s inverse in the
 * right half of `a`. 0: the matrix squashes space, there is none. */
static inline int kz_inverse(const float (*m)[4], double (*a)[8]) {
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
    return 1;
}

/* The four corners of each 3D sprite, line or point, for the GPU: a sprite stands upright on
 * the screen between its two corners, at the second one's depth; a line is one PSP pixel
 * wide, a point one pixel. Positions become floats, the rest of the vertex stays.
 * m: kz_vertex's draw[0..3]. `screen`: there is no way back through the matrix, the places
 * are z / w ones, to be drawn without it. Returns the bytes, 0 if it can't be done. */
static inline uint32_t kz_corners(uint32_t kind, const float (*m)[4], uint32_t vt, uint32_t size, const uint8_t *corner, uint32_t count, uint8_t *to, uint32_t room, uint32_t *to_vt, uint32_t *to_size, int *screen) {
    static const float weigh[4] = { 0.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    const uint32_t through = vt >> 23 & 1u;
    const float scale = through ? 1.0f : weigh[vt >> 7 & 3u];
    KzFormat f, n;
    *to_vt = (vt & ~0x1c600u) | 3u << 7;
    kz_format(vt, &f); kz_format(*to_vt, &n);
    if (f.position == 0xffffu || (vt >> 9 & 3u)) return 0;
    *to_size = n.position + 12u;
    if (count * 4u * *to_size > room) return 0;
    double a[4][8];
    *screen = !kz_inverse(m, a);
    const uint32_t unit = f.unit[3], t = f.unit[1];
    for (uint32_t s = 0; s < count; ++s, corner += 4u * size, to += 4u * *to_size) {
        double clip[2][4], want[4][4];
        float end[3];
        for (unsigned e = 0; e < 2u; ++e) {
            const uint8_t *from = corner + (e ? 3u * size : 0u) + f.position;
            float at[3];
            for (unsigned k = 0; k < 3u; ++k) at[k] = kz_number(from + k * unit, unit) * scale;
            if (through && at[2] < 0.0f) at[2] += 65536.0f;
            if (e) memcpy(end, at, sizeof end);
            for (unsigned r = 0; r < 4u; ++r) clip[e][r] = (double)m[r][0] * at[0] + (double)m[r][1] * at[1] + (double)m[r][2] * at[2] + m[r][3];
        }
        int seen, turned = 0;
        if (kind == KZ_SPRITES) {
            seen = clip[0][3] > 0.0 && clip[1][3] > 0.0;
            const double w = clip[1][3], x[2] = { seen ? clip[0][0] / clip[0][3] * w : 0.0, clip[1][0] }, y[2] = { seen ? clip[0][1] / clip[0][3] * w : 0.0, clip[1][1] };
            for (unsigned c = 0; c < 4u; ++c) { want[c][0] = x[c & 1u]; want[c][1] = y[c >> 1]; want[c][2] = clip[1][2]; want[c][3] = w; }
            /* Drawn against exactly one axis, seen on the screen: its texture is turned (as in PPSSPP). */
            turned = (x[1] < x[0]) != (y[1] > y[0]);
        } else {
            /* Cut at the near plane, z = -w: an end behind the eye has no place on the screen. */
            const double in[2] = { clip[0][2] + clip[0][3], clip[1][2] + clip[1][3] };
            seen = in[0] >= 0.0 || in[1] >= 0.0;
            if (seen && (in[0] < 0.0 || in[1] < 0.0)) {
                const unsigned out = in[0] < 0.0 ? 0u : 1u;
                const double part = in[out] / (in[out] - in[1u - out]);
                for (unsigned r = 0; r < 4u; ++r) clip[out][r] += part * (clip[1u - out][r] - clip[out][r]);
            }
            seen = seen && clip[0][3] > 1e-9 && clip[1][3] > 1e-9;
            if (seen) {
                double x[2], y[2];
                for (unsigned e = 0; e < 2u; ++e) { x[e] = clip[e][0] / clip[e][3] * 240.0; y[e] = clip[e][1] / clip[e][3] * -136.0; }
                const double dx = fabs(x[1] - x[0]), dy = fabs(y[1] - y[0]), before = through ? 0.0 : -0.5;
                const int point = dx < 1e-6 && dy < 1e-6, flat = dx >= dy;
                for (unsigned c = 0; c < 4u; ++c) {
                    const unsigned e = c >> 1;
                    const double w = clip[e][3], side = before + (double)(c & 1u), along = before + (double)e;
                    const double px = point ? along : flat ? 0.0 : side, py = point || flat ? side : 0.0;
                    want[c][0] = (x[e] + px) / 240.0 * w; want[c][1] = (y[e] + py) / -136.0 * w; want[c][2] = clip[e][2]; want[c][3] = w;
                }
            }
        }
        for (uint32_t c = 0; c < 4u; ++c) {
            const uint8_t *from = corner + c * size, *uv = corner + (turned && (c == 1u || c == 2u) ? 3u - c : c) * size;
            uint8_t *v = to + c * *to_size;
            float place[3];
            if (!seen) memcpy(place, end, sizeof place); /* all four in one place: nothing */
            else if (*screen) for (unsigned k = 0; k < 3u; ++k) place[k] = (float)(want[c][k] / want[c][3]);
            else {
                double got[4];
                for (unsigned r = 0; r < 4u; ++r) got[r] = a[r][4] * want[c][0] + a[r][5] * want[c][1] + a[r][6] * want[c][2] + a[r][7] * want[c][3];
                for (unsigned k = 0; k < 3u; ++k) place[k] = (float)(got[k] / got[3]);
            }
            if (n.texcoord != 0xffffu) memcpy(v + n.texcoord, uv + f.texcoord, 2u * t);
            if (n.color != 0xffffu) memcpy(v + n.color, from + f.color, (vt >> 2 & 7u) == 7u ? 4u : 2u);
            if (n.normal != 0xffffu) memcpy(v + n.normal, from + f.normal, 3u * f.unit[2]);
            memcpy(v + n.position, place, sizeof place);
        }
    }
    return count * 4u * *to_size;
}

/* The bones as uBones takes them, `n` of the program's. */
static inline void kz_bones(const uint32_t *b, uint32_t have, uint32_t n, float (*to)[4]) {
    memset(to, 0, n * 48u);
    if (!have) { to[0][0] = to[1][1] = to[2][2] = 1.0f; return; }
    for (uint32_t i = 0; i < have && i < n; ++i) kz_rows3(to + 3u * i, b + 12u * i);
}
#endif
