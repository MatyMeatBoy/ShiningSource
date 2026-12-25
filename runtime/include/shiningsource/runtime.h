/* ShiningSource runtime: the platform layer under the game. Nothing here knows which game it serves. */
#ifndef SHININGSOURCE_RUNTIME_H
#define SHININGSOURCE_RUNTIME_H

#include <stdint.h>
#include "roster.h"

/* GBA address space, mapped at its hardware addresses (dev32 and host64 modes). */
#define SS_EWRAM   0x02000000u   /* 256 KiB */
#define SS_IWRAM   0x03000000u   /*  32 KiB */
#define SS_IO      0x04000000u   /*   1 KiB of registers */
#define SS_PALETTE 0x05000000u   /*   1 KiB */
#define SS_VRAM    0x06000000u   /*  96 KiB */
#define SS_OAM     0x07000000u   /*   1 KiB */
#define SS_ROM     0x08000000u   /* the user's cartridge dump */

/* Map every region and load the ROM file. Returns 0 on success; on failure `error` says which step failed. */
int ss_memory_init(const char *rom_path, const char **error);

#define SS_SCREEN_W 240
#define SS_SCREEN_H 160

#define SS_MAX_VIEW_W 480
#define SS_MAX_VIEW_H 240
#define SS_WIDE_16_9_W (SS_SCREEN_H * 16 / 9)

/* How a picture wider (or taller) than the console's 240 x 160 pixels is composed (see core/ppu.c). */
struct ss_bg_source {
    const uint16_t *map;        /* full tile map of this background (screen entries), or NULL */
    int width, height;          /* in tiles */
    int scroll_x, scroll_y;     /* world pixel shown at native (0, 0) */
};
struct ss_view {
    int width;                  /* 240..SS_MAX_VIEW_W */
    int height;                 /* 160..SS_MAX_VIEW_H; 0 means 160 */
    int world;                  /* the scene has source maps: sprites move with the view */
    int shift;                  /* view column where native x = 0 lands */
    int shift_y;                /* view row where native y = 0 lands: (height - 160) / 2 */
    int hud_rows;               /* top lines whose halves go to the edges of the visible picture */
    int hud_left, hud_right;    /* those edges, as view columns */
    int map_top, map_bottom;    /* view rows the field's tallest map covers (0 and 0: all of them) */
    int transparent_outside;   /* the host supplies the backdrop outside the map */
    int menu_background;       /* continue the shared Items and Status texture outside the native view */
    struct ss_bg_source bg[4];
};
/* The 4:3 canvas: ss_plat_view_width() may pack a height above the width (width = r & 0xFFFF, height = r >> 16,
 * 0 meaning 160). ss_plat_present is then given that height in bits 24..31 of its width argument (the flags below
 * take bits 16..23): `width | flags | (uint32_t)height << 24`, only when the height is not 160. The pixels are
 * width x height, the status display's layer (SS_PRESENT_HUD) follows them. */
#define SS_VIEW_SIZE_WIDTH(r)  ((int)((uint32_t)(r) & 0xFFFFu))
#define SS_VIEW_SIZE_HEIGHT(r) (((uint32_t)(r) >> 16) ? (int)((uint32_t)(r) >> 16) : SS_SCREEN_H)
enum { SS_PRESENT_HEIGHT_SHIFT = 24 };
/* The lowest row (native y) the game's sprite builders keep a sprite part at: 160 as on the console, more with a
 * taller canvas (games/<game>/port/patches.json reads it; drawing only). */
extern int ss_sprite_bottom;
/* The sprite table entries the game draws for the world (characters, enemies, objects, names over a player), as
 * opposed to its status display: entries first .. end-1 of the table being built (patches.json marks them; the
 * marks are cleared when the game starts a new table). A sprite of the world is never taken for the status
 * display and moved to an edge of a wide or tall picture. Drawing only. */
void ss_sprite_world_mark(uint32_t first, uint32_t end);
void ss_sprite_world_reset(void);
/* The entries first .. end-1 the status display's own code draws (patches.json, SS_HUD in code_0805FB7C.c): on a
 * field only these are moved with the status display. Cleared with the world marks. Drawing only. */
void ss_sprite_hud_mark(uint32_t first, uint32_t end);
/* The whole y of sprite table entry `entry` (of the table being built) as the game's sprite renderer computed it:
 * the table keeps 8 bits, and on a tall view some values below and above the console's picture share them.
 * Cleared with the world marks. Drawing only. */
void ss_sprite_true_y(uint32_t entry, int32_t y);

/* Draw the current frame into 32-bit ARGB pixels, `view->width` wide (240 when view is NULL). */
/* Exit code with which the game asks to be started again (its SoftReset). */
enum { SS_EXIT_RESTART = 75 };

void ss_ppu_render(uint32_t *pixels, int pitch_pixels, const struct ss_view *view);
/* The video registers as they were on scanline y of the frame being shown, or NULL when the game changed
 * nothing during the frame (then the registers themselves are the whole frame's). */
enum { SS_LINE_REGISTERS = 0x58 };
const uint8_t *ss_line_registers(int y);
/* Shining Soul engine: describe the field scene's maps for a picture `width` x `height`. 0 if not a field scene. */
int ss_field_view(struct ss_view *view, int width, int height);

/* ---- services every platform provides to the core ---- */

/* Window and sound device. */
int ss_plat_video_init(const char *title);
/* Width the picture should have to fill the window at a whole-number scale (240..SS_MAX_VIEW_W); a 4:3 canvas
 * packs its height above it (SS_VIEW_SIZE_WIDTH / SS_VIEW_SIZE_HEIGHT). */
int ss_plat_view_width(void);
/* Show one `width` x 160 ARGB frame (x height, see SS_PRESENT_HEIGHT_SHIFT),wait for the next 1/59.7275 s, return the held buttons (KEYINPUT bit order).
 * A machine that cannot draw every picture in time: when the platform is more than a frame behind the game's clock
 * it sets SS_PRESENT_LATE in what it returns, and the next frame may then be given without a picture (`width` 0):
 * the platform does everything else of a frame (events, buttons, the clock) and shows nothing new. The game keeps
 * its speed and the sound its pace; only pictures are lost. */
uint16_t ss_plat_present(const uint32_t *pixels, int width);
enum { SS_PRESENT_LATE = 0x8000 };
/* core/ppu.c: a frame goes by without being drawn; the renderer still has to see its sprites (see find_alternating). */
struct ss_view;
void ss_ppu_unseen(const struct ss_view *view);
/* Run work(context, index) for index 0 .. count - 1 and return when all are done: on the host's cores where the
 * platform has them (the GA36 and ARMv7 Android hosts), else one after the other. The pieces must be independent
 * and must not call a platform service. */
void ss_plat_parallel(void (*work)(void *context, int index), void *context, int count);
/* Play one game frame of 48 kHz stereo samples. */
void ss_plat_audio(const int16_t *samples, int frames);
/* Skip scene (core/scene.c). ss_skip_update is called once a frame with the buttons the player holds and returns
 * the buttons the game is given; `view` says how to show the frame. */
struct ss_skip_view {
    int darkness;               /* 0..255, black over the picture (the fade) */
    const char *text;           /* one line to show over the picture, or NULL */
    int present;                /* 0: do not show this frame (the game is running ahead) */
    int mute;                   /* 1: drop this frame's sound */
};
int ss_scene_active(void);
uint16_t ss_skip_update(uint16_t held, struct ss_skip_view *view);
/* Online side of it (core/netlink.c): a vote per player, and one frame of the shared timeline to start at. */
int ss_net_active(void);
enum ss_net_room_status {
    SS_ROOM_IDLE,
    SS_ROOM_CONNECTING,
    SS_ROOM_READY,
    SS_ROOM_UNAVAILABLE,
    SS_ROOM_ACTIVE,
    SS_ROOM_UPDATE
};
enum { SS_ROOM_CODE_LENGTH = 8, SS_ROOM_CODE_CAPACITY = SS_ROOM_CODE_LENGTH + 1 };
#define SS_ROOM_CODE_ALPHABET "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"
enum { SS_LOBBY_PAGE_SIZE = 4, SS_LOBBY_TITLE_MAX = 16 };
struct ss_lobby_room {
    char id[SS_ROOM_CODE_CAPACITY];    /* internal identifier, never typed or displayed */
    uint8_t players;
    char title[SS_LOBBY_TITLE_MAX + 1];
};
void ss_net_lobby_page(uint32_t cursor);
int ss_net_lobby_list(struct ss_lobby_room rooms[SS_LOBBY_PAGE_SIZE], uint32_t *next);
void ss_net_lobby_stop(void);
int ss_net_lobby_enter(const char *id, const char *title);
const char *ss_net_lobby_room_id(void);
const char *ss_net_lobby_room_title(void);
int ss_net_room_ui_enabled(void);
void ss_net_room_generate(char code[SS_ROOM_CODE_CAPACITY]);
int ss_net_room_begin(const char *code, int create);
int ss_net_room_status(void);
void ss_net_room_cancel(void);
int ss_net_couch_can_add(void);
void ss_net_vote(int wants);
void ss_net_votes(int *have, int *need);
int ss_net_skip_now(void);
struct ss_skip_ballot_view {
    int have, need, seconds, owns, voted, committed, back_taken;
};
/* Returns zero for legacy rooms. Buttons: 0 (none), 1 (Start), 2 (B). */
int ss_net_skip_ballot(int kind, int open, int button, struct ss_skip_ballot_view *view);
unsigned long ss_net_label(void);
/* The game's one-time messages, online (core/netlink.c, "messages"): whole, in order, once to every player.
 * Called from the game's own sender and receivers through games/<game>/port/patches.json. */
int ss_net_msg_online(void);
int ss_net_msg_send(const void *data, int size);
int ss_net_msg_next(int *who, void *data, int capacity);
int ss_net_msg_recv(int who, void *data, int capacity);
int ss_net_msg_gone(int who);
int ss_net_msg_left(int who);                  /* gone, and it cannot come back */
void ss_net_msg_passed(unsigned seats);        /* the game passed a barrier without these seats (a bit each) */
void ss_net_flush(void);       /* end of a game frame: send this frame's block now */
/* Joining a game in progress (core/netlink.c, SS_NET_JOIN=1), called from the game through
 * games/<game>/port/patches.json: which seat the game must make a player for now (-1: none); the game is at
 * the point of a map's set-up where a player can be let in; where the game in progress is, for a newcomer
 * (1 and where[0..3], else 0); 1 once in the newcomer's first set-up of a map. */
int ss_net_join_grow(void);
void ss_net_join_anchor(int on);
int ss_net_join_place(int *where);
int ss_net_join_first_init(void);
/* Tests (core/frame.c, SS_INPUT_EXIT): the game's exit task says where an exit of the current map is. */
void ss_test_exit_note(int slot, int x, int y);
/* What the next presented frame carries over the picture: black of the given strength and one line of text
 * (UTF-8; written with the game's typeface when the platform finds it in the ROM, else in capitals without
 * accents). */
void ss_plat_overlay(int darkness, const char *text);

/* The language of the picture last shown (enum ss_game_language). */
int ss_plat_language(void);
/* A notice over the top of the picture for a few seconds: a heading and one line, or two with a newline between them
 * (an achievement's title and description, UTF-8), and, if given, a square icon of `icon_size` x `icon_size` ARGB pixels (at most 128; it is
 * copied). `rebel` gives it the Rebel record's colours. Up to four wait their turn. */
void ss_plat_notice(const char *heading, const char *text, int rebel, const uint32_t *icon, int icon_size);

/* Rebel mode (core/rebel.c). A run started with cheats (SS_CHEATS) is a Rebel run until the program ends: it
 * keeps its own save file, and its achievements go to a local record and never to RetroAchievements.
 * ss_rebel_start is called before the game's main (it chooses the save file); ss_rebel_frame once per frame: it
 * applies the cheats, never while an online session is active, and hands the frame to the achievements of the
 * platform, if it registered any (runtime/achievements). */
enum { SS_RUN_REBEL = 1, SS_RUN_CHEATING = 2, SS_RUN_ONLINE = 4 };
void ss_rebel_start(void);
void ss_rebel_frame(void);
void ss_rebel_set_host(void (*frame)(int run_flags));

/* What the platform's options menu changes in the core while the game runs: the smoothing of fast blinking
 * (core/frame.c), the picture's width (0 follows the window, as without SS_VIEW) and skip scene (core/scene.c). */
void ss_frame_set_smooth(int on);
void ss_frame_set_view(int width);
void ss_skip_set_enabled(int on);

/* Restored Multiplayer Audio: on by default, SS_REMOTE_SFX=0 disables.
 * Local sound paths are always preserved; remote additions require online play. */
int ss_remote_sfx_enabled(void);
void ss_remote_sfx_set_enabled(int on);
int ss_remote_sfx_allowed(int original_local);
int ss_remote_sfx_bow_allowed(int original_local, int clock_running);
void ss_remote_sfx_event(int song);
void ss_remote_sfx_boss_contact(int song);
void ss_remote_sfx_boss_receive(uint32_t cue, uint32_t area);

/* The status display at a size of its own. In a field scene the game's status display (the bars at the top left,
 * the L and R menus under them and at the right) is the top SS_HUD_ROWS lines of the console's picture, parted
 * at column SS_HUD_SPLIT into a group for each side. ss_frame_set_hud(1) asks the core to leave it out of the
 * picture and hand it over as a layer: ss_plat_present is then given SS_PRESENT_HUD with the width in the frames
 * that have one, and SS_SCREEN_W x SS_HUD_ROWS ARGB pixels follow the picture's 160 lines (alpha 0: nothing
 * there). The platform draws each group at its edge of the picture, as large as it likes. Frames without the
 * flag are whole as they are (pages, messages, scenes that keep the console's composition). Off by default. */
enum { SS_HUD_ROWS = 56, SS_HUD_SPLIT = 176, SS_PRESENT_HUD = 0x10000 };
/* Front-end decoration is drawn in the unused columns by the host.
 * The higher scene bit leaves the existing language bits intact. */
enum { SS_PRESENT_WIDE_BRAND = 0x20000, SS_PRESENT_WIDE_MENU = 0x40000,
       SS_PRESENT_WIDE_TITLE = 0x60000, SS_PRESENT_WIDE_MARBLE = 0x80000,
       SS_PRESENT_WIDE_SHOP = 0xa0000, SS_PRESENT_WIDE_TRANSITION = 0xc0000,
       SS_PRESENT_WIDE_FIELD = 0xe0000, SS_PRESENT_WIDE_SAVE = 0x800000,
       SS_PRESENT_WIDE_FOREST = 0x820000, SS_PRESENT_WIDE_INSPECT = 0x840000,
       SS_PRESENT_WIDE_LANGUAGE = 0x860000, SS_PRESENT_WIDE_SOUND = 0x880000,
       SS_PRESENT_WIDE_CATALOG = 0x8a0000, SS_PRESENT_WIDE_SHOP_INSPECT = 0x8c0000,
       SS_PRESENT_WIDE_MASK = 0x8e0000 };
/* Presentation metadata in the existing width argument. Zero denotes English
 * and remains compatible with images built before language metadata. */
enum { SS_PRESENT_LANG_SHIFT = 20, SS_PRESENT_LANG_MASK = 7 << SS_PRESENT_LANG_SHIFT };
int ss_frontend_picture(void);
/* The native title task waits in room selection before it starts character selection. */
int ss_link_room_select(void);
/* Paint room selection or the online lobby, returning 1 only when it owns the frame. */
int ss_link_screen_draw(uint32_t *pixels, int width);
void ss_frame_set_hud(int on);
void ss_ppu_hud_layer(int on);           /* core/ppu.c: the same switch, for the renderer */
const uint32_t *ss_ppu_hud(void);        /* the layer of the picture drawn last, NULL if that picture has none */

/* Quality of life, experimental (core/qol.c): two buttons the console never had, reported above its ten in the
 * mask ss_plat_present returns and in test scripts. ss_qol_keys turns one frame's mask into the buttons the game
 * is given; ss_qol_bar_back(0 = L bar, 1 = R bar) is asked by the game where it steps a bar. The platform owns
 * the switch for the buttons it reports: ss_qol_set_bars turns the option on or off while the game runs (an
 * options menu calls it), ss_qol_bars says how it stands; it starts as SS_QOL_BARS says (off unless 1). */
enum { SS_KEY_L_BACK = 0x0400, SS_KEY_R_BACK = 0x0800 };
uint16_t ss_qol_keys(uint16_t held);
uint16_t ss_qol_scripted(unsigned long mask);
int ss_qol_bar_back(int bar);
void ss_qol_set_bars(int on);
int ss_qol_bars(void);
void ss_qol_set_town_spawn(int on);
int ss_qol_town_spawn(void);
void ss_qol_set_evade_fix(int on);
int ss_qol_evade_fix(void);
void ss_qol_set_counter_fix(int on);
int ss_qol_counter_fix(void);
void ss_qol_set_next_exp(int on);
int ss_qol_next_exp(void);
void ss_qol_next_exp_draw(void);
void ss_qol_set_quick_swap(int on);
int ss_qol_quick_swap(void);
void ss_qol_set_forge(int on);
int ss_qol_forge(void);
void ss_qol_forge_draw(int forging, const uint8_t *slots, int filled, int other, uint32_t value, uint32_t favour);
void ss_qol_forge_clear(void);
void ss_qol_set_fast_dialogs(int on);
int ss_qol_fast_dialogs(void);
void ss_qol_set_cards(int on);
int ss_qol_cards(void);
void ss_qol_cards_load(uint8_t *cards, uint32_t size);
void ss_qol_cards_save(const uint8_t *cards, uint32_t size);
void ss_qol_set_level_cap(int on);
int ss_qol_level_cap(void);
uint32_t ss_qol_level_cap_max_n(void);
uint32_t ss_qol_exp_threshold(uint32_t level_n, const uint32_t *orig_table);
int ss_fix_boss_summons(void);
void ss_set_fix_boss_summons(int on);
void ss_qol_set_stash(int on);
int ss_qol_stash(void);
void ss_qol_stash_tabs_sync(uint16_t *tabs);
void ss_qol_stash_tabs_before_flash_save(uint16_t *flash_tabs);
void ss_qol_stash_load(uint8_t *stash, uint32_t size);
void ss_qol_stash_save(const uint8_t *stash, uint32_t size);
void ss_qol_stash_before_flash_save(uint8_t *flash_stash, uint32_t size);
const char *ss_flash_get_path(void);

/* Handle window events without showing a frame (used while a frame waits for the network). */
void ss_plat_pump(void);
/* One line about what the program is doing, shown in the window title (NULL or "" clears it). */
void ss_plat_status(const char *text);
/* Network: one UDP socket to the relay. open returns 0 on success or closes it with a null host;
 * recv returns 0 when nothing is waiting;
 * wait sleeps until a packet arrives or the time passes; farewell is a packet sent when the program exits. */
int ss_plat_net_open(const char *host, int port);
int ss_plat_net_send(const void *data, int size);
int ss_plat_net_recv(void *data, int capacity);
void ss_plat_net_wait(int milliseconds);
void ss_plat_net_farewell(const void *data, int size);
/* Send the native host's stored farewell before a deliberate immediate exit. */
void ss_plat_net_send_farewell(void);
/* Native hosts expose the same default relay token for the lifetime of the process. */
const char *ss_plat_net_default_token(void);
const char *ss_plat_net_default_env(const char *name);
uint32_t ss_plat_ticks_ms(void);
/* Coroutines for the game's task scheduler. ss_co_switch(NULL) returns to the thread that called ss_co_init. */
void ss_co_init(void);
void *ss_co_create(void (*entry)(void *), void *argument);
void ss_co_switch(void *coroutine);
void ss_co_delete(void *coroutine);
/* Is this address inside the program's own code? */
int ss_is_native_code(uint32_t address);

/* Sound output: one game frame of 48 kHz stereo samples. ss_audio_report prints what was produced. */
void ss_audio_push(const int16_t *samples, int frames);
void ss_audio_report(void);

/* Replace ROM words that hold game function addresses by the native functions. Returns how many. */
unsigned ss_patch_code_pointers(void);
/* Fixed-seed FNV-1a of the original 16 MiB ROM, cached before native pointer patching. */
uint32_t ss_rom_fingerprint(void);
int ss_code_encode(uint32_t native, uint32_t *gba);
int ss_code_decode(uint32_t gba, uint32_t *native);
int ss_net_code_message(void *message, int size, int receiving);

/* Absorb a memory access the console would have ignored (see stray.c). `context` is the CPU context of the fault. */
int ss_stray_access(void *context, uint32_t address, int is_write);
int ss_divide_by_zero(void *context);
unsigned long ss_stray_count(void);

/* Frames completed so far. */
unsigned long ss_frame_number(void);

/* Stage timer (core/frame.c, SS_PROF): ss_prof(stage, 1) where a stage starts and ss_prof(stage, 0) where it ends.
 * Stages may nest. Nothing is measured, and nothing but a test is spent, unless SS_PROF is set. */
enum { SS_PROF_LOGIC, SS_PROF_SOUND, SS_PROF_NET, SS_PROF_BLANK, SS_PROF_EXTRAS, SS_PROF_RENDER, SS_PROF_FLICKER, SS_PROF_FINISH,
       SS_PROF_PRESENT, SS_PROF_STAGES };
void ss_prof(int stage, int begin);

/* Called by a generated stub the first time a function nobody implements yet is reached. */
void ss_stub(const char *name, int *seen);

/* Number of distinct stubs reached so far (the port's "what is missing right now" counter). */
int ss_stub_count(void);

#endif
