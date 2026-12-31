/* SPDX-License-Identifier: GPL-3.0-or-later */
/* M0.6 Part B CPU benchmark on the real PS Vita (333 MHz, 1 thread, cached RAM,
 * 4 MiB cache eviction between reps, zero GPU work inside timed sections):
 *   B1: read every command word once and track GE state
 *   B2: as B1 + group PRIMs into draws and write uint16_t triangle indices
 *   B3: byte-by-byte compare list + used vertex/index data vs previous frame copy
 *   B4: ge-gxm's own ge_run_memory() walk (GE_QUICK | GE_MESHES, no-op draw cb) */
#include "probe_common.h"
#include "probe_cpu.h"
#include "ge.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include <stdlib.h>
#include <string.h>

#define CPU_RAM_BASE   0x08000000u
#define CPU_VRAM_SIZE  (2u * 1024u * 1024u)
#define CPU_GEP_MAX    (8u * 1024u * 1024u)
#define CPU_EVICT_B    (4u * 1024u * 1024u)
#define CPU_MAX_REPS   32u

typedef struct {
    uint32_t magic, memory, rows, words, writes, blobs, address, display;
} CpuGepHeader;

typedef struct {
    uint32_t draws;
    uint32_t mesh_draws;
    uint32_t cpu_draws;
    uint32_t tris;
    uint32_t max_prim;
    uint32_t unique_prims;
    uint32_t last_prim;
    uint32_t seen_prims[1024]; /* bitset up to 32768 primitives */
} B4Stats;

static uint8_t *g_cpu_mem;
static uint32_t g_cpu_mem_len;
static uint8_t *g_cpu_vram;
static volatile uint32_t g_cpu_evict_sink;

static void cpu_evict_caches(uint8_t *buf, size_t bytes, uint32_t seed) {
    uint32_t s = seed;
    for (size_t i = 0; i < bytes; i += 32u) {
        buf[i] ^= (uint8_t)(s & 0xffu);
        s += buf[i];
    }
    g_cpu_evict_sink = s;
}

static const uint8_t *cpu_read(void *user, uint32_t addr, uint32_t size) {
    (void)user;
    if ((addr >> 24) == 4u) {
        uint32_t off = addr & 0x1fffffu;
        return (g_cpu_vram && size <= CPU_VRAM_SIZE - off) ? (g_cpu_vram + off) : NULL;
    }
    uint32_t off = addr - CPU_RAM_BASE;
    return (off <= g_cpu_mem_len && size <= g_cpu_mem_len - off) ? (g_cpu_mem + off) : NULL;
}

static uint8_t *cpu_write(void *user, uint32_t addr, uint32_t size) {
    return (uint8_t *)cpu_read(user, addr, size);
}

static int cpu_noop_draw(void *user, const GeVertex *vertices, uint32_t count,
                         const uint16_t *indices, uint32_t index_count, const GeRaster *raster) {
    (void)vertices;
    B4Stats *st = (B4Stats *)user;
    st->draws++;
    if (raster && raster->mesh) st->mesh_draws++;
    else st->cpu_draws++;
    st->tris += indices ? (index_count / 3u) : (count / 3u);
    if (raster && raster->primitive) {
        uint32_t p = raster->primitive;
        if (p > st->max_prim) st->max_prim = p;
        if (p < 32768u) {
            uint32_t word = p >> 5, bit = 1u << (p & 31u);
            if (!(st->seen_prims[word] & bit)) {
                st->seen_prims[word] |= bit;
                st->unique_prims++;
            }
        } else if (p != st->last_prim) {
            st->unique_prims++;
            st->last_prim = p;
        }
    }
    return 0;
}

int run_probe_m06_cpu(void) {
    SceUID fd = sceIoOpen(PROBE_GEP_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) {
        probe_log("M06_CPU skipped reason=missing_gep\n");
        return 0;
    }
    probe_set_game_clocks(); /* 333/222/222/111 */
    probe_log("M06_CPU start\n");
    probe_log_clocks("m06_cpu_start");

    CpuGepHeader hdr;
    int rc = 0;
    uint8_t *prev_mem = NULL;
    uint8_t *evict = NULL;
    uint16_t *idx_buf = NULL;
    KzodgByteRange *ranges = NULL;
    Ge *ge = NULL;

    if (sceIoRead(fd, &hdr, sizeof(hdr)) != (int)sizeof(hdr) || hdr.magic != 0x46504547u) {
        probe_log("M06_CPU_ERR bad_header magic=%08x\n", (unsigned)hdr.magic);
        sceIoClose(fd);
        return -50;
    }
    if (hdr.memory == 0 || hdr.memory > CPU_GEP_MAX) {
        probe_log("M06_CPU_ERR bad_mem mem=%u\n", (unsigned)hdr.memory);
        sceIoClose(fd);
        return -51;
    }

    g_cpu_mem_len = hdr.memory;
    g_cpu_mem  = (uint8_t *)malloc(g_cpu_mem_len);
    g_cpu_vram = (uint8_t *)calloc(1u, CPU_VRAM_SIZE);
    prev_mem   = (uint8_t *)malloc(g_cpu_mem_len);
    evict      = (uint8_t *)malloc(CPU_EVICT_B);
    idx_buf    = (uint16_t *)malloc(262144u * sizeof(uint16_t));
    ranges     = (KzodgByteRange *)malloc(32768u * sizeof(KzodgByteRange));
    if (!g_cpu_mem || !g_cpu_vram || !prev_mem || !evict || !idx_buf || !ranges) {
        probe_log("M06_CPU_ERR malloc_fail\n");
        sceIoClose(fd);
        rc = -52;
        goto cleanup;
    }
    if (sceIoRead(fd, g_cpu_mem, g_cpu_mem_len) != (int)g_cpu_mem_len) {
        sceIoClose(fd);
        rc = -53;
        goto cleanup;
    }
    sceIoClose(fd);

    uint32_t *list = (uint32_t *)g_cpu_mem;
    uint32_t dropped = 0;
    for (uint32_t i = 0; i < hdr.words; ++i) {
        if (!ge_accepts(list[i])) { list[i] = 0; dropped++; }
    }
    memcpy(prev_mem, g_cpu_mem, g_cpu_mem_len);
    memset(evict, 0xa5, CPU_EVICT_B);

    unsigned reps = g_gpu.fast_mode ? 3u : 30u;
    uint32_t times[CPU_MAX_REPS];
    uint32_t mn = 0, md = 0, mx = 0;

    /* ---- CPU B1: read every command word once and track GE state ---- */
    KzodgCpuB1Result b1;
    memset(&b1, 0, sizeof(b1));
    for (unsigned r = 0; r < reps; ++r) {
        cpu_evict_caches(evict, CPU_EVICT_B, 100u + r);
        uint64_t t0 = sceKernelGetProcessTimeWide();
        kzodg_cpu_b1_walk(list, hdr.words, &b1);
        uint64_t t1 = sceKernelGetProcessTimeWide();
        times[r] = (uint32_t)(t1 - t0);
    }
    probe_stats_minmax_u32(times, reps, &mn, &md, &mx);
    probe_log("M06_CPU_B1 reps=%u min_us=%u med_us=%u max_us=%u words=%u dropped=%u prims=%u verts=%u tris=%u chk=%08x cpu=%d\n",
              reps, mn, md, mx, b1.words_read, dropped, b1.prims, b1.verts, b1.tris,
              (unsigned)b1.checksum, scePowerGetArmClockFrequency());

    /* ---- CPU B2: as B1 + group PRIMs into draws + write uint16_t indices ---- */
    KzodgCpuB2Result b2;
    memset(&b2, 0, sizeof(b2));
    for (unsigned r = 0; r < reps; ++r) {
        cpu_evict_caches(evict, CPU_EVICT_B, 200u + r);
        uint64_t t0 = sceKernelGetProcessTimeWide();
        kzodg_cpu_b2_group(list, hdr.words, g_cpu_mem, g_cpu_mem_len, CPU_RAM_BASE,
                           idx_buf, 262144u, &b2);
        uint64_t t1 = sceKernelGetProcessTimeWide();
        times[r] = (uint32_t)(t1 - t0);
    }
    probe_stats_minmax_u32(times, reps, &mn, &md, &mx);
    probe_log("M06_CPU_B2 reps=%u min_us=%u med_us=%u max_us=%u words=%u draws=%u prims=%u verts=%u tris=%u indices=%u ovf=%u chk=%08x cpu=%d\n",
              reps, mn, md, mx, b2.words_read, b2.draws, b2.prims, b2.verts, b2.tris,
              b2.indices, b2.overflow, (unsigned)b2.checksum, scePowerGetArmClockFrequency());

    /* ---- CPU B3: byte-by-byte compare list + used vertex/index data ---- */
    KzodgCpuB3Result b3_dedup, b3_raw;
    memset(&b3_dedup, 0, sizeof(b3_dedup));
    memset(&b3_raw, 0, sizeof(b3_raw));
    for (unsigned r = 0; r < reps; ++r) {
        cpu_evict_caches(evict, CPU_EVICT_B, 300u + r);
        uint64_t t0 = sceKernelGetProcessTimeWide();
        kzodg_cpu_b3_diff(list, hdr.words, g_cpu_mem, prev_mem, g_cpu_mem_len, CPU_RAM_BASE,
                          ranges, 32768u, 1, &b3_dedup);
        uint64_t t1 = sceKernelGetProcessTimeWide();
        times[r] = (uint32_t)(t1 - t0);
    }
    probe_stats_minmax_u32(times, reps, &mn, &md, &mx);
    probe_log("M06_CPU_B3 mode=dedup reps=%u min_us=%u med_us=%u max_us=%u list_bytes=%u vdata_bytes=%u total_bytes=%u ranges=%u diffs=%u cpu=%d\n",
              reps, mn, md, mx, b3_dedup.list_bytes, b3_dedup.vdata_bytes, b3_dedup.total_bytes,
              b3_dedup.ranges, b3_dedup.diffs, scePowerGetArmClockFrequency());

    for (unsigned r = 0; r < reps; ++r) {
        cpu_evict_caches(evict, CPU_EVICT_B, 400u + r);
        uint64_t t0 = sceKernelGetProcessTimeWide();
        kzodg_cpu_b3_diff(list, hdr.words, g_cpu_mem, prev_mem, g_cpu_mem_len, CPU_RAM_BASE,
                          NULL, 0, 0, &b3_raw);
        uint64_t t1 = sceKernelGetProcessTimeWide();
        times[r] = (uint32_t)(t1 - t0);
    }
    probe_stats_minmax_u32(times, reps, &mn, &md, &mx);
    probe_log("M06_CPU_B3 mode=raw reps=%u min_us=%u med_us=%u max_us=%u list_bytes=%u vdata_bytes=%u total_bytes=%u ranges=%u diffs=%u cpu=%d\n",
              reps, mn, md, mx, b3_raw.list_bytes, b3_raw.vdata_bytes, b3_raw.total_bytes,
              b3_raw.ranges, b3_raw.diffs, scePowerGetArmClockFrequency());

    /* ---- CPU B4: ge-gxm's own walk (GE_QUICK | GE_MESHES, no-op draw cb) ---- */
    ge = ge_create();
    if (!ge) {
        probe_log("M06_CPU_ERR ge_create_fail\n");
        rc = -54;
        goto cleanup;
    }
    B4Stats b4;
    memset(&b4, 0, sizeof(b4));
    for (unsigned r = 0; r < reps; ++r) {
        memset(&b4, 0, sizeof(b4));
        ge_reset(ge);
        ge_quick(ge, GE_QUICK | GE_MESHES);
        int src = ge_start(ge, CPU_RAM_BASE);
        if (src < 0) { rc = src; goto cleanup; }
        cpu_evict_caches(evict, CPU_EVICT_B, 500u + r);
        uint64_t t0 = sceKernelGetProcessTimeWide();
        int rrc = ge_run_memory(ge, 0, 1u << 20, cpu_read, cpu_write, cpu_noop_draw, &b4);
        uint64_t t1 = sceKernelGetProcessTimeWide();
        if (rrc < 0) {
            probe_log("M06_CPU_ERR ge_run_memory rc=%d\n", rrc);
            rc = rrc;
            goto cleanup;
        }
        times[r] = (uint32_t)(t1 - t0);
    }
    probe_stats_minmax_u32(times, reps, &mn, &md, &mx);
    probe_log("M06_CPU_B4 reps=%u min_us=%u med_us=%u max_us=%u draws=%u mesh_draws=%u cpu_draws=%u max_prim=%u unique_prims=%u tris=%u cpu=%d\n",
              reps, mn, md, mx, b4.draws, b4.mesh_draws, b4.cpu_draws, b4.max_prim, b4.unique_prims,
              b4.tris, scePowerGetArmClockFrequency());

    int prim_match = (b2.prims == b4.max_prim);
    int tri_match = (b2.tris == b4.tris);
    probe_log("M06_CPU_MATCH b2_prims=%u b4_max_prim=%u b4_unique_prims=%u prim_match=%d "
              "b2_tris=%u b4_tris=%u tri_delta=%d tri_match=%d\n",
              b2.prims, b4.max_prim, b4.unique_prims, prim_match,
              b2.tris, b4.tris, (int)b2.tris - (int)b4.tris, tri_match);

    probe_log("M06_CPU done rc=0\n");

cleanup:
    if (ge) ge_destroy(ge);
    free(ranges);
    free(idx_buf);
    free(evict);
    free(prev_mem);
    free(g_cpu_vram);
    g_cpu_vram = NULL;
    free(g_cpu_mem);
    g_cpu_mem = NULL;
    g_cpu_mem_len = 0;
    return rc;
}
