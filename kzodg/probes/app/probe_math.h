/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pure math/stats/CRC helpers for kzodg_probe (host unit-tested). */
#ifndef KZODG_PROBE_MATH_H
#define KZODG_PROBE_MATH_H

#include <stdint.h>

static inline void probe_sort_u32(uint32_t *vals, unsigned n) {
    for (unsigned i = 1; i < n; ++i) {
        uint32_t key = vals[i];
        unsigned j = i;
        while (j > 0 && vals[j - 1] > key) {
            vals[j] = vals[j - 1];
            --j;
        }
        vals[j] = key;
    }
}

static inline void probe_stats_minmax_u32(uint32_t *vals, unsigned n,
                                          uint32_t *min_out, uint32_t *med_out, uint32_t *max_out) {
    if (!n) {
        if (min_out) *min_out = 0;
        if (med_out) *med_out = 0;
        if (max_out) *max_out = 0;
        return;
    }
    probe_sort_u32(vals, n);
    if (min_out) *min_out = vals[0];
    if (med_out) {
        if (n & 1u) *med_out = vals[n / 2u];
        else *med_out = (uint32_t)(((uint64_t)vals[n / 2u - 1u] + (uint64_t)vals[n / 2u]) / 2u);
    }
    if (max_out) *max_out = vals[n - 1u];
}

static inline void probe_stats_u32(uint32_t *vals, unsigned n, uint32_t *med_out, uint32_t *max_out) {
    probe_stats_minmax_u32(vals, n, 0, med_out, max_out);
}

static inline uint32_t probe_crc32_step(uint32_t crc, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return crc;
}

static inline uint32_t probe_crc32(const uint8_t *data, uint32_t len) {
    return ~probe_crc32_step(~0u, data, len);
}

static inline int probe_seq_reached(uint32_t current, uint32_t target) {
    return (int32_t)(current - target) >= 0;
}

#endif
