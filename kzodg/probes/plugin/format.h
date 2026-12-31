/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pure formatting and state-tracking helpers for kzodg_probe_plugin.
 * Shared between the Vita plugin (-nostdlib) and the PC host unit test. */
#ifndef KZODG_PROBE_PLUGIN_FORMAT_H
#define KZODG_PROBE_PLUGIN_FORMAT_H

#include <stdint.h>

enum { KZODG_BLOCK_PROBES = 4 };

typedef struct {
    uint32_t query_addr;
    const char *label;
    int32_t rc;
    uint32_t mapped_base;
    uint32_t mapped_size;
    int32_t memory_type;
    uint32_t access;
    uint32_t block_type;
} KzodgBlockSnapshot;

typedef struct {
    uint32_t seq;
    uint32_t uptime_ms;
    int32_t mem_rc;
    int32_t free_user;
    int32_t free_cdram;
    int32_t free_phycont;
    int32_t cpu_mhz;
    int32_t gpu_mhz;
    int32_t gpu_peak_mhz;
    int32_t bus_mhz;
    int32_t xbar_mhz;
    int32_t fb_rc;
    uint32_t fb_base;
    uint32_t fb_w;
    uint32_t fb_h;
    uint32_t fb_pitch;
    uint32_t fb_fmt;
} KzodgSample;

typedef struct {
    int initialized;
    int32_t min_user;
    int32_t min_cdram;
    int32_t min_phycont;
    int32_t max_gpu_mhz;
    KzodgBlockSnapshot last_blocks[KZODG_BLOCK_PROBES];
    int blocks_valid;
} KzodgTracker;

static inline void kzodg_tracker_init(KzodgTracker *t) {
    t->initialized = 0;
    t->min_user = 0;
    t->min_cdram = 0;
    t->min_phycont = 0;
    t->max_gpu_mhz = 0;
    t->blocks_valid = 0;
}

/* Returns bitmask: bit 0 = new user min, bit 1 = new cdram min, bit 2 = new phycont min. */
static inline unsigned kzodg_tracker_update_mem(KzodgTracker *t, const KzodgSample *s) {
    if (s->gpu_peak_mhz > t->max_gpu_mhz) t->max_gpu_mhz = s->gpu_peak_mhz;
    if (s->mem_rc < 0) return 0;
    if (!t->initialized) {
        t->initialized = 1;
        t->min_user = s->free_user;
        t->min_cdram = s->free_cdram;
        t->min_phycont = s->free_phycont;
        return 7u;
    }
    unsigned changed = 0;
    if (s->free_user < t->min_user) { t->min_user = s->free_user; changed |= 1u; }
    if (s->free_cdram < t->min_cdram) { t->min_cdram = s->free_cdram; changed |= 2u; }
    if (s->free_phycont < t->min_phycont) { t->min_phycont = s->free_phycont; changed |= 4u; }
    return changed;
}

static inline int kzodg_block_changed(const KzodgBlockSnapshot *a, const KzodgBlockSnapshot *b) {
    return a->rc != b->rc || a->mapped_base != b->mapped_base ||
           a->mapped_size != b->mapped_size || a->memory_type != b->memory_type ||
           a->access != b->access || a->block_type != b->block_type;
}

/* Guardrail: PSP VRAM and its mirror range (0x04000000..0x047fffff, mapped on
 * Vita at 0x6c000000..0x6c7fffff) must never be queried or touched. */
static inline int kzodg_addr_is_safe_to_query(uint32_t vita_addr) {
    if (vita_addr >= 0x6c000000u && vita_addr < 0x6c800000u) return 0;
    if (vita_addr >= 0x04000000u && vita_addr < 0x04800000u) return 0;
    return 1;
}

#endif
