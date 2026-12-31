/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PC tests of the renderer's parts that need no GPU. With recordings (GEPF) as
 * arguments: what their main pictures need, and that it all can be made. */
#define KZ_PHASES /* as the plugin is built: with what it counts */
#include "kz_state.h"
#include "kz_cull.h"
#include "kz_texfast.h"
#include <stdio.h>
#include <stdlib.h>
#undef NDEBUG
#include <assert.h>

static KzGroup groups[16384];
static uint16_t indices[1u << 20];
static uint32_t pool[1u << 22];
static uint8_t corner[1u << 20];
static KzWork work;
static KzTransfer transfers[4096];
volatile uint8_t kz_phase_now[KZ_THREADS];
static KzClears clears;
static const KzOut out = { transfers, 4096, groups, 16384, indices, 1u << 20, pool, 1u << 22, corner, sizeof corner, NULL, NULL, 0, NULL, &clears };

static uint32_t rnd(void) { static uint32_t s = 1; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }

static void textures(void) {
    static uint8_t src[512 * 64 * 4 + 64], dst[512 * 64 * 4], plain[512 * 64 * 4];
    for (uint32_t i = 0; i < sizeof src; ++i) src[i] = (uint8_t)rnd();
    for (uint32_t f = 0; f < 8u; ++f) for (uint32_t w = 1; w <= 512u; w *= 2u) for (int sw = 0; sw < 2; ++sw) {
        const uint32_t bits = kz_tex_bits(f), ob = kz_tex_out_bytes(f), h = 64;
        uint32_t bw = w; while (bw * bits / 8u < 16u || bw * bits / 8u % 16u) bw *= 2u;
        const KzTexLevel t = { (uint16_t)w, (uint16_t)h, (uint16_t)bw, (uint8_t)f, (uint8_t)sw, 3, 0x7f };
        assert(kz_tex_source_bytes(&t) <= sizeof src);
        assert(!kz_tex_level(&t, src, kz_tex_source_bytes(&t), dst, w * ob));
        assert(kz_tex_level(&t, src, kz_tex_source_bytes(&t) - 1u, dst, w * ob) == -2);
        /* The plain way: each texel's place by itself. */
        const uint32_t pitch = bw * bits / 8u;
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
            uint32_t bx = x * bits / 8u, at = sw ? (y / 8u * (pitch / 16u) + bx / 16u) * 128u + y % 8u * 16u + bx % 16u : y * pitch + bx, v = 0;
            memcpy(&v, src + at, bits < 8u ? 1u : bits / 8u);
            if (f == 4u) v = x & 1u ? v >> 4 & 15u : v & 15u;
            if (f == 6u || f == 7u) v = v >> 3 & 0x7fu;
            memcpy(plain + (y * w + x) * ob, &v, ob);
        }
        assert(!memcmp(plain, dst, w * h * ob));
    }
    /* CLUT4 with a start of 2 and a mask: values 0..15 land on 32..47. */
    uint32_t clut[256], pal[16];
    for (uint32_t i = 0; i < 256u; ++i) clut[i] = i;
    kz_tex_palette(3u | 0xffu << 8 | 2u << 16, KZ_T_P4, clut, sizeof clut, 16, pal);
    for (uint32_t i = 0; i < 16u; ++i) assert(pal[i] == 32u + i);
    kz_tex_palette(3u | 1u << 2 | 0x3u << 8, KZ_T_P4, clut, sizeof clut, 16, pal);
    for (uint32_t i = 0; i < 16u; ++i) assert(pal[i] == (i >> 1 & 3u));
    assert(kz_565(0xffff) == 0xffffffffu && kz_5551(0x801f) == 0xff0000ffu && kz_4444(0xf00f) == 0xff0000ffu);
    uint64_t a = kz_hash(src, 4096, 0); src[77] ^= 1; assert(kz_hash(src, 4096, 0) != a); src[77] ^= 1; assert(kz_hash(src, 4096, 0) == a);
}

static float want(int f, float s, float a, float d) { /* a destination factor of the program's output */
    (void)d;
    return f == KZ_F_ZERO ? 0 : f == KZ_F_ONE ? 1 : f == KZ_F_SRC_COLOR ? s : f == KZ_F_INV_SRC_COLOR ? 1 - s
        : f == KZ_F_SRC_ALPHA ? a : f == KZ_F_INV_SRC_ALPHA ? 1 - a : f == KZ_F_DST_COLOR ? d : f == KZ_F_INV_DST_COLOR ? 1 - d : -9;
}
static float cut(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static void blends(void) {
    for (uint32_t src = 0; src <= 10u; ++src) for (uint32_t dst = 0; dst <= 10u; ++dst) for (int k = 0; k < 40; ++k) {
        const uint32_t fa = k % 4 == 0 ? 0 : k % 4 == 1 ? 0xffffff : (rnd() & 255u) * 0x010101u, fb = k % 3 == 0 ? 0 : k % 3 == 1 ? 0xffffff : k % 9 == 2 ? rnd() & 0xffffffu : (rnd() & 255u) * 0x010101u;
        const float held = (float)(rnd() & 15u) / 15.0f;
        KzPixel p; memset(&p, 0, sizeof p);
        kz_blend(src | dst << 4, fa, fb, held, &p);
        assert(p.held == (src == 4u || src == 5u || src == 8u || src == 9u || dst == 4u || dst == 5u || dst == 8u || dst == 9u));
        if (p.missing) { assert(p.held && (p.missing & KZ_MISS_FIX_COLOR)); continue; }
        if (p.split) p.uniform[3][1] = p.part[0]; /* red */
        const float s = (float)(rnd() & 255u) / 255, a = (float)(rnd() & 255u) / 255, d = (float)(rnd() & 255u) / 255;
        const float A = (fa & 0xffffffu) == 0xffffffu ? 1.0f : kz_cut(fa & 255u), B = (fb & 0xffffffu) == 0xffffffu ? 1.0f : kz_cut(fb & 255u);
        const float gs[11] = { d, 1 - d, a, 1 - a, held, 1 - held, 2 * a, cut(1 - 2 * a), cut(2 * held), cut(1 - 2 * held), A }, gd[11] = { s, 1 - s, a, 1 - a, held, 1 - held, src == 1u ? cut(2 * a) : 2 * a, cut(1 - 2 * a), src == 1u ? cut(2 * held) : 2 * held, cut(1 - 2 * held), B };
        /* What leaves the program ends at 1: so does the source with what the doubled factor has above 1. */
        const float ge = !src && (dst == 6u || dst == 8u) ? cut(d * cut(s + cut(gd[dst] - 1)) + d * cut(gd[dst])) : cut(s * gs[src] + d * gd[dst]);
        float c = s, oa = a;
        if (p.fix) { oa = a * p.uniform[3][0] + p.uniform[3][1]; c = cut(s * (p.uniform[2][0] + p.uniform[2][3] * a) + cut(oa - 1) * p.uniform[3][2]); oa = cut(oa); }
        const float there = p.twice ? cut(d + d * cut(a * p.over[0] + p.over[1] - 1)) : p.apart ? cut(d * want(p.apart, s, a, d)) : d; /* the pass before it */
        const float mine = p.op == KZ_OP_NONE ? c : cut(c * want(p.src, c, oa, there) + there * want(p.dst, c, oa, there));
        if (fabsf(ge - mine) > (p.held ? 3e-3f : 1e-4f)) { printf("blend %u %u fa=%06x fb=%06x ge=%f mine=%f\n", src, dst, fa, fb, ge, mine); assert(0); }
    }
}

static uint32_t bits_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u >> 8; }
static void places(void) { /* model to screen, against the GE's steps one by one */
    uint32_t r[256] = { 0 }, m[52];
    for (int round = 0; round < 1000; ++round) {
        float f[52];
        for (int i = 0; i < 52; ++i) { f[i] = (float)(int)(rnd() % 2001u) / 1000.0f - 1.0f; m[i] = bits_of(f[i]); f[i] = kz_f24(m[i]); }
        r[0x12] = 3u << 7; r[0x42] = bits_of(240); r[0x43] = bits_of(-136); r[0x44] = bits_of(-32767); r[0x45] = bits_of(2048); r[0x46] = bits_of(2048); r[0x47] = bits_of(32767);
        r[0x4c] = 1808 * 16; r[0x4d] = 1912 * 16; r[0x1f] = 1; r[0xcd] = bits_of(5); r[0xce] = bits_of(0.125f);
        KzPixel p; KzVertex v = { 0 };
        v.turned = round & 1;
        kz_pixel(r, KZ_TRIANGLES, &p); kz_vertex(r, m, &p, &v);
        const float at[4] = { 0.5f, -2.0f, 3.0f, 1.0f };
        float w[4] = { 0, 0, 0, 1 }, e[4] = { 0, 0, 0, 1 }, c[4], g[4];
        for (int i = 0; i < 3; ++i) w[i] = f[i] * at[0] + f[3 + i] * at[1] + f[6 + i] * at[2] + f[9 + i];
        for (int i = 0; i < 3; ++i) e[i] = f[12 + i] * w[0] + f[15 + i] * w[1] + f[18 + i] * w[2] + f[21 + i];
        for (int i = 0; i < 4; ++i) c[i] = f[24 + i] * e[0] + f[28 + i] * e[1] + f[32 + i] * e[2] + f[36 + i];
        for (int i = 0; i < 4; ++i) g[i] = v.draw[i][0] * at[0] + v.draw[i][1] * at[1] + v.draw[i][2] * at[2] + v.draw[i][3];
        if (fabsf(c[3]) < 0.05f) continue;
        const float x = 240 * c[0] / c[3] + 2048 - 1808, y = -136 * c[1] / c[3] + 2048 - 1912, z = -32767 * c[2] / c[3] + 32767;
        const float gx = 240 + 240 * g[0] / g[3], gy = 136 - 136 * g[1] / g[3], gz = (v.depth[0] + v.depth[1] * g[2] / g[3] - kz_depth_place(round & 1)) * 131070;
        const float near = 0.02f + 0.0002f * (fabsf(x) + fabsf(y));
        if (fabsf(x - gx) > near || fabsf(y - gy) > near || fabsf(z - gz) > 1.0f + 0.001f * fabsf(z)) { printf("%f %f %f, %f %f %f\n", x, y, z, gx, gy, gz); assert(0); }
        const float fog = (e[2] + 5) * 0.125f, gf = v.draw[4][0] * at[0] + v.draw[4][1] * at[1] + v.draw[4][2] * at[2] + v.draw[4][3];
        assert(fabsf(fog - gf) < 1e-3f);
    }
}

/* 3D sprites: the new corners, moved by the same matrix, are the rectangle
 * between the two the game gave, at the second one's depth. */
static void sprites(void) {
    enum { VT = 2u | 7u << 2 | 2u << 7 }; /* 16 bit coordinates and positions, a color */
    KzFormat f, n;
    uint8_t a[16], b[16], four[64], made[256];
    uint32_t left_out = 0;
    kz_format(VT, &f);
    for (uint32_t turn = 0; turn < 20000u; ++turn) {
        float m[4][4], ca[4], cb[4];
        for (unsigned r = 0; r < 4u; ++r) for (unsigned c = 0; c < 4u; ++c) m[r][c] = (float)(rnd() % 2001u) / 1000.0f - 1.0f;
        m[3][3] = 2.0f;
        for (uint32_t i = 0; i < 16u; ++i) { a[i] = (uint8_t)rnd(); b[i] = (uint8_t)rnd(); }
        kz_sprite(&f, VT, 16u, a, b, four);
        uint32_t vt, size;
        int screen;
        if (!kz_corners(KZ_SPRITES, (const float (*)[4])m, VT, 16u, four, 1u, made, sizeof made, &vt, &size, &screen) || screen) continue;
        kz_format(vt, &n);
        assert(size == 20u && vt == ((uint32_t)VT | 3u << 7));
        float pa[3], pb[3];
        for (unsigned k = 0; k < 3u; ++k) { pa[k] = kz_number(a + f.position + 2u * k, 2u) / 32768.0f; pb[k] = kz_number(b + f.position + 2u * k, 2u) / 32768.0f; }
        for (unsigned r = 0; r < 4u; ++r) {
            ca[r] = m[r][0] * pa[0] + m[r][1] * pa[1] + m[r][2] * pa[2] + m[r][3];
            cb[r] = m[r][0] * pb[0] + m[r][1] * pb[1] + m[r][2] * pb[2] + m[r][3];
        }
        if (ca[3] < 0.05f || cb[3] < 0.05f) { ++left_out; continue; }
        const int turned = (cb[0] / cb[3] < ca[0] / ca[3]) != (cb[1] / cb[3] > ca[1] / ca[3]);
        for (unsigned c = 0; c < 4u; ++c) {
            float p[3], o[4];
            memcpy(p, made + c * size + n.position, 12);
            for (unsigned r = 0; r < 4u; ++r) o[r] = m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3];
            const float want[3] = { c & 1u ? cb[0] / cb[3] : ca[0] / ca[3], c >> 1 ? cb[1] / cb[3] : ca[1] / ca[3], cb[2] / cb[3] };
            /* A matrix that nearly squashes space leaves few digits; those of games don't. */
            float most = 0.0f;
            for (unsigned k = 0; k < 3u; ++k) if (fabsf(p[k]) > most) most = fabsf(p[k]);
            if (most > 20.0f || fabsf(o[3]) < 0.05f) continue;
            for (unsigned k = 0; k < 3u; ++k) assert(fabsf(o[k] / o[3] - want[k]) < 0.01f * (1.0f + fabsf(want[k])));
            assert(!memcmp(made + c * size + n.color, b + f.color, 4));
            const unsigned u = turned ? c >> 1 : c & 1u, w = turned ? c & 1u : c >> 1;
            assert(!memcmp(made + c * size + n.texcoord, (u ? b : a) + f.texcoord, 2) && !memcmp(made + c * size + n.texcoord + 2, (w ? b : a) + f.texcoord + 2, 2));
        }
    }
    assert(left_out < 10000u);
}

/* The fast converter against the simple one: every format, swizzled or not,
 * sizes up to 512, a buffer wider than the texture, also with bytes missing. */
static void fast(void) {
    static uint8_t src[1024 * 1024 + 64], a[512 * 64 * 4], b[512 * 64 * 4];
    for (uint32_t i = 0; i < sizeof src; ++i) src[i] = (uint8_t)rnd();
    for (uint32_t f = 0; f < 11u; ++f) for (uint32_t w = 1; w <= 512u; w *= 2u) for (uint32_t h = 1; h <= 64u; h *= 2u) for (uint32_t k = 0; k < 6u; ++k) {
        const uint32_t sw = k & 1u && f < KZ_T_DXT1, pitch = ((w + 7u) & ~7u) * kz_tex_out_bytes(f);
        uint32_t bw = w;
        while (bw * kz_tex_bits(f) % 128u) bw *= 2u;
        if (k > 1u) bw += k / 2u * 128u;
        const KzTexLevel t = { (uint16_t)w, (uint16_t)h, (uint16_t)bw, (uint8_t)f, (uint8_t)sw, (uint8_t)(rnd() % 9u), (uint8_t)rnd() };
        const uint32_t bytes = kz_tex_source_bytes(&t);
        assert(bytes <= sizeof src - 64u);
        memset(a, 0x77, sizeof a); memset(b, 0x77, sizeof b);
        assert(!kz_tex_level(&t, src, bytes, a, pitch));
        assert(!kz_tex_fast(w, h, bw, f, sw, t.shift, t.mask, src, bytes, b, pitch));
        if (f < KZ_T_DXT5) assert(!memcmp(a, b, sizeof a));
        else for (uint32_t i = 0; i < sizeof a; ++i) assert(a[i] - b[i] < 2 && b[i] - a[i] < (i % 4u == 3u ? 2 : 1)); /* the steps between alphas are rounded */
        assert(!kz_tex_fast(w, h, bw, f, sw, t.shift, t.mask, src, rnd() % (bytes + 1u), b, pitch));
        for (uint32_t i = pitch * h; i < sizeof b; ++i) assert(b[i] == 0x77);
    }
}

/* kz_part names every register that a half of the state reads: whatever is
 * changed outside of it, the outcome stays. */
static void parts(void) {
    static uint32_t r[256], m[52];
    KzPixel p, q; KzVertex v, w;
    memset(&v, 0, sizeof v); memset(&w, 0, sizeof w);
    for (uint32_t turn = 0; turn < 300u; ++turn) {
        for (uint32_t i = 0; i < 256u; ++i) r[i] = rnd() & 0xffffffu;
        for (uint32_t i = 0; i < 52u; ++i) m[i] = 0x3f0000u | (rnd() & 0xffffu);
        if (turn & 1u) r[0x12] |= 0x800000u; else r[0x12] &= 0x7fffffu;
        if (turn & 2u) r[0xd3] &= ~1u;
        if (turn & 4u) r[0x17] |= 1u;
        for (uint32_t kind = 0; kind < 4u; ++kind) for (uint32_t c = 0; c < 256u; ++c) {
            if (c == 0x12u) continue;
            const uint32_t was = r[c], part = kz_part(c) | (c == 0xb8u && turn & 1u ? KZ_VERTEX : 0u);
            memset(&v, 0, sizeof v); memset(&w, 0, sizeof w);
            kz_pixel(r, kind, &p); kz_vertex(r, m, &p, &v);
            for (uint32_t bit = 0; bit < 24u; ++bit) {
                r[c] = was ^ 1u << bit;
                kz_pixel(r, kind, &q);
                if (memcmp(&p, &q, sizeof p) && !(part & KZ_PIXEL) && !(p.material && (part & KZ_VERTEX))) { printf("register %02x is part of the pixel state\n", c); assert(0); }
                if ((part & KZ_VERTEX) && !(part & KZ_LIGHT)) { /* the lights that were kept are those it would make */
                    static KzVertex kept;
                    kept = v;
                    kz_vertex(r, m, &q, &kept);
                    memset(&w, 0, sizeof w);
                    kz_vertex(r, m, &q, &w);
                    if (w.lights != kept.lights || (w.lights && (w.light_vectors != kept.light_vectors || memcmp(w.light, kept.light, w.light_vectors * 16u)))) { printf("register %02x is part of the lights\n", c); assert(0); }
                }
                if (part & KZ_VERTEX) continue;
                memset(&w, 0, sizeof w);
                kz_vertex(r, m, &q, &w);
                if (memcmp(&v, &w, sizeof v)) { printf("register %02x is part of the vertex state\n", c); assert(0); }
            }
            r[c] = was;
        }
        for (uint32_t c = 0; c < 256u; ++c) assert(!kz_part(c) || kz_affects(c));
    }
}

/* Whether all three corners lie beyond the same edge of what is drawn to. */
static int beside(const KzCullView *v, const uint32_t *r, const uint8_t *base, uint32_t step, const uint16_t *t) {
    const float left = (float)(r[0x4c] & 0xffffu) / 16.0f, top = (float)(r[0x4d] & 0xffffu) / 16.0f;
    const float edge[4] = { left + (float)(r[0xd4] & 1023u), top + (float)(r[0xd4] >> 10 & 1023u), left + (float)(r[0xd5] & 1023u) + 1.0f, top + (float)(r[0xd5] >> 10 & 1023u) + 1.0f };
    unsigned out = 15u;
    int front = 1;
    for (int j = 0; j < 3; ++j) {
        const KzCullCorner c = kz_cull_corner(v, base + (uint32_t)t[j] * step);
        out &= (unsigned)(c.x < edge[0] * c.w) | (unsigned)(c.y < edge[1] * c.w) << 1 | (unsigned)(c.x > edge[2] * c.w) << 2 | (unsigned)(c.y > edge[3] * c.w) << 3;
        front &= c.w > 0.0f;
    }
    return out && (front || (r[0x1c] & 1u));
}
/* Leaving out triangles by the meshes' boxes must come to the same as looking at each,
 * but for those nobody could see. */
static void boxes(const uint8_t *mem, uint32_t bytes, const KzStats *s) {
    static KzMeshes all;
    memset(&all, 0, sizeof all);
    const size_t gb = s->groups * sizeof *groups, ib = s->indices * 2u;
    KzGroup *before = malloc(gb + 1u), *right = malloc(gb + 1u);
    uint16_t *ibefore = malloc(ib + 1u), *iright = malloc(ib + 1u);
    assert(before && right && ibefore && iright);
    memcpy(before, groups, gb); memcpy(ibefore, out.index, ib);
    KzCull exact = { 0 };
    kz_cull(&out, s, mem, bytes, 0x08000000u, NULL, &exact);
    memcpy(right, groups, gb); memcpy(iright, out.index, ib);
    uint32_t cut = 0, whole = 0, unseen = 0;
    for (int k = 0; k < 2; ++k) {
        KzCull c = { 0 };
        memcpy(groups, before, gb); memcpy(out.index, ibefore, ib);
        kz_cull(&out, s, mem, bytes, 0x08000000u, &all, &c);
        if (k) printf("  cull groups=%u known=%u scanned=%u triangles=%u looked=%u left_out=%u near=%u\n", c.groups, c.known, c.scanned, exact.looked, c.looked, c.left_out, c.near);
        for (uint32_t i = 0; i < s->groups; ++i) {
            const KzGroup *g = &groups[i];
            const uint16_t *mine = out.index + g->first, *all_of = iright + g->first;
            /* Only the triangles named for it may have a corner behind the eye. */
            if (k && g->count && !(g->vtype >> 23 & 1u) && g->near_end != ~0u) {
                KzCullView v;
                kz_cull_view(pool + g->state, pool + g->matrices, pool + g->bone, g->vtype, &v);
                const uint8_t *from = g->kind == KZ_TRIANGLES ? mem + (g->base - 0x08000000u) : out.corner + g->base;
                for (uint32_t t = 0; t < g->count; ++t) {
                    if (!kz_near_drawn(g, &clears, t)) assert(kz_cull_corner(&v, from + (uint32_t)mine[t] * g->step).w > 0.0f);
                }
                cut += g->near_end != 0u; whole += g->near_end && !g->near && g->near_end >= g->count;
            } else if (k && g->count && !(g->vtype >> 23 & 1u)) ++unseen;
            if (g->count == right[i].count) { assert(!memcmp(mine, all_of, g->count * 2u)); continue; }
            assert(g->count < right[i].count && (g->kind == KZ_TRIANGLES || g->kind == KZ_OWN));
            KzCullView v;
            kz_cull_view(pool + g->state, pool + g->matrices, pool + g->bone, g->vtype, &v);
            const uint8_t *base = g->kind == KZ_TRIANGLES ? mem + (g->base - 0x08000000u) : out.corner + g->base;
            uint32_t n = 0;
            for (uint32_t t = 0; t + 3u <= right[i].count; t += 3u) {
                if (n < g->count && !memcmp(mine + n, all_of + t, 6)) { n += 3u; continue; }
                if (!beside(&v, pool + g->state, base, g->step, all_of + t)) { printf("  BOXES differ: group %u kind %u vtype %06x triangle %u\n", i, g->kind, g->vtype, t / 3u); assert(0); }
            }
            assert(n == g->count);
        }
    }
    printf("  near plane: groups=%u whole=%u not_looked=%u\n", cut, whole, unseen);
    memcpy(groups, before, gb); memcpy(out.index, ibefore, ib);
    free(before); free(right); free(ibefore); free(iright);
}

static void recording(const char *path) {
    static const char *const miss[KZ_MISS_COUNT] = { "shade_map", "dst_alpha", "fix_color", "blend_op", "scissor", "mask", "logic", "color_test", "flat", "morph", "sprite_3d", "stencil_step", "blend_mix", "lod", "own_picture" };
    FILE *f = fopen(path, "rb");
    uint32_t h[8];
    assert(f && fread(h, 4, 8, f) == 8 && (h[0] == 0x46504547u || h[0] == 0x314d5a4bu));
    uint8_t *mem = malloc(h[1]);
    assert(mem && fread(mem, 1, h[1], f) == h[1]);
    fclose(f);
    KzStats s;
    kz_group((const uint32_t *)(void *)mem, h[3], mem, h[1], 0x08000000u, h[6], 1, &work, &out, &s);
    printf("%s prims=%u groups=%u sprites=%u other=%u bad=%u overflow=%u split state=%u matrix=%u vertex=%u barrier=%u\n", path, s.prims, s.groups, s.sprites, s.other, s.bad_index, s.overflow, s.split_state, s.split_matrix, s.split_vertex, s.split_barrier);
    assert(!s.overflow);
    boxes(mem, h[1], &s);
    uint64_t moved = 0;
    for (uint32_t i = 0; i < s.transfers; ++i) moved += (uint64_t)transfers[i].row * transfers[i].rows;
    printf("  transfers=%u bytes=%llu\n", s.transfers, (unsigned long long)moved);
    uint32_t count[KZ_MISS_COUNT] = { 0 }, fragment[KZ_PROGRAMS] = { 0 }, vertex[1024] = { 0 }, nothing = 0;
    for (uint32_t i = 0; i < s.groups; ++i) {
        KzPixel p; KzVertex v = { 0 };
        const uint32_t *r = pool + groups[i].state;
        kz_pixel(r, groups[i].kind, &p); kz_vertex(r, pool + groups[i].matrices, &p, &v);
        assert(!p.held || (groups[i].asks & KZ_ASKS_ALPHA));
        assert(!kz_own_picture(r, NULL) || (groups[i].asks & KZ_ASKS_VRAM));
        if (p.nothing) { ++nothing; continue; }
        assert(kz_program_index(&p) < KZ_PROGRAMS);
        ++fragment[kz_program_index(&p)];
        ++vertex[v.lights * 64u + v.bones * 4u + v.narrow * 2u + v.texgen];
        for (uint32_t k = 0; k < KZ_MISS_COUNT; ++k) count[k] += (p.missing | (p.textured ? kz_texture_missing(r) : 0u)) >> k & 1u;
        for (unsigned a = 0; a < v.draw_vectors; ++a) for (unsigned c = 0; c < 4u; ++c) assert(isfinite(v.draw[a][c]));
    }
    printf("  nothing=%u missing:", nothing);
    for (uint32_t k = 0; k < KZ_MISS_COUNT; ++k) if (count[k]) printf(" %s=%u", miss[k], count[k]);
    printf("\n  fragment (func*2-1+tcc, fog, test, fix):");
    for (uint32_t k = 0; k < KZ_PROGRAMS; ++k) if (fragment[k]) printf(" %s%u%u%u%u=%u", k < 88u ? "" : k < 168u ? "lod " : "key ", (k < 88u ? k : k - 80u) >> 3, k >> 2 & 1u, k >> 1 & 1u, k & 1u, fragment[k]);
    printf("\n  vertex (lights bones narrow texgen):");
    for (uint32_t k = 0; k < 1024u; ++k) if (vertex[k]) printf(" %u%u%u%u=%u", k / 64u, k / 4u % 16u, k >> 1 & 1u, k & 1u, vertex[k]);
    printf("\n");
    free(mem);
}

/* The stencil of 5551 and 4444 pictures, counted in steps, against the GE's own way with 8 bits. */
static void steps(void) {
    for (int k = 0; k < 200000; ++k) {
        const uint32_t psm = 1u + (rnd() & 1u), n = psm == 1u ? 1u : 15u, spread = psm == 1u ? 255u : 17u;
        KzPixel p; memset(&p, 0, sizeof p);
        p.s_func = rnd() & 7u; p.s_ref = (uint8_t)rnd(); p.s_mask = rnd() & 1u ? 255u : psm == 1u ? (uint8_t)rnd() : 255u; p.s_write = rnd() & 1u ? 255u : 0u;
        p.s_fail = rnd() % 6u; p.s_pass = rnd() % 6u;
        const KzPixel was = p;
        if (psm == 2u && (p.s_fail == 2u || p.s_pass == 2u)) { if (p.s_func != 1u) p.s_ref = (uint8_t)(rnd() & 15u) * 17u; }
        const uint32_t ref = p.s_ref;
        kz_stencil_coarse(psm, &p);
        for (uint32_t v = 0; v <= n; ++v) {
            const int ge = kz_compare(was.s_func, ref & was.s_mask, v * spread & was.s_mask), mine = kz_compare(p.s_func, p.s_ref & p.s_mask, v & p.s_mask);
            assert(ge == mine);
            const uint32_t op = ge ? was.s_pass : was.s_fail;
            uint32_t to = op == 1u ? 0u : op == 2u ? ref >> (psm == 1u ? 7u : 4u) : op == 3u ? n - v : op == 4u ? (v < n ? v + 1u : n) : op == 5u ? (v ? v - 1u : 0u) : v;
            if (!was.s_write) to = v;
            assert(kz_stencil_after(&p, mine ? p.s_pass : p.s_fail, v) == to);
        }
    }
}

/* Curves against the formulas written out, and seams between patches. */
static void curves(void) {
    static KzBasis b[KZ_CURVE_SIDE + 1];
    assert(!kz_basis(b, 3, 4, 0, 0) && !kz_basis(b, 3, 4, 1, 0));
    assert(kz_basis(b, 7, 5, 0, 0) == 11u && b[4].at == 0 && b[5].at == 3 && b[5].w[0] == 1.0f && b[10].w[3] == 1.0f);
    for (uint32_t spline = 0; spline < 2u; ++spline) for (uint32_t open = 0; open < (spline ? 4u : 1u); ++open) for (uint32_t points = 4; points < 12u; points += spline ? 1u : 3u) {
        const uint32_t n = kz_basis(b, points, 8, (int)spline, open), patches = spline ? points - 3u : (points - 1u) / 3u;
        assert(n == patches * 8u + 1u);
        for (uint32_t i = 0; i < n; ++i) {
            float sum = 0.0f, slope = 0.0f;
            for (int k = 0; k < 4; ++k) { sum += b[i].w[k]; slope += b[i].d[k]; assert(b[i].w[k] > -1e-6f); }
            assert(fabsf(sum - 1.0f) < 1e-5f && fabsf(slope) < 1e-4f && b[i].at + 4u <= points);
        }
        if (spline && !open) { const float m[4] = { 1.0f / 6.0f, 4.0f / 6.0f, 1.0f / 6.0f, 0.0f }; for (int k = 0; k < 4; ++k) assert(fabsf(b[0].w[k] - m[k]) < 1e-5f); }
        if (open & 1u) assert(fabsf(b[0].w[0] - 1.0f) < 1e-5f);
        if (open & 2u) assert(fabsf(b[n - 1u].w[3] - 1.0f) < 1e-5f);
        /* The slope is that of the weights: a line of control points at random heights. */
        float height[16];
        for (uint32_t i = 0; i < points; ++i) height[i] = (float)(rnd() % 100u);
        for (uint32_t i = 1; i + 1u < n; ++i) {
            if (!(i % 8u)) continue;
            float at[3] = { 0 }, slope = 0.0f;
            for (int j = 0; j < 3; ++j) for (int k = 0; k < 4; ++k) at[j] += b[i - 1u + (uint32_t)j].w[k] * height[b[i - 1u + (uint32_t)j].at + k];
            for (int k = 0; k < 4; ++k) slope += b[i].d[k] * height[b[i].at + k];
            if (b[i - 1u].at == b[i].at && b[i + 1u].at == b[i].at) assert(fabsf((at[2] - at[0]) * 4.0f - slope) < 25.0f);
        }
    }
}

/* Following random lists, stall by stall, comes to what one simple step after the other gives. */
#include "kz_list.h"
enum { L_BASE = 0x08800000, L_WORDS = 2048, L_OUT = 60000 };
static uint32_t l_ram[L_WORDS + 2] __attribute__((aligned(8))), l_out[L_OUT], l_op[L_OUT], l_at[L_OUT];
static uint32_t simple_walk(uint32_t pc, uint32_t steps, int *end) {
    uint32_t base = 0, offset = 0, n = 0, depth = 0, pausing = 0;
    struct { uint32_t pc, offset, base; int whole; } s[KZ_CALLS];
#define L_IN(a) ((a) >= L_BASE && (a) < L_BASE + 4u * L_WORDS)
    *end = KZ_TOO_LONG;
    for (uint32_t k = 0; k < steps; ++k) {
        if (!L_IN(pc)) { *end = KZ_BAD_ADDRESS; return n; }
        const uint32_t w = l_ram[(pc - L_BASE) / 4u], op = w >> 24, v = w & 0xffffffu, rel = (base + (v & ~3u) + offset) & 0x0fffffffu, here = pc;
        pc += 4u;
        if (op == 1u || op == 2u) { l_op[n] = op; l_at[n++] = (base + v + offset) & 0x0fffffffu; }
        else if (op == 0x10u) base = (v >> 16 & 15u) << 24;
        else if (op == 0x13u) offset = v * 256u;
        else if (op == 0x14u) offset = here;
        else if (op == 8u) pc = rel;
        else if (op == 0x0au) {
            uint32_t deep = 0;
            for (uint32_t d = depth; d && !s[d - 1u].whole; --d) ++deep;
            if (deep < 2u && depth < KZ_CALLS && L_IN(rel)) { s[depth].pc = pc; s[depth].offset = offset; s[depth++].whole = 0; pc = rel; }
        } else if (op == 0x0bu) { if (depth) { pc = s[--depth].pc; offset = s[depth].offset; if (s[depth].whole) base = s[depth].base; } }
        else if (op == 0x0cu) {
            const uint32_t b = here > L_BASE ? l_ram[(here - L_BASE) / 4u - 1u] : 0u, what = b >> 16 & 255u;
            if (b >> 24 == 0x0fu) { *end = pausing ? KZ_PAUSED : KZ_FINISHED; return n; }
            if (b >> 24 != 0x0eu) continue;
            const uint32_t t = (b << 16 | (v & 0xffffu)) & ~3u;
            uint32_t go = 0; int call = 0;
            if (what == 3u) { pausing = 1; continue; }
            if (what == 0x12u) { if (depth) { pc = s[--depth].pc; offset = s[depth].offset; if (s[depth].whole) base = s[depth].base; } continue; }
            if (what == 0x10u || what == 0x11u) { go = t; call = what == 0x11u; }
            else if (what == 0x13u || what == 0x14u) { go = here - 4u + t; call = what == 0x14u; }
            else if (what == 0x15u || what == 0x16u) { go = (base | t) + offset; call = what == 0x16u; }
            else continue;
            go &= 0x0fffffffu;
            if (!L_IN(go)) continue;
            if (call) { if (depth == KZ_CALLS) continue; s[depth].pc = pc; s[depth].offset = offset; s[depth].base = base; s[depth++].whole = 1; }
            pc = go;
        } else if (op != 7u && op != 9u && op != 0x0eu && op != 0x0fu) { l_op[n] = op; l_at[n++] = v; }
    }
    return n;
}
static void lists(void) {
    uint32_t ends[6] = { 0 }, all = 0;
    for (uint32_t turn = 0; turn < 20000u; ++turn) {
        for (uint32_t i = 0; i < L_WORDS; ++i) {
            const uint32_t x = rnd(), r = rnd() % 100u, to = 0x800000u + (rnd() % L_WORDS) * 4u;
            uint32_t w;
            if (r < 80u) w = (0x20u + x % 200u) << 24 | (rnd() & 0xffffffu);
            else if (r < 88u) w = (1u + (x & 1u)) << 24 | (rnd() & 0xffffffu);
            else if (r < 89u) w = 0x10080000u | (x & 0xffffu);
            else if (r < 90u) w = x & 1u ? 0x13000000u | (x >> 8 & 0xffu) : x & 2u ? 0x14000000u : 0x13000000u;
            else if (r < 92u) w = 0x08000000u | to;
            else if (r < 94u) w = 0x0a000000u | to;
            else if (r < 96u) w = 0x0b000000u;
            else if (r < 97u) w = (x & 1u ? 7u : 9u) << 24 | to;
            else if (r < 98u && i + 1u < L_WORDS) {
                static const uint8_t kind[10] = { 1, 3, 8, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16 };
                const uint32_t what = kind[x % 10u], t = what >= 0x13u ? what <= 0x14u ? (rnd() % 400u) * 4u - 800u : to : 0x08000000u | to;
                l_ram[i++] = 0x0e000000u | what << 16 | t >> 16; w = 0x0c000000u | (t & 0xffffu);
            } else if (r < 99u && !(x & 7u) && i + 1u < L_WORDS) { l_ram[i++] = 0x0f000000u; w = 0x0c000000u; }
            else w = x & 0x100u ? 0x0c000000u : 0u;
            l_ram[i] = w;
        }
        l_ram[0] = 0x10080000u;
        int end;
        const uint32_t n = simple_walk(L_BASE, 4000u, &end);
        KzList l; KzFlat f = { 0 };
        uint32_t stall = rnd() & 1u ? 0u : L_BASE;
        kz_list_start(&l, L_BASE, stall); kz_flat_start(&f, l_out, L_OUT);
        KzWalk got;
        for (uint32_t tries = 0; (got = kz_walk(&l, &f, (const uint8_t *)l_ram, L_BASE, 4u * L_WORDS, 4000u)) == KZ_STALLED; ) {
            if (++tries > 300u) { l.stall = 0; continue; }
            l.stall = L_BASE + (rnd() % L_WORDS) * 4u;
            if (l.stall <= l.pc) l.stall = 0;
        }
        if (end != KZ_TOO_LONG) assert(got == (KzWalk)end);
        /* What the flat list says, addresses as whole ones. */
        uint32_t base = 0, k = 0;
        for (uint32_t i = 0; i < f.words && k < n; ++i) {
            const uint32_t op = l_out[i] >> 24, v = l_out[i] & 0xffffffu;
            if (op == 0x13u) { assert(!v); continue; }
            if (op == 0x10u) { base = v << 8; continue; }
            assert(op == l_op[k] && (op == 1u || op == 2u ? base | v : v) == l_at[k]);
            ++k;
        }
        if (end != KZ_TOO_LONG) assert(k == n);
        /* Its commands once more, then those of the state they left: that state again. */
        if (turn < 2000u) {
            static KzGe one, two;
            static uint32_t again[KZ_GE_WORDS + 8] __attribute__((aligned(8)));
            memset(&one, 0, sizeof one); memset(&two, 0, sizeof two);
            KzFlat g = { .ge = &one }, h = { .ge = &two }, w = { 0 };
            static uint32_t dump[L_OUT];
            KzList m;
            kz_flat_start(&g, dump, L_OUT); kz_list_start(&m, L_BASE, 0);
            (void)kz_walk(&m, &g, (const uint8_t *)l_ram, L_BASE, 4u * L_WORDS, 4000u);
            kz_flat_start(&w, again, KZ_GE_WORDS + 8); kz_ge_words(&one, &w);
            again[w.words] = 0x0f000000u; again[w.words + 1u] = 0x0c000000u;
            kz_flat_start(&h, dump, L_OUT); kz_list_start(&m, L_BASE, 0);
            assert(kz_walk(&m, &h, (const uint8_t *)again, L_BASE, sizeof again, 4000u) == KZ_FINISHED);
            for (uint32_t op = 0; op < 256u; ++op) if (kz_ge_plain(op) || op == 0xc4u) assert(one.regs[op] == two.regs[op]);
            assert(!memcmp(one.clut, two.clut, sizeof one - offsetof(KzGe, clut)) || !one.regs[0xc4]);
        }
        ++ends[end]; all += k;
    }
    assert(ends[KZ_FINISHED] > 100u && ends[KZ_PAUSED] && ends[KZ_BAD_ADDRESS]);
    printf("lists: %u words compared, finished %u, paused %u, out of memory %u, endless %u\n", all, ends[KZ_FINISHED], ends[KZ_PAUSED], ends[KZ_BAD_ADDRESS], ends[KZ_TOO_LONG]);
}

/* A game that brings each model's list and vertices into one place in video memory and calls
 * them there, writes other vertices into its list, and all of it anew once it is done. */
static int k_asked;
static int k_ready(uint32_t address) { (void)address; ++k_asked; return 0; }
static void keeps(void) {
    enum { MODELS = 40, SIZE = 24, VERTS = 9, BYTES = 4u * 1024u * 1024u, ROOM = 512 * 1024, PLACE = 0x04161800 };
    static uint8_t ram[BYTES] __attribute__((aligned(16))), room[ROOM] __attribute__((aligned(16))), vram[2u * 1024u * 1024u];
    static KzKeep keep; static KzWork w; static uint32_t flat[60000];
    static KzGe ge;
    uint32_t taken = 0, sources = 0;
    memset(&keep, 0, sizeof keep); keep.vram = vram; keep.vram_ready = k_ready;
    KzFlat f = { .ge = &ge };
    for (uint32_t frame = 0; frame < 6u; ++frame) {
        uint32_t *l = (uint32_t *)(void *)ram, n = 0;
        float want[2 * MODELS];
        l[n++] = 0x9c000000u; l[n++] = 0x9d040200u; /* draws to 0x04000000 */
        l[n++] = 0x12000180u | 0x1cu | 0x60u; /* 8888, float normals and positions: 28 bytes, a model's */
        l[n++] = 0x10080000u;
        for (uint32_t m = 0; m < MODELS; ++m) {
            /* In RAM from 1 MiB on: a list (4 words), then its vertices. The last model is another each frame. */
            const uint32_t at = 0x100000u + m * 0x1000u, bytes = 16u + 28u * VERTS + 4u;
            uint32_t *q = (uint32_t *)(void *)(ram + at);
            q[0] = 0x10040000u; q[1] = 0x01000000u | ((PLACE + 16u) & 0xffffffu); q[2] = 0x04030000u | VERTS; q[3] = 0x0b000000u;
            want[2u * m] = (float)(m + 1u) + (m == MODELS - 1u ? 1000.0f * (float)(frame + 1u) : 0.0f);
            for (uint32_t v = 0; v < VERTS; ++v) { memset(ram + at + 16u + 28u * v, 0, 28u); memcpy(ram + at + 16u + 28u * v + 16u, &want[2u * m], 4); }
            l[n++] = 0xb2000000u | ((0x08000000u + at) & 0xfffff0u); l[n++] = 0xb3080000u | bytes / 4u;
            l[n++] = 0xb4000000u | (PLACE & 0xfffff0u); l[n++] = 0xb5040000u | bytes / 4u;
            l[n++] = 0xeb000000u; l[n++] = 0xec000000u; l[n++] = 0xee000000u | (bytes / 4u - 1u); l[n++] = 0xea000001u;
            l[n++] = 0x10040000u; l[n++] = 0x0a000000u | (PLACE & 0xffffffu); l[n++] = 0x10080000u;
            /* And vertices in the list itself, jumped over. */
            const uint32_t over = n + 1u + 7u * 3u;
            l[n++] = 0x08000000u | over * 4u;
            want[2u * m + 1u] = -(float)(m + 1u) - 0.5f * (float)frame;
            for (uint32_t v = 0; v < 3u; ++v, n += 7u) { memset(l + n, 0, 28); memcpy(l + n + 4u, &want[2u * m + 1u], 4); }
            l[n++] = 0x01000000u | (over - 21u) * 4u; l[n++] = 0x04030003u;
        }
        l[n++] = 0x0f000000u; l[n++] = 0x0c000000u;
        KzList list;
        f.keep = &keep;
        kz_keep_frame(&keep, room, ROOM);
        kz_flat_start(&f, flat, 60000); kz_ge_words(&ge, &f);
        kz_list_start(&list, 0x08000000u, 0);
        assert(kz_walk(&list, &f, ram, 0x08000000u, BYTES, 100000u) == KZ_FINISHED && !keep.lost && !keep.full);
        memset(ram, 0xee, n * 4u); /* the next frame's list */
        memset(ram + 0x100000u + (MODELS - 1u) * 0x1000u, 0xee, 0x1000u);
        KzOut o = out; KzStats st;
        o.kept = room; o.kept_bytes = ROOM;
        kz_group(flat, f.words, ram, BYTES, 0x08000000u, 0, 1, &w, &o, &st);
        assert(st.prims == 2u * MODELS && !st.bad_index && !st.overflow);
        uint32_t seen = 0;
        for (uint32_t i = 0; i < st.groups; ++i) for (uint32_t k = 0; k < groups[i].count; ++k) {
            uint32_t left; float x;
            const uint8_t *p = kz_there(&o, ram, BYTES, 0x08000000u, groups[i].base, &left);
            memcpy(&x, p + (uint32_t)indices[groups[i].first + k] * groups[i].step + 16u, 4);
            const uint32_t which = seen < MODELS * 12u ? seen / 12u * 2u + (seen % 12u >= 9u) : 0u;
            assert(x == want[which]);
            ++seen;
        }
        assert(seen == MODELS * 12u);
        if (frame) assert(keep.sources == MODELS - 1u); /* all but the one that changes stay where they are */
        taken = keep.copied; sources = keep.sources;
    }
    /* The same memory for three walls of one frame, each written once the one before is drawn, and the same in
     * every frame. After a few frames all three are taken while they are there. */
    uint32_t right = 0;
    for (uint32_t frame = 0; frame < 40u; ++frame) {
        uint32_t *const at = (uint32_t *)(void *)(ram + 0x200000u), n = 0;
        uint32_t *q = (uint32_t *)(void *)ram;
        KzList list;
        kz_keep_frame(&keep, room, ROOM); kz_flat_start(&f, flat, 60000); kz_ge_words(&ge, &f); kz_list_start(&list, 0x08000000u, 0x08000004u);
        q[n++] = 0x9c000000u; q[n++] = 0x9d040200u; q[n++] = 0x50000001u; q[n++] = 0x120001fcu; /* 8888, float normals and positions */
        for (uint32_t wall = 0; wall < 3u; ++wall) {
            const uint32_t verts = 3u + 3u * wall;
            for (uint32_t v = 0; v < verts * 7u; ++v) { const float x = (float)(100u * wall + v + 1u); memcpy(at + v, &x, 4); }
            q[n++] = 0x10080000u; q[n++] = 0x01200000u; q[n++] = 0x04030000u | verts;
            if (wall == 2u) { q[n++] = 0x0f000000u; q[n++] = 0x0c000000u; }
            list.stall = 0x08000000u + n * 4u;
            assert(kz_walk(&list, &f, ram, 0x08000000u, BYTES, 1000u) == (wall == 2u ? KZ_FINISHED : KZ_STALLED));
        }
        kz_keep_over(&keep, ram, 0x08000000u);
        KzOut o = out; KzStats st;
        o.kept = room; o.kept_bytes = ROOM;
        kz_group(flat, f.words, ram, BYTES, 0x08000000u, 0, 0, &w, &o, &st);
        uint32_t good = 0, corners = 0;
        for (uint32_t i = 0; i < st.groups; ++i) for (uint32_t k = 0; k < groups[i].count; ++k, ++corners) {
            uint32_t left; float x;
            const uint32_t wall = corners < 3u ? 0u : corners < 9u ? 1u : 2u, v = corners - (wall == 0u ? 0u : wall == 1u ? 3u : 9u);
            const uint8_t *const p = kz_there(&o, ram, BYTES, 0x08000000u, groups[i].base, &left);
            memcpy(&x, p + (uint32_t)indices[groups[i].first + k] * groups[i].step + 16u, 4);
            good += x == (float)(100u * wall + v * 7u + 5u);
        }
        assert(corners == 18u);
        right = good == 18u ? right + 1u : 0u;
    }
    assert(right >= 20u && keep.rewritten);
    /* A scene met for the first time fills the room for copies, and is no reason to lose what the game works out and draws last. */
    {
        enum { STRIPS = 6000, LONG = 160 };
        static uint8_t scene[STRIPS * LONG + 256];
        keep.data_start = keep.data_end = 0;
        for (uint32_t i = 0; i < sizeof scene; ++i) scene[i] = (uint8_t)(i * 7u + (i >> 8));
        for (uint32_t frame = 0; frame < 3u; ++frame) {
            kz_keep_frame(&keep, room, ROOM);
            for (uint32_t i = 0; i < STRIPS; ++i) {
                keep.waited = (i * 7919u + frame * 31u) % 229u == 0u;
                kz_keep_run(&keep, 0x08000000u + i * LONG, LONG, 0, scene, 0x08000000u, sizeof scene);
            }
            assert(kz_keep_run(&keep, 0x08000000u + STRIPS * LONG, 144u, 1, scene, 0x08000000u, sizeof scene) >= KZ_OWN_BASE);
            if (frame) assert(keep.copied == 144u);
        }
    }
    /* A bounding box in front of its model: the draw goes on after the box's corners. */
    uint32_t *l = (uint32_t *)(void *)ram;
    KzList boxed;
    l[0] = 0x1200031eu; l[1] = 0x10080000u; l[2] = 0x01200000u; l[3] = 0x07000008u; l[4] = 0x04040005u; l[5] = 0x0f000000u; l[6] = 0x0c000000u;
    kz_keep_frame(&keep, room, ROOM); kz_flat_start(&f, flat, 60000); kz_ge_words(&ge, &f); kz_list_start(&boxed, 0x08000000u, 0);
    f.vaddr = f.iaddr = 0;
    assert(kz_walk(&boxed, &f, ram, 0x08000000u, BYTES, 1000u) == KZ_FINISHED && f.vaddr == 0x08200000u + 13u * 20u);
    /* A list in video memory that nothing brought there: asked for, and left out. */
    l[0] = 0x10040000u; l[1] = 0x0a100000u; l[2] = 0x0f000000u; l[3] = 0x0c000000u;
    KzList list;
    kz_keep_frame(&keep, room, ROOM); kz_flat_start(&f, flat, 60000); kz_ge_words(&ge, &f); kz_list_start(&list, 0x08000000u, 0);
    assert(kz_walk(&list, &f, ram, 0x08000000u, BYTES, 1000u) == KZ_FINISHED && k_asked == 1);
    printf("keeps: %u bytes taken, %u of %u models drawn from where they are\n", taken, sources, (unsigned)MODELS);
}

/* Copies into video memory, some of them once and read for many frames, sources that change in
 * between: every place kz_keep_run() gives holds what video memory would. */
static uint32_t k_next = 9u;
static uint32_t k_any(uint32_t below) { k_next = k_next * 1103515245u + 12345u; return (k_next >> 12) % below; }
static int k_there(uint32_t a) { (void)a; return 1; }
static void keeps_long(void) {
    enum { RAM = 1 << 18, PLACES = 1 << 16 };
    static uint8_t ram[RAM], truth[1 << 21], shown[1 << 21], room[1 << 19] __attribute__((aligned(16)));
    static KzKeep k;
    uint32_t still = 0;
    for (uint32_t i = 0; i < RAM; ++i) ram[i] = (uint8_t)k_any(256u);
    k.vram = shown; k.vram_ready = k_there;
    for (uint32_t frame = 0; frame < 200u; ++frame) {
        if (k_any(2u)) { const uint32_t b = k_any(64u) * 4096u; for (uint32_t i = 0; i < 4096u; ++i) ram[b + i] = (uint8_t)k_any(256u); }
        memcpy(shown, truth, sizeof shown);
        kz_keep_frame(&k, room, sizeof room);
        const uint32_t copies = k_any(3u) ? 0u : 30u;
        for (uint32_t i = 0; i < 400u; ++i) {
            if (i < copies || (copies && !k_any(40u))) {
                const uint32_t words = 256u << k_any(2u), rows = 1u + k_any(2u) * 2u, from = k_any(60u) * 4096u, to = 0x100000u + k_any(800u) * 64u;
                uint32_t r[256] = { 0 };
                r[0xb2] = from; r[0xb3] = 0x080000u | words; r[0xb4] = to; r[0xb5] = 0x040000u | words; r[0xee] = (words - 1u) | (rows - 1u) << 10;
                kz_keep_transfer(&k, r, 1u, ram, 0x08000000u, RAM);
                memcpy(truth + to, ram + from, words * rows * 4u);
                continue;
            }
            if (!k_any(50u)) k.waited = 1;
            const uint32_t to = 0x100000u + k_any(PLACES - 4096u), bytes = 1u + k_any(600u), at = kz_keep_run(&k, 0x04000000u + to, bytes, !k_any(4u), ram, 0x08000000u, RAM);
            assert(!k.lost);
            if (at < 0x08000000u) { assert(k.full); continue; }
            assert(!memcmp(at >= KZ_OWN_BASE ? room + (at - KZ_OWN_BASE) : ram + (at - 0x08000000u), truth + to, bytes));
            still += !copies && at < KZ_OWN_BASE;
        }
        kz_keep_over(&k, ram, 0x08000000u);
    }
    assert(still > 1000u);
    printf("keeps: %u runs read where a copy of an earlier frame came from\n", still);
}

/* A frame with a glow: the main picture, made small, made smaller beside it in the same
 * rows, put over the main one; and a picture nobody uses. */
static uint32_t pass_at(uint32_t *l, uint32_t n, uint32_t target, uint32_t texture, uint32_t size) {
    l[n++] = 0x9c000000u | target; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u;
    l[n++] = 0x1e000000u | (texture != ~0u);
    if (texture != ~0u) { l[n++] = 0xa0000000u | texture; l[n++] = 0xa8040200u; l[n++] = 0xc3000003u; l[n++] = 0xb8000000u | size; }
    l[n++] = 0x04060002u;
    return n;
}
static void turns(void) {
    static uint32_t from[64 * 64], to[64 * 64];
    for (uint32_t w = 1; w <= 64u; w *= 2u) for (uint32_t h = 1; h <= 64u; h *= 2u) for (uint32_t each = 1; each <= 4u; each *= 2u) {
        uint8_t *const a = (uint8_t *)from, *const b = (uint8_t *)to;
        for (uint32_t i = 0; i < w * h * each; ++i) a[i] = (uint8_t)(i * 37u + i / 251u);
        kz_tex_turn(a, w * each, w, h, each, b);
        const uint32_t least = w < h ? w : h;
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
            const uint32_t at = (kz_spread(x & (least - 1u)) << 1 | kz_spread(y & (least - 1u))) + (x / least + y / least) * least * least;
            assert(!memcmp(a + (y * w + x) * each, b + at * each, each));
        }
    }
}
/* DXT blocks as GXM reads them give the GE's colors, but for the last bits it leaves empty. */
static void blocks(void) {
    static uint8_t from[64 * 64], to[64 * 64];
    static uint32_t truth[64 * 64];
    uint32_t seed = 5, near = 0;
    for (uint32_t k = 0; k < 600u; ++k) {
        const uint32_t w = 8u << k % 4u, h = 8u << k / 4u % 4u, format = KZ_T_DXT1 + k % 3u, size = format == KZ_T_DXT1 ? 8u : 16u;
        const KzTexLevel t = { (uint16_t)w, (uint16_t)h, (uint16_t)(k & 16u ? w : w - 4u), (uint8_t)format, 0, 0, 255 };
        const uint32_t bytes = kz_tex_source_bytes(&t);
        for (uint32_t i = 0; i < bytes; ++i) { seed = seed * 1103515245u + 12345u; from[i] = (uint8_t)(seed >> 16); }
        if (k & 32u) for (uint32_t i = 0; i < bytes; i += size) for (uint32_t j = 0; j < 4u; ++j) from[i + j] &= (uint8_t)~(from[i + j] << 1 & 0xaau); /* never the fourth color */
        memset(truth, 0, sizeof truth);
        assert(!kz_tex_level(&t, from, bytes, truth, w * 4u));
        kz_tex_blocks(&t, from, bytes, to);
        const uint32_t least = (w < h ? w : h) / 4u;
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
            const uint32_t bx = x / 4u, by = y / 4u, at = (kz_spread(bx & (least - 1u)) << 1 | kz_spread(by & (least - 1u))) + (bx / least + by / least) * least * least, i = y % 4u * 4u + x % 4u;
            const uint8_t *const b = to + at * size, *const c = b + size - 8u;
            if (y / 4u * ((t.buffer_width + 3u) / 4u) * size + bx * size + size > bytes) continue;
            const uint32_t c0 = c[0] | (uint32_t)c[1] << 8, c1 = c[2] | (uint32_t)c[3] << 8, n = c[4u + y % 4u] >> (2u * (x % 4u)) & 3u, four = size == 16u || c0 > c1;
            const uint32_t p[2][3] = { { c0 >> 11, c0 >> 5 & 63u, c0 & 31u }, { c1 >> 11, c1 >> 5 & 63u, c1 & 31u } }, most[3] = { 31, 63, 31 }, got = truth[y * w + x];
            const int swapped = size == 16u && (from[(by * ((t.buffer_width + 3u) / 4u) + bx) * size + 4u] | from[(by * ((t.buffer_width + 3u) / 4u) + bx) * size + 5u] << 8) != (int)c0;
            const uint8_t *const o = from + (by * ((t.buffer_width + 3u) / 4u) + bx) * size; /* as the game has it */
            const uint32_t at_line = o[0] | (uint32_t)o[1] << 8 | (uint32_t)o[2] << 16 | (uint32_t)o[3] << 24;
            const int black = size == 16u && (o[4] | o[5] << 8) <= (o[6] | o[7] << 8) && (at_line & at_line >> 1 & 0x55555555u);
            if (black) { ++near; if ((at_line >> (2u * i) & 3u) == 3u) assert(n == 1u && !c1); }
            else for (uint32_t q = 0; q < 3u; ++q) {
                const float u = (float)p[0][q] * 255.0f / (float)most[q], v = (float)p[1][q] * 255.0f / (float)most[q];
                const float is = n == 0u ? u : n == 1u ? v : n == 2u ? (four ? (2.0f * u + v) / 3.0f : (u + v) / 2.0f) : four ? (u + 2.0f * v) / 3.0f : 0.0f;
                assert(fabsf(is - (float)(got >> (8u * q) & 255u)) <= (swapped && n > 1u ? 52.0f : 9.0f));
            }
            uint32_t a = 255;
            if (format == KZ_T_DXT1) a = !four && n == 3u ? 0u : 255u;
            else if (format == KZ_T_DXT3) a = (b[i / 2u] >> (i % 2u * 4u) & 15u) * 17u;
            else {
                uint64_t all = 0; memcpy(&all, b + 2, 6);
                const uint32_t m = (uint32_t)(all >> (3u * i)) & 7u, a0 = b[0], a1 = b[1];
                a = m == 0u ? a0 : m == 1u ? a1 : a0 > a1 ? (a0 * (8u - m) + a1 * (m - 1u)) / 7u : m < 6u ? (a0 * (6u - m) + a1 * (m - 1u)) / 5u : m == 6u ? 0u : 255u;
            }
            assert(abs((int)a - (int)(got >> 24)) <= 15);
        }
    }
    printf("DXT blocks for the GPU: 600 textures, %u texels in blocks with a black of their own\n", near);
}
static void passes(void) {
    static KzPlan p; static KzUploads u;
    uint32_t l[128], n = 0, column = 9, r[256] = { 0 };
    n = pass_at(l, n, 0x100000u, ~0u, 0);            /* 0: unused */
    n = pass_at(l, n, 0x088000u, ~0u, 0);            /* 1: main */
    n = pass_at(l, n, 0x162000u, 0x088000u, 0x909u); /* 2 */
    n = pass_at(l, n, 0x162400u, 0x162000u, 0x808u); /* 3: reads the canvas it could have joined */
    n = pass_at(l, n, 0x162600u, 0x162400u, 0x707u); /* 4: beside 2 */
    n = pass_at(l, n, 0x088000u, 0x162600u, 0x606u); /* 5: main */
    kz_plan(&p, &u, l, n, 0x04088000u, NULL);
    assert(p.passes == 6u && !p.more && !p.pass[0].wanted && p.pass[1].main && p.pass[5].main);
    assert(p.pass[2].wanted && p.pass[3].wanted && p.pass[4].wanted);
    assert(p.pass[2].read[0].from == KZ_FROM_MAIN && p.pass[3].read[0].from == 2u && p.pass[4].read[0].from == 3u && p.pass[5].read[0].from == 4u);
    assert(p.pass[3].canvas != p.pass[2].canvas && p.pass[4].canvas == p.pass[2].canvas && p.pass[4].x == 384u && p.pass[4].keeps);
    r[0x1e] = 1u; r[0xa0] = 0x162600u; r[0xa8] = 0x040200u; r[0xc3] = 3u;
    assert(kz_plan_canvas(&p, 5, r, &column) == &p.pass[4] && column == 384u && !kz_plan_main(&p, 5, r));
    assert(!p.pass[2].early && !p.pass[4].early); /* it began with the main picture */
    /* One that needs nothing of the main picture goes before it, unless the main picture used what was there first. */
    n = pass_at(l, 0, 0x088000u, ~0u, 0); n = pass_at(l, n, 0x0cc000u, ~0u, 0); n = pass_at(l, n, 0x088000u, 0x0cc000u, 0x909u);
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 3u && p.pass[1].early && p.pass[2].read[0].from == 1u);
    n = pass_at(l, n, 0x0cc000u, ~0u, 0); n = pass_at(l, n, 0x088000u, 0x0cc000u, 0x808u);
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 5u && p.pass[1].early && !p.pass[3].early && p.pass[4].read[0].from == 3u && p.pass[3].canvas == p.pass[1].canvas);
    n = pass_at(l, 0, 0x100000u, ~0u, 0); n = pass_at(l, n, 0x088000u, ~0u, 0); n = pass_at(l, n, 0x162000u, 0x088000u, 0x909u);
    n = pass_at(l, n, 0x162400u, 0x162000u, 0x808u); n = pass_at(l, n, 0x162600u, 0x162400u, 0x707u); n = pass_at(l, n, 0x088000u, 0x162600u, 0x606u);
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    /* Something copied over it in between: the texture is that. */
    const uint32_t before = p.pass[5].begin - 1u;
    uint32_t m = before;
    for (uint32_t k = n; k-- > before; ) l[k + 6u] = l[k];
    l[m++] = 0xb4162600u; l[m++] = 0xb5040200u; l[m++] = 0xec000000u; l[m++] = 0xee000000u | 63u | 63u << 10; l[m++] = 0xea000001u; l[m++] = 0;
    kz_plan(&p, &u, l, n + 6u, 0x088000u, NULL);
    assert(p.pass[5].read[0].from == KZ_FROM_NONE && !p.pass[2].wanted && u.uploads == 1u);
}

/* A game that draws its picture beside the one on the screen and copies it there in strips. */
static uint32_t copied(int16_t v[60][8], uint32_t *l, uint32_t extra) {
    uint32_t n = 0;
    static const uint32_t state[] = { 0x10080000u, 0x13000000u, 0xd4000000u, 0xd5043ddfu, 0xe7000001u, 0x21000000u, 0x22000000u, 0x24000000u, 0x27000000u, 0x28000000u, 0xc0000000u, 0xc2000000u, 0xe8000000u, 0xe9000000u, 0xd3000000u };
    for (uint32_t i = 0; i < 15u; ++i) for (uint32_t k = 0; k < 2u; ++k) {
        int16_t *q = v[i * 2u + k];
        q[0] = q[3] = (int16_t)((i + k) * 32u); q[1] = q[4] = (int16_t)(k * 272u); q[2] = -1; q[5] = 0;
    }
    memcpy(l, state, sizeof state); n = sizeof state / 4u;
    l[n++] = 0x9c044000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0x1e000000u; l[n++] = 0x01000400u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u; l[n++] = 0xd2000000u; l[n++] = 0xc3000003u; l[n++] = 0xa8040200u; l[n++] = 0xa0044000u; l[n++] = 0xb8000909u; l[n++] = 0x1e000001u; l[n++] = 0xc9000003u;
    l[n++] = 0x23000000u; l[n++] = 0x12800112u; l[n++] = 0x01000000u;
    if (extra == 1u) l[n++] = 0x21000001u;
    l[n++] = 0x0406001eu;
    if (extra == 2u) l[n++] = 0x04060002u;
    l[n++] = 0x1e000000u; l[n++] = 0x04060002u;
    return n;
}
static void copies(void) {
    static KzPlan p; static KzUploads u;
    static uint8_t ram[4096] __attribute__((aligned(8)));
    int16_t v[60][8]; uint32_t l[64], n;
    const KzVertices mem = { ram, NULL, 0x08000000u, sizeof ram, 0x0c000000u, 0 };
    for (uint32_t how = 0; how < 6u; ++how) {
        memset(v, 0, sizeof v);
        n = copied(v, l, how);
        if (how == 3u) v[7][0]++;                    /* not dot for dot */
        if (how == 4u) v[29][3] = v[29][0] = 479;    /* a column is left out */
        for (uint32_t i = 0; i < 30u; ++i) memcpy(ram + i * 12u, v[i], 12); /* texture 4, color 2, place 6 */
        kz_plan(&p, &u, l, n, 0x04000000u, how == 5u ? NULL : &mem);
        assert(p.passes == 2u && p.pass[1].main && p.pass[0].main == (how == 0u) && (p.copy_end != 0u) == (how == 0u));
        if (!how) { assert(l[p.copy] == 0x0406001eu && p.copy_end == p.copy + 1u && !p.pass[0].early && p.pass[0].canvas == KZ_CANVASES); }
        else assert(p.pass[0].wanted && p.pass[1].read[0].from == 0u);
    }
}

static void side_stencil(void) {
    static KzPlan p; static KzUploads u;
    uint32_t l[64], n;
    /* psm=3 (8888) side pass with non-KEEP stencil op and unmasked alpha, read by main as psm=3. */
    n = 0;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x15e000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u;
    l[n++] = 0x24000001u; l[n++] = 0xdd020000u; l[n++] = 0xe9000000u; l[n++] = 0x04060002u;
    l[n++] = 0x24000000u; l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u;
    l[n++] = 0x1e000001u; l[n++] = 0xa015e000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 3u && p.pass[1].stencil && p.pass[1].store_alpha);
    /* psm=1 (5551) side pass with stencil REPLACE, read by main as psm=1. */
    n = 0;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000001u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x0cc000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000001u;
    l[n++] = 0x24000001u; l[n++] = 0xdd020202u; l[n++] = 0xe9000000u; l[n++] = 0x04060002u;
    l[n++] = 0x24000000u; l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000001u;
    l[n++] = 0x1e000001u; l[n++] = 0xa00cc000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000001u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 3u && p.pass[1].stencil && p.pass[1].store_alpha);
    /* psm=0 (565, no alpha) side pass: never marks stencil/store_alpha. */
    n = 0;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000000u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x0cc000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000000u;
    l[n++] = 0x24000001u; l[n++] = 0xdd020000u; l[n++] = 0xe9000000u; l[n++] = 0x04060002u;
    l[n++] = 0x24000000u; l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000000u;
    l[n++] = 0x1e000001u; l[n++] = 0xa00cc000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000000u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 3u && !p.pass[1].stencil && !p.pass[1].store_alpha);
    /* psm=3 with KEEP ops or alpha mask 0xff: must not set store_alpha. */
    n = 0;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x15e000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u;
    l[n++] = 0x24000001u; l[n++] = 0xdd000000u; l[n++] = 0xe9000000u; l[n++] = 0x04060002u;
    l[n++] = 0x24000000u; l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u;
    l[n++] = 0x1e000001u; l[n++] = 0xa015e000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 3u && !p.pass[1].store_alpha);
    n = 0;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x15e000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u;
    l[n++] = 0x24000001u; l[n++] = 0xdd000200u; l[n++] = 0xe90000ffu; l[n++] = 0x04060002u;
    l[n++] = 0x24000000u; l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u;
    l[n++] = 0x1e000001u; l[n++] = 0xa015e000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 3u && !p.pass[1].store_alpha);
}

static void side_format_mismatch(void) {
    assert(sizeof(KzPass) == 328u);
    float look[4];
    uint32_t r[256] = { 0 };
    /* Shifted mask green channel (Ford Racing: psm=0, fmt=6, sh=3, mask=0xfc). */
    r[0xc3] = 6u; r[0xc5] = 3u << 2 | 0xfcu << 8; r[0xa8] = 256u;
    assert(kz_channel(0u, r, look) == 1 && look[0] == 0.0f && fabsf(look[1] - 252.0f / 256.0f) < 1e-6f && look[2] == 0.0f && fabsf(look[3] - 0.5f / 256.0f) < 1e-6f);
    assert(kz_beside_look(0u, 256u, r, look) == 1);
    /* Top-channel mask (psm=0, fmt=6, sh=11, mask=0xff -> blue 11..16). */
    r[0xc5] = 11u << 2 | 0xffu << 8;
    assert(kz_channel(0u, r, look) == 1 && look[2] > 0.0f);
    /* Cross-channel spill (psm=0, fmt=6, sh=5, mask=0xff -> green+blue) must stay rejected. */
    r[0xc5] = 5u << 2 | 0xffu << 8;
    assert(kz_channel(0u, r, look) == 0 && kz_beside_look(0u, 256u, r, look) == 0);
    /* Upper byte via fmt=6, width==stride, sh=8, mask=0xff (Kurohyou 2). */
    r[0xc5] = 8u << 2 | 0xffu << 8; r[0xa8] = 512u;
    assert(kz_beside_look(0u, 512u, r, look) == 2);
    /* Alpha channel via kz_beside_look (Split/Second psm=2 sh=12 mask=0xf; psm=3 sh=24 mask=0xff). */
    r[0xc3] = 6u; r[0xc5] = 12u << 2 | 0x0fu << 8; r[0xa8] = 64u;
    assert(kz_channel(2u, r, look) == 0 && kz_beside_look(2u, 64u, r, look) == 3 && fabsf(look[0] - 255.0f / 4096.0f) < 1e-6f && look[1] == 0.0f && look[2] == 0.0f);
    r[0xc3] = 7u; r[0xc5] = 24u << 2 | 0xffu << 8; r[0xa8] = 64u;
    assert(kz_channel(3u, r, look) == 0 && kz_beside_look(3u, 64u, r, look) == 3 && fabsf(look[0] - 255.0f / 256.0f) < 1e-6f);
    /* alpha_pack promotion: psm=2 side pass followed by psm=0 cm=0x0fffff on same target/stride. */
    static KzPlan p; static KzUploads u;
    uint32_t l[64], n = 0;
    l[n++] = 0x9c000000u | 0x044000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000001u; l[n++] = 0xd5043ddfu; l[n++] = 0xe8000000u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x1bc000u; l[n++] = 0x9d040040u; l[n++] = 0xd2000002u; l[n++] = 0xd500fc3fu; l[n++] = 0xe8000000u; l[n++] = 0x04060002u;
    l[n++] = 0xd2000000u; l[n++] = 0xe80fffffu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x044000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000001u; l[n++] = 0xd5043ddfu; l[n++] = 0xe8000000u;
    l[n++] = 0x1e000001u; l[n++] = 0xa01bc000u; l[n++] = 0xa8040040u; l[n++] = 0xc3000002u; l[n++] = 0xb8000606u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x044000u, NULL);
    assert(p.passes == 4u && p.pass[2].kind == 1u && p.pass[2].psm == 2u && p.pass[2].wanted && p.pass[2].canvas == p.pass[1].canvas);
    assert(p.pass[2].copy_from < KZ_CANVASES && p.pass[2].copy_from != p.pass[2].canvas && p.pass[3].read[0].from == 2u);
    /* Negative: psm=0 with full RGB write (cm=0) must NOT be promoted. */
    l[13] = 0xe8000000u;
    kz_plan(&p, &u, l, n, 0x044000u, NULL);
    assert(p.passes == 4u && p.pass[2].kind == 0u && p.pass[2].psm == 0u);
}

static void side_self_read(void) {
    static KzPlan p; static KzUploads u;
    uint32_t l[96], n;
    /* Resistance Retribution: side pass writes 0xd4000 (psm=1, st=128) then reads it as fmt=5 tw=256. */
    n = 0;
    l[n++] = 0x9c000000u | 0x000000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000001u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x0d4000u; l[n++] = 0x9d040080u; l[n++] = 0xd2000001u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x1e000001u; l[n++] = 0xa00d4000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000005u; l[n++] = 0xc500ff03u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x000000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000001u; l[n++] = 0xa00d4000u; l[n++] = 0xa8040080u; l[n++] = 0xc3000001u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x000000u, NULL);
    assert(p.passes == 4u && p.pass[2].kind == 2u && p.pass[2].copy_from == 1u && p.pass[2].read[0].from == 1u && p.pass[2].canvas != p.pass[1].canvas);
    assert(kz_plan_5551(&p)); /* The indexed feedback must see stored five-bit colors, not RGBA8. */
    /* Ford Racing: side pass writes 0x88000 (psm=3, st=256), then reads G (sh=8) x2 and R (sh=0) x2 with cm=00ffff.
     * Must split exactly once (not 4 times). */
    n = 0;
    l[n++] = 0x9c000000u | 0x044000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000000u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u; l[n++] = 0xd5021cefu; l[n++] = 0xe8000000u; l[n++] = 0x04060002u;
    l[n++] = 0x1e000001u; l[n++] = 0xa0088000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000007u; l[n++] = 0xb8000808u; l[n++] = 0xe800ffffu;
    l[n++] = 0xc500ff23u; l[n++] = 0x04060002u; l[n++] = 0x04060002u;
    l[n++] = 0xc500ff03u; l[n++] = 0x04060002u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x044000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000000u; l[n++] = 0xa0088000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xe8000000u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x044000u, NULL);
    assert(p.passes == 4u && p.pass[2].kind == 2u && p.pass[2].copy_from == 1u && p.pass[2].read[0].from == 1u && p.pass[3].main);
    assert(!kz_plan_5551(&p)); /* RGBA8888 feedback doesn't use a packed surface. */
    /* God of War negative test: p1 writes 0x162600, p2 writes 0x162400 with all draws reading 0x162600 -> 0 splits. */
    n = 0;
    l[n++] = 0x9c000000u | 0x08c000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x162600u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x162400u; l[n++] = 0x1e000001u; l[n++] = 0xa0162600u; l[n++] = 0xa8040200u; l[n++] = 0xc3000003u; l[n++] = 0xb8000909u;
    l[n++] = 0x21000001u; l[n++] = 0xdf0000aau; l[n++] = 0xe0555555u; l[n++] = 0xe1555555u;
    l[n++] = 0x04060002u; l[n++] = 0x04060002u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x08c000u; l[n++] = 0xa0162400u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x08c000u, NULL);
    assert(p.passes == 4u && p.pass[2].kind == 0u && p.pass[2].read[0].from == 1u);
    /* Stencil-pass guard: side pass with stencil op reading itself must NOT split. */
    n = 0;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x110000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u;
    l[n++] = 0x24000001u; l[n++] = 0xdd020000u; l[n++] = 0xe9000000u; l[n++] = 0x04060002u;
    l[n++] = 0x1e000001u; l[n++] = 0xa0110000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0x24000000u; l[n++] = 0xa0110000u; l[n++] = 0xa8040100u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 3u && p.pass[1].stencil && p.pass[1].kind == 0u);
    /* Feedback-blend split: two consecutive self-reads with 0 < fixB < 1 split into two kind=2 passes. */
    n = 0;
    l[n++] = 0x9c000000u | 0x000000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u; l[n++] = 0x04060002u;
    l[n++] = 0x1e000001u; l[n++] = 0xa0088000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xb8000808u;
    l[n++] = 0x21000001u; l[n++] = 0xdf0000aau; l[n++] = 0xe04b4b4bu; l[n++] = 0xe14b4b4bu; l[n++] = 0x04060002u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x000000u; l[n++] = 0x9d040200u; l[n++] = 0x21000000u; l[n++] = 0xa0088000u; l[n++] = 0xa8040100u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x000000u, NULL);
    assert(p.passes == 5u && p.pass[2].kind == 2u && p.pass[3].kind == 2u && p.pass[2].copy_from == 1u && p.pass[3].copy_from == 2u);
    /* A final depth test also needs the depth through an intervening color-only split. */
    memmove(l + n - 5u, l + n - 7u, 7u * sizeof *l);
    l[n - 7u] = 0x23000001u;
    l[n - 6u] = 0xde000004u;
    kz_plan(&p, &u, l, n + 2u, 0x000000u, NULL);
    assert(p.passes == 5u && p.pass[1].deep == KZ_DEEP_STORE);
    assert(p.pass[2].deep == (KZ_DEEP_LOAD | KZ_DEEP_STORE) && p.pass[3].deep == (KZ_DEEP_LOAD | KZ_DEEP_TEST));
    assert(p.pass[1].x == p.pass[2].x && p.pass[2].x == p.pass[3].x && p.pass[2].canvas != p.pass[3].canvas);
}

static void side_lower_row(void) {
    static KzPlan p; static KzUploads u;
    uint32_t l[96], n = 0, col = 0, row = 0, r[256] = { 0 };
    /* Main pass 0x000000, side pass 1 at 0x154000 (psm=3, stride=256, 256x272), side pass 2 at 0x100000 (psm=2, stride=128, 128x64). */
    l[n++] = 0x9c000000u | 0x000000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x154000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u; l[n++] = 0xd5043cffu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x100000u; l[n++] = 0x9d040080u; l[n++] = 0xd2000002u; l[n++] = 0xd500fc7fu; l[n++] = 0x04060002u;
    /* Main pass 3 reads: (row=128,col=0), (row=32,col=32), (row=272==KZ_CANVAS_H, rejected), (row=64==j->h, rejected). */
    l[n++] = 0x9c000000u | 0x000000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u;
    l[n++] = 0x1e000001u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xb8000808u;
    l[n++] = 0xa0174000u; l[n++] = 0x04060002u;
    l[n++] = 0xa015c080u; l[n++] = 0x04060002u;
    l[n++] = 0xa0198000u; l[n++] = 0x04060002u;
    l[n++] = 0xa8040080u; l[n++] = 0xc3000002u; l[n++] = 0xa0104000u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x000000u, NULL);
    assert(p.passes == 4u && p.pass[1].h == 272u && p.pass[2].h == 64u);
    r[0x1e] = 1u; r[0xa8] = 0x040100u; r[0xc3] = 3u;
    r[0xa0] = 0x174000u;
    assert(kz_plan_canvas_at(&p, 3u, r, &col, &row) == &p.pass[1] && col == 0u && row == 128u);
    r[0xa0] = 0x15c080u;
    assert(kz_plan_canvas_at(&p, 3u, r, &col, &row) == &p.pass[1] && col == 32u && row == 32u);
    r[0xa0] = 0x198000u;
    assert(kz_plan_canvas_at(&p, 3u, r, &col, &row) == NULL);
    r[0xa8] = 0x040080u; r[0xc3] = 2u; r[0xa0] = 0x104000u;
    assert(kz_plan_canvas_at(&p, 3u, r, &col, &row) == NULL);
    /* WipEout row-0 preference: p1 at 0x110000 (h=272), p2 at 0x132000 (h=272), p3 at 0x110000 reading 0x132000
     * must NOT self-split and must resolve read[0].from == 2 (row 0 of p2, not lower row of p1). */
    n = 0;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xd2000003u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x110000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u; l[n++] = 0xd5043ddfu; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x132000u; l[n++] = 0x9d040100u; l[n++] = 0xd2000003u; l[n++] = 0x1e000001u; l[n++] = 0xa0110000u; l[n++] = 0xa8040100u; l[n++] = 0xc3000003u; l[n++] = 0xb8000808u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x110000u; l[n++] = 0x1e000000u; l[n++] = 0x04060002u; l[n++] = 0x1e000001u; l[n++] = 0xa0132000u; l[n++] = 0x04060002u;
    l[n++] = 0x9c000000u | 0x088000u; l[n++] = 0x9d040200u; l[n++] = 0xa0110000u; l[n++] = 0xa8040100u; l[n++] = 0x04060002u;
    kz_plan(&p, &u, l, n, 0x088000u, NULL);
    assert(p.passes == 5u && p.pass[3].kind == 0u && p.pass[3].read[0].from == 2u);
}

/* What textures read when the list was taken, and after. */
static void watched(void) {
    static uint32_t ram[4096], r[256]; static KzTexWatch w; uint32_t one = 0;
    for (uint32_t i = 0; i < 4096u; ++i) ram[i] = i * 77u;
    r[0xa0] = 0x001000u; r[0xa8] = 0x080040u; r[0xb8] = 0x0506u; r[0xc3] = 5u; /* 08001000, 64x32, 8 bits */
    kz_tex_watch(&w, r, (const uint8_t *)ram, 0x08000000u, sizeof ram); kz_tex_watch(&w, r, (const uint8_t *)ram, 0x08000000u, sizeof ram);
    assert(w.n == 1u && w.of[0].bytes == 2048u && !kz_tex_watch_changed(&w, (const uint8_t *)ram, 0x08000000u, &one));
    ram[1024] ^= 1u;
    assert(kz_tex_watch_changed(&w, (const uint8_t *)ram, 0x08000000u, &one) == 1u && one == 0x08001000u);
    r[0xa8] = 0x040040u; r[0xa0] = 0x2000u; kz_tex_watch(&w, r, (const uint8_t *)ram, 0x08000000u, sizeof ram); /* video memory: not looked at */
    r[0xa8] = 0x080040u; r[0xa0] = 0x3f00u; kz_tex_watch(&w, r, (const uint8_t *)ram, 0x08000000u, sizeof ram); /* past the end */
    assert(w.n == 1u);
}
/* 2 * alpha of what is there, 1 - 2 * alpha of the source, which is below zero: two passes. */
static void contrast(void) {
    static uint32_t r[256]; static KzPixel p;
    r[0x12] = 0x800102u; r[0x21] = 1u; r[0xdf] = 0x67u; r[0x58] = 155u; r[0x55] = 0x505050u;
    kz_pixel(r, KZ_TRIANGLES, &p);
    assert(p.under && p.twice && p.op == KZ_OP_REVERSE && p.src == KZ_F_ONE && p.dst == KZ_F_ONE && fabsf(p.uniform[2][0] - 55.0f / 310.0f) < 1e-5f);
    r[0x58] = 100u; kz_pixel(r, KZ_TRIANGLES, &p);
    assert(!p.under && p.op == KZ_OP_ADD);
}

int main(int n, char **a) {
    watched(); contrast(); textures(); fast(); sprites(); blends(); places(); parts(); steps(); curves(); lists(); keeps(); keeps_long(); passes(); copies(); side_stencil(); side_format_mismatch(); side_self_read(); side_lower_row(); turns(); blocks();
    for (int i = 1; i < n; ++i) recording(a[i]);
    puts("kzodg renderer host tests pass");
    return 0;
}
