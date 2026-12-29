/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NATIVERES_GE_FRAME_H
#define NATIVERES_GE_FRAME_H

#include "ge_gxm.h"

enum {
    NATIVERES_GE_STEP_START = 1,
    NATIVERES_GE_STEP_RESUME = 2,
    /* The GE state put aside in slot `pc`, and back (ge_save_state). */
    NATIVERES_GE_STEP_SAVE = 3,
    NATIVERES_GE_STEP_RESTORE = 4,
    /* From here on the game's memory is as in version `pc` of the frame's copy;
     * `stall` isn't 0 if textures changed. */
    NATIVERES_GE_STEP_MEMORY = 5,
};

typedef struct {
    uint32_t kind;
    uint32_t pc;
    uint32_t stall;
} NativeresGeStep;

/* Where a submission failed. */
enum {
    NATIVERES_GE_AT_NOTHING = 0,
    NATIVERES_GE_AT_BEGIN = 1,
    NATIVERES_GE_AT_STATE_SYNC = 2,
    NATIVERES_GE_AT_STEP = 3,
    NATIVERES_GE_AT_END = 4,
    NATIVERES_GE_AT_SURFACE = 5,
    NATIVERES_GE_AT_SHOW = 6,
};

/* The last submission's failure, read before the GE state was reset:
 * where, the step if AT_STEP, and ge_fault and ge_stage. */
typedef struct {
    uint32_t at;
    uint32_t step;
    uint32_t fault;
    uint32_t stage;
} NativeresGeFailure;
const NativeresGeFailure *nativeres_ge_failure(void);

/* The version of memory a read is for: `pc` of the last STEP_MEMORY before it,
 * 0 before the first. */
uint32_t nativeres_ge_memory_version(void);

/* What the next submission's thread that makes the draws reads the frame's
 * memory with while it has none (ge_gxm_ahead): as it was before any
 * NATIVERES_GE_STEP_MEMORY. NULL for nothing. Until that submission returns. */
void nativeres_ge_read_ahead(GeRead read, void *memory);

/* Submits an ordered sequence of display-list start and stall-resume steps
 * for one sealed frame to ge-gxm (synchronous readback path).
 *
 * When reset_first is nonzero, drops cached surfaces and resets GE state
 * before beginning the frame. When sync_pc is nonzero, runs that state-sync
 * prefix list to completion (stall=0) before the frame's own steps.
 *
 * Returns 0 with synchronous 960x544 readback valid until the next ge-gxm call;
 * any other result means present Sony's framebuffer. */
int nativeres_ge_submit(GeGxm *backend, Ge *ge, const NativeresGeStep *steps, uint32_t count,
    int reset_first, uint32_t sync_pc, GeRead read, GeWrite write, void *memory,
    const uint32_t **pixels, uint32_t *pitch);

/* The frame is drawn, and what the next ones build on is right, but the screen
 * it was for is none: switched off, or not in video memory. */
enum { NATIVERES_GE_NOT_SHOWN = 1 };

/* Submits one sealed frame for direct GPU presentation with nonblocking
 * fragment notification (no readback pass, no TransferCopy, no CPU wait).
 *
 * Returns 0, NATIVERES_GE_NOT_SHOWN, or the error of a frame that was given
 * up. On return 0, `*surface` points to the GPU-mapped linear A8B8G8R8 surface
 * backing `display_address`, which holds what the PSP's screen would show
 * (`display_stride` and `display_format` as in sceDisplaySetFrameBuf), with dimensions
 * `*width` x `*height` and row pitch `*stride` (pixels), and `*fence_out`
 * receives the GXM completion fence sequence. Callers must enforce bounded
 * in-flight depth via ge_gxm_wait_fence/ge_gxm_fence_done on the shared GXM
 * context so scanout and surface memory remain strictly FIFO-ordered. */
int nativeres_ge_submit_present(GeGxm *backend, Ge *ge, const NativeresGeStep *steps, uint32_t count,
    int reset_first, uint32_t sync_pc, uint32_t display_address,
    uint32_t display_stride, uint32_t display_format, GeRead read, GeWrite write, void *memory,
    const void **surface, uint32_t *width, uint32_t *height, uint32_t *stride, uint32_t *fence_out);

/* Bounded, self-contained replay from GE reset (stall=0 lists only).
 * Delegates to nativeres_ge_submit with reset_first=1 and sync_pc=0. */
int nativeres_ge_frame(GeGxm *backend, Ge *ge, const uint32_t *pcs, uint32_t count,
    GeRead read, GeWrite write, void *memory, const uint32_t **pixels, uint32_t *pitch);

#endif
