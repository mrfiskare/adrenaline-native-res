/* SPDX-License-Identifier: GPL-3.0-or-later */
/* KZODG with a running game: takes what the game tells the GE, makes groups of it on
 * two cores and draws the newest finished frame. vita/src/kzodg.rs calls it. Three
 * callers, each always the same thread: "list", "draw", and anyone for the numbers. */
#ifndef KZODG_LIVE_H
#define KZODG_LIVE_H
#include <psp2/gxm.h>
#include <stdint.h>

typedef struct {
    uint8_t *ram; uint32_t ram_bytes;   /* the PSP's from 0x08000000 on, mapped for the GPU */
    uint8_t *vram;                      /* the PSP plugin's copy of video memory, 2 MiB */
    uint8_t *surfaces, *slots;          /* mapped for the GPU, kz_live_bytes() each */
    uint8_t *cached;                    /* for the CPU alone */
    volatile uint32_t *notify;          /* two notification words */
    int (*vram_ready)(uint32_t address); /* "list": whether that copy holds the KiB at `address`; asks for it if not. NULL: it always does */
    uint8_t *fast;                      /* KZ_FAST bytes of the Vita's video memory for the main picture's depth, which is stored and loaded
                                         * there in half the time; NULL: it lies in `surfaces` */
} KzLiveMemory;
enum { KZ_FAST = 960 * 544 * 4 };
enum { KZ_AFTER = 16 };
typedef struct {
    uint32_t frames, dropped, no_picture, overflowed, drawn, failed, last_error, bad_lists; /* since the start */
    uint32_t words, groups, draws, skipped, missing, indices, pool, corners, uniforms;    /* of the last one */
    uint32_t us_walk, us_group, us_cull, us_issue;
    uint32_t us_age;                    /* from the game's flip until the picture was given to the GPU */
    uint32_t kept, sources, lost, full, saves, restores, unsaved; /* of the last one: bytes taken, runs drawn from a copy's source, reads of nothing, runs without room; since the start: contexts */
    uint32_t no_vertices, no_texture, no_corners, gathered, forgot, tex[4]; /* `forgot`: how often the store for textures was emptied; why draws were left out; textures put together from several copies, and the last one: address, size, format and width, bytes */
    uint32_t mains, deep, us_gpu, behind; /* scenes of the main picture, those that load its depth; the GPU's time for a picture; since the start: display turns without a new picture because the GPU was not done */
    uint32_t scenes, alphas, scene_us[24]; uint8_t scene_is[24]; /* of a picture every few seconds: the GPU's time for each scene, the first from when it was begun to be given; kz_render.h */
    uint32_t passes, texels;            /* pictures drawn beside the last one, bytes of textures kept */
    uint32_t alive;                     /* 100 * the drawing's place + the group */
    int32_t group_thread, cull_thread;  /* for their CPU time */
    uint32_t rewritten;                 /* since the start: vertices or indices left in their place that were others by the end of the frame */
    uint32_t us_plan, scanned, looked, known, near; /* of the last one: planning, and kz_cull.h: meshes read anew, triangles looked at, groups their box was enough for */
    uint32_t why[10];                   /* bytes of `kept` by reason, and the GE's copies, kz_keep.h */
    uint32_t made, made_bytes, palettes, read_bytes, most[4]; /* of the last one: textures made and what was read of others to see whether they are still the same; kz_render.h */
    uint32_t watched, after[KZ_AFTER][12]; /* pictures drawn after a pause since the start, and the last of them: ms since the flip before, us from its list
                                         * until its flip, from there until it was given to the GPU, us_issue, draws, textures made, looked at, changed since, one
                                         * of those, the buffer, the picture's number,  1: it was shown, 2: its list doesn't clear, 4: over its own last one */
} KzLiveNumbers;

void kz_live_bytes(uint32_t *surfaces, uint32_t *slots, uint32_t *cached);
int kz_live_open(const KzLiveMemory *m);           /* starts the two threads */

/* "list" */
void kz_live_reset(void);                          /* another game, or a state was loaded */
void kz_live_state(const uint32_t *words);         /* what the GE itself holds: core's event_ring.rs, GE_STATE_* */
void kz_live_enqueue(uint32_t address, uint32_t stall, int32_t id, int head, uint32_t context);
void kz_live_save(uint32_t context);               /* sceGeSaveContext and sceGeRestoreContext */
void kz_live_restore(uint32_t context);
void kz_live_stall(int32_t id, uint32_t stall);
void kz_live_called(uint32_t address, const uint32_t words[3]);
void kz_live_flip(uint32_t address);               /* the frame that is shown now is complete */
void kz_live_vram(uint32_t used[64]);              /* the KiB of video memory frames have read since the last call */

/* "draw". 1: `pixels` is a new picture, 960x544, 960 wide in memory; 0: nothing new, the last one stays;
 * 2: this frame is not one for us, show the PSP's; below 0: an error, the last one stays. */
int kz_live_draw_open(SceGxmShaderPatcher *patcher);
int kz_live_draw(SceGxmContext *ctx, const void **pixels, uint32_t *number);

void kz_live_numbers(KzLiveNumbers *n);
/* Where the time goes (kz_phase.h). One thread looks, about once a millisecond, and asks for what it has seen. */
void kz_live_phase(uint32_t n);                     /* "list": 1 between two calls, 0 while it waits */
void kz_live_look(void);
void kz_live_looked(uint32_t to[4][10]);
void kz_live_dump(const char *path);                /* the next whole frame, its memory and its groups go to this file, once */
#endif
