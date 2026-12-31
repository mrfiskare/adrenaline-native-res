/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Link-time SceGxm wrapper, 1-scene recorder, and fragment shader swapper
 * for kzodg_probe M0.5/M0.6. Leaves ge-gxm completely unmodified. */
#ifndef KZODG_PROBE_SWAP_H
#define KZODG_PROBE_SWAP_H

#include <psp2/gxm.h>
#include <stdint.h>

typedef enum {
    SWAP_B1_BASE = 0,          /* Original ge-gxm fragment programs + uniforms */
    SWAP_B2_NO_FRAG,           /* SCE_GXM_FRAGMENT_PROGRAM_DISABLED (vertex + tiling) */
    SWAP_B3_FLAT,              /* Flat vertex color shader for every GE draw */
    SWAP_B4_LOWER,             /* Simple tex*color + P10 fixed-func & hw S8D24 (LOWER BOUND) */
    SWAP_B5_REALISTIC,         /* As B4, keeping fog / alpha-test / fb-read shaders (REALISTIC) */
    SWAP_M06_B5_NOSTORE,       /* B5 without storing depth/stencil at end of scene */
    SWAP_M06_B5_NOPRECISE,     /* B5 nostore + fog shader without "precise" */
    SWAP_M06_VXFOG,            /* B5 nostore + half-precision vertex fog (COST ONLY) */
    SWAP_M06_B6,               /* M0.6 B6: nostore + vxfog + 2x/texfuncs + real P08/P10 stencil */
    SWAP_M07_B7,               /* B6 with fog as its own varying (cut before fog) and the doubling in the vertex color */
} SwapMode;

typedef struct {
    uint32_t draws;
    uint32_t n_helper;
    uint32_t n_plain;
    uint32_t n_tex;
    uint32_t n_fog;
    uint32_t n_atest;
    uint32_t n_fog_atest;
    uint32_t n_p10_s8d24;
    uint32_t n_fbread_other;
    uint32_t n_fallback;
    /* M0.6 draw breakdown */
    uint32_t n_2x;
    uint32_t n_tcc_rgb;
    uint32_t n_replace;
    uint32_t n_p08_stwrite;
    uint32_t n_nontriv_fixedsrc;
    uint32_t n_specular_prog;
} SwapCounts;

int probe_swap_init(SceGxmShaderPatcher *patch);
void probe_swap_shutdown(void);

void probe_swap_rec_begin(void);
int probe_swap_rec_end(SwapCounts *counts_out);
void probe_swap_rec_free(void);

int probe_swap_setup_s8d24(uint32_t height);

int probe_swap_render_once(SceGxmContext *ctx, SwapMode mode, unsigned p10_ref, int skip_p10);

int probe_swap_replay_single(const char *tag, SceGxmContext *ctx, SwapMode mode,
                             unsigned reps, uint32_t *col_buf, uint32_t width, uint32_t height,
                             uint32_t stride, uint32_t *crc_out, uint32_t *px_med_out);

int probe_swap_replay_b2b(const char *tag, SceGxmContext *ctx, SwapMode mode,
                          unsigned count, unsigned ahead);

int probe_swap_bench_cpu_b5(SceGxmContext *ctx, unsigned reps);

const char *probe_swap_mode_name(SwapMode mode);

#endif
