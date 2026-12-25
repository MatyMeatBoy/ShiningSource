/* Software renderer for the GBA picture processor.
 *
 * Draws one frame from the video registers, palette, VRAM and OAM into a 32-bit buffer. Implemented: text
 * backgrounds (modes 0-2), affine background 2 (modes 1-2) and 3 (mode 2), regular and affine sprites,
 * priorities, the two windows and the sprite window, alpha blending and brightness fades.
 * Registers that the game changes at a scanline (its line-match interrupt, see frame.c) take effect from that
 * line on: each line is drawn with the registers as they were on it.
 *
 * Wide view. The picture can be wider than the console's 240 pixels (struct ss_view). A background can be given
 * its full source map, so the extra columns show real scenery instead of the 256-pixel hardware ring; the
 * other backgrounds and the sprites keep their native composition, placed by these rules:
 *   - world layers and sprites move with the view (`shift` is where native x = 0 lands);
 *   - the top `hud_rows` lines are the HUD: their left half stays at the left edge, their right half goes to
 *     the right edge;
 *   - everything else that has no source map is centred.
 *
 * Tall view (the 4:3 canvas, `height` > 160). The same rules hold for rows: the console's 160 lines sit at
 * `shift_y`; the rows above and below come from the source maps; the status display's top lines go to the top
 * edge of the canvas (raised by shift_y, its halves still at the side edges); the rest without a source map
 * stays in the middle, and a scene without source maps leaves the rows around the console's picture to the
 * platform as it leaves it the columns. Rows outside the console's lines take the registers of the nearest line.
 * At height 160 everything is drawn exactly as before.
 */
#include "shiningsource/runtime.h"

#include <stdlib.h>
#include <string.h>

#define IO16(o)  (*(const uint16_t *)(uintptr_t)(SS_IO + (o)))
#define IO32(o)  (*(const uint32_t *)(uintptr_t)(SS_IO + (o)))
#define RIO16(o) (*(const uint16_t *)(uintptr_t)(R->io_ + (o)))     /* the registers of the row being drawn (row_state) */
#define RIO32(o) (*(const uint32_t *)(uintptr_t)(R->io_ + (o)))
#define PAL      ((const uint16_t *)(uintptr_t)SS_PALETTE)
#define VRAM     ((const uint8_t *)(uintptr_t)SS_VRAM)
#define OAM      ((const uint16_t *)(uintptr_t)SS_OAM)

#include "menu_marble_sides.inc"

/* the field's status display in a wide view: its lines, and the column that parts its left and right groups */
enum { HUD_BAND = SS_HUD_ROWS, HUD_SPLIT = SS_HUD_SPLIT, EDGE_FADE = 8 };
enum { W = SS_SCREEN_W, H = SS_SCREEN_H, MAXW = SS_MAX_VIEW_W, MAXH = SS_MAX_VIEW_H, LAYER_OBJ = 4, LAYER_BACKDROP = 5 };

/* The sprites of one view row: what each column shows. */
struct obj_line {
    uint16_t colour[MAXW];      /* 0x101 + palette index, or 0x8000 + the colour itself (a copy from a past frame); 0: nothing */
    uint8_t prio[MAXW];
    uint8_t flags[MAXW];        /* 1 semi-transparent, 2 sprite-window pixel, 4 moved, 8 HUD/page sprite */
};
/* the registers of the line being drawn */
struct line_regs {
    uint16_t dispcnt, bldcnt;
    int eva, evb, evy, windows;
    int prio[4], enabled[4];
    int order[4], order_prio[4], count;     /* the enabled backgrounds from the back to the front, and their priorities */
    int moved[4];               /* this background is not where it was on this line in the last frame */
};
/* Everything a row is drawn with that changes from row to row. Rows are drawn in bands, each band with its own
 * state, so that bands can be drawn on several cores at once (ss_plat_parallel). The functions that draw a row
 * take the band's state as R; the names below are its fields. */
struct row_state {
    struct line_regs line_;
    const uint8_t *io_;             /* the registers of the row: the frame's, or its line's own (frame.c's copies) */
    uint16_t line_bg_[4][MAXW];     /* per background: palette index + 1 (0 = transparent) */
    uint8_t raised_px_[MAXW];       /* on that row: a pixel of the raised status display (its windows are its own line's) */
    int row_lowered_;               /* the row shows the message window's lines (msg_drop) */
    unsigned edge_row_;             /* edge_row_darkness of the row */
    struct obj_line obj_now_, obj_other_;   /* the sprites of this frame, and of the frame that goes with it */
};
enum { ROW_BAND = 8, ROW_BANDS = (MAXH + ROW_BAND - 1) / ROW_BAND };
static struct row_state row_slots[ROW_BANDS];
#define line (R->line_)
#define line_bg (R->line_bg_)
#define raised_px (R->raised_px_)
#define row_lowered (R->row_lowered_)
#define edge_row (R->edge_row_)
#define obj_now (R->obj_now_)
#define obj_other (R->obj_other_)

static struct ss_view view;
static int page_shown;          /* a full-screen page over the field, in a wide view */
static int hud_at_edges;        /* this frame the field's status display goes to the edges of a wide view */
static int hud_raise;           /* ... and its lines to the top edge of a tall view (by shift_y) */
/* On a tall field view the message window goes down to the bottom edge, as the status display goes up: native
 * lines msg_top..msg_bottom-1 of the backgrounds without a source map (and the speaker's portrait) are shown
 * msg_drop rows lower. 0: no window this frame. */
static int msg_top, msg_bottom, msg_drop;
/* The backgrounds whose message window lines go down (msg_drop): on the field all without a source map; in a shop
 * all but its picture (menu_layers). */
static int msg_layers;
static int msg_shop;            /* the window is a shop's: its keeper's portrait stays with the shop's picture */
/* A shop (any kind: items, weapons, armour, storage, appraisal, the smith; shelves or an item's details) or
 * Objects and Status on a tall view (the 4:3 canvas): its status display (the gauges, the money and the bank or
 * the experience, native lines 0..MENU_HUD_ROWS-1 of the backgrounds in menu_layers) goes to the top edge of the
 * view, as the field's does, its gauges to the left edge and the rest to the right one; under it the scene's own
 * picture then shows. menu_split[y]: the first column of line y that goes right (see find_menu_hud). menu_hud 0:
 * not this frame. */
enum { MENU_HUD_ROWS = 16 };
static int menu_hud, menu_layers;
static int menu_split[MENU_HUD_ROWS];
/* Rows left free above a status display raised to the top edge of a tall view (hud_raise, menu_hud), so that it
 * does not touch the edge of the screen: HUD_MARGIN when the view has room above the console's lines, else 0. */
enum { HUD_MARGIN = 2 };
static int raise_top;

int ss_sprite_bottom = SS_SCREEN_H;

/* Which entries of the sprite table being built the game drew for the world (ss_sprite_world_mark). The status
 * display is told from the world by place and priority (priority 0 in the top HUD_BAND lines, left of 72 or from
 * HUD_SPLIT on), and a flying enemy, a bat's shadow or the name over a player there has those too: without the
 * marks such a sprite went to the edge of a wide picture and up to the top of a tall one, and jumped back when
 * it left that corner. The game copies the table it built into the sprite table at the vertical blank, before
 * the picture is drawn, and only starts the next one after it. */
static uint8_t world_now[128];
/* The whole y of each entry the game's sprite renderers kept (ss_sprite_true_y; y_known 0: not told). The table
 * has 8 bits for it, and on a tall view the game keeps parts from -64 down to ss_sprite_bottom (199 on 240 rows):
 * 192..199 and -64..-57 share their 8 bits. */
static int16_t y_now[128];
static uint8_t y_known_now[128];

void ss_sprite_true_y(uint32_t entry, int32_t y)
{
    if (entry < 128) {
        y_now[entry] = (int16_t)y;
        y_known_now[entry] = 1;
    }
}

void ss_sprite_world_mark(uint32_t first, uint32_t end)
{
    if (end > 128)
        end = 128;
    for (; first < end; first++)
        world_now[first] |= 1;
}

/* The entries the status display's own code drew (ss_sprite_hud_mark: the L and R bars, their icons and counts):
 * bit 2 of world_now. On a field only these go to the edges of a wide picture and up to the top of a tall one;
 * a popup ("x1" of a pickup), a damage or experience number or an effect drawn straight into the table near a top
 * corner has the status display's place and priority too, and went there, jumping back when it left the corner. */
void ss_sprite_hud_mark(uint32_t first, uint32_t end)
{
    if (end > 128)
        end = 128;
    for (; first < end; first++)
        world_now[first] |= 2;
}

void ss_sprite_world_reset(void)
{
    memset(world_now, 0, sizeof world_now);
    memset(y_known_now, 0, sizeof y_known_now);
}

/* The status display as a layer of its own (ss_ppu_hud_layer). A window larger than the picture shows every
 * pixel as a square of several of its own, and the status display is small on it. So that the platform can show
 * the display with larger squares than the field, what the port already takes for it (the lines of a background
 * without a source map that part at HUD_SPLIT, and the sprites that are moved to an edge) is then left out of
 * the picture and drawn here instead: HUD_BAND lines of the console's 240 columns, with their windows and fades,
 * transparent where the display has nothing. A page, a message and every scene that keeps the console's
 * composition are not the status display: they stay in the picture. */
static int hud_wanted;          /* the platform asked for the layer */
static int hud_apart;           /* this frame the status display is in its layer and not in the picture */
static int hud_line;            /* one bit per background that has a line of it on the line being drawn */
static uint16_t hud_bg[4][W];
static uint32_t hud_pixels[W * HUD_BAND];

/* A page that fills the screen (status, items, the Start menu) is one composition with the status display and
 * everything stays in the middle then. Such a page crosses the column that parts the display's two groups in
 * the upper lines; a message window at the bottom does not count. */
static int page_open(void)
{
    int n, ty;
    for (n = 0; n < 4; n++) {
        uint16_t cnt = IO16(0x08 + n * 2);
        const uint16_t *map = (const uint16_t *)(VRAM + ((cnt >> 8) & 31) * 0x800);
        int scroll_x = IO16(0x10 + n * 4), scroll_y = IO16(0x12 + n * 4);
        if (view.bg[n].map || !(IO16(0) & (0x100 << n)) || (cnt & 3) >= 2)
            continue;
        for (ty = 0; ty < 13; ty++) {
            const uint16_t *row = map + (((ty * 8 + scroll_y) & 255) >> 3) * 32;
            if ((row[((HUD_SPLIT - 8 + scroll_x) & 255) >> 3] & 0x3FF) && (row[((HUD_SPLIT + scroll_x) & 255) >> 3] & 0x3FF))
                return 1;
        }
    }
    return 0;
}

/* Native x (0..239) shown at view column X for content without a source map, or -1 if nothing is there. */
static int native_x(int X, int y)
{
    int extra = view.width - W, x;
    if (y >= 0 && y < view.hud_rows) {  /* halves of the HUD at the edges of what is visible */
        x = X - view.hud_left;
        if (x >= 0 && x < W / 2) return x;
        x = X - (view.hud_right - W);
        return (x >= W / 2 && x < W) ? x : -1;
    }
    x = X - extra / 2;
    return (x >= 0 && x < W) ? x : -1;
}

static uint16_t tile_pixel(const uint8_t *chars, uint16_t entry, int tx, int ty, int colour256)
{
    int index;
    if (entry & 0x400) tx = 7 - tx;
    if (entry & 0x800) ty = 7 - ty;
    if (colour256) {
        index = chars[(entry & 0x3FF) * 64 + ty * 8 + tx];
        return (uint16_t)(index ? index + 1 : 0);
    }
    index = chars[(entry & 0x3FF) * 32 + ty * 4 + (tx >> 1)];
    index = (tx & 1) ? index >> 4 : index & 15;
    return (uint16_t)(index ? (entry >> 12) * 16 + index + 1 : 0);
}

/* `run` pixels of one tile, from its column `tx` on, of its row `ty`: what tile_pixel gives for each, with the
 * tile's row found once. An empty row of a 16-colour tile, by far the most common, is written in one go.
 * Called for every tile of every row: always inlined, and the row's four bytes read with __builtin_memcpy (the
 * guest builds are freestanding, so a plain memcpy is a call to the private C library's byte copy). */
static inline __attribute__((always_inline)) void tile_run(uint16_t *dst, const uint8_t *chars, uint16_t entry, int tx, int ty, int run, int colour256)
{
    int i;
    if (entry & 0x800) ty = 7 - ty;
    if (colour256) {
        const uint8_t *src = chars + (entry & 0x3FF) * 64 + ty * 8;
        for (i = 0; i < run; i++) {
            int index = src[(entry & 0x400) ? 7 - (tx + i) : tx + i];
            dst[i] = (uint16_t)(index ? index + 1 : 0);
        }
    } else {
        uint32_t bits;
        int base = (entry >> 12) * 16 + 1;
        __builtin_memcpy(&bits, chars + (entry & 0x3FF) * 32 + ty * 4, 4);
        if (!bits) {
            for (i = 0; i < run; i++) dst[i] = 0;
            return;
        }
        if (entry & 0x400) {            /* mirrored: the eight nibbles in the opposite order */
            bits = (bits >> 16) | (bits << 16);
            bits = ((bits >> 8) & 0x00FF00FFu) | ((bits << 8) & 0xFF00FF00u);
            bits = ((bits >> 4) & 0x0F0F0F0Fu) | ((bits << 4) & 0xF0F0F0F0u);
        }
        bits >>= tx * 4;
        for (i = 0; i < run; i++, bits >>= 4) {
            int index = bits & 15;
            dst[i] = (uint16_t)(index ? base + index : 0);
        }
    }
}

/* `count` pixels of a background as the hardware holds it, from its pixel (px, py) on, wrapping as it does. */
static void hardware_span(uint16_t *dst, int count, int px, int py, const uint8_t *chars, const uint8_t *map,
                          int width, int height, int colour256)
{
    const uint8_t *row;
    py &= height - 1;
    row = map + (py >> 8) * (width == 512 ? 2 : 1) * 0x800 + ((py & 255) >> 3) * 64;
    while (count > 0) {
        int tx, run;
        px &= width - 1;
        tx = px & 7;
        run = 8 - tx < count ? 8 - tx : count;
        tile_run(dst, chars, *(const uint16_t *)(row + (px >> 8) * 0x800 + ((px & 255) >> 3) * 2), tx, py & 7, run, colour256);
        dst += run; px += run; count -= run;
    }
}

/* `count` pixels of a background from its full source map, from world position (wx, wy) on: no wrapping, and
 * nothing outside the map. */
static void source_span(uint16_t *dst, int count, int wx, int wy, const struct ss_bg_source *source, const uint8_t *chars, int colour256)
{
    int inside_rows = wy >= 0 && (wy >> 3) < source->height;
    while (count > 0) {
        int tx, run;
        if (!inside_rows || wx < 0 || (wx >> 3) >= source->width) {
            run = (inside_rows && wx < 0 && -wx < count) ? -wx : count;
            memset(dst, 0, (size_t)run * sizeof *dst);
        } else {
            tx = wx & 7;
            run = 8 - tx < count ? 8 - tx : count;
            tile_run(dst, chars, source->map[(wy >> 3) * source->width + (wx >> 3)], tx, wy & 7, run, colour256);
        }
        dst += run; wx += run; count -= run;
    }
}

/* Does line y (native) of a background without a source map belong to the status display: does it part at
 * HUD_SPLIT (a window or a message that crosses that column is one piece)? */
static int hud_split_line(const uint8_t *map, int scroll_x, int scroll_y, int y)
{
    int py = (y + scroll_y) & 255;
    const uint16_t *row = (const uint16_t *)(map + (py >> 3) * 64);
    return !((row[((HUD_SPLIT - 8 + scroll_x) & 255) >> 3] & 0x3FF) && (row[((HUD_SPLIT + scroll_x) & 255) >> 3] & 0x3FF));
}

/* Does native tile row `ty` of this layer show anything in the console's columns (a window, a label, text)? */
static int window_row(const uint8_t *map, int scroll_x, int scroll_y, int ty)
{
    const uint16_t *row = (const uint16_t *)(map + (((ty * 8 + scroll_y) & 255) >> 3) * 64);
    int tx;
    for (tx = 0; tx < 30; tx++)
        if (row[((tx * 8 + scroll_x) & 255) >> 3] & 0x3FF)
            return 1;
    return 0;
}

/* A shop's message window ("Welcome!", the item's name) on a tall view goes down to the bottom edge, as the
 * field's does: it is the band at the console's last lines where a background of the shop's menu (menu_layers)
 * covers whole lines, the window with its dark surround: the console's last SHOP_MESSAGE_ROWS lines at most (an
 * item's details panel right above it covers whole lines too, and stays). Its lines of those backgrounds (and the sprites inside
 * it) are shown msg_drop rows lower; the shop's picture, the keeper's portrait and the panels stay. */
enum { SHOP_MESSAGE_ROWS = 24 };
static void find_shop_message(void)
{
    uint16_t part[W];
    int n, y, x, top = H, bottom = 0;
    for (y = H - 1; y >= H / 2; y--) {
        int whole = 0;
        for (n = 0; n < 4 && !whole; n++) {
            uint16_t cnt = IO16(0x08 + n * 2);
            int size = cnt >> 14;
            if (!(menu_layers >> n & 1))
                continue;
            hardware_span(part, W, IO16(0x10 + n * 4) & 511, y + (IO16(0x12 + n * 4) & 511), VRAM + ((cnt >> 2) & 3) * 0x4000,
                          VRAM + ((cnt >> 8) & 31) * 0x800, (size & 1) ? 512 : 256, (size & 2) ? 512 : 256, cnt & 0x80);
            for (x = 0; x < W && part[x]; x++)
                ;
            whole = x == W;
        }
        if (whole) {
            if (!bottom)
                bottom = y + 1;
            top = y;
        } else if (bottom) {
            break;
        }
    }
    if (bottom < H - 8 || bottom - top < 16)
        return;
    if (top < H - SHOP_MESSAGE_ROWS)
        top = H - SHOP_MESSAGE_ROWS;    /* an item's details panel joins the band: only the window goes */
    msg_top = top;
    msg_bottom = bottom;
    msg_drop = view.height - view.shift_y - msg_bottom;
    msg_layers = menu_layers;
    msg_shop = 1;
    if (msg_drop <= 0)
        msg_top = msg_bottom = msg_drop = msg_layers = msg_shop = 0;
}

/* What of a field scene's interface sits at the console's bottom edge: the message window, the label of the
 * ring menu and the like. It is the lowest run of rows with interface in the lower half of the picture, if it
 * reaches the last lines (a window in the middle of the screen stays where it is). A window may be drawn on
 * several backgrounds without a source map (its fill on one, its frame and text on another) and the console's
 * window feature, so a row counts when any of them shows something there. Sets msg_top/msg_bottom/msg_drop. */
static void find_message_window(int frontend)
{
    int n, ty, last = -1, first, rows = 0;
    uint8_t window[20] = {0};
    msg_top = msg_bottom = msg_drop = msg_layers = msg_shop = 0;
    if (menu_hud && (frontend == SS_PRESENT_WIDE_SHOP || frontend == SS_PRESENT_WIDE_SHOP_INSPECT)) {
        find_shop_message();
        return;
    }
    if (!hud_raise)
        return;
    for (n = 0; n < 4; n++)
        if (!view.bg[n].map)
            msg_layers |= 1 << n;
    for (n = 0; n < 4; n++) {
        uint16_t cnt = IO16(0x08 + n * 2);
        const uint8_t *map = VRAM + ((cnt >> 8) & 31) * 0x800;
        int scroll_x = IO16(0x10 + n * 4), scroll_y = IO16(0x12 + n * 4);
        if (view.bg[n].map || !(IO16(0) & (0x100 << n)) || (cnt & 0xC000))
            continue;
        for (ty = 10; ty < 20; ty++)
            if (window_row(map, scroll_x, scroll_y, ty))
                window[ty] = 1, rows++;
    }
    /* the window's inside is often the console's window feature (a box of the display's windows 0 or 1 that
     * crosses the screen), with only the frame and the text in backgrounds */
    for (n = 0; n < 2; n++) {
        uint16_t h = IO16(0x40 + n * 2), v = IO16(0x44 + n * 2);
        int left = h >> 8, right = h & 255, top = v >> 8, bottom = v & 255;
        if (!(IO16(0) & (0x2000 << n)) || right - left < 16 || top < 80 || bottom > H || bottom <= top)
            continue;
        for (ty = top >> 3; ty < (bottom + 7) >> 3 && ty < 20; ty++)
            window[ty] = 1, rows++;
    }
    if (!rows)
        return;
    for (ty = 19; ty >= 10 && last < 0; ty--)
        if (window[ty])
            last = ty;
    for (first = last; first > 10 && window[first - 1]; first--)
        ;
    msg_top = first * 8;
    msg_bottom = last * 8 + 8;
    if (msg_bottom > H) msg_bottom = H;
    msg_drop = view.height - view.shift_y - msg_bottom;
    if (msg_drop <= 0 || msg_top < 80 || msg_bottom < H - 24)
        msg_top = msg_bottom = msg_drop = 0;
}

/* The status display's line y (native) of a background without a source map, its two groups at the side edges,
 * over what `dst` holds: the line raised to the top of a tall view (hud_raise). */
static void raised_hud_line(struct row_state *R, uint16_t *dst, int y, const uint8_t *chars, const uint8_t *map,
                            int width, int height, int scroll_x, int scroll_y, int colour256)
{
    uint16_t part[W];                   /* on the stack: rows are drawn on several cores */
    int x, right = view.width - W;
    if (!hud_split_line(map, scroll_x, scroll_y, y))
        return;                         /* a window or a message: it stays where the console has it */
    hardware_span(part, W, scroll_x, y + scroll_y, chars, map, width, height, colour256);
    for (x = 0; x < W; x++) {
        int X = x < HUD_SPLIT ? x : x + right;
        if (part[x]) {
            dst[X] = part[x];
            raised_px[X] = 1;
        }
    }
}

/* Line y (native) of a shop's or a menu's status display in background n, raised to row raise_top + y of a tall
 * view (menu_hud). */
static void raised_menu_line(struct row_state *R, uint16_t *dst, int y, const uint8_t *chars, const uint8_t *map,
                             int width, int height, int scroll_x, int scroll_y, int colour256)
{
    uint16_t part[W];                   /* on the stack: rows are drawn on several cores */
    int x, right = view.width - W;
    hardware_span(part, W, scroll_x, y + scroll_y, chars, map, width, height, colour256);
    for (x = 0; x < W; x++) {
        int X = x < menu_split[y] ? x : x + right;
        if (part[x]) {
            dst[X] = part[x];
            raised_px[X] = 1;
        }
    }
}

/* Is this frame a shop (any kind, its shelves or an item's details) or Objects or Status (an item's details too),
 * whose status display goes to the top of a tall view? Every one of them is the game's item menu task
 * (core/scene.c ss_frontend_picture) with its status display in the top MENU_HUD_ROWS lines of the backgrounds
 * over its picture: the gauges, the money and the bank (shops, Objects) or the experience (Status). The kinds set
 * different backgrounds (the storage shows background 1 too, Status uses other ones), so it is told from the
 * layers themselves, not from one layout: the picture is the background that covers all of those lines (the
 * shop's room) or the marble (view.menu_background); the others that show something there carry the display.
 * Sets menu_layers and menu_split:
 * a line goes right from where a background that has nothing on the left half begins on it (the money and the
 * bank, the experience's label); a line without one from the first thing after a gap of 8 empty columns past the
 * middle (a number alone), else not at all (the gauges reach column 178, past the field's HUD_SPLIT). */
static int find_menu_hud(int frontend)
{
    uint16_t part[W];
    uint8_t any[MENU_HUD_ROWS][W];
    int n, y, x, layers = 0, right_layers = 0, found = 0;
    uint16_t display = IO16(0);
    if (view.shift_y < MENU_HUD_ROWS + HUD_MARGIN || (display & 7) || (display & 0x80) ||
        (frontend != SS_PRESENT_WIDE_SHOP && frontend != SS_PRESENT_WIDE_SHOP_INSPECT &&
         frontend != SS_PRESENT_WIDE_MARBLE && frontend != SS_PRESENT_WIDE_INSPECT))
        return 0;
    memset(any, 0, sizeof any);
    for (n = 0; n < 4; n++) {
        uint16_t cnt = IO16(0x08 + n * 2);
        const uint8_t *chars = VRAM + ((cnt >> 2) & 3) * 0x4000;
        const uint8_t *map = VRAM + ((cnt >> 8) & 31) * 0x800;
        int size = cnt >> 14, width = (size & 1) ? 512 : 256, height = (size & 2) ? 512 : 256;
        int scroll_x = IO16(0x10 + n * 4) & 511, scroll_y = IO16(0x12 + n * 4) & 511;
        int full = 1, shows = 0, left = 0;
        if (!(display & (0x100 << n)) || view.bg[n].map || (view.menu_background && n == 3))
            continue;
        for (y = 0; y < MENU_HUD_ROWS; y++) {
            hardware_span(part, W, scroll_x, y + scroll_y, chars, map, width, height, cnt & 0x80);
            for (x = 0; x < W; x++) {
                if (!part[x]) {
                    full = 0;
                    continue;
                }
                shows = 1;
                if (x < W / 2)
                    left = 1;
            }
        }
        if (full || !shows)
            continue;                   /* the picture under the menu, or nothing of the display */
        if (scroll_x || (scroll_y & 255))
            return 0;                   /* not the menu's layout (a layer on its way in or out) */
        layers |= 1 << n;
        if (!left)
            right_layers |= 1 << n;
        for (y = 0; y < MENU_HUD_ROWS; y++) {
            hardware_span(part, W, 0, y + scroll_y, chars, map, width, height, cnt & 0x80);
            for (x = 0; x < W; x++)
                if (part[x])
                    any[y][x] |= (uint8_t)(right_layers >> n & 1 ? 2 : 1);
        }
        found = 1;
    }
    if (!found)
        return 0;
    for (y = 0; y < MENU_HUD_ROWS; y++) {
        int split = W, gap = 0;
        for (x = 0; x < W && !(any[y][x] & 2); x++)
            ;
        if (x < W) {
            split = x;
        } else {
            for (x = 0; x < W; x++) {
                if (!any[y][x]) {
                    gap++;
                    continue;
                }
                if (x >= W / 2 && gap >= 8) {
                    split = x;
                    break;
                }
                gap = 0;
            }
        }
        menu_split[y] = split;
    }
    menu_layers = layers;
    return 1;
}

static void text_background(struct row_state *R, int n, int Y)
{
    uint16_t cnt = RIO16(0x08 + n * 2);
    const uint8_t *chars = VRAM + ((cnt >> 2) & 3) * 0x4000;
    const uint8_t *map = VRAM + ((cnt >> 8) & 31) * 0x800;
    int colour256 = cnt & 0x80, size = cnt >> 14;
    int width = (size & 1) ? 512 : 256, height = (size & 2) ? 512 : 256;
    int scroll_x = RIO16(0x10 + n * 4) & 511, scroll_y = RIO16(0x12 + n * 4) & 511;
    const struct ss_bg_source *source = &view.bg[n];
    uint16_t *dst = line_bg[n];
    int X, split, y = Y - view.shift_y;         /* the console's line shown on this row (outside 0..159 above and below) */
    int native_row = y >= 0 && y < H;

    if (view.menu_background && n == 3 && cnt == 0x1f03 && scroll_x == 0) {
        /* The marble of Objects and Status, continued over the whole view. Rows: the real map at the layer's own
         * phase (its 256-row cycle covers any view height). Columns: the map's 256 (16 of them hidden on the
         * console's right) and the approved painted ones beside it, 22 on the left and 6 on the right, so 284 in
         * all: the 16:9 view. A wider view (the 4:3 canvas is 320) folds that band back at its outer edges, as
         * the game makes the texture's own cycle: the lower half of the map is its upper half upside down. A fold
         * has no seam and no pixel is stretched. The painted columns use the live palette (bank 8). */
        enum { painted_left = (SS_WIDE_16_9_W - W) / 2, band = SS_WIDE_16_9_W, palette_base = 8 * 16 + 1 };
        uint16_t texture[256];           /* on the stack: rows are drawn on several cores */
        int left = (view.width - W) / 2;
        int py = (y + scroll_y) & 255;
        const uint8_t *strip = menu_marble_sides[py < 128 ? py : 255 - py];
        hardware_span(texture, 256, 0, py, chars, map, width, height, colour256);
        for (X = 0; X < view.width; X++) {
            int u = (X - left + painted_left) % (2 * band), c;    /* 0 .. band-1: the 284 columns, painted_left = native 0 */
            if (u < 0) u += 2 * band;
            if (u >= band) u = 2 * band - 1 - u;
            c = u - painted_left;
            if (c >= 0 && c < 256) {
                dst[X] = texture[c];
            } else {
                unsigned pixel = c < 0 ? (unsigned)u : (unsigned)(c - 256 + painted_left);
                dst[X] = palette_base + ((strip[pixel / 2] >> (4 * (pixel & 1))) & 15);
            }
        }
        return;
    }
    if (source->map) {
        /* The console's own 240 columns are drawn from what the game put in the hardware (a menu or a window
         * drawn over the field is then always whole); the columns beside them come from the full source map:
         * world position, no wrapping. */
        int wy = y + source->scroll_y;
        int from = view.shift < 0 ? 0 : view.shift > view.width ? view.width : view.shift;
        int to = view.shift + W < from ? from : view.shift + W > view.width ? view.width : view.shift + W;
        if (!native_row) {              /* above or below the console's lines: all of it from the source map */
            source_span(dst, view.width, source->scroll_x - view.shift, wy, source, chars, colour256);
            return;
        }
        if (from > 0)
            source_span(dst, from, source->scroll_x - view.shift, wy, source, chars, colour256);
        if (to > from)
            hardware_span(dst + from, to - from, from - view.shift + scroll_x, y + scroll_y, chars, map, width, height, colour256);
        if (to < view.width)
            source_span(dst + to, view.width - to, to - view.shift + source->scroll_x, wy, source, chars, colour256);
        return;
    }
    if (msg_drop && (msg_layers >> n & 1)) {
        int lowered = y - msg_drop;     /* the message window's line shown on this row, if it is one of them */
        if (lowered >= msg_top && lowered < msg_bottom) {
            memset(dst, 0, (size_t)view.width * sizeof *dst);
            hardware_span(dst + (view.world ? view.shift : (view.width - W) / 2), W, scroll_x, lowered + scroll_y,
                          chars, map, width, height, colour256);
            return;
        }
        if (native_row && y >= msg_top && y < msg_bottom) {
            memset(dst, 0, (size_t)view.width * sizeof *dst);       /* it has gone down */
            return;
        }
    }
    if (menu_hud && (menu_layers >> n & 1) && Y < view.shift_y + MENU_HUD_ROWS) {
        /* a shop's or a menu's status display: gone from its native lines, at the top edge of the view instead */
        memset(dst, 0, (size_t)view.width * sizeof *dst);
        if (Y >= raise_top && Y - raise_top < MENU_HUD_ROWS)
            raised_menu_line(R, dst, Y - raise_top, chars, map, width, height, scroll_x, scroll_y, colour256);
        return;
    }
    if (!native_row) {                  /* nothing of the console's picture here, but maybe the raised status display */
        memset(dst, 0, (size_t)view.width * sizeof *dst);
        if (hud_raise && Y >= raise_top && Y - raise_top < HUD_BAND)
            raised_hud_line(R, dst, Y - raise_top, chars, map, width, height, scroll_x, scroll_y, colour256);
        return;
    }
    split = 0;
    if ((hud_at_edges || hud_apart) && y < HUD_BAND) {
        /* The field's status display: what is left of HUD_SPLIT stays at the left edge of the screen and what
         * is right of it goes to the right edge. A line where the layer crosses that column (a window, a
         * message) is one piece and stays in the middle. */
        split = hud_split_line(map, scroll_x, scroll_y, y);
    }
    if (hud_raise && split) {
        /* A tall view: the status display's lines are at the top edge, so its line here has gone up; the line
         * raised to this row (if it is one of the display's) is drawn instead. */
        memset(dst, 0, (size_t)view.width * sizeof *dst);
        if (Y >= raise_top && Y - raise_top < HUD_BAND)
            raised_hud_line(R, dst, Y - raise_top, chars, map, width, height, scroll_x, scroll_y, colour256);
        return;
    }
    if (split && hud_apart) {           /* the whole line belongs to the status display: into its layer */
        hardware_span(hud_bg[n], W, scroll_x, y + scroll_y, chars, map, width, height, colour256);
        memset(dst, 0, (size_t)view.width * sizeof *dst);
        hud_line |= 1 << n;
        return;
    }
    for (X = 0; X < view.width; ) {
        /* the native column shown here, and for how many columns the ones after it follow on */
#define NATIVE_AT(X) (split ? ((X) < HUD_SPLIT ? (X) : ((X) >= view.width - W + HUD_SPLIT ? (X) - (view.width - W) : -1)) : native_x((X), y))
        int x = NATIVE_AT(X), run = 1;
        if (x < 0) {
            dst[X++] = 0;
            continue;
        }
        while (X + run < view.width && NATIVE_AT(X + run) == x + run)
            run++;
#undef NATIVE_AT
        hardware_span(dst + X, run, x + scroll_x, y + scroll_y, chars, map, width, height, colour256);
        X += run;
    }
    if (hud_raise && Y >= raise_top && Y - raise_top < HUD_BAND)    /* what stays in the middle, and the display's raised line over it */
        raised_hud_line(R, dst, Y - raise_top, chars, map, width, height, scroll_x, scroll_y, colour256);
}

static void affine_background(struct row_state *R, int n, int Y)
{
    uint16_t cnt = RIO16(0x08 + n * 2);
    const uint8_t *chars = VRAM + ((cnt >> 2) & 3) * 0x4000;
    const uint8_t *map = VRAM + ((cnt >> 8) & 31) * 0x800;
    int size = 128 << (cnt >> 14), wrap = cnt & 0x2000, X, y = Y - view.shift_y;
    int base = 0x20 + (n - 2) * 0x10;
    int32_t pa = (int16_t)RIO16(base), pb = (int16_t)RIO16(base + 2), pc = (int16_t)RIO16(base + 4), pd = (int16_t)RIO16(base + 6);
    int32_t ref_x = (int32_t)(RIO32(base + 8) << 4) >> 4, ref_y = (int32_t)(RIO32(base + 12) << 4) >> 4;

    if (y < 0 || y >= H) {              /* no source map: nothing above or below the console's lines */
        memset(line_bg[n], 0, (size_t)view.width * sizeof line_bg[n][0]);
        return;
    }
    for (X = 0; X < view.width; X++) {
        int x = native_x(X, y), px, py, index;
        if (x < 0) {
            line_bg[n][X] = 0;
            continue;
        }
        px = (ref_x + pb * y + pa * x) >> 8;
        py = (ref_y + pd * y + pc * x) >> 8;
        if (wrap) {
            px &= size - 1;
            py &= size - 1;
        } else if (px < 0 || py < 0 || px >= size || py >= size) {
            line_bg[n][X] = 0;
            continue;
        }
        index = chars[map[(py >> 3) * (size >> 3) + (px >> 3)] * 64 + (py & 7) * 8 + (px & 7)];
        line_bg[n][X] = (uint16_t)(index ? index + 1 : 0);
    }
}

static const uint8_t obj_sizes[3][4][2] = {
    { { 8, 8 }, { 16, 16 }, { 32, 32 }, { 64, 64 } },
    { { 16, 8 }, { 32, 8 }, { 32, 16 }, { 64, 32 } },
    { { 8, 16 }, { 8, 32 }, { 16, 32 }, { 32, 64 } },
};

/* ---- sprites that alternate ----
 * The cartridge has one real transparency effect and many things to make transparent, so for shadows, ghosts,
 * the arrow that points to a companion, the labels over companions and a character that has just been hurt it
 * shows the sprite one frame and hides it the next (some effects: two frames shown, two hidden), or shows two
 * things in one place in turns. On the console's slow screen that reads as half transparent; on a modern
 * display it is a hard blink, and when frames are not presented evenly (online, or a display that is not at
 * 60 Hz) the sprite can stay solid or vanish for a moment.
 *
 * What the slow screen showed is the average of two pictures: this frame, and the frame that goes with it, in
 * which the things that alternate have changed places: those shown now are hidden, those hidden now are shown.
 * So that is what is drawn. Where something alternates, the pixel is composed twice, once with the sprites of
 * this frame and once with the sprites of the other frame, each time in full (priorities, windows, blending,
 * fades), and the two results are averaged. A sprite that alternates with nothing comes out at half strength
 * over whatever is behind it; two that take turns come out as half of each; one hidden behind a solid sprite
 * stays hidden. Everything else is the same in both pictures and is composed once, as the console draws it.
 *
 * Which sprites alternate is read from the sprite table of the last frames. The game builds that table anew
 * every frame, and hands out the sprite tiles anew too, so neither the entry number nor the tile number says
 * which sprite is which. A sprite is known by what it looks like (its tiles' contents, with its shape, size,
 * palette and priority) and by where it is: each one seen is followed from frame to frame (`tracks`), across
 * the camera's movement and its own, and a record is kept of the frames it was in. One that is here now,
 * after a gap of one or two frames, having been here before the gap for no longer than the gap, alternates;
 * so does one that is missing now for no longer than its last gap, with turns as short before it. A sprite
 * that simply appears, disappears, blinks slowly, drops out for a frame or changes its picture for an
 * animation never shows that pattern and is drawn as it is. The pattern needs two turns to show: a sprite that
 * starts to alternate blinks once (one that was there all along: twice) before it is steady.
 *
 * A sprite that is in the other frame only is drawn from the frame it was last seen in: its entry, its tiles
 * and its colours as they were then (the tiles may hold something else by now), placed where it would be now:
 * moved on by the camera and by its own speed. When the game stops alternating a sprite, the copy is drawn
 * for the one frame in which that cannot be known yet (two frames, for two shown and two hidden).
 * SS_FLICKER=0 turns all of this off: every frame is drawn as the console draws it. */
enum { TRACKS = 192, KEPT = 3, COPIES = 64, REACH = 4 /* pixels a frame a sprite may move and still be followed */ };

static struct obj_line hud_now, hud_other;      /* the same for the sprites of the status display's layer (W columns) */

struct track {
    uint32_t content;           /* what it looks like: a sum over its tiles */
    uint32_t born, last, before;    /* frame it was first seen in, last seen in, and seen in before that */
    uint16_t kind;              /* shape, size, colour mode, priority, palette */
    int16_t x, y;               /* where on the screen it was when last seen */
    int16_t camera_x, camera_y; /* where the camera was then */
    int16_t move_x, move_y;     /* how far it moved between its last two sightings (in the world) ... */
    uint8_t steps;              /* ... which were this many frames apart (0: seen once) */
    uint8_t fixed;              /* it keeps its place on the screen while the camera moves (the status display) */
    uint16_t seen;              /* bit 0: it is in this frame, bit 1: in the one before, ...; 0: record not in use */
    uint8_t entry, kept;        /* its sprite table entry when last seen, and which kept frame that is */
};
static struct track tracks[TRACKS];
/* the sprite table, sprite tiles and sprite colours of the last frames, to draw from (and which entries were the
 * world's, world_now) */
static struct { uint16_t oam[512]; uint8_t tiles[0x8000]; uint16_t colours[256]; uint8_t world[128];
                int16_t y[128]; uint8_t y_known[128]; } kept[KEPT];

/* How entry `e` of sprite table `oam` (this frame's or a kept one) was marked: 1 drawn for the world, 2 by the
 * status display's code. */
static int obj_world(const uint16_t *e, const uint16_t *oam)
{
    int n, i = (int)((e - oam) / 4);
    if (i < 0 || i >= 128)
        return 0;
    if (oam == OAM)
        return world_now[i];
    for (n = 0; n < KEPT; n++)
        if (oam == kept[n].oam)
            return kept[n].world[i];
    return 0;
}
static uint32_t frame_drawn;
static int frame_known, frame_is_new;
static int camera_x, camera_y;

static uint8_t only_now[128];       /* this entry alternates: it belongs to this frame's picture only */
static uint8_t obj_moved[128];      /* this entry is not where it was last seen (or was never seen) */
static struct { uint16_t entry[3]; uint8_t index, kept, moved; } copies[COPIES];   /* sprites of the other frame's picture only */
static int copy_count;
static uint8_t two_pictures[MAXH];  /* view rows on which something alternates */

/* Per pixel of the last picture: 1 where what is shown has not moved since the frame before (a background
 * that did not scroll, a sprite that stayed in its place). The smoothing of blinking in frame.c works only
 * there: anything that moves must stay sharp. Row y starts at y * the picture's width. */
static uint8_t still[MAXW * MAXH];

const uint8_t *ss_ppu_still(void)
{
    return still;
}

enum { OBJ_HIDDEN = -1000 };

/* The native y of a sprite whose box is `box_h` lines tall. The sprite table has 8 bits for it: on the console
 * anything from 160 up is off screen or a wrapped negative position. A tall view also shows lines 160 and more
 * (down to 160 + shift_y) and lines above 0: a position from 160 up is read the way that shows more of the
 * sprite in the view (the game keeps sprites from -64 to ss_sprite_bottom, see patches.json). The game parks
 * the sprites it does not show at 160 as plain 8 x 8 ones: in a tall view these stay hidden. */
static int obj_y(const uint16_t *e, int box_h)
{
    int y = e[0] & 255, top, bottom, below, above;
    if (y < 160)
        return y;
    if (view.height <= H)
        return y - 256;
    if ((e[0] & 0xC3FF) == 0x00A0 && !(e[1] & 0xC000))
        return OBJ_HIDDEN;
    {
        /* the renderer that wrote the entry said where it is (patches.json): believe it while the 8 bits agree */
        const int16_t *known_y = NULL;
        const uint8_t *known = NULL;
        int n, i = -1;
        if (e >= OAM && e < OAM + 512) {
            i = (int)(e - OAM) / 4; known_y = y_now; known = y_known_now;
        } else {
            for (n = 0; n < KEPT; n++)
                if (e >= kept[n].oam && e < kept[n].oam + 512) {
                    i = (int)(e - kept[n].oam) / 4; known_y = kept[n].y; known = kept[n].y_known;
                }
        }
        if (i >= 0 && known[i] && (known_y[i] & 255) == y)
            return known_y[i];
    }
    top = -view.shift_y;
    bottom = H + view.shift_y;
    below = (y + box_h < bottom ? y + box_h : bottom) - y;
    above = (y - 256 + box_h) - (y - 256 > top ? y - 256 : top);
    return below > above ? y : y - 256;
}

static int obj_box(const uint16_t *e, int *x, int *y, int *w, int *h)
{
    if ((!(e[0] & 0x100) && (e[0] & 0x200)) || (e[0] >> 14) == 3)
        return 0;
    *w = obj_sizes[e[0] >> 14][e[1] >> 14][0];
    *h = obj_sizes[e[0] >> 14][e[1] >> 14][1];
    *y = obj_y(e, (e[0] & 0x300) == 0x300 ? *h * 2 : *h);
    if (*y == OBJ_HIDDEN)
        return 0;
    *x = e[1] & 511;
    if (*x >= 384) *x -= 512;
    return *y > -64;
}

/* What a sprite looks like, whatever tiles it was given this frame: a sum over the contents of its tiles.
 * 0 if it is empty. */
static uint32_t obj_content(const uint16_t *e, int w, int h)
{
    const uint8_t *tiles = VRAM + 0x10000;
    int slots = (e[0] & 0x2000) ? 2 : 1, per_row = (w >> 3) * slots, rows = h >> 3;
    int step = (IO16(0) & 0x40) ? per_row : 32, r, t, k;
    uint32_t sum = 0x9E3779B1u, any = 0;
    for (r = 0; r < rows; r++) {
        for (t = 0; t < per_row; t++) {
            const uint32_t *words = (const uint32_t *)(tiles + (((e[2] & 0x3FF) + r * step + t) & 0x3FF) * 32);
            for (k = 0; k < 8; k++) {
                any |= words[k];
                sum = (sum ^ words[k]) * 0x01000193u;
                sum ^= sum >> 15;
            }
        }
    }
    return any ? (sum | 1) : 0;
}

static int apart(int dx, int dy)
{
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    return dx > dy ? dx : dy;
}

/* n / d rounded to the nearest whole number; a half goes towards zero: where a sprite's step cannot be told
 * to the pixel, it is taken to have moved the smaller amount */
static int nearest(int n, int d)
{
    return n >= 0 ? (2 * n + d - 1) / (2 * d) : -((-2 * n + d - 1) / (2 * d));
}

/* Where a sprite last seen `frames` ago would be now: carried along by the camera unless it belongs to the
 * screen, and moved on at its own speed. */
static void track_place(const struct track *t, int frames, int *x, int *y)
{
    *x = t->x;
    *y = t->y;
    if (t->fixed)
        return;
    *x -= camera_x - t->camera_x;
    *y -= camera_y - t->camera_y;
    if (t->steps) {
        *x += nearest(t->move_x * frames, t->steps);
        *y += nearest(t->move_y * frames, t->steps);
    }
}

/* The record of the frames a sprite was in, read as runs: `seen` starts with a run of frames it was in (or
 * was not in), then a run of the opposite, and so on. */
static int run(unsigned seen, int *from, int value)
{
    int length = 0;
    while (*from < 16 && (int)((seen >> *from) & 1) == value) {
        (*from)++;
        length++;
    }
    return length;
}

/* Here now, after a gap of one or two frames, and before the gap it was here for no longer than the gap; and
 * it has not been here since for longer than the gap either (then it has come to stay). */
static int alternates_here(unsigned seen)
{
    int from = 0, here = run(seen, &from, 1), gap = run(seen, &from, 0), earlier = run(seen, &from, 1);
    return here >= 1 && gap >= 1 && gap <= 2 && here <= gap && earlier >= 1 && earlier <= gap;
}

/* Not here now, but it alternates and this is its turn to be hidden: it was here until one or two frames ago,
 * for no longer than the gap before that, it has not been missing for longer than that gap, and before that gap
 * it was not here for longer either. (A sprite that was simply there, went away for a moment, came back and
 * left again is not one that alternates.) */
static int alternates_away(unsigned seen)
{
    int from = 0, away = run(seen, &from, 0), here = run(seen, &from, 1), gap = run(seen, &from, 0), earlier = run(seen, &from, 1);
    return away >= 1 && here >= 1 && gap >= 1 && gap <= 2 && away <= gap && here <= gap && earlier >= 1 && earlier <= gap;
}

struct seen_obj { uint32_t content; uint16_t kind; int16_t x, y; int16_t track; };

/* The record that fits a sprite best, or -1: one that looks the same (`same`), or else one of the same kind
 * with another picture that was not in the last frame (the sprite went on to its next animation picture while
 * it was hidden: a hurt character keeps walking). It must be within reach of where the record was last seen;
 * the nearest to where the record would be by now wins. */
static int best_track(const struct seen_obj *s, int same, int *score)
{
    int best = -1, best_score = 0, best_age = 0, n;
    for (n = 0; n < TRACKS; n++) {
        const struct track *t = &tracks[n];
        int age, reach, x, y, d;
        if (!t->seen || (t->seen & 1) || t->kind != s->kind || (t->content == s->content) != same)
            continue;
        if (!same && (t->seen & 2))
            continue;                   /* (in the last frame: then this is its next picture, or another sprite) */
        age = (int)(frame_drawn - t->last);
        reach = REACH * age + 1;
        /* within reach of where it was: on the screen, or in the world */
        if (apart(s->x - t->x, s->y - t->y) > reach
            && apart(s->x - t->x + (camera_x - t->camera_x), s->y - t->y + (camera_y - t->camera_y)) > reach)
            continue;
        track_place(t, age, &x, &y);
        d = apart(s->x - x, s->y - y);
        if (best < 0 || d < best_score || (d == best_score && age < best_age)) {
            best = n;
            best_score = d;
            best_age = age;
        }
    }
    *score = best_score > 31 ? 31 : best_score;
    return best;
}

static void track_seen(struct track *t, struct seen_obj *s, int entry)
{
    int age = (int)(frame_drawn - t->last);
    int dx = s->x - t->x, dy = s->y - t->y;
    int cx = camera_x - t->camera_x, cy = camera_y - t->camera_y;
    if (dx || dy) {
        t->fixed = 0;
        t->move_x = (int16_t)(dx + cx);
        t->move_y = (int16_t)(dy + cy);
    } else {
        if (cx || cy)
            t->fixed = 1;               /* the camera moved and it did not: it belongs to the screen */
        t->move_x = t->move_y = 0;
    }
    t->steps = (uint8_t)age;
    t->x = s->x; t->y = s->y;
    t->camera_x = (int16_t)camera_x; t->camera_y = (int16_t)camera_y;
    t->before = t->last;
    t->last = frame_drawn;
    t->content = s->content;
    t->entry = (uint8_t)entry;
    t->kept = (uint8_t)(frame_drawn % KEPT);
    t->seen |= 1;
    s->track = (int16_t)(t - tracks);
    obj_moved[entry] = (uint8_t)(dx || dy);
}

static void mark_lines(const uint16_t *e)
{
    int x, y, w, h;
    if (!obj_box(e, &x, &y, &w, &h))
        return;
    if ((e[0] & 0x300) == 0x300)
        h *= 2;
    for (h += y; y < h; y++) {
        if (y + view.shift_y >= 0 && y + view.shift_y < view.height)
            two_pictures[y + view.shift_y] = 1;
        if (view.shift_y && y >= 0 && y < HUD_BAND && y + raise_top < view.height)
            two_pictures[y + raise_top] = 1;    /* the status display's sprites may be raised to the top (hud_raise) */
    }
}

static int windows_fast;         /* SS_SMOOTH=1: compose_plain also serves the rows with windows */

static void find_alternating(void)
{
    static struct seen_obj seen[128];
    static uint8_t due_entry[TRACKS], due_kept[TRACKS];
    static uint16_t due[TRACKS];
    static int16_t due_x[TRACKS], due_y[TRACKS];
    static int enabled = -1;
    uint8_t order[32][128], counts[32];
    uint32_t frame = (uint32_t)ss_frame_number();
    int i, n, score;

    if (enabled < 0) {
        enabled = !(getenv("SS_FLICKER") && getenv("SS_FLICKER")[0] == '0');
        windows_fast = getenv("SS_SMOOTH") && getenv("SS_SMOOTH")[0] == '1';
    }
    frame_is_new = !frame_known || frame != frame_drawn;
    if (!frame_is_new)
        return;                         /* the same frame drawn again (a screenshot): nothing has changed */
    if (!frame_known || frame != frame_drawn + 1)
        memset(tracks, 0, sizeof tracks);       /* frames were left out (a skipped scene): start afresh */
    frame_known = 1;
    frame_drawn = frame;
    /* where the camera is (the scroll of the field's map): a sprite of the world moves on the screen by what the
     * camera moved */
    camera_x = camera_y = 0;
    for (i = 0; i < 4; i++)
        if (view.world && view.bg[i].map) {
            camera_x = view.bg[i].scroll_x;
            camera_y = view.bg[i].scroll_y;
            break;
        }
    memset(only_now, 0, sizeof only_now);
    memset(obj_moved, 1, sizeof obj_moved);
    memset(two_pictures, 0, sizeof two_pictures);
    copy_count = 0;
    for (n = 0; n < TRACKS; n++) {
        struct track *t = &tracks[n];
        t->seen = (uint16_t)(t->seen << 1);
        if (!(t->seen & 0x0E))
            t->seen = 0;                /* not seen for three frames: forgotten */
        /* those that alternate, were hidden in the last frame and are due back in this one: where, and their record */
        due[n] = 0;
        if (t->seen && alternates_away((unsigned)t->seen >> 1)) {
            int x, y;
            track_place(t, (int)(frame - t->last), &x, &y);
            due[n] = t->seen;
            due_x[n] = (int16_t)x;
            due_y[n] = (int16_t)y;
            due_entry[n] = t->entry;
            due_kept[n] = t->kept;
        }
    }

    /* the sprites of this frame, each with the record that fits it best */
    memset(counts, 0, sizeof counts);
    for (i = 0; i < 128; i++) {
        const uint16_t *e = OAM + i * 4;
        struct seen_obj *s = &seen[i];
        int x, y, w, h;
        s->track = -1;
        s->content = 0;
        if (!(IO16(0) & 0x1000) || !obj_box(e, &x, &y, &w, &h) || !(s->content = obj_content(e, w, h)))
            continue;
        s->kind = (uint16_t)((e[0] >> 8) | (e[1] >> 14) << 8 | (e[2] >> 10) << 10);
        s->x = (int16_t)x;
        s->y = (int16_t)y;
        if (best_track(s, 1, &score) >= 0)
            order[score][counts[score]++] = (uint8_t)i;
    }
    /* the closest fits first, so that of two sprites that look alike each gets its own record */
    for (score = 0; score < 32; score++)
        for (n = 0; n < counts[score]; n++) {
            int found, unused;
            i = order[score][n];
            found = best_track(&seen[i], 1, &unused);
            if (found >= 0)
                track_seen(&tracks[found], &seen[i], i);
        }
    for (i = 0; i < 128; i++) {
        struct seen_obj *s = &seen[i];
        int found, earlier = -1;
        if (!s->content || s->track >= 0)
            continue;
        /* A picture not seen before. If a sprite of this kind was close by in the last frame and is not there
         * now, this is its next animation picture (or the thing it takes turns with): a new record, which starts
         * with that sprite's record of frames, so that a sprite that only changes its picture counts as having
         * been here all along. Else it may be a hidden sprite that came back with its next picture. */
        for (n = 0; n < TRACKS; n++)
            if ((tracks[n].seen & 3) == 2 && tracks[n].kind == s->kind && apart(s->x - tracks[n].x, s->y - tracks[n].y) <= 16
                && (earlier < 0 || apart(s->x - tracks[n].x, s->y - tracks[n].y) < apart(s->x - tracks[earlier].x, s->y - tracks[earlier].y)))
                earlier = n;
        found = earlier < 0 ? best_track(s, 0, &score) : -1;
        if (found >= 0) {               /* a hidden sprite came back with its next animation picture */
            track_seen(&tracks[found], s, i);
            continue;
        }
        for (n = 0; n < TRACKS && tracks[n].seen; n++)
            ;
        if (n < TRACKS) {               /* a sprite not seen before (when all records are in use it is simply drawn) */
            struct track *t = &tracks[n];
            unsigned record = earlier >= 0 ? tracks[earlier].seen | 1u : 1;
            int x, y, w, h, u;
            /* A character is made of several sprites, and its next animation picture can be cut into pieces of
             * other sizes. A new sprite that lies over an alternating one that is due back now, with the same
             * palette and priority, is the next piece of the same thing: it takes over that record of frames. */
            obj_box(OAM + i * 4, &x, &y, &w, &h);
            for (u = 0; u < TRACKS && earlier < 0 && record == 1; u++) {
                int ux, uy, uw, uh;
                if (!due[u] || ((tracks[u].kind ^ s->kind) & 0xFC00) || !obj_box(kept[due_kept[u]].oam + due_entry[u] * 4, &ux, &uy, &uw, &uh))
                    continue;
                ux = due_x[u];
                uy = due_y[u];
                if (x < ux + uw + 4 && ux < x + w + 4 && y < uy + uh + 4 && uy < y + h + 4)
                    record = due[u] | 1u;
            }
            memset(t, 0, sizeof *t);
            t->content = s->content;
            t->kind = s->kind;
            t->born = t->last = t->before = frame;
            t->x = s->x; t->y = s->y;
            t->camera_x = (int16_t)camera_x; t->camera_y = (int16_t)camera_y;
            t->entry = (uint8_t)i;
            t->kept = (uint8_t)(frame % KEPT);
            t->seen = (uint16_t)record;
            s->track = (int16_t)n;
        }
    }
    /* A sprite that is back where it was two frames ago has not alternated if a sprite of its kind turned up
     * close by in between and is gone again now: that is one sprite going there and back (bouncing off a wall,
     * shaking, a lunge in an attack animation), and it must stay solid. Its record starts again. (Two things
     * that really take turns close to each other pass this the second time round: by then both are known.) */
    for (n = 0; n < TRACKS; n++) {
        struct track *t = &tracks[n];
        if ((t->seen & 3) != 1 || t->seen == 1)
            continue;
        for (i = 0; i < TRACKS; i++) {
            const struct track *u = &tracks[i];
            if (u->seen && !(u->seen & 1) && u != t && u->kind == t->kind && u->born > t->before
                && apart(u->x - t->x, u->y - t->y) <= 16 * (int)(frame - t->before)) {
                t->seen = 1;
                break;
            }
        }
    }
    if (!enabled)
        return;
    for (n = 0; n < TRACKS; n++) {
        const struct track *t = &tracks[n];
        if (!t->seen)
            continue;
        if (t->seen & 1) {
            if (alternates_here(t->seen)) {
                only_now[t->entry] = 1;
                mark_lines(OAM + t->entry * 4);
            }
        } else if (alternates_away(t->seen) && copy_count < COPIES) {
            const uint16_t *e = kept[t->kept].oam + t->entry * 4;
            int x, y;
            track_place(t, (int)(frame - t->last), &x, &y);
            if (x < -128 || x >= 384 || y <= -64 || y >= H + view.shift_y)
                continue;
            copies[copy_count].entry[0] = (uint16_t)((e[0] & 0xFF00) | (y & 0xFF));
            copies[copy_count].entry[1] = (uint16_t)((e[1] & 0xFE00) | (x & 0x1FF));
            copies[copy_count].entry[2] = e[2];
            copies[copy_count].index = t->entry;
            copies[copy_count].kept = t->kept;
            copies[copy_count].moved = (uint8_t)(x != t->x || y != t->y);
            mark_lines(copies[copy_count].entry);
            copy_count++;
        }
    }
}

/* One sprite on line y, into `line`. `oam` is the sprite table it belongs to (for its rotation), `tiles` its
 * graphics, `colours` its palette if it is drawn from a past frame (NULL: this frame's, looked up later). */
/* Where a sprite table entry goes this frame: its size, its box, its first view row (`start`: the entry covers
 * view rows start .. start + box_h - 1) and whether it was raised to the top or lowered with the message window.
 * 0 if the entry shows nothing. sprite(R, ) and the per-frame row ranges (sprite_rows) both use it, so they agree. */
struct obj_place { int width, height, box_w, box_h, x0, y0, start, raised, world, status; };
/* this frame only sprites the status display's code marked are taken for it (a field), else every unmarked one */
static int hud_marked_only;
static int obj_place(const uint16_t *e, const uint16_t *oam, struct obj_place *p)
{
    uint16_t a0 = e[0], a1 = e[1], a2 = e[2];
    int affine = a0 & 0x100, shape = a0 >> 14, extra = view.width - W;

    if ((!affine && (a0 & 0x200)) || shape == 3)
        return 0;
    p->width = obj_sizes[shape][a1 >> 14][0];
    p->height = obj_sizes[shape][a1 >> 14][1];
    p->box_w = p->width;
    p->box_h = p->height;
    if (affine && (a0 & 0x200)) {
        p->box_w *= 2;
        p->box_h *= 2;
    }
    p->y0 = obj_y(e, p->box_h);
    if (p->y0 == OBJ_HIDDEN)
        return 0;
    p->x0 = a1 & 511;
    /* On the console anything from 240 up is off screen or a wrapped negative position. With a wider view a
     * sprite just right of 240 is visible, so only the top of the range is read as negative. */
    if (p->x0 >= (extra ? 512 - 128 : 240)) p->x0 -= 512;
    p->start = view.shift_y + p->y0;
    p->raised = 0;
    p->world = obj_world(e, oam);       /* drawn for the world: never the status display or the message's contents */
    p->status = hud_marked_only ? (p->world & 2) != 0 : !(p->world & 1);
    p->world &= 1;
    if (hud_raise && p->status && ((a2 >> 10) & 3) == 0 && p->y0 >= 0 && p->y0 + p->box_h <= HUD_BAND
        && (p->x0 + p->box_w / 2 < 72 || p->x0 + p->box_w / 2 >= HUD_SPLIT)) {
        p->start = raise_top + p->y0;   /* a sprite of the status display that goes to a side edge: and to the top (tall view) */
        p->raised = 16;
    }
    if (msg_drop && !p->world && ((a2 >> 10) & 3) == 0 && p->y0 + p->box_h <= msg_bottom
        && (p->y0 >= msg_top || (!msg_shop && p->y0 >= msg_top - 48 && p->x0 + p->box_w <= 72))) {
        p->start = view.shift_y + msg_drop + p->y0;   /* the window's contents and the speaker's portrait go down with it */
        p->raised = 16;
    }
    return 1;
}

/* The view rows each entry of this frame's sprite table covers (empty when it shows nothing): a row only looks
 * at the entries that reach it. */
static int16_t obj_start[128], obj_end[128];
static void sprite_rows(void)
{
    struct obj_place p;
    int i;
    for (i = 0; i < 128; i++) {
        if (obj_place(OAM + i * 4, OAM, &p)) {
            obj_start[i] = (int16_t)p.start;
            obj_end[i] = (int16_t)(p.start + p.box_h);
        } else {
            obj_start[i] = obj_end[i] = 0;
        }
    }
}

static void sprite(struct row_state *R, int Y, const uint16_t *e, const uint16_t *oam, const uint8_t *tiles, const uint16_t *colours, int moved, struct obj_line *out)
{
    uint16_t a0 = e[0], a1 = e[1], a2 = e[2];
    uint16_t dispcnt = RIO16(0);
    int one_dimensional = dispcnt & 0x40, extra = view.width - W;
    int affine = a0 & 0x100, mode = (a0 >> 10) & 3;
    int width, height, box_w, box_h, x0, y0, row, colour256, tile, prio, bank, x, place, columns = view.width, ui = 0;
    int raised;
    int32_t pa = 0x100, pb = 0, pc = 0, pd = 0x100;
    struct obj_place p;

    if (!obj_place(e, oam, &p))
        return;
    width = p.width; height = p.height; box_w = p.box_w; box_h = p.box_h;
    x0 = p.x0; y0 = p.y0; raised = p.raised;
    row = Y - p.start;
    if (row < 0 || row >= box_h)
        return;
    if (page_shown && (Y < view.shift_y || Y >= view.shift_y + H))
        return;                         /* a page is the console's picture: nothing of it above or below it */
    if (msg_shop && row_lowered && !raised)
        return;                         /* where a shop's window has gone down only what went with it shows (a sprite the
                                         * game keeps under the console's last line would show through it) */
    /* where this sprite goes in the view: sprites of a scene with a source map with the world, the icons of
     * the status display to their edge, anything else centred */
    place = view.world ? view.shift : extra / 2;
    colour256 = a0 & 0x2000;
    tile = a2 & 0x3FF;
    prio = (a2 >> 10) & 3;
    if (page_shown && prio == 0) ui = 8;
    if ((hud_at_edges || hud_apart) && p.status && prio == 0 && y0 >= 0 && y0 + box_h <= HUD_BAND) {
        int centre = x0 + box_w / 2;
        if (centre < 72 || centre >= HUD_SPLIT) ui = 8;
        if (centre < 72) place = 0;
        else if (centre >= HUD_SPLIT) place = extra;
        if (hud_apart && (centre < 72 || centre >= HUD_SPLIT)) {    /* into the layer, where the console has it */
            out = out == &obj_now ? &hud_now : &hud_other;
            place = 0;
            columns = W;
        }
    }
    bank = a2 >> 12;
    if (affine) {
        const uint16_t *matrix = oam + ((a1 >> 9) & 31) * 16;
        pa = (int16_t)matrix[3]; pb = (int16_t)matrix[7]; pc = (int16_t)matrix[11]; pd = (int16_t)matrix[15];
    }
    for (x = 0; x < box_w; x++) {
        int sx = x0 + x + place, tx, ty, number, index;
        if (sx < 0 || sx >= columns)
            continue;
        if (page_shown && (sx < view.shift || sx >= view.shift + W))
            continue;                   /* a page is the console's picture: nothing of it belongs beside it */
        if (affine) {
            int dx = x - box_w / 2, dy = row - box_h / 2;
            tx = ((pa * dx + pb * dy) >> 8) + width / 2;
            ty = ((pc * dx + pd * dy) >> 8) + height / 2;
            if (tx < 0 || ty < 0 || tx >= width || ty >= height)
                continue;
        } else {
            tx = (a1 & 0x1000) ? width - 1 - x : x;
            ty = (a1 & 0x2000) ? height - 1 - row : row;
        }
        if (colour256) {
            number = tile + (ty >> 3) * (one_dimensional ? (width >> 3) * 2 : 32) + (tx >> 3) * 2;
            index = tiles[(number & 0x3FF) * 32 + (ty & 7) * 8 + (tx & 7)];
        } else {
            uint8_t byte;
            number = tile + (ty >> 3) * (one_dimensional ? (width >> 3) : 32) + (tx >> 3);
            byte = tiles[(number & 0x3FF) * 32 + (ty & 7) * 4 + ((tx & 7) >> 1)];
            index = (tx & 1) ? byte >> 4 : byte & 15;
            if (index) index += bank * 16;
        }
        if (!index)
            continue;
        if (mode == 2) {
            out->flags[sx] |= 2;
            continue;
        }
        if (prio <= out->prio[sx] || !out->colour[sx]) {
            out->colour[sx] = colours ? (uint16_t)(0x8000 | (colours[index] & 0x7FFF)) : (uint16_t)(0x100 + index + 1);
            out->prio[sx] = (uint8_t)prio;
            out->flags[sx] = (uint8_t)((out->flags[sx] & 2) | (mode == 1) | moved | ui | raised);
        }
    }
}

static void sprites(struct row_state *R, int y, int two)
{
    int i, n;
    memset(obj_now.colour, 0, sizeof obj_now.colour);
    memset(obj_now.prio, 4, sizeof obj_now.prio);
    memset(obj_now.flags, 0, sizeof obj_now.flags);
    if (hud_apart && y - view.shift_y >= 0 && y - view.shift_y < HUD_BAND) {
        memset(hud_now.colour, 0, W * sizeof hud_now.colour[0]);
        memset(hud_now.flags, 0, W);
        memset(hud_other.colour, 0, W * sizeof hud_other.colour[0]);
        memset(hud_other.flags, 0, W);
    }
    for (i = 127; i >= 0; i--)
        if (y >= obj_start[i] && y < obj_end[i])
            sprite(R, y, OAM + i * 4, OAM, VRAM + 0x10000, NULL, obj_moved[i] ? 4 : 0, &obj_now);
    if (!two)
        return;
    /* The other frame's sprites: this frame's without those that alternate, and those that are hidden now, each
     * in the place it had in its own sprite table. The game fills the table without gaps, so the entries behind
     * a hidden sprite have moved up by one: the hidden sprite goes in front of the entry that has its number now. */
    memset(obj_other.colour, 0, sizeof obj_other.colour);
    memset(obj_other.prio, 4, sizeof obj_other.prio);
    memset(obj_other.flags, 0, sizeof obj_other.flags);
    for (i = 127; i >= 0; i--) {
        if (!only_now[i] && y >= obj_start[i] && y < obj_end[i])
            sprite(R, y, OAM + i * 4, OAM, VRAM + 0x10000, NULL, obj_moved[i] ? 4 : 0, &obj_other);
        for (n = 0; n < copy_count; n++)
            if (copies[n].index == i)
                sprite(R, y, copies[n].entry, kept[copies[n].kept].oam, kept[copies[n].kept].tiles, kept[copies[n].kept].colours,
                       copies[n].moved ? 4 : 0, &obj_other);
    }
}

static uint32_t to_rgb(uint16_t c)
{
    uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    return 0xFF000000u | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
}

static uint16_t blend(uint16_t top, uint16_t bottom, int eva, int evb)
{
    int r = ((top & 31) * eva + (bottom & 31) * evb) >> 4;
    int g = (((top >> 5) & 31) * eva + ((bottom >> 5) & 31) * evb) >> 4;
    int b = (((top >> 10) & 31) * eva + ((bottom >> 10) & 31) * evb) >> 4;
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return (uint16_t)(r | g << 5 | b << 10);
}

static uint16_t fade(uint16_t c, int amount, int to_white)
{
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    if (to_white) {
        r += ((31 - r) * amount) >> 4; g += ((31 - g) * amount) >> 4; b += ((31 - b) * amount) >> 4;
    } else {
        r -= (r * amount) >> 4; g -= (g * amount) >> 4; b -= (b * amount) >> 4;
    }
    return (uint16_t)(r | g << 5 | b << 10);
}

static int inside(int low, int high, int value)
{
    return low <= high ? (value >= low && value < high) : (value >= low || value < high);
}


static uint8_t edge_darkness[MAXW];
static uint8_t edge_row_darkness[MAXH];    /* the same at the top and bottom ends of a map, on a taller view */

/* Anchor the fade to the visible map when it ends inside the viewport. Otherwise
 * keep it at the viewport edge, within the extra columns on narrow displays. */
static void prepare_edge_fade(void)
{
    int left = view.hud_left, right = view.hud_right;
    int left_extension = (view.width - W) / 2, right_extension = view.width - W - left_extension;
    memset(edge_darkness, 0, sizeof edge_darkness);
    memset(edge_row_darkness, 0, sizeof edge_row_darkness);
    /* A taller view fades the map's first and last rows the same way, so a map that ends inside the canvas
     * meets the black around it softly; the corners combine both fades and come out rounded. */
    if (view.world && view.height > H && view.map_top >= 0 && view.map_bottom <= view.height
        && view.map_bottom - view.map_top >= 2 * EDGE_FADE) {
        int top = view.map_top, bottom = view.map_bottom;
        int top_fade = top > 0 || view.shift_y >= EDGE_FADE ? EDGE_FADE : view.shift_y;
        int bottom_fade = bottom < view.height || view.height - H - view.shift_y >= EDGE_FADE ? EDGE_FADE
                          : view.height - H - view.shift_y;
        memset(edge_row_darkness, 16, (size_t)top);
        memset(edge_row_darkness + bottom, 16, (size_t)(view.height - bottom));
        for (int d = 0; d < top_fade; d++) {
            int remaining = top_fade - d;
            edge_row_darkness[top + d] = (uint8_t)(remaining * remaining * 16 / (top_fade * top_fade));
        }
        for (int d = 0; d < bottom_fade; d++) {
            int remaining = bottom_fade - d;
            edge_row_darkness[bottom - 1 - d] = (uint8_t)(remaining * remaining * 16 / (bottom_fade * bottom_fade));
        }
    }
    if (!view.world || view.width <= W || left < 0 || left > view.width - W || right < left + W || right > view.width)
        return;
    int left_fade = left > 0 || left_extension >= EDGE_FADE ? EDGE_FADE : left_extension;
    int right_fade = right < view.width || right_extension >= EDGE_FADE ? EDGE_FADE : right_extension;
    memset(edge_darkness, 16, (size_t)left);
    memset(edge_darkness + right, 16, (size_t)(view.width - right));
    for (int d = 0; d < left_fade; d++) {
        int remaining = left_fade - d;
        edge_darkness[left + d] = (uint8_t)(remaining * remaining * 16 / (left_fade * left_fade));
    }
    for (int d = 0; d < right_fade; d++) {
        int remaining = right_fade - d;
        edge_darkness[right - 1 - d] = (uint8_t)(remaining * remaining * 16 / (right_fade * right_fade));
    }
}

/* Attenuate the field before blending it with UI, so a translucent menu retains its
 * own colours and shows the same faded field through it as through an empty pixel. */
static uint16_t edge_colour(struct row_state *R, uint16_t colour, int layer, int X, const struct obj_line *obj)
{
    unsigned column = edge_darkness[X], darkness = column + edge_row - column * edge_row / 16;
    if (!darkness)
        return colour;
    if (layer == LAYER_OBJ) {
        if (obj->flags[X] & 8)
            return colour;             /* page and status-display sprites */
    } else if (layer < 4 && !view.bg[layer].map) {
        return colour;                 /* UI background */
    }
    return fade(colour, darkness, 0);
}

/* One pixel of the picture with the sprites of `obj`: the layers in their order, the windows, the blending and
 * the fades. `moved` tells whether what is shown in front moved since the last frame. */
enum { COMPOSE_TRANSPARENT = 0x100 };

static uint16_t compose(struct row_state *R, int X, int Y, const struct obj_line *obj, int *moved)
{
    int mask = 0x3F, top = LAYER_BACKDROP, second = LAYER_BACKDROP, p, n;
    uint16_t dispcnt = line.dispcnt, bldcnt = line.bldcnt;
    uint16_t top_colour = PAL[0], second_colour = PAL[0];
    int obj_visible, semi = 0, edge_blended = 0;
    /* window rows are native too: rows above and below take the edge line's; the raised status display its own */
    int y = (raised_px[X] || (obj->flags[X] & 16)) ? Y - raise_top : Y - view.shift_y;
    if (row_lowered)
        y = Y - view.shift_y - msg_drop;    /* the message window's own lines, windows included */
    else if (msg_drop && Y - view.shift_y >= msg_top && Y - view.shift_y < msg_bottom)
        y = 0;                              /* where the window was: its window box has gone down with it */
    int outside = view.world && (X < view.hud_left || X >= view.hud_right || Y < view.map_top || Y >= view.map_bottom);
    if (y < 0) y = 0;
    if (y > H - 1) y = H - 1;
    if (outside)
        top_colour = second_colour = 0;     /* beside a map narrower than the view there is nothing: black, which continues the dark around the map */
    /* Past the map's last row there is no background either: a layer without a source map (the message window's
     * fill) would otherwise repeat its hardware ring there. Sprites still show. */
    int past_map = outside && !row_lowered && (Y < view.map_top || Y >= view.map_bottom) && !raised_px[X] && !(obj->flags[X] & 16);
    if (line.windows) {
        /* window coordinates are native; the columns beyond the console's screen take the edge value, so a
         * full-screen mask (the scene-change blackout) covers them too */
        int x = X - (view.width - W) / 2;      /* the console's columns are always the middle ones */
        uint16_t winin = RIO16(0x48), winout = RIO16(0x4A);
        if (x < 0) x = 0;
        if (x > W - 1) x = W - 1;
        if ((dispcnt & 0x2000) && inside(RIO16(0x44) >> 8, RIO16(0x44) & 255, y) && inside(RIO16(0x40) >> 8, RIO16(0x40) & 255, x))
            mask = winin & 0x3F;
        else if ((dispcnt & 0x4000) && inside(RIO16(0x46) >> 8, RIO16(0x46) & 255, y) && inside(RIO16(0x42) >> 8, RIO16(0x42) & 255, x))
            mask = (winin >> 8) & 0x3F;
        else if ((dispcnt & 0x8000) && (dispcnt & 0x1000) && (obj->flags[X] & 2))
            mask = (winout >> 8) & 0x3F;
        else
            mask = winout & 0x3F;
    }
    if (past_map)
        mask &= 0x10;
    obj_visible = (dispcnt & 0x1000) && (mask & 0x10) && obj->colour[X];
    /* The front-most pixel: the layers from the front, the sprite in front of the backgrounds of its own
     * priority, stopping at the first that shows something. The one under it is only looked for when a blend
     * needs it. */
    p = obj_visible ? obj->prio[X] : -1;
    n = line.count - 1;
#define NEXT_LAYER(LAYER_, COLOUR_)     for (;;) {         int bg;         uint16_t index;         if (p >= 0 && (n < 0 || line.order_prio[n] >= p)) {             p = -1;             LAYER_ = LAYER_OBJ;             COLOUR_ = (obj->colour[X] & 0x8000) ? (uint16_t)(obj->colour[X] & 0x7FFF) : PAL[obj->colour[X] - 1];             break;         }         if (n < 0)             break;         bg = line.order[n--];         index = line_bg[bg][X];         if (index && (mask & (1 << bg))) {             LAYER_ = bg;             COLOUR_ = PAL[index - 1];             break;         }     }
    NEXT_LAYER(top, top_colour)
    semi = top == LAYER_OBJ ? obj->flags[X] & 1 : 0;
    if (semi || ((mask & 0x20) && (bldcnt & (1 << top)) && ((bldcnt >> 6) & 3) == 1))
        NEXT_LAYER(second, second_colour)
#undef NEXT_LAYER
    if (semi && (bldcnt & (0x100 << second))) {
        top_colour = blend(edge_colour(R, top_colour, top, X, obj),
                           edge_colour(R, second_colour, second, X, obj), line.eva, line.evb);
        edge_blended = 1;
    } else if ((mask & 0x20) && (bldcnt & (1 << top))) {
        switch ((bldcnt >> 6) & 3) {
        case 1:
            if (bldcnt & (0x100 << second)) {
                top_colour = blend(edge_colour(R, top_colour, top, X, obj),
                                   edge_colour(R, second_colour, second, X, obj), line.eva, line.evb);
                edge_blended = 1;
            }
            break;
        case 2: top_colour = fade(top_colour, line.evy, 1); break;
        case 3: top_colour = fade(top_colour, line.evy, 0); break;
        }
    }
    if (!edge_blended)
        top_colour = edge_colour(R, top_colour, top, X, obj);
    *moved = top == LAYER_OBJ ? obj->flags[X] & 4 : top < 4 ? line.moved[top] : 0;
    if (view.transparent_outside && outside && !top_colour) {
        /* Field graphics already fade to black outside the map. Keep UI over
         * the platform background, but omit the resulting world silhouettes. */
        int world_pixel = top == LAYER_BACKDROP || (top == LAYER_OBJ ? !(obj->flags[X] & 8) : view.bg[top].map != NULL);
        if (world_pixel)
            *moved |= COMPOSE_TRANSPARENT;
    }
    return top_colour;
}

/* What the display's windows let through in each column of console line y, for compose_plain: the same rules as in
 * compose, worked out once for the row. WINDOW_SPRITES: outside both windows, where a sprite-window pixel has rules
 * of its own. (The game hides a scene change behind a window over the whole screen that lets nothing through.) */
enum { WINDOW_SPRITES = 0x80 };
static void window_columns(struct row_state *R, int y, uint8_t *let)
{
    uint16_t dispcnt = line.dispcnt, winin = RIO16(0x48), winout = RIO16(0x4A);
    int left = (view.width - W) / 2, X;
    int in0 = (dispcnt & 0x2000) && inside(RIO16(0x44) >> 8, RIO16(0x44) & 255, y);
    int in1 = (dispcnt & 0x4000) && inside(RIO16(0x46) >> 8, RIO16(0x46) & 255, y);
    int low0 = RIO16(0x40) >> 8, high0 = RIO16(0x40) & 255, low1 = RIO16(0x42) >> 8, high1 = RIO16(0x42) & 255;
    uint8_t rest = (uint8_t)((winout & 0x3F) | ((dispcnt & 0x9000) == 0x9000 ? WINDOW_SPRITES : 0));
    for (X = 0; X < view.width; X++) {
        int x = X - left;
        if (x < 0) x = 0;
        if (x > W - 1) x = W - 1;
        let[X] = in0 && inside(low0, high0, x) ? winin & 0x3F : in1 && inside(low1, high1, x) ? (winin >> 8) & 0x3F : rest;
    }
}

/* compose(R, ) for the common pixel, in fewer steps: a row with no edge fade, inside the map, and a pixel whose
 * front-most layer needs no second one (no semi-transparent sprite, no alpha blend). `let` is the row's
 * window_columns, NULL without windows.
 * Returns 0 for any other pixel, which compose() then draws: the result is the same either way. */
static inline __attribute__((always_inline)) int compose_plain(struct row_state *R, int X, const struct obj_line *obj, const uint8_t *let, uint16_t *colour_out, int *moved)
{
    int mask = 0x3F;
    if (let) {
        if (raised_px[X] || (obj->flags[X] & 16))
            return 0;                   /* the raised status display: the windows of its own line */
        mask = let[X];
        if ((mask & WINDOW_SPRITES) && (obj->flags[X] & 2))
            mask = RIO16(0x4A) >> 8;
    }
    int p = ((line.dispcnt & 0x1000) && (mask & 0x10) && obj->colour[X]) ? obj->prio[X] : -1;
    int n = (mask & 0x0F) ? line.count - 1 : -1, top = LAYER_BACKDROP;
    uint16_t colour = PAL[0];
    for (;;) {
        if (p >= 0 && (n < 0 || line.order_prio[n] >= p)) {
            top = LAYER_OBJ;
            colour = (obj->colour[X] & 0x8000) ? (uint16_t)(obj->colour[X] & 0x7FFF) : PAL[obj->colour[X] - 1];
            break;
        }
        if (n < 0)
            break;
        {
            int bg = line.order[n--];
            uint16_t index = line_bg[bg][X];
            if (index && (mask & (1 << bg))) {
                top = bg;
                colour = PAL[index - 1];
                break;
            }
        }
    }
    if (top == LAYER_OBJ && (obj->flags[X] & 1))
        return 0;                       /* a semi-transparent sprite: blended with what is under it */
    if ((mask & 0x20) && (line.bldcnt & (1 << top))) {
        switch ((line.bldcnt >> 6) & 3) {
        case 1: return 0;               /* alpha blend with the layer under it */
        case 2: colour = fade(colour, line.evy, 1); break;
        case 3: colour = fade(colour, line.evy, 0); break;
        }
    }
    *moved = top == LAYER_OBJ ? obj->flags[X] & 4 : top < 4 ? line.moved[top] : 0;
    *colour_out = colour;
    return 1;
}

/* One pixel of the status display's layer with the sprites of `obj`: 0 where the display has nothing, else its
 * colour with the line's windows and fades, as compose does it for the picture. What is under the display is not
 * known here (the platform puts the layer over the picture at another size), so where the game blends the
 * display with what is behind it the pixel is given the blend's first weight as its opacity. */
static uint32_t hud_pixel(struct row_state *R, int x, int y, const struct obj_line *obj)
{
    int mask = 0x3F, top = -1, n;
    uint16_t dispcnt = line.dispcnt, bldcnt = line.bldcnt, colour = 0;
    uint32_t opacity = 255;

    if (line.windows) {
        uint16_t winin = RIO16(0x48), winout = RIO16(0x4A);
        if ((dispcnt & 0x2000) && inside(RIO16(0x44) >> 8, RIO16(0x44) & 255, y) && inside(RIO16(0x40) >> 8, RIO16(0x40) & 255, x))
            mask = winin & 0x3F;
        else if ((dispcnt & 0x4000) && inside(RIO16(0x46) >> 8, RIO16(0x46) & 255, y) && inside(RIO16(0x42) >> 8, RIO16(0x42) & 255, x))
            mask = (winin >> 8) & 0x3F;
        else
            mask = winout & 0x3F;
    }
    if ((dispcnt & 0x1000) && (mask & 0x10) && obj->colour[x]) {        /* its sprites are in front of everything */
        top = LAYER_OBJ;
        colour = (obj->colour[x] & 0x8000) ? (uint16_t)(obj->colour[x] & 0x7FFF) : PAL[obj->colour[x] - 1];
    }
    for (n = line.count - 1; n >= 0 && top < 0; n--) {
        int bg = line.order[n];
        if ((hud_line & (1 << bg)) && hud_bg[bg][x] && (mask & (1 << bg))) {
            top = bg;
            colour = PAL[hud_bg[bg][x] - 1];
        }
    }
    if (top < 0)
        return 0;
    if (top == LAYER_OBJ && (obj->flags[x] & 1)) {
        opacity = (uint32_t)line.eva * 255 / 16;
    } else if ((mask & 0x20) && (bldcnt & (1 << top))) {
        switch ((bldcnt >> 6) & 3) {
        case 1: if (bldcnt & 0x3F00) opacity = (uint32_t)line.eva * 255 / 16; break;
        case 2: colour = fade(colour, line.evy, 1); break;
        case 3: colour = fade(colour, line.evy, 0); break;
        }
    }
    return opacity << 24 | (to_rgb(colour) & 0x00FFFFFFu);
}

/* A line of the layer. Where one of its sprites alternates the pixel is half of each of the two pictures, as in
 * the picture itself (see "sprites that alternate"). */
static void hud_row(struct row_state *R, int y, int two)
{
    uint32_t *out = hud_pixels + y * W;
    int x;
    for (x = 0; x < W; x++) {
        uint32_t now = hud_pixel(R, x, y, &hud_now);
        if (two && (hud_now.colour[x] != hud_other.colour[x] || hud_now.flags[x] != hud_other.flags[x])) {
            uint32_t other = hud_pixel(R, x, y, &hud_other), a = now >> 24, b = other >> 24;
            if (a + b) {                /* each colour by its opacity, and half of the two opacities */
                uint32_t red = (((now >> 16) & 255) * a + ((other >> 16) & 255) * b) / (a + b);
                uint32_t green = (((now >> 8) & 255) * a + ((other >> 8) & 255) * b) / (a + b);
                uint32_t blue = ((now & 255) * a + (other & 255) * b) / (a + b);
                now = ((a + b + 1) / 2) << 24 | red << 16 | green << 8 | blue;
            }
        }
        out[x] = now;
    }
}

void ss_ppu_hud_layer(int on)
{
    hud_wanted = on != 0;
}

const uint32_t *ss_ppu_hud(void)
{
    return hud_apart ? hud_pixels : NULL;
}

/* What a frame leaves behind for the frames after it: the sprite table, the sprites' tiles and their colours. */
static void keep_frame(void)
{
    int n = (int)(frame_drawn % KEPT);
    if (!frame_is_new)
        return;
    memcpy(kept[n].oam, OAM, sizeof kept[n].oam);
    memcpy(kept[n].tiles, VRAM + 0x10000, sizeof kept[n].tiles);
    memcpy(kept[n].colours, PAL + 0x100, sizeof kept[n].colours);
    memcpy(kept[n].world, world_now, sizeof kept[n].world);
    memcpy(kept[n].y, y_now, sizeof kept[n].y);
    memcpy(kept[n].y_known, y_known_now, sizeof kept[n].y_known);
}

static void take_view(const struct ss_view *requested)
{
    if (requested) {
        view = *requested;
    } else {
        memset(&view, 0, sizeof view);
        view.width = W;
    }
    if (!view.hud_right) view.hud_right = view.width;
    if (view.width < W) view.width = W;
    if (view.width > MAXW) view.width = MAXW;
    if (view.height < H) view.height = H;
    if (view.height > MAXH) view.height = MAXH;
    view.shift_y = (view.height - H) / 2;
    if (!view.map_bottom) view.map_bottom = view.height;
}

/* A frame that is not drawn (a machine too slow for every picture leaves some out, see ss_plat_present). Which
 * sprites alternate is told from every frame in a row, so the frame is still looked at; nothing is drawn. */
void ss_ppu_unseen(const struct ss_view *requested)
{
    take_view(requested);
    find_alternating();
    keep_frame();
}

static uint32_t place[MAXH][4];     /* where each background was on each row of the last frame */

/* Rows from .. to-1 of the picture with the band state R. With per-line registers each row reads its line's own
 * (frame.c's copies, through R->io_); otherwise every row reads the frame's. The registers themselves are not
 * written, so bands of a frame with per-line registers can be drawn at once too. */
static void render_rows(struct row_state *R, uint32_t *pixels, int pitch_pixels, int from, int to, int per_line, int wide)
{
    int mode = 0, y, Y, X, n;
    for (Y = from; Y < to; Y++) {
        uint32_t *out = pixels + Y * pitch_pixels;
        uint8_t *calm = still + Y * view.width;
        int two, native_row, line_y;
        y = Y - view.shift_y;           /* the console's line on this row */
        edge_row = edge_row_darkness[Y];
        row_lowered = msg_drop && y - msg_drop >= msg_top && y - msg_drop < msg_bottom;
        native_row = y >= 0 && y < H;
        line_y = y < 0 ? 0 : y >= H ? H - 1 : y;    /* the registers of the nearest line */
        if (view.shift_y)
            memset(raised_px, 0, (size_t)view.width);
        R->io_ = per_line ? ss_line_registers(line_y) : (const uint8_t *)(uintptr_t)SS_IO;
        if (Y == from || per_line) {
            line.dispcnt = RIO16(0); line.bldcnt = RIO16(0x50);
            mode = line.dispcnt & 7; line.eva = RIO16(0x52) & 31; line.evb = (RIO16(0x52) >> 8) & 31; line.evy = RIO16(0x54) & 31;
            line.windows = line.dispcnt & 0xE000;
            if (line.eva > 16) line.eva = 16;
            if (line.evb > 16) line.evb = 16;
            if (line.evy > 16) line.evy = 16;
            for (n = 0; n < 4; n++) {
                line.prio[n] = RIO16(0x08 + n * 2) & 3;
                line.enabled[n] = (line.dispcnt & (0x100 << n)) && ((mode == 0) || (mode == 1 && n < 3) || (mode == 2 && n >= 2));
            }
            line.count = 0;
            for (X = 3; X >= 0; X--)
                for (n = 3; n >= 0; n--)
                    if (line.enabled[n] && line.prio[n] == X) {
                        line.order[line.count] = n;
                        line.order_prio[line.count++] = X;
                    }
        }
        for (n = 0; n < 4; n++) {
            /* where the background is: its scroll, or everything that places a rotated one */
            uint32_t at = RIO32(0x10 + n * 4) & 0x01FF01FFu;
            if (n >= 2 && mode != 0)
                at = RIO32(0x20 + (n - 2) * 0x10) * 31u + RIO32(0x24 + (n - 2) * 0x10) * 131u + RIO32(0x28 + (n - 2) * 0x10) * 7u + RIO32(0x2C + (n - 2) * 0x10);
            if (view.bg[n].map)
                at += (uint32_t)view.shift << 9;
            line.moved[n] = at != place[Y][n];
            if (frame_is_new)
                place[Y][n] = at;
        }
        if (line.dispcnt & 0x80) {
            for (X = 0; X < view.width; X++) out[X] = 0xFFFFFFFFu;
            memset(calm, 1, (size_t)view.width);
            if (hud_apart && native_row && y < HUD_BAND)
                memset(hud_pixels + y * W, 0, W * sizeof hud_pixels[0]);
            continue;
        }
        hud_line = 0;
        for (n = 0; n < 4; n++) {
            if (!line.enabled[n]) continue;
            if ((mode == 1 && n == 2) || mode == 2) affine_background(R, n, Y);
            else text_background(R, n, Y);
        }
        two = two_pictures[Y] && (line.dispcnt & 0x1000);
        if (line.dispcnt & 0x1000) sprites(R, Y, two);
        if (hud_apart && native_row && y < HUD_BAND)
            hud_row(R, y, two);
        /* compose_plain serves this row's pixels when nothing of the row needs the full rules */
        int plain_row = (!line.windows || windows_fast) && !edge_row && Y >= view.map_top && Y < view.map_bottom;
        uint8_t columns[MAXW];
        const uint8_t *let = NULL;
        if (line.windows && plain_row) {
            if (row_lowered || (msg_drop && y >= msg_top && y < msg_bottom)) {
                plain_row = 0;          /* the message window's lines, where they went and where they were */
            } else {
                window_columns(R, line_y, columns);
                let = columns;
            }
        }
        for (X = 0; X < view.width; X++) {
            int moved, moved_other;
            uint32_t colour;
            uint16_t pixel;
            if (!view.world && !view.menu_background && wide && !raised_px[X] &&
                (row_lowered ? X < (view.width - W) / 2 || X >= (view.width + W) / 2
                             : !native_row || (native_x(X, y) < 0 && y >= view.hud_rows))) {
                out[X] = 0x00000000u;     /* transparent: the platform shows its own field there */       /* side bars of a scene that keeps the console's composition */
                calm[X] = 0;
                continue;
            }
            if (!(plain_row && !edge_darkness[X] && !(view.world && (X < view.hud_left || X >= view.hud_right))
                  && (let ? compose_plain(R, X, &obj_now, let, &pixel, &moved) : compose_plain(R, X, &obj_now, NULL, &pixel, &moved))))
                pixel = compose(R, X, Y, &obj_now, &moved);
            colour = (moved & COMPOSE_TRANSPARENT) ? 0 : to_rgb(pixel);
            if (two && (obj_now.colour[X] != obj_other.colour[X] || obj_now.prio[X] != obj_other.prio[X] || obj_now.flags[X] != obj_other.flags[X])) {
                /* something alternates here: half of this frame's picture, half of the other frame's */
                uint16_t other_pixel;
                if (!(plain_row && !edge_darkness[X] && !(view.world && (X < view.hud_left || X >= view.hud_right))
                      && compose_plain(R, X, &obj_other, let, &other_pixel, &moved_other)))
                    other_pixel = compose(R, X, Y, &obj_other, &moved_other);
                uint32_t other = (moved_other & COMPOSE_TRANSPARENT) ? 0 : to_rgb(other_pixel);
                if (colour && other)
                    colour = 0xFF000000u | (((colour >> 1) & 0x7F7F7F) + ((other >> 1) & 0x7F7F7F) + ((colour | other) & 0x010101));
                moved |= moved_other;
            }
            out[X] = colour;
            calm[X] = (uint8_t)!moved;
        }
    }
}

static struct { uint32_t *pixels; int pitch, wide, per_line; } render_job;

static void render_band(void *unused, int band)
{
    int from = band * ROW_BAND, to = from + ROW_BAND;
    (void)unused;
    if (to > view.height) to = view.height;
    render_rows(&row_slots[band], render_job.pixels, render_job.pitch, from, to, render_job.per_line, render_job.wide);
}

void ss_ppu_render(uint32_t *pixels, int pitch_pixels, const struct ss_view *requested)
{
    int wide, frontend;
    int per_line = ss_line_registers(0) != NULL;

    take_view(requested);
    wide = view.width > W || view.height > H;
    find_alternating();
    prepare_edge_fade();
    page_shown = view.world && wide && (IO16(0) & 7) == 0 && page_open();
    hud_at_edges = view.world && wide && (IO16(0) & 7) == 0 && !page_shown;
    hud_apart = hud_wanted && view.world && (IO16(0) & 7) == 0 && !(wide ? page_shown : page_open());
    /* A menu page drawn over a field map (Status, Objects: the marble layer passes for a map) keeps the status
     * display with the page, as the PC picture does: only the field itself raises it. */
    frontend = ss_frontend_picture();
    hud_raise = hud_at_edges && !hud_apart && view.shift_y > 0 && !frontend;
    raise_top = view.shift_y >= MENU_HUD_ROWS + HUD_MARGIN ? HUD_MARGIN : 0;
    menu_hud = find_menu_hud(frontend);
    hud_marked_only = view.world && !frontend;
    find_message_window(frontend);
    sprite_rows();
    if (hud_apart) {
        /* the status display's own layer is drawn with state shared by the rows (hud_line): one band */
        render_rows(&row_slots[0], pixels, pitch_pixels, 0, view.height, per_line, wide);
    } else {
        /* bands of ROW_BAND rows, each with its own state, on as many cores as there are */
        render_job.pixels = pixels;
        render_job.pitch = pitch_pixels;
        render_job.wide = wide;
        render_job.per_line = per_line;
        ss_plat_parallel(render_band, NULL, (view.height + ROW_BAND - 1) / ROW_BAND);
    }
    keep_frame();
}
