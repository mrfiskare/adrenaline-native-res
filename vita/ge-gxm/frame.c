/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "frame.h"
#include <stddef.h>

enum { MAX_SUBMIT_STEPS = 512, MAX_RUN_ITERATIONS = 64 };

static NativeresGeFailure failure;
/* Which version of the frame's memory the steps are at. */
static uint32_t memory_version;

const NativeresGeFailure *nativeres_ge_failure(void) { return &failure; }

uint32_t nativeres_ge_memory_version(void) { return memory_version; }

static struct { GeRead read; void *memory; } ahead;
void nativeres_ge_read_ahead(GeRead read, void *memory) {
    ahead.read = read;
    ahead.memory = memory;
}

/* Leaves nothing of a failed frame; notes first what the reset clears. */
static void drop_frame(GeGxm *backend, Ge *ge) {
    failure.fault = ge_fault(ge);
    failure.stage = ge_stage(ge);
    ge_gxm_forget(backend);
    ge_reset(ge);
}

static int run_to_target(GeGxm *backend, Ge *ge, uint32_t stall,
    GeRead read, GeWrite write, void *memory, int *still_active) {
    int rc = 0;
    for (unsigned i = 0; i < MAX_RUN_ITERATIONS; ++i) {
        rc = ge_gxm_run_memory(backend, ge, stall, 1u << 16, read, write, memory);
        if (rc != 2 && rc != 3) {
            break;
        }
    }
    if (rc == 0) {
        *still_active = 0;
        return 0;
    }
    if (stall != 0 && rc == 1) {
        *still_active = 1;
        return 0;
    }
    *still_active = 0;
    return rc ? rc : -1;
}

static const uint8_t *read_nothing(void *memory, uint32_t address, uint32_t bytes) {
    (void)memory; (void)address; (void)bytes;
    return NULL;
}

static int draw_nothing(void *memory, const GeVertex *vertices, uint32_t count,
    const uint16_t *indices, uint32_t index_count, const GeRaster *raster) {
    (void)memory; (void)vertices; (void)count; (void)indices; (void)index_count; (void)raster;
    return 0;
}

static int run_steps(GeGxm *backend, Ge *ge, const NativeresGeStep *steps, uint32_t count,
    int reset_first, uint32_t sync_pc, GeRead read, GeWrite write, void *memory) {
    if (reset_first) {
        ge_gxm_forget(backend);
        ge_reset(ge);
    }
    /* The frame's memory is a copy that only its lists change. */
    static uint32_t name;
    if (!++name) name = 1;
    ge_memory(ge, name);
    memory_version = 0;
    int list_active = 0;
    failure = (NativeresGeFailure){.at = NATIVERES_GE_AT_BEGIN};
    int rc = ge_gxm_begin(backend, 2);
    /* Every way out of a submission ends the frame, and this with it. */
    if (!rc && ahead.read) ge_gxm_ahead(backend, ge, ahead.read, ahead.memory);
    ahead.read = NULL;
    if (!rc && sync_pc != 0) {
        failure.at = NATIVERES_GE_AT_STATE_SYNC;
        rc = ge_start(ge, sync_pc);
        if (!rc) rc = run_to_target(backend, ge, 0, read, write, memory, &list_active);
    }
    for (uint32_t i = 0; !rc && i < count; ++i) {
        failure.at = NATIVERES_GE_AT_STEP;
        failure.step = i;
        if (steps[i].kind == NATIVERES_GE_STEP_START) {
            if (!steps[i].pc) {
                rc = -1;
                break;
            }
            rc = ge_start(ge, steps[i].pc);
            if (!rc) rc = run_to_target(backend, ge, steps[i].stall, read, write, memory, &list_active);
        } else if (steps[i].kind == NATIVERES_GE_STEP_RESUME) {
            if (!list_active) {
                continue;
            }
            rc = run_to_target(backend, ge, steps[i].stall, read, write, memory, &list_active);
        } else if (steps[i].kind == NATIVERES_GE_STEP_SAVE) {
            rc = ge_save_state(ge, steps[i].pc);
        } else if (steps[i].kind == NATIVERES_GE_STEP_RESTORE) {
            rc = ge_restore_state(ge, steps[i].pc);
        } else if (steps[i].kind == NATIVERES_GE_STEP_MEMORY) {
            memory_version = steps[i].pc;
            if (steps[i].stall) {
                /* Textures among it: those kept need another look. */
                if (!++name) name = 1;
                ge_memory(ge, name);
            } else {
                /* Models that are kept by their place need another look. */
                ge_memory_changed(ge);
            }
        } else {
            rc = -1;
        }
    }
    if (!rc && list_active) {
        /* The frame ended inside a list; the next one starts the rest of it
         * anew. ge_start refuses while a list is open, and a failed run ends
         * it, leaving the registers as they are. */
        (void)ge_run(ge, 0, 1, read_nothing, draw_nothing, NULL);
    }
    return rc;
}

int nativeres_ge_submit(GeGxm *backend, Ge *ge, const NativeresGeStep *steps, uint32_t count,
    int reset_first, uint32_t sync_pc, GeRead read, GeWrite write, void *memory,
    const uint32_t **pixels, uint32_t *pitch) {
    if (!pixels || !pitch) return -1;
    *pixels = NULL;
    *pitch = 0;
    if (!backend || !ge || !steps || !count || count > MAX_SUBMIT_STEPS || !read || !write) return -1;
    int rc = run_steps(backend, ge, steps, count, reset_first, sync_pc, read, write, memory);
    int end = ge_gxm_end(backend);
    if (!rc) {
        failure.at = NATIVERES_GE_AT_END;
        rc = end;
    }
    if (!rc) {
        failure.at = NATIVERES_GE_AT_SURFACE;
        const uint32_t *result = NULL;
        uint32_t stride = 0;
        rc = ge_gxm_pixels(backend, 960, 544, &result, &stride);
        if (!rc && (!result || stride < 960)) rc = -1;
        if (!rc) {
            *pixels = result;
            *pitch = stride;
        }
    }
    if (rc) drop_frame(backend, ge);
    else failure.at = NATIVERES_GE_AT_NOTHING;
    return rc;
}

int nativeres_ge_submit_present(GeGxm *backend, Ge *ge, const NativeresGeStep *steps, uint32_t count,
    int reset_first, uint32_t sync_pc, uint32_t display_address,
    uint32_t display_stride, uint32_t display_format, GeRead read, GeWrite write, void *memory,
    const void **surface, uint32_t *width, uint32_t *height, uint32_t *stride, uint32_t *fence_out) {
    if (!surface || !width || !height || !stride || !fence_out) return -1;
    *surface = NULL;
    *width = 0;
    *height = 0;
    *stride = 0;
    *fence_out = 0;
    if (!backend || !ge || !steps || !count || count > MAX_SUBMIT_STEPS || !read || !write) return -1;
    int rc = run_steps(backend, ge, steps, count, reset_first, sync_pc, read, write, memory);
    uint32_t fence = 0;
    /* What ge_show takes. */
    int shown = (display_address & 0x3f800000u) == 0x04000000u && display_stride - 1u < 1024u && display_format <= 3;
    if (!rc && shown) {
        failure.at = NATIVERES_GE_AT_SHOW;
        rc = ge_gxm_show(backend, ge, display_address, display_stride, display_format, read, write, memory);
    }
    if (!rc) {
        failure.at = NATIVERES_GE_AT_END;
        rc = ge_gxm_end_async(backend, &fence);
    } else {
        (void)ge_gxm_end(backend);
    }
    if (!rc && !shown) {
        failure.at = NATIVERES_GE_AT_NOTHING;
        return NATIVERES_GE_NOT_SHOWN;
    }
    if (!rc) {
        failure.at = NATIVERES_GE_AT_SURFACE;
        const void *data = NULL;
        uint32_t w = 0, h = 0, s = 0;
        rc = ge_gxm_present_surface(backend, display_address, &data, &w, &h, &s);
        if (!rc && (!data || !w || !h || s < w)) rc = -1;
        if (!rc) {
            *surface = data;
            *width = w;
            *height = h;
            *stride = s;
            *fence_out = fence;
        }
    }
    if (rc) drop_frame(backend, ge);
    else failure.at = NATIVERES_GE_AT_NOTHING;
    return rc;
}

int nativeres_ge_frame(GeGxm *backend, Ge *ge, const uint32_t *pcs, uint32_t count,
    GeRead read, GeWrite write, void *memory, const uint32_t **pixels, uint32_t *pitch) {
    if (!pixels || !pitch) return -1;
    *pixels = NULL;
    *pitch = 0;
    if (!pcs || !count || count > 64) return -1;
    NativeresGeStep steps[64];
    for (uint32_t i = 0; i < count; ++i) {
        steps[i].kind = NATIVERES_GE_STEP_START;
        steps[i].pc = pcs[i];
        steps[i].stall = 0;
    }
    return nativeres_ge_submit(backend, ge, steps, count, 1, 0, read, write, memory, pixels, pitch);
}
