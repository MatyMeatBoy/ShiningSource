/* Two versions of runtime/core/ppu.c draw the same: pixels, "still" map and status display layer, over made-up video
 * states (windows of every kind, blends, fades, sprites, field maps, wide and tall views, registers per line).
 *   git show OLD:runtime/core/ppu.c > /tmp/old.c
 *   F="-O2 -w -fno-strict-aliasing -fwrapv -fsigned-char -Iruntime/include -Iruntime/core"
 *   gcc $F -c /tmp/old.c -o /tmp/a.o && objcopy --prefix-symbols=a_ /tmp/a.o
 *   gcc $F -c runtime/core/ppu.c -o /tmp/b.o && objcopy --prefix-symbols=b_ /tmp/b.o
 *   gcc $F tools/tests/test_ppu_same.c /tmp/a.o /tmp/b.o -o /tmp/t && /tmp/t 3000
 * The last lines time a scene change's black frame and a plain one (this machine's times, not the console's). */
#define _GNU_SOURCE
#include "shiningsource/runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

static unsigned long frame_number = 100;
static int per_line, frontend;
static uint8_t lines[160][SS_LINE_REGISTERS];
static unsigned seed = 1;
static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8 & 0xFFFFFF; }

#define SIDE(P) \
    void P##ss_ppu_render(uint32_t *, int, const struct ss_view *); \
    const uint8_t *P##ss_ppu_still(void); \
    void P##ss_ppu_hud_layer(int); \
    const uint32_t *P##ss_ppu_hud(void); \
    void P##ss_sprite_world_mark(uint32_t, uint32_t); \
    void P##ss_sprite_hud_mark(uint32_t, uint32_t); \
    void P##ss_sprite_world_reset(void); \
    unsigned long P##ss_frame_number(void) { return frame_number; } \
    const uint8_t *P##ss_line_registers(int y) { return per_line ? lines[y] : NULL; } \
    int P##ss_frontend_picture(void) { return frontend; } \
    void P##ss_plat_parallel(void (*work)(void *, int), void *context, int count) { for (int i = 0; i < count; i++) work(context, i); } \
    void *P##memset(void *a, int b, size_t c) { return memset(a, b, c); } \
    void *P##memcpy(void *a, const void *b, size_t c) { return memcpy(a, b, c); } \
    void *P##memmove(void *a, const void *b, size_t c) { return memmove(a, b, c); } \
    char *P##getenv(const char *name) { return getenv(name); } \
    void P##__stack_chk_fail(void) { abort(); }
SIDE(a_)
SIDE(b_)

#define IO ((uint8_t *)(uintptr_t)SS_IO)
static void w16(uint8_t *io, int at, unsigned v) { io[at] = (uint8_t)v; io[at + 1] = (uint8_t)(v >> 8); }
static uint16_t map[4][128 * 128];
static uint32_t pa[SS_MAX_VIEW_W * SS_MAX_VIEW_H], pb[SS_MAX_VIEW_W * SS_MAX_VIEW_H];

static void registers(uint8_t *io, int kind)
{
    unsigned mode = rnd() % 8 ? 0 : 1 + rnd() % 2;
    w16(io, 0, mode | (rnd() & 0x40) | (rnd() % 5 ? 0x1000 : 0) | (rnd() & 0x0F00) | (kind ? (rnd() & 7) << 13 : 0));
    for (int n = 0; n < 4; n++) {
        w16(io, 8 + n * 2, rnd() & 0xDF8F);
        w16(io, 16 + n * 4, rnd()); w16(io, 18 + n * 4, rnd());
    }
    for (int at = 0x20; at < 0x40; at += 2) w16(io, at, rnd() % 3 ? (at & 6 ? 0 : 0x100) : rnd());
    for (int at = 0x40; at < 0x48; at += 2) w16(io, at, rnd() % 4 ? rnd() : at < 0x44 ? 240 : 160);
    w16(io, 0x48, rnd() % 3 ? rnd() : 0); w16(io, 0x4A, rnd() % 3 ? rnd() : 0x3F3F);
    w16(io, 0x50, rnd() % 4 ? rnd() & 0x3FFF : 0); w16(io, 0x52, rnd() & 0x1F1F); w16(io, 0x54, rnd() & 31);
    if (kind == 2) {                    /* the game's scene change: a window over everything, nothing let through */
        w16(io, 0, (io[0] | io[1] << 8) & 0x1F40 | 0x2000);
        w16(io, 0x40, 240); w16(io, 0x44, 160); w16(io, 0x48, 0); w16(io, 0x4A, 0x3F3F);
    }
}

static void view_make(struct ss_view *v, int size)
{
    static const int sizes[5][2] = { { 240, 160 }, { 284, 160 }, { 320, 240 }, { 480, 160 }, { 320, 160 } };
    memset(v, 0, sizeof *v);
    v->width = sizes[size][0]; v->height = sizes[size][1];
    v->shift_y = (v->height - 160) / 2;
    v->shift = (v->width - 240) / 2;
    v->hud_rows = rnd() % 2 ? 56 : 0;
    v->hud_right = v->width;
    v->world = rnd() % 3 != 0;
    v->transparent_outside = rnd() % 2;
    v->menu_background = !v->world && rnd() % 4 == 0;
    if (rnd() % 3 == 0) { v->map_top = rnd() % 40; v->map_bottom = v->height - rnd() % 40; }
    if (v->world) {
        v->shift += (int)(rnd() % 41) - 20;
        if (rnd() % 3 == 0) { v->hud_left = rnd() % (v->width - 239); v->hud_right = v->hud_left + 240; }
        for (int n = 0; n < 4; n++)
            if (rnd() % 2) {
                v->bg[n].map = map[n]; v->bg[n].width = v->bg[n].height = 128;
                v->bg[n].scroll_x = rnd() % 700; v->bg[n].scroll_y = rnd() % 700;
            }
    }
}

static void sprites(void)
{
    uint16_t *oam = (uint16_t *)(uintptr_t)SS_OAM;
    for (int i = 0; i < 128; i++) {
        oam[i * 4] = (uint16_t)((rnd() & 0xE3FF) | (rnd() % 3 ? 0 : (rnd() % 3) << 10));
        oam[i * 4 + 1] = (uint16_t)rnd(); oam[i * 4 + 2] = (uint16_t)rnd(); oam[i * 4 + 3] = (uint16_t)rnd();
    }
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }

int main(int argc, char **argv)
{
    int rounds = argc > 1 ? atoi(argv[1]) : 1000, windows = 0, lit = 0;
    struct ss_view v;
    static const uint32_t at[4] = { SS_IO, SS_PALETTE, SS_VRAM, SS_OAM };
    for (int i = 0; i < 4; i++)
        if (mmap((void *)(uintptr_t)at[i], 0x20000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) return 2;
    for (int round = 0; round < rounds; round++) {
        uint8_t *vram = (uint8_t *)(uintptr_t)SS_VRAM;
        int kind = rnd() % 4, sparse = rnd() % 3;
        if (kind == 3) kind = 1;
        if (round % 20 == 0) {
            for (int i = 0; i < 0x18000; i++) vram[i] = sparse && rnd() % 4 ? 0 : (uint8_t)rnd();
            for (int i = 0; i < 0x400; i += 2) w16((uint8_t *)(uintptr_t)SS_PALETTE, i, rnd());
            for (int n = 0; n < 4; n++) for (int i = 0; i < 128 * 128; i++) map[n][i] = (uint16_t)rnd();
        }
        if (round % 3 == 0) sprites();
        else                            /* some come and go every other frame: the alternating sprites */
            for (int i = 0; i < 40; i++) ((uint16_t *)(uintptr_t)SS_OAM)[i * 4] ^= 0x0200;
        if (round % 6 == 0 || kind == 2) {
            registers(IO, kind);
            for (int y = 0; y < 160; y++) {
                if (y % 37 == 0) registers(lines[0], kind);
                memcpy(lines[y], lines[0], SS_LINE_REGISTERS);
            }
            per_line = rnd() % 4 == 0; frontend = rnd() % 5 == 0;
            view_make(&v, rnd() % 5);
            int hud = rnd() % 4 == 0;
            a_ss_ppu_hud_layer(hud); b_ss_ppu_hud_layer(hud);
        }
        a_ss_sprite_world_reset(); b_ss_sprite_world_reset();
        a_ss_sprite_world_mark(20, 90); b_ss_sprite_world_mark(20, 90);
        a_ss_sprite_hud_mark(0, 20); b_ss_sprite_hud_mark(0, 20);
        frame_number++;
        a_ss_ppu_render(pa, v.width, &v);
        b_ss_ppu_render(pb, v.width, &v);
        size_t n = (size_t)v.width * (size_t)v.height;
        const uint32_t *ha = a_ss_ppu_hud(), *hb = b_ss_ppu_hud();
        if (memcmp(pa, pb, n * 4) || memcmp(a_ss_ppu_still(), b_ss_ppu_still(), n) || !ha != !hb || (ha && memcmp(ha, hb, 240 * SS_HUD_ROWS * 4))) {
            printf("round %d: DIFFERENT (view %dx%d, dispcnt %04X)\n", round, v.width, v.height, IO[0] | IO[1] << 8);
            return 1;
        }
        windows += (IO[1] & 0xE0) != 0;
        for (size_t i = 0; i < n; i += 97) if (pa[i] & 0xFFFFFF) { lit++; break; }
    }
    printf("%d frames the same, %d with windows, %d not black\n", rounds, windows, lit);
    per_line = frontend = 0;
    a_ss_ppu_hud_layer(0); b_ss_ppu_hud_layer(0);
    seed = 7; view_make(&v, 2);
    v.world = 1; v.hud_left = 0; v.hud_right = 320; v.map_top = 0; v.map_bottom = 240;
    for (int black = 0; black < 2; black++) {
        double best[2] = { 1e9, 1e9 };
        memset(IO, 0, 0x60);
        w16(IO, 0, 0x1F40 | (black ? 0x2000 : 0)); w16(IO, 0x40, 240); w16(IO, 0x44, 160); w16(IO, 0x4A, 0x3F3F);
        for (int n = 0; n < 4; n++) w16(IO, 8 + n * 2, n | n << 2 | (24 + n) << 8);
        for (int k = 0; k < 200; k++) {
            frame_number++;
            double t0 = now(); a_ss_ppu_render(pa, 320, &v);
            double t1 = now(); b_ss_ppu_render(pb, 320, &v);
            double t2 = now();
            if (t1 - t0 < best[0]) best[0] = t1 - t0;
            if (t2 - t1 < best[1]) best[1] = t2 - t1;
        }
        if (memcmp(pa, pb, 320 * 240 * 4)) return 1;
        printf("%s: %.0f us before, %.0f us now (one thread, this machine)\n", black ? "hidden by the window" : "plain", best[0], best[1]);
    }
    return 0;
}
