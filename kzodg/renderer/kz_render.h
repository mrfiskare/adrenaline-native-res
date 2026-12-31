/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The renderer's second half: tells GXM to draw kz_group.h's groups. */
#ifndef KZODG_RENDER_H
#define KZODG_RENDER_H

#include "kz_state.h"
#include <psp2/gxm.h>

enum { KZ_W = 960, KZ_H = 544, KZ_PITCH = 960, KZ_VRAM = 2 * 1024 * 1024, KZ_RAM_BASE = 0x08000000 };

/* Bytes a recording puts into video memory before a place in the list. */
typedef struct { uint32_t at, to, size, pitch, rows, from; } KzWrite;

typedef struct {
    uint8_t *ram; uint32_t ram_bytes;       /* the PSP's memory from KZ_RAM_BASE, mapped for the GPU */
    uint8_t *vram;                          /* 2 MiB, for the CPU only */
    const KzWrite *writes; uint32_t write_count;
    const uint8_t *blobs; uint32_t blob_bytes;
    int live;                     /* the PSP draws along: its video memory is only read, and holds the frame's end */
    uint8_t *gather; uint32_t gather_bytes; /* with `live`: for the CPU, a texture and what else one draw reads */
} KzMemory;

enum { KZ_SCENES = 24 };
typedef struct {
    uint32_t draws, vertex_programs, fragment_programs, textures, uniform_bytes, states, scissors, streams;
    uint32_t looked_up, converted, converted_bytes, hashed_bytes, copied_bytes, palettes, remembered;
    uint32_t most[4];                       /* the biggest texture made: address, size, plain | fresh | levels | format | swizzled | width in memory, bytes */
    uint32_t us_texture, us_vertex, us_pixel, us_draw, us_replay; /* replay: copies the PSP's own chip makes in a game */         /* only with KzTarget.timed */
    uint32_t own_pictures;                  /* scenes more, for a picture that is its own texture */
    uint32_t missing, skipped;              /* KZ_MISS_*, groups not drawn */
    uint32_t no_vertices, no_texture, no_corners; /* why */
    uint32_t passes;                        /* scenes for pictures beside the main one */
    uint32_t scenes; uint8_t scene_is[KZ_SCENES]; uint32_t gave[KZ_SCENES]; /* when each was given to the GPU, us */ /* all of them; each 0 for the main picture, or 1 + the pass it ended with */
    uint32_t alphas;                        /* values the main picture's stored alpha was written with, one draw each */
    uint32_t mains, deep;                   /* scenes that go on with the main one or begin it after others, and those that load its depth */
    uint32_t gathered, tex[4];              /* what was put together from several copies, and the last such: address, size, format and width, bytes */
} KzCounts;

/* Where a frame's pictures beside the main one go (kz_pass.h), at the PSP's size. */
typedef struct { SceGxmRenderTarget *rt; SceGxmColorSurface surface[KZ_CANVASES]; SceGxmDepthStencilSurface depth; uint8_t *pixels[KZ_CANVASES];
    SceGxmDepthStencilSurface stencil; /* the main picture's stencil without its depth, in the same memory */
} KzCanvases;
/* `color`: KZ_CANVASES of KZ_CANVAS_W * KZ_CANVAS_H * 4 bytes, `depth`: KZ_CANVAS_W * 288 * 4. */
int kz_canvases_open(KzCanvases *c, uint8_t *color, uint8_t *depth);

typedef struct {
    SceGxmContext *ctx;
    SceGxmRenderTarget *rt;
    const SceGxmColorSurface *color;
    const SceGxmColorSurface *other;        /* for pictures that are their own texture: another like it, or NULL */
    const uint32_t *pixels, *other_pixels;  /* of the two */
    const SceGxmDepthStencilSurface *depth;
    uint8_t *uniforms; uint32_t uniform_bytes; /* the GPU's, for this picture alone */
    int check;                              /* 0: kept textures are trusted, 1: read a sixteenth, 2: read all */
    int timed;
    int fill; uint32_t fill_color;           /* starts from this color, for a list that relies on what the buffer held */
    const uint32_t *before;                  /* or from this picture, the one the buffer held: `pixels`, `other_pixels` or another; NULL: unknown */
    const SceGxmNotification *vertex_note, *fragment_note;
    const KzCanvases *canvases;             /* or NULL, for groups without a plan */
    volatile uint32_t *scene_note; uint32_t *scene_value; /* or NULL: counted up when the GPU ends a scene that isn't the last */
} KzTarget;

/* `texels`: memory of the GPU's that converted textures are kept in. */
#ifdef KZ_LIVE_LIBC /* for a test app alone: what does the GPU's time go into? */
enum { KZ_TRY_ROWS = 1 /* textures in rows */, KZ_TRY_SMALL = 2 /* every texture is one of 8x8 */, KZ_TRY_NO_FOG = 4, KZ_TRY_NO_BLENDED = 8, KZ_TRY_NO_OPAQUE = 16, KZ_TRY_NO_PIXELS = 32 /* cut to one tile: the vertices alone */,
    KZ_TRY_POINT = 64, KZ_TRY_NOTHING = 128 /* the scenes alone */, KZ_TRY_NO_TEXTURE = 256,
    KZ_TRY_STENCIL = 512 /* the stencil alone is kept between scenes where that would do */ };
extern uint32_t kz_try;
#define KZ_TRYING(what) (kz_try & (what))
#else
#define KZ_TRYING(what) 0
#endif
int kz_render_open(SceGxmShaderPatcher *patcher, uint8_t *texels, uint32_t texel_bytes);
void kz_render_close(void);                 /* only once the GPU is done and the context is new */
void kz_render_forget(void);                /* drops the kept textures */
uint32_t kz_render_texel_bytes(void);
/* Where the last scene got to, for a watchdog: the group, and 1 its state, 2 its texture, 3 its draw, 4 the scene's end; 0: done. */
extern volatile uint32_t kz_render_at[2];
/* The time `n` draws of nothing take to issue, in a scene of their own; `kind`: see there. */
int kz_render_draw_cost(const KzTarget *to, uint32_t kind, uint32_t n, uint32_t *us);
/* One scene. The list's transfers and `mem->writes` are applied to mem->vram on the way. */
int kz_render_scene(const KzTarget *to, const KzMemory *mem, const KzOut *out, const KzStats *stats, KzCounts *counts);

#endif
