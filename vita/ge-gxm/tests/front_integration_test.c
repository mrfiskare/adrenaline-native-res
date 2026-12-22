/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host integration test linking directly against ge-gxm's real libgefront.a.
 * Exercises persistent GE state across consecutive frames, stall/resume,
 * and state-sync prefix list execution after ge_reset. */
#include "ge.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RAM_BASE 0x08000000u
#define RAM_SIZE (2u * 1024u * 1024u)

static uint8_t ram[RAM_SIZE];
static unsigned draw_calls;
static unsigned total_vertices;
static uint32_t last_scissor[4];

static void put_words(uint32_t addr, const uint32_t *words, size_t count) {
    assert(addr >= RAM_BASE && addr - RAM_BASE + count * 4 <= RAM_SIZE);
    memcpy(ram + (addr - RAM_BASE), words, count * 4);
}

static const uint8_t *read_mem(void *user, uint32_t addr, uint32_t bytes) {
    (void)user;
    if (addr < RAM_BASE || addr - RAM_BASE + bytes > RAM_SIZE) return NULL;
    return ram + (addr - RAM_BASE);
}

static const uint8_t *read_nothing(void *user, uint32_t addr, uint32_t bytes) {
    (void)user; (void)addr; (void)bytes;
    return NULL;
}

static uint8_t *write_mem(void *user, uint32_t addr, uint32_t bytes) {
    (void)user;
    if (addr < RAM_BASE || addr - RAM_BASE + bytes > RAM_SIZE) return NULL;
    return ram + (addr - RAM_BASE);
}

static int on_draw(void *user, const GeVertex *v, uint32_t count, const uint16_t *indices, uint32_t index_count, const GeRaster *r) {
    (void)user;
    (void)v; (void)indices; (void)index_count;
    ++draw_calls;
    total_vertices += count;
    memcpy(last_scissor, r->scissor, sizeof(last_scissor));
    return 0;
}

static uint32_t cmd(uint8_t op, uint32_t data) {
    return ((uint32_t)op << 24) | (data & 0x00FFFFFFu);
}

int main(void) {
    assert(ge_accepts(cmd(0x9C, 0)));
    assert(ge_accepts(cmd(0xD5, (271u << 10) | 479u)));
    assert(!ge_accepts(cmd(0x15, 0x1234u)));

    Ge *ge = ge_create();
    assert(ge != NULL);

    /* Vertex buffer: 3 through-mode float vertices (3*4 bytes each = 12 bytes/vert). */
    const uint32_t verts_addr = RAM_BASE + 0x2000u;
    const float tri[9] = {
        0.0f, 0.0f, 0.0f,
        64.0f, 0.0f, 0.0f,
        0.0f, 64.0f, 0.0f,
    };
    put_words(verts_addr, (const uint32_t *)tri, 9);

    /* Startup list sets framebuffer, scissor (320x200), vertex type (through + float pos). */
    const uint32_t init_pc = RAM_BASE + 0x1000u;
    const uint32_t init_list[] = {
        cmd(0x9C, 0x000000u),                    /* FRAMEBUFFER_POINTER = 0x04000000 */
        cmd(0x9D, 0x000200u),                    /* stride = 512 */
        cmd(0xD2, 3u),                           /* ABGR8888 */
        cmd(0x16, (271u << 10) | 479u),          /* REGION_2 */
        cmd(0xD4, 0u),                           /* SCISSOR_1 = (0,0) */
        cmd(0xD5, (199u << 10) | 319u),          /* SCISSOR_2 = (319,199) */
        cmd(0x12, 0x00800180u),                  /* VERTEX_TYPE: through, float pos */
        cmd(0x0F, 0u),                           /* FINISH */
        cmd(0x0C, 0u),                           /* END */
    };
    put_words(init_pc, init_list, sizeof(init_list) / sizeof(init_list[0]));

    assert(ge_start(ge, init_pc) == 0);
    assert(ge_run_memory(ge, 0, 1024, read_mem, write_mem, on_draw, NULL) == 0);
    assert(draw_calls == 0);

    /* Frame 0 & Frame 1 draw WITHOUT resetting GE state or re-specifying scissor. */
    const uint32_t draw_pc = RAM_BASE + 0x1100u;
    const uint32_t stall_mid = draw_pc + 8;
    const uint32_t draw_list[] = {
        cmd(0x10, (verts_addr >> 8) & 0x0F0000u),
        cmd(0x01, verts_addr & 0x00FFFFFFu),
        cmd(0x04, (3u << 16) | 3u),              /* PRIM TRIANGLES, 3 verts */
        cmd(0x0F, 0u),
        cmd(0x0C, 0u),
    };
    put_words(draw_pc, draw_list, sizeof(draw_list) / sizeof(draw_list[0]));

    /* Frame 0 with stall/resume. */
    assert(ge_start(ge, draw_pc) == 0);
    assert(ge_run_memory(ge, stall_mid, 1024, read_mem, write_mem, on_draw, NULL) == 1);
    assert(draw_calls == 0);
    assert(ge_run_memory(ge, 0, 1024, read_mem, write_mem, on_draw, NULL) == 0);
    assert(draw_calls == 1 && total_vertices == 3);
    assert(last_scissor[2] == 319 && last_scissor[3] == 199);

    /* Frame 1 continues with persistent GE state. */
    assert(ge_start(ge, draw_pc) == 0);
    assert(ge_run_memory(ge, 0, 1024, read_mem, write_mem, on_draw, NULL) == 0);
    assert(draw_calls == 2 && total_vertices == 6);
    assert(last_scissor[2] == 319 && last_scissor[3] == 199);

    /* Reset, then replay init_pc as a state-sync prefix list before draw_pc. */
    ge_reset(ge);
    assert(ge_start(ge, init_pc) == 0);
    assert(ge_run_memory(ge, 0, 1024, read_mem, write_mem, on_draw, NULL) == 0);
    assert(ge_start(ge, draw_pc) == 0);
    assert(ge_run_memory(ge, 0, 1024, read_mem, write_mem, on_draw, NULL) == 0);
    assert(draw_calls == 3 && total_vertices == 9);
    assert(last_scissor[2] == 319 && last_scissor[3] == 199);

    /* A list left open keeps the next from starting until a failed run ends it
     * (frame.c does this when a frame ends inside a list); registers stay. */
    assert(ge_start(ge, draw_pc) == 0);
    assert(ge_run_memory(ge, stall_mid, 1024, read_mem, write_mem, on_draw, NULL) == 1);
    assert(ge_start(ge, stall_mid) < 0);
    assert(ge_run(ge, 0, 1, read_nothing, on_draw, NULL) < 0);
    assert(ge_start(ge, stall_mid) == 0);
    assert(ge_run_memory(ge, 0, 1024, read_mem, write_mem, on_draw, NULL) == 0);
    assert(draw_calls == 4 && total_vertices == 12);
    assert(last_scissor[2] == 319 && last_scissor[3] == 199);

    ge_destroy(ge);
    printf("front_integration_test: ok (draws=%u verts=%u)\n", draw_calls, total_vertices);
    return 0;
}
