// SPDX-License-Identifier: GPL-3.0-or-later
// Can effect pictures be saved from video memory in the middle of a PSP frame, by the graphics engine (GE)
// itself? Games draw several effect pictures into the same video memory within one frame, so KZODG has to
// copy each to RAM before the next one covers it. This draws such a frame: small pictures one after another
// at the same place, each used in the main picture, and checks every copy, the main picture and the time.
//   inline   the copy commands are part of the list
//   spliced  the list is finished without them; then two words of it are replaced by a call to a snippet that
//            holds those two words and the copy, as KZODG would do to a game's list
// User mode only. Video memory from 0x04000000 to 0x041a0000, never 0x04200000 or above. Writes one file,
// ms0:/PSP/GAME/KZODGCOPY/result.txt, a line after each step. Every wait ends after a second.
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspkernel.h>
#include <psppower.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

PSP_MODULE_INFO("KzodgMidCopy", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define LOG "ms0:/PSP/GAME/KZODGCOPY/result.txt"
#define SLOTS 6
#define MAIN 0x000000u  // 480x272, 512 wide, 32 bits
#define DEPTH 0x110000u // never written
#define SMALL 0x154000u // five pictures of 64x32: 8 KiB each, all here
#define LARGE 0x160000u // one of 256x256: 256 KiB
#define LIST_WORDS (96 * 1024)

typedef struct { unsigned color; short x, y, z, pad; } Cell;
typedef struct { unsigned short u, v; short x, y, z; } Textured;
typedef enum { NONE, INLINE, INLINE_SYNC, SPLICED } How;

static unsigned __attribute__((aligned(64))) list[LIST_WORDS];
static unsigned __attribute__((aligned(64))) snippets[SLOTS][16];
static unsigned __attribute__((aligned(64))) saved[SLOTS][256 * 256];
static unsigned __attribute__((aligned(64))) picture[512 * 272], plain[512 * 272];
static unsigned marks[SLOTS];

static void line(const char *format, ...) {
    char text[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(text, sizeof(text) - 1, format, args);
    va_end(args);
    if (n > (int)sizeof(text) - 2) n = sizeof(text) - 2;
    text[n++] = '\n';
    int fd = sceIoOpen(LOG, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd >= 0) {
        sceIoWrite(fd, text, n);
        sceIoClose(fd);
    }
}

// Runs the finished list and gives its time in microseconds, or -1 after a second.
static int run(void) {
    sceKernelDcacheWritebackInvalidateAll();
    unsigned start = sceKernelGetSystemTimeLow();
    int id = sceGeListEnQueue(list, NULL, -1, NULL);
    if (id < 0) return id;
    while (sceGeListSync(id, 1) != 0)
        if (sceKernelGetSystemTimeLow() - start > 1000000) {
            sceGeBreak(1, NULL);
            return -1;
        }
    int us = sceKernelGetSystemTimeLow() - start;
    sceKernelDcacheWritebackInvalidateAll();
    return us;
}

static int width(int slot) { return slot == SLOTS - 1 ? 256 : 64; }
static int height(int slot) { return slot == SLOTS - 1 ? 256 : 32; }
static unsigned place(int slot) { return slot == SLOTS - 1 ? LARGE : SMALL; }
static unsigned shade(int turn, int slot, int x, int y) {
    return (((unsigned)(turn * 7 + slot + 1) * 2654435761u) ^ ((unsigned)(y * 32 + x + 1) * 0x9e3779u)) & 0xffffff;
}

static void target(unsigned at, int stride, int w, int h) {
    sceGuDrawBufferList(GU_PSM_8888, (void *)at, stride);
    sceGuScissor(0, 0, w, h);
}
static void flat(int w, int h, unsigned color) {
    Cell *v = sceGuGetMemory(2 * sizeof(Cell));
    v[0] = (Cell){color, 0, 0, 0, 0};
    v[1] = (Cell){color, w, h, 0, 0};
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
}
// Eight blended layers keep the GE busy; the last draw gives every 8x8 cell its color, right before the copy.
static void effect(int turn, int slot) {
    const int w = width(slot), h = height(slot);
    target(place(slot), w, w, h);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuEnable(GU_BLEND);
    for (int i = 0; i < 8; i++) flat(w, h, 0x40000000u | (unsigned)i * 0x102030u);
    sceGuDisable(GU_BLEND);
    const int cells = w / 8 * (h / 8);
    Cell *v = sceGuGetMemory(cells * 2 * sizeof(Cell));
    for (int i = 0; i < cells; i++) {
        const int x = i % (w / 8), y = i / (w / 8);
        const unsigned color = 0xff000000u | shade(turn, slot, x, y);
        v[2 * i] = (Cell){color, x * 8, y * 8, 0, 0};
        v[2 * i + 1] = (Cell){color, x * 8 + 8, y * 8 + 8, 0, 0};
    }
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, cells * 2, 0, v);
}
static void use(int slot) {
    const int w = width(slot), h = height(slot);
    sceGuTexFlush();
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexMode(GU_PSM_8888, 0, 0, 0);
    sceGuTexImage(0, w, h, w, (void *)(0x04000000u | place(slot)));
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    Textured *v = sceGuGetMemory(2 * sizeof(Textured));
    const int x = slot == SLOTS - 1 ? 200 : 8 + 70 * (slot % 2), y = slot == SLOTS - 1 ? 8 : 8 + 40 * (slot / 2);
    v[0] = (Textured){0, 0, x, y, 0};
    v[1] = (Textured){w, h, x + w, y + h, 0};
    sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
}

static int transfer(unsigned *to, int slot, int sync) {
    const unsigned from = 0x04000000u | place(slot), ram = (unsigned)saved[slot];
    const unsigned w = width(slot), h = height(slot);
    int n = 0;
    to[n++] = 0xb2000000u | (from & 0xfffff0u);
    to[n++] = 0xb3000000u | (from >> 24 & 15u) << 16 | w;
    to[n++] = 0xb4000000u | (ram & 0xfffff0u);
    to[n++] = 0xb5000000u | (ram >> 24 & 15u) << 16 | w;
    to[n++] = 0xeb000000u;
    to[n++] = 0xec000000u;
    to[n++] = 0xee000000u | (h - 1) << 10 | (w - 1);
    to[n++] = 0xea000001u;
    if (sync) to[n++] = 0xcb000000u;
    return n;
}

static void build(int turn, How how) {
    sceGuStart(GU_SEND, list);
    sceGuDepthBuffer((void *)DEPTH, 512);
    sceGuOffset(0, 0);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDepthMask(1);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_FOG);
    sceGuDisable(GU_DITHER);
    sceGuDisable(GU_CULL_FACE);
    sceGuDisable(GU_LIGHTING);
    sceGuShadeModel(GU_FLAT);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuSendCommandi(21, 0);
    sceGuSendCommandi(22, 271 << 10 | 479);
    target(MAIN, 512, 480, 272);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_BLEND);
    flat(480, 272, 0xff203040);
    for (int slot = 0; slot < SLOTS; slot++) {
        effect(turn, slot);
        if (how == INLINE || how == INLINE_SYNC) {
            unsigned words[16];
            const int n = transfer(words, slot, how == INLINE_SYNC);
            for (int i = 0; i < n; i++) sceGuSendCommandi(words[i] >> 24, words[i] & 0xffffff);
        }
        marks[slot] = sceGuCheckList() / 4; // here the next words set the target back
        target(MAIN, 512, 480, 272);
        use(slot);
    }
    sceGuFinish();
}

// Follows the list as the GE would, and puts a call to a snippet at each mark.
static int splice(void) {
    unsigned at = 0, base = 0;
    int slot = 0;
    for (int steps = 0; steps < LIST_WORDS && slot < SLOTS; steps++) {
        if (at >= LIST_WORDS - 1) return -1;
        if (at == marks[slot]) {
            const unsigned a = list[at] >> 24, b = list[at + 1] >> 24, to = (unsigned)snippets[slot];
            if ((a >= 0x08 && a <= 0x10) || (b >= 0x08 && b <= 0x10) || a == 0x04 || b == 0x04) return -2;
            unsigned *s = snippets[slot];
            int n = transfer(s, slot, 0);
            s[n++] = 0x10000000u | base;
            s[n++] = list[at];
            s[n++] = list[at + 1];
            s[n++] = 0x0b000000u;
            list[at] = 0x10000000u | (to >> 8 & 0x0f0000u);
            list[at + 1] = 0x0a000000u | (to & 0xfffffcu);
            at += 2;
            slot++;
            continue;
        }
        const unsigned word = list[at];
        if (word >> 24 == 0x10) base = word & 0xffffff;
        if (word >> 24 == 0x08) at = (((base << 8 & 0x0f000000u) | (word & 0xfffffc)) - ((unsigned)list & 0x0fffffff)) / 4;
        else at++;
    }
    return slot == SLOTS ? 0 : -3;
}

static int wrong_pixels(int turn, int slot) {
    const int w = width(slot), h = height(slot);
    int wrong = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) wrong += (saved[slot][y * w + x] & 0xffffff) != shade(turn, slot, x / 8, y / 8);
    return wrong;
}
static void read_main(unsigned *to) {
    const volatile unsigned *from = (const volatile unsigned *)0x44000000u;
    for (int i = 0; i < 512 * 272; i++) to[i] = i % 512 < 480 ? from[i] & 0xffffff : 0;
}

#define TURNS 60
static void test(const char *name, How how) {
    static int wrong[SLOTS];
    int best = 0x7fffffff, base = 0x7fffffff, other = 0;
    memset(wrong, 0, sizeof wrong);
    line("TEST %s starting", name);
    for (int turn = 0; turn < TURNS; turn++) {
        build(turn, NONE);
        int us = run();
        if (us < 0) { line("TEST %s plain list failed %d", name, us); return; }
        if (us < base) base = us;
        const int look = turn % 10 == 0;
        if (look) read_main(plain);
        for (int slot = 0; slot < SLOTS; slot++) memset(saved[slot], 0x5a, width(slot) * height(slot) * 4);
        build(turn, how);
        if (how == SPLICED && (us = splice()) != 0) { line("TEST %s splice failed %d", name, us); return; }
        us = run();
        if (us < 0) { line("TEST %s failed %d turn=%d", name, us, turn); return; }
        if (us < best) best = us;
        if (look) {
            read_main(picture);
            for (int i = 0; i < 512 * 272; i++) other += picture[i] != plain[i];
        }
        for (int slot = 0; slot < SLOTS; slot++) wrong[slot] += wrong_pixels(turn, slot);
    }
    line("TEST %s turns=%d wrong_pixels=%d,%d,%d,%d,%d,%d main_differs=%d", name, TURNS, wrong[0], wrong[1], wrong[2], wrong[3], wrong[4], wrong[5], other);
    line("TIME %s us=%d without_copies=%d bytes=%d", name, best, base, 5 * 64 * 32 * 4 + 256 * 256 * 4);
}

int main(void) {
    sceIoRemove(LOG);
    line("MIDCOPY 1 cpu=%d bus=%d edram=%x", scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt(), sceGeEdramGetSize());
    sceGuInit();
    sceGuStart(GU_DIRECT, list);
    sceGuDispBuffer(480, 272, (void *)MAIN, 512);
    sceGuFinish();
    sceGuSync(0, 0);
    sceGuDisplay(GU_TRUE);
    scePowerSetClockFrequency(333, 333, 166);
    line("CLOCK cpu=%d bus=%d", scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt());
    test("inline", INLINE);
    test("inline_sync", INLINE_SYNC);
    test("spliced", SPLICED);
    line("DONE");
    sceKernelDelayThread(2 * 1000000);
    sceKernelExitGame();
    return 0;
}
