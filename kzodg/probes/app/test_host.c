/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PC host unit tests for kzodg_probe pure logic (pass_filter.h, probe_math.h).
 * Optional argv[1]: path to a GEPF file (e.g. GoW 11953) to verify real pass sorting. */
#include "pass_filter.h"
#include "probe_cpu.h"
#include "probe_math.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_math(void) {
    uint32_t a[5] = { 50, 10, 40, 20, 30 };
    uint32_t mn = 0, med = 0, mx = 0;
    probe_stats_minmax_u32(a, 5, &mn, &med, &mx);
    assert(mn == 10 && med == 30 && mx == 50);

    uint32_t b[4] = { 10, 20, 40, 30 };
    probe_stats_minmax_u32(b, 4, &mn, &med, &mx);
    assert(mn == 10 && med == 25 && mx == 40);

    uint32_t crc = probe_crc32((const uint8_t *)"123456789", 9);
    assert(crc == 0xcbf43926u);

    assert(probe_seq_reached(5, 5));
    assert(probe_seq_reached(6, 5));
    assert(!probe_seq_reached(4, 5));
    assert(probe_seq_reached(0x00000001u, 0xffffffffu));
}

static void test_synthetic_passes(void) {
    /* Synthetic list:
     *   EFFECT pass 0: draw 0x04161800 (64x64 565)
     *   MAIN   pass 1: draw 0x0408c000 sampling 0x04161800
     *   EFFECT pass 2: draw 0x04161800 (overwrites it!)
     *   MAIN   pass 3: draw 0x0408c000 sampling 0x04161800 */
    uint32_t list[64];
    unsigned n = 0;
    list[n++] = 0xd2000000u; /* fmt=565 */
    list[n++] = 0x9c161800u;
    list[n++] = 0x9d040040u; /* stride=64 */
    list[n++] = 0xd500fc3fu; /* h=64 */
    list[n++] = 0x04030003u; /* EFFECT draw 0 */

    list[n++] = 0xd2000003u; /* fmt=8888 */
    list[n++] = 0x9c08c000u;
    list[n++] = 0x9d040200u; /* stride=512 */
    list[n++] = 0xd5043dffu; /* 512x272 */
    list[n++] = 0x9e118000u;
    list[n++] = 0x9f040200u;
    list[n++] = 0x1e000001u; /* TME=1 */
    list[n++] = 0xc3000000u; /* tfmt=565 */
    list[n++] = 0xb8000606u; /* 64x64 */
    list[n++] = 0xa8040040u; /* tstride=64 */
    list[n++] = 0xa0161800u;
    list[n++] = 0x04030003u; /* MAIN draw 1 */

    list[n++] = 0xd2000000u;
    list[n++] = 0x9c161800u;
    list[n++] = 0x9d040040u;
    list[n++] = 0xd500fc3fu;
    list[n++] = 0x04030003u; /* EFFECT draw 2 (overwrites 0x161800!) */

    list[n++] = 0xd2000003u;
    list[n++] = 0x9c08c000u;
    list[n++] = 0x9d040200u;
    list[n++] = 0xd5043dffu;
    list[n++] = 0xa8040040u;
    list[n++] = 0xa0161800u;
    list[n++] = 0x04030003u; /* MAIN draw 3 */
    list[n++] = 0x0f000000u;
    list[n++] = 0x0c000000u;

    KzodgPassPlan plan;
    int rc = kzodg_analyze_passes(list, n, 0x0408c000u, &plan);
    assert(rc == 0);
    assert(plan.num_passes == 4);
    assert(plan.num_main_passes == 2);
    assert(plan.num_effect_passes == 2);
    assert(plan.first_main_pass == 1);
    assert(plan.num_snapshots == 1);
    assert(plan.snapshots[0].pass_idx == 1);
    assert(plan.snapshots[0].src_addr == 0x161800u);
    assert(plan.snapshots[0].dst_addr == 0x000000u); /* first free 4 KiB page! */
    assert(plan.num_stalls == 1);

    uint32_t out_only[128], out_merged[128];
    int n_only = kzodg_build_filtered_list(list, n, &plan, 1, out_only, 128);
    int n_mrg  = kzodg_build_filtered_list(list, n, &plan, 0, out_merged, 128);
    assert(n_only > 0 && n_mrg > 0);

    /* Verify main_only has 1 draw, and main_merged has 2 draws both on 0x08c000,
     * with the first draw redirected to 0x000000 and the second reading 0x161800. */
    unsigned draws_only = 0, draws_mrg = 0;
    for (int i = 0; i < n_only; ++i)
        if ((out_only[i] >> 24) == 0x04u) draws_only++;
    assert(draws_only == 1);

    uint32_t regs[256] = { 0 };
    uint32_t draw_taddr[2] = { 0, 0 };
    for (int i = 0; i < n_mrg; ++i) {
        uint32_t op = out_merged[i] >> 24;
        regs[op] = out_merged[i];
        if (op == 0x04u) {
            assert(kzodg_fb_addr_from_regs(regs) == 0x08c000u);
            draw_taddr[draws_mrg++] = kzodg_tex_addr_from_regs(regs) & 0x1fffffu;
        }
    }
    assert(draws_mrg == 2);
    assert(draw_taddr[0] == 0x000000u);
    assert(draw_taddr[1] == 0x161800u);
}

static void test_transfer_clobber(void) {
    /* EFFECT pass 0 writes 0x162000 (128x64 8888); MAIN pass 1 does a 0xea transfer
     * into 0x172000 (overlapping 0x162000..0x182000); MAIN pass 2 samples 0x162000.
     * Pass 2 must be snapshotted even with no later EFFECT pass. */
    uint32_t list[48];
    unsigned n = 0;
    list[n++] = 0xd2000003u;
    list[n++] = 0x9c162000u;
    list[n++] = 0x9d040080u; /* stride=128 */
    list[n++] = 0xd500fc7fu; /* h=64 */
    list[n++] = 0x04030003u; /* EFFECT draw 0 */

    list[n++] = 0x9c08c000u;
    list[n++] = 0x9d040200u;
    list[n++] = 0xd5043dffu;
    list[n++] = 0xb4166000u; /* TRXDST low (inside 0x162000..0x16a000) */
    list[n++] = 0xb5040080u; /* TRXDST high + stride 128 */
    list[n++] = 0xee007c7fu; /* 128x32 */
    list[n++] = 0xea000001u; /* 32-bit TRXKICK */
    list[n++] = 0x04030003u; /* MAIN draw 1 */

    list[n++] = 0x1e000001u;
    list[n++] = 0xc3000003u; /* 8888 */
    list[n++] = 0xb8000607u; /* 128x64 */
    list[n++] = 0xa8040080u;
    list[n++] = 0xa0162000u;
    list[n++] = 0x04030003u; /* MAIN draw 2 */
    list[n++] = 0x0f000000u;
    list[n++] = 0x0c000000u;

    KzodgPassPlan plan;
    int rc = kzodg_analyze_passes(list, n, 0x0408c000u, &plan);
    assert(rc == 0);
    assert(plan.num_transfers == 1);
    assert(plan.num_snapshots == 1);
    assert(plan.snapshots[0].src_addr == 0x162000u);
    assert(plan.snapshots[0].dst_addr == 0x000000u);
}

static void test_gep_file(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    struct { uint32_t magic, memory, rows, words, writes, blobs, address, display; } hdr;
    assert(fread(&hdr, sizeof(hdr), 1, f) == 1);
    assert(hdr.magic == 0x46504547u);
    uint32_t *mem = (uint32_t *)malloc(hdr.memory);
    assert(mem != NULL);
    assert(fread(mem, 1, hdr.memory, f) == hdr.memory);
    fclose(f);

    KzodgPassPlan plan;
    int rc = kzodg_analyze_passes(mem, hdr.words, hdr.address, &plan);
    printf("GEP %s: rc=%d passes=%u main=%u effect=%u snaps=%u snap_bytes=%u stalls=%u\n",
           path, rc, plan.num_passes, plan.num_main_passes, plan.num_effect_passes,
           plan.num_snapshots, plan.snapshot_bytes_total, plan.num_stalls);
    for (uint32_t i = 0; i < plan.num_snapshots; ++i) {
        const KzodgSnapshot *s = &plan.snapshots[i];
        printf("  snap[%u]: pass=%u stall=%u src=%06x(s=%u) -> dst=%06x(s=%u) %ux%u %uB\n",
               i, s->pass_idx, s->stall_word_idx, s->src_addr, s->src_stride,
               s->dst_addr, s->dst_stride, s->tw, s->th, s->dst_bytes);
    }
    assert(rc == 0);
    assert(plan.num_main_passes >= 1);

    uint32_t *out_only = (uint32_t *)malloc(hdr.words * 4u);
    uint32_t *out_mrg  = (uint32_t *)malloc(hdr.words * 4u);
    assert(out_only && out_mrg);
    int n_only = kzodg_build_filtered_list(mem, hdr.words, &plan, 1, out_only, hdr.words);
    int n_mrg  = kzodg_build_filtered_list(mem, hdr.words, &plan, 0, out_mrg, hdr.words);
    assert(n_only > 0 && n_mrg > 0);
    printf("  filtered: orig=%u only=%d merged=%d\n", hdr.words, n_only, n_mrg);
    if (strstr(path, "11953")) {
        assert(plan.num_snapshots == 7);
        assert(plan.num_stalls == 3);
        assert(plan.snapshot_bytes_total == 565248u);
    }

    /* Verify main_merged emits only main_fb_addr draws and preserves exact draw count. */
    uint32_t expected_draws = 0;
    for (uint32_t i = 0; i < plan.num_passes; ++i)
        if (plan.passes[i].is_main) expected_draws += plan.passes[i].prims;

    uint32_t regs[256] = { 0 };
    uint32_t actual_draws = 0;
    for (int i = 0; i < n_mrg; ++i) {
        uint32_t op = out_mrg[i] >> 24;
        regs[op] = out_mrg[i];
        if (op == 0x04u || op == 0x05u || op == 0x06u) {
            assert(kzodg_fb_addr_from_regs(regs) == plan.main_fb_addr);
            actual_draws++;
        }
    }
    assert(actual_draws == expected_draws);

    /* Test M0.6 CPU B1/B2/B3 walkers on real GEP data. */
    KzodgCpuB1Result b1;
    KzodgCpuB2Result b2;
    KzodgCpuB3Result b3d, b3r;
    uint16_t *idx_buf = (uint16_t *)malloc(262144u * sizeof(uint16_t));
    KzodgByteRange *ranges = (KzodgByteRange *)malloc(32768u * sizeof(KzodgByteRange));
    uint8_t *prev = (uint8_t *)malloc(hdr.memory);
    assert(idx_buf && ranges && prev);
    memcpy(prev, mem, hdr.memory);

    kzodg_cpu_b1_walk(mem, hdr.words, &b1);
    kzodg_cpu_b2_group(mem, hdr.words, (const uint8_t *)mem, hdr.memory, 0x08000000u, idx_buf, 262144u, &b2);
    kzodg_cpu_b3_diff(mem, hdr.words, (const uint8_t *)mem, prev, hdr.memory, 0x08000000u, ranges, 32768u, 1, &b3d);
    kzodg_cpu_b3_diff(mem, hdr.words, (const uint8_t *)mem, prev, hdr.memory, 0x08000000u, NULL, 0, 0, &b3r);
    printf("  cpu_b1: words=%u prims=%u verts=%u tris=%u\n", b1.words_read, b1.prims, b1.verts, b1.tris);
    printf("  cpu_b2: draws=%u prims=%u verts=%u tris=%u indices=%u ovf=%u\n", b2.draws, b2.prims, b2.verts, b2.tris, b2.indices, b2.overflow);
    printf("  cpu_b3_dedup: list=%u vdata=%u total=%u ranges=%u diffs=%u\n", b3d.list_bytes, b3d.vdata_bytes, b3d.total_bytes, b3d.ranges, b3d.diffs);
    printf("  cpu_b3_raw:   list=%u vdata=%u total=%u ranges=%u diffs=%u\n", b3r.list_bytes, b3r.vdata_bytes, b3r.total_bytes, b3r.ranges, b3r.diffs);
    assert(b1.words_read == hdr.words);
    assert(b1.prims == b2.prims && b1.tris == b2.tris && b1.verts == b2.verts);
    assert(b2.overflow == 0 && b2.indices == b2.tris * 3u);
    assert(b3d.diffs == 0 && b3r.diffs == 0);
    /* Flip 1 byte in list and confirm diff detects it. */
    prev[0] ^= 1u;
    kzodg_cpu_b3_diff(mem, hdr.words, (const uint8_t *)mem, prev, hdr.memory, 0x08000000u, ranges, 32768u, 1, &b3d);
    assert(b3d.diffs > 0);
    free(prev); free(ranges); free(idx_buf);

    free(out_mrg);
    free(out_only);
    free(mem);
}

int main(int argc, char **argv) {
    test_math();
    test_synthetic_passes();
    test_transfer_clobber();
    if (argc > 1) test_gep_file(argv[1]);
    printf("kzodg_probe host tests: PASS\n");
    return 0;
}
