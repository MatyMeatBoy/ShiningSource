/* Platform services through SDL3: window, presentation, keyboard, controller and touch screen, sound output,
 * frame pacing. Used natively by the dev32 build and by the 64-bit hosts (Windows, Linux, Android); the game side
 * only sees the ss_plat_* calls. */
#include "shiningsource/runtime.h"
#include "shiningsource/gamepad.h"
#include "shiningsource/ini.h"
#include <math.h>
#include "shiningsource/language_file.h"
#include "shiningsource/window_mode.h"
#include "shiningsource/fbdev.h"     /* its pixel routines are portable: the canvas uses them on every system */
#include "soul_field.h"
#include "wide_art.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* SS_FBDEV=1 builds (Linux handhelds without a usable GPU, runtime/plat/fbdev_linux.c): with the SS_FBDEV variable
 * set, SDL runs offscreen and every frame goes to the Linux framebuffer, see "framebuffer". */
#if defined(SS_FBDEV) && defined(__linux__) && !defined(__ANDROID__)
#define SS_FB_HOST 1
#include "shiningsource/fbdev.h"
static int fb_on, fb_stale, evdev_on;  /* the framebuffer is used; the texture has not seen the frame; evdev is read */
/* A signal asked the program to end (a handheld's launcher, a test's timeout): leave as from the menu, with the
 * panel given back in order. */
static void leave_if_asked(void)
{
    if (ss_fb_quit_asked()) {
        fprintf(stderr, "a signal asked to leave\n");
        exit(0);
    }
}
static SDL_Surface *fb_surface;         /* what the software renderer composes into, the panel's size */
static uint64_t evdev_decide_ns;        /* when to look whether SDL found anything to play with */
#else
static void leave_if_asked(void) {}
#endif

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static SDL_Gamepad *gamepad;
static SDL_AudioStream *audio;
static uint64_t next_frame_ns;
static uint64_t ideal_ns;
static int unpaced, after_left_out;
static int pace_early_us[64];      /* SS_PACE_DEBUG */
#ifdef __ANDROID__
static int android_background, android_keys_release, android_touch_release;
static unsigned android_input_generation;
static int android_lifecycle_watch_installed;
static void handle_event(const SDL_Event *event);
static bool SDLCALL android_lifecycle_watch(void *userdata, SDL_Event *event)
{
    (void)userdata;
    /* SDL_SendAppEvent calls watchers directly: these events never reach PollEvent.
     * Android dispatches them on the game thread inside its event pump. */
    if (event->type == SDL_EVENT_WILL_ENTER_BACKGROUND || event->type == SDL_EVENT_DID_ENTER_BACKGROUND
        || event->type == SDL_EVENT_DID_ENTER_FOREGROUND)
        handle_event(event);
    return true;                        /* a watch does not consume events */
}
#endif
/* Who keeps time (SS_VSYNC): 1, the default, synchronises with the display; when its refresh rate is a whole
 * multiple of about 60 Hz the display itself paces the game (no tearing, no stutter; the game then runs 0.45%
 * fast and the sound is resampled by the same amount). 2 is for variable-refresh displays: the game keeps its own
 * 59.7275 Hz and the display follows. 0 turns synchronisation off. Online is no different: the players' machines
 * do not step together (core/netlink.c, direct transport), so each may follow its own display. (Until 0.6 a
 * network address being set kept the game on its own clock; with online on by default that was everybody, and
 * a 60 Hz display then repeated a frame every few seconds.) */
static int display_paced;

/* ---- settings the options menu owns ----
 * Each has an environment variable (the launcher and the tests set those) and a key in shiningsource.ini, the
 * launcher's settings file in the working folder ("key=value" lines). At start the variable decides when it is
 * set, else the file, else the default; the menu writes what it changes back to the file (see "options menu"). */
enum { SET_MODE, SET_BORDER, SET_STYLE, SET_SIDES, SET_WINDOW_MODE, SET_VSYNC, SET_VOLUME, SET_SMOOTH, SET_SKIP,
       SET_BARS, SET_TOWN_SPAWN, SET_STASH, SET_SHADER, SET_GBA_COLOR, SET_HUD, SET_REMOTE_SFX, SET_LEGACY_FULLSCREEN, SET_PAD_PROFILE, SET_PAD, SET_PAD_GAMECUBE, SET_WIDE_PRO, SET_EVADE_FIX, SET_COUNTER_FIX, SET_NEXT_EXP, SET_QUICK_SWAP, SET_FORGE, SET_FAST_DIALOGS, SET_CARDS, SET_LEVEL_CAP, SET_BOSS_SUMMONS, SET_LOW_LATENCY, SET_COUNT };
static const char *const setting_keys[SET_COUNT] = { "mode", "border", "border_style", "sides", "window_mode", "vsync", "volume", "smooth", "skip", "qol_bars",
                                                     "qol_town_spawn", "qol_stash", "shader", "gba_color", "hud_scale", "remote_sfx", "fullscreen", "pad_profile", "pad", "pad_gamecube", "wide_pro", "qol_evade_fix", "qol_counter_fix", "qol_next_exp", "qol_quick_swap", "qol_forge", "qol_fast_dialogs", "qol_cards", "qol_level_cap", "fix_boss_summons", "low_latency" };
static const char *const setting_variables[SET_COUNT] = { "SS_MODE", "SS_BORDER", "SS_BORDER_STYLE", "SS_SIDES", "SS_WINDOW_MODE", "SS_VSYNC",
                                                          "SS_VOLUME", "SS_SMOOTH", "SS_SKIP", "SS_QOL_BARS", "SS_QOL_TOWN_SPAWN", "SS_QOL_STASH", "SS_SHADER", "SS_GBA_COLOR", "SS_HUD_SCALE", "SS_REMOTE_SFX", "SS_FULLSCREEN",
                                                          "SS_PAD_PROFILE", "SS_PAD", "SS_PAD_GAMECUBE", "SS_WIDE_PRO", "SS_QOL_EVADE_FIX", "SS_QOL_COUNTER_FIX", "SS_QOL_NEXT_EXP", "SS_QOL_QUICK_SWAP", "SS_QOL_FORGE", "SS_QOL_FAST_DIALOGS", "SS_QOL_CARDS", "SS_QOL_LEVEL_CAP", "SS_FIX_BOSS_SUMMONS", "SS_LOW_LATENCY" };
static char setting_file[SET_COUNT][64];        /* includes the ten comma-separated controller bindings */
static int option_vsync = 1, option_volume = 100, option_smooth = 1, option_skip = 1, option_qol_town_spawn, option_qol_stash, option_shader, option_gba_color, vsync_refused;
static enum ss_window_mode option_window_mode = SS_WINDOW_WINDOWED;
#ifndef __ANDROID__
static enum ss_window_mode last_fullscreen_mode = SS_WINDOW_BORDERLESS;
#endif
static int option_hud;                          /* SS_HUD_SCALE: the status display larger than the field, see "status display" */
static int option_remote_sfx = 1;
static int option_wide_pro = 1;
static int option_qol_evade_fix; /* a fault of the cartridge: the Brawler's Evade does nothing */
static int option_qol_counter_fix; /* a fault of the cartridge: the Warrior's Counter does nothing */
static int option_qol_next_exp; /* what the next level still asks, on the status screen */
static int option_qol_quick_swap; /* L and R change the slot on the first press */
static int option_qol_forge; /* recipe, value and chance on the forging screen */
static int option_qol_fast_dialogs; /* text at once, A, B or Start held turns the pages */
static int option_qol_cards; /* one collection of monster cards for every character */
static int option_qol_level_cap; /* the cartridge stops at 200 */
static int option_boss_summons;                 /* see ss_fix_boss_summons in core/qol.c */
#ifdef SS_FB_HOST
static int option_low_latency;                  /* see kms_judge in plat/fbdev_linux.c */
#endif
static int view_forced;                         /* SS_VIEW: the enhanced picture's width, 0 to follow the window */

static void read_setting_file(void)
{
    static int done;
    FILE *file;
    char line[2048];
    int i;
    if (done)
        return;
    done = 1;
    file = fopen("shiningsource.ini", "rb");
    while (file && fgets(line, sizeof line, file)) {
        char *equals = strchr(line, '='), *end = line + strlen(line);
        while (end > line && (end[-1] == '\n' || end[-1] == '\r'))
            *--end = 0;
        if (!equals)
            continue;
        const char *key_end = ss_ini_key_end(line, equals);
        for (i = 0; i < SET_COUNT; i++)
            if (strlen(setting_keys[i]) == (size_t)(key_end - line) && !memcmp(line, setting_keys[i], (size_t)(key_end - line)))
                SDL_snprintf(setting_file[i], sizeof setting_file[i], "%s", ss_ini_value(equals));
    }
    if (file)
        fclose(file);
#ifdef __ANDROID__
    setting_file[SET_MODE][0] = 0;      /* there the app's first screen asks for the mode at every start */
#endif
}

/* The text of a setting at start, or NULL when neither the environment nor the file has it. */
static const char *setting_text(int which)
{
    const char *text = getenv(setting_variables[which]);
    read_setting_file();
    return text ? text : setting_file[which][0] ? setting_file[which] : NULL;
}

static int classic = -1, border, border_style, sides_field = 1;     /* screen mode, see "screen modes" */
static int canvas_w, canvas_h;          /* SS_CANVAS: the fixed canvas, see "canvas" (0: the window decides) */
enum { CANVAS_MAX_H = 2 * SS_SCREEN_H };
static void read_canvas(void);
static void preload_art(void);
static void read_mode(void);
enum { MENU_UP, MENU_DOWN, MENU_LEFT, MENU_RIGHT, MENU_OK, MENU_BACK, MENU_TOGGLE };
static int menu_open;
static void menu_command(int command);
static void menu_click(float x, float y, int pressed);
static void set_vsync(int wanted);
void (*ss_plat_idle)(void);     /* called while the game waits behind the menu, if the host wants to know */

/* ---- measurements (SS_STATS=1): how regular the frames were and how much memory the process used ----
 * Printed when the program ends. Intervals are the real time between two presented frames; the console's is
 * 16.74 ms. Late frames are those more than 2 ms over it. */
enum { STAT_SLOTS = 1 << 16 };
static uint32_t *stat_interval_us;
static unsigned stat_count;
static uint64_t stat_last_ns, stat_waits, stat_wait_ns;
/* the parts of presenting a frame, each in microseconds: the texture upload, the drawing calls, the present call
 * (which waits for the display when it is synchronised) */
enum { PART_UPLOAD, PART_DRAW, PART_PRESENT, PARTS };
static uint32_t *stat_part_us[PARTS];
static unsigned stat_part_count;
/* the sound queue as each frame's samples arrive: how full, how often empty (the device ran dry) and how often
 * full (the frame's sound was dropped) */
static unsigned long stat_audio_frames, stat_audio_dropped, stat_audio_empty, stat_audio_trimmed;
static uint64_t stat_audio_queued;
static int stat_audio_least = -1, stat_audio_most;
static double stat_first_frame_ms = -1;     /* from the start of the process to the first picture in the window */
static double stat_start_ms[5];             /* when each step of the window's start was done */

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
static void memory_report(void)
{
    PROCESS_MEMORY_COUNTERS_EX counters;
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&counters, sizeof counters))
        fprintf(stderr, "stats: memory in use %.1f MiB (peak %.1f), committed %.1f MiB (peak %.1f)\n",
                counters.WorkingSetSize / 1048576.0, counters.PeakWorkingSetSize / 1048576.0,
                counters.PrivateUsage / 1048576.0, counters.PeakPagefileUsage / 1048576.0);
}
#else
static void memory_report(void)
{
    FILE *file = fopen("/proc/self/status", "r");
    char line[160];
    while (file && fgets(line, sizeof line, file))
        if (!strncmp(line, "VmRSS", 5) || !strncmp(line, "VmHWM", 5) || !strncmp(line, "VmSize", 6))
            fprintf(stderr, "stats: %s", line);
    if (file)
        fclose(file);
}
#endif

/* Milliseconds since this process was created (elsewhere: since the platform layer started). */
static double process_age_ms(void)
{
#ifdef _WIN32
    FILETIME created, ended, kernel, user, now;
    ULARGE_INTEGER from, to;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user))
        return -1;
    GetSystemTimeAsFileTime(&now);
    from.LowPart = created.dwLowDateTime; from.HighPart = created.dwHighDateTime;
    to.LowPart = now.dwLowDateTime; to.HighPart = now.dwHighDateTime;
    return (double)(to.QuadPart - from.QuadPart) / 10000.0;
#else
    return (double)SDL_GetTicksNS() / 1e6;
#endif
}

static int by_value(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static uint64_t stat_game_first_ns, stat_game_last_ns;
static unsigned long stat_left_out, stat_game_frames;

static void stats_report(void)
{
    unsigned n = stat_count < STAT_SLOTS ? stat_count : STAT_SLOTS, i, late = 0, early = 0;
    uint64_t sum = 0;
    if (stat_first_frame_ms >= 0)
        fprintf(stderr, "stats: first picture %.0f ms after the process started: %.0f before the window code (ROM, image), SDL %.0f, "
                "sound device %.0f, window and renderer %.0f, shown %.0f, first frame %.0f\n", stat_first_frame_ms, stat_start_ms[0],
                stat_start_ms[1] - stat_start_ms[0], stat_start_ms[2] - stat_start_ms[1], stat_start_ms[3] - stat_start_ms[2],
                stat_start_ms[4] - stat_start_ms[3], stat_first_frame_ms - stat_start_ms[4]);
    if (n > 60) {
        for (i = 0; i < n; i++) {
            sum += stat_interval_us[i];
            late += stat_interval_us[i] > 16743 + 2000;
            early += stat_interval_us[i] < 16743 - 2000;
        }
        qsort(stat_interval_us, n, sizeof *stat_interval_us, by_value);
        fprintf(stderr, "stats: %u frames, interval mean %.2f ms, p50 %.2f, p95 %.2f, p99 %.2f, max %.2f; %u late (%.2f%%)\n",
                n, sum / 1000.0 / n, stat_interval_us[n / 2] / 1000.0, stat_interval_us[n * 95 / 100] / 1000.0,
                stat_interval_us[n * 99 / 100] / 1000.0, stat_interval_us[n - 1] / 1000.0, late, late * 100.0 / n);
        fprintf(stderr, "stats: shortest interval %.2f ms; %u more than 2 ms early (%.2f%%)\n", stat_interval_us[0] / 1000.0, early,
                early * 100.0 / n);
        fprintf(stderr, "stats: waited for the next frame %.1f%% of the time (the rest is the game, the picture and the system)\n",
                stat_wait_ns * 100.0 / (sum * 1000.0));
    }
    if (stat_game_frames > 1 && stat_game_last_ns > stat_game_first_ns)
        fprintf(stderr, "stats: %lu game frames in %.2f s: %.2f a second (the console: 59.73); %lu of them without a picture\n",
                stat_game_frames, (stat_game_last_ns - stat_game_first_ns) / 1e9,
                (stat_game_frames - 1) * 1e9 / (double)(stat_game_last_ns - stat_game_first_ns), stat_left_out);
    n = stat_part_count < STAT_SLOTS ? stat_part_count : STAT_SLOTS;
    for (i = 0; n > 60 && i < PARTS; i++) {
        static const char *const names[PARTS] = { "texture upload", "drawing calls", "present call" };
        unsigned k;
        for (sum = 0, k = 0; k < n; k++)
            sum += stat_part_us[i][k];
        qsort(stat_part_us[i], n, sizeof *stat_part_us[i], by_value);
        fprintf(stderr, "stats: %s: mean %.0f us, p50 %u, p99 %u, max %u\n", names[i], (double)sum / n, (unsigned)stat_part_us[i][n / 2],
                (unsigned)stat_part_us[i][n * 99 / 100], (unsigned)stat_part_us[i][n - 1]);
    }
    if (stat_audio_frames)
        fprintf(stderr, "stats: sound queue when a frame's samples arrive: mean %.1f ms, least %.1f, most %.1f; empty %lu times, "
                "dropped %lu of %lu frames; speed trimmed in %lu\n", stat_audio_queued / (double)stat_audio_frames / 192.0,
                stat_audio_least / 192.0, stat_audio_most / 192.0, stat_audio_empty, stat_audio_dropped, stat_audio_frames, stat_audio_trimmed);
    memory_report();
}

/* GBA buttons, bit order of KEYINPUT: A B Select Start Right Left Up Down R L */
static SDL_Scancode keys[10] = {
    SDL_SCANCODE_X, SDL_SCANCODE_Z, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_RETURN, SDL_SCANCODE_RIGHT,
    SDL_SCANCODE_LEFT, SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_V, SDL_SCANCODE_C,
};
static int pad_buttons[10];
static bool pad_uses_gamecube;
static uint16_t stick_buttons;

/* The launcher writes ten numbers separated by commas. An out-of-range or missing value keeps its default. */
static void read_bindings(const char *text, int *out, int lowest, int limit)
{
    int i;
    for (i = 0; text && *text && i < 10; i++) {
        char *end;
        long value = strtol(text, &end, 10);
        if (end == text)
            break;
        if (value >= lowest && value < limit)    /* controller buttons start at 0 (the bottom face button) */
            out[i] = (int)value;
        text = *end == ',' ? end + 1 : end;
    }
}

static void configure_pad(void)
{
    const char *value = setting_text(SET_PAD_PROFILE);
    enum ss_pad_profile profile = ss_pad_profile_from_setting(value);
#ifdef __ANDROID__
    if (!value) profile = SS_PAD_STANDARD;
#endif
    pad_uses_gamecube = ss_pad_uses_gamecube(gamepad, profile);
    ss_pad_defaults(gamepad, profile, pad_buttons);
    read_bindings(setting_text(pad_uses_gamecube ? SET_PAD_GAMECUBE : SET_PAD), pad_buttons, 0, SDL_GAMEPAD_BUTTON_COUNT);
    stick_buttons = 0;
}

static void open_available_pad(void)
{
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; i < count && !gamepad; ++i)
        gamepad = SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
    configure_pad();
}

/* The picture's texture. Made at the start, and again when the system says the graphics device was reset (a
 * driver restart, an Android app coming back without its graphics context): every texture is gone then. The
 * others are made again where they are used: the typeface from the ROM, a notice's icon from its pixels. */
static SDL_Texture *font_texture, *notice_texture, *notice_target, *field_texture, *hud_texture, *wide_texture, *canvas_texture;
static unsigned canvas_texture_id;      /* the decor (canvas_decor) canvas_texture holds; 0: none */
static int wide_picture, wide_drawn_width, wide_dirty;
static bool wide_native_menu;
static bool wide_ultrawide;
static unsigned wide_light;
static uint32_t wide_edges[2][SS_SCREEN_H];
enum { WIDE_FIELD_HOLD = 8, WIDE_FRONTEND_BLACKOUT = 30, WIDE_SIDE_PIXELS = (SS_MAX_VIEW_W - SS_SCREEN_W) * SS_SCREEN_H };
enum { WIDE_16_9_SIDES = SS_WIDE_16_9_W - SS_SCREEN_W };
static uint32_t wide_field[WIDE_SIDE_PIXELS];
static int wide_field_extra, wide_field_age, wide_frontend_blackout;
static unsigned wide_field_light, wide_transition_light, wide_plain_light = 256;
enum { SHADER_OFF, SHADER_SHARP, SHADER_LCD, SHADER_LCD_RGB, SHADER_SCANLINES, SHADER_CRT, SHADER_SCALE2X, SHADER_COUNT };
static SDL_Texture *fx_texture, *scale2x_texture, *shader_patterns[SHADER_COUNT];
static int fx_w, fx_h, scale2x_ready;
static int font_state, texture_remade;

static void make_textures(void)
{
    if (texture)
        SDL_DestroyTexture(texture);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, SS_MAX_VIEW_W,
                                canvas_w ? CANVAS_MAX_H : SS_SCREEN_H);
    if (!texture)
        fprintf(stderr, "window: no texture for the picture: %s\n", SDL_GetError());
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);      /* transparent pixels let the side field show */
    if (font_texture)
        SDL_DestroyTexture(font_texture);
    font_texture = NULL;
    font_state = 0;                     /* looked for again at the next text */
    if (notice_texture)
        SDL_DestroyTexture(notice_texture);
    notice_texture = NULL;
    if (notice_target)
        SDL_DestroyTexture(notice_target);
    notice_target = NULL;
    if (field_texture)
        SDL_DestroyTexture(field_texture);
    field_texture = NULL;
    if (wide_texture)
        SDL_DestroyTexture(wide_texture);
    wide_texture = NULL;
    wide_drawn_width = 0;
    if (canvas_texture)
        SDL_DestroyTexture(canvas_texture);
    canvas_texture = NULL;
    canvas_texture_id = 0;
    if (hud_texture)
        SDL_DestroyTexture(hud_texture);
    hud_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, SS_SCREEN_W, SS_HUD_ROWS);
    if (hud_texture) {
        SDL_SetTextureScaleMode(hud_texture, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(hud_texture, SDL_BLENDMODE_BLEND);
    }
    if (fx_texture)
        SDL_DestroyTexture(fx_texture);
    fx_texture = NULL;
    fx_w = fx_h = 0;
    if (scale2x_texture)
        SDL_DestroyTexture(scale2x_texture);
    scale2x_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                        SS_MAX_VIEW_W * 2, SS_SCREEN_H * 2);
    if (scale2x_texture) {
        SDL_SetTextureScaleMode(scale2x_texture, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(scale2x_texture, SDL_BLENDMODE_BLEND);
    }
    scale2x_ready = 0;
    for (int i = 0; i < SHADER_COUNT; i++) {
        if (shader_patterns[i])
            SDL_DestroyTexture(shader_patterns[i]);
        shader_patterns[i] = NULL;
    }
    texture_remade = 1;                 /* the frame at hand is uploaded again (ss_plat_present) */
}

/* For a host that ends the process without running what atexit registered (Android): the statistics, if asked for. */
void ss_plat_last_words(void)
{
    if (stat_interval_us)
        stats_report();
}

#ifndef __ANDROID__
static bool apply_window_mode(enum ss_window_mode mode)
{
    SDL_DisplayMode exclusive;
    const SDL_DisplayMode *requested = NULL;
    if (mode == SS_WINDOW_FULLSCREEN) {
        SDL_DisplayID display = SDL_GetDisplayForWindow(window);
        const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode(display);
        if (!desktop || !SDL_GetClosestFullscreenDisplayMode(display, desktop->w, desktop->h,
                                                             desktop->refresh_rate, true, &exclusive)) {
            fprintf(stderr, "window mode: no exclusive mode for this display: %s\n", SDL_GetError());
            return false;
        }
        requested = &exclusive;
    }
    if (mode == SS_WINDOW_WINDOWED) {
        if (!SDL_SetWindowFullscreen(window, false)) {
            fprintf(stderr, "window mode: %s\n", SDL_GetError());
            return false;
        }
    } else {
        const SDL_DisplayMode *previous = SDL_GetWindowFullscreenMode(window);
        SDL_DisplayMode previous_mode;
        if (previous)
            previous_mode = *previous;
        if (!SDL_SetWindowFullscreenMode(window, requested)) {
            fprintf(stderr, "window mode: %s\n", SDL_GetError());
            return false;
        }
        if (!SDL_SetWindowFullscreen(window, true)) {
            fprintf(stderr, "window mode: %s\n", SDL_GetError());
            SDL_SetWindowFullscreenMode(window, previous ? &previous_mode : NULL);
            return false;
        }
        last_fullscreen_mode = mode;
    }
    option_window_mode = mode;
    return true;
}

static enum ss_window_mode startup_window_mode(void)
{
    read_setting_file();
    const char *override = getenv("SS_WINDOW_MODE");
    if (override && *override)
        return ss_window_mode_from_settings(override, setting_file[SET_LEGACY_FULLSCREEN]);
    if (getenv("SS_FULLSCREEN"))          /* historical force-fullscreen override */
        return SS_WINDOW_BORDERLESS;
    return ss_window_mode_from_settings(setting_file[SET_WINDOW_MODE], setting_file[SET_LEGACY_FULLSCREEN]);
}
#endif

int ss_plat_video_init(const char *title)
{
    SDL_AudioSpec spec;

#ifdef __ANDROID__
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");     /* otherwise a resizable window follows the user */
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");                    /* Back is a key here: it opens the options menu */
#endif
    stat_start_ms[0] = process_age_ms();
    read_bindings(getenv("SS_KEYS"), (int *)keys, 1, SDL_SCANCODE_COUNT);
    ss_pad_enable_gamecube();
    read_canvas();
#ifdef SS_FB_HOST
    fb_on = ss_fb_open();
    if (fb_on)
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");    /* SDL_VIDEO_DRIVER in the environment still wins */
#endif
    {
        /* Without a window that has the focus (the offscreen driver) SDL drops controller presses unless told not to. */
        const char *driver = getenv("SDL_VIDEO_DRIVER");
        if (getenv("SS_FBDEV") || (driver && !strcmp(driver, "offscreen")))
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    }
#ifdef __ANDROID__
    /* A missing/broken optional audio driver must not prevent video and input. */
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
#else
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
#endif
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return -1;
    }
    open_available_pad();
#ifdef __ANDROID__
    if (!android_lifecycle_watch_installed) {
        android_lifecycle_watch_installed = SDL_AddEventWatch(android_lifecycle_watch, NULL);
        if (!android_lifecycle_watch_installed)
            fprintf(stderr, "android: lifecycle watch unavailable; SDL default lifecycle remains active: %s\n", SDL_GetError());
        else
            fprintf(stderr, "android: lifecycle watch installed\n");
    }
#endif
    stat_start_ms[1] = process_age_ms();
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = 48000;
#ifdef __ANDROID__
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
        fprintf(stderr, "android: audio unavailable; continuing silently: %s\n", SDL_GetError());
    else
#endif
    audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    {
        const char *volume = setting_text(SET_VOLUME);      /* 0..100, set by the launcher or the menu */
        option_volume = volume ? atoi(volume) : 100;
        if (option_volume < 0) option_volume = 0;
        if (option_volume > 100) option_volume = 100;
    }
    if (audio) {
        if (option_volume != 100)
            SDL_SetAudioStreamGain(audio, (float)option_volume / 100.0f);
        SDL_ResumeAudioStreamDevice(audio);
    }
    else
        fprintf(stderr, "no audio device: %s\n", SDL_GetError());
    stat_start_ms[2] = process_age_ms();
#ifdef SS_FB_HOST
    if (fb_on) {
        /* An offscreen window for SDL's events, and a software renderer drawing into a surface of the panel's
         * size: the composed frame is read from there, nothing is copied back from a window. */
        window = SDL_CreateWindow(title, ss_fb_width(), ss_fb_height(), 0);
        fb_surface = window ? SDL_CreateSurface(ss_fb_width(), ss_fb_height(), SDL_PIXELFORMAT_XRGB8888) : NULL;
        renderer = fb_surface ? SDL_CreateSoftwareRenderer(fb_surface) : NULL;
        if (!renderer) {
            fprintf(stderr, "window: %s\n", SDL_GetError());
            return -1;
        }
        evdev_decide_ns = SDL_GetTicksNS() + 1000000000u;
    } else
#endif
    if (!SDL_CreateWindowAndRenderer(title, canvas_w ? canvas_w * 3 : SS_SCREEN_W * 4, canvas_w ? canvas_h * 3 : SS_SCREEN_H * 4,
                                     SDL_WINDOW_RESIZABLE, &window, &renderer)) {
        fprintf(stderr, "window: %s\n", SDL_GetError());
        return -1;
    }
#ifdef SS_FB_HOST
    else
        evdev_decide_ns = SDL_GetTicksNS() + 1000000000u;
#endif
#ifndef __ANDROID__
#ifdef SS_FB_HOST
    if (!fb_on)
#endif
    {
        enum ss_window_mode requested = startup_window_mode();
        if (!apply_window_mode(requested) && requested == SS_WINDOW_FULLSCREEN)
            apply_window_mode(SS_WINDOW_BORDERLESS);
    }
#endif
    {
        const char *text = setting_text(SET_VSYNC);
        option_vsync = text ? atoi(text) : 1;
        if (option_vsync < 0 || option_vsync > 2) option_vsync = 1;
        set_vsync(option_vsync);
    }
    make_textures();
    stat_start_ms[3] = process_age_ms();
#ifdef __ANDROID__
    SDL_SetWindowFullscreen(window, true);
#endif
    {
        /* Two of the settings live in the core, which reads its variables by itself: it is only told when the
         * file decides. The picture's width is the core's too (SS_VIEW, and 240 when SS_MODE says classic): when
         * the file made the mode classic the core is told to follow this file's answer, which is then 240. */
        const char *text = getenv("SS_VIEW");
        view_forced = text ? atoi(text) : 0;
        if (view_forced && view_forced < SS_SCREEN_W) view_forced = SS_SCREEN_W;
        if (view_forced > SS_MAX_VIEW_W) view_forced = SS_MAX_VIEW_W;
        text = setting_text(SET_SMOOTH);
        option_smooth = !(text && text[0] == '0');
        if (!getenv("SS_SMOOTH") && text)
            ss_frame_set_smooth(option_smooth);
        text = setting_text(SET_HUD);
        option_hud = text && text[0] == '1';
        text = setting_text(SET_SKIP);
        option_skip = !(text && text[0] == '0');
        if (!getenv("SS_SKIP") && text)
            ss_skip_set_enabled(option_skip);
        text = setting_text(SET_TOWN_SPAWN);
        option_qol_town_spawn = text && text[0] == '1';
        ss_qol_set_town_spawn(option_qol_town_spawn);
        text = setting_text(SET_STASH);
        option_qol_stash = text && text[0] == '1';
        ss_qol_set_stash(option_qol_stash);
        text = setting_text(SET_REMOTE_SFX);
        option_remote_sfx = !(text && text[0] == '0');
        ss_remote_sfx_set_enabled(option_remote_sfx);
        text = setting_text(SET_WIDE_PRO);
        option_wide_pro = !(text && text[0] == '0');
        text = setting_text(SET_EVADE_FIX);
        option_qol_evade_fix = text && text[0] == '1';
        ss_qol_set_evade_fix(option_qol_evade_fix);
        text = setting_text(SET_COUNTER_FIX);
        option_qol_counter_fix = text && text[0] == '1';
        ss_qol_set_counter_fix(option_qol_counter_fix);
        text = setting_text(SET_NEXT_EXP);
        option_qol_next_exp = text && text[0] == '1';
        ss_qol_set_next_exp(option_qol_next_exp);
        text = setting_text(SET_QUICK_SWAP);
        option_qol_quick_swap = text && text[0] == '1';
        ss_qol_set_quick_swap(option_qol_quick_swap);
        text = setting_text(SET_FORGE);
        option_qol_forge = text && text[0] == '1';
        ss_qol_set_forge(option_qol_forge);
        text = setting_text(SET_FAST_DIALOGS);
        option_qol_fast_dialogs = text && text[0] == '1';
        ss_qol_set_fast_dialogs(option_qol_fast_dialogs);
        text = setting_text(SET_CARDS);
        option_qol_cards = text && text[0] == '1';
        ss_qol_set_cards(option_qol_cards);
        text = setting_text(SET_LEVEL_CAP);
        option_qol_level_cap = text && text[0] == '1';
        ss_qol_set_level_cap(option_qol_level_cap);
        text = setting_text(SET_BOSS_SUMMONS);
        option_boss_summons = text && text[0] == '1';
        ss_set_fix_boss_summons(option_boss_summons);
#ifdef SS_FB_HOST
        text = setting_text(SET_LOW_LATENCY);
        option_low_latency = text && text[0] == '1';
        ss_fb_set_low_latency(option_low_latency);
#endif
        text = setting_text(SET_SHADER);
        option_shader = text ? atoi(text) : 0;
        if (option_shader < 0 || option_shader >= SHADER_COUNT)
            option_shader = 0;
        text = setting_text(SET_GBA_COLOR);
        option_gba_color = text && text[0] == '1';
        if (classic < 0)
            read_mode();
        if (classic && !getenv("SS_MODE"))
            ss_frame_set_view(0);
    }
    preload_art();
    SDL_ShowWindow(window);
    SDL_RaiseWindow(window);                /* come to the front even when started from a console or a dialog */
    stat_start_ms[4] = process_age_ms();
    next_frame_ns = SDL_GetTicksNS();
    if (getenv("SS_STATS")) {
        int part;
        stat_interval_us = calloc(STAT_SLOTS, sizeof *stat_interval_us);
        for (part = 0; part < PARTS; part++)
            stat_part_us[part] = calloc(STAT_SLOTS, sizeof *stat_part_us[part]);
        atexit(stats_report);
    }
    return 0;
}

/* Decide who keeps time, see display_paced. `wanted` is the setting: 0 nobody synchronises, 1 VSync, 2 adaptive
 * (variable refresh). Called at start, by the options menu, and when the window finds itself on another display
 * or its display changes mode; SDL lets the renderer change it while it runs. What VSync means depends on the
 * display's refresh rate:
 *   a whole multiple of about 60 Hz (60, 120, 180, 240): the display paces the game;
 *   any other rate the game's 59.7275 Hz fits in (75, 90, 100, 144, 165, 360): the game keeps its own clock and
 *     every picture waits for the display's next refresh, which is always sooner than the next frame is due;
 *   a display slower than the game (50 Hz, 30 Hz): waiting for its refresh would slow the game to the display's
 *     rate and starve the sound, so nothing waits for it: the game keeps its clock and full speed, and the
 *     picture may tear. (The other way, keeping the wait and dropping pictures, would need a present that
 *     returns at once when the display is not ready, which SDL's renderer does not offer.)
 * A display or a driver without adaptive synchronisation gets none, and the menu says so.
 * SS_TEST_REFRESH=N makes this believe the display runs at N Hz (tests of the decision on one monitor). */
static float audio_ratio = 1.0f;        /* how much faster than recorded the sound is played: the display's pace */
static int audio_trim;                  /* -1, 0, 1: played 0.4% slower, as it is, 0.4% faster (ss_plat_audio) */
static int audio_level = 36 * 192;
static uint64_t audio_last_ns;

static void set_vsync(int wanted)
{
    const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    float refresh = mode && mode->refresh_rate > 1.0f ? mode->refresh_rate : 60.0f, rate = 59.7275f;
    const char *said = "no vsync";
    int every;
    if (getenv("SS_TEST_REFRESH") && atof(getenv("SS_TEST_REFRESH")) > 1.0)
        refresh = (float)atof(getenv("SS_TEST_REFRESH"));
    every = (int)(refresh / 60.0f + 0.5f);
    display_paced = 0;
    vsync_refused = 0;
#ifdef SS_FB_HOST
    if (fb_on) {
        /* The framebuffer waits for the panel's refresh before each frame (fbdev_linux.c) when it can and the panel
         * runs near the console's 59.73 Hz: the panel paces the game then, the sound follows its rate, and no frame
         * is written while the panel shows it. Otherwise the game keeps its own clock and the frames are written
         * whenever they are ready. */
        double hz = wanted ? ss_fb_refresh() : 0.0;
        audio_ratio = 1.0f;
        if (hz > 58.5 && hz < 61.5) {
            display_paced = 1;
            ss_fb_vsync(1);
            audio_ratio = (float)(hz / 59.7275);
            fprintf(stderr, "video: framebuffer, panel %.2f Hz, paced by the display\n", hz);
        } else {
            ss_fb_vsync(0);
            fprintf(stderr, hz > 0.0 ? "video: framebuffer, panel %.2f Hz: no vsync, own pacing\n"
                                     : "video: framebuffer, no vsync, own pacing\n", hz);
        }
        audio_trim = 0;
        if (audio)
            SDL_SetAudioStreamFrequencyRatio(audio, audio_ratio);
        next_frame_ns = SDL_GetTicksNS();
        (void)said; (void)every;
        return;
    }
#endif
    if (wanted == 2) {
        said = "variable refresh, own pacing";
        if (!SDL_SetRenderVSync(renderer, SDL_RENDERER_VSYNC_ADAPTIVE)) {
            SDL_SetRenderVSync(renderer, SDL_RENDERER_VSYNC_DISABLED);
            vsync_refused = 1;
            said = "variable refresh not available: no vsync, own pacing";
        }
    } else if (wanted == 1) {
        rate = every > 0 ? refresh / (float)every : 0.0f;
        if (every >= 1 && rate > 58.5f && rate < 61.5f && SDL_SetRenderVSync(renderer, every)) {
            display_paced = 1;
            said = "paced by the display";
        } else if (refresh < 59.0f) {
            SDL_SetRenderVSync(renderer, SDL_RENDERER_VSYNC_DISABLED);
            said = "slower than the game: no vsync, own pacing";
        } else {
            SDL_SetRenderVSync(renderer, 1);
            said = "vsync, own pacing";
        }
    } else {
        SDL_SetRenderVSync(renderer, SDL_RENDERER_VSYNC_DISABLED);
    }
    audio_ratio = display_paced ? rate / 59.7275f : 1.0f;
    audio_trim = 0;
    if (audio)
        SDL_SetAudioStreamFrequencyRatio(audio, audio_ratio);
    next_frame_ns = SDL_GetTicksNS();
    fprintf(stderr, "video: display %.2f Hz, %s\n", refresh, said);
}

void ss_plat_audio(const int16_t *samples, int frames)
{
#ifdef __ANDROID__
    if (android_background)
        return;                         /* never accumulate sound that belongs to time spent away */
#endif
    int queued = audio ? SDL_GetAudioStreamQueued(audio) : 0;
    if (audio && stat_interval_us) {
        if (stat_audio_frames > 30) {           /* after the first half second: the queue starts empty */
            stat_audio_queued += (uint64_t)queued;
            stat_audio_empty += queued == 0;
            if (stat_audio_least < 0 || queued < stat_audio_least) stat_audio_least = queued;
            if (queued > stat_audio_most) stat_audio_most = queued;
        }
        stat_audio_dropped += queued >= 48000 * 4 / 10;
        stat_audio_frames++;
    }
    if (!audio)
        return;
    /* never let more than about a tenth of a second queue up: late sound is worse than a dropped frame */
    if (queued >= 48000 * 4 / 10)
        return;
    {
        /* The device takes sound at its own steady pace; frames bring it a frame at a time, now and then late.
         * With nothing in reserve every late frame is a gap. So: when the queue has run dry (the start, the
         * pause behind the menu, a skipped scene, a frame that took too long) a reserve of silence goes in first,
         * once; and because the device's clock and the game's are never quite the same, the reserve is held: when
         * its average sinks under 20 ms the sound is played 0.4% slower, over 55 ms 0.4% faster, until it is back
         * near the middle. That is a few cents of pitch, and most of the time nothing is changed at all. */
        enum { MS = 48000 * 4 / 1000, RESERVE = 36 * MS, LOW = 20 * MS, HIGH = 55 * MS };
        static const int16_t silence[RESERVE / 2];
        uint64_t now_ns = SDL_GetTicksNS();
        int trim = audio_trim;
        if (queued <= 0 && now_ns - audio_last_ns > 100000000) {
            SDL_PutAudioStreamData(audio, silence, RESERVE);
            queued = audio_level = RESERVE;
        }
        audio_last_ns = now_ns;
        audio_level += (queued - audio_level) / 16;
        if (audio_level < LOW) trim = -1;
        else if (audio_level > HIGH) trim = 1;
        else if ((trim < 0 && audio_level >= RESERVE) || (trim > 0 && audio_level <= RESERVE)) trim = 0;
        if (trim != audio_trim) {
            audio_trim = trim;
            SDL_SetAudioStreamFrequencyRatio(audio, audio_ratio * (1.0f + 0.004f * (float)trim));
        }
        if (stat_interval_us)
            stat_audio_trimmed += trim != 0;
    }
    SDL_PutAudioStreamData(audio, samples, frames * 4);
}

/* The picture keeps a whole-number scale (the largest that fits the height of the window) and takes as many
 * columns as the width then allows, so a 16:9 window shows 284 columns and an ultrawide one up to 480. */
/* ---- screen modes ----
 * Enhanced (the default): the picture takes the width the window allows, see ss_plat_view_width.
 * Classic (SS_MODE=classic): the console's 240 x 160 picture at the largest whole-number scale that fits, inside
 * a border. SS_BORDER is its thickness in console pixels (0 to 64) and SS_BORDER_STYLE its look (0 black,
 * 1 graphite, 2 indigo, 3 silver, 4 "Soul", the default). The border is drawn here, with no artwork of any game
 * or console. */
/* ---- canvas ----
 * SS_CANVAS=WxH (any system; the GA36 package sets 320x240) gives the enhanced mode a fixed canvas of W x H game
 * pixels instead of the window's shape, shown at the largest whole scale (320x240 fills a 640x480 panel at 2x).
 * ss_plat_view_width tells the core both measures (width | height << 16, plain width when H is 160); a frame comes
 * back with its height in bits 24..31 of ss_plat_present's `width` (0: 160). The core extends the field scenes
 * to the whole canvas; a scene it cannot extend comes as the console's 240 x 160 picture in the middle, and what
 * the wide view puts beside such a picture (the Soul field, the scenes' side art from assets/launcher, the edges
 * of the picture drawn out) surrounds it here on all four sides: see canvas_decor. A frame smaller than the canvas
 * (160 rows from a core that does not fill the canvas, or right after a change of mode) is centred in it.
 * SS_CANVAS=240x160 is the console's picture alone (480x320 in the middle of a 640x480 panel). W is 240..480 and
 * H 160..320, both even; anything else leaves the canvas off. The classic mode is unchanged by it. */
static void read_canvas(void)
{
    static int done;
    const char *text = getenv("SS_CANVAS");
    int w = 0, h = 0;
    if (done)
        return;
    done = 1;
    if (!text || !*text || text[0] == '0')
        return;
    if (sscanf(text, "%dx%d", &w, &h) != 2 || w < SS_SCREEN_W || w > SS_MAX_VIEW_W || h < SS_SCREEN_H || h > CANVAS_MAX_H) {
        fprintf(stderr, "video: SS_CANVAS=%s is not WxH with W 240..480 and H 160..320: no canvas\n", text);
        return;
    }
    canvas_w = w & ~1;
    canvas_h = h & ~1;
    fprintf(stderr, "video: canvas %dx%d\n", canvas_w, canvas_h);
}

static void read_mode(void)
{
    const char *text = setting_text(SET_MODE);
    read_canvas();
    classic = text && !strcmp(text, "classic");
    border = setting_text(SET_BORDER) ? atoi(setting_text(SET_BORDER)) : 16;
    if (border < 0) border = 0;
    if (border > 64) border = 64;
    sides_field = !(setting_text(SET_SIDES) && setting_text(SET_SIDES)[0] == '0');
    border_style = setting_text(SET_STYLE) ? atoi(setting_text(SET_STYLE)) : 4;
    if (border_style < 0 || border_style > 4) border_style = 4;
}

static void fill(float x, float y, float w, float h, int r, int g, int b)
{
    SDL_FRect box = { x, y, w, h };
    SDL_SetRenderDrawColor(renderer, (Uint8)r, (Uint8)g, (Uint8)b, 255);
    SDL_RenderFillRect(renderer, &box);
}

/* A small jewel: a diamond of `size` rows with a light facet. */
static void jewel(int cx, int cy, int size, int r, int g, int b)
{
    int row;
    for (row = -size; row <= size; row++) {
        int half = size - (row < 0 ? -row : row);
        fill((float)(cx - half), (float)(cy + row), (float)(2 * half + 1), 1, r, g, b);
    }
    fill((float)(cx - size / 2), (float)(cy - size / 2), (float)(size / 2 + 1), 1, 255, 250, 220);
}

/* The field of the Soul look: blue-green, darker towards the bottom, with a fixed pattern of points of light.
 * Nothing is drawn inside the given box (where the picture goes).
 * It is the same every frame, and drawn as rectangles it is about a thousand of them: so it is computed once for
 * a shape and kept as a texture (made again when the shape changes or the graphics device was reset). If the
 * texture cannot be made the rectangles are drawn as before. */
static int field_shape[6];              /* field_texture is declared with make_textures */

static void draw_field(int w, int h, int box_left, int box_top, int box_right, int box_bottom)
{
    const int shape[6] = { w, h, box_left, box_top, box_right, box_bottom };
    int x, y, k;
    if (!field_texture || memcmp(shape, field_shape, sizeof shape)) {
        uint32_t *pixels = w > 0 && h > 0 ? malloc((size_t)w * (size_t)h * 4) : NULL;
        if (field_texture)
            SDL_DestroyTexture(field_texture);
        field_texture = pixels ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h) : NULL;
        if (field_texture) {
            ss_soul_field_pixels(pixels, w, h, box_left, box_top, box_right, box_bottom);
            if (SDL_UpdateTexture(field_texture, NULL, pixels, w * 4)) {
                SDL_SetTextureBlendMode(field_texture, SDL_BLENDMODE_NONE);
                SDL_SetTextureScaleMode(field_texture, SDL_SCALEMODE_NEAREST);
                memcpy(field_shape, shape, sizeof shape);
            } else {
                SDL_DestroyTexture(field_texture);
                field_texture = NULL;
            }
        }
        free(pixels);
    }
    if (field_texture) {
        SDL_FRect whole = { 0, 0, (float)w, (float)h };
        if (SDL_RenderTexture(renderer, field_texture, NULL, &whole))
            return;
    }
    for (y = 0; y < h; y++) {
        int t = y * 255 / (h > 1 ? h - 1 : 1);
        fill(0, (float)y, (float)w, 1, 20 - t * 10 / 255, 62 - t * 34 / 255, 74 - t * 36 / 255);
    }
    for (y = 3; y < h; y += 7)
        for (x = 3 + (y * 5) % 11; x < w; x += 13) {
            if (x >= box_left && x < box_right && y >= box_top && y < box_bottom)
                continue;
            k = (x * 31 + y * 17) % 5;
            fill((float)x, (float)y, 1, 1, 60 + k * 22, 120 + k * 20, 130 + k * 20);
        }
}

/* Style 4, "Soul": the port's own frame in the spirit of the game's menus. A deep blue-green field that darkens
 * towards the bottom, faint lattice of light points like a night sky, a gold frame with a bright and a dark
 * line, and jewels at the corners and the middles of the sides. Everything is computed; nothing is copied from
 * the cartridge. All measures follow the border's thickness, so it holds from 4 pixels up. */
static void draw_soul_border(void)
{
    const int w = SS_SCREEN_W + 2 * border, h = SS_SCREEN_H + 2 * border;
    const int left = border, top = border, right = border + SS_SCREEN_W, bottom = border + SS_SCREEN_H;
    int k, size = border >= 20 ? 4 : border >= 12 ? 3 : 2;

    draw_field(w, h, left - 3, top - 3, right + 3, bottom + 3);
    if (border < 4) {
        fill((float)left - 1, (float)top - 1, SS_SCREEN_W + 2, SS_SCREEN_H + 2, 232, 168, 56);
        return;
    }
    /* outer rim of the whole border */
    fill(0, 0, (float)w, 1, 232, 168, 56); fill(0, (float)h - 1, (float)w, 1, 150, 96, 24);
    fill(0, 0, 1, (float)h, 232, 168, 56); fill((float)w - 1, 0, 1, (float)h, 150, 96, 24);
    /* the frame around the picture: dark seat, gold, bright line, gold */
    fill((float)left - 4, (float)top - 4, SS_SCREEN_W + 8, SS_SCREEN_H + 8, 96, 58, 16);
    fill((float)left - 3, (float)top - 3, SS_SCREEN_W + 6, SS_SCREEN_H + 6, 232, 168, 56);
    fill((float)left - 2, (float)top - 2, SS_SCREEN_W + 4, SS_SCREEN_H + 4, 255, 226, 138);
    fill((float)left - 1, (float)top - 1, SS_SCREEN_W + 2, SS_SCREEN_H + 2, 40, 24, 8);
    if (border >= 8) {
        const int reach = border / 2 > 5 ? border / 2 : 5;          /* how far the jewels sit from the picture */
        const int px[3] = { left - 3, (left + right) / 2, right + 2 }, py[3] = { top - 3, (top + bottom) / 2, bottom + 2 };
        (void)reach;
        for (k = 0; k < 3; k++) {
            jewel(px[k], top - 3, size, k == 1 ? 92 : 232, k == 1 ? 214 : 168, k == 1 ? 226 : 56);
            jewel(px[k], bottom + 2, size, k == 1 ? 92 : 232, k == 1 ? 214 : 168, k == 1 ? 226 : 56);
        }
        jewel(left - 3, py[1], size, 92, 214, 226);
        jewel(right + 2, py[1], size, 92, 214, 226);
    }
    if (border >= 14) {                               /* a second, thin gold line half way out */
        const int out = border / 2;
        fill((float)left - out, (float)top - out, (float)(SS_SCREEN_W + 2 * out), 1, 170, 118, 40);
        fill((float)left - out, (float)bottom + out - 1, (float)(SS_SCREEN_W + 2 * out), 1, 170, 118, 40);
        fill((float)left - out, (float)top - out, 1, (float)(SS_SCREEN_H + 2 * out), 170, 118, 40);
        fill((float)right + out - 1, (float)top - out, 1, (float)(SS_SCREEN_H + 2 * out), 170, 118, 40);
    }
}

static void draw_border(void)
{
    static const uint8_t body[4][3] = { { 0, 0, 0 }, { 44, 46, 52 }, { 62, 52, 128 }, { 176, 180, 190 } };
    const uint8_t *c = body[border_style & 3];
    SDL_FRect box;
    int i;
    if (border_style == 4) {
        SDL_SetRenderDrawColor(renderer, 10, 28, 38, 255);      /* what shows outside the whole-number scale */
        SDL_RenderClear(renderer);
        draw_soul_border();
        return;
    }
    SDL_SetRenderDrawColor(renderer, c[0], c[1], c[2], 255);
    SDL_RenderClear(renderer);
    if (!border || !border_style)
        return;
    for (i = 0; i < 2 && i < border; i++) {         /* a lighter edge outside, a dark seat around the picture */
        box = (SDL_FRect){ (float)i, (float)i, (float)(SS_SCREEN_W + 2 * border - 2 * i), (float)(SS_SCREEN_H + 2 * border - 2 * i) };
        SDL_SetRenderDrawColor(renderer, (Uint8)(c[0] + (255 - c[0]) / (3 + i)), (Uint8)(c[1] + (255 - c[1]) / (3 + i)),
                               (Uint8)(c[2] + (255 - c[2]) / (3 + i)), 255);
        SDL_RenderRect(renderer, &box);
    }
    box = (SDL_FRect){ (float)border - 2, (float)border - 2, SS_SCREEN_W + 4, SS_SCREEN_H + 4 };
    SDL_SetRenderDrawColor(renderer, (Uint8)(c[0] / 3), (Uint8)(c[1] / 3), (Uint8)(c[2] / 3), 255);
    SDL_RenderFillRect(renderer, &box);
}

/* No worker threads on this platform: the pieces one after the other (runtime.h). */
void ss_plat_parallel(void (*work)(void *context, int index), void *context, int count)
{
    for (int i = 0; i < count; i++)
        work(context, i);
}

int ss_plat_view_width(void)
{
    int w = 0, h = 0, scale, width;
    if (classic < 0)
        read_mode();
    if (classic)
        return SS_SCREEN_W;
    if (canvas_w)                       /* see "canvas": the height goes with it when it is not the console's */
        return canvas_h > SS_SCREEN_H ? canvas_w | canvas_h << 16 : canvas_w;
#ifdef SS_FB_HOST
    if (fb_on)
        return ss_fb_view();            /* SS_FB_VIEW: 320 by default, the panel's width at 2x */
#endif
    if (!window || !SDL_GetWindowSizeInPixels(window, &w, &h) || h < SS_SCREEN_H)
        return SS_SCREEN_W;
    const int64_t difference = (int64_t)w * 9 - (int64_t)h * 16;
    if (difference >= -8 && difference <= 8)
        return SS_WIDE_16_9_W;
    scale = h / SS_SCREEN_H;
    width = (w / scale) & ~1;
    if (width < SS_SCREEN_W) width = SS_SCREEN_W;
    if (width > SS_MAX_VIEW_W) width = SS_MAX_VIEW_W;
    return width;
}

/* SS_INPUT_LOG=1: every input device SDL finds and every press, axis, hat and key with SDL's raw numbers, on
 * stderr (learning a console's controls). Every joystick is opened then, so that its raw events arrive. */
static void log_input(const SDL_Event *event)
{
    static int wanted = -1, axis_step[2][32];
    char guid[40];
    if (wanted < 0)
        wanted = getenv("SS_INPUT_LOG") && getenv("SS_INPUT_LOG")[0] == '1';
    if (!wanted)
        return;
    switch (event->type) {
    case SDL_EVENT_JOYSTICK_ADDED: {
        SDL_JoystickID id = event->jdevice.which;
        SDL_Joystick *stick = SDL_GetJoystickFromID(id);
        char *mapping = SDL_GetGamepadMappingForID(id);
        if (!stick)
            stick = SDL_OpenJoystick(id);
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
        fprintf(stderr, "input: joystick %u added: \"%s\" vendor %04x product %04x, %d buttons %d axes %d hats, gamepad %s, mapping %s, guid %s\n",
                (unsigned)id, SDL_GetJoystickNameForID(id) ? SDL_GetJoystickNameForID(id) : "?", SDL_GetJoystickVendorForID(id),
                SDL_GetJoystickProductForID(id), stick ? SDL_GetNumJoystickButtons(stick) : -1, stick ? SDL_GetNumJoystickAxes(stick) : -1,
                stick ? SDL_GetNumJoystickHats(stick) : -1, SDL_IsGamepad(id) ? "yes" : "no", mapping ? mapping : "none", guid);
        SDL_free(mapping);
        break;
    }
    case SDL_EVENT_JOYSTICK_REMOVED:
        fprintf(stderr, "input: joystick %u removed\n", (unsigned)event->jdevice.which);
        break;
    case SDL_EVENT_KEYBOARD_ADDED:
        fprintf(stderr, "input: keyboard %u added: \"%s\"\n", (unsigned)event->kdevice.which,
                SDL_GetKeyboardNameForID(event->kdevice.which) ? SDL_GetKeyboardNameForID(event->kdevice.which) : "?");
        break;
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
    case SDL_EVENT_JOYSTICK_BUTTON_UP:
        fprintf(stderr, "input: joystick %u button %u %s\n", (unsigned)event->jbutton.which, event->jbutton.button,
                event->jbutton.down ? "down" : "up");
        break;
    case SDL_EVENT_JOYSTICK_AXIS_MOTION:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        int pad = event->type == SDL_EVENT_GAMEPAD_AXIS_MOTION, axis = (pad ? event->gaxis.axis : event->jaxis.axis) & 31;
        int value = pad ? event->gaxis.value : event->jaxis.value, step = value / 8192 + 8;
        if (step != axis_step[pad][axis]) {         /* only when it moves by an eighth of its range */
            axis_step[pad][axis] = step;
            fprintf(stderr, "input: %s %u axis %d value %d\n", pad ? "gamepad" : "joystick",
                    (unsigned)(pad ? event->gaxis.which : event->jaxis.which), axis, value);
        }
        break;
    }
    case SDL_EVENT_JOYSTICK_HAT_MOTION:
        fprintf(stderr, "input: joystick %u hat %u value %u\n", (unsigned)event->jhat.which, event->jhat.hat, event->jhat.value);
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        fprintf(stderr, "input: gamepad %u button %u (%s) %s\n", (unsigned)event->gbutton.which, event->gbutton.button,
                SDL_GetGamepadStringForButton((SDL_GamepadButton)event->gbutton.button) ? SDL_GetGamepadStringForButton((SDL_GamepadButton)event->gbutton.button) : "?",
                event->gbutton.down ? "down" : "up");
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (!event->key.repeat)
            fprintf(stderr, "input: keyboard %u key scancode %d keycode 0x%x raw %u (%s) %s\n", (unsigned)event->key.which,
                    (int)event->key.scancode, (unsigned)event->key.key, (unsigned)event->key.raw, SDL_GetScancodeName(event->key.scancode),
                    event->key.down ? "down" : "up");
        break;
    default:
        break;
    }
}

static void handle_event(const SDL_Event *event)
{
    log_input(event);
#ifdef __ANDROID__
    /* SDL's Android EGL context is restored between WILL and DID foreground. */
    if (event->type == SDL_EVENT_WILL_ENTER_FOREGROUND)
        return;
    if (event->type == SDL_EVENT_WILL_ENTER_BACKGROUND || event->type == SDL_EVENT_DID_ENTER_BACKGROUND
        || event->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        int background = event->type == SDL_EVENT_WILL_ENTER_BACKGROUND || event->type == SDL_EVENT_DID_ENTER_BACKGROUND;
        if (background != android_background) {
            android_background = background;
            android_keys_release = android_touch_release = 1;
            android_input_generation++;
            SDL_ResetKeyboard();
            if (audio) {
                SDL_PauseAudioStreamDevice(audio);
                SDL_ClearAudioStream(audio);
            }
            audio_level = 36 * 192;
            audio_last_ns = 0;
            audio_trim = 0;
            next_frame_ns = ideal_ns = SDL_GetTicksNS();
            unpaced = after_left_out = 0;
            stat_last_ns = 0;
            if (!background) {
                if (window && renderer)
                    set_vsync(option_vsync);
                if (audio && !SDL_ResumeAudioStreamDevice(audio))
                    fprintf(stderr, "android: audio resume failed: %s\n", SDL_GetError());
            }
            fprintf(stderr, "android: lifecycle %s; input cleared, audio %s, pacing reset\n",
                    background ? "background" : "foreground", audio ? (background ? "paused" : "resumed") : "unavailable");
        }
        return;
    }
    if (android_background && (event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
        || event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_MOTION))
        return;
    /* Polling also waits for release; menu hotkeys must obey the same gate. */
    if (android_keys_release && (event->type == SDL_EVENT_KEY_DOWN || event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN))
        return;
#endif
    if (event->type == SDL_EVENT_QUIT)      /* closing the window (or Alt+F4); Escape opens the options menu */
        exit(0);
    if (event->type == SDL_EVENT_GAMEPAD_ADDED && !gamepad) {
        gamepad = SDL_OpenGamepad(event->gdevice.which);
        configure_pad();
    }
    if (event->type == SDL_EVENT_GAMEPAD_REMOVED && gamepad && SDL_GetGamepadID(gamepad) == event->gdevice.which) {
        SDL_CloseGamepad(gamepad);
        gamepad = NULL;
        open_available_pad();
    }
    if (event->type == SDL_EVENT_GAMEPAD_REMAPPED && gamepad && SDL_GetGamepadID(gamepad) == event->gdevice.which)
        configure_pad();
    if (event->type == SDL_EVENT_KEY_DOWN && event->key.scancode == SDL_SCANCODE_F9 && !event->key.repeat && !menu_open) {
        extern void ss_plat_status(const char *text);
        void toggle_stash_hotkey(void);
        toggle_stash_hotkey();
    }
    if (event->type == SDL_EVENT_KEY_DOWN && event->key.scancode == SDL_SCANCODE_F11) {
#ifdef __ANDROID__
        SDL_SetWindowFullscreen(window, !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
#else
        if (window && !event->key.repeat)
            apply_window_mode(option_window_mode == SS_WINDOW_WINDOWED ? last_fullscreen_mode : SS_WINDOW_WINDOWED);
#endif
    }
    if (event->type == SDL_EVENT_RENDER_DEVICE_RESET)
        make_textures();
    /* the window went to another display, or its display changed mode: who keeps time is decided again */
    if (event->type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || event->type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED
        || event->type == SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED || event->type == SDL_EVENT_WINDOW_RESTORED)
        set_vsync(option_vsync);            /* (restored: a minimised window is not paced by its display) */
    /* The options menu. Escape opens and closes it (on Android the system's Back, which SDL hands over as a
     * key), and so does a controller's Guide button unless it was given to one of the console's buttons. In the
     * menu the arrows and the keys bound to the pad move and change, Enter, Space or the A key choose, Backspace
     * or the B key go back. A press on an entry with the mouse or a finger chooses it (SDL turns a touch into
     * mouse events). The controller's pad and buttons are read once a frame, in menu_buttons. */
    if (event->type == SDL_EVENT_KEY_DOWN) {
        SDL_Scancode code = event->key.scancode;
        if (code == SDL_SCANCODE_ESCAPE || code == SDL_SCANCODE_AC_BACK) {
            if (!event->key.repeat)
                menu_command(MENU_TOGGLE);
        } else if (menu_open) {
            if (code == SDL_SCANCODE_UP || code == keys[6]) menu_command(MENU_UP);
            else if (code == SDL_SCANCODE_DOWN || code == keys[7]) menu_command(MENU_DOWN);
            else if (code == SDL_SCANCODE_LEFT || code == keys[5]) menu_command(MENU_LEFT);
            else if (code == SDL_SCANCODE_RIGHT || code == keys[4]) menu_command(MENU_RIGHT);
            else if (event->key.repeat) return;
            else if (code == SDL_SCANCODE_RETURN || code == SDL_SCANCODE_KP_ENTER || code == SDL_SCANCODE_SPACE || code == keys[0]) menu_command(MENU_OK);
            else if (code == SDL_SCANCODE_BACKSPACE || code == keys[1]) menu_command(MENU_BACK);
        }
    }
    if (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event->gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE
        && gamepad && SDL_GetGamepadID(gamepad) == event->gbutton.which) {
        int i, taken = 0;
        for (i = 0; i < 10; i++)
            taken |= pad_buttons[i] == SDL_GAMEPAD_BUTTON_GUIDE;
        if (!taken)
            menu_command(MENU_TOGGLE);
    }
    if (menu_open && (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_MOTION)) {
        int w = 1, h = 1, pw = 1, ph = 1, down = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        float x = down ? event->button.x : event->motion.x, y = down ? event->button.y : event->motion.y;
        SDL_GetWindowSize(window, &w, &h);
        SDL_GetWindowSizeInPixels(window, &pw, &ph);
        if (!down || event->button.button == SDL_BUTTON_LEFT)
            menu_click(x * (float)pw / (float)(w > 0 ? w : 1), y * (float)ph / (float)(h > 0 ? h : 1), down);
    }
}

void ss_plat_status(const char *text)
{
    char title[160];
    if (!window)
        return;
    if (text && *text)
        SDL_snprintf(title, sizeof title, "ShiningSource - %s", text);
    SDL_SetWindowTitle(window, text && *text ? title : "ShiningSource");
}

void ss_plat_pump(void)
{
    SDL_Event event;
    leave_if_asked();
    if (!window)
        return;
    while (SDL_PollEvent(&event))
        handle_event(&event);
}

/* ---- overlay: the fade and the one line of text of "skip scene" ---- */
static int overlay_darkness, overlay_skipping;
static char overlay_text[64];
static enum ss_game_language display_language;

static const char *ui_text(const char *en, const char *fr, const char *de, const char *it, const char *es)
{
    return ss_language_text(display_language, en, fr, de, it, es);
}

int ss_plat_language(void)
{
    return display_language;
}

void ss_plat_overlay(int darkness, const char *text)
{
    overlay_darkness = darkness < 0 ? 0 : darkness > 255 ? 255 : darkness;
    overlay_skipping = 0;
    SDL_snprintf(overlay_text, sizeof overlay_text, "%s", text ? text : "");
}

/* 5 x 7 dots per character, one byte per row, for the characters the messages use. */
static const uint8_t *glyph(char c)
{
    static const uint8_t letters[26][7] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},
        {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},
        {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, {0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},
        {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, {0x11,0x11,0x11,0x11,0x11,0x11,0x0E},
        {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
        {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F} };
    static const uint8_t digits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F},
        {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C} };
    static const uint8_t question[7] = {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}, equals[7] = {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00},
                         slash[7] = {0x01,0x01,0x02,0x04,0x08,0x10,0x10}, colon[7] = {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00},
                         dot[7] = {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, blank[7] = {0};
    /* the rest of what an achievement's title may hold */
    static const uint8_t bang[7] = {0x04,0x04,0x04,0x04,0x04,0x00,0x04}, quote[7] = {0x04,0x04,0x08,0x00,0x00,0x00,0x00},
                         comma[7] = {0x00,0x00,0x00,0x00,0x0C,0x04,0x08}, dash[7] = {0x00,0x00,0x00,0x1F,0x00,0x00,0x00},
                         paren_l[7] = {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, paren_r[7] = {0x08,0x04,0x02,0x02,0x02,0x04,0x08},
                         plus[7] = {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, percent[7] = {0x18,0x19,0x02,0x04,0x08,0x13,0x03},
                         amp[7] = {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D};
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
    if (c >= '0' && c <= '9') return digits[c - '0'];
    switch (c) {
    case '?': return question;
    case '=': return equals;
    case '/': return slash;
    case ':': return colon;
    case '.': return dot;
    case '!': return bang;
    case '\'': return quote;
    case ',': return comma;
    case '-': return dash;
    case '(': return paren_l;
    case ')': return paren_r;
    case '+': return plus;
    case '%': return percent;
    case '&': return amp;
    }
    return blank;
}

/* ---- text ----
 * The port's own lines (the options menu, "skip scene", the notices) are written with the game's typeface: the
 * letters the game itself draws its messages with, read from the user's ROM file on rebased hosts, or its
 * mapped cartridge on the classic host. Nothing of it is in the program. Where they are, for the Shining Soul II cartridge this
 * was made for (found through the decompilation's text routine, sub_0801A3D0, and its font resource): the
 * "SSDT" archive at 0x08518938, whose section 4 holds the fonts; the first is 256 cells of 128 bytes, each two
 * 8 x 8 tiles of four bits a pixel, one above the other (the second half of a cell is unused): 0 nothing,
 * 1 the letter, 3 its dark outline. The game gives every character eight columns; here the empty columns of a
 * cell are dropped and neighbours share their outline, which reads better in a line of prose.
 * Any other ROM, or one that does not look as expected, gets the 5 x 7 dots above instead, capitals only. */
/* font_texture (declared with make_textures): the cells in a 16 x 16 grid, letters white, outline dark;
 * font_state: 0 not looked for, 1 found, -1 not there */
static uint8_t font_left[256], font_wide[256];
static int text_columns;                /* 1: eight columns a character, as the game writes (its menus, the notices) */
static int block_text;                  /* 1: use the 5 x 7 dots even with the typeface (a very small window) */

#if !defined(__ANDROID__) && !defined(SS_REBASED_HOST)
static uint32_t rom_word(const uint8_t *at)
{
    return at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}
#else
#include "font_rom.h"
#endif

static void font_find(void)
{
    enum { ROM_BYTES = 0x1000000, ARCHIVE = 0x518938, CELL = 128, CELLS = 256 };
    static uint32_t pixels[CELLS * 8 * 16];
    const uint8_t *cells;
    int cell, x, y;

    font_state = -1;
    if (getenv("SS_FONT") && getenv("SS_FONT")[0] == '0')       /* SS_FONT=0: the 5 x 7 dots, whatever the ROM */
        return;
#if defined(__ANDROID__) || defined(SS_REBASED_HOST)
    {
        static uint8_t font_bytes[CELL * CELLS];
        if (!ss_font_rom_read(getenv("SHININGSOURCE_ROM"), font_bytes))
            return;
        cells = font_bytes;
    }
#else
    {
    const uint8_t *rom = (const uint8_t *)(uintptr_t)SS_ROM;
    uint32_t section, font;
    if (memcmp(rom + 0xAC, "AU2P", 4) || memcmp(rom + ARCHIVE, "SSDT", 4))
        return;
    section = ARCHIVE + rom_word(rom + ARCHIVE + 8 + 4 * 4);
    if (section < ARCHIVE || section > ROM_BYTES - 8 || rom_word(rom + section) < 1)
        return;
    font = section + rom_word(rom + section + 4);
    if (font < section || font > ROM_BYTES - CELL * CELLS)
        return;
    cells = rom + font;
    }
#endif
    for (x = 0; x < 64; x++)
        if (cells[0x50 * CELL + x])
            return;                     /* the space is not empty: not the font */
    for (cell = 0; cell < CELLS; cell++) {
        int first = 8, last = -1;
        for (y = 0; y < 16; y++)
            for (x = 0; x < 8; x++) {
                int value = (cells[cell * CELL + y * 4 + x / 2] >> (x & 1 ? 4 : 0)) & 15;
                pixels[((cell / 16) * 16 + y) * 128 + (cell % 16) * 8 + x] = !value ? 0 : value == 1 ? 0xFFFFFFFFu : 0xFF081018u;
                if (value && x < first) first = x;
                if (value && x > last) last = x;
            }
        font_left[cell] = (uint8_t)(last < 0 ? 0 : first);
        font_wide[cell] = (uint8_t)(last < 0 ? 0 : last - first + 1);
    }
    if (!font_wide[0] || !font_wide[0x20])       /* A and a */
        return;
    font_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 128, 256);
    if (!font_texture)
        return;
    SDL_UpdateTexture(font_texture, NULL, pixels, 128 * 4);
    SDL_SetTextureBlendMode(font_texture, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(font_texture, SDL_SCALEMODE_NEAREST);
    font_state = 1;
}

/* 1 when the game's typeface is used for the next text. */
static int text_game(void)
{
    if (!font_state && renderer)
        font_find();
    return font_state > 0 && !block_text;
}

/* The next character of a line and how many bytes it took. The text is UTF-8; a byte that is not gives the
 * Latin-1 character of that value. */
static unsigned text_next(const char *text, int *bytes)
{
    const unsigned char *s = (const unsigned char *)text;
    *bytes = 1;
    if (s[0] < 0x80)
        return s[0];
    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *bytes = 2;
        return (unsigned)(s[0] & 0x1F) << 6 | (s[1] & 0x3F);
    }
    if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *bytes = 3;
        return (unsigned)(s[0] & 0x0F) << 12 | (unsigned)(s[1] & 0x3F) << 6 | (s[2] & 0x3F);
    }
    if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *bytes = 4;
        return 0xFFFD;
    }
    return s[0];
}

/* The cell of the game's font for a character (the game's own character code less one), or -1 for a space. */
static int font_cell(unsigned c)
{
    /* the game's codes 0x61..0x79: capitals with accents in its own order, then C cedilla, N tilde, sharp s and
     * the two Spanish opening marks; the small letters follow 0x20 further on */
    static const uint8_t accented[25] = { 0xC0, 0xC1, 0xC4, 0xC2, 0xC8, 0xC9, 0xCB, 0xCA, 0xCC, 0xCD, 0xCE, 0xCF, 0xD2, 0xD3, 0xD6, 0xD4,
                                          0xD9, 0xDA, 0xDC, 0xDB, 0xC7, 0xD1, 0xDF, 0xA1, 0xBF };
    static const char marks[] = "<>;:@'", more[] = "!?%&[]", last[] = "/+-=.,";
    const char *found;
    int i;
    if (c >= 'A' && c <= 'Z') return (int)c - 0x40 - 1;
    if (c >= 'a' && c <= 'z') return (int)c - 0x40 - 1;
    if (c >= '0' && c <= '9') return (int)c + 0x11 - 1;
    if (c == ' ' || c == 0xA0) return -1;
    if (c < 0x80) {
        if ((found = strchr(marks, (int)c)) != NULL) return 0x1B + (int)(found - marks) - 1;
        if ((found = strchr(more, (int)c)) != NULL) return 0x3B + (int)(found - more) - 1;
        if ((found = strchr(last, (int)c)) != NULL) return 0x4B + (int)(found - last) - 1;
        switch (c) {
        case '*': return 0x52 - 1;
        case '"': return 0x53 - 1;
        case '$': return 0x55 - 1;
        case '(': return 0x56 - 1;
        case ')': return 0x57 - 1;
        case '|': return 0x7A - 1;
        case '`': return 0x7B - 1;
        case '^': return 0x7D - 1;
        case '_': return -1;
        }
        return 0x3C - 1;                /* the question mark */
    }
    if (c == 0x2026) return 0x59 - 1;   /* ... */
    if (c == 0x2019 || c == 0x2018) return 0x20 - 1;
    if (c == 0xB0) return 0x7C - 1;
    for (i = 0; i < 25; i++) {
        if (c == accented[i]) return 0x61 + i - 1;
        if (i < 22 && c == accented[i] + 0x20u) return 0x81 + i - 1;
    }
    return 0x3C - 1;
}

/* The same character for the 5 x 7 dots: a capital without its accent. */
static char block_char(unsigned c)
{
    /* U+00C0..U+00FF without the bit that tells capitals from small letters */
    static const char plain[33] = "AAAAAA?CEEEEIIII?NOOOOO?OUUUUY??";
    if (c < 0x80)
        return c >= 'a' && c <= 'z' ? (char)(c - 32) : c < 32 ? ' ' : (char)c;
    if (c == 0xA1) return '!';
    if (c == 0xBF) return '?';
    return c >= 0xC0 && c <= 0xFF ? plain[c & 0x1F] : c == 0xA0 ? ' ' : '?';
}

enum { FONT_SPACE = 4 };

static int text_height(void)
{
    return text_game() ? 16 : 7;
}

/* ---- drawn buttons ----
 * PlayStation's buttons as characters of a line (Unicode's private range), drawn, not taken from a font: the four
 * round ones, the shoulders, Select and Start. The menu's lines use them for a controller that has them, and where
 * SS_PAD_ICONS asks (see pad_name). */
enum { ICON_CROSS = 0xE000, ICON_CIRCLE, ICON_SQUARE, ICON_TRIANGLE, ICON_L1, ICON_R1, ICON_L2, ICON_R2, ICON_SELECT, ICON_START, ICON_END };
#define ICON_TEXT(last) "\xEE\x80" last            /* U+E000 + last, in UTF-8 */
static const char *const icon_text[ICON_END - ICON_CROSS] = {
    ICON_TEXT("\x80"), ICON_TEXT("\x81"), ICON_TEXT("\x82"), ICON_TEXT("\x83"), ICON_TEXT("\x84"),
    ICON_TEXT("\x85"), ICON_TEXT("\x86"), ICON_TEXT("\x87"), ICON_TEXT("\x88"), ICON_TEXT("\x89")
};
static const char *const icon_words[ICON_END - ICON_CROSS] = { NULL, NULL, NULL, NULL, "L1", "R1", "L2", "R2", "SELECT", "START" };

static bool is_icon(unsigned c)
{
    return c >= ICON_CROSS && c < ICON_END;
}

static int icon_width(unsigned c)
{
    const char *word = icon_words[c - ICON_CROSS];
    return word ? (int)SDL_strlen(word) * 6 + 6 : 14;
}

/* What covers a point of a round button, (u, v) from its centre: 0 nothing, 1 the rim, 2 the face, 3 the symbol. */
static int icon_point(unsigned c, float u, float v)
{
    float radius = SDL_sqrtf(u * u + v * v), across = SDL_fabsf(u), down = SDL_fabsf(v), edge;
    if (radius > 6.5f)
        return 0;
    if (radius > 5.6f)
        return 1;
    switch (c) {
    case ICON_CROSS:
        return across < 3.2f && SDL_fabsf(across - down) < 0.8f ? 3 : 2;
    case ICON_CIRCLE:
        return radius > 2.4f && radius < 3.6f ? 3 : 2;
    case ICON_SQUARE:
        edge = across > down ? across : down;
        return edge > 2.0f && edge < 3.1f ? 3 : 2;
    default:                            /* the triangle: its base at 2.2 below, its point at 3.6 above */
        edge = 0.87f * across - 0.5f * (v + 3.6f);
        if (v - 2.2f > edge)
            edge = v - 2.2f;
        return edge > -1.0f && edge < 0.1f ? 3 : 2;
    }
}

/* A button with its left edge at x, in the middle of a line of text whose top is y. */
static void draw_icon(unsigned c, int x, int y, int alpha)
{
    static const uint8_t symbols[4][3] = { { 122, 170, 255 }, { 255, 98, 98 }, { 255, 142, 206 }, { 96, 224, 150 } };
    const char *word = icon_words[c - ICON_CROSS];
    float middle = (float)y + (float)text_height() / 2, at;
    int wide = icon_width(c) - 1, row, column, letter;

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    if (!word) {
        for (row = -13; row < 13; row++) {              /* half units: whole pixels at twice the size */
            int start = -13, now, kind = icon_point(c, -6.25f, (float)row / 2 + 0.25f);
            for (column = -12; column <= 13; column++) {
                now = column == 13 ? -1 : icon_point(c, (float)column / 2 + 0.25f, (float)row / 2 + 0.25f);
                if (now == kind)
                    continue;
                if (kind > 0) {
                    const uint8_t *symbol = symbols[c - ICON_CROSS];
                    SDL_FRect box = { (float)x + 6.5f + (float)start / 2, middle + (float)row / 2, (float)(column - start) / 2, 0.5f };
                    if (kind == 1) SDL_SetRenderDrawColor(renderer, 176, 184, 196, (Uint8)alpha);
                    else if (kind == 2) SDL_SetRenderDrawColor(renderer, 26, 28, 38, (Uint8)alpha);
                    else SDL_SetRenderDrawColor(renderer, symbol[0], symbol[1], symbol[2], (Uint8)alpha);
                    SDL_RenderFillRect(renderer, &box);
                }
                start = column;
                kind = now;
            }
        }
        return;
    }
    for (row = 0; row < 22; row++) {    /* a bar with round ends; the shoulders are round at the top only */
        int from_edge = row < 11 ? row : c <= ICON_R2 ? 11 : 21 - row, cut = from_edge < 4 ? 4 - from_edge : 0;
        bool rim = row < 2 || row >= 20;
        SDL_FRect box = { (float)x + (float)cut / 2, middle - 5.5f + (float)row / 2, (float)(wide - cut), 0.5f };
        SDL_SetRenderDrawColor(renderer, 176, 184, 196, (Uint8)alpha);
        SDL_RenderFillRect(renderer, &box);
        if (rim)
            continue;
        box.x += 1;
        box.w -= 2;
        SDL_SetRenderDrawColor(renderer, 26, 28, 38, (Uint8)alpha);
        SDL_RenderFillRect(renderer, &box);
    }
    SDL_SetRenderDrawColor(renderer, 236, 240, 246, (Uint8)alpha);
    for (letter = 0, at = (float)x + 3; word[letter]; letter++, at += 6) {
        const uint8_t *rows = glyph(word[letter]);
        for (row = 0; row < 7; row++)
            for (column = 0; column < 5; column++)
                if (rows[row] & (0x10 >> column)) {
                    SDL_FRect box = { at + (float)column, middle - 3.5f + (float)row, 1, 1 };
                    SDL_RenderFillRect(renderer, &box);
                }
    }
}

/* Width of the first `bytes` bytes of a line (the whole line when negative), in the units it is drawn in. */
static int text_width(const char *text, int bytes)
{
    int game = text_game(), width = 0, used;
    const char *end = bytes < 0 ? text + SDL_strlen(text) : text + bytes;
    while (text < end && *text) {
        unsigned c = text_next(text, &used);
        int cell = game && !is_icon(c) ? font_cell(c) : 0;
        if (is_icon(c)) {
            width += icon_width(c);
            text += used;
            continue;
        }
        width += !game ? 6 : text_columns ? 8 : cell < 0 || !font_wide[cell] ? FONT_SPACE : font_wide[cell] - 1;
        text += used;
    }
    return width ? width + (!game ? -1 : text_columns ? 0 : 1) : 0;
}

/* How many bytes of a line fit in `room` units (whole characters). */
static int text_fit(const char *text, int room)
{
    int bytes = 0, used;
    while (text[bytes]) {
        text_next(text + bytes, &used);
        if (text_width(text, bytes + used) > room)
            break;
        bytes += used;
    }
    return bytes;
}

/* One line of text with its top left corner at (x, y), in the given colour. */
static void draw_text(const char *text, int bytes, int x, int y, int r, int g, int b, int alpha)
{
    int game = text_game(), used, row, column;
    const char *end = bytes < 0 ? text + SDL_strlen(text) : text + bytes;
    SDL_FRect box, source;
    if (game) {
        SDL_SetTextureColorMod(font_texture, (Uint8)r, (Uint8)g, (Uint8)b);
        SDL_SetTextureAlphaMod(font_texture, (Uint8)alpha);
    } else {
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, (Uint8)r, (Uint8)g, (Uint8)b, (Uint8)alpha);
    }
    while (text < end && *text) {
        unsigned c = text_next(text, &used);
        text += used;
        if (is_icon(c)) {
            draw_icon(c, x, y, alpha);
            x += icon_width(c);
            if (!game)                  /* the buttons' colours were the last ones */
                SDL_SetRenderDrawColor(renderer, (Uint8)r, (Uint8)g, (Uint8)b, (Uint8)alpha);
            continue;
        }
        if (game) {
            int cell = font_cell(c);
            if (cell < 0 || !font_wide[cell]) {
                x += text_columns ? 8 : FONT_SPACE;
                continue;
            }
            source = (SDL_FRect){ (float)((cell % 16) * 8 + font_left[cell]), (float)((cell / 16) * 16), (float)font_wide[cell], 16 };
            box = (SDL_FRect){ (float)(x + (text_columns ? font_left[cell] : 0)), (float)y, (float)font_wide[cell], 16 };
            SDL_RenderTexture(renderer, font_texture, &source, &box);
            x += text_columns ? 8 : font_wide[cell] - 1;
        } else {
            const uint8_t *rows = glyph(block_char(c));
            for (row = 0; row < 7; row++)
                for (column = 0; column < 5; column++)
                    if (rows[row] & (0x10 >> column)) {
                        box = (SDL_FRect){ (float)(x + column), (float)(y + row), 1, 1 };
                        SDL_RenderFillRect(renderer, &box);
                    }
            x += 6;
        }
    }
}

static void game_box(float x, float y, float w, float h, int alpha);

/* Fade the whole picture. Keep the prompt in the game's top margin, above dialogue. */
static int draw_overlay(int width, int height, int left, int top, int view)
{
    SDL_FRect box;
    const char *heading;
    int length, wide, heading_wide, panel_wide, tall;
    text_columns = 0;                   /* (the vote's line is long: letters closer together) */
    if (overlay_darkness > 0) {
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, (Uint8)overlay_darkness);
        box = (SDL_FRect){ 0, 0, (float)width, (float)height };
        SDL_RenderFillRect(renderer, &box);
    }
    if (!overlay_text[0])
        return 0;
    heading = ui_text("Skip scene", "Passer la scène", "Szene überspringen",
                           "Salta scena", "Saltar escena");
    length = text_fit(overlay_text, view - 16);
    wide = text_width(overlay_text, length);
    heading_wide = text_width(heading, -1);
    panel_wide = wide > heading_wide ? wide : heading_wide;
    tall = text_height();
    box = (SDL_FRect){ (float)(left + (view - panel_wide) / 2 - 6), (float)top + 2,
                       (float)(panel_wide + 12), (float)(2 * tall + 12) };
    game_box(box.x, box.y, box.w, box.h, 255);
    draw_text(heading, -1, left + (view - heading_wide) / 2, top + 7, 255, 198, 99, 255);
    draw_text(overlay_text, length, left + (view - wide) / 2, top + 7 + tall, 255, 255, 231, 255);
    return 2 * tall + 16;  /* if an achievement is also visible, stack it immediately after the vote */
}

/* ---- notices: a heading and one or two lines, over the top of the picture for a few seconds ----
 * Used for achievements (runtime/achievements). They wait in a short queue, so two unlocked in the same frame are
 * both read. Time is counted in frames shown. A line longer than the picture slides to its end while it shows,
 * and the notice stays until it has. */
enum { NOTICE_FRAMES = 300, NOTICE_FADE = 20, NOTICE_QUEUE = 16, NOTICE_ICON = 20, NOTICE_ICON_MAX = 128 };
struct notice { char heading[48], text[96], detail[160]; int rebel, icon_size; uint32_t *icon; };    /* icon: square, ARGB, own copy */
static struct notice notices[NOTICE_QUEUE];
static int notice_count, notice_age;
static unsigned notice_serial = 1;      /* changes when another notice's turn comes */
static int notice_apart;                /* show_canvas leaves the notice out: it goes over the picture by itself */
/* notice_texture (declared with make_textures): the icon of the notice being shown */

/* The text is kept as it came (UTF-8); control characters become spaces. How it is written is decided when it is
 * drawn: the game's typeface has small letters and accents, the 5 x 7 dots have capitals only. */
static void notice_copy(char *out, size_t capacity, const char *text)
{
    size_t n = 0;
    for (; text && *text && n + 1 < capacity; text++)
        out[n++] = (unsigned char)*text < 32 ? ' ' : *text;
    while (n && ((unsigned char)out[n - 1] & 0xC0) == 0xC0)
        n--;                                        /* a character cut in two by the capacity */
    out[n] = 0;
}

void ss_plat_notice(const char *heading, const char *text, int rebel, const uint32_t *icon, int icon_size)
{
    struct notice *notice;
    const char *detail;
    char first[96];
    if (notice_count == NOTICE_QUEUE)
        return;
    notice = &notices[notice_count++];
    notice_copy(notice->heading, sizeof notice->heading, heading);
    detail = text ? strchr(text, '\n') : NULL;
    if (detail) {
        size_t length = (size_t)(detail - text);
        SDL_snprintf(first, sizeof first, "%.*s", (int)(length < sizeof first ? length : sizeof first - 1), text);
        text = first;
        detail++;
    }
    notice_copy(notice->text, sizeof notice->text, text);
    notice_copy(notice->detail, sizeof notice->detail, detail);
    notice->rebel = rebel;
    notice->icon = NULL;
    notice->icon_size = 0;
    if (icon && icon_size > 0 && icon_size <= NOTICE_ICON_MAX && (notice->icon = malloc((size_t)icon_size * icon_size * 4)) != NULL) {
        memcpy(notice->icon, icon, (size_t)icon_size * icon_size * 4);
        notice->icon_size = icon_size;
    }
}

/* The game's message box: one flat colour in a frame two pixels wide, lit from the top left, between two dark lines,
 * its outer corners cut. Drawn, with the colours the game shows; `alpha` is for the notices, which fade. */
static void game_box(float x, float y, float w, float h, int alpha)
{
    static const struct { Uint8 r, g, b; } dark = { 8, 16, 24 }, light = { 255, 198, 99 }, shade = { 239, 148, 33 }, face = { 90, 148, 156 };
    const struct { float x, y, w, h; Uint8 r, g, b; } part[] = {
        { x + 2, y, w - 4, 1, dark.r, dark.g, dark.b }, { x + 2, y + h - 1, w - 4, 1, dark.r, dark.g, dark.b },
        { x, y + 2, 1, h - 4, dark.r, dark.g, dark.b }, { x + w - 1, y + 2, 1, h - 4, dark.r, dark.g, dark.b },
        { x + 1, y + 1, 1, 1, dark.r, dark.g, dark.b }, { x + w - 2, y + 1, 1, 1, dark.r, dark.g, dark.b },
        { x + 1, y + h - 2, 1, 1, dark.r, dark.g, dark.b }, { x + w - 2, y + h - 2, 1, 1, dark.r, dark.g, dark.b },
        { x + 2, y + 1, w - 4, 1, light.r, light.g, light.b }, { x + 1, y + 2, w - 3, 1, light.r, light.g, light.b },
        { x + 1, y + 3, 2, h - 6, light.r, light.g, light.b },
        { x + w - 2, y + 2, 1, 1, shade.r, shade.g, shade.b }, { x + w - 3, y + 3, 2, h - 6, shade.r, shade.g, shade.b },
        { x + 1, y + h - 3, w - 2, 1, shade.r, shade.g, shade.b }, { x + 2, y + h - 2, w - 4, 1, shade.r, shade.g, shade.b },
        { x + 3, y + 3, w - 6, 1, dark.r, dark.g, dark.b }, { x + 3, y + h - 4, w - 6, 1, dark.r, dark.g, dark.b },
        { x + 3, y + 4, 1, h - 8, dark.r, dark.g, dark.b }, { x + w - 4, y + 4, 1, h - 8, dark.r, dark.g, dark.b },
        { x + 4, y + 4, w - 8, h - 8, face.r, face.g, face.b },
    };
    const SDL_FRect low = { x + 2, y + h, w - 2, 1 }, side = { x + w, y + 2, 1, h - 2 };
    int i;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, (Uint8)(alpha * 150 / 255));
    SDL_RenderFillRect(renderer, &low);
    SDL_RenderFillRect(renderer, &side);
    for (i = 0; i < (int)SDL_arraysize(part); i++) {
        const SDL_FRect box = { part[i].x, part[i].y, part[i].w, part[i].h };
        SDL_SetRenderDrawColor(renderer, part[i].r, part[i].g, part[i].b, (Uint8)alpha);
        SDL_RenderFillRect(renderer, &box);
    }
}

/* Rows of the notice whose turn it is: the heading and one or two lines, in their box. */
static int notice_box_rows(void)
{
    return (notices[0].detail[0] ? 3 : 2) * text_height() + 12;
}

/* Where everything of the notice at hand goes at its age, from the left edge of the picture and the notice's top. */
struct notice_layout {
    const char *line[2];
    int lines, heading, heading_wide, shown[2], shown_wide[2], wide, tall, rows, icon, x;
    int frames;                         /* how long it shows */
    int slide_at;                       /* the age at which a line slides on: the layout holds until then */
};

static void notice_place(struct notice_layout *l, int width)
{
    const struct notice *notice = &notices[0];
    int room, used, skip, i;

    text_columns = 1;
    if (notice->icon && !notice_texture && (!notice_age || texture_remade)) {
        notice_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, notice->icon_size, notice->icon_size);
        if (notice_texture) {
            SDL_UpdateTexture(notice_texture, NULL, notice->icon, notice->icon_size * 4);
            SDL_SetTextureBlendMode(notice_texture, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(notice_texture, SDL_SCALEMODE_LINEAR);
        }
    }
    l->icon = notice_texture ? NOTICE_ICON + 4 : 0;     /* room at the left of the text */
    room = width - 16 - l->icon;
    l->tall = text_height();
    l->rows = notice_box_rows();
    l->lines = notice->detail[0] ? 2 : 1;
    l->line[0] = notice->text;
    l->line[1] = notice->detail;
    l->frames = NOTICE_FRAMES;
    l->slide_at = SDL_MAX_SINT32;
    l->heading = text_fit(notice->heading, room);
    l->wide = l->heading_wide = text_width(notice->heading, l->heading);
    for (i = 0; i < l->lines; i++) {
        /* slide: a second still, then a character every six frames until the end of the line is in sight, and time to read it */
        const char *rest = l->line[i];
        int gap = text_game() ? 0 : 1;  /* (the dots' column between characters, which text_width leaves out at the end) */
        int rest_wide = text_width(rest, -1);
        for (skip = 0; rest_wide > room; skip++) {
            int due = 60 + 6 * (skip + 1);
            text_next(rest, &used);
            rest_wide -= text_width(rest, used) + gap;
            rest += used;
            if (notice_age >= due)
                l->line[i] = rest;
            else if (due < l->slide_at)
                l->slide_at = due;
        }
        if (150 + 6 * skip > l->frames)
            l->frames = 150 + 6 * skip;
        l->shown[i] = text_fit(l->line[i], room);
        l->shown_wide[i] = text_width(l->line[i], l->shown[i]);
        if (l->shown_wide[i] > l->wide)
            l->wide = l->shown_wide[i];
    }
    l->x = (width - l->wide - l->icon) / 2 + l->icon;
    text_columns = 0;
}

static int notice_alpha(int frames)
{
    if (notice_age >= frames - NOTICE_FADE)
        return 255 * (frames - notice_age) / NOTICE_FADE;
    return notice_age < NOTICE_FADE ? 255 * (notice_age + 1) / NOTICE_FADE : 255;
}

static void notice_text(const struct notice_layout *l, int left, int top, int alpha)
{
    const struct notice *notice = &notices[0];
    int x = left + l->x, i;
    text_columns = 1;
    draw_text(notice->heading, l->heading, x + (l->wide - l->heading_wide) / 2, top + 7, 255, notice->rebel ? 173 : 198,
              notice->rebel ? 173 : 99, alpha);
    for (i = 0; i < l->lines; i++)
        draw_text(l->line[i], l->shown[i], x + (l->wide - l->shown_wide[i]) / 2, top + 7 + (i + 1) * l->tall, 255, 255, 231, alpha);
    text_columns = 0;
}

/* The icon in its frame, one unit wide around (x, y). */
static void notice_picture(float x, float y, int alpha)
{
    SDL_FRect box = { x, y, NOTICE_ICON, NOTICE_ICON };
    SDL_SetTextureAlphaMod(notice_texture, (Uint8)alpha);
    SDL_RenderTexture(renderer, notice_texture, NULL, &box);
    box.x -= 1; box.y -= 1; box.w += 2; box.h += 2;
    SDL_SetRenderDrawColor(renderer, 8, 16, 24, (Uint8)alpha);
    SDL_RenderRect(renderer, &box);
}

/* A frame of the notice was shown: the next one, or the next notice. */
static void notice_next(int frames)
{
    if (++notice_age >= frames) {
        if (notice_texture)
            SDL_DestroyTexture(notice_texture);
        notice_texture = NULL;
        free(notices[0].icon);
        notice_age = 0;
        notice_serial++;
        notice_count--;
        memmove(&notices[0], &notices[1], (size_t)notice_count * sizeof notices[0]);
    }
}

/* Draw the notice whose turn it is, centred at the top of the picture: `width` columns from (left, top). */
static void draw_notice(int left, int top, int width)
{
    struct notice_layout l;
    int alpha;

    if (!notice_count)
        return;
    notice_place(&l, width);
    alpha = notice_alpha(l.frames);
    game_box((float)(left + l.x - 6 - l.icon), (float)top + 2, (float)(l.wide + 12 + l.icon), (float)l.rows, alpha);
    notice_text(&l, left, top, alpha);
    if (notice_texture)
        notice_picture((float)(left + l.x - l.icon), (float)(top + 2 + (l.rows - NOTICE_ICON) / 2), alpha);
    notice_next(l.frames);
}

#ifdef SS_FB_HOST
/* ---- the notice kept as a drawing ----
 * For the framebuffer's direct path: the notice is drawn once, and again only when a line slides on, and then goes
 * over every picture as a patch (fbdev.h). Its box and letters are kept at the canvas's size, one pixel each; the
 * icon, which is filtered, at the screen's. */
struct notice_layer {
    uint32_t *under, *over, *flat;
    uint16_t (*solid)[2];
    size_t room, rows;
    int w, h;
};
static struct {
    unsigned serial;                    /* the notice drawn (notice_serial); 0: none */
    int width, scale, game, icon_drawn;
    struct notice_layout layout;
    struct notice_layer box, icon;
} notice_sheet;

static int notice_layer_size(struct notice_layer *layer, int w, int h)
{
    size_t need = (size_t)w * (size_t)h;
    if (need > layer->room || (size_t)h > layer->rows) {
        free(layer->under);
        free(layer->solid);
        layer->under = malloc(need * 3 * 4);
        layer->solid = malloc((size_t)h * sizeof layer->solid[0]);
        layer->room = layer->under && layer->solid ? need : 0;
        layer->rows = layer->room ? (size_t)h : 0;
        if (!layer->room)
            return 0;
    }
    layer->over = layer->under + need;
    layer->flat = layer->over + need;
    layer->w = w;
    layer->h = h;
    return 1;
}

/* The target's top left corner into `out`. The renderer leaves the colour multiplied by alpha there, as it was
 * cleared to nothing. */
static int notice_read(uint32_t *out, int w, int h)
{
    const SDL_Rect part = { 0, 0, w, h };
    SDL_Surface *drawn = SDL_RenderReadPixels(renderer, &part);
    int ok = drawn && drawn->format == SDL_PIXELFORMAT_ARGB8888 && drawn->w == w && drawn->h == h;
    for (int y = 0; ok && y < h; y++) {
        const uint32_t *in = (const uint32_t *)((const uint8_t *)drawn->pixels + (size_t)y * (size_t)drawn->pitch);
        for (int x = 0; x < w; x++) {
            uint32_t c = in[x], a = c >> 24, r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
            /* no channel above alpha, whatever the rounding: the patch's sums then stay within a byte */
            out[(size_t)y * (size_t)w + (size_t)x] = a << 24 | (r < a ? r : a) << 16 | (g < a ? g : a) << 8 | (b < a ? b : a);
        }
    }
    SDL_DestroySurface(drawn);
    return ok;
}

/* The second layer over the first, and each row's longest opaque run. */
static void notice_flatten(struct notice_layer *layer)
{
    for (int y = 0; y < layer->h; y++) {
        const size_t at = (size_t)y * (size_t)layer->w;
        int from = 0, best = 0;
        layer->solid[y][0] = layer->solid[y][1] = 0;
        for (int x = 0; x < layer->w; x++) {
            uint32_t c = layer->over[at + (size_t)x];
            c += ss_fb_part(layer->under[at + (size_t)x], 255 - (c >> 24));
            layer->flat[at + (size_t)x] = c;
            if (c >> 24 != 255) {
                from = x + 1;
            } else if (x + 1 - from > best) {
                best = x + 1 - from;
                layer->solid[y][0] = (uint16_t)from;
                layer->solid[y][1] = (uint16_t)(x + 1);
            }
        }
    }
}

static void notice_target_clear(void)
{
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);
}

static int notice_draw_sheet(int scale)
{
    struct notice_layout *l = &notice_sheet.layout;
    const int side = (NOTICE_ICON + 2) * scale, left = l->x - 6 - l->icon, w = l->wide + 12 + l->icon + 1, h = l->rows + 1;
    int target_w = canvas_w > side ? canvas_w : side, target_h = 3 * 16 + 12 + 1 > side ? 3 * 16 + 12 + 1 : side, ok;
    float have_w = 0, have_h = 0;
    if (left < 0 || left + w > canvas_w || 2 + h > canvas_h || h > target_h || !notice_layer_size(&notice_sheet.box, w, h))
        return 0;
    if (notice_target && (!SDL_GetTextureSize(notice_target, &have_w, &have_h) || have_w < target_w || have_h < target_h)) {
        SDL_DestroyTexture(notice_target);
        notice_target = NULL;
    }
    if (!notice_target)
        notice_target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, target_w, target_h);
    if (!notice_target || !SDL_SetRenderTarget(renderer, notice_target))
        return 0;
    SDL_SetRenderScale(renderer, 1, 1);         /* (the target's own scale) */
    notice_target_clear();
    game_box(0, 0, (float)(w - 1), (float)(h - 1), 255);
    ok = notice_read(notice_sheet.box.under, w, h);
    notice_target_clear();
    notice_text(l, -left, -2, 255);
    ok = ok && notice_read(notice_sheet.box.over, w, h);
    if (ok && notice_texture) {
        struct notice_layer *icon = &notice_sheet.icon;
        const int x = 5, y = (l->rows - NOTICE_ICON) / 2 - 1;   /* its frame's corner, from the box's */
        ok = notice_layer_size(icon, side, side);
        if (ok && !notice_sheet.icon_drawn) {
            SDL_SetRenderScale(renderer, (float)scale, (float)scale);
            notice_target_clear();
            notice_picture(1, 1, 255);
            ok = notice_read(icon->over, side, side);
            SDL_SetRenderScale(renderer, 1, 1);
            notice_sheet.icon_drawn = ok;
        }
        for (int row = 0; ok && row < side; row++)              /* over the box; the letters start at its right */
            for (int column = 0; column < side; column++)
                icon->under[(size_t)row * (size_t)side + (size_t)column] =
                    notice_sheet.box.under[(size_t)(y + row / scale) * (size_t)w + (size_t)(x + column / scale)];
        if (ok)
            notice_flatten(icon);
    }
    SDL_SetRenderTarget(renderer, NULL);
    if (ok)
        notice_flatten(&notice_sheet.box);
    return ok;
}

/* The notice at hand as patches over the canvas: how many (the box with its letters, then the icon). 0: it is to be
 * drawn by the renderer. The caller counts the frame (notice_next). */
static int notice_patches(struct ss_fb_patch *patch)
{
    const int scale_x = ss_fb_width() / canvas_w, scale_y = ss_fb_height() / canvas_h, scale = scale_x < scale_y ? scale_x : scale_y;
    const struct notice *notice = &notices[0];
    const struct notice_layout *l = &notice_sheet.layout;
    static unsigned failed;             /* this notice could not be kept: not tried again every frame */
    unsigned alpha;
    if (scale < 1 || texture_remade || failed == notice_serial)
        return 0;
    /* (drawn buttons have halves of a pixel: not at the canvas's size) */
    if (strstr(notice->heading, "\xEE\x80") || strstr(notice->text, "\xEE\x80") || strstr(notice->detail, "\xEE\x80"))
        return 0;
    if (notice_sheet.serial != notice_serial || notice_sheet.width != canvas_w || notice_sheet.scale != scale
        || notice_sheet.game != text_game() || notice_age >= l->slide_at) {
        if (notice_sheet.serial != notice_serial || notice_sheet.scale != scale)
            notice_sheet.icon_drawn = 0;
        notice_sheet.serial = 0;
        notice_place(&notice_sheet.layout, canvas_w);
        if (!notice_draw_sheet(scale)) {
            failed = notice_serial;
            return 0;
        }
        notice_sheet.serial = notice_serial;
        notice_sheet.width = canvas_w;
        notice_sheet.scale = scale;
        notice_sheet.game = text_game();
    }
    alpha = (unsigned)notice_alpha(l->frames);
    patch[0] = (struct ss_fb_patch){ notice_sheet.box.under, notice_sheet.box.over, notice_sheet.box.flat,
                                     (const uint16_t (*)[2])notice_sheet.box.solid, l->x - 6 - l->icon, 2,
                                     notice_sheet.box.w, notice_sheet.box.h, scale, alpha };
    if (!l->icon)
        return 1;
    patch[1] = (struct ss_fb_patch){ notice_sheet.icon.under, notice_sheet.icon.over, notice_sheet.icon.flat,
                                     (const uint16_t (*)[2])notice_sheet.icon.solid, l->x - l->icon - 1,
                                     2 + (l->rows - NOTICE_ICON) / 2 - 1, notice_sheet.icon.w, notice_sheet.icon.h, 1, alpha };
    return 2;
}
#endif

/* ---- touch screen: the console's buttons drawn over the picture ----
 * Positions are in picture units (the view is `width` x 160). On by default on Android while no controller is
 * connected; SS_TOUCH=1 or 0 forces it. A small button at the top opens the options menu; while the menu is
 * open the buttons are neither drawn nor read (a touch then chooses in the menu, see handle_event). */
struct touch_button { int bit; float x, y, w, h; };

static int touch_layout(struct touch_button *b, int width, float low)
{
    float w = (float)width;
    int n = 0;                          /* `low`: how far the bottom of the view is below the picture's (canvas) */
    b[n++] = (struct touch_button){ 0, w - 36, 90 + low, 30, 30 };          /* A */
    b[n++] = (struct touch_button){ 1, w - 70, 116 + low, 30, 30 };         /* B */
    b[n++] = (struct touch_button){ 2, w / 2 - 36, 146 + low, 30, 12 };     /* Select */
    b[n++] = (struct touch_button){ 3, w / 2 + 6, 146 + low, 30, 12 };      /* Start */
    b[n++] = (struct touch_button){ 9, 2, 2, 44, 20 };                      /* L */
    b[n++] = (struct touch_button){ 8, w - 46, 2, 44, 20 };                 /* R */
    return n;
}

static uint16_t touch_buttons(int width, int height)
{
    static int wanted = -1, menu_before;
    const float low = (float)(height - SS_SCREEN_H), pad_x = 40, pad_y = 116 + low, pad_radius = 36, dead = 9;
    const SDL_FRect menu_box = { (float)width / 2 - 13, 2, 26, 13 };
    struct touch_button buttons[8];
    SDL_TouchID *devices;
    SDL_FRect box;
    uint16_t held = 0;
    int count = 0, d, i, n, window_w = 1, window_h = 1, menu_now = 0;
#ifdef __ANDROID__
    int active_fingers = 0;
    if (android_background)
        return 0;
#endif

    if (wanted < 0) {
        const char *text = getenv("SS_TOUCH");
#ifdef __ANDROID__
        wanted = text ? atoi(text) : 1;
#else
        wanted = text ? atoi(text) : 0;
#endif
    }
    if (!wanted || gamepad)
        return 0;
    if (menu_open) {
        menu_before = 1;                /* the finger that chose "resume" opens nothing when it is still down */
        return 0;
    }
    n = touch_layout(buttons, width, low);
    SDL_GetWindowSize(window, &window_w, &window_h);
    devices = SDL_GetTouchDevices(&count);
    for (d = 0; devices && d < count; d++) {
        int fingers = 0, f;
        SDL_Finger **list = SDL_GetTouchFingers(devices[d], &fingers);
#ifdef __ANDROID__
        active_fingers += fingers;
#endif
        for (f = 0; list && f < fingers; f++) {
            float x, y, dx, dy;
            SDL_RenderCoordinatesFromWindow(renderer, list[f]->x * (float)window_w, list[f]->y * (float)window_h, &x, &y);
            dx = x - pad_x;
            dy = y - pad_y;
            if (dx * dx + dy * dy < (pad_radius + 14) * (pad_radius + 14)) {    /* the pad: eight directions */
                if (dx > dead && dx > SDL_fabsf(dy) * 0.45f) held |= 1 << 4;
                if (dx < -dead && -dx > SDL_fabsf(dy) * 0.45f) held |= 1 << 5;
                if (dy < -dead && -dy > SDL_fabsf(dx) * 0.45f) held |= 1 << 6;
                if (dy > dead && dy > SDL_fabsf(dx) * 0.45f) held |= 1 << 7;
            }
            for (i = 0; i < n; i++)
                if (x >= buttons[i].x - 4 && x < buttons[i].x + buttons[i].w + 4 && y >= buttons[i].y - 4 && y < buttons[i].y + buttons[i].h + 4)
                    held |= (uint16_t)(1 << buttons[i].bit);
            if (x >= menu_box.x - 4 && x < menu_box.x + menu_box.w + 4 && y >= menu_box.y - 2 && y < menu_box.y + menu_box.h + 4)
                menu_now = 1;
        }
        SDL_free(list);
    }
    SDL_free(devices);
#ifdef __ANDROID__
    if (android_touch_release) {
        android_touch_release = active_fingers != 0;
        held = 0;
        menu_now = menu_before = 0;
    }
#endif

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (i = 0; i < n; i++) {
        int on = (held >> buttons[i].bit) & 1;
        box = (SDL_FRect){ buttons[i].x, buttons[i].y, buttons[i].w, buttons[i].h };
        SDL_SetRenderDrawColor(renderer, 255, 255, 255, on ? 110 : 45);
        SDL_RenderFillRect(renderer, &box);
        SDL_SetRenderDrawColor(renderer, 255, 255, 255, 120);
        SDL_RenderRect(renderer, &box);
    }
    for (i = 0; i < 4; i++) {                       /* the pad as a cross: right, left, up, down */
        static const float ox[4] = { 14, -36, -11, -11 }, oy[4] = { -11, -11, -36, 14 };
        int on = (held >> (4 + i)) & 1;
        box = (SDL_FRect){ pad_x + ox[i], pad_y + oy[i], 22, 22 };
        SDL_SetRenderDrawColor(renderer, 255, 255, 255, on ? 110 : 45);
        SDL_RenderFillRect(renderer, &box);
        SDL_SetRenderDrawColor(renderer, 255, 255, 255, 120);
        SDL_RenderRect(renderer, &box);
    }
    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 45);        /* the menu's button: three bars in a box */
    SDL_RenderFillRect(renderer, &menu_box);
    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 120);
    SDL_RenderRect(renderer, &menu_box);
    for (i = 0; i < 3; i++) {
        box = (SDL_FRect){ menu_box.x + 7, menu_box.y + 3 + (float)i * 3, 12, 1 };
        SDL_RenderFillRect(renderer, &box);
    }
    if (menu_now && !menu_before)
        menu_command(MENU_TOGGLE);
    menu_before = menu_now;
    return menu_open ? 0 : held;
}

/* ---- options menu ----
 * Opened over the game with Escape, the system's Back on Android, Select and Start together on a controller (or
 * its Guide button), or the small button of the touch controls. Every entry takes effect at once and is written
 * to shiningsource.ini, so the launcher and the next start find it.
 *
 * While it is open the game gets no buttons. A game alone waits: ss_plat_present does not return, it keeps
 * drawing the same picture under the menu, and no sound is made because none is produced. Online nobody can
 * wait for one player, so the game goes on behind the menu and the menu says so.
 *
 * Tests: SS_TEST_KEYS="picture:key,..." plays the part of the keyboard, where `picture` counts what the window
 * has shown (as SS_WINDOW_SHOT does; game frames stop while the menu is open alone, pictures do not) and key is
 * one of esc up down left right ok back, pad:MASK (a controller holding those buttons from then on, mask as in
 * SS_INPUT), click:X:Y (a press at that window pixel), min and restore (the window is minimised, brought back), or
 * reset (the textures are made again, as when the graphics device was reset). With it set, what the menu does is
 * written to stderr. */
enum { ITEM_RESUME, ITEM_MODE, ITEM_BORDER, ITEM_STYLE, ITEM_SIDES, ITEM_WINDOW_MODE, ITEM_VSYNC, ITEM_VOLUME, ITEM_SMOOTH, ITEM_SKIP,
       ITEM_BARS, ITEM_TOWN_SPAWN, ITEM_STASH, ITEM_SHADER, ITEM_GBA_COLOR, ITEM_HUD, ITEM_REMOTE_SFX, ITEM_WIDE_PRO, ITEM_EVADE_FIX, ITEM_COUNTER_FIX, ITEM_NEXT_EXP, ITEM_QUICK_SWAP, ITEM_FORGE, ITEM_FAST_DIALOGS, ITEM_CARDS, ITEM_LEVEL_CAP, ITEM_BOSS_SUMMONS, ITEM_LOW_LATENCY, ITEM_LANGUAGE, ITEM_QUIT, ITEM_KINDS };
static int menu_row, menu_quit_armed, menu_online;
static enum ss_game_language menu_language = SS_LANG_UNCHOSEN;
static int menu_language_error;
static uint16_t menu_swallow;           /* buttons still held from the menu: not the game's until they are let go */
typedef char settings_fit_their_bits[SET_COUNT <= 32 ? 1 : -1];
static unsigned settings_changed;       /* one bit per setting the menu changed in this session */
static long pictures, game_frames;      /* what the window has shown, and how many of those were new game frames */
static int test_log;
static uint16_t test_pad;
static int logical_w, logical_h;        /* the logical size the renderer has now (0: none, the menu's own scale) */
static struct { int scale, x, w, rows_y, pitch, count, first, items[ITEM_KINDS], middle[ITEM_KINDS], reach[ITEM_KINDS]; } menu_shape;
static int menu_first;                  /* the first entry shown when they do not all fit (canvas) */

/* The entries shown now, top to bottom. */
static int menu_items(int *items)
{
    int n = 0;
    items[n++] = ITEM_RESUME;
    items[n++] = ITEM_MODE;
    if (classic) {
        items[n++] = ITEM_BORDER;
        items[n++] = ITEM_STYLE;
    } else {
        items[n++] = ITEM_SIDES;
        items[n++] = ITEM_HUD;          /* the classic picture is the console's: its status display keeps its size */
    }
#ifndef __ANDROID__
#ifdef SS_FB_HOST
    if (!fb_on)                         /* nor has the framebuffer a window */
#endif
    items[n++] = ITEM_WINDOW_MODE;      /* an Android app always has the whole screen */
#endif
    items[n++] = ITEM_VSYNC;
    items[n++] = ITEM_VOLUME;
    items[n++] = ITEM_REMOTE_SFX;
    items[n++] = ITEM_SMOOTH;
    items[n++] = ITEM_SKIP;
    items[n++] = ITEM_BARS;             /* experimental: the triggers step the L and R bars backwards */
    items[n++] = ITEM_TOWN_SPAWN;       /* experimental: spawn in town square instead of inn bed */
    items[n++] = ITEM_STASH;            /* experimental: shared town storage across characters */
#ifdef SS_FB_HOST
    if (!fb_on)                         /* the framebuffer's direct path has no filters */
#endif
    items[n++] = ITEM_SHADER;           /* post-processing filter presets */
    items[n++] = ITEM_GBA_COLOR;        /* authentic GBA color correction */
    if (!classic)
        items[n++] = ITEM_WIDE_PRO;
    items[n++] = ITEM_EVADE_FIX; /* a fault of the cartridge: the Brawler's Evade does nothing */
    items[n++] = ITEM_COUNTER_FIX; /* a fault of the cartridge: the Warrior's Counter does nothing */
    items[n++] = ITEM_NEXT_EXP; /* what the next level still asks, on the status screen */
    items[n++] = ITEM_QUICK_SWAP; /* L and R change the slot on the first press */
    items[n++] = ITEM_FORGE; /* recipe, value and chance on the forging screen */
    items[n++] = ITEM_FAST_DIALOGS; /* text at once, A, B or Start held turns the pages */
    items[n++] = ITEM_CARDS; /* one collection of monster cards for every character */
    items[n++] = ITEM_LEVEL_CAP; /* the cartridge stops at 200 */
    items[n++] = ITEM_BOSS_SUMMONS;     /* a fault of the cartridge, corrected on request */
#ifdef SS_FB_HOST
    if (fb_on)
        items[n++] = ITEM_LOW_LATENCY;  /* experimental: no frame of slack when the console keeps up */
#endif
    items[n++] = ITEM_LANGUAGE;
    items[n++] = ITEM_QUIT;
    return n;
}

static int pad_icons(void);

static const char *item_label(int item)
{
    static const char *const names[ITEM_KINDS][SS_LANG_COUNT] = {
        { "Resume", "Reprendre", "Fortsetzen", "Riprendi", "Continuar" },
        { "Screen", "Écran", "Bild", "Schermo", "Pantalla" },
        { "Border size", "Taille du cadre", "Rahmengröße", "Spessore bordo", "Grosor del borde" },
        { "Border", "Cadre", "Rahmen", "Bordo", "Borde" },
        { "Sides", "Côtés", "Seiten", "Lati", "Lados" },
        { "Window", "Fenêtre", "Fenster", "Finestra", "Ventana" },
        { "Steady picture", "Image stable", "Ruhiges Bild", "Immagine stabile", "Imagen estable" },
        { "Volume", "Volume", "Lautstärke", "Volume", "Volumen" },
        { "Soft flashes", "Éclats atténués", "Sanftes Blinken", "Lampeggi attenuati", "Destellos suaves" },
        { "Skip scenes", "Passer les scènes", "Szenen überspringen", "Salta le scene", "Saltar escenas" },
        { "LT/RT: bars", "LT/RT : barres", "LT/RT: Leisten", "LT/RT: barre", "LT/RT: barras" },
        { "Start in the square", "Départ sur la place", "Start am Platz", "Inizio in piazza", "Empezar en la plaza" },
        { "Shared storage", "Coffre partagé", "Geteiltes Lager", "Deposito comune", "Almacén compartido" },
        { "Filter", "Filtre", "Filter", "Filtro", "Filtro" },
        { "GBA colors", "Couleurs GBA", "GBA-Farben", "Colori GBA", "Colores GBA" },
        { "Large gauges", "Grandes jauges", "Große Anzeigen", "Indicatori grandi", "Indicadores grandes" },
        { "Allies' sounds", "Sons des alliés", "Klänge der Gruppe", "Suoni dei compagni", "Sonidos de aliados" },
        { "Wide Pro", "Wide Pro", "Wide Pro", "Wide Pro", "Wide Pro" },
        { "Evade works", "Esquive active", "Ausweichen aktiv", "Schivata attiva", "Evasión activa" },
        { "Counter works", "Contre actif", "Konter aktiv", "Contrattacco attivo", "Contraataque activo" },
        { "Missing EXP", "EXP restante", "Fehlende EXP", "EXP mancante", "EXP que falta" },
        { "Quick swap", "Échange rapide", "Schnellwechsel", "Cambio rapido", "Cambio rápido" },
        { "Forge helper", "Aide de forge", "Schmiedehilfe", "Aiuto forgia", "Ayuda de forja" },
        { "Fast dialogs", "Dialogues rapides", "Schnelle Dialoge", "Dialoghi veloci", "Diálogos rápidos" },
        { "Shared cards", "Cartes partagées", "Geteilte Karten", "Carte comuni", "Cartas compartidas" },
        { "Level up to 300", "Niveau max 300", "Stufe bis 300", "Livello max 300", "Nivel máximo 300" },
        { "No boss leftovers", "Sans restes du boss", "Keine Boss-Reste", "Niente resti del boss", "Quitar invocados" },
        { "Quick response", "Réponse rapide", "Schnelle Reaktion", "Risposta rapida", "Respuesta rápida" },
        { "Language", "Langue", "Sprache", "Lingua", "Idioma" },
        { "Quit", "Quitter", "Beenden", "Esci", "Salir" },
    };
    if (item == ITEM_BARS && pad_uses_gamecube)
        return ui_text("Keyboard: bars", "Clavier : barres", "Tastatur: Leisten", "Tastiera: barre", "Teclado: barras");
    if (item == ITEM_BARS && pad_icons())
        return ui_text(ICON_TEXT("\x86") ICON_TEXT("\x87") " Bars", ICON_TEXT("\x86") ICON_TEXT("\x87") " Barres", ICON_TEXT("\x86") ICON_TEXT("\x87") " Leisten",
                       ICON_TEXT("\x86") ICON_TEXT("\x87") " Barre", ICON_TEXT("\x86") ICON_TEXT("\x87") " Barras");
    return names[item][display_language];
}

/* The value an entry shows at its right, or NULL for one that only does something. */
static const char *item_value(int item, char *buffer, size_t capacity)
{
    static const char *const languages[] = { "English", "Français", "Deutsch", "Italiano", "Español" };
    static const char *const styles[5][SS_LANG_COUNT] = {
        { "Black", "Noir", "Schwarz", "Nero", "Negro" },
        { "Graphite", "Graphite", "Graphit", "Grafite", "Grafito" },
        { "Indigo", "Indigo", "Indigo", "Indaco", "Índigo" },
        { "Silver", "Argent", "Silber", "Argento", "Plata" },
        { "Soul", "Soul", "Soul", "Soul", "Soul" },
    };
    static const char *const window_modes[SS_WINDOW_MODE_COUNT][SS_LANG_COUNT] = {
        { "Windowed", "Fenêtré", "Fenster", "In finestra", "Ventana" },
        { "Borderless", "Sans bordure", "Randlos", "Senza bordi", "Sin bordes" },
        { "Exclusive", "Exclusif", "Exklusiv", "Esclusivo", "Exclusiva" },
    };
    const int language = display_language;
    const char *on = ui_text("On", "Oui", "Ein", "Sì", "Sí"), *off = ui_text("Off", "Non", "Aus", "No", "No");
    switch (item) {
    case ITEM_MODE: return classic ? ui_text("Classic", "Classique", "Klassisch", "Classico", "Clásico")
                                   : ui_text("Enhanced", "Amélioré", "Erweitert", "Migliorato", "Mejorado");
    case ITEM_BORDER: SDL_snprintf(buffer, capacity, "%d", border); return buffer;
    case ITEM_STYLE: return styles[border_style][language];
    case ITEM_SIDES: return sides_field ? ui_text("Field", "Terrain", "Spielfeld", "Campo", "Campo") : styles[0][language];
    case ITEM_WINDOW_MODE: return window_modes[option_window_mode][language];
    case ITEM_VSYNC:
        if (option_vsync == 2)
            return "VRR";
        return option_vsync ? on : off;
    case ITEM_VOLUME: SDL_snprintf(buffer, capacity, "%d%%", option_volume); return buffer;
    case ITEM_SMOOTH: return option_smooth ? on : off;
    case ITEM_SKIP: return option_skip ? on : off;
    case ITEM_BARS: return ss_qol_bars() ? on : off;
    case ITEM_TOWN_SPAWN: return option_qol_town_spawn ? on : off;
    case ITEM_STASH: return option_qol_stash ? on : off;
    case ITEM_SHADER: {
        static const char *const shader_names[SHADER_COUNT] = { NULL, "Sharp Bilinear", "LCD Grid", "LCD RGB", "Scanlines", "CRT", "Scale2x" };
        return option_shader == SHADER_OFF ? off : shader_names[option_shader];
    }
    case ITEM_GBA_COLOR: return option_gba_color ? on : off;
    case ITEM_HUD: return option_hud ? on : off;
    case ITEM_REMOTE_SFX: return option_remote_sfx ? on : off;
    case ITEM_WIDE_PRO: return option_wide_pro ? on : off;
    case ITEM_EVADE_FIX: return option_qol_evade_fix ? on : off;
    case ITEM_COUNTER_FIX: return option_qol_counter_fix ? on : off;
    case ITEM_NEXT_EXP: return option_qol_next_exp ? on : off;
    case ITEM_QUICK_SWAP: return option_qol_quick_swap ? on : off;
    case ITEM_FORGE: return option_qol_forge ? on : off;
    case ITEM_FAST_DIALOGS: return option_qol_fast_dialogs ? on : off;
    case ITEM_CARDS: return option_qol_cards ? on : off;
    case ITEM_LEVEL_CAP: return option_qol_level_cap ? on : off;
    case ITEM_BOSS_SUMMONS: return option_boss_summons ? on : off;
#ifdef SS_FB_HOST
    case ITEM_LOW_LATENCY: return option_low_latency ? on : off;
#endif
    case ITEM_LANGUAGE:
        return menu_language == SS_LANG_UNCHOSEN
            ? "---"
            : languages[menu_language];
    }
    return NULL;
}

/* A setting as the settings file holds it (the launcher's words). */
static void setting_value(int which, char *out, size_t capacity)
{
    int number = which == SET_BORDER ? border : which == SET_STYLE ? border_style : which == SET_SIDES ? sides_field
                 : which == SET_VSYNC ? option_vsync : which == SET_VOLUME ? option_volume
                 : which == SET_SMOOTH ? option_smooth : which == SET_BARS ? ss_qol_bars() : which == SET_TOWN_SPAWN ? option_qol_town_spawn : which == SET_STASH ? option_qol_stash : which == SET_SHADER ? option_shader : which == SET_GBA_COLOR ? option_gba_color : which == SET_HUD ? option_hud
                 : which == SET_REMOTE_SFX ? option_remote_sfx : which == SET_WIDE_PRO ? option_wide_pro
                 : which == SET_EVADE_FIX ? option_qol_evade_fix : which == SET_COUNTER_FIX ? option_qol_counter_fix : which == SET_NEXT_EXP ? option_qol_next_exp : which == SET_QUICK_SWAP ? option_qol_quick_swap : which == SET_FORGE ? option_qol_forge : which == SET_FAST_DIALOGS ? option_qol_fast_dialogs : which == SET_CARDS ? option_qol_cards : which == SET_LEVEL_CAP ? option_qol_level_cap : which == SET_BOSS_SUMMONS ? option_boss_summons : option_skip;
#ifdef SS_FB_HOST
    if (which == SET_LOW_LATENCY)
        number = option_low_latency;
#endif
    if (which == SET_MODE)
        SDL_snprintf(out, capacity, "%s", classic ? "classic" : "enhanced");
    else if (which == SET_WINDOW_MODE)
        SDL_snprintf(out, capacity, "%s", ss_window_mode_name(option_window_mode));
    else
        SDL_snprintf(out, capacity, "%d", number);
}

/* Write what the menu changed to shiningsource.ini in the working folder: the launcher's file, "key=value"
 * lines. Only the lines of the keys changed here are replaced (or added at the end, or the file made, when they
 * are not there); every other line stays byte for byte. The new file is written beside the old one and takes its
 * place when it is complete. */
static void save_settings(void)
{
    static const char name[] = "shiningsource.ini", fresh[] = "shiningsource.ini.new";
    char *old = NULL, value[32];
    const char *line, *ending;
    long size = 0;
    unsigned written = 0;
    int i;
    FILE *file = fopen(name, "rb"), *out;

    if (file) {
        fseek(file, 0, SEEK_END);
        size = ftell(file);
        fseek(file, 0, SEEK_SET);
        old = size >= 0 && size < (1 << 24) ? malloc((size_t)size + 1) : NULL;
        if (!old || fread(old, 1, (size_t)size, file) != (size_t)size) {
            fclose(file);
            free(old);
            return;                     /* a file that cannot be read whole is not replaced */
        }
        old[size] = 0;
        fclose(file);
    }
#ifdef _WIN32
    ending = old && size && !strstr(old, "\r\n") ? "\n" : "\r\n";      /* the launcher writes the system's line ends */
#else
    ending = old && strstr(old, "\r\n") ? "\r\n" : "\n";
#endif
    out = fopen(fresh, "wb");
    if (!out) {
        free(old);
        return;
    }
    for (line = old; line && *line; ) {
        const char *end = strchr(line, '\n'), *next = end ? end + 1 : line + strlen(line), *equals = memchr(line, '=', (size_t)(next - line));
        const char *key_end = equals ? ss_ini_key_end(line, equals) : line;
        int which = -1;
        for (i = 0; equals && i < SET_COUNT; i++)
            if (strlen(setting_keys[i]) == (size_t)(key_end - line) && !memcmp(line, setting_keys[i], (size_t)(key_end - line)))
                which = i;
        if (which >= 0 && (settings_changed >> which & 1)) {
            if (!(written >> which & 1)) {          /* a second line of the same key is dropped */
                setting_value(which, value, sizeof value);
                fprintf(out, "%s=%s%s", setting_keys[which], value, end ? (end > line && end[-1] == '\r' ? "\r\n" : "\n") : ending);
                written |= 1u << which;
            }
        } else {
            fwrite(line, 1, (size_t)(next - line), out);
            if (!end && settings_changed & ~written)
                fputs(ending, out);                 /* the last line had no end and more follow */
        }
        line = next;
    }
    for (i = 0; i < SET_COUNT; i++)
        if ((settings_changed >> i & 1) && !(written >> i & 1)) {
            setting_value(i, value, sizeof value);
            fprintf(out, "%s=%s%s", setting_keys[i], value, ending);
        }
    free(old);
    if (ferror(out) | fclose(out)) {
        remove(fresh);
        return;
    }
#ifdef _WIN32
    if (!MoveFileExA(fresh, name, MOVEFILE_REPLACE_EXISTING))
        remove(fresh);
#else
    if (rename(fresh, name) != 0)
        remove(fresh);
#endif
}

void toggle_stash_hotkey(void)
{
    option_qol_stash = !option_qol_stash;
    ss_qol_set_stash(option_qol_stash);
    settings_changed |= 1u << SET_STASH;
    save_settings();
    if (notice_count > 0 && notices[0].icon == NULL)
        notice_next(0);                 /* its turn ends now; the ones that wait behind it (achievements) stay */
    ss_plat_notice(ui_text("Shared storage", "Coffre partagé", "Geteiltes Lager", "Deposito condiviso", "Almacén compartido"),
                   option_qol_stash ? ui_text("ON (Shared)", "ACTIVÉ (Partagé)", "EIN (Geteilt)", "ATTIVO (Condiviso)", "ACTIVADO (Compartido)")
                                    : ui_text("OFF (Personal)", "DÉSACTIVÉ (Personnel)", "AUS (Persönlich)", "SPENTO (Personale)", "DESACTIVADO (Personal)"),
                   0, NULL, 0);
}

/* Change an entry's value one step down (-1) or up (+1), at once, and remember it. */
static void item_change(int item, int step)
{
    char value[32];
    int which = -1;
    switch (item) {
    case ITEM_MODE:
        classic = !classic;
        ss_frame_set_view(classic ? 0 : view_forced);       /* classic: the core asks ss_plat_view_width, which says 240 */
        which = SET_MODE;
        break;
    case ITEM_BORDER:
        border = step > 0 ? (border / 4 + 1) * 4 : ((border + 3) / 4 - 1) * 4;
        if (border < 0) border = 0;
        if (border > 64) border = 64;
        which = SET_BORDER;
        break;
    case ITEM_STYLE:
        border_style = (border_style + step + 5) % 5;
        which = SET_STYLE;
        break;
    case ITEM_SIDES:
        sides_field = !sides_field;
        which = SET_SIDES;
        break;
    case ITEM_WIDE_PRO:
        option_wide_pro = !option_wide_pro;
        which = SET_WIDE_PRO;
        break;
#ifndef __ANDROID__
    case ITEM_WINDOW_MODE:
        if (apply_window_mode((option_window_mode + step + SS_WINDOW_MODE_COUNT) % SS_WINDOW_MODE_COUNT))
            which = SET_WINDOW_MODE;
        break;
#endif
    case ITEM_VSYNC:
        option_vsync = (option_vsync + step + 3) % 3;
        set_vsync(option_vsync);
        which = SET_VSYNC;
        break;
    case ITEM_VOLUME:
        option_volume = step > 0 ? (option_volume / 10 + 1) * 10 : ((option_volume + 9) / 10 - 1) * 10;
        if (option_volume < 0) option_volume = 0;
        if (option_volume > 100) option_volume = 100;
        if (audio)
            SDL_SetAudioStreamGain(audio, (float)option_volume / 100.0f);
        which = SET_VOLUME;
        break;
    case ITEM_REMOTE_SFX:
        option_remote_sfx = !option_remote_sfx;
        ss_remote_sfx_set_enabled(option_remote_sfx);
        which = SET_REMOTE_SFX;
        break;
    case ITEM_EVADE_FIX:
        option_qol_evade_fix = !option_qol_evade_fix;
        ss_qol_set_evade_fix(option_qol_evade_fix);
        which = SET_EVADE_FIX;
        break;
    case ITEM_COUNTER_FIX:
        option_qol_counter_fix = !option_qol_counter_fix;
        ss_qol_set_counter_fix(option_qol_counter_fix);
        which = SET_COUNTER_FIX;
        break;
    case ITEM_NEXT_EXP:
        option_qol_next_exp = !option_qol_next_exp;
        ss_qol_set_next_exp(option_qol_next_exp);
        which = SET_NEXT_EXP;
        break;
    case ITEM_QUICK_SWAP:
        option_qol_quick_swap = !option_qol_quick_swap;
        ss_qol_set_quick_swap(option_qol_quick_swap);
        which = SET_QUICK_SWAP;
        break;
    case ITEM_FORGE:
        option_qol_forge = !option_qol_forge;
        ss_qol_set_forge(option_qol_forge);
        which = SET_FORGE;
        break;
    case ITEM_FAST_DIALOGS:
        option_qol_fast_dialogs = !option_qol_fast_dialogs;
        ss_qol_set_fast_dialogs(option_qol_fast_dialogs);
        which = SET_FAST_DIALOGS;
        break;
    case ITEM_CARDS:
        option_qol_cards = !option_qol_cards;
        ss_qol_set_cards(option_qol_cards);
        which = SET_CARDS;
        break;
    case ITEM_LEVEL_CAP:
        option_qol_level_cap = !option_qol_level_cap;
        ss_qol_set_level_cap(option_qol_level_cap);
        which = SET_LEVEL_CAP;
        break;
    case ITEM_BOSS_SUMMONS:
        option_boss_summons = !option_boss_summons;
        ss_set_fix_boss_summons(option_boss_summons);
        which = SET_BOSS_SUMMONS;
        break;
#ifdef SS_FB_HOST
    case ITEM_LOW_LATENCY:
        option_low_latency = !option_low_latency;
        ss_fb_set_low_latency(option_low_latency);
        which = SET_LOW_LATENCY;
        break;
#endif
    case ITEM_SMOOTH:
        option_smooth = !option_smooth;
        ss_frame_set_smooth(option_smooth);
        which = SET_SMOOTH;
        break;
    case ITEM_SKIP:
        option_skip = !option_skip;
        ss_skip_set_enabled(option_skip);
        which = SET_SKIP;
        break;
    case ITEM_BARS:
        ss_qol_set_bars(!ss_qol_bars());
        which = SET_BARS;
        break;
    case ITEM_TOWN_SPAWN:
        option_qol_town_spawn = !option_qol_town_spawn;
        ss_qol_set_town_spawn(option_qol_town_spawn);
        which = SET_TOWN_SPAWN;
        break;
    case ITEM_STASH:
        option_qol_stash = !option_qol_stash;
        ss_qol_set_stash(option_qol_stash);
        which = SET_STASH;
        break;
    case ITEM_SHADER:
        option_shader = (option_shader + step + SHADER_COUNT) % SHADER_COUNT;
        which = SET_SHADER;
        break;
    case ITEM_GBA_COLOR:
        option_gba_color = !option_gba_color;
        which = SET_GBA_COLOR;
        break;
    case ITEM_HUD:
        option_hud = !option_hud;       /* show_picture tells the core, with the next picture */
        which = SET_HUD;
        break;
    case ITEM_LANGUAGE: {
        enum ss_game_language next = menu_language == SS_LANG_UNCHOSEN
            ? (step < 0 ? SS_LANG_ES : SS_LANG_EN)
            : (enum ss_game_language)((menu_language + step + SS_LANG_COUNT) % SS_LANG_COUNT);
        menu_language_error = !ss_game_language_save(next);
        if (!menu_language_error)
            menu_language = next;
        return;
    }
    }
    if (which < 0)
        return;
    settings_changed |= 1u << which;
    save_settings();
    if (test_log) {
        setting_value(which, value, sizeof value);
        fprintf(stderr, "menu: %s=%s (picture %ld, game frame %ld)\n", setting_keys[which], value, pictures, game_frames);
    }
}

static void menu_close(void)
{
    menu_open = 0;
    menu_swallow = 0x03FF;
    next_frame_ns = SDL_GetTicksNS();   /* the time spent here is not time the game has to make up */
    if (test_log)
        fprintf(stderr, "menu: closed at picture %ld, game frame %ld\n", pictures, game_frames);
}

static void menu_command(int command)
{
    int items[ITEM_KINDS], count = menu_items(items), item;
    char buffer[32];
    if (command == MENU_TOGGLE && !menu_open) {
        if (!window)
            return;
        menu_open = 1;
        menu_language = ss_game_language_preference();
        menu_language_error = 0;
        menu_quit_armed = 0;            /* (the entry chosen last time is still the chosen one, as in the game's menus) */
        if (test_log)
            fprintf(stderr, "menu: opened at picture %ld, game frame %ld\n", pictures, game_frames);
        return;
    }
    if (!menu_open)
        return;
    if (menu_row >= count)
        menu_row = count - 1;
    item = items[menu_row];
    switch (command) {
    case MENU_TOGGLE:
    case MENU_BACK:
        menu_close();
        break;
    case MENU_UP:
    case MENU_DOWN:
        menu_row = (menu_row + (command == MENU_UP ? count - 1 : 1)) % count;
        menu_quit_armed = 0;
        break;
    case MENU_LEFT:
    case MENU_RIGHT:
        if (item_value(item, buffer, sizeof buffer))
            item_change(item, command == MENU_LEFT ? -1 : 1);
        break;
    case MENU_OK:
        if (item == ITEM_RESUME) {
            menu_close();
        } else if (item == ITEM_QUIT) {
            if (menu_quit_armed) {
                if (test_log)
                    fprintf(stderr, "menu: quit chosen at picture %ld, game frame %ld\n", pictures, game_frames);
                exit(0);                /* as closing the window does */
            }
            menu_quit_armed = 1;        /* asked twice: leaving loses what was not saved in the game */
        } else {
            item_change(item, 1);
        }
        break;
    }
}

/* The pointer (mouse or finger) at a window pixel: it marks the entry under it, and a press chooses it. On an
 * entry with a value the press steps it up, or down when it falls on the left arrow or the left half of the
 * value. */
static void menu_click(float x, float y, int pressed)
{
    int ux, uy, row, item;
    char buffer[32];
    if (!menu_open || menu_shape.scale < 1)
        return;
    ux = (int)x / menu_shape.scale;
    uy = (int)y / menu_shape.scale;
    if (ux < menu_shape.x || ux >= menu_shape.x + menu_shape.w || uy < menu_shape.rows_y)
        return;
    row = (uy - menu_shape.rows_y) / menu_shape.pitch;
    if (row >= menu_shape.count)
        return;
    row += menu_shape.first;            /* count is the entries shown, from first on */
    if (row != menu_row)
        menu_quit_armed = 0;
    menu_row = row;
    if (!pressed)
        return;
    item = menu_shape.items[row];
    if (item_value(item, buffer, sizeof buffer))
        item_change(item, ux < menu_shape.middle[row] && ux >= menu_shape.reach[row] ? -1 : 1);
    else
        menu_command(MENU_OK);
}

/* The controller in the menu, once per picture: the pad or the stick move and change (held, they repeat), the
 * console's A chooses and B goes back. `pad` are the buttons the controller holds. */
static void menu_buttons(uint16_t pad)
{
    static const int commands[4] = { MENU_RIGHT, MENU_LEFT, MENU_UP, MENU_DOWN };
    static uint16_t before;
    static int held_for;
    uint16_t pressed = (uint16_t)(pad & ~before);
    int i;
    before = pad;
    if (!menu_open)
        return;
    held_for = (pad & 0xF0) ? held_for + 1 : 0;
    for (i = 0; i < 4; i++)
        if ((pressed >> (4 + i) & 1) || ((pad >> (4 + i) & 1) && held_for >= 24 && held_for % 6 == 0))
            menu_command(commands[i]);
    if (pressed & 1)
        menu_command(MENU_OK);
    else if (pressed & 2)
        menu_command(MENU_BACK);
}

/* Select and Start together on the controller open and close the menu. So that neither button of that press
 * reaches the game, what the controller says about those two is handed on three pictures late (a twentieth of
 * a second, not felt on Start alone): when the second arrives within that time the first has not been seen by
 * the game, and both stay hidden until both are let go. Pressed further apart than that, the menu still opens,
 * but the game has seen the first button. */
static uint16_t menu_chord(uint16_t pad)
#ifdef SS_FB_HOST
{
    /* The handhelds (GA36, R36S): holding Select for two seconds opens and closes the menu. Select is held back
     * while it is down; let go sooner, it reaches the game as a short press (a few pictures), so the game's own use
     * of Select still works. A hold that opened the menu never reaches the game. */
    enum { SELECT = 0x0004, HOLD = 120, TAP = 4 };
    static int held_frames, tap;
    if (pad & SELECT) {
        if (held_frames >= 0 && ++held_frames == HOLD) {
            menu_command(MENU_TOGGLE);
            held_frames = -1;               /* used up until Select is let go */
        }
        pad &= (uint16_t)~SELECT;
    } else {
        if (held_frames > 0)
            tap = TAP;
        held_frames = 0;
    }
    if (tap > 0) {
        tap--;
        pad |= SELECT;
    }
    return pad;
}
#else
{
    enum { LATE = 3, BOTH = 0x000C };
    static uint16_t past[LATE];
    static int hidden, at;
    uint16_t late;
#ifdef __ANDROID__
    static unsigned generation;
    if (generation != android_input_generation) {
        generation = android_input_generation;
        memset(past, 0, sizeof past);
        hidden = at = 0;
    }
#endif
    if ((pad & BOTH) == BOTH && !hidden) {
        hidden = 1;
        memset(past, 0, sizeof past);
        menu_command(MENU_TOGGLE);
    }
    if (hidden) {
        if (!(pad & BOTH))
            hidden = 0;
        return (uint16_t)(pad & ~BOTH);
    }
    late = past[at];
    past[at] = (uint16_t)(pad & BOTH);
    at = (at + 1) % LATE;
    return (uint16_t)((pad & ~BOTH) | late);
}
#endif

/* Whether the menu draws PlayStation's buttons: 0 no, 1 by where SDL says the button is, 2 by its letter, for handhelds
 * whose controller mapping names the buttons by the letters printed on them, laid out as Nintendo's (A at the right, B
 * at the bottom). SS_PAD_ICONS says it; without it, a controller whose own buttons have the symbols gets them. */
static int pad_icons(void)
{
    static int asked = -1;
    if (asked < 0) {
        const char *text = getenv("SS_PAD_ICONS");
        asked = text && *text ? atoi(text) : 3;
    }
    if (asked != 3)
        return asked;
    return gamepad && SDL_GetGamepadButtonLabel(gamepad, SDL_GAMEPAD_BUTTON_SOUTH) == SDL_GAMEPAD_BUTTON_LABEL_CROSS;
}

static const char *pad_icon(SDL_GamepadButton button)
{
    int icon, letters = pad_icons() == 2;
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: icon = letters ? ICON_CIRCLE : ICON_CROSS; break;
    case SDL_GAMEPAD_BUTTON_EAST: icon = letters ? ICON_CROSS : ICON_CIRCLE; break;
    case SDL_GAMEPAD_BUTTON_WEST: icon = letters ? ICON_TRIANGLE : ICON_SQUARE; break;
    case SDL_GAMEPAD_BUTTON_NORTH: icon = letters ? ICON_SQUARE : ICON_TRIANGLE; break;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: icon = ICON_L1; break;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: icon = ICON_R1; break;
    case SDL_GAMEPAD_BUTTON_BACK: icon = ICON_SELECT; break;
    case SDL_GAMEPAD_BUTTON_START: icon = ICON_START; break;
    default: return NULL;
    }
    return icon_text[icon - ICON_CROSS];
}

/* What a controller's button is called in the menu's line about the controls. */
static const char *pad_name(SDL_GamepadButton button)
{
    static const char *const face[] = { NULL, "A", "B", "X", "Y" };
    int label = gamepad ? (int)SDL_GetGamepadButtonLabel(gamepad, button) : 0;
    if (pad_icons() && pad_icon(button))
        return pad_icon(button);
    if (label >= 1 && label <= 4)
        return face[label];
    if (label == 5) return ui_text("Cross", "Croix", "Kreuz", "Croce", "Cruz");
    if (label == 6) return ui_text("Circle", "Rond", "Kreis", "Cerchio", "Círculo");
    if (label == 7) return ui_text("Square", "Carré", "Quadrat", "Quadrato", "Cuadrado");
    if (label == 8) return ui_text("Triangle", "Triangle", "Dreieck", "Triangolo", "Triángulo");
    switch (button) {
    case SDL_GAMEPAD_BUTTON_BACK: return "Back";
    case SDL_GAMEPAD_BUTTON_GUIDE: return "Guide";
    case SDL_GAMEPAD_BUTTON_START: return "Start";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "L3";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "R3";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "LB";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
        return pad_uses_gamecube && pad_buttons[2] == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER ? "Z" : "RB";
    case SDL_GAMEPAD_BUTTON_MISC3:
        return pad_uses_gamecube ? "L" : "Misc 3";
    case SDL_GAMEPAD_BUTTON_MISC4:
        return pad_uses_gamecube ? "R" : "Misc 4";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ui_text("Up", "Haut", "Hoch", "Su", "Arriba");
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ui_text("Down", "Bas", "Runter", "Giù", "Abajo");
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ui_text("Left", "Gauche", "Links", "Sinistra", "Izquierda");
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ui_text("Right", "Droite", "Rechts", "Destra", "Derecha");
    default: break;
    }
    return "?";
}

/* The line in the box under the entries: a question, what the game cannot do at once, or what to do here. */
static const char *menu_line(int item)
{
    if (item == ITEM_QUIT && menu_quit_armed)
        return ui_text("Quit without saving?", "Quitter sans sauvegarder ?", "Ohne Speichern beenden?", "Uscire senza salvare?", "¿Salir sin guardar?");
    if (menu_language_error)
        return ui_text("It could not be saved", "Sauvegarde impossible", "Speichern nicht möglich", "Impossibile salvare", "No se pudo guardar");
    if (item == ITEM_LANGUAGE && menu_language != SS_LANG_UNCHOSEN && menu_language != display_language)
        return ui_text("From the next start on", "Au prochain démarrage", "Ab dem nächsten Start", "Dal prossimo avvio", "Al volver a empezar");
    if (menu_online)
        return ui_text("The others play on", "Les autres continuent", "Die anderen spielen weiter", "Gli altri continuano", "Los demás siguen jugando");
    return ui_text("Choose an option", "Choisissez une option", "Wähle eine Option", "Scegli un'opzione", "Elige una opción");
}

/* A small arrow like those of the game's status page: white, pointing left or right, with a dark outline. */
static void menu_arrow(int x, int y, int left)
{
    int k;
    for (k = -1; k < 5; k++) {          /* k columns from its base: the outline first, one pixel larger all round */
        int half = 4 - k > 4 ? 4 : 4 - k, column = left ? x + 3 - k : x + k;
        fill((float)column, (float)(y - half), 1, (float)(2 * half + 1), 8, 16, 24);
    }
    for (k = 0; k < 4; k++)
        fill((float)(left ? x + 3 - k : x + k), (float)(y - 3 + k), 1, (float)(7 - 2 * k), 255, 255, 231);
}

/* Draw the menu over the finished picture, in the game's own boxes and letters: the name of the page, the entries, and
 * a line under them. It has its own scale: the largest whole number at which it fits the window, whatever the
 * picture's mode. On a small screen as many entries as fit are shown, and the list goes along with the chosen one. In a
 * window too small for the game's typeface it falls back to the 5 x 7 dots. */
static void draw_menu(void)
{
    enum { W = 304, PITCH = 16, LINE = 24, GAP = 2, LEAST = 5 };
    char buffer[32];
    int items[ITEM_KINDS], count = menu_items(items);
    int out_w = 0, out_h = 0, shown, room, h, scale, x, y, i, k, row_y, tall, wide;
    const char *heading = ui_text("Options", "Options", "Optionen", "Opzioni", "Opciones"), *line, *button;
    static unsigned blink;

    SDL_GetRenderOutputSize(renderer, &out_w, &out_h);
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    logical_w = logical_h = 0;
    /* the largest scale that leaves room for ten entries (240 rows, the handhelds' canvas), or for a few in a low window */
    for (scale = out_w / (W + 8) > 0 ? out_w / (W + 8) : 1; scale > 1 && out_h / scale < 2 * (LINE + GAP) + 8 + 10 * PITCH + 4; scale--)
        ;
    room = (out_h / scale - 2 * (LINE + GAP) - 8 - 4) / PITCH;
    block_text = out_w < W + 4 || room < LEAST;
    shown = room < 1 ? 1 : room < count ? room : count;
    text_columns = text_game();
    if (menu_row >= count)
        menu_row = count - 1;
    if (menu_row < menu_first)
        menu_first = menu_row;
    if (menu_row >= menu_first + shown)
        menu_first = menu_row - shown + 1;
    if (menu_first > count - shown)
        menu_first = count - shown;
    if (menu_first < 0)
        menu_first = 0;
    tall = text_height();
    h = shown * PITCH + 8;
    x = (out_w / scale - W) / 2;
    y = (out_h / scale - (h + 2 * (LINE + GAP))) / 2;
    SDL_SetRenderScale(renderer, (float)scale, (float)scale);

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 96);
    SDL_RenderFillRect(renderer, NULL);

    game_box((float)x, (float)y, (float)(text_width(heading, -1) + 16), LINE, 255);
    draw_text(heading, -1, x + 8, y + (LINE - tall) / 2, 255, 198, 99, 255);
    y += LINE + GAP;
    game_box((float)x, (float)y, W, (float)h, 255);
    row_y = y + 4;
    for (i = menu_first; i < menu_first + shown; i++) {
        const char *value = item_value(items[i], buffer, sizeof buffer);
        int top = row_y + (i - menu_first) * PITCH, text_y = top + (PITCH - tall) / 2, chosen = i == menu_row, value_x;
        int g = chosen ? 198 : 255, b = chosen ? 99 : 231;     /* the game's cream; the chosen one in its gold */
        if (chosen)
            menu_arrow(x + 9 + (blink / 16 & 1), top + PITCH / 2, 0);
        draw_text(item_label(items[i]), -1, x + 20, text_y, 255, g, b, 255);
        menu_shape.items[i] = items[i];
        menu_shape.middle[i] = menu_shape.reach[i] = 0;
        if (!value)
            continue;
        wide = text_width(value, -1);
        value_x = x + W - 22 - wide;
        draw_text(value, -1, value_x, text_y, 255, g, b, 255);
        if (chosen) {
            menu_arrow(value_x - 8, top + PITCH / 2, 1);
            menu_arrow(x + W - 18, top + PITCH / 2, 0);
        }
        menu_shape.middle[i] = value_x + wide / 2;
        menu_shape.reach[i] = value_x - 22;
    }
    for (k = 0; k < 4 && shown < count; k++) {          /* more entries above, below: on the frame, at the right */
        if (menu_first > 0)
            fill((float)(x + W - 12 - k), (float)(y + k), (float)(2 * k + 1), 1, 255, 255, 231);
        if (menu_first + shown < count)
            fill((float)(x + W - 12 - k), (float)(y + h - 1 - k), (float)(2 * k + 1), 1, 255, 255, 231);
    }
    y += h + GAP;
    line = menu_line(items[menu_row]);
    game_box((float)x, (float)y, W, LINE, 255);
    draw_text(line, text_fit(line, W - 40), x + 8, y + (LINE - tall) / 2, 255, 255, 231, 255);
    button = pad_icons() ? pad_name(pad_buttons[0]) : NULL;
    if (button)
        draw_text(button, -1, x + W - 8 - text_width(button, -1), y + (LINE - tall) / 2, 255, 255, 231, 255);
    blink++;

    menu_shape.scale = scale;
    menu_shape.x = x;
    menu_shape.w = W;
    menu_shape.rows_y = row_y;
    menu_shape.pitch = PITCH;
    menu_shape.count = shown;
    menu_shape.first = menu_first;
    SDL_SetRenderScale(renderer, 1.0f, 1.0f);
    block_text = 0;
    text_columns = 0;
}

static void test_report(void)
{
    fprintf(stderr, "menu test: %ld pictures shown for %ld game frames\n", pictures, game_frames);
}

/* SS_TEST_KEYS, see "options menu". */
static void test_keys(void)
{
    static const char *const names[] = { "up", "down", "left", "right", "ok", "back", "esc" };     /* and: min, restore */
    static const char *script;
    static int looked;
    const char *cursor;
    if (!looked) {
        looked = 1;
        script = getenv("SS_TEST_KEYS");
        test_log = script != NULL;
        if (test_log)
            atexit(test_report);
    }
    for (cursor = script; cursor && *cursor; ) {
        char *end, name[32];
        long at = strtol(cursor, &end, 10);
        size_t length;
        unsigned i;
        if (*end != ':')
            break;
        cursor = end + 1;
        length = strcspn(cursor, ",");
        if (at == pictures && length < sizeof name) {
            memcpy(name, cursor, length);
            name[length] = 0;
            for (i = 0; i < sizeof names / sizeof names[0]; i++)
                if (!strcmp(name, names[i]))
                    menu_command((int)i);           /* the order of the MENU_ commands */
            if (!strncmp(name, "pad:", 4))
                test_pad = (uint16_t)strtoul(name + 4, NULL, 16);
            if (!strcmp(name, "reset"))             /* as if the graphics device had been reset */
                make_textures();
            if (!strcmp(name, "min"))               /* the window is minimised, and brought back */
                SDL_MinimizeWindow(window);
            if (!strcmp(name, "restore"))
                SDL_RestoreWindow(window);
            if (!strncmp(name, "click:", 6)) {
                float x = (float)strtol(name + 6, &end, 10), y = *end == ':' ? (float)atol(end + 1) : 0;
                menu_click(x, y, 0);
                menu_click(x, y, 1);
            }
        }
        cursor += length;
        if (*cursor == ',')
            cursor++;
    }
}

/* The buttons the keyboard and the controller hold for the game (bit order above). */
static uint16_t qol_buttons(const bool *state);    /* further down, with the option it belongs to */

static uint16_t read_buttons(void)
{
    const bool *state = SDL_GetKeyboardState(NULL);
    uint16_t held = 0, pad = test_pad;
    int i;
    for (i = 0; i < 10; i++)
        if (state[keys[i]])
            held |= (uint16_t)(1 << i);
    if (gamepad) {
        for (i = 0; i < 10; i++)
            if (ss_pad_button_down(gamepad, pad_buttons[i], pad_uses_gamecube))
                pad |= (uint16_t)(1 << i);
        stick_buttons = ss_pad_stick(gamepad, pad_uses_gamecube, stick_buttons);
        pad |= stick_buttons;
    }
#ifdef SS_FB_HOST
    /* A second after the start, with neither a controller nor a keyboard from SDL (or SS_EVDEV=1), the input
     * devices are read directly. Their buttons count as the controller's: Select+Start opens the menu. */
    if (evdev_decide_ns && SDL_GetTicksNS() >= evdev_decide_ns) {
        const char *force = getenv("SS_EVDEV");
        evdev_decide_ns = 0;
        if ((force && force[0] == '1') || (!gamepad && !SDL_HasKeyboard() && !(force && force[0] == '0'))) {
            fprintf(stderr, "input: %s: reading the input devices directly\n", force && force[0] == '1' ? "SS_EVDEV=1" : "no controller and no keyboard from SDL");
            evdev_on = ss_evdev_start() > 0;
        }
    }
    if (evdev_on) {
        static unsigned before;
        unsigned now = ss_evdev_poll();
        if ((now & ~before) & SS_EVDEV_MENU)
            menu_command(MENU_TOGGLE);
        before = now;
        pad |= (uint16_t)(now & 0x3FF);
    }
#endif
#ifdef __ANDROID__
    if (android_background)
        return 0;
    if (android_keys_release) {
        android_keys_release = (held | pad | qol_buttons(state)) != 0;
        return 0;
    }
#endif
    held |= menu_chord(pad);
    menu_buttons(pad);
    if ((held & 0x30) == 0x30) held &= ~0x30;       /* left+right or up+down cannot happen on the console's pad */
    if ((held & 0xC0) == 0xC0) held &= ~0xC0;
    held |= qol_buttons(state);         /* experimental: the triggers, as two buttons above the console's ten */
    return held;
}

/* ---- status display (SS_HUD_SCALE=1, "hud_scale" in the settings file, off by default) ----
 * The picture has a whole-number scale that fits the window's height, so on a large window the field is large
 * and the game's status display (the bars, the L and R menus) is as small beside it as on the console. With the
 * option on, in the enhanced mode, the core leaves the display out of the picture and gives it as a layer
 * (runtime.h, ss_frame_set_hud), and it is drawn here over the picture with larger squares: each of its pixels a
 * whole number of the window's pixels, the largest up to twice the field's at which the left group still fits
 * the picture's width (twice on an ultrawide window, about 1.5 to 1.8 times on 16:9). The left group keeps the
 * picture's top left corner and the right group its top right corner; nothing is filtered. The field keeps its
 * scale, and pages, messages and the scenes that keep the console's composition are not touched: the core gives
 * no layer for them. A window too small for a larger display (scale 1, or the classic mode) gets the picture
 * whole, as with the option off. */
static int hud_asked, hud_have;         /* the core was asked for the layer; the frame at hand came with one */
static int hud_failed;                  /* the layer could not be put in its texture: the picture stays whole from then on */

/* The size of one pixel of the status display, in window pixels, when the picture is `view` columns wide and one
 * of its pixels is `scale` window pixels. */
static int hud_scale(int view, int scale)
{
    int size = view * scale / SS_HUD_SPLIT;
    return size > 2 * scale ? 2 * scale : size < scale ? scale : size;
}

/* `inside` is where the picture is, in the renderer's logical units (one is a pixel of the picture); `view` x
 * `height` is the logical size (the canvas's in canvas mode). */
static void draw_hud(const SDL_FRect *inside, int view, int height)
{
    int out_w = 0, out_h = 0, scale, wanted;
    float by;
    SDL_FRect from, to;

    /* The core leaves the status display out of the picture only while this side can draw it: without the
     * texture, or once an upload failed, the picture is asked for whole again, so the display is never lost. */
    if (!SDL_GetCurrentRenderOutputSize(renderer, &out_w, &out_h) || view < 1) {
        if (hud_asked) {
            hud_asked = 0;
            ss_frame_set_hud(0);
        }
        return;
    }
    scale = out_h / height < out_w / view ? out_h / height : out_w / view;
    if (scale < 1)
        scale = 1;
    wanted = option_hud && !classic && hud_texture && !hud_failed && hud_scale(view, scale) > scale;
    if (wanted != hud_asked) {          /* the picture after this one comes with the layer, or whole again */
        hud_asked = wanted;
        ss_frame_set_hud(wanted);
    }
    if (!hud_have || !hud_texture)
        return;
    by = (float)hud_scale(view, scale) / (float)scale;
    from = (SDL_FRect){ 0, 0, SS_HUD_SPLIT, SS_HUD_ROWS };
    to = (SDL_FRect){ inside->x, inside->y, SS_HUD_SPLIT * by, SS_HUD_ROWS * by };
    SDL_RenderTexture(renderer, hud_texture, &from, &to);
    from = (SDL_FRect){ SS_HUD_SPLIT, 0, SS_SCREEN_W - SS_HUD_SPLIT, SS_HUD_ROWS };
    to = (SDL_FRect){ inside->x + inside->w - (SS_SCREEN_W - SS_HUD_SPLIT) * by, inside->y, (SS_SCREEN_W - SS_HUD_SPLIT) * by, SS_HUD_ROWS * by };
    SDL_RenderTexture(renderer, hud_texture, &from, &to);
}

static uint32_t wide_mix(uint32_t from, uint32_t to, unsigned part)
{
    unsigned rest = 256 - part;
    uint32_t rb = ((from & 0x00ff00ffu) * rest + (to & 0x00ff00ffu) * part) >> 8;
    uint32_t g = ((from & 0x0000ff00u) * rest + (to & 0x0000ff00u) * part) >> 8;
    return 0xff000000u | (rb & 0x00ff00ffu) | (g & 0x0000ff00u);
}

/* Where assets/ is: SS_ASSETS (ending in /) when set, else the program's folder. The GA36 starts the program
 * through the bundled loader (ld-linux), whose folder SDL_GetBasePath gives there, from user/: it sets SS_ASSETS. */
static const char *asset_base(void)
{
    const char *given = getenv("SS_ASSETS");
    return given && given[0] ? given : SDL_GetBasePath();
}

/* The images are optional, with the left and right strips joined at column 128.
 * Crop from that join as the window changes width, with one artwork pixel per game pixel. */
static SDL_Surface *load_wide_art(const char *name)
{
    const char *base = asset_base();
    char relative[64], *path = NULL;
    SDL_Surface *image = NULL, *converted = NULL;
    SDL_snprintf(relative, sizeof relative, "assets/launcher/%s", name);
    if (base && SDL_asprintf(&path, "%s%s", base, relative) >= 0) {
        image = SDL_LoadPNG(path);
        SDL_free(path);
    }
    if (!image)
        image = SDL_LoadPNG(relative);
    if (image && (image->w == 256 || image->w == WIDE_16_9_SIDES) && image->h == SS_SCREEN_H)
        converted = SDL_ConvertSurface(image, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroySurface(image);
    return converted;
}

static int wide_scene_for_output(int scene, bool ultrawide)
{
    if (ultrawide)
        return scene == SS_PRESENT_WIDE_SHOP_INSPECT ? SS_PRESENT_WIDE_INSPECT : scene;
    switch (scene) {
    case SS_PRESENT_WIDE_INSPECT:
        return SS_PRESENT_WIDE_MARBLE;
    case SS_PRESENT_WIDE_SOUND:
    case SS_PRESENT_WIDE_CATALOG:
        return 0;
    default:
        return scene;
    }
}

static const SDL_Surface *wide_art(int scene, bool ultrawide)
{
    static struct { int scene; const char *name[2]; bool loaded[2]; SDL_Surface *surface[2]; } files[] = {
        /* The approved art is the 16:9 one (44 columns, 22 a side). The earlier ultrawide atlases were not
         * approved and were removed: ultrawide shows the 16:9 art and black beyond it. */
        { SS_PRESENT_WIDE_LANGUAGE, { "language-native-sides.png", NULL } },
        { SS_PRESENT_WIDE_TITLE, { "title-native-sides.png", NULL } },
        { SS_PRESENT_WIDE_MARBLE, { "menu-sides.png", NULL } },
        { SS_PRESENT_WIDE_SHOP, { "shop-native-sides.png", NULL } },
        { SS_PRESENT_WIDE_SHOP_INSPECT, { "shop-sides.png", NULL } },
        { SS_PRESENT_WIDE_SAVE, { "save-native-sides.png", NULL } },
        { SS_PRESENT_WIDE_FOREST, { "forest-native-sides.png", NULL } },
    };
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
        if (files[i].scene != scene)
            continue;
        for (int variant = ultrawide; variant >= 0; variant--) {
            if (!files[i].loaded[variant]) {
                files[i].loaded[variant] = true;
                if (files[i].name[variant])
                    files[i].surface[variant] = load_wide_art(files[i].name[variant]);
            }
            if (files[i].surface[variant])
                return files[i].surface[variant];
        }
        break;
    }
    return NULL;
}

static unsigned wide_center_light(const uint32_t *pixels, int width, int left)
{
    unsigned sum = 0;
    for (int y = 4; y < SS_SCREEN_H; y += 8)
        for (int x = 8; x < SS_SCREEN_W; x += 16)
            sum += (pixels[y * width + left + x] >> 8) & 255;
    return sum;
}

static bool wide_field_menu(int scene)
{
    return scene == SS_PRESENT_WIDE_MARBLE || scene == SS_PRESENT_WIDE_SHOP || scene == SS_PRESENT_WIDE_SHOP_INSPECT ||
           scene == SS_PRESENT_WIDE_INSPECT || scene == SS_PRESENT_WIDE_CATALOG;
}

static unsigned wide_sample_edges(const uint32_t *pixels, int width, int scene, bool ultrawide,
                                  uint32_t edges[2][SS_SCREEN_H])
{
    int left = (width - SS_SCREEN_W) / 2, right = left + SS_SCREEN_W - 1;
    unsigned daylight, light = 0;
    /* Sample the detail panel past its dark outer frame. The seam itself keeps
     * the border colour so the panel and its frame remain legible. */
    int inset = scene == SS_PRESENT_WIDE_INSPECT ? 7 : 0;
    switch (scene) {
    case SS_PRESENT_WIDE_BRAND:   daylight = 255; break;
    case SS_PRESENT_WIDE_TITLE:   daylight = ultrawide ? 160 : 237; break;
    case SS_PRESENT_WIDE_LANGUAGE: daylight = ultrawide ? 140 : 157; break;
    case SS_PRESENT_WIDE_SHOP:    daylight = ultrawide ? 122 : 126; break;
    case SS_PRESENT_WIDE_SHOP_INSPECT: daylight = 122; break;
    case SS_PRESENT_WIDE_SAVE:    daylight = 133; break;
    case SS_PRESENT_WIDE_FOREST:  daylight = ultrawide ? 80 : 126; break;
    case SS_PRESENT_WIDE_INSPECT: daylight = 132; break;
    default:                     daylight = 80; break;
    }
    for (int y = 0; y < SS_SCREEN_H; y++) {
        const uint32_t *row = pixels + y * width;
        edges[0][y] = row[left] | 0xff000000u;
        edges[1][y] = row[right] | 0xff000000u;
        light += ((row[left + inset] >> 8) & 255) + ((row[right - inset] >> 8) & 255);
    }
    light = light * 256 / (SS_SCREEN_H * 2 * daylight);
    return light > 256 ? 256 : light;
}

/* center_gap is zero for the two packed SDL strips and 240 when drawing into a
 * seat's frame. Neither path writes any of the original console's columns. */
static void fill_wide_strips(uint32_t *pixels, int extra, int center_gap, int scene,
                             const SDL_Surface *art, const uint32_t edges[2][SS_SCREEN_H], unsigned light)
{
    int left = extra / 2, seam = wide_field_menu(scene) ? 6 : 10;
    int art_half = art ? art->w / 2 : 0;
    bool native_art = art_half == WIDE_16_9_SIDES / 2;
    bool panel_fallback = scene == SS_PRESENT_WIDE_MENU || scene == SS_PRESENT_WIDE_MARBLE ||
                          scene == SS_PRESENT_WIDE_SHOP || scene == SS_PRESENT_WIDE_SHOP_INSPECT ||
                          scene == SS_PRESENT_WIDE_SAVE || scene == SS_PRESENT_WIDE_FOREST;
    for (int y = 0; y < SS_SCREEN_H; y++) {
        uint32_t *out = pixels + (extra + center_gap) * y;
        const uint32_t *art_row = art ? (const uint32_t *)((const uint8_t *)art->pixels + y * art->pitch) : NULL;
        uint32_t panel = wide_mix(0xff000000u, wide_mix(0xff142f34u, 0xff0c171eu, y * 256 / SS_SCREEN_H), light);
        for (int side = 0; side < 2; side++) {
            uint32_t edge = edges[side][y], smoothed = edge;
            int count = side ? extra - left : left;
            if (wide_field_menu(scene) && y > 0 && y + 1 < SS_SCREEN_H)
                smoothed = wide_mix(edge, wide_mix(edges[side][y - 1], edges[side][y + 1], 128), 128);
            for (int d = 0; d < count; d++) {
                int x = side ? left + center_gap + d : left - 1 - d;
                if (native_art) {
                    if (d < art_half)
                        out[x] = wide_mix(0xff000000u, art_row[side ? art_half + d : art_half - 1 - d], light);
                    else if (!center_gap)
                        out[x] = 0;         /* Leave the renderer's backdrop beyond the authored area. */
                } else if (!d || (!art_row && !panel_fallback)) {
                    out[x] = edge;
                } else {
                    uint32_t outer = art_row ? wide_mix(0xff000000u, art_row[side ? art_half + d : art_half - 1 - d], light) : panel;
                    out[x] = wide_mix(smoothed, outer, d < seam ? (unsigned)d * 256 / seam : 256);
                }
            }
        }
    }
}

int ss_wide_art_fill(uint32_t *pixels, int width, int scene, int allow_ultrawide)
{
    if (width <= SS_SCREEN_W || width > SS_MAX_VIEW_W || !option_wide_pro || !sides_field)
        return 0;
    const bool ultrawide = allow_ultrawide && width * 10 >= SS_SCREEN_H * 22;
    if (scene == SS_PRESENT_WIDE_MARBLE && width <= SS_WIDE_16_9_W)
        return 0;               /* the game renders the animated background itself */
    scene = wide_scene_for_output(scene, ultrawide);
    const SDL_Surface *art = wide_art(scene, ultrawide);
    if (!art)
        return 0;
    uint32_t edges[2][SS_SCREEN_H];
    unsigned light = wide_sample_edges(pixels, width, scene, ultrawide, edges);
    if (!light)
        return 0;
    fill_wide_strips(pixels, width - SS_SCREEN_W, SS_SCREEN_W, scene, art, edges, light);
    return 1;
}

static void canvas_keep_field(const uint32_t *frame, int width, int height);
static uint32_t wide_rows[2][SS_SCREEN_W];     /* canvas: the picture's top and bottom rows, see canvas_decor */

/* `frame` is `width` x `height`; the console's 160 rows are in its middle. */
static void take_wide_picture(const uint32_t *frame, int width, int height, int scene)
{
    const uint32_t *pixels = frame + (size_t)((height - SS_SCREEN_H) / 2) * (size_t)width;
    const int canvas = canvas_w && !classic;
    int extra = width - SS_SCREEN_W, left = extra / 2;
    int output_width, output_height;
    /* Objects and Status: the game's picture has the marble over all of it up to 16:9 and on the 4:3 canvas, there
     * with an item's details too (core/frame.c menu_marble); nothing is put beside it then. */
    wide_native_menu = height > SS_SCREEN_H ? scene == SS_PRESENT_WIDE_MARBLE || scene == SS_PRESENT_WIDE_INSPECT
                                            : scene == SS_PRESENT_WIDE_MARBLE && width <= SS_WIDE_16_9_W;
    if (canvas)                         /* a canvas wider than 16:9 has room for the wide side art */
        wide_ultrawide = width > SS_WIDE_16_9_W;
    else
        wide_ultrawide = width * 10 >= SS_SCREEN_H * 22 &&
                         SDL_GetRenderOutputSize(renderer, &output_width, &output_height) &&
                         output_width * 10 >= output_height * 22;
    scene = wide_scene_for_output(scene, wide_ultrawide);
    if (canvas && extra >= 0) {
        /* how lit the console's picture is, in steps of 1/16: the Soul field around a picture that keeps the
         * console's composition sinks with it (a fade, a loading screen: black, as the 16:9 sides go) */
        unsigned mean = wide_center_light(pixels, width, left) / 300, light = mean >= 48 ? 256 : mean * 256 / 48;
        wide_plain_light = light >= 256 ? 256 : light & ~15u;
    }
    if (wide_field_age <= WIDE_FIELD_HOLD)
        wide_field_age++;
    if (scene == SS_PRESENT_WIDE_FIELD) {
        wide_frontend_blackout = 0;
        if (canvas && option_wide_pro && sides_field && extra > 0) {
            canvas_keep_field(frame, width, height);
        } else if (option_wide_pro && sides_field && extra > 0) {
            for (int y = 0; y < SS_SCREEN_H; y++) {
                const uint32_t *row = pixels + y * width;
                uint32_t *dst = wide_field + y * extra;
                memcpy(dst, row, (size_t)left * sizeof *dst);
                memcpy(dst + left, row + left + SS_SCREEN_W, (size_t)(extra - left) * sizeof *dst);
            }
            wide_field_extra = extra;
            wide_field_light = wide_center_light(pixels, width, left);
            wide_field_age = 0;
        }
        wide_picture = 0;      /* let the live world render without any added layer */
        return;
    }
    if (wide_field_menu(scene) || scene == SS_PRESENT_WIDE_SAVE || scene == SS_PRESENT_WIDE_LANGUAGE ||
        scene == SS_PRESENT_WIDE_TITLE || scene == SS_PRESENT_WIDE_FOREST ||
        (wide_ultrawide && scene && scene != SS_PRESENT_WIDE_TRANSITION)) {
        wide_frontend_blackout = WIDE_FRONTEND_BLACKOUT;
    } else if (wide_frontend_blackout > 0) {
        wide_frontend_blackout--;
        /* A title or drawer task can finish before the next backdrop is ready.
         * Keep its black fade over the sides during that handoff. */
        if (!scene && extra > 0 &&
            (wide_field_menu(wide_picture) ||
             wide_center_light(pixels, width, left) == 0))
            scene = SS_PRESENT_WIDE_TRANSITION;
    }
    wide_picture = scene;
    if (!scene || extra <= 0)
        return;
    wide_light = wide_sample_edges(pixels, width, scene, wide_ultrawide, wide_edges);
    if (canvas)
        for (int x = 0; x < SS_SCREEN_W; x++) {
            wide_rows[0][x] = pixels[left + x] | 0xff000000u;
            wide_rows[1][x] = pixels[(size_t)(SS_SCREEN_H - 1) * (size_t)width + (size_t)(left + x)] | 0xff000000u;
        }
    if (scene == SS_PRESENT_WIDE_TRANSITION)
        wide_transition_light = wide_center_light(pixels, width, left);
    wide_dirty = 1;
}

static void update_wide_strips(int extra)
{
    static uint32_t stripes[WIDE_SIDE_PIXELS];
    if (wide_picture == SS_PRESENT_WIDE_TRANSITION &&
        wide_field_extra == extra && wide_field_age <= WIDE_FIELD_HOLD && wide_field_light != 0) {
        unsigned light = wide_transition_light * 256 / wide_field_light;
        if (light > 256)
            light = 256;
        for (int i = 0; i < extra * SS_SCREEN_H; i++)
            stripes[i] = wide_mix(0xff000000u, wide_field[i], light);
    } else {
        fill_wide_strips(stripes, extra, 0, wide_picture, wide_art(wide_picture, wide_ultrawide), wide_edges, wide_light);
    }
    SDL_Rect update = { 0, 0, extra, SS_SCREEN_H };
    if (SDL_UpdateTexture(wide_texture, &update, stripes, extra * 4)) {
        wide_drawn_width = extra;
        wide_dirty = 0;
    }
}

static void draw_wide_strips(int view)
{
    int extra = view - SS_SCREEN_W, left = extra / 2, right = extra - left;
    if (extra <= 0 || !option_wide_pro || !sides_field || !wide_picture || wide_native_menu)
        return;
    if (!wide_texture) {
        wide_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                         SS_MAX_VIEW_W - SS_SCREEN_W, SS_SCREEN_H);
        if (!wide_texture)
            return;
        SDL_SetTextureScaleMode(wide_texture, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(wide_texture, SDL_BLENDMODE_BLEND);
    }
    if (wide_dirty || wide_drawn_width != extra)
        update_wide_strips(extra);
    if (wide_drawn_width != extra)
        return;
    /* Composite after the game texture so its translucent side fade does not darken the already-faded edges
     * a second time. The center is never covered. */
    if (left) {
        SDL_FRect strip = { 0, 0, (float)left, SS_SCREEN_H };
        SDL_RenderTexture(renderer, wide_texture, &strip, &strip);
    }
    SDL_FRect strip = { (float)left, 0, (float)right, SS_SCREEN_H };
    SDL_FRect target = { (float)(left + SS_SCREEN_W), 0, (float)right, SS_SCREEN_H };
    SDL_RenderTexture(renderer, wide_texture, &strip, &target);
}

/* ---- canvas decor (see "canvas") ----
 * What surrounds the game's picture on the canvas, made here in memory once for a look and kept: the composed
 * path uploads it to canvas_texture, the framebuffer writes it to the screen (ss_fb_present_canvas), both only
 * when it changed. It is computed from what the wide view uses beside a picture (wide_picture, wide_edges,
 * wide_light, the side art) plus the picture's top and bottom rows (wide_rows):
 *   always the Soul field (SS_SIDES=0: black), which shows wherever the game's frame is transparent;
 *   a framed scene (menus, title, shops...): black around the console's picture. The code can place art made for
 *     the canvas (key.art, at one art pixel per game pixel, mirrored above and below) but none is approved yet:
 *     the 16:9 side art is not used here. Never scaled, never the picture's edges drawn out. Only the console's 240 x 160 rectangle of the
 *     frame is shown then; the rest of the frame is covered, as the wide view covers it with the strips;
 *   the fade after a field scene: the last field frame darkened, as the wide view keeps the field's sides.
 * Nothing but the shipped art and the game's own pixels is drawn. canvas_rect is the part of the frame shown. */
static uint32_t *canvas_base, *canvas_decor, *canvas_field;    /* canvas_w x canvas_h each */
static int canvas_base_sides = -1, canvas_field_valid, canvas_memory_failed;
static unsigned canvas_decor_id, canvas_field_id;
static struct { int x, y, w, h; } canvas_rect;
struct canvas_key {
    int mode, scene, sides, wide_pro, light, ultrawide;
    unsigned field_id;
    const void *art;
    uint32_t edges[2][SS_SCREEN_H], rows[2][SS_SCREEN_W];
};
static struct canvas_key canvas_key;
enum { CANVAS_PLAIN, CANVAS_NATIVE, CANVAS_SCENE, CANVAS_FADE };

static int canvas_memory(void)
{
    const size_t size = (size_t)canvas_w * (size_t)canvas_h * sizeof(uint32_t);
    if (!canvas_base && !canvas_memory_failed) {
        canvas_base = malloc(size);
        canvas_decor = malloc(size);
        canvas_field = malloc(size);
        if (!canvas_base || !canvas_decor || !canvas_field) {
            free(canvas_base); free(canvas_decor); free(canvas_field);
            canvas_base = canvas_decor = canvas_field = NULL;
            canvas_memory_failed = 1;
            fprintf(stderr, "video: no memory for the canvas decor: black around the picture\n");
        }
    }
    if (canvas_base && canvas_base_sides != sides_field) {
        const size_t count = (size_t)canvas_w * (size_t)canvas_h;
        canvas_base_sides = sides_field;
        if (sides_field && (canvas_w > SS_SCREEN_W || canvas_h > SS_SCREEN_H))
            ss_soul_field_pixels(canvas_base, canvas_w, canvas_h, 0, 0, 0, 0);
        else
            for (size_t i = 0; i < count; i++)
                canvas_base[i] = 0xff000000u;
        canvas_field_valid = 0;
    }
    return canvas_base != NULL;
}

/* A field frame: kept for the fade that may follow it. Only what lies around the console's picture is used (see
 * canvas_build), and it is kept as the game drew it, at its canvas place (0, transparent, where the frame does not
 * reach); the Soul field under it is put in only when a fade is built. A plain copy of a part of the frame: this
 * runs for every field frame. */
static void canvas_keep_field(const uint32_t *frame, int width, int height)
{
    const int x0 = (canvas_w - width) / 2, y0 = (canvas_h - height) / 2;
    const int left = (canvas_w - SS_SCREEN_W) / 2, top = (canvas_h - SS_SCREEN_H) / 2;
    if (!canvas_memory())
        return;
    for (int y = 0; y < canvas_h; y++) {
        uint32_t *row = canvas_field + (size_t)y * (size_t)canvas_w;
        const int inside = y >= top && y < top + SS_SCREEN_H;   /* only the columns beside the picture are used */
        const int fy = y - y0;
        for (int part = 0; part < (inside ? 2 : 1); part++) {
            int from = inside ? (part ? left + SS_SCREEN_W : 0) : 0;
            int to = inside ? (part ? canvas_w : left) : canvas_w;
            int a = from > x0 ? from : x0, b = to < x0 + width ? to : x0 + width;
            if (fy < 0 || fy >= height || a >= b) {
                memset(row + from, 0, (size_t)(to - from) * sizeof *row);
                continue;
            }
            memset(row + from, 0, (size_t)(a - from) * sizeof *row);
            memcpy(row + a, frame + (size_t)fy * (size_t)width + (size_t)(a - x0), (size_t)(b - a) * sizeof *row);
            memset(row + b, 0, (size_t)(to - b) * sizeof *row);
        }
    }
    wide_field_light = wide_center_light(frame + (size_t)((height - SS_SCREEN_H) / 2) * (size_t)width, width, (width - SS_SCREEN_W) / 2);
    wide_field_age = 0;
    canvas_field_valid = 1;
    canvas_field_id++;
}

/* Flat art made for the whole canvas of a scene (PixelBuddy: the approved 16:9 columns kept, only what they do not
 * cover generated): assets/launcher/<scene>-flat.png, canvas_w x canvas_h; only what lies outside the console's
 * picture is used. None approved yet: then the 16:9 art beside the picture and black around it. */
static const SDL_Surface *flat_art(int scene, int width, int height)
{
    static struct { int scene; const char *name; bool loaded; SDL_Surface *surface; } files[] = {
        { SS_PRESENT_WIDE_LANGUAGE, "language-flat.png" }, { SS_PRESENT_WIDE_TITLE, "title-flat.png" },
        { SS_PRESENT_WIDE_MARBLE, "menu-flat.png" }, { SS_PRESENT_WIDE_SHOP, "shop-flat.png" },
        { SS_PRESENT_WIDE_SHOP_INSPECT, "shop-inspect-flat.png" }, { SS_PRESENT_WIDE_SAVE, "save-flat.png" },
        { SS_PRESENT_WIDE_FOREST, "forest-flat.png" },
    };
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
        if (files[i].scene != scene)
            continue;
        if (!files[i].loaded) {
            const char *base = asset_base();
            char relative[64], *path = NULL;
            SDL_Surface *image = NULL;
            files[i].loaded = true;
            SDL_snprintf(relative, sizeof relative, "assets/launcher/%s", files[i].name);
            if (base && SDL_asprintf(&path, "%s%s", base, relative) >= 0) {
                image = SDL_LoadPNG(path);
                SDL_free(path);
            }
            if (!image)
                image = SDL_LoadPNG(relative);
            if (image && image->w == width && image->h == height)
                files[i].surface = SDL_ConvertSurface(image, SDL_PIXELFORMAT_ARGB8888);
            SDL_DestroySurface(image);
        }
        return files[i].surface;
    }
    return NULL;
}

/* Every scene's side art (and its Flat art on a canvas) is read now, before the first picture: decoding a PNG
 * from a handheld's SD card the first time a scene appears held that frame up to a quarter of a second (GA36:
 * 228 ms on entering the forest). The art is a few hundred kilobytes in all. */
static void preload_art(void)
{
    static const int scenes[] = { SS_PRESENT_WIDE_LANGUAGE, SS_PRESENT_WIDE_TITLE, SS_PRESENT_WIDE_MARBLE,
                                  SS_PRESENT_WIDE_SHOP, SS_PRESENT_WIDE_SHOP_INSPECT, SS_PRESENT_WIDE_SAVE,
                                  SS_PRESENT_WIDE_FOREST };
    const uint64_t from = SDL_GetTicksNS();
    for (unsigned i = 0; i < sizeof scenes / sizeof scenes[0]; i++) {
        wide_art(scenes[i], false);
        if (canvas_w)
            flat_art(scenes[i], canvas_w, canvas_h);
    }
    if (canvas_w)
        canvas_memory();
    fprintf(stderr, "video: scene art read in %u ms\n", (unsigned)((SDL_GetTicksNS() - from) / 1000000));
}

/* The seam between the console's picture and what surrounds it on the canvas: CANVAS_SEAM rows and columns next
 * to the picture go from the picture's own edge pixel to what is beyond, as the 16:9 sides do from their edge, so
 * the picture's border does not stand out as a hard step. Nothing of the picture itself is changed. */
enum { CANVAS_SEAM = 6 };
static void canvas_seams(const struct canvas_key *key)
{
    const int left = (canvas_w - SS_SCREEN_W) / 2, top = (canvas_h - SS_SCREEN_H) / 2;
    for (int d = 0; d < CANVAS_SEAM; d++) {
        const unsigned part = (unsigned)(d + 1) * 256 / (CANVAS_SEAM + 1);     /* 0: the edge, 256: beyond */
        if (d < left)
            for (int y = 0; y < SS_SCREEN_H; y++) {
                uint32_t *row = canvas_decor + (size_t)(top + y) * (size_t)canvas_w;
                row[left - 1 - d] = wide_mix(key->edges[0][y], row[left - 1 - d], part);
                row[left + SS_SCREEN_W + d] = wide_mix(key->edges[1][y], row[left + SS_SCREEN_W + d], part);
            }
        if (d < top) {
            uint32_t *above = canvas_decor + (size_t)(top - 1 - d) * (size_t)canvas_w + left;
            uint32_t *below = canvas_decor + (size_t)(top + SS_SCREEN_H + d) * (size_t)canvas_w + left;
            for (int x = 0; x < SS_SCREEN_W; x++) {
                above[x] = wide_mix(key->rows[0][x], above[x], part);
                below[x] = wide_mix(key->rows[1][x], below[x], part);
            }
        }
    }
}

static void canvas_build(const struct canvas_key *key)
{
    const size_t count = (size_t)canvas_w * (size_t)canvas_h;
    const int left = (canvas_w - SS_SCREEN_W) / 2, top = (canvas_h - SS_SCREEN_H) / 2;
    memcpy(canvas_decor, canvas_base, count * sizeof *canvas_decor);
    if (key->mode == CANVAS_PLAIN) {
        /* Flat: a picture without art of its own (the introduction's book and the other sequences, loading
         * screens) is framed by black, its own edges fading into it (canvas_edge_fade); the Soul field's dots
         * around it looked like noise on the handheld. */
        for (size_t i = 0; i < count; i++)
            canvas_decor[i] = 0xff000000u;
    } else if (key->mode == CANVAS_PLAIN && key->light < 256) {
        for (size_t i = 0; i < count; i++)
            canvas_decor[i] = wide_mix(0xff000000u, canvas_base[i], (unsigned)key->light);
    } else if (key->mode == CANVAS_FADE) {
        for (int y = 0; y < canvas_h; y++)
            for (int x = 0; x < canvas_w; x++)
                if (y < top || y >= top + SS_SCREEN_H || x < left || x >= left + SS_SCREEN_W) {
                    size_t at = (size_t)y * (size_t)canvas_w + (size_t)x;
                    canvas_decor[at] = wide_mix(0xff000000u, ss_fb_over(canvas_field[at], canvas_base[at]), (unsigned)key->light);
                }
    } else if (key->mode == CANVAS_SCENE) {
        /* Only real content around the picture: the scene's own side art at one art pixel per game pixel (no
         * scaling, no smearing of the picture's edges), else black. */
        const SDL_Surface *art = key->art;
        const SDL_Surface *flat = flat_art(wide_scene_for_output(key->scene, false), canvas_w, canvas_h);
        const int art_half = art ? art->w / 2 : 0;
        for (size_t i = 0; i < count; i++) {
            int y = (int)(i / (size_t)canvas_w), x = (int)(i % (size_t)canvas_w);
            if (y < top || y >= top + SS_SCREEN_H || x < left || x >= left + SS_SCREEN_W)
                canvas_decor[i] = flat ? wide_mix(0xff000000u, ((const uint32_t *)((const uint8_t *)flat->pixels + y * flat->pitch))[x],
                                                  (unsigned)key->light)
                                       : 0xff000000u;
        }
        if (!flat && !art) {
            /* No art: a picture whose border is one colour (a logo on white) goes on in that colour, which is
             * what is beyond its border, not a stretched picture; any other stays framed by black. */
            uint32_t one = key->edges[0][0] & 0xffffffu;
            int uniform = 1;
            for (int y = 0; uniform && y < SS_SCREEN_H; y++)
                uniform = (key->edges[0][y] & 0xffffffu) == one && (key->edges[1][y] & 0xffffffu) == one;
            for (int x = 0; uniform && x < SS_SCREEN_W; x++)
                uniform = (key->rows[0][x] & 0xffffffu) == one && (key->rows[1][x] & 0xffffffu) == one;
            if (uniform) {
                for (size_t i = 0; i < count; i++) {
                    int y = (int)(i / (size_t)canvas_w), x = (int)(i % (size_t)canvas_w);
                    if (y < top || y >= top + SS_SCREEN_H || x < left || x >= left + SS_SCREEN_W)
                        canvas_decor[i] = 0xff000000u | one;
                }
                return;
            }
        }
        if (flat)
            art = NULL;                 /* the Flat art has the 16:9 columns in it already */
        for (int y = 0; art && y < SS_SCREEN_H; y++) {
            const uint32_t *art_row = (const uint32_t *)((const uint8_t *)art->pixels + y * art->pitch);
            uint32_t *out = canvas_decor + (size_t)(top + y) * (size_t)canvas_w;
            for (int d = 0; d < left && d < art_half; d++) {
                out[left - 1 - d] = wide_mix(0xff000000u, art_row[art_half - 1 - d], (unsigned)key->light);
                if (left + SS_SCREEN_W + d < canvas_w)
                    out[left + SS_SCREEN_W + d] = wide_mix(0xff000000u, art_row[art_half + d], (unsigned)key->light);
            }
        }
        canvas_seams(key);
    }
}

/* The decor for a `width` x `height` frame (centred on the canvas) and the part of it shown, after
 * take_wide_picture. Cheap when nothing changed: the decor is only made again for a different look. */
static void canvas_decor_update(int width, int height)
{
    const int left = (canvas_w - SS_SCREEN_W) / 2, top = (canvas_h - SS_SCREEN_H) / 2;
    const int x0 = (canvas_w - width) / 2, y0 = (canvas_h - height) / 2;
    struct canvas_key key;
    canvas_rect.x = x0 < 0 ? 0 : x0;
    canvas_rect.y = y0 < 0 ? 0 : y0;
    canvas_rect.w = (width < canvas_w ? width : canvas_w);
    canvas_rect.h = (height < canvas_h ? height : canvas_h);
    if (!canvas_memory())
        return;
    memset(&key, 0, sizeof key);
    key.sides = sides_field;
    key.wide_pro = option_wide_pro;
    key.light = sides_field ? (int)wide_plain_light : 256;     /* CANVAS_PLAIN: the Soul field's light */
    if (width > SS_SCREEN_W && wide_native_menu && (!option_wide_pro || !sides_field)) {
        key.mode = CANVAS_NATIVE;
    } else if (width > SS_SCREEN_W && option_wide_pro && sides_field && wide_picture && !wide_native_menu) {
        if (wide_picture == SS_PRESENT_WIDE_TRANSITION && canvas_field_valid && wide_field_age <= WIDE_FIELD_HOLD && wide_field_light) {
            unsigned light = wide_transition_light * 256 / wide_field_light;
            key.mode = CANVAS_FADE;
            key.light = light > 256 ? 256 : (int)light;
            key.field_id = canvas_field_id;
        } else {
            key.mode = CANVAS_SCENE;
            key.scene = wide_picture;
            key.light = (int)wide_light;
            key.ultrawide = wide_ultrawide;
            /* Beside the picture: the scene's approved 16:9 art (22 columns a side) at one art pixel per game pixel,
             * the columns the wide view shows next to it; the rest of the canvas black. A scene with Flat art made for
             * the whole canvas (flat_art) shows that instead. */
            key.art = wide_art(wide_scene_for_output(wide_picture, false), false);
            memcpy(key.edges, wide_edges, sizeof key.edges);
            memcpy(key.rows, wide_rows, sizeof key.rows);
        }
    }
    if (key.mode != CANVAS_PLAIN && height >= SS_SCREEN_H) {
        canvas_rect.x = left;
        canvas_rect.y = top;
        canvas_rect.w = SS_SCREEN_W;
        canvas_rect.h = SS_SCREEN_H;
        if (key.mode == CANVAS_SCENE && height > SS_SCREEN_H && y0 <= 0 && x0 <= 0 &&
            (key.scene == SS_PRESENT_WIDE_SHOP || key.scene == SS_PRESENT_WIDE_SHOP_INSPECT || key.scene == SS_PRESENT_WIDE_INSPECT)) {
            /* a shop's status display is at the top edge of a tall frame and its message window at the bottom one
             * (core/ppu.c menu_hud, find_shop_message; on the canvas an item's details in a shop come here as
             * SS_PRESENT_WIDE_INSPECT, wide_scene_for_output): the whole frame is shown, transparent but for the
             * console's picture, the display and the window */
            canvas_rect.x = 0;
            canvas_rect.y = 0;
            canvas_rect.w = canvas_w;
            canvas_rect.h = canvas_h;
        }
        if (key.mode == CANVAS_NATIVE && wide_native_menu && height > SS_SCREEN_H && y0 <= 0 && x0 <= 0) {
            /* Objects and Status on a tall frame: their marble covers it and their status display is at its top
             * edge (core/ppu.c menu_hud): all of it is shown */
            canvas_rect.x = 0;
            canvas_rect.y = 0;
            canvas_rect.w = canvas_w;
            canvas_rect.h = canvas_h;
        }
    }
    if (canvas_decor_id && !memcmp(&key, &canvas_key, sizeof key))
        return;
    canvas_key = key;
    canvas_build(&key);
    if (!++canvas_decor_id)
        canvas_decor_id = 1;
}

/* A console-sized picture without art around it (CANVAS_PLAIN on the canvas): a copy whose outer CANVAS_FADE
 * pixels fade into the black around it, as a film's frame does into a dark room; NULL when the picture is not
 * one of those (it is then shown as it is). Only the copy changes, never the game's picture. */
static void apply_gba_colors(const uint32_t *src, uint32_t *dst, int count)
{
    static uint32_t lut[32768];
    static int ready;
    if (!ready) {
        ready = 1;
        for (int r = 0; r < 32; r++) {
            double rl = pow((double)r / 31.0, 2.7);
            for (int g = 0; g < 32; g++) {
                double gl = pow((double)g / 31.0, 2.7);
                for (int b = 0; b < 32; b++) {
                    double bl = pow((double)b / 31.0, 2.7);
                    double ro = 0.82 * rl + 0.12 * gl + 0.06 * bl;
                    double go = 0.04 * rl + 0.72 * gl + 0.24 * bl;
                    double bo = 0.14 * rl + 0.12 * gl + 0.74 * bl;
                    int rr = (int)(pow(ro > 1.0 ? 1.0 : ro, 1.0 / 2.2) * 255.0 + 0.5);
                    int gg = (int)(pow(go > 1.0 ? 1.0 : go, 1.0 / 2.2) * 255.0 + 0.5);
                    int bb = (int)(pow(bo > 1.0 ? 1.0 : bo, 1.0 / 2.2) * 255.0 + 0.5);
                    lut[(r << 10) | (g << 5) | b] = ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | (uint32_t)bb;
                }
            }
        }
    }
    for (int i = 0; i < count; i++) {
        uint32_t c = src[i];
        uint32_t key = (((c >> 19) & 31) << 10) | (((c >> 11) & 31) << 5) | ((c >> 3) & 31);
        dst[i] = (c & 0xFF000000u) | lut[key];
    }
}

static void run_scale2x(const uint32_t *src, int w, int h)
{
    static uint32_t scaled[SS_MAX_VIEW_W * 2 * SS_SCREEN_H * 2];
    SDL_Rect rect = { 0, 0, w * 2, h * 2 };
    if (!scale2x_texture || w <= 0 || h <= 0 || w > SS_MAX_VIEW_W || h > SS_SCREEN_H)
        return;
    for (int y = 0; y < h; y++) {
        const uint32_t *row_u = src + (size_t)(y > 0 ? y - 1 : 0) * (size_t)w;
        const uint32_t *row_m = src + (size_t)y * (size_t)w;
        const uint32_t *row_d = src + (size_t)(y + 1 < h ? y + 1 : h - 1) * (size_t)w;
        uint32_t *out0 = scaled + (size_t)(y * 2) * (size_t)(w * 2);
        uint32_t *out1 = out0 + (size_t)(w * 2);
        for (int x = 0; x < w; x++) {
            uint32_t p = row_m[x];
            uint32_t a = row_u[x], d = row_d[x];
            uint32_t c = row_m[x > 0 ? x - 1 : 0];
            uint32_t b = row_m[x + 1 < w ? x + 1 : w - 1];
            out0[x * 2]     = (c == a && c != d && a != b) ? a : p;
            out0[x * 2 + 1] = (a == b && a != c && b != d) ? b : p;
            out1[x * 2]     = (d == c && d != b && c != a) ? c : p;
            out1[x * 2 + 1] = (b == d && b != a && d != c) ? d : p;
        }
    }
    SDL_UpdateTexture(scale2x_texture, &rect, scaled, w * 2 * 4);
    scale2x_ready = 1;
}

static SDL_Texture *ensure_shader_pattern(int preset)
{
    uint32_t pixels[16];
    SDL_BlendMode mul_keep_alpha;
    int size = preset == SHADER_LCD_RGB ? 3 : 4;
    int x, y;
    if (shader_patterns[preset])
        return shader_patterns[preset];
    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            uint8_t r = 255, g = 255, b = 255;
            if (preset == SHADER_LCD) {
                uint8_t shade = (x == 3 && y == 3) ? 140 : (x == 3 || y == 3) ? 185 : 255;
                r = g = b = shade;
            } else if (preset == SHADER_LCD_RGB) {
                r = (x == 0) ? 255 : 175;
                g = (x == 1) ? 255 : 175;
                b = (x == 2) ? 255 : 175;
                if (y == 2) {
                    r = (uint8_t)(r * 190 / 255);
                    g = (uint8_t)(g * 190 / 255);
                    b = (uint8_t)(b * 190 / 255);
                }
            } else if (preset == SHADER_SCANLINES) {
                uint8_t shade = y >= 2 ? 155 : 255;
                r = g = b = shade;
            } else if (preset == SHADER_CRT) {
                uint8_t shade = (y == 3) ? 125 : (y == 2) ? 185 : 255;
                if (x == 3) shade = (uint8_t)(shade * 225 / 255);
                r = g = b = shade;
            }
            pixels[y * size + x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
        }
    }
    shader_patterns[preset] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, size, size);
    if (!shader_patterns[preset])
        return NULL;
    SDL_UpdateTexture(shader_patterns[preset], NULL, pixels, size * 4);
    SDL_SetTextureScaleMode(shader_patterns[preset], SDL_SCALEMODE_NEAREST);
    mul_keep_alpha = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_DST_COLOR, SDL_BLENDFACTOR_ZERO, SDL_BLENDOPERATION_ADD,
                                                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
    SDL_SetTextureBlendMode(shader_patterns[preset], mul_keep_alpha);
    return shader_patterns[preset];
}

static void draw_game_texture(const SDL_FRect *source, const SDL_FRect *dst)
{
    int scale = option_shader == SHADER_LCD_RGB ? 3 : 4;
    int tw, th;
    SDL_Texture *prev_target;
    SDL_Texture *src_tex = texture;
    SDL_FRect src_rect = *source;
#ifdef SS_FB_HOST
    if (fb_on) {                        /* the same picture as the direct path's (menu, notices) */
        SDL_RenderTexture(renderer, texture, source, dst);
        return;
    }
#endif
    if (option_shader == SHADER_OFF) {
        SDL_RenderTexture(renderer, texture, source, dst);
        return;
    }
    if (option_shader == SHADER_SCALE2X && scale2x_texture && scale2x_ready) {
        src_tex = scale2x_texture;
        src_rect = (SDL_FRect){ source->x * 2.0f, source->y * 2.0f, source->w * 2.0f, source->h * 2.0f };
    }
    tw = (int)source->w * scale;
    th = (int)source->h * scale;
    if (tw <= 0 || th <= 0) {
        SDL_RenderTexture(renderer, texture, source, dst);
        return;
    }
    if (!fx_texture || fx_w != tw || fx_h != th) {
        if (fx_texture)
            SDL_DestroyTexture(fx_texture);
        fx_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, tw, th);
        if (!fx_texture) {
            fx_w = fx_h = 0;
            SDL_RenderTexture(renderer, texture, source, dst);
            return;
        }
        fx_w = tw;
        fx_h = th;
        SDL_SetTextureScaleMode(fx_texture, SDL_SCALEMODE_LINEAR);
        SDL_SetTextureBlendMode(fx_texture, SDL_BLENDMODE_BLEND);
    }
    prev_target = SDL_GetRenderTarget(renderer);
    if (!SDL_SetRenderTarget(renderer, fx_texture)) {
        SDL_RenderTexture(renderer, texture, source, dst);
        return;
    }
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);
    SDL_SetTextureBlendMode(src_tex, SDL_BLENDMODE_NONE);
    SDL_RenderTexture(renderer, src_tex, &src_rect, NULL);
    SDL_SetTextureBlendMode(src_tex, SDL_BLENDMODE_BLEND);
    if (option_shader >= SHADER_LCD && option_shader <= SHADER_CRT) {
        SDL_Texture *pat = ensure_shader_pattern(option_shader);
        if (pat)
            SDL_RenderTextureTiled(renderer, pat, NULL, 1.0f, NULL);
    }
    SDL_SetRenderTarget(renderer, prev_target);
    SDL_RenderTexture(renderer, fx_texture, NULL, dst);
}

enum { CANVAS_FADE_EDGE = 8 };
static const uint32_t *canvas_frame;    /* the frame being shown (ss_plat_present), for the renderer's copy */
static const uint32_t *canvas_edge_fade(const uint32_t *pixels, int stride, int w, int h)
{
    static uint32_t copy[SS_SCREEN_W * SS_SCREEN_H];
    static unsigned ramp[CANVAS_FADE_EDGE];
    if (canvas_key.mode != CANVAS_PLAIN || w > SS_SCREEN_W || h > SS_SCREEN_H || w < 2 * CANVAS_FADE_EDGE
        || h < 2 * CANVAS_FADE_EDGE)
        return NULL;
    if (!ramp[CANVAS_FADE_EDGE - 1])
        for (int d = 0; d < CANVAS_FADE_EDGE; d++) {
            double t = (d + 1.0) / (CANVAS_FADE_EDGE + 1.0);
            ramp[d] = (unsigned)(t * t * (3.0 - 2.0 * t) * 256.0 + 0.5);   /* smooth step: no visible band */
        }
    for (int y = 0; y < h; y++) {
        const uint32_t *in = pixels + (size_t)y * (size_t)stride;
        uint32_t *out = copy + (size_t)y * (size_t)w;
        int dy = y < h - 1 - y ? y : h - 1 - y;
        unsigned fy = dy < CANVAS_FADE_EDGE ? ramp[dy] : 256;
        for (int x = 0; x < w; x++) {
            int dx = x < w - 1 - x ? x : w - 1 - x;
            unsigned f = fy * (dx < CANVAS_FADE_EDGE ? ramp[dx] : 256) >> 8;
            out[x] = f >= 256 ? in[x] : wide_mix(0xff000000u, ss_fb_over(in[x], 0xff000000u), f);
        }
    }
    return copy;
}

/* The canvas through the renderer: the decor, the shown part of the frame, and what goes over them. */
static void show_canvas(int width, int height)
{
    const int x0 = (canvas_w - width) / 2, y0 = (canvas_h - height) / 2;
    SDL_FRect source, target, inside = { (float)x0, (float)y0, (float)width, (float)height };
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    canvas_decor_update(width, height);
    if (canvas_decor) {
        if (!canvas_texture) {
            canvas_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, canvas_w, canvas_h);
            if (canvas_texture) {
                SDL_SetTextureScaleMode(canvas_texture, SDL_SCALEMODE_NEAREST);
                SDL_SetTextureBlendMode(canvas_texture, SDL_BLENDMODE_NONE);
            }
            canvas_texture_id = 0;
        }
        if (canvas_texture && canvas_texture_id != canvas_decor_id && SDL_UpdateTexture(canvas_texture, NULL, canvas_decor, canvas_w * 4))
            canvas_texture_id = canvas_decor_id;
        if (canvas_texture && canvas_texture_id == canvas_decor_id)
            SDL_RenderTexture(renderer, canvas_texture, NULL, NULL);
    }
    source = (SDL_FRect){ (float)(canvas_rect.x - x0), (float)(canvas_rect.y - y0), (float)canvas_rect.w, (float)canvas_rect.h };
    target = (SDL_FRect){ (float)canvas_rect.x, (float)canvas_rect.y, (float)canvas_rect.w, (float)canvas_rect.h };
    {
        const uint32_t *faded = !canvas_frame ? NULL
            : canvas_edge_fade(canvas_frame + (size_t)(canvas_rect.y - y0) * (size_t)width + (size_t)(canvas_rect.x - x0),
                               width, canvas_rect.w, canvas_rect.h);
        if (faded) {
            SDL_Rect part = { (int)source.x, (int)source.y, canvas_rect.w, canvas_rect.h };
            SDL_UpdateTexture(texture, &part, faded, canvas_rect.w * 4);
        }
    }
    draw_game_texture(&source, &target);
    draw_hud(&inside, canvas_w, canvas_h);
    {
        int top = draw_overlay(canvas_w, canvas_h, 0, 0, canvas_w);
        if (!notice_apart)
            draw_notice(0, top, canvas_w);
    }
}

/* Draw the frame in the texture (`width` columns, `height` rows), what goes over it, and the menu. Returns the
 * buttons the touch controls hold. The picture shown is `width` wide except right after the mode changed and
 * while a game waits behind the menu, when the frame at hand has the width of the mode before: its middle is shown
 * then, or all of it in the middle. */
static uint16_t show_picture(int width, int height)
{
    if (canvas_w && !classic) {
        uint16_t held;
        if (canvas_w != logical_w || canvas_h != logical_h) {
            SDL_SetRenderLogicalPresentation(renderer, canvas_w, canvas_h, SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
            logical_w = canvas_w;
            logical_h = canvas_h;
        }
        show_canvas(width, height);
        held = touch_buttons(canvas_w, canvas_h);
        if (menu_open)
            draw_menu();
        return held;
    }
    int view = classic ? SS_SCREEN_W : menu_open ? (view_forced ? view_forced : ss_plat_view_width()) : width;
    int shown = width < view ? width : view, w = classic ? view + 2 * border : view, h = classic ? SS_SCREEN_H + 2 * border : SS_SCREEN_H;
    if (wide_native_menu && (!option_wide_pro || !sides_field))
        shown = SS_SCREEN_W;
    SDL_FRect source = { (float)((width - shown) / 2), 0, (float)shown, SS_SCREEN_H };
    SDL_FRect inside = { (float)((classic ? border : 0) + (view - shown) / 2), (float)(classic ? border : 0), (float)shown, SS_SCREEN_H };
    uint16_t held;

    if (w != logical_w || h != logical_h) {
        SDL_SetRenderLogicalPresentation(renderer, w, h, SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
        logical_w = w;
        logical_h = h;
    }
    if (classic) {
        draw_border();
        draw_game_texture(&source, &inside);
        draw_notice(border, border + draw_overlay(w, h, border, border, view), view);
    } else {
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        /* Enhanced mode: where the picture has nothing to show (beside a menu, past the edge of a map) the
         * renderer leaves the pixels transparent and the port's field shows through. SS_SIDES=0 keeps black. */
        if (view > SS_SCREEN_W && sides_field)
            draw_field(view, SS_SCREEN_H, 0, 0, 0, 0);
        draw_game_texture(&source, &inside);
        draw_wide_strips(view);
        draw_hud(&inside, view, SS_SCREEN_H);
        draw_notice(0, draw_overlay(w, h, 0, 0, view), view);
    }
    held = touch_buttons(w, SS_SCREEN_H);
    if (menu_open)
        draw_menu();
    return held;
}

/* ---- quality of life, experimental: the L and R bars step backwards (core/qol.c) ----
 * Two buttons the console does not have, reported above its ten: the left trigger (LT, L2) moves the L bar one
 * slot backwards and the right trigger (RT, R2) the R bar. On the keyboard they are D and F, or the two SDL
 * scancodes of SS_KEYS_QOL ("7,9"). Only reported while the option is on: SS_QOL_BARS=1 at the start, and
 * ss_qol_set_bars while the game runs. */
static int qol_bars = -1;

int ss_qol_bars(void)
{
    if (qol_bars < 0) {
        const char *text = setting_text(SET_BARS);      /* SS_QOL_BARS, else qol_bars of the settings file */
        qol_bars = text && text[0] == '1';
    }
    return qol_bars;
}

void ss_qol_set_bars(int on)
{
    qol_bars = on != 0;
}

static uint16_t qol_buttons(const bool *state)
{
    static int scancode[2] = { SDL_SCANCODE_D, SDL_SCANCODE_F }, read, pulled[2];
    static const SDL_GamepadAxis trigger[2] = { SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER };
    uint16_t held = 0;
    int i;
    if (!read) {
        const char *text = getenv("SS_KEYS_QOL");
        for (i = 0; text && *text && i < 2; i++) {
            char *end;
            long value = strtol(text, &end, 10);
            if (end == text)
                break;
            if (value >= 1 && value < SDL_SCANCODE_COUNT)
                scancode[i] = (int)value;
            text = *end == ',' ? end + 1 : end;
        }
        read = 1;
    }
    if (!ss_qol_bars())
        return 0;
    for (i = 0; i < 2; i++) {
        if (gamepad && !pad_uses_gamecube) {      /* GameCube triggers belong to GBA L/R; keyboard shortcuts remain. */
            int value = SDL_GetGamepadAxis(gamepad, trigger[i]);
            pulled[i] = value > 16000 || (pulled[i] && value > 8000);
        } else
            pulled[i] = 0;
        if (state[scancode[i]] || pulled[i])
            held |= (uint16_t)(SS_KEY_L_BACK << i);
    }
    return held;
}

#ifdef SS_FB_HOST
/* ---- framebuffer ----
 * When nothing goes over the game's picture (no menu, fade, notice, scaled status display, touch buttons, side art
 * or classic border) it goes to the framebuffer directly at the largest whole scale, centred, as the renderer's
 * whole-number logical presentation would place it; transparent pixels show the Soul field or black, as there.
 * Otherwise the software renderer composes the frame in fb_surface and that goes to the framebuffer. */
static uint16_t show_picture(int width, int height);

/* On the canvas a notice and the enlarged status display are over the top rows only: the renderer composes those
 * rows, as it would the whole frame, and they are written over the picture of the direct path. 0: not possible.
 * `notice`: with the notice; it is left out when it goes over the picture by itself (notice_patches). */
static int fb_compose_band(const uint32_t *pixels, int width, int height, int notice)
{
    const int scale_x = ss_fb_width() / canvas_w, scale_y = ss_fb_height() / canvas_h;
    const int scale = scale_x < scale_y ? scale_x : scale_y, above = (ss_fb_height() - canvas_h * scale) / 2;
    SDL_Rect frame = { 0, 0, width, height }, clip = { 0, 0, canvas_w, 0 };
    if (scale < 1 || canvas_w != logical_w || canvas_h != logical_h || texture_remade)
        return 0;
    if (notice)
        clip.h = notice_box_rows() + 4;         /* the panel, two rows down, and its shadow (draw_notice) */
    if (hud_have) {
        int bottom = (canvas_h - height) / 2 + (SS_HUD_ROWS * hud_scale(canvas_w, scale) + scale - 1) / scale;
        if (bottom > clip.h)
            clip.h = bottom;
    }
    if (clip.h <= 0 || clip.h > canvas_h)
        return 0;
    if (fb_stale)
        SDL_UpdateTexture(texture, &frame, pixels, width * 4);
    fb_stale = 0;
    SDL_SetRenderClipRect(renderer, &clip);
    notice_apart = !notice;
    show_picture(width, height);
    notice_apart = 0;
    SDL_SetRenderClipRect(renderer, NULL);
    SDL_FlushRenderer(renderer);
    ss_fb_band(fb_surface->pixels, fb_surface->pitch, above + clip.h * scale);
    return 1;
}

static int fb_direct(const uint32_t *pixels, int width, int height)
{
    static uint32_t *field;
    static int field_width, touch = -1;
    const uint32_t *under = NULL;
    if (touch < 0)
        touch = getenv("SS_TOUCH") && atoi(getenv("SS_TOUCH")) != 0;
    if (classic || menu_open || overlay_darkness || overlay_text[0] || touch)
        return 0;
    /* the status display's layer on its way in or out: the renderer's path settles it (draw_hud) */
    if ((option_hud || hud_asked || hud_have) && !(option_hud && hud_asked && hud_have))
        return 0;
    if ((notice_count || hud_have) && !canvas_w)
        return 0;
    if (canvas_w) {
        /* the canvas: its decor is written to the screen only when it changes, the frame's shown part every time */
        const int x0 = (canvas_w - width) / 2, y0 = (canvas_h - height) / 2;
        canvas_decor_update(width, height);
        if (!canvas_decor)
            return 0;
        if (notice_count || hud_have) {
            struct ss_fb_patch patch[2];
            int patches = notice_count ? notice_patches(patch) : 0;
            if ((hud_have || !patches) && !fb_compose_band(pixels, width, height, notice_count && !patches))
                return 0;
            for (int i = 0; i < patches; i++)
                ss_fb_patch(&patch[i]);
            if (patches)
                notice_next(notice_sheet.layout.frames);
        }
        {
            const uint32_t *shown = pixels + (size_t)(canvas_rect.y - y0) * (size_t)width + (size_t)(canvas_rect.x - x0);
            const uint32_t *faded = canvas_edge_fade(shown, width, canvas_rect.w, canvas_rect.h);
            return ss_fb_present_canvas(canvas_decor, canvas_w, canvas_h, canvas_decor_id, faded ? faded : shown,
                                        faded ? canvas_rect.w : width, canvas_rect.x, canvas_rect.y, canvas_rect.w, canvas_rect.h);
        }
    }
    if (width > SS_SCREEN_W && wide_native_menu && (!option_wide_pro || !sides_field))
        return 0;                       /* only the middle is shown then */
    if (width > SS_SCREEN_W && option_wide_pro && sides_field && wide_picture && !wide_native_menu)
        return 0;                       /* side art */
    if (width > SS_SCREEN_W && sides_field) {
        if (field_width != width) {
            free(field);
            field = malloc((size_t)width * SS_SCREEN_H * 4);
            field_width = field ? width : 0;
            if (field)
                ss_soul_field_pixels(field, width, SS_SCREEN_H, 0, 0, 0, 0);
        }
        if (!field)
            return 0;
        under = field;
    }
    return ss_fb_present_picture(pixels, width, width, under);
}

/* The composed frame (the renderer's surface) to the framebuffer. */
static void fb_composed(void)
{
    SDL_FlushRenderer(renderer);
    if (SDL_MUSTLOCK(fb_surface))
        SDL_LockSurface(fb_surface);
    ss_fb_present_full(fb_surface->pixels, fb_surface->pitch, fb_surface->w, fb_surface->h);
    if (SDL_MUSTLOCK(fb_surface))
        SDL_UnlockSurface(fb_surface);
}
#endif

/* Show one `width` x 160 ARGB frame, wait until the next 1/59.7275 s, and return the buttons held (bit order above).
 * `width` carries more than the width (runtime.h): the status display's layer, the wide view's scene and the
 * game's language in bits 16..23, and in canvas mode the frame's height in bits 24..31 (0: 160), see "canvas".
 * It is read as unsigned: a height of 128 or more sets the sign bit. */
uint16_t ss_plat_present(const uint32_t *pixels, int packed)
{
    const unsigned bits = (unsigned)packed;
    int width = (int)(bits & 0xFFFFu), height = bits >> 24 ? (int)(bits >> 24) : SS_SCREEN_H;
    SDL_Rect update = { 0, 0, width, SS_SCREEN_H };
    uint16_t held = 0;
    uint64_t now, part_from = 0, part_to;
    uint32_t *part = stat_part_us[PART_UPLOAD] ? stat_part_us[PART_UPLOAD] + stat_part_count % STAT_SLOTS : NULL;
    SDL_Event event;
    static int frameskip = -1, test_slow_ms;
    int waiting, late, hud = (int)(bits & SS_PRESENT_HUD), frontend = (int)(bits & SS_PRESENT_WIDE_MASK);

    display_language = ss_game_language_from_id((bits & SS_PRESENT_LANG_MASK) >> SS_PRESENT_LANG_SHIFT);
    if (!canvas_w || height < SS_SCREEN_H || height > CANVAS_MAX_H)
        height = SS_SCREEN_H;           /* the texture has 160 rows without a canvas */
    if (width > SS_MAX_VIEW_W)
        width = SS_MAX_VIEW_W;
    update.w = width;
    update.h = height;
    canvas_frame = pixels;
    if (!window)
        return 0;
    if (frameskip < 0) {
        /* SS_FRAMESKIP=0: never leave a picture out. SS_TEST_SLOW=ms: every picture takes that much longer, as on
         * a machine too slow for the game (tests). */
        frameskip = !(getenv("SS_FRAMESKIP") && getenv("SS_FRAMESKIP")[0] == '0');
        test_slow_ms = getenv("SS_TEST_SLOW") ? atoi(getenv("SS_TEST_SLOW")) : 0;
    }
    game_frames++;
    stat_game_frames++;
    if (!stat_game_first_ns)
        stat_game_first_ns = SDL_GetTicksNS();
    if (!width) {
        /* a frame without a picture (see runtime.h): everything of a frame but the picture and the wait */
        leave_if_asked();
        while (SDL_PollEvent(&event))
            handle_event(&event);
        test_keys();
        held = read_buttons();
        next_frame_ns += 16742706;
        ideal_ns += 16742706;
        now = SDL_GetTicksNS();
        stat_game_last_ns = now;
        stat_left_out++;
        if (ideal_ns > now) {           /* caught up, with time to spare: the rest of this frame's time is waited out */
            SDL_DelayPrecise(ideal_ns - now);
            now = ideal_ns;
        }
        after_left_out = 1;             /* the picture that follows is late already: it waits for nothing */
        late =now - ideal_ns > 16742706 && !menu_open && !overlay_skipping;
        if (menu_open) {
            held = 0;
        } else {
            menu_swallow &= held;
            held &= (uint16_t)~menu_swallow;
        }
        return (uint16_t)(held | (late ? SS_PRESENT_LATE : 0));
    }
    if (test_slow_ms)
        SDL_DelayPrecise((uint64_t)test_slow_ms * 1000000u);
    if (part)
        part_from = SDL_GetTicksNS();
#ifdef SS_FB_HOST
    if (fb_on) {
        fb_stale = 1;                   /* uploaded only if the frame is composed */
        if (option_gba_color) {
            static uint32_t *colored;
            static size_t room;
            size_t need = (size_t)width * (size_t)(height + (hud ? SS_HUD_ROWS : 0));
            if (need > room) {
                free(colored);
                colored = malloc(need * 4);
                room = colored ? need : 0;
            }
            if (colored) {
                apply_gba_colors(pixels, colored, width * height);
                if (hud)                /* its own colours are made below: the layer goes along as it came */
                    memcpy(colored + (size_t)width * (size_t)height, pixels + (size_t)width * (size_t)height,
                           (size_t)SS_SCREEN_W * SS_HUD_ROWS * 4);
                pixels = canvas_frame = colored;
            }
        }
    } else
#endif
    {
        static uint32_t color_buf[SS_MAX_VIEW_W * SS_SCREEN_H];
        const uint32_t *shown = pixels;
        if (option_gba_color && width <= SS_MAX_VIEW_W && height <= SS_SCREEN_H) {
            apply_gba_colors(pixels, color_buf, width * height);
            shown = color_buf;
        }
        SDL_UpdateTexture(texture, &update, shown, width * 4);
        if (option_shader == SHADER_SCALE2X)
            run_scale2x(shown, width, height);
    }
    take_wide_picture(pixels, width, height, frontend);
    hud_have = hud != 0;
    if (hud) {
        static uint32_t hud_color_buf[SS_SCREEN_W * SS_HUD_ROWS];
        const uint32_t *hud_src = pixels + (size_t)width * (size_t)height;
        if (option_gba_color) {
            apply_gba_colors(hud_src, hud_color_buf, SS_SCREEN_W * SS_HUD_ROWS);
            hud_src = hud_color_buf;
        }
        if (!hud_texture || !SDL_UpdateTexture(hud_texture, NULL, hud_src, SS_SCREEN_W * 4)) {
            hud_have = 0;                   /* the status display's layer follows the picture (runtime.h) */
            if (!hud_failed)
                fprintf(stderr, "video: the status display's layer could not be drawn (%s); the option is off for this run\n", SDL_GetError());
            hud_failed = 1;
        }
    }
    if (part) {
        part_to = SDL_GetTicksNS();
        *part = (uint32_t)((part_to - part_from) / 1000);
    }
    do {                                /* once, or for as long as a game alone waits behind the menu */
        leave_if_asked();
        while (SDL_PollEvent(&event))
            handle_event(&event);
        pictures++;
        test_keys();
        held = 0;
        if (classic < 0)
            read_mode();
        menu_online = menu_open && ss_net_active();
        if (part)
            part_from = SDL_GetTicksNS();
        if (texture_remade) {           /* the device was reset: the new textures have not seen this frame */
            SDL_UpdateTexture(texture, &update, pixels, width * 4);
            if (hud && hud_texture)
                SDL_UpdateTexture(hud_texture, NULL, pixels + (size_t)width * (size_t)height, SS_SCREEN_W * 4);
        }
#ifdef SS_FB_HOST
        int fb_shown = 0;
        if (fb_on && fb_direct(pixels, width, height)) {
            fb_shown = 1;
        } else {
            if (fb_on && fb_stale && !texture_remade)
                SDL_UpdateTexture(texture, &update, pixels, width * 4);
            fb_stale = 0;
            held |= show_picture(width, height);
        }
#else
        held |= show_picture(width, height);
#endif
        texture_remade = 0;
        if (part) {
            part_to = SDL_GetTicksNS();
            stat_part_us[PART_DRAW][stat_part_count % STAT_SLOTS] = (uint32_t)((part_to - part_from) / 1000);
        }
        {
            /* SS_WINDOW_SHOT=N: save what the window shows at presented frame N in ss_window.bmp. More numbers
             * after commas save further pictures of the same run, each in ss_window_N.bmp. */
            static const char *shots;
            static int looked;
            const char *cursor;
            char name[40], *end;
            if (!looked) {
                looked = 1;
                shots = getenv("SS_WINDOW_SHOT");
            }
            for (cursor = shots; cursor && *cursor; cursor = *end == ',' ? end + 1 : NULL) {
                long shot_at = strtol(cursor, &end, 10);
                if (shot_at && pictures == shot_at) {
                    SDL_Surface *surface = SDL_RenderReadPixels(renderer, NULL);
                    SDL_snprintf(name, sizeof name, cursor == shots ? "ss_window.bmp" : "ss_window_%ld.bmp", shot_at);
                    if (surface) {
                        SDL_SaveBMP(surface, name);
                        SDL_DestroySurface(surface);
                    }
                }
                if (end == cursor)
                    break;
            }
        }
        if (part)
            part_from = SDL_GetTicksNS();
#ifdef SS_FB_HOST
        if (fb_on) {
            if (!fb_shown)
                fb_composed();
        } else
#endif
        SDL_RenderPresent(renderer);
        if (part) {
            part_to = SDL_GetTicksNS();
            stat_part_us[PART_PRESENT][stat_part_count % STAT_SLOTS] = (uint32_t)((part_to - part_from) / 1000);
            if (stat_first_frame_ms < 0)
                stat_first_frame_ms = process_age_ms();
        }

        /* the console refreshes at 59.7275 Hz; game speed must not depend on the monitor */
        next_frame_ns += 16742706;
        now = SDL_GetTicksNS();
        if (after_left_out) {
            next_frame_ns = now;                        /* frames went by without a picture to make up time */
            after_left_out = 0;
        } else if (display_paced && !overlay_skipping && now + 2500000 >= next_frame_ns) {
            next_frame_ns = now;                        /* the display's refresh already spaced this frame */
            unpaced = 0;
        } else if (next_frame_ns > now) {
            /* (also when the display was to pace the game and the present call came back well before a frame's
             * time: a minimised or covered window, a driver told to ignore synchronisation, a display that is
             * faster than it said. The game's own clock keeps its speed then, instead of running as fast as
             * pictures can be shown. After half a second of that the display is no longer taken as the pace:
             * the sound goes back to its own speed too. It is decided again when the window comes back or the
             * display changes, see handle_event.) */
            if (display_paced && unpaced < 64)
                pace_early_us[unpaced] = (int)((next_frame_ns - now) / 1000);
            if (display_paced && ++unpaced == 30) {
                display_paced = 0;
#ifdef SS_FB_HOST
                ss_fb_vsync(0);         /* (its waits would add to the clock's: one or the other) */
#endif
                audio_ratio = 1.0f;
                audio_trim = 0;
                if (audio)
                    SDL_SetAudioStreamFrequencyRatio(audio, audio_ratio);
                fprintf(stderr, "video: the display does not space the frames as it said: own pacing\n");
                if (getenv("SS_PACE_DEBUG")) {
                    fprintf(stderr, "video: pace debug, early by (us):");
                    for (int i = 0; i < 30; i++) fprintf(stderr, " %d", pace_early_us[i]);
                    fprintf(stderr, "\n");
                }
            }
#ifdef SS_FB_HOST
            /* The handhelds' panel paces by holding the present call while a frame waits for its flip: that only
             * happens when the game is a frame ahead. Waiting on the clock here keeps it from ever getting ahead
             * (every flip is done before the next present), so the display never takes the pace. Run ahead
             * instead; if the present calls keep returning early anyway (unpaced reaches 30 just above), the
             * display is not pacing and the clock takes over. */
            if (display_paced) {
                next_frame_ns = now;
            } else
#endif
            {
                SDL_DelayPrecise(next_frame_ns - now);
                stat_waits++;
                stat_wait_ns += next_frame_ns - now;
            }
        }
        else if (now - next_frame_ns > 100000000)
            next_frame_ns = now;                        /* fell far behind (debugger, window drag): do not catch up */
        if (stat_interval_us) {
            uint64_t shown = SDL_GetTicksNS();
            if (stat_last_ns)
                stat_interval_us[stat_count++ % STAT_SLOTS] = (uint32_t)((shown - stat_last_ns) / 1000);
            stat_last_ns = shown;
        }
        /* The buttons are read here, after the wait, so that the game works with what is held now: read before the
         * picture was shown they were up to a whole frame old. Once per picture: a held Select counts pictures. */
        leave_if_asked();
        while (SDL_PollEvent(&event))
            handle_event(&event);
        held |= read_buttons();
        menu_online = menu_open && ss_net_active();
        waiting = menu_open && !menu_online;
        if (waiting && ss_plat_idle)
            ss_plat_idle();
    } while (waiting);
    if (part)
        stat_part_count++;

    /* The game gets nothing while the menu is open, and afterwards nothing of what was held in it (the B that
     * closed it, the A that chose "resume") until that button has been let go once. */
    if (menu_open) {
        held = 0;
    } else {
        menu_swallow &= held;
        held &= (uint16_t)~menu_swallow;
    }
    if (test_log) {
        static uint16_t told;
        if (held != told)
            fprintf(stderr, "input: picture %ld, game frame %ld: the game is given %04X\n", pictures, game_frames, held);
        told = held;
    }
    /* How far behind the console's clock this frame ended, whoever paces the game. Ahead of it (a display a little
     * faster than the console) or hopelessly behind (the window was dragged) the clock starts again from now. */
    ideal_ns += 16742706;
    now = SDL_GetTicksNS();
    stat_game_last_ns = now;
    if (ideal_ns > now || now - ideal_ns > 100000000)
        ideal_ns = now;
    late = frameskip && now - ideal_ns > 16742706 && !menu_open && !overlay_skipping;
    return (uint16_t)(held | (late ? SS_PRESENT_LATE : 0));
}
