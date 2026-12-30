/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Shared GXM lifecycle, memory tracker, clock, logging, and flag helpers
 * for kzodg_probe (M0 Probes 2, 3, and 5). */
#ifndef KZODG_PROBE_COMMON_H
#define KZODG_PROBE_COMMON_H

#include "probe_math.h"
#include <psp2/gxm.h>
#include <stdint.h>

#define PROBE_LOG_PATH    "ux0:data/kzodg0001.log"
#define PROBE_PIXELS_PATH "ux0:data/kzodg0001.pixels"
#define PROBE_GEP_PATH     "ux0:data/kzodg0001.gep"
#define PROBE_NFS_GEP_PATH "ux0:data/kzodg0001_nfs.gep"
#define PROBE_FAST_FLAG   "ux0:data/kzodg0001.fast"
#define PROBE_DUMP_FLAG   "ux0:data/kzodg0001.dump_pixels"
#define PROBE_STOP_FLAG   "ux0:data/kzodg0001.stop"

#define PROBE_MIB (1024u * 1024u)
#define PROBE_USER_BUDGET (240u * PROBE_MIB)
#ifndef PROBE_HEAP_BYTES
#define PROBE_HEAP_BYTES  (32u * PROBE_MIB)
#endif
#define PROBE_PARAM_BYTES (16u * PROBE_MIB)
#define PROBE_VDM_RING    (32u * SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE)
#define PROBE_VERTEX_RING (8u * SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE)
#define PROBE_FRAG_RING   (64u * SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE)
#define PROBE_FUSSE_RING  (16u * SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE)
#define PROBE_PATCH_BUF   (256u * 1024u)
#define PROBE_PATCH_VUSSE (1024u * 1024u) /* Required for 27 mesh_*_v programs */
#define PROBE_PATCH_FUSSE (256u * 1024u)

/* Dedicated GXM notification slots (ge-gxm uses slot 0 and slot 511). */
enum {
    PROBE_NOTIFY_GEGXM    = 0,
    PROBE_NOTIFY_P2_V     = 4,
    PROBE_NOTIFY_P2_F     = 5,
    PROBE_NOTIFY_P5_COPY  = 6,
    PROBE_NOTIFY_P5_INST  = 7,
};

enum {
    PROBE_MEM_MAIN_UNMAP  = -1,
    PROBE_MEM_MAIN_RW     = 0,
    PROBE_MEM_MAIN_VUSSE  = 1,
    PROBE_MEM_MAIN_FUSSE  = 2,
    PROBE_MEM_CDRAM_UNMAP = 3,
    PROBE_MEM_CDRAM_RW    = 4,
};

typedef struct {
    SceUID id;
    void *ptr;
    uint32_t bytes;
    int kind;
} ProbeBlock;

typedef struct {
    SceGxmContext *ctx;
    SceGxmShaderPatcher *patch;
    SceGxmSyncObject *display_sync[2];
    uint32_t *display[2];
    unsigned back;
    int displayed;
    int initialized;
    int fast_mode;
    int dump_pixels;
    int is_vita3k_build;
} ProbeGpu;

extern ProbeGpu g_gpu;

void probe_log_init(void);
extern volatile uint32_t probe_log_retries;
void probe_log_thread(void);
void probe_log_flush(void);
void probe_log(const char *fmt, ...);
void probe_set_clocks(int cpu, int gpu, int bus, int xbar);
void probe_set_game_clocks(void);
void probe_set_max_clocks(void);
void probe_log_clocks(const char *tag);
void probe_log_memory(const char *tag);

int probe_alloc_block(const char *name, uint32_t bytes, int kind, ProbeBlock *out, uint32_t *usse_offset);
void probe_free_block(ProbeBlock *blk);

int probe_gpu_init(void);
int probe_gpu_reset_context(void);
int probe_gpu_shutdown(void);
int probe_present_clear(uint32_t argb);

int probe_wait_notify(volatile uint32_t *slot, uint32_t target, uint32_t timeout_us);
int probe_file_exists(const char *path);
int probe_write_pixf(uint32_t index, const uint32_t *rgbx, uint32_t width, uint32_t height, uint32_t stride);
int probe_write_pixf_rect(uint32_t index, const uint32_t *rgbx, uint32_t width, uint32_t height, uint32_t stride);
void probe_make_ortho(float m[16], float width, float height);

/* Sub-probes */
int run_probe2(void);
int run_probe2_min_fbread(void);
int run_probe3(void);
int run_probe5(void);
int run_probe_m05_a(void);
int run_probe_m05_bc(void);
int run_probe_m06_gpu(void);
int run_probe_m06_cpu(void);
int run_probe_m07_pipe(const char *tag, const char *path, uint32_t picture);

#endif
