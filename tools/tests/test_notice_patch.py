"""A notice on the framebuffer's direct path (kept as a drawing and blended over each picture: notice_patches,
ss_fb_patch_write) against the same notice drawn by SDL's software renderer (draw_notice), pixel by pixel, at every
frame of its life. The functions are taken from plat_sdl.c as they are; the typeface is made up. No window, no ROM.

  python tools/tests/test_notice_patch.py [--reference OTHER_plat_sdl.c] [--time]

--reference: draw_notice is also compared with the one in that file (it must not differ at all).
--time: relative cost on this machine of the renderer's band and of the patches."""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
ROOT = Path(__file__).resolve().parents[2]

SIDE = r'''
#include "shiningsource/fbdev.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-variable"
#define SS_REBASED_HOST 1
#define SS_FB_HOST 1
#define ss_plat_notice NAME_OF(SIDE_NAME)
#define NAME_OF(side) NAME_OF_(side)
#define NAME_OF_(side) notice_##side
#include "api.h"
static SDL_Surface *fb_surface;
static SDL_Renderer *renderer;
static SDL_Texture *font_texture, *notice_texture, *notice_target, *decor_texture, *texture;
static int font_state, texture_remade, canvas_w = CW, canvas_h = CH, overlay_darkness;
static char overlay_text[80];
#define ss_fb_width() SW
#define ss_fb_height() SH
static const char *ui_text(const char *a, const char *b, const char *c, const char *d, const char *e) { return a; }
static int ss_font_rom_read(const char *path, uint8_t *out)
{
    unsigned seed = 7;
    if (made_up_dots)
        return 0;
    memset(out, 0, 32768);
    for (int cell = 0; cell < 256; cell++)
        for (int y = 2; cell != 0x50 && y < 14; y++)
            for (int x = 0; x < 7; x++) {
                int value = (seed = seed * 1103515245u + 12345u) >> 16 & 3;     /* 0 nothing, 1 letter, 3 outline */
                if (value != 2)
                    out[cell * 128 + y * 4 + x / 2] |= (uint8_t)(value << (x & 1 ? 4 : 0));
            }
    return 1;
}
@BODY@
static void start(void)
{
    fb_surface = SDL_CreateSurface(SW, SH, SDL_PIXELFORMAT_XRGB8888);
    renderer = SDL_CreateSoftwareRenderer(fb_surface);
    SDL_SetRenderLogicalPresentation(renderer, CW, CH, SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
    decor_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, CW, CH);
    SDL_SetTextureScaleMode(decor_texture, SDL_SCALEMODE_NEAREST);
    SDL_SetTextureBlendMode(decor_texture, SDL_BLENDMODE_NONE);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 480, 320);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    SDL_UpdateTexture(decor_texture, NULL, decor, CW * 4);
}
/* what fb_compose_band has the renderer do before the notice */
static void base(int rows)
{
    SDL_Rect frame = { 0, 0, RW, RH }, clip = { 0, 0, CW, rows };
    SDL_FRect from = { 0, 0, RW, RH }, to = { RX, RY, RW, RH };
    SDL_UpdateTexture(texture, &frame, picture, RW * 4);
    SDL_SetRenderClipRect(renderer, rows ? &clip : NULL);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderTexture(renderer, decor_texture, NULL, NULL);
    SDL_RenderTexture(renderer, texture, &from, &to);
}
static void flush(void) { SDL_SetRenderClipRect(renderer, NULL); SDL_FlushRenderer(renderer); }
static uint32_t *pixels(void) { return fb_surface->pixels; }
static void draw(void) { draw_notice(0, 0, CW); }
static int count(void) { return notice_count; }
static int age(void) { return notice_age; }
static int rows(void) { return notice_box_rows() + 4; }
#ifdef PATCHES
static int patches(struct ss_fb_patch *patch) { return notice_patches(patch); }
static void next(void) { notice_next(notice_sheet.layout.frames); }
#else
static int patches(struct ss_fb_patch *patch) { return 0; }
static void next(void) {}
#endif
const struct side SIDE_NAME = { start, base, flush, pixels, ss_plat_notice, draw, count, age, rows, patches, next };
'''

API = r'''
enum { CW = 320, CH = 240, SW = 640, SH = 480, RX = 40, RY = 24, RW = 240, RH = 192 };
extern uint32_t decor[CW * CH], picture[RW * RH];
extern int made_up_dots;
struct side {
    void (*start)(void); void (*base)(int rows); void (*flush)(void); uint32_t *(*pixels)(void);
    void (*notice)(const char *, const char *, int, const uint32_t *, int); void (*draw)(void);
    int (*count)(void), (*age)(void), (*rows)(void);
    int (*patches)(struct ss_fb_patch *); void (*next)(void);
};
'''

MAIN = r'''
#include "shiningsource/fbdev.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include "api.h"
uint32_t decor[CW * CH], picture[RW * RH];
int made_up_dots;
extern const struct side drawn, patched;
#ifdef REFERENCE
extern const struct side reference;
#endif
static uint32_t page[SW * SH], under[SW * SH], icon[64 * 64];
static unsigned seed = 1;
static unsigned any(void) { return (seed = seed * 1103515245u + 12345u) >> 8; }
static int bad;

static void ground_set(struct ss_fb_ground *g)
{
    *g = (struct ss_fb_ground){ .decor = decor, .pixels = picture, .canvas_w = CW, .scale = 2, .stride = RW, .x = RX, .y = RY, .w = RW, .h = RH };
}

/* `hud`: that many rows of the screen under the notice are a composed picture's, with detail of one screen pixel */
static void run(const char *name, const char *heading, const char *text, int rebel, int size, int hud)
{
    long count[2][5] = {{0}};
    int most[2] = {0}, frames = 0, solid_frames = 0;
    drawn.notice(heading, text, rebel, size ? icon : NULL, size);
    patched.notice(heading, text, rebel, size ? icon : NULL, size);
#ifdef REFERENCE
    reference.notice(heading, text, rebel, size ? icon : NULL, size);
#endif
    while (drawn.count()) {
        struct ss_fb_patch patch[2];
        struct ss_fb_ground ground;
        int n, fading;
        for (int i = frames % 7; i < RW * RH; i += 7)       /* another picture every frame, some of it see-through */
            picture[i] = any() << 8 ^ any() | (any() & 7 ? 0xFF000000u : 0);
        /* the same picture under both: only the notice is compared */
        ground_set(&ground);
        ss_fb_canvas_blit((uint8_t *)page, SW * 4, SS_FB_XRGB8888, 2, 1, decor, CW, CH, picture, RW, RX, RY, RW, RH);
        for (int i = 0; i < hud * SW; i++)
            page[i] = any() | 0xFF000000u;
        memcpy(under, page, sizeof under);
        memcpy(drawn.pixels(), under, sizeof under);
        drawn.draw();
        drawn.flush();
#ifdef REFERENCE
        memcpy(reference.pixels(), under, sizeof under);
        reference.draw();
        reference.flush();
        for (int i = 0; i < SW * SH; i++)
            if ((reference.pixels()[i] ^ drawn.pixels()[i]) & 0xFFFFFF) {
                printf("%s: frame %d differs from the reference at %d,%d\n", name, frames, i % SW, i / SW);
                bad = 1;
                break;
            }
        if (reference.count() != drawn.count() || reference.age() != drawn.age()) { printf("%s: another length\n", name); bad = 1; return; }
#endif
        if (hud) {
            ground.composed = under; ground.composed_pitch = SW; ground.composed_rows = hud;
        }
        n = patched.patches(patch);
        if (n != 1 + !!size) { printf("%s: %d patches\n", name, n); bad = 1; return; }
        fading = patch[0].alpha < 255;
        solid_frames += !fading;
        for (int i = 0; i < n; i++)
            ss_fb_patch_write((uint8_t *)page, SW * 4, SS_FB_XRGB8888, &ground, &patch[i]);
        patched.next();
        for (int i = 0; i < SW * SH; i++) {
            int worst = 0;
            if (!((page[i] ^ drawn.pixels()[i]) & 0xFFFFFF))
                continue;
            for (int shift = 0; shift < 24; shift += 8) {
                int d = abs((int)(page[i] >> shift & 255) - (int)(drawn.pixels()[i] >> shift & 255));
                if (d > worst) worst = d;
            }
            if (worst > most[fading]) most[fading] = worst;
            if (worst > 2 && bad++ < 6) printf("%s: frame %d, %d,%d: %06x, not %06x, over %06x, alpha %u\n", name, frames, i % SW, i / SW, page[i] & 0xFFFFFF, drawn.pixels()[i] & 0xFFFFFF, under[i] & 0xFFFFFF, patch[0].alpha);
            count[fading][worst > 4 ? 4 : worst]++;
        }
        frames++;
        if (patched.count() != drawn.count() || patched.age() != drawn.age()) { printf("%s: another length\n", name); bad = 1; return; }
    }
    printf("%-28s %4d frames; whole (%d): most %d, pixels off by 1/2: %ld/%ld; fading (%d): most %d, off by 1/2/3/more: %ld/%ld/%ld/%ld\n", name, frames,
           solid_frames, most[0], count[0][1], count[0][2], frames - solid_frames, most[1], count[1][1], count[1][2], count[1][3], count[1][4]);
}

static void timing(int size)
{
    double t[4] = {0};
    int n[2] = {0};
    const char *text = "A line of the usual length for this\nAnother one, about as long as it";
    drawn.notice("Achievement", text, 0, size ? icon : NULL, size);
    patched.notice("Achievement", text, 0, size ? icon : NULL, size);
    while (drawn.count()) {
        int fading = drawn.age() < 19 || drawn.age() > 280, rows = drawn.rows();
        struct ss_fb_patch patch[2];
        struct ss_fb_ground ground;
        Uint64 a = SDL_GetPerformanceCounter(), b;
        drawn.base(rows);
        drawn.draw();
        drawn.flush();
        for (int y = 0; y < rows * 2; y++)
            ss_fb_row(page + y * SW, SS_FB_XRGB8888, drawn.pixels() + y * SW, NULL, SW, 1, 1);
        b = SDL_GetPerformanceCounter();
        t[fading] += (double)(b - a);
        a = SDL_GetPerformanceCounter();
        ground_set(&ground);
        for (int i = 0, k = patched.patches(patch); i < k; i++)
            ss_fb_patch_write((uint8_t *)page, SW * 4, SS_FB_XRGB8888, &ground, &patch[i]);
        patched.next();
        b = SDL_GetPerformanceCounter();
        t[2 + fading] += (double)(b - a);
        n[fading]++;
    }
    for (int i = 0; i < 2; i++)
        printf("time, %s, %s: renderer's band %.0f us, patches %.0f us (%.1f times less)\n", size ? "icon" : "no icon", i ? "fading" : "whole",
               t[i] / n[i] * 1e6 / (double)SDL_GetPerformanceFrequency(), t[2 + i] / n[i] * 1e6 / (double)SDL_GetPerformanceFrequency(), t[i] / t[2 + i]);
}

int main(int argc, char **argv)
{
    const char *slides = "A first line\nA description much longer than the picture is wide, that slides one character at a time until its end is in sight";
    made_up_dots = argc > 1 && strchr(argv[1], 'd');
    for (int i = 0; i < CW * CH; i++) decor[i] = 0xFF000000u | (any() & 0xFFFFFF);
    for (int i = 0; i < 64 * 64; i++) icon[i] = (any() & 0xFFFFFF) | (any() & 3 ? 0xFF000000u : any() << 24);
    drawn.start();
    patched.start();
#ifdef REFERENCE
    reference.start();
#endif
    if (argc > 1 && strchr(argv[1], 't')) {
        timing(64);
        timing(0);
        return 0;
    }
    run("two lines", "Shared storage", "ON (Shared)", 0, 0, 0);
    run("three lines, icon", "Achievement", "A title\nIts description", 1, 64, 0);
    run("sliding, icon", "Achievement", slides, 0, 64, 0);
    run("sliding", "Achievement", slides, 0, 0, 0);
    run("small icon, long heading", "A heading too long for the picture, cut at it", "Text", 0, 16, 0);
    run("over a status display", "Achievement", slides, 0, 64, 96);
    return bad != 0;
}
'''


def body(path):
    source = Path(path).read_text(encoding='utf-8')
    text = source[source.index('/* 5 x 7 dots per character'):source.index("/* ---- touch screen: the console's buttons")]
    assert text.count('#include "font_rom.h"') == 1
    return text.replace('#include "font_rom.h"', '')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--reference')
    parser.add_argument('--time', action='store_true')
    options = parser.parse_args()
    mingw = Path(os.environ.get('SHININGSOURCE_LLVM_MINGW', 'D:/01Claude/ReKHCoM/toolchain/llvm-mingw-20261006-ucrt-x86_64'))
    sdl = Path(os.environ.get('SHININGSOURCE_SDL3_WINDOWS', 'D:/01Claude/ReKHCoM/toolchain/SDL3-3.4.18/x86_64-w64-mingw32'))
    current = ROOT / 'runtime/win32/plat_sdl.c'
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        (folder / 'api.h').write_text(API)
        (folder / 'main.c').write_text(MAIN)
        flags = ['-O2', '-I', str(ROOT / 'runtime/include'), '-I', str(sdl / 'include'), '-I', str(folder)]
        sides = [('drawn', current, []), ('patched', current, ['-DPATCHES'])]
        if options.reference:
            sides.append(('reference', options.reference, []))
            flags.append('-DREFERENCE')
        objects = []
        for name, path, more in sides:
            (folder / (name + '.c')).write_text(SIDE.replace('@BODY@', body(path)), encoding='utf-8')
            objects.append(folder / (name + '.o'))
            subprocess.run([mingw / 'bin/clang.exe', *flags, *more, '-DSIDE_NAME=' + name, '-c', folder / (name + '.c'), '-o', objects[-1]], check=True)
        program = folder / 'notice.exe'
        subprocess.run([mingw / 'bin/clang.exe', *flags, folder / 'main.c', *objects, '-L', sdl / 'lib', '-lSDL3', '-o', program], check=True)
        environment = dict(os.environ, PATH=str(sdl / 'bin') + os.pathsep + os.environ['PATH'])
        environment.pop('SS_FONT', None)
        failed = 0
        for mode in (['t'] if options.time else ['f', 'd']):
            print({'t': 'cost', 'f': 'typeface', 'd': '5 x 7 dots'}[mode], flush=True)
            failed |= subprocess.run([program, mode], env=environment).returncode
    print('notice patch: ' + ('FAILED' if failed else 'ok'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
