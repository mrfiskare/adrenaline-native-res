/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host unit test for kzodg_probe_plugin tracking and address safety rules. */
#include "format.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* 1. Guardrail: PSP VRAM and mirror range must be forbidden. */
    assert(!kzodg_addr_is_safe_to_query(0x04000000u));
    assert(!kzodg_addr_is_safe_to_query(0x04200000u));
    assert(!kzodg_addr_is_safe_to_query(0x047fffffu));
    assert(!kzodg_addr_is_safe_to_query(0x6c000000u));
    assert(!kzodg_addr_is_safe_to_query(0x6c200000u));
    assert(!kzodg_addr_is_safe_to_query(0x6c7fffffu));
    assert(kzodg_addr_is_safe_to_query(0x70000000u));
    assert(kzodg_addr_is_safe_to_query(0x72000000u));
    assert(kzodg_addr_is_safe_to_query(0x73000000u));
    assert(kzodg_addr_is_safe_to_query(0x74000000u));

    /* 2. Running minimum tracker and peak GPU clock. */
    KzodgTracker t;
    kzodg_tracker_init(&t);
    KzodgSample s1 = {
        .seq = 0, .uptime_ms = 10, .mem_rc = 0,
        .free_user = 20 * 1024 * 1024, .free_cdram = 4 * 1024 * 1024, .free_phycont = 16 * 1024 * 1024,
        .cpu_mhz = 444, .gpu_mhz = 111, .gpu_peak_mhz = 222, .bus_mhz = 222, .xbar_mhz = 166,
    };
    assert(kzodg_tracker_update_mem(&t, &s1) == 7u);
    assert(t.min_user == 20 * 1024 * 1024);
    assert(t.min_cdram == 4 * 1024 * 1024);
    assert(t.max_gpu_mhz == 222);

    KzodgSample s2 = s1;
    s2.free_cdram = 1500 * 1024;
    s2.free_user = 21 * 1024 * 1024;
    assert(kzodg_tracker_update_mem(&t, &s2) == 2u);
    assert(t.min_cdram == 1500 * 1024);
    assert(t.min_user == 20 * 1024 * 1024);

    /* Error mem_rc does not corrupt tracked minimums. */
    KzodgSample s3 = s2;
    s3.mem_rc = -1;
    s3.free_cdram = 0;
    assert(kzodg_tracker_update_mem(&t, &s3) == 0u);
    assert(t.min_cdram == 1500 * 1024);

    /* 3. Block change detection. */
    KzodgBlockSnapshot a = { .query_addr = 0x70000000u, .label = "ram", .rc = 0, .mapped_base = 0x70000000u, .mapped_size = 32u << 20, .block_type = 0x0c208060u };
    KzodgBlockSnapshot b = a;
    assert(!kzodg_block_changed(&a, &b));
    b.mapped_size = 64u << 20;
    assert(kzodg_block_changed(&a, &b));

    printf("kzodg_probe_plugin host tests: PASS\n");
    return 0;
}
