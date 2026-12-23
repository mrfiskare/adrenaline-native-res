/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../frame.h"
#include <assert.h>
#include <stddef.h>

static struct GeGxm { int unused; } backend;
static struct Ge { int unused; } ge;
static int starts, ends, async_ends, resets, forgets, reads, presents, runs, result, failed_at, end_result, pixel_result;
static int async_end_result, present_result;
static uint32_t mock_fence, fault;
static int budget_left, pause_left, dropped;
static uint32_t expected_pcs[16];
static uint32_t expected_stalls[16];
static uint32_t run_index;
/* A digit for each run, the last ones. */
static uint32_t versions_seen;
static const uint32_t pcs[] = {0x08800000, 0x08800040};
static const uint32_t image[1024 * 544];

static const uint8_t *read_guest(void *p, uint32_t a, uint32_t n) { (void)p; (void)a; (void)n; return NULL; }
static uint8_t *write_guest(void *p, uint32_t a, uint32_t n) { (void)p; (void)a; (void)n; return NULL; }
void ge_gxm_forget(GeGxm *g) { assert(g == &backend); ++forgets; }
void ge_reset(Ge *g) { assert(g == &ge); ++resets; fault = 0; }
uint32_t ge_fault(const Ge *g) { assert(g == &ge); return fault; }
uint32_t ge_stage(const Ge *g) { assert(g == &ge); return fault ? 7 : 0; }
int ge_gxm_begin(GeGxm *g, unsigned scale) { assert(g == &backend && scale == 2); return 0; }
int ge_start(Ge *g, uint32_t pc) {
    assert(g == &ge && starts < 16 && pc == expected_pcs[starts]);
    ++starts;
    return 0;
}
int ge_gxm_run_memory(GeGxm *g, Ge *front, uint32_t stall, uint32_t budget, GeRead read, GeWrite write, void *memory) {
    assert(g == &backend && front == &ge && budget && read == read_guest && write == write_guest && memory == pcs);
    ++runs;
    versions_seen = versions_seen << 3 | nativeres_ge_memory_version();
    if (failed_at && starts == failed_at) { fault = 0x08801234; return result; }
    if (budget_left > 0) { --budget_left; return 2; }
    if (pause_left > 0) { --pause_left; return 3; }
    if (stall != 0 && expected_stalls[run_index] == 0) {
        ++run_index;
        return 0;
    }
    assert(run_index < 16 && stall == expected_stalls[run_index]);
    ++run_index;
    return stall != 0 ? 1 : 0;
}
int ge_run(Ge *g, uint32_t stall, uint32_t budget, GeRead read, GeDraw draw, void *user) {
    assert(g == &ge && !stall && budget && read && draw && !read(user, 0x08800000, 4));
    ++dropped;
    return -3;
}
static int saves, restores, shows, show_result;
static uint32_t memory_name;
static int names;
void ge_memory(Ge *g, uint32_t name) { assert(g == &ge && name && name != memory_name); memory_name = name; ++names; }
static int changes;
void ge_memory_changed(Ge *g) { assert(g == &ge); ++changes; }
int ge_save_state(Ge *g, uint32_t slot) { assert(g == &ge && slot == 2 && starts == 1); ++saves; return 0; }
int ge_restore_state(Ge *g, uint32_t slot) { assert(g == &ge && slot == 2 && starts == 2 && saves == 1); ++restores; return 0; }
int ge_gxm_show(GeGxm *g, Ge *front, uint32_t address, uint32_t stride, uint32_t format, GeRead read, GeWrite write, void *memory) {
    assert(g == &backend && front == &ge && address == 0x04000000 && stride == 512 && format == 3);
    assert(read == read_guest && write == write_guest && memory == pcs && !async_ends && !ends);
    ++shows;
    return show_result;
}
int ge_gxm_end(GeGxm *g) { assert(g == &backend); ++ends; return end_result; }
int ge_gxm_end_async(GeGxm *g, uint32_t *fence_out) {
    assert(g == &backend);
    ++async_ends;
    if (fence_out) *fence_out = ++mock_fence;
    return async_end_result;
}
int ge_gxm_present_surface(GeGxm *g, uint32_t display_address, const void **data, uint32_t *w, uint32_t *h, uint32_t *s) {
    assert(g == &backend && display_address == 0x04000000 && async_ends == 1);
    ++presents;
    *data = image;
    *w = 960;
    *h = 544;
    *s = 1024;
    return present_result;
}
int ge_gxm_pixels(GeGxm *g, unsigned w, unsigned h, const uint32_t **pixels, uint32_t *pitch) {
    assert(g == &backend && w == 960 && h == 544 && ends == 1);
    ++reads;
    *pixels = image;
    *pitch = 1024;
    return pixel_result;
}

static void reset_counters(void) {
    starts = ends = async_ends = resets = forgets = reads = presents = runs = 0;
    mock_fence = 0;
    run_index = 0;
    saves = restores = shows = show_result = 0;
    budget_left = pause_left = dropped = 0;
    failed_at = result = end_result = pixel_result = async_end_result = present_result = 0;
}

static int submit_legacy(uint32_t count) {
    starts = ends = resets = forgets = reads = runs = 0;
    run_index = 0;
    expected_pcs[0] = pcs[0];
    expected_pcs[1] = pcs[1];
    expected_stalls[0] = 0;
    expected_stalls[1] = 0;
    const uint32_t *pixels = image;
    uint32_t pitch = 1024;
    int rc = nativeres_ge_frame(&backend, &ge, pcs, count, read_guest, write_guest, (void *)pcs, &pixels, &pitch);
    if (rc) assert(!pixels && !pitch);
    else assert(pixels == image && pitch == 1024 && starts == 2 && ends == 1 && resets == 1 && forgets == 1 && reads == 1);
    return rc;
}

int main(void) {
    /* Legacy nativeres_ge_frame compatibility tests */
    reset_counters();
    assert(!submit_legacy(2));
    assert(submit_legacy(0) && !starts && !ends);
    assert(submit_legacy(65) && !starts && !ends);
    for (int rc = -1; rc <= 3; ++rc) {
        if (!rc) continue;
        reset_counters();
        failed_at = 1;
        result = rc;
        assert(submit_legacy(2) == rc && starts == 1 && ends == 1 && resets == 2 && forgets == 2 && !reads);
    }
    reset_counters();
    end_result = -17;
    assert(submit_legacy(2) == -17 && !reads);
    reset_counters();
    pixel_result = -25;
    assert(submit_legacy(2) == -25 && reads == 1);

    /* Persistent state without reset */
    reset_counters();
    expected_pcs[0] = 0x08800100;
    expected_stalls[0] = 0;
    NativeresGeStep simple = {NATIVERES_GE_STEP_START, 0x08800100, 0};
    const uint32_t *pixels = NULL;
    uint32_t pitch = 0;
    assert(!nativeres_ge_submit(&backend, &ge, &simple, 1, 0, 0, read_guest, write_guest, (void *)pcs, &pixels, &pitch));
    assert(resets == 0 && forgets == 0 && starts == 1 && ends == 1 && reads == 1 && pixels == image && pitch == 1024);

    /* State sync prefix + START with stall + RESUME to completion, plus budget & FINISH pause */
    reset_counters();
    expected_pcs[0] = 0x0BFFE000;
    expected_pcs[1] = 0x08800200;
    expected_stalls[0] = 0;
    expected_stalls[1] = 0x08800220;
    expected_stalls[2] = 0;
    budget_left = 2;
    pause_left = 1;
    NativeresGeStep stalled[2] = {
        {NATIVERES_GE_STEP_START, 0x08800200, 0x08800220},
        {NATIVERES_GE_STEP_RESUME, 0, 0},
    };
    assert(!nativeres_ge_submit(&backend, &ge, stalled, 2, 1, 0x0BFFE000, read_guest, write_guest, (void *)pcs, &pixels, &pitch));
    assert(resets == 1 && forgets == 1 && starts == 2 && run_index == 3 && runs == 6 && ends == 1 && reads == 1);
    assert(!dropped);

    /* A frame that ends inside a list drops the rest, so the next can start */
    reset_counters();
    expected_pcs[0] = 0x08800200;
    expected_stalls[0] = 0x08800220;
    assert(!nativeres_ge_submit(&backend, &ge, stalled, 1, 0, 0, read_guest, write_guest, (void *)pcs, &pixels, &pitch));
    assert(dropped == 1 && resets == 0 && forgets == 0 && ends == 1 && reads == 1);

    /* STEP_START with non-zero stall finishing early (rc==0), followed by trailing STEP_RESUME */
    reset_counters();
    expected_pcs[0] = 0x08800300;
    expected_stalls[0] = 0; /* mock returns 0 even though step passes non-zero stall */
    NativeresGeStep finish_early[2] = {
        {NATIVERES_GE_STEP_START, 0x08800300, 0x08800340},
        {NATIVERES_GE_STEP_RESUME, 0, 0x08800380},
    };
    assert(!nativeres_ge_submit(&backend, &ge, finish_early, 2, 0, 0, read_guest, write_guest, (void *)pcs, &pixels, &pitch));
    assert(resets == 0 && forgets == 0 && starts == 1 && run_index == 1 && runs == 1 && ends == 1 && reads == 1);

    /* Invalid step kind, zero START pc, and out-of-bounds step count */
    reset_counters();
    NativeresGeStep bad_kind = {99, 0x08800100, 0};
    assert(nativeres_ge_submit(&backend, &ge, &bad_kind, 1, 0, 0, read_guest, write_guest, (void *)pcs, &pixels, &pitch) == -1);
    assert(resets == 1 && forgets == 1 && !reads);

    reset_counters();
    NativeresGeStep bad_pc = {NATIVERES_GE_STEP_START, 0, 0};
    assert(nativeres_ge_submit(&backend, &ge, &bad_pc, 1, 0, 0, read_guest, write_guest, (void *)pcs, &pixels, &pitch) == -1);
    assert(resets == 1 && forgets == 1 && !reads);

    reset_counters();
    assert(nativeres_ge_submit(&backend, &ge, &simple, 513, 0, 0, read_guest, write_guest, (void *)pcs, &pixels, &pitch) == -1);
    assert(!starts && !ends);

    /* Nonblocking direct-presentation submission path */
    reset_counters();
    expected_pcs[0] = 0x08800400;
    expected_stalls[0] = 0;
    NativeresGeStep direct = {NATIVERES_GE_STEP_START, 0x08800400, 0};
    const void *surface = NULL;
    uint32_t w = 0, h = 0, s = 0, fence = 0;
    assert(!nativeres_ge_submit_present(&backend, &ge, &direct, 1, 0, 0, 0x04000000, 512, 3,
        read_guest, write_guest, (void *)pcs, &surface, &w, &h, &s, &fence));
    assert(surface == image && w == 960 && h == 544 && s == 1024 && fence == 1);
    assert(nativeres_ge_failure()->at == NATIVERES_GE_AT_NOTHING);
    assert(starts == 1 && async_ends == 1 && ends == 0 && presents == 1 && resets == 0 && forgets == 0);

    /* Direct-presentation failure ends synchronously and resets */
    reset_counters();
    expected_pcs[0] = 0x08800400;
    failed_at = 1;
    result = -7;
    surface = image;
    fence = 99;
    assert(nativeres_ge_submit_present(&backend, &ge, &direct, 1, 0, 0, 0x04000000, 512, 3,
        read_guest, write_guest, (void *)pcs, &surface, &w, &h, &s, &fence) == -7);
    /* What the reset clears is kept for the log */
    assert(nativeres_ge_failure()->at == NATIVERES_GE_AT_STEP && nativeres_ge_failure()->step == 0);
    assert(nativeres_ge_failure()->fault == 0x08801234 && nativeres_ge_failure()->stage == 7);
    assert(!surface && !fence && ends == 1 && async_ends == 0 && presents == 0 && resets == 1 && forgets == 1);

    /* Direct-presentation surface lookup failure resets */
    reset_counters();
    expected_pcs[0] = 0x08800400;
    expected_stalls[0] = 0;
    present_result = -25;
    surface = image;
    fence = 99;
    assert(nativeres_ge_submit_present(&backend, &ge, &direct, 1, 0, 0, 0x04000000, 512, 3,
        read_guest, write_guest, (void *)pcs, &surface, &w, &h, &s, &fence) == -25);
    assert(nativeres_ge_failure()->at == NATIVERES_GE_AT_SURFACE && !nativeres_ge_failure()->fault);
    assert(!surface && !fence && async_ends == 1 && presents == 1 && resets == 1 && forgets == 1);

    /* The shown buffer could not be brought up to date */
    reset_counters();
    expected_pcs[0] = 0x08800400;
    expected_stalls[0] = 0;
    show_result = -25;
    assert(nativeres_ge_submit_present(&backend, &ge, &direct, 1, 0, 0, 0x04000000, 512, 3,
        read_guest, write_guest, (void *)pcs, &surface, &w, &h, &s, &fence) == -25);
    assert(nativeres_ge_failure()->at == NATIVERES_GE_AT_SHOW && shows == 1);
    assert(!surface && !fence && ends == 1 && async_ends == 0 && presents == 0 && resets == 1 && forgets == 1);

    /* A screen that is switched off, or lies in main memory: the frame counts */
    static const uint32_t screens[3][3] = {{0x04000000, 0, 3}, {0, 512, 3}, {0x08800000, 512, 3}};
    for (unsigned i = 0; i < 3; ++i) {
        reset_counters();
        expected_pcs[0] = direct.pc;
        assert(nativeres_ge_submit_present(&backend, &ge, &direct, 1, 0, 0, screens[i][0], screens[i][1], screens[i][2],
            read_guest, write_guest, (void *)pcs, &surface, &w, &h, &s, &fence) == NATIVERES_GE_NOT_SHOWN);
        assert(nativeres_ge_failure()->at == NATIVERES_GE_AT_NOTHING);
        assert(!surface && !fence && !shows && async_ends == 1 && !ends && !presents && !resets && !forgets);
    }

    /* The state put aside between two lists and back after them */
    reset_counters();
    expected_pcs[0] = 0x08800400;
    expected_pcs[1] = 0x08800500;
    expected_stalls[0] = expected_stalls[1] = 0;
    NativeresGeStep dialog[4] = {
        {NATIVERES_GE_STEP_START, 0x08800400, 0},
        {NATIVERES_GE_STEP_SAVE, 2, 0},
        {NATIVERES_GE_STEP_START, 0x08800500, 0},
        {NATIVERES_GE_STEP_RESTORE, 2, 0},
    };
    assert(!nativeres_ge_submit_present(&backend, &ge, dialog, 4, 0, 0, 0x04000000, 512, 3,
        read_guest, write_guest, (void *)pcs, &surface, &w, &h, &s, &fence));
    assert(starts == 2 && saves == 1 && restores == 1 && shows == 1 && presents == 1);

    /* Memory that changes within a list: only changed textures need a new name */
    reset_counters();
    expected_pcs[0] = 0x08800400;
    expected_stalls[0] = 0x08800420;
    expected_stalls[1] = 0x08800440;
    expected_stalls[2] = 0;
    NativeresGeStep changing[5] = {
        {NATIVERES_GE_STEP_START, 0x08800400, 0x08800420},
        {NATIVERES_GE_STEP_MEMORY, 1, 0},
        {NATIVERES_GE_STEP_RESUME, 0, 0x08800440},
        {NATIVERES_GE_STEP_MEMORY, 2, 1},
        {NATIVERES_GE_STEP_RESUME, 0, 0},
    };
    versions_seen = names = 0;
    assert(!nativeres_ge_submit_present(&backend, &ge, changing, 5, 0, 0, 0x04000000, 512, 3,
        read_guest, write_guest, (void *)pcs, &surface, &w, &h, &s, &fence));
    assert(runs == 3 && versions_seen == 012 && names == 2 && changes == 1 && nativeres_ge_memory_version() == 2);
    return 0;
}
