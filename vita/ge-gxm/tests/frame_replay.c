/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs frames recorded by a GE_ORACLE build (F1OR files) through ge-gxm's
 * front end on a PC, one after another as the plugin would, and says what each
 * draws, where, and what the buffer shown then looks like. The rasterizer is
 * rough: it is for finding out what a game does, not for comparing pixels.
 *
 *   frame_replay [-v] [-p DIR] FRAME.bin...
 *
 * -v names every primitive; -p writes each buffer to DIR as a picture. */
#include "ge.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    RAM = 0x08000000, RAM_BYTES = 64 << 20, VRAM = 0x04000000, VRAM_BYTES = 2 << 20, PAGE = 1024,
    /* core/src/ge_capture.rs */
    SYNC_LIST = 0x0bffe000, SYNC_CLUT = 0x0bfff000, SYNC_WORDS = 512, MAX_STEPS = 512,
    START = 1, SAVE = 3, RESTORE = 4, MEMORY = 5, MAX_PAGES = 4096,
    BUFFERS = 32, SIDE = 1024, DEPTHS = 16, READBACK = SIDE*544*4,
};
/* Pages that hold from a later version of memory on: their address and that. */
static struct { uint32_t at; uint8_t bytes[PAGE]; } *later;
static uint8_t *ram, *held, vram[VRAM_BYTES];
static uint32_t sync_list[SYNC_WORDS], sync_clut[SYNC_WORDS], sync_words, clut_words, missing;
static int verbose;

static const uint8_t *guest(uint32_t address, uint32_t bytes) {
    uint32_t at = address & (VRAM_BYTES-1);
    if (address >= VRAM && address < VRAM + 4*VRAM_BYTES) return at + bytes <= VRAM_BYTES ? vram + at : NULL;
    if (address >= SYNC_LIST && address + bytes <= SYNC_LIST + sync_words*4) return (uint8_t *)sync_list + (address - SYNC_LIST);
    if (address >= SYNC_CLUT && address + bytes <= SYNC_CLUT + clut_words*4) return (uint8_t *)sync_clut + (address - SYNC_CLUT);
    if (address < RAM || address + bytes > RAM + RAM_BYTES) { missing = address; return NULL; }
    at = address - RAM;
    for (uint32_t page = at/PAGE; page <= (at + bytes - 1)/PAGE; ++page)
        if (!held[page]) { missing = address; return NULL; }
    return ram + at;
}
/* As on a console, where what is read together lies in one place until the next
 * read: anything ge-gxm keeps using past that shows. */
static const uint8_t *read_guest(void *user, uint32_t address, uint32_t bytes) {
    static uint8_t *passing;
    static uint32_t before;
    (void)user;
    const uint8_t *from = guest(address, bytes);
    if (!from || address < RAM || address%PAGE + bytes <= PAGE) return from;
    if (!passing && !(passing = malloc(RAM_BYTES))) return NULL;
    memset(passing, 0xee, before);
    before = bytes;
    return memcpy(passing, from, bytes);
}
static uint8_t *write_guest(void *user, uint32_t address, uint32_t bytes) {
    (void)user;
    uint32_t at = address & (VRAM_BYTES-1);
    return address >= VRAM && address < VRAM + 4*VRAM_BYTES && at + bytes <= VRAM_BYTES ? vram + at : NULL;
}

/* `fresh`: what this frame drew over without looking at what was there. */
typedef struct { GeSurface is; uint32_t *pixels; uint8_t *fresh; unsigned cleared, first; } Buffer;
static Buffer buffers[BUFFERS];
static struct { uint32_t address; float *values; } depths[BUFFERS];
static struct { unsigned draws, loads, stores, depths, primitives, asides; } count;
/* The memory ge-gxm's surfaces.c has for buffers, in bytes, and what is in it at
 * twice the PSP's resolution: `room` 0 stands for more than enough. */
static uint32_t room, clock_now;
static struct { uint32_t address, stride, bytes, wanted; } deep[DEPTHS];
static GeSurface aside_of;
static uint32_t aside_bytes;
static uint32_t color_bytes(const GeSurface *s) { return (s->stride*s->height*16 + 4095) & ~4095u; }
static uint32_t depth_bytes(const GeSurface *s) {
    uint32_t width = s->stride > s->depth_stride ? s->stride : s->depth_stride, height = s->height > 272 || s->stride < 480 ? s->height : 272;
    return (((2*width + 31) & ~31u)*((2*height + 31) & ~31u)*5 + 4095) & ~4095u;
}
static int fits(uint32_t more) {
    uint32_t sum = more + aside_bytes;
    for (unsigned i = 0; i < BUFFERS; ++i) if (buffers[i].pixels) sum += color_bytes(&buffers[i].is);
    for (unsigned i = 0; i < DEPTHS; ++i) sum += deep[i].bytes;
    return !room || sum <= room;
}
/* As surfaces_reserve does for depth: 0 there or added, 1 no room. */
static int add_depth(const GeSurface *s) {
    if (s->depth == GE_NO_DEPTH) return 0;
    int empty = -1;
    for (int i = 0; i < DEPTHS; ++i) {
        if (deep[i].bytes && deep[i].address == s->depth && deep[i].stride == s->depth_stride) {
            if (deep[i].bytes >= depth_bytes(s)) { deep[i].wanted = ++clock_now; return 0; }
            deep[i].bytes = 0;
        }
        if (!deep[i].bytes && empty < 0) empty = i;
    }
    if (empty < 0 || !fits(depth_bytes(s))) return 1;
    deep[empty].address = s->depth; deep[empty].stride = s->depth_stride; deep[empty].bytes = depth_bytes(s);
    deep[empty].wanted = ++clock_now;
    return 0;
}

static Buffer *find(const GeSurface *s) {
    for (unsigned i = 0; i < BUFFERS; ++i) {
        const GeSurface *is = &buffers[i].is;
        if (buffers[i].pixels && is->address == s->address && is->stride == s->stride && is->format == s->format) return &buffers[i];
    }
    return NULL;
}
static float *depth_behind(const GeSurface *s) {
    for (unsigned i = 0; i < BUFFERS; ++i) {
        if (!depths[i].values) {
            depths[i].address = s->depth;
            depths[i].values = calloc(SIDE*SIDE, sizeof(float));
        }
        if (depths[i].address == s->depth) return depths[i].values;
    }
    return depths[0].values;
}
static int reserve(void *user, const GeSurface *s) {
    (void)user;
    Buffer *b = find(s);
    for (;;) {
        for (unsigned i = 0; i < BUFFERS && !b && fits(color_bytes(s)); ++i) if (!buffers[i].pixels) {
            b = &buffers[i];
            b->pixels = calloc(SIDE*SIDE, 4);
            b->fresh = calloc(SIDE, SIDE);
            b->cleared = b->first = 0;
            b->is = *s;
        }
        if (b && !add_depth(s)) break;
        if (aside_bytes) { aside_bytes = 0; continue; }
        printf("    NO ROOM for %08x, %u a row, %u rows\n", s->address, s->stride, s->height);
        return 1;
    }
    if (verbose) printf("    buffer %08x, %u a row, format %u, %u rows, depth %x\n", s->address, s->stride, s->format, s->height, s->depth);
    b->is = *s;
    return 0;
}
/* As surfaces_forget_depth, and gxm.c, which fills a new depth surface with 0. */
static int forget_depth(void *user, const GeSurface *of) {
    (void)user;
    int oldest = -1;
    for (int i = 0; i < DEPTHS; ++i)
        if (deep[i].bytes && (!of || (deep[i].address == of->depth && deep[i].stride == of->depth_stride))
            && (oldest < 0 || deep[i].wanted < deep[oldest].wanted)) oldest = i;
    if (oldest < 0) return 0;
    printf("    DEPTH %x GIVEN UP for lack of room\n", deep[oldest].address);
    GeSurface gone = {.depth = deep[oldest].address};
    memset(depth_behind(&gone), 0, SIDE*SIDE*sizeof(float));
    deep[oldest].bytes = 0;
    return 1;
}
static int store(void *user, const GeSurface *s, uint32_t row, uint32_t rows, const uint32_t **pixels, uint32_t *pitch) {
    (void)user;
    Buffer *b = find(s);
    if (!b) return -25;
    ++count.stores;
    printf("    WRITTEN BACK %08x, rows %u to %u\n", s->address, row, row + rows);
    *pixels = b->pixels + row*s->stride;
    *pitch = s->stride;
    return 0;
}
static int store_depth(void *user, const GeSurface *s, uint32_t rows, const uint32_t **values, uint32_t *pitch) {
    static uint32_t out[SIDE*SIDE];
    (void)user;
    ++count.depths;
    printf("    DEPTH WRITTEN BACK %x, %u rows\n", s->depth, rows);
    const float *from = depth_behind(s);
    for (uint32_t i = 0; i < SIDE*rows && i < SIDE*SIDE; ++i) out[i] = (uint32_t)(from[i]*65536);
    *values = out;
    *pitch = SIDE;
    return rows < SIDE ? rows : SIDE;
}
static int aside(void *user, const GeSurface *s) {
    (void)user;
    ++count.asides;
    if (aside_bytes && aside_of.stride == s->stride && aside_of.height >= s->height) return 0;
    aside_bytes = 0;
    if (!fits(color_bytes(s))) { printf("    NO ROOM for a copy of %08x\n", s->address); return 1; }
    aside_of = *s;
    aside_bytes = color_bytes(s);
    return 0;
}
static void forget(void *user, const GeSurface *s) {
    (void)user;
    Buffer *b = find(s);
    if (b) { free(b->pixels); free(b->fresh); b->pixels = NULL; }
}

/* Where a frame's pixels go: the draws of one kind together. `why` is what
 * makes ge-gxm's quick mode shade them with its long program (gxm.c
 * quick_texture, quick_state), which costs some twenty times the short one. */
static int costs, exact, quiet;
static const char memory[] = "from memory";
static struct Cost { uint32_t target, source, function, blend; const char *why; unsigned draws, primitives, last; uint64_t pixels; } cost[256];
static const char *long_program(const GeVertex *v, uint32_t count, const GeRaster *r) {
    const float (*p)[4] = r->pixel;
    if (r->shader != 3) return "";
    if (p[5][3] + p[6][3] > 0) return "depth range";
    unsigned textured = p[1][0] >= 0, function = (unsigned)p[1][0], alpha = p[1][1] > 0;
    if (textured) {
        if (p[1][3] > 0) return "coordinates on planes";
        if (p[23][2] > 0) return "mip levels";
        if (r->texture_width < 8) return "narrow texture";
        if (r->source.address && (r->texture_wrap & 0x101) != 0x101)
            for (uint32_t i = 0; i < count; ++i) {
                float s = v[i].u/v[i].q, t = v[i].v/v[i].q;
                if (!(s >= 0 && s <= 1 && t >= 0 && t <= 1)) return "repeated buffer";
            }
        if (function != 0 && function != 3 && (function != 1 || alpha)) return "texture function";
    }
    if (p[16][3] != 0) return "colour test";
    if (p[12][2] >= 0) return "logic operation";
    if (p[13][3] != 255) return "alpha test mask";
    if (p[14][0] > 0 || p[14][1] < 255 || p[14][2] < 0) return "stencil test";
    for (unsigned i = 0; i < 4; ++i) if (p[7][i] != 0 && p[7][i] != 255) return "part of a mask";
    unsigned alpha_used = 0;
    if (p[4][3] > 0) {
        unsigned equation = (unsigned)p[4][2], from = (unsigned)p[4][0], to = (unsigned)p[4][1];
        if (equation > 4) return "absolute difference";
        if (equation < 3) {
            if ((from >= 4 && from < 10) || (to >= 4 && to < 10)) return "blend with the drawn alpha or twice it";
            alpha_used = from == 2 || from == 3 || to == 2 || to == 3;
            unsigned white = p[5][0] == 255 && p[5][1] == 255 && p[5][2] == 255, black = p[5][0] == 0 && p[5][1] == 0 && p[5][2] == 0;
            if (to < 2 && from >= 10 && !white && !black) return "fixed source with source colour";
            if (to >= 10) {
                if (p[6][1] != p[6][0] || p[6][2] != p[6][0]) return "coloured fixed factor";
                if (p[6][0] > 0 && p[6][0] < 255 && alpha_used) return "fixed factor with alpha";
                alpha_used |= p[6][0] > 0 && p[6][0] < 255;
            }
        }
    }
    if (p[7][3] == 0) {
        float op = p[15][0];
        unsigned opaque = p[24][1] > 0 && p[24][0] == 0;
        if (op > 2 || op == 0) return "stencil operation";
        if (alpha_used && (opaque || (op == 2 && p[15][1] != 0))) return "alpha for blending and stencil";
    }
    return "";
}
static struct Cost *counted(const GeVertex *v, uint32_t count, const GeRaster *r) {
    const char *why = r->primitive ? long_program(v, count, r) : memory;
    uint32_t blend = r->blend ? r->equation | 1u << 31 : 0;
    for (unsigned i = 0; i < 256; ++i) {
        struct Cost *c = &cost[i];
        if (!c->draws) *c = (struct Cost){.target = r->target.address, .source = r->source.address, .function = r->texture_func, .blend = blend, .why = why, .last = ~0u};
        else if (c->target != r->target.address || c->source != r->source.address || c->function != r->texture_func || c->blend != blend || c->why != why) continue;
        ++c->draws;
        c->primitives += c->last != r->primitive;
        c->last = r->primitive;
        return c;
    }
    return NULL;
}
static int more_pixels(const void *a, const void *b) {
    const struct Cost *x = a, *y = b;
    return x->pixels < y->pixels ? 1 : x->pixels > y->pixels ? -1 : 0;
}
static void print_costs(void) {
    qsort(cost, 256, sizeof *cost, more_pixels);
    printf("  pixels that pass depth, in thousands (a screen is 131):\n");
    for (unsigned i = 0; i < 256 && i < 30 && cost[i].draws; ++i)
        printf("    %6u into %08x, %u draws of %u primitives, samples %08x, function %x, blend %x%s%s\n", (unsigned)(cost[i].pixels/1000),
            cost[i].target, cost[i].draws, cost[i].primitives, cost[i].source, cost[i].function, cost[i].blend, !*cost[i].why || !strcmp(cost[i].why, memory) ? "" : ", LONG: ", !*cost[i].why || strcmp(cost[i].why, memory) ? cost[i].why : ", from memory");
    memset(cost, 0, sizeof cost);
}

static float clamp(float v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static int channel(uint32_t v, int i) { return v >> 8*i & 255; }
/* A stencil operation on the value a pixel has: keep, zero, replace, invert,
 * one more or one less. */
static float stencil_after(int operation, float kept, float reference, float step) {
    switch (operation) {
        case 1: return 0;
        case 2: return reference;
        case 3: return 255 - kept;
        case 4: return fminf(255, kept + step);
        case 5: return fmaxf(0, kept - step);
        default: return kept;
    }
}
/* Whether a pixel whose centre is on the edge from `a` to `b` is the
 * triangle's: of two that share an edge, one has it. */
static int has_edge(const GeVertex *a, const GeVertex *b, float area) {
    float x = b->x - a->x, y = b->y - a->y;
    if (area < 0) { x = -x; y = -y; }
    return y < 0 || (y == 0 && x > 0);
}
/* A factor of the GE's blending: 0 and 1 take the other colour. */
static float factor(unsigned kind, float other, float source, float drawn, float fixed) {
    source /= 255; drawn /= 255;
    const float all[] = {other/255, 1 - other/255, source, 1 - source, drawn, 1 - drawn, 2*source, 1 - fminf(1, 2*source),
        2*drawn, 1 - fminf(1, 2*drawn), fixed/255};
    return all[kind > 10 ? 10 : kind];
}
static int texel_at(float at, int size, int clamped) {
    int i = (int)floorf(at);
    if (clamped) return i < 0 ? 0 : i >= size ? size-1 : i;
    return (i%size + size)%size;
}
/* Depth from guest memory, for the pixels the triangle covers. */
static int load_depth(const GeRaster *r, const GeVertex *v, const float w[3], float *depth) {
    float u = 0, t = 0;
    for (int i = 0; i < 3; ++i) { u += w[i]*v[i].u; t += w[i]*v[i].v; }
    int x = texel_at(u*r->texture_width, r->texture_width, 1), y = texel_at(t*r->texture_height, r->texture_height, 1);
    *depth = (((const uint32_t *)r->texture)[y*r->texture_width + x] & 0xffff)/65536.0f;
    return 1;
}
static int shade(const GeRaster *r, const Buffer *from, const GeVertex *v, const float w[3], float *depth, uint32_t *pixel, uint8_t *fresh) {
    float z = 0, q = 0, tu = 0, tv = 0, color[4] = {0}, out[4], drawn[4];
    for (int i = 0; i < 3; ++i) {
        z += w[i]*v[i].z; q += w[i]*v[i].q; tu += w[i]*v[i].u; tv += w[i]*v[i].v;
        for (int k = 0; k < 4; ++k) color[k] += w[i]*channel(v[i].rgba, k);
    }
    if (r->depth_test && !r->clear) {
        const int passes[] = {0, 1, z == *depth, z != *depth, z < *depth, z <= *depth, z > *depth, z >= *depth};
        if (!passes[r->depth_func & 7]) return 0;
    }
    if (r->texture || from) {
        /* Of a texture with smaller levels below it, the first. */
        int width = r->texture_width, height = r->texture_levels > 1 ? 1 << ((int)r->pixel[29][0] >> 4 & 15) : (int)r->texture_height;
        /* Of a buffer, the part of the declared texture that it holds. */
        int held = from && r->pixel[23][2] <= 0;
        int x = held ? texel_at(tu/q*width*r->pixel[23][0], width, 1) : texel_at(tu/q*width, width, r->texture_wrap & 1);
        int y = held ? texel_at(tv/q*height*r->pixel[23][1], height, 1) : texel_at(tv/q*height, height, r->texture_wrap >> 8 & 1);
        uint32_t texel = from ? from->pixels[(y + r->source_row)*r->source.stride + x + r->source_column] : ((const uint32_t *)r->texture)[y*width + x];
        int how = r->texture_func & 7, alpha = texel >> 24;
        for (int k = 0; k < 3; ++k) {
            float t = channel(texel, k);
            color[k] = how == 1 ? (t*alpha + color[k]*(255 - alpha))/255 : how == 3 ? t : how == 4 ? color[k] + t : color[k]*t/255;
            color[k] = clamp(color[k]*(r->texture_func & 65536 ? 2 : 1));
        }
        if (r->texture_func >> 8 & 1) color[3] = how == 3 ? alpha : color[3]*alpha/255;
    }
    for (int k = 0; k < 4; ++k) { drawn[k] = channel(*pixel, k); out[k] = color[k]; }
    /* The tests, and the stencil that is the buffer's alpha, as pixel_f.cg
     * has them. 565 keeps no alpha. */
    const float (*p)[4] = r->pixel;
    float kept = r->shader == 3 && r->target.format == 0 ? 0 : drawn[3];
    if (r->shader == 3) {
        float a = (int)color[3] & (int)p[13][3];
        if ((a - p[13][0])*(p[13][1] - a)*p[13][2] < 0) return 0;
        if (p[16][3]) {
            int same = 1;
            for (int k = 0; k < 3; ++k) same &= ((int)color[k] & (int)p[17][k]) == (int)p[16][k];
            if (p[16][3] == 1 || (p[16][3] == 3 && !same) || (p[16][3] == 4 && same)) return 0;
        }
        float t = (int)kept & (int)p[14][3];
        if ((t - p[14][0])*(p[14][1] - t)*p[14][2] < -.01f) {
            uint32_t mask = (uint32_t)p[18][2], to = (uint32_t)stencil_after((int)p[18][0], kept, p[18][1], p[18][3]);
            if (p[18][0] != 0) *pixel = (*pixel & 0xffffff) | ((to & ~mask) | ((uint32_t)drawn[3] & mask)) << 24;
            return 0;
        }
    }
    if (r->blend && !r->clear) for (int k = 0; k < 3; ++k) {
        float a = color[k]*factor(r->equation & 15, drawn[k], color[3], drawn[3], channel(r->fixed_a, k));
        float b = drawn[k]*factor(r->equation >> 4 & 15, color[k], color[3], drawn[3], channel(r->fixed_b, k));
        /* The GE cuts each half off, GXM rounds the sum. */
        if (exact) { a = floorf(a); b = floorf(b); }
        const float mixed[] = {a + b, a - b, b - a, fminf(color[k], drawn[k]), fmaxf(color[k], drawn[k]), fabsf(color[k] - drawn[k])};
        out[k] = clamp(mixed[(r->equation >> 8 & 7) % 6]);
    }
    if (r->depth_write) *depth = z;
    if (r->shader == 3) {
        if (p[15][0] >= 0) out[3] = stencil_after((int)p[15][0], kept, p[15][1], p[15][2]);
        if (r->target.format == 0 && p[24][1] > 0) out[3] = 255;
    } else if (r->shader != 4 && r->primitive && !r->clear && r->stencil[1][1] > 0 && r->write[3] > 0) out[3] = r->stencil[1][0];
    uint32_t value = 0;
    /* pixel[7] is the write mask, in the program that has one. */
    for (int k = 0; k < 4; ++k) value |= (uint32_t)(clamp(r->shader == 3 && r->pixel[7][k] >= 255 ? drawn[k] : out[k]) + 0.5f) << 8*k;
    if (r->clear && !r->color_write) value = *pixel;
    *pixel = value;
    if (r->primitive && (r->clear ? r->color_write : !r->blend) && !(r->shader == 3 && r->pixel[7][0] + r->pixel[7][1] + r->pixel[7][2] > 0)) *fresh = 1;
    return 1;
}
static int draw(void *user, const GeVertex *v, uint32_t vertices, const uint16_t *order, uint32_t ordered, const GeRaster *r) {
    (void)user;
    static uint32_t primitive;
    Buffer *to = find(&r->target), *from = r->source.address ? find(&r->source) : NULL;
    if (!to || (r->source.address && !from)) { printf("    NO BUFFER %08x or %08x\n", r->target.address, r->source.address); return -25; }
    ++count.draws;
    count.loads += !r->primitive;
    if (r->primitive != primitive || !r->primitive) {
        primitive = r->primitive;
        ++count.primitives;
        if (verbose || !r->primitive) {
            float low[2] = {1e9f, 1e9f}, high[2] = {-1e9f, -1e9f};
            for (uint32_t i = 0; i < vertices; ++i) {
                low[0] = fminf(low[0], v[i].x); high[0] = fmaxf(high[0], v[i].x);
                low[1] = fminf(low[1], v[i].y); high[1] = fmaxf(high[1], v[i].y);
            }
            uint64_t sum = 0, texels = (uint64_t)r->texture_width*r->texture_height;
            for (uint64_t i = 0; r->texture && i < texels; ++i) for (int k = 0; k < 3; ++k) sum += channel(((const uint32_t *)r->texture)[i], k);
            printf("    %s %08x: from %.1f,%.1f to %.1f,%.1f, colour %08x", r->primitive ? "draw" : "FROM MEMORY", r->target.address,
                low[0], low[1], high[0], high[1], v[0].rgba);
            if (from) printf(", samples buffer %08x at %u,%u %ux%u", r->source.address, r->source_column, r->source_row, r->texture_width, r->texture_height);
            else if (r->texture) printf(", texture %ux%u of brightness %u", r->texture_width, r->texture_height, (unsigned)(sum/(3*texels)));
            printf(", function %x, blend %u %x %x %x, depth %u/%u/%u, clear %u, shader %u, mask %g %g %g %g, alpha test %g %g %g, scissor %u,%u-%u,%u\n",
                r->texture_func, r->blend, r->equation, r->fixed_a, r->fixed_b, r->depth_test, r->depth_func, r->depth_write, r->clear, r->shader,
                r->pixel[7][0], r->pixel[7][1], r->pixel[7][2], r->pixel[7][3], r->pixel[13][0], r->pixel[13][1], r->pixel[13][2],
                r->scissor[0], r->scissor[1], r->scissor[2], r->scissor[3]);
        }
    }
    if (r->primitive && !to->first) to->first = count.primitives;
    if (r->clear && r->color_write && !to->cleared) to->cleared = count.primitives;
    float *depth = depth_behind(&r->target);
    struct Cost *kind = costs ? counted(v, vertices, r) : NULL;
    unsigned pixels = 0;
    const GeVertex *all = v;
    for (uint32_t t = 0; t + 3 <= (order ? ordered : vertices); t += 3) {
        const GeVertex corners[3] = {all[order ? order[t] : t], all[order ? order[t+1] : t+1], all[order ? order[t+2] : t+2]};
        v = corners;
        float area = (v[1].x - v[0].x)*(v[2].y - v[0].y) - (v[1].y - v[0].y)*(v[2].x - v[0].x);
        if (area == 0) continue;
        int left = fmaxf(r->scissor[0], floorf(fminf(v[0].x, fminf(v[1].x, v[2].x)))), right = fminf(r->scissor[2], ceilf(fmaxf(v[0].x, fmaxf(v[1].x, v[2].x))));
        int top = fmaxf(r->scissor[1], floorf(fminf(v[0].y, fminf(v[1].y, v[2].y)))), bottom = fminf(r->scissor[3], ceilf(fmaxf(v[0].y, fmaxf(v[1].y, v[2].y))));
        if (right >= (int)r->target.stride) right = r->target.stride-1;
        for (int y = top; y <= bottom && y < SIDE; ++y) for (int x = left; x <= right; ++x) {
            float at[2] = {x + 0.5f, y + 0.5f}, w[3];
            w[0] = ((v[1].x - at[0])*(v[2].y - at[1]) - (v[1].y - at[1])*(v[2].x - at[0]))/area;
            w[1] = ((v[2].x - at[0])*(v[0].y - at[1]) - (v[2].y - at[1])*(v[0].x - at[0]))/area;
            w[2] = 1 - w[0] - w[1];
            if ((w[0] == 0 && !has_edge(&v[1], &v[2], area)) || (w[1] == 0 && !has_edge(&v[2], &v[0], area)) || (w[2] == 0 && !has_edge(&v[0], &v[1], area))) continue;
            if (w[0] >= 0 && w[1] >= 0 && w[2] >= 0) pixels += r->shader == 4 ? load_depth(r, v, w, depth + y*SIDE + x) : shade(r, from, v, w, depth + y*SIDE + x, to->pixels + y*r->target.stride + x, to->fresh + y*r->target.stride + x);
        }
    }
    if (kind) kind->pixels += pixels;
    return 0;
}

static void sketch(const Buffer *b, const char *of) {
    static const char ink[] = " .:-=+*#%@";
    printf("  %s %08x:\n", of, b->is.address);
    for (unsigned y = 0; y < 17; ++y) {
        char line[61] = {0};
        for (unsigned x = 0; x < 60; ++x) {
            unsigned sum = 0;
            for (unsigned i = 0; i < 128; ++i) {
                uint32_t p = b->pixels[(y*16 + i/8)*b->is.stride + (x*8 + i%8)%b->is.stride];
                sum += channel(p, 0) + channel(p, 1) + channel(p, 2);
            }
            /* Dark pictures matter here: black is black alone. */
            float bright = sum/(128*3*255.0f);
            line[x] = ink[sum ? 1 + (int)(sqrtf(bright)*8.99f) : 0];
        }
        printf("  |%s|\n", line);
    }
}
static void picture(const Buffer *b, const char *directory, unsigned number) {
    char path[512];
    snprintf(path, sizeof path, "%s/%02u-%08x.ppm", directory, number, b->is.address);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    unsigned width = b->is.stride < 480 ? b->is.stride : 480, height = b->is.height < 272 ? b->is.height : 272;
    fprintf(f, "P6\n%u %u\n255\n", width, height);
    for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) fwrite(&b->pixels[y*b->is.stride + x], 1, 3, f);
    fclose(f);
}

static uint32_t word(FILE *f) {
    uint32_t v;
    if (fread(&v, 4, 1, f) != 1) { fprintf(stderr, "file too short\n"); exit(2); }
    return v;
}
static uint32_t words(FILE *f, uint32_t *out) {
    uint32_t n = word(f);
    if (n > SYNC_WORDS) { fprintf(stderr, "bad file\n"); exit(2); }
    for (uint32_t i = 0; i < n; ++i) out[i] = word(f);
    return n;
}
static void replay(Ge *ge, const char *path, const char *directory, unsigned number) {
    static const GeBuffers calls = {.reserve = reserve, .store = store, .forget = forget, .depth = store_depth, .aside = aside, .forget_depth = forget_depth};
    uint32_t steps[MAX_STEPS+1][3] = {{START, SYNC_LIST, 0}};
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    if (word(f) != 0x524f3146) { fprintf(stderr, "%s: not a recorded frame\n", path); exit(2); }
    uint32_t shown = word(f), n = word(f);
    if (n > MAX_STEPS) { fprintf(stderr, "bad file\n"); exit(2); }
    for (uint32_t i = 1; i <= n; ++i) for (int k = 0; k < 3; ++k) steps[i][k] = word(f);
    sync_words = words(f, sync_list);
    clut_words = words(f, sync_clut);
    uint32_t pages = word(f), first = 0, last = 0, laters = 0;
    memset(held, 0, RAM_BYTES/PAGE);
    printf("%s: shows %08x, %u steps, %u pages, of video memory", path, shown, n, pages);
    for (uint32_t i = 0; i < pages; ++i) {
        uint32_t at = word(f);
        if (at%PAGE) {
            if (laters == MAX_PAGES || at < RAM || at - RAM >= RAM_BYTES || fread(later[laters].bytes, PAGE, 1, f) != 1) { fprintf(stderr, "bad file\n"); exit(2); }
            later[laters++].at = at;
            continue;
        }
        uint8_t *to = at >= RAM && at - RAM < RAM_BYTES ? ram + (at - RAM) : write_guest(NULL, at, PAGE);
        if (!to || fread(to, PAGE, 1, f) != 1) { fprintf(stderr, "bad file\n"); exit(2); }
        if (at >= RAM) { held[(at - RAM)/PAGE] = 1; continue; }
        if (at != last) { if (last) printf(" %08x-%08x", first, last); first = at; }
        last = at + PAGE;
    }
    printf(last ? " %08x-%08x\n" : " none\n", first, last);
    /* A list the frame before ended in goes on in this one: 1 starts a list,
     * the others are steps between. */
    printf("  steps:");
    for (uint32_t i = 0; i <= n; ++i) if (steps[i][0] != MEMORY) printf(" %u", steps[i][0]);
    printf("\n");
    fclose(f);

    memset(&count, 0, sizeof count);
    for (unsigned i = 0; i < BUFFERS; ++i) if (buffers[i].pixels) {
        memset(buffers[i].fresh, 0, SIDE*SIDE);
        buffers[i].cleared = buffers[i].first = 0;
    }
    int rc = 0, open = 0;
    for (uint32_t i = 0; i <= n && rc >= 0; ++i) {
        if (steps[i][0] == SAVE) { rc = ge_save_state(ge, steps[i][1]); continue; }
        if (steps[i][0] == RESTORE) { rc = ge_restore_state(ge, steps[i][1]); continue; }
        if (steps[i][0] == MEMORY) {
            for (uint32_t k = 0; k < laters; ++k) if (later[k].at%PAGE == steps[i][1]) memcpy(ram + (later[k].at - RAM)/PAGE*PAGE, later[k].bytes, PAGE);
            if (verbose) printf("  step %u, memory changes, version %u\n", i, steps[i][1]);
            continue;
        }
        if (steps[i][0] == START) rc = ge_start(ge, steps[i][1]);
        else if (open) rc = 0;
        else continue;
        if (!rc) do rc = ge_run_buffers(ge, steps[i][2], 1u << 20, read_guest, write_guest, &calls, draw, NULL); while (rc == 2 || rc == 3);
        open = rc == 1;
        if (verbose || rc < 0) printf("  step %u, kind %u, list %08x to %08x: %d\n", i, steps[i][0], steps[i][1], steps[i][2], rc);
    }
    if (rc < 0) printf("  FAILED: rc %d, fault %08x, stage %u, not captured %08x\n", rc, ge_fault(ge), ge_stage(ge), missing);
    if (open) (void)ge_run(ge, 0, 1, read_guest, draw, NULL);
    printf("  %u primitives, %u draws (%u from memory), written back %u times, depth %u times, %u into their own source\n",
        count.primitives, count.draws, count.loads, count.stores, count.depths, count.asides);
    if (rc >= 0 && shown) {
        printf("  shown:\n");
        rc = ge_show(ge, shown, 512, 3, read_guest, write_guest, &calls, draw, NULL);
        if (rc) printf("  CANNOT BE SHOWN: %d\n", rc);
    }
    for (unsigned i = 0; i < BUFFERS; ++i) if (buffers[i].pixels) {
        const Buffer *b = &buffers[i];
        unsigned width = b->is.stride < 480 ? b->is.stride : 480, height = b->is.height < 272 ? b->is.height : 272;
        uint64_t sum = 0;
        unsigned old = 0;
        for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) old += !b->fresh[y*b->is.stride + x];
        for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) for (int k = 0; k < 3; ++k) sum += channel(b->pixels[y*b->is.stride + x], k);
        printf("  %08x, %u a row, format %u, %u rows: mean %.1f, %.1f%% drawn over what was there before, first drawn into by primitive %u, cleared by %u\n",
            b->is.address, b->is.stride, b->is.format, b->is.height, sum/(3.0*width*height), 100.0*old/(width*height), b->first, b->cleared);
        if (!quiet) sketch(&buffers[i], (buffers[i].is.address ^ shown) & (VRAM_BYTES-1) ? "buffer" : "SCREEN");
        if (directory) picture(&buffers[i], directory, number);
    }
    if (costs) print_costs();
    if (rc < 0) ge_reset(ge);
}

int main(int argc, char **argv) {
    const char *directory = NULL;
    uint32_t mib = 16;
    unsigned times = 1;
    int at = 1;
    for (; at < argc && argv[at][0] == '-'; ++at) {
        if (!strcmp(argv[at], "-v")) verbose = 1;
        else if (!strcmp(argv[at], "-c")) costs = 1;
        else if (!strcmp(argv[at], "-e")) exact = 1;
        else if (!strcmp(argv[at], "-q")) quiet = 1;
        else if (!strcmp(argv[at], "-n") && at + 1 < argc) times = strtoul(argv[++at], NULL, 10);
        else if (!strcmp(argv[at], "-p") && at + 1 < argc) directory = argv[++at];
        else if (!strcmp(argv[at], "-m") && at + 1 < argc) mib = strtoul(argv[++at], NULL, 10);
        else at = argc;
    }
    room = mib > 2 ? (mib << 20) - READBACK : 0;
    if (at >= argc) { fprintf(stderr, "usage: frame_replay [-v] [-q] [-c] [-e] [-n TIMES] [-p DIR] [-m MIB] FRAME.bin...\n"); return 2; }
    ram = calloc(1, RAM_BYTES);
    held = calloc(1, RAM_BYTES/PAGE);
    later = calloc(MAX_PAGES, sizeof *later);
    Ge *ge = ge_create();
    assert(ram && held && later && ge);
    /* As the plugin draws; -e is the exact mode. */
    ge_quick(ge, !exact);
    for (unsigned number = 0; at < argc; ++at) for (unsigned i = 0; i < times; ++i, ++number) replay(ge, argv[at], directory, number);
    ge_destroy(ge);
    free(later);
    free(held);
    free(ram);
    return 0;
}
