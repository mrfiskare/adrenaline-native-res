/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NATIVERES_GE_FRAME_H
#define NATIVERES_GE_FRAME_H

#include "ge_gxm.h"

enum {
    NATIVERES_GE_STEP_START = 1,
    NATIVERES_GE_STEP_RESUME = 2,
};

typedef struct {
    uint32_t kind;
    uint32_t pc;
    uint32_t stall;
} NativeresGeStep;

/* Submits an ordered sequence of display-list start and stall-resume steps
 * for one sealed frame to ge-gxm.
 *
 * When reset_first is nonzero, drops cached surfaces and resets GE state
 * before beginning the frame. When sync_pc is nonzero, runs that state-sync
 * prefix list to completion (stall=0) before the frame's own steps.
 *
 * The memory map is a private immutable snapshot; neither callback may alias
 * live PSPemu RAM or VRAM. Call between scenes, serialized with other uses of
 * the same context and notification slot. The caller owns Ge, GeGxm and their
 * GPU allocations. Returns 0 with synchronous 960x544 readback valid until
 * the next ge-gxm call; any other result means present Sony's framebuffer. */
int nativeres_ge_submit(GeGxm *backend, Ge *ge, const NativeresGeStep *steps, uint32_t count,
    int reset_first, uint32_t sync_pc, GeRead read, GeWrite write, void *memory,
    const uint32_t **pixels, uint32_t *pitch);

/* Bounded, self-contained replay from GE reset (stall=0 lists only).
 * Delegates to nativeres_ge_submit with reset_first=1 and sync_pc=0. */
int nativeres_ge_frame(GeGxm *backend, Ge *ge, const uint32_t *pcs, uint32_t count,
    GeRead read, GeWrite write, void *memory, const uint32_t **pixels, uint32_t *pitch);

#endif
