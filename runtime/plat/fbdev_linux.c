/* Direct framebuffer output and raw evdev input for Linux handhelds without a usable GPU (GA36-MB V1.2: Allwinner
 * A33, 640x480 RGB565 /dev/fb0 on the stock sunxi 3.4 kernel). SDL runs with its offscreen video driver; the
 * platform layer (runtime/win32/plat_sdl.c, built with SS_FBDEV=1) hands each frame here: the game's picture alone
 * at a whole scale (ss_fb_present_picture) or the frame SDL composed with what goes over it (ss_fb_present_full).
 * See shiningsource/fbdev.h for the environment. Every platform compiles this file; it is empty except on Linux. */
#if defined(__linux__) && !defined(__ANDROID__)

#include "shiningsource/fbdev.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, __u32)
#endif

enum { PICTURE_H = 160, VIEW_MIN = 240, VIEW_MAX = 480, VIEW_DEFAULT = 320 };

static int fb_fd = -1, fb_is_file, fb_format, fb_bytes, fb_pages = 1, fb_shown, fb_vsync, fb_view = VIEW_DEFAULT;
static uint8_t *fb_map, *fb_shadow;     /* the mapping, or a copy written with pwrite when it cannot be mapped */
static size_t fb_map_size;
static struct fb_var_screeninfo fb_var;
static struct fb_fix_screeninfo fb_fix;
static uint32_t fb_first_yoffset;
static unsigned fb_dirty;               /* pages whose borders may hold something: cleared before a picture alone */
static int fb_last_width, fb_last_scale;
static unsigned long fb_fast, fb_generic, fb_presented, fb_shot_at, fb_shot_until, fb_canvas_full;
static int tty_fd = -1, tty_mode = KD_TEXT;
/* The panel's refresh (ss_fb_refresh): its period and when the last wait for it came back, in nanoseconds. */
static uint64_t fb_period_ns, fb_vblank_ns;
static double fb_refresh_hz = -1.0;
static unsigned long fb_vsync_waits, fb_vsync_missed;
/* The 4:3 canvas. What each page last received: the decor's id and the rectangle written over it; a page whose
 * decor is current gets only the rectangle. */
static struct { unsigned id; int valid, canvas_w, canvas_h, scale, x, y, w, h; } fb_canvas[3];

int ss_fb_active(void) { return fb_map || fb_shadow; }
int ss_fb_width(void) { return (int)fb_var.xres; }
int ss_fb_height(void) { return (int)fb_var.yres; }
int ss_fb_view(void) { return fb_view; }

/* ---- the console: graphics mode and no cursor while the game runs, text again at the end ---- */
static void console_restore(void)
{
    static const char show[] = "\033[?25h";
    if (tty_fd < 0)
        return;
    ioctl(tty_fd, KDSETMODE, tty_mode);
    if (write(tty_fd, show, sizeof show - 1) < 0) { /* nothing to do */ }
    close(tty_fd);
    tty_fd = -1;
}

static void console_graphics(void)
{
    static const char hide[] = "\033[?25l";
    const char *named = getenv("SS_FB_TTY");
    const char *candidates[3] = { named, "/dev/tty0", "/dev/tty" };
    int i, mode;
    if (named && (!*named || !strcmp(named, "none") || !strcmp(named, "0")))
        return;
    for (i = named ? 0 : 1; i < 3 && tty_fd < 0; i++) {
        int fd = candidates[i] ? open(candidates[i], O_RDWR | O_NOCTTY | O_CLOEXEC) : -1;
        if (fd < 0)
            continue;
        if (ioctl(fd, KDGETMODE, &mode) == 0) {
            tty_fd = fd;
            tty_mode = mode;
            if (write(fd, hide, sizeof hide - 1) < 0) { /* the cursor may stay */ }
            if (ioctl(fd, KDSETMODE, KD_GRAPHICS) != 0)
                fprintf(stderr, "fbdev: %s stays in text mode: %s\n", candidates[i], strerror(errno));
            return;
        }
        close(fd);
    }
    fprintf(stderr, "fbdev: no console to put in graphics mode\n");
}

/* Leaving. The kernel of the R36H (Rockchip 5.10) can lose a reference to the menu's picture when the menu is put
 * back while a page flip is pending and a signal or the end of the process cuts it short: the screen then stays
 * dark until a restart. So a signal that asks to leave is only noted (fb_signal): the platform sees it at its next
 * poll and leaves as from the menu (ss_fb_quit_asked). kms_close has the order. */
static volatile sig_atomic_t fb_signal;
static void kms_crash_close(void);
static int kms_guards(void);            /* 1: the panel's thread ends the program when the game does not answer */

int ss_fb_quit_asked(void) { return fb_signal; }

static void leave_signals(sigset_t *set)
{
    sigemptyset(set);
    sigaddset(set, SIGINT);
    sigaddset(set, SIGTERM);
    sigaddset(set, SIGHUP);
    sigaddset(set, SIGQUIT);
}

/* For the host's crash report (runtime/android32/host.c), which owns the fault signals: async-signal-safe. */
void ss_fb_console_restore(void)
{
    kms_crash_close();
    console_restore();                  /* (after the panel: text mode may touch it) */
}

static void fatal_signal(int sig)
{
    ss_fb_console_restore();
    signal(sig, SIG_DFL);
    raise(sig);
}

static void quit_signal(int sig)
{
    if (fb_signal && !kms_guards())
        fatal_signal(sig);              /* asked twice and nobody else to end it */
    fb_signal = sig;
}

/* ---- the display through DRM/KMS (preferred over /dev/fb0 when the kernel has it) ----
 * The framebuffer device of a DRM driver is one page the panel scans while it is written: frames part across the
 * screen, and nothing says when the panel shows a frame. Through KMS the program owns three buffers: it draws in a
 * free one and the display switches to it at the start of a refresh (a page flip), so a frame is never seen half
 * written. A thread takes the flips' completions: a frame finished while another waits for its refresh replaces
 * the one queued after it (the newest is shown). When the panel paces the game (ss_fb_vsync) the game waits instead
 * while a frame is queued, so it runs at the panel's rate with one frame of slack against a slow frame.
 * The GA36's panel came up at 55.13 Hz; the console's rate is 59.73 Hz. If the panel is not near 59.73 Hz the same
 * mode with its pixel clock scaled to 59.73 Hz is tried (SS_KMS_HZ=N asks for N Hz instead, SS_KMS_HZ=0 keeps
 * the panel's mode) and kept only if the measured rate is then within 58.5..61.5 Hz. On R36H DSI, only use
 * advertised timings at the panel's original pixel clock. SS_KMS=0: /dev/fb0 only. */
#if defined(__has_include)
#if __has_include(<libdrm/drm.h>)
#include <libdrm/drm.h>
#define SS_KMS_BUILD 1
#elif __has_include(<drm/drm.h>)
#include <drm/drm.h>                /* the kernel's own copy (linux-libc-dev): the same structures, no libdrm-dev needed */
#define SS_KMS_BUILD 1
#endif
#endif
#ifdef SS_KMS_BUILD
#include <poll.h>
#include <pthread.h>

enum { KMS_BUFFERS = 3 };
static int kms_fd = -1, kms_on, kms_thread_on, kms_shown, kms_pending = -1, kms_queued = -1;
static uint32_t kms_crtc, kms_conn;
static struct drm_mode_crtc kms_saved;          /* what the screen showed before: restored at the end */
static struct drm_mode_modeinfo kms_mode;
static struct { uint32_t handle, fb, pitch; uint64_t size; uint8_t *map; } kms_buf[KMS_BUFFERS];
static pthread_mutex_t kms_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t kms_cond;           /* made in kms_open, on the monotonic clock */
static pthread_t kms_thread;
static unsigned long kms_replaced;              /* frames replaced in the queue before the panel showed them */

/* How old the buttons are when their frame is seen. The platform reads them when the present call returns, so that
 * moment belongs to the next frame; the flip's completion says when the panel took it.
 * Paced by the panel the call returns while its frame still waits for the refresh: one frame of slack, and the
 * buttons of the next one are two refreshes old when seen. SS_LOW_LATENCY=1: while the game's work fits well inside a
 * refresh the call returns only when its frame is on the panel, one refresh less; when the work of the last seconds
 * comes near a refresh the slack is taken back, before frames are missed.
 * Giving the slack up costs one refresh of the game's time. Waited for in one frame it was a frame of 33 ms (the
 * panel repeated nothing): it is spread, KMS_STEP_US more in each frame until the call returns with its frame shown. */
enum { KMS_STEP_US = 1000 };
enum { KMS_AGES = 100, KMS_CALM = 240, KMS_MARGIN_US = 4500, KMS_MARGIN_BACK_US = 3000 };
static uint64_t kms_returned_ns, kms_from[KMS_BUFFERS], kms_seen_ns;
static unsigned long kms_age[KMS_AGES], kms_repeats, kms_tight_frames, kms_switches;
static unsigned kms_work_us, kms_calm;          /* the longest work of this stretch of frames, and its length */
static int kms_low, kms_tight;
static int kms_flying;                          /* flips the kernel has not completed yet */
static int kms_spread;                          /* SS_PEAKS=1: give the slack up a little in each frame */
static int kms_leaving, kms_closed;             /* one thread closes, once; and it is done */
static volatile sig_atomic_t kms_crashed;
static uint64_t clock_ns(void);

static int kms_flip(int buffer)
{
    struct drm_mode_crtc_page_flip flip;
    memset(&flip, 0, sizeof flip);
    flip.crtc_id = kms_crtc;
    flip.fb_id = kms_buf[buffer].fb;
    flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
    flip.user_data = (uint64_t)buffer;
    __atomic_add_fetch(&kms_flying, 1, __ATOMIC_SEQ_CST);      /* (counted before: a crash may come in between) */
    if (ioctl(kms_fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == 0)
        return 1;
    __atomic_sub_fetch(&kms_flying, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static int kms_events(int ms, uint64_t *when);

/* No mode is set over a pending flip: wait for its completion, half a second at most. Async-signal-safe. */
static int kms_drain(void)
{
    uint64_t when, until = clock_ns() + 500000000u;
    while (__atomic_load_n(&kms_flying, __ATOMIC_SEQ_CST) > 0 && clock_ns() < until)
        kms_events(50, &when);
    return __atomic_load_n(&kms_flying, __ATOMIC_SEQ_CST) <= 0;
}

static int kms_set(const struct drm_mode_modeinfo *mode, int buffer)
{
    struct drm_mode_crtc crtc;
    memset(&crtc, 0, sizeof crtc);
    crtc.crtc_id = kms_crtc;
    crtc.fb_id = kms_buf[buffer].fb;
    crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&kms_conn;
    crtc.count_connectors = 1;
    crtc.mode = *mode;
    crtc.mode_valid = 1;
    if (!kms_on)
        kms_drain();                    /* (while opening, a measure may have given up on a flip) */
    return ioctl(kms_fd, DRM_IOCTL_MODE_SETCRTC, &crtc) == 0;
}

static int kms_is_r36h(void)
{
    char model[256] = {0};
    FILE *file = fopen("/proc/device-tree/model", "rb");
    if (!file)
        return 0;
    fread(model, 1, sizeof model - 1, file);
    fclose(file);
    return strstr(model, "R36H") != NULL || strstr(model, "r36h") != NULL;
}

static void kms_unblank_rockchip(void)
{
    struct fb_fix_screeninfo fix;
    char mark[2] = "0";
    int fd = open("/proc/sys/kernel/tainted", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (read(fd, mark, 1) != 1)
            mark[0] = '0';
        close(fd);
    }
    if (mark[0] != '0') {               /* after a kernel fault this call may never come back */
        fprintf(stderr, "kms: the kernel is marked after a fault: rockchipdrmfb left alone\n");
        return;
    }
    fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return;
    if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) == 0 &&
        strncmp(fix.id, "rockchipdrmfb", sizeof fix.id) == 0 &&
        ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK) != 0)
        fprintf(stderr, "kms: cannot unblank rockchipdrmfb (%s)\n", strerror(errno));
    close(fd);
}

static const struct drm_mode_modeinfo *kms_r36h_mode(const struct drm_mode_modeinfo *modes, uint32_t count,
                                                     const struct drm_mode_modeinfo *own, double wanted)
{
    const struct drm_mode_modeinfo *best = NULL;
    double best_delta = 3.0;
    for (uint32_t i = 0; i < count; i++) {
        const struct drm_mode_modeinfo *mode = &modes[i];
        if (mode->clock != own->clock || mode->hdisplay != own->hdisplay || mode->vdisplay != own->vdisplay ||
            (mode->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN)) || mode->vscan > 1 ||
            !mode->htotal || !mode->vtotal)
            continue;
        double rate = 1000.0 * mode->clock / ((double)mode->htotal * mode->vtotal);
        double delta = rate > wanted ? rate - wanted : wanted - rate;
        if (rate >= 58.5 && rate <= 61.5 && delta < best_delta) {
            best = mode;
            best_delta = delta;
        }
    }
    return best;
}

/* Flip completions within `ms`: their count, and the time of the last one (the display's own monotonic clock). */
static int kms_events(int ms, uint64_t *when)
{
    struct pollfd wait = { kms_fd, POLLIN, 0 };
    char buffer[512];
    ssize_t got;
    int flips = 0;
    if (poll(&wait, 1, ms) <= 0)
        return 0;
    got = read(kms_fd, buffer, sizeof buffer);
    for (ssize_t at = 0; got > 0 && at + (ssize_t)sizeof(struct drm_event) <= got;) {
        const struct drm_event *event = (const struct drm_event *)(buffer + at);
        if (event->length < sizeof *event)
            break;
        if (event->type == DRM_EVENT_FLIP_COMPLETE && at + (ssize_t)sizeof(struct drm_event_vblank) <= got) {
            const struct drm_event_vblank *flip = (const struct drm_event_vblank *)event;
            *when = (uint64_t)flip->tv_sec * 1000000000u + (uint64_t)flip->tv_usec * 1000u;
            flips++;
        }
        at += event->length;
    }
    if (flips)
        __atomic_sub_fetch(&kms_flying, flips, __ATOMIC_SEQ_CST);
    return flips;
}

/* The refresh rate by a dozen flips between two black buffers (the median interval); 0 if they do not come back. */
static double kms_measure_flips(int flips)
{
    uint64_t times[14], gaps[13];
    int n = 0, buffer = !kms_shown;
    for (int i = 0; i < flips && i < 14; i++) {
        uint64_t when = 0;
        if (!kms_flip(buffer) || !kms_events(250, &when))
            break;
        times[n++] = when;
        kms_shown = buffer;
        buffer = !buffer;
    }
    if (n < 6)
        return 0.0;
    for (int i = 1; i < n; i++)
        gaps[i - 1] = times[i] - times[i - 1];
    for (int i = 1; i < n - 1; i++)
        for (int j = i; j > 0 && gaps[j] < gaps[j - 1]; j--) {
            uint64_t t = gaps[j]; gaps[j] = gaps[j - 1]; gaps[j - 1] = t;
        }
    return gaps[(n - 1) / 2] ? 1e9 / (double)gaps[(n - 1) / 2] : 0.0;
}

static double kms_measure(void) { return kms_measure_flips(14); }

/* The mode that reached the console's rate is remembered in kms-mode.txt (the game's folder, user/ on the handhelds)
 * for the panel whose own mode it came from: the next start sets it at once and checks it with a few flips, instead
 * of measuring the panel's own rate and searching again (about half a second on the GA36). */
#define KMS_MODE_FIELDS(m) (m).clock, (m).hsync_start, (m).hsync_end, (m).htotal, (m).vsync_start, (m).vsync_end, (m).vtotal
static int kms_cached(const struct drm_mode_modeinfo *own, double wanted, struct drm_mode_modeinfo *out)
{
    unsigned v[15];
    double rate;
    FILE *file = fopen("kms-mode.txt", "r");
    int got;
    if (!file)
        return 0;
    got = fscanf(file, "own %u %u %u %u %u %u %u wanted %lf mode %u %u %u %u %u %u %u", &v[0], &v[1], &v[2], &v[3], &v[4],
                 &v[5], &v[6], &rate, &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13]);
    fclose(file);
    if (got != 15 || v[0] != own->clock || v[1] != own->hsync_start || v[2] != own->hsync_end || v[3] != own->htotal ||
        v[4] != own->vsync_start || v[5] != own->vsync_end || v[6] != own->vtotal || rate < wanted - 0.01 || rate > wanted + 0.01)
        return 0;
    *out = *own;
    out->clock = v[7]; out->hsync_start = v[8]; out->hsync_end = v[9]; out->htotal = v[10];
    out->vsync_start = v[11]; out->vsync_end = v[12]; out->vtotal = v[13];
    out->vrefresh = (uint32_t)(wanted + 0.5);
    snprintf(out->name, sizeof out->name, "%ux%u@%.0f", out->hdisplay, out->vdisplay, wanted);
    return 1;
}

static void kms_remember(const struct drm_mode_modeinfo *own, double wanted, const struct drm_mode_modeinfo *mode)
{
    FILE *file = fopen("kms-mode.txt", "w");
    if (!file)
        return;
    fprintf(file, "own %u %u %u %u %u %u %u wanted %.4f mode %u %u %u %u %u %u %u\n", KMS_MODE_FIELDS(*own), wanted,
            KMS_MODE_FIELDS(*mode));
    fclose(file);
}

static void nap(long ms)
{
    struct timespec t = { ms / 1000, ms % 1000 * 1000000 };
    nanosleep(&t, NULL);
}

/* The menu's picture back, with no flip pending and the leaving signals blocked by the caller; checked. Only
 * system calls: async-signal-safe. */
static int kms_restore(void)
{
    int back_on = 0;
    if (!kms_drain())
        nap(100);
    if (!kms_saved.mode_valid || !kms_saved.fb_id)
        return 0;
    for (int i = 0; i < 5 && !back_on; i++) {
        struct drm_mode_crtc back = kms_saved, now;
        back.set_connectors_ptr = (uint64_t)(uintptr_t)&kms_conn;
        back.count_connectors = 1;
        if (i)
            nap(20);
        if (ioctl(kms_fd, DRM_IOCTL_MODE_SETCRTC, &back) != 0)
            continue;
        memset(&now, 0, sizeof now);
        now.crtc_id = kms_crtc;
        back_on = ioctl(kms_fd, DRM_IOCTL_MODE_GETCRTC, &now) == 0 && now.fb_id == kms_saved.fb_id;
    }
    nap(40);                            /* two refreshes: the panel has left our buffers */
    return back_on;
}

/* The buffers and the card. Ours are taken away only when the menu is on screen again. */
static void kms_release(int restored)
{
    for (int i = 0; i < KMS_BUFFERS; i++) {
        struct drm_mode_destroy_dumb gone = { kms_buf[i].handle };
        if (kms_buf[i].map)
            munmap(kms_buf[i].map, (size_t)kms_buf[i].size);
        kms_buf[i].map = NULL;
        if (!restored)
            continue;
        if (kms_buf[i].fb)
            ioctl(kms_fd, DRM_IOCTL_MODE_RMFB, &kms_buf[i].fb);
        if (kms_buf[i].handle)
            ioctl(kms_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &gone);
    }
    close(kms_fd);
    kms_fd = -1;
}

/* From the panel's thread, when the game cannot close: it crashed, or did not answer the signal. The lock is kept,
 * so the game draws no more. The process ends right after: the kernel frees the buffers. 0: another thread is
 * closing already. */
static int kms_close_here(void)
{
    if (__atomic_exchange_n(&kms_leaving, 1, __ATOMIC_SEQ_CST))
        return 0;
    for (int i = 0; i < 50 && pthread_mutex_trylock(&kms_lock) != 0; i++)
        nap(10);
    kms_restore();
    console_restore();
    __atomic_store_n(&kms_closed, 1, __ATOMIC_SEQ_CST);
    return 1;
}

static int kms_guards(void) { return kms_on || kms_closed; }

/* In the crash handler: the panel's thread closes, this one waits. */
static void kms_crash_close(void)
{
    if (!kms_on)
        return;
    if (pthread_equal(pthread_self(), kms_thread)) {
        kms_close_here();
        return;
    }
    kms_crashed = 1;
    for (int i = 0; i < 200 && !__atomic_load_n(&kms_closed, __ATOMIC_SEQ_CST); i++)
        nap(10);
}

/* The host's saves (runtime/host64/host_linux.c): is one being written, and write to the card what still waits. */
extern int ss_host_saving(void) __attribute__((weak));
extern void ss_host_save_through(void) __attribute__((weak));

static int kms_saving(void) { return ss_host_saving && ss_host_saving(); }

/* The panel's thread, each time it looks: a crash elsewhere, or a signal the game does not answer in two seconds.
 * A slow card is no silence: while a save is written the game has up to 20 seconds, and it leaves by itself after. */
static void kms_guard(void)
{
    static uint64_t asked;
    if (kms_crashed) {
        kms_close_here();
        for (;;)
            nap(1000);                          /* the crash handler ends the process */
    }
    if (fb_signal && !asked)
        asked = clock_ns();
    if (asked && clock_ns() - asked > 2000000000u && (!kms_saving() || clock_ns() - asked > 20000000000u) && kms_close_here()) {
        for (int i = 0; i < 500 && kms_saving(); i++)       /* one begun meanwhile */
            nap(10);
        if (ss_host_save_through)
            ss_host_save_through();
        _exit(128 + fb_signal);
    }
}

/* The lock for the panel's thread: whoever holds it may have crashed or be stuck. */
static void kms_lock_guarded(void)
{
    for (;;) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 100000000;
        if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
        if (pthread_mutex_timedlock(&kms_lock, &until) == 0)
            return;
        kms_guard();
    }
}

static void *kms_loop(void *unused)
{
    (void)unused;
    while (kms_thread_on) {
        uint64_t when = 0;
        kms_guard();
        if (!kms_events(100, &when))
            continue;
        kms_lock_guarded();
        if (kms_pending >= 0) {
            uint64_t from = kms_from[kms_pending];
            if (from && when > from) {
                uint64_t ms = (when - from) / 1000000u;
                kms_age[ms < KMS_AGES ? ms : KMS_AGES - 1]++;
            }
            if (kms_seen_ns && fb_period_ns && when > kms_seen_ns)
                kms_repeats += (unsigned long)((when - kms_seen_ns + fb_period_ns / 2) / fb_period_ns) - 1u;
            kms_seen_ns = when;
            kms_shown = kms_pending;
            kms_pending = -1;
        }
        if (kms_queued >= 0) {
            if (kms_flip(kms_queued))
                kms_pending = kms_queued;
            kms_queued = -1;
        }
        pthread_cond_broadcast(&kms_cond);
        pthread_mutex_unlock(&kms_lock);
    }
    return NULL;
}

/* The connected connector, its CRTC, the mode on screen now; buffers; the rate. 1 when the display is ours. */
static int kms_open(void)
{
    uint32_t connectors[16], crtcs[8], encoders[16];
    struct drm_mode_card_res res;
    struct drm_mode_modeinfo r36h_mode = {0};
    char path[32];
    double hz, wanted = 59.7275;
    const char *text = getenv("SS_KMS_HZ");
    int found = 0, fd = -1, r36h_dsi = 0;
    /* SS_KMS_ANY=1 (tests: a virtual GPU without a window says its screen is not connected) takes any screen */
    const int any_screen = getenv("SS_KMS_ANY") && getenv("SS_KMS_ANY")[0] == '1';
    if (text && *text)
        wanted = atof(text);
    for (int card = 0; card < 4 && !found; card++) {
        snprintf(path, sizeof path, "/dev/dri/card%d", card);
        if (fd >= 0)
            close(fd);
        fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            if (errno != ENOENT || card == 0)
                fprintf(stderr, "kms: %s: %s\n", path, strerror(errno));
            continue;
        }
        errno = 0;
        memset(&res, 0, sizeof res);
        if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0 || !res.count_crtcs || !res.count_connectors) {
            fprintf(stderr, "kms: %s: no display here (%s)\n", path, errno ? strerror(errno) : "no CRTC or connector");
            continue;
        }
        if (res.count_connectors > 16) res.count_connectors = 16;
        if (res.count_crtcs > 8) res.count_crtcs = 8;
        if (res.count_encoders > 16) res.count_encoders = 16;
        res.count_fbs = 0;
        res.fb_id_ptr = 0;
        res.connector_id_ptr = (uint64_t)(uintptr_t)connectors;
        res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
        res.encoder_id_ptr = (uint64_t)(uintptr_t)encoders;
        if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
            fprintf(stderr, "kms: %s: resources unreadable (%s)\n", path, strerror(errno));
            continue;
        }
        fprintf(stderr, "kms: %s: %u connector(s), %u CRTC(s)\n", path, res.count_connectors, res.count_crtcs);
        for (uint32_t i = 0; i < res.count_connectors && i < 16 && !found; i++) {
            struct drm_mode_get_connector conn;
            struct drm_mode_modeinfo modes[64];
            struct drm_mode_get_encoder enc;
            uint32_t count;
            memset(&conn, 0, sizeof conn);
            conn.connector_id = connectors[i];
            if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0 || !conn.count_modes
                || (conn.connection != 1 && !any_screen)) {
                fprintf(stderr, "kms: %s: connector %u, status %u, %u modes: not used\n", path, connectors[i],
                        conn.connection, conn.count_modes);
                continue;
            }
            count = conn.count_modes > 64 ? 64 : conn.count_modes;
            memset(&conn, 0, sizeof conn);
            conn.connector_id = connectors[i];
            conn.count_modes = count;
            conn.modes_ptr = (uint64_t)(uintptr_t)modes;
            if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0 || !conn.count_modes || conn.count_modes > 64) {
                fprintf(stderr, "kms: %s: connector %u: its modes could not be read (%s, %u)\n", path, connectors[i],
                        strerror(errno), conn.count_modes);
                continue;
            }
            memset(&enc, 0, sizeof enc);
            enc.encoder_id = conn.encoder_id;
            kms_crtc = 0;
            if (conn.encoder_id && ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc) == 0)
                kms_crtc = enc.crtc_id;
            for (uint32_t c = 0; !kms_crtc && c < res.count_crtcs && c < 8; c++)
                if (!conn.encoder_id || (enc.possible_crtcs >> c & 1))
                    kms_crtc = crtcs[c];
            if (!kms_crtc) {
                fprintf(stderr, "kms: %s: connector %u has no CRTC\n", path, connectors[i]);
                continue;
            }
            kms_conn = connectors[i];
            memset(&kms_saved, 0, sizeof kms_saved);
            kms_saved.crtc_id = kms_crtc;
            ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &kms_saved);
            kms_mode = modes[0];
            for (uint32_t m = 0; m < conn.count_modes; m++)
                if (modes[m].type & DRM_MODE_TYPE_PREFERRED) { kms_mode = modes[m]; break; }
            if (kms_saved.mode_valid)
                kms_mode = kms_saved.mode;
            r36h_dsi = conn.connector_type == DRM_MODE_CONNECTOR_DSI && kms_is_r36h();
            if (r36h_dsi && wanted > 1.0) {
                const struct drm_mode_modeinfo *mode = kms_r36h_mode(modes, conn.count_modes, &kms_mode, wanted);
                if (mode)
                    r36h_mode = *mode;
            }
            found = 1;
        }
    }
    if (!found) {
        if (fd >= 0)
            close(fd);
        fprintf(stderr, "kms: no display with a connected screen in /dev/dri: the framebuffer device instead\n");
        return 0;
    }
    kms_fd = fd;
    ioctl(fd, DRM_IOCTL_SET_MASTER, 0);     /* (the first program to open the card is its master already) */
    for (int i = 0; i < KMS_BUFFERS; i++) {
        struct drm_mode_create_dumb create;
        struct drm_mode_fb_cmd cmd;
        struct drm_mode_map_dumb map;
        void *where;
        memset(&create, 0, sizeof create);
        create.width = kms_mode.hdisplay;
        create.height = kms_mode.vdisplay;
        create.bpp = 32;
        if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0)
            goto refused;
        kms_buf[i].handle = create.handle;
        kms_buf[i].pitch = create.pitch;
        kms_buf[i].size = create.size;
        memset(&cmd, 0, sizeof cmd);
        cmd.width = kms_mode.hdisplay;
        cmd.height = kms_mode.vdisplay;
        cmd.pitch = create.pitch;
        cmd.bpp = 32;
        cmd.depth = 24;
        cmd.handle = create.handle;
        if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &cmd) != 0)
            goto refused;
        kms_buf[i].fb = cmd.fb_id;
        memset(&map, 0, sizeof map);
        map.handle = create.handle;
        if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0)
            goto refused;
        where = mmap(NULL, (size_t)create.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map.offset);
        if (where == MAP_FAILED)
            goto refused;
        kms_buf[i].map = where;
        memset(where, 0, (size_t)create.size);
    }
    if (kms_buf[0].pitch != kms_buf[1].pitch || kms_buf[0].pitch != kms_buf[2].pitch)
        goto refused;
    if (r36h_dsi) {
        kms_unblank_rockchip();
        if (r36h_mode.clock && kms_set(&r36h_mode, 0)) {
            kms_shown = 0;
            kms_measure_flips(4);
            hz = kms_measure();
            if (hz >= 58.5 && hz <= 61.5) {
                kms_mode = r36h_mode;
                fprintf(stderr, "kms: R36H advertised mode, %.2f Hz (clock %u kHz)\n", hz, kms_mode.clock);
                goto measured;
            }
        }
        fprintf(stderr, "kms: R36H keeping current timings (clock %u kHz)\n", kms_mode.clock);
        /* The panel can stay black even while synthetic timings report well-paced flips. */
        wanted = 0.0;
    }
    {
        struct drm_mode_modeinfo cached;
        if (wanted > 1.0 && kms_cached(&kms_mode, wanted, &cached) && kms_set(&cached, 0)) {
            kms_shown = 0;
            kms_measure_flips(4);               /* settling, as after any new mode */
            hz = kms_measure_flips(10);
            if (hz >= 58.5 && hz <= 61.5) {
                fprintf(stderr, "kms: %s, %ux%u, the mode of the last start: %.2f Hz (clock %u kHz, htotal %u, vtotal %u)\n",
                        path, cached.hdisplay, cached.vdisplay, hz, cached.clock, cached.htotal, cached.vtotal);
                kms_mode = cached;
                goto measured;
            }
            fprintf(stderr, "kms: the mode of the last start measures %.2f Hz: searching again\n", hz);
            remove("kms-mode.txt");
        }
    }
    if (!kms_set(&kms_mode, 0))
        goto refused;
    kms_shown = 0;
    hz = kms_measure();
    fprintf(stderr, "kms: %s, %ux%u \"%s\", panel %.2f Hz (clock %u kHz, h %u %u %u %u, v %u %u %u %u)\n", path,
            kms_mode.hdisplay, kms_mode.vdisplay, kms_mode.name, hz, kms_mode.clock, kms_mode.hdisplay, kms_mode.hsync_start,
            kms_mode.hsync_end, kms_mode.htotal, kms_mode.vdisplay, kms_mode.vsync_start, kms_mode.vsync_end, kms_mode.vtotal);
    if (hz > 1.0 && wanted > 1.0 && (hz < 58.5 || hz > 61.5)) {
        /* Three ways to the console's rate, gentlest first: fewer blank lines (the pixel clock and every visible
         * timing stay), fewer blank columns, then a faster pixel clock (the display engine may round it to a rate
         * of its own: on the GA36 a clock asked for 59.73 Hz gave 124.6 Hz). Each is kept only if it measures right. */
        int tried = 0;
        for (int way = 0; way < 3; way++) {
            struct drm_mode_modeinfo faster = kms_mode;
            double got;
            const char *how = way == 0 ? "blank lines" : way == 1 ? "blank columns" : "pixel clock";
            if (way == 0) {
                uint32_t total = (uint32_t)((double)kms_mode.vtotal * hz / wanted + 0.5), cut = kms_mode.vtotal - total;
                uint32_t front = kms_mode.vsync_start - kms_mode.vdisplay, back = kms_mode.vtotal - kms_mode.vsync_end;
                if (total >= kms_mode.vtotal || cut + 2 > front + back)
                    continue;
                if (cut + 1 <= front) {                 /* from the front porch, else from both porches */
                    faster.vsync_start -= cut; faster.vsync_end -= cut;
                } else {
                    uint32_t from_front = front - 1;
                    faster.vsync_start -= from_front; faster.vsync_end -= from_front;
                }
                faster.vtotal = total;
            } else if (way == 1) {
                uint32_t total = (uint32_t)((double)kms_mode.htotal * hz / wanted + 0.5), cut = kms_mode.htotal - total;
                uint32_t front = kms_mode.hsync_start - kms_mode.hdisplay, back = kms_mode.htotal - kms_mode.hsync_end;
                if (total >= kms_mode.htotal || cut + 2 > front + back)
                    continue;
                if (cut + 1 <= front) {
                    faster.hsync_start -= cut; faster.hsync_end -= cut;
                } else {
                    uint32_t from_front = front - 1;
                    faster.hsync_start -= from_front; faster.hsync_end -= from_front;
                }
                faster.htotal = total;
            } else {
                faster.clock = (uint32_t)((double)kms_mode.clock * wanted / hz + 0.5);
            }
            faster.vrefresh = (uint32_t)(wanted + 0.5);
            snprintf(faster.name, sizeof faster.name, "%ux%u@%.0f", faster.hdisplay, faster.vdisplay, wanted);
            tried++;
            if (!kms_set(&faster, kms_shown)) {
                fprintf(stderr, "kms: %.2f Hz by %s refused (%s)\n", wanted, how, strerror(errno));
                continue;
            }
            kms_measure_flips(4);               /* a panel just given a new mode settles first (59.30 Hz was read) */
            got = kms_measure();
            if (got >= 58.5 && got <= 61.5) {
                fprintf(stderr, "kms: the panel now refreshes at %.2f Hz by %s (clock %u kHz, htotal %u, vtotal %u)\n", got,
                        how, faster.clock, faster.htotal, faster.vtotal);
                kms_remember(&kms_mode, wanted, &faster);
                kms_mode = faster;
                hz = got;
                break;
            }
            fprintf(stderr, "kms: %.2f Hz by %s (clock %u kHz, htotal %u, vtotal %u) measured %.2f Hz: not kept\n", wanted, how,
                    faster.clock, faster.htotal, faster.vtotal, got);
            kms_set(&kms_mode, kms_shown);
        }
        if (tried && (hz < 58.5 || hz > 61.5)) {
            hz = kms_measure();
            fprintf(stderr, "kms: back to the panel's own mode, %.2f Hz\n", hz);
        }
    }
measured:
    if (hz <= 1.0)
        goto refused;
    fb_period_ns = (uint64_t)(1e9 / hz);
    fb_refresh_hz = hz;
    kms_spread = getenv("SS_PEAKS") && getenv("SS_PEAKS")[0] == '1';
    kms_low = getenv("SS_LOW_LATENCY") && getenv("SS_LOW_LATENCY")[0] == '1';
    {
        pthread_condattr_t clock;
        pthread_condattr_init(&clock);
        pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
        pthread_cond_init(&kms_cond, &clock);
        pthread_condattr_destroy(&clock);
    }
    kms_thread_on = 1;
    if (pthread_create(&kms_thread, NULL, kms_loop, NULL) != 0) {
        kms_thread_on = 0;
        goto refused;
    }
    kms_on = 1;
    return 1;
refused:
    fprintf(stderr, "kms: %s cannot be driven (%s): the framebuffer device instead\n", path, strerror(errno));
    kms_release(kms_restore());
    fb_refresh_hz = -1.0;
    fb_period_ns = 0;
    return 0;
}

/* (locked) Wait for the panel's thread, a tenth of a second at most. By a clock that setting the time does not move:
 * these consoles have no battery for theirs, and the network sets it in the middle of a game. */
static int kms_wait_for(long ns)
{
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_nsec += ns;
    if (until.tv_nsec >= 1000000000) { until.tv_sec++; until.tv_nsec -= 1000000000; }
    return pthread_cond_timedwait(&kms_cond, &kms_lock, &until);
}
static int kms_wait(void) { return kms_wait_for(100000000); }

/* The buffer to draw in. Paced by the panel: wait while a frame is queued (it goes out at the next refresh). */
static int kms_begin(void)
{
    int page = 0;
    pthread_mutex_lock(&kms_lock);
    while (fb_vsync && kms_queued >= 0 && kms_thread_on) {
        if (kms_wait() != 0)
            break;
    }
    if (kms_queued >= 0) {
        page = kms_queued;                      /* the newer frame replaces it before it was seen */
        kms_queued = -1;
        kms_replaced++;
    } else {
        while (page == kms_shown || page == kms_pending)
            page++;
    }
    pthread_mutex_unlock(&kms_lock);
    return page;
}

/* (locked) Without slack: the call returns when its frame is on the panel, but no more than KMS_STEP_US later than a
 * refresh after the last return. Once the slack is gone the frame is always there first. */
static void kms_until_near(void)
{
    uint64_t now, until = kms_spread ? kms_returned_ns + fb_period_ns + KMS_STEP_US * 1000u : clock_ns() + 100000000u;
    while (kms_pending >= 0 && kms_thread_on && (now = clock_ns()) < until) {
        uint64_t left = until - now;
        kms_wait_for(left < 100000000u ? (long)left : 100000000);
    }
}

/* (locked) Is there room to give up the frame of slack? Taken back at once, given up after a calm stretch. */
static void kms_judge(uint64_t now)
{
    unsigned period = (unsigned)(fb_period_ns / 1000u), work;
    if (!kms_low || !fb_vsync || !kms_returned_ns) {
        kms_tight = 0;
        return;
    }
    work = (unsigned)((now - kms_returned_ns) / 1000u);
    if (work > kms_work_us)
        kms_work_us = work;
    if (kms_tight && work + KMS_MARGIN_BACK_US > period) {
        kms_tight = 0;
        kms_switches++;
        kms_calm = kms_work_us = 0;
    } else if (++kms_calm >= KMS_CALM) {
        if (!kms_tight && kms_work_us + KMS_MARGIN_US < period) {
            kms_tight = 1;
            kms_switches++;
        }
        kms_calm = kms_work_us = 0;
    }
}

static void kms_end_frame(int page);

static void kms_end(int page)
{
    pthread_mutex_lock(&kms_lock);
    kms_judge(clock_ns());
    kms_from[page] = kms_returned_ns;
    kms_end_frame(page);
    if (kms_tight) {
        kms_tight_frames++;
        kms_until_near();
    }
    kms_returned_ns = clock_ns();
    pthread_mutex_unlock(&kms_lock);
}

/* (locked) */
static void kms_end_frame(int page)
{
    if (kms_pending < 0) {
        if (kms_flip(page))
            kms_pending = page;
        else if (kms_set(&kms_mode, page))    /* (a flip refused: shown at once) */
            kms_shown = page;
    } else {
        kms_queued = page;
        /* Paced by the panel: the present call returns when this frame has gone to the flip (the refresh before it
         * came), so the caller sees the panel's spacing (plat_sdl.c keeps the display as the pace only when the
         * present call takes up the frame's time). Waiting in kms_begin instead gave the same frames, but the
         * present call returned at once and after half a second the game fell back to its own clock. */
        while (fb_vsync && kms_queued >= 0 && kms_thread_on) {
            if (kms_wait() != 0)
                break;
        }
    }
}

static void kms_close(void)
{
    sigset_t leave, before;
    if (!kms_on)
        return;
    if (__atomic_exchange_n(&kms_leaving, 1, __ATOMIC_SEQ_CST)) {
        nap(3000);                              /* the panel's thread is closing and ends the process */
        return;
    }
    /* The order matters (see fb_signal): the thread stops, the pending flip completes, the menu comes back with
     * no signal able to cut it, two refreshes pass, and only then are the buffers freed. */
    leave_signals(&leave);
    pthread_sigmask(SIG_BLOCK, &leave, &before);
    kms_thread_on = 0;
    pthread_join(kms_thread, NULL);
    fprintf(stderr, "kms: %lu frames replaced before the panel showed them\n", kms_replaced);
    {
        unsigned long all = 0, sum = 0, upto = 0;
        int p50 = -1, p95 = -1;
        for (int i = 0; i < KMS_AGES; i++) {
            all += kms_age[i];
            sum += kms_age[i] * (unsigned long)i;
        }
        for (int i = 0; i < KMS_AGES && all; i++) {
            upto += kms_age[i];
            if (p50 < 0 && upto * 2 >= all) p50 = i;
            if (p95 < 0 && upto * 20 >= all * 19) p95 = i;
        }
        if (all)
            fprintf(stderr, "kms: from the buttons to the panel: %lu frames, mean %.1f ms, p50 %d, p95 %d; %lu refreshes repeated a "
                    "picture; low latency %s, %lu frames without slack, %lu changes\n", all, (double)sum / (double)all, p50, p95,
                    kms_repeats, kms_low ? "on" : "off", kms_tight_frames, kms_switches);
    }
    {
        int restored = kms_restore();
        fprintf(stderr, "kms: closed; menu %s, flips pending %d\n", restored ? "back" : "not back", kms_flying);
        kms_release(restored);
    }
    __atomic_store_n(&kms_closed, 1, __ATOMIC_SEQ_CST);
    kms_on = 0;
    pthread_sigmask(SIG_SETMASK, &before, NULL);    /* (a soft reset starts the program again: the mask is kept) */
}
#else
enum { KMS_BUFFERS = 2 };
static const int kms_on = 0;
static int kms_open(void) { return 0; }
static int kms_begin(void) { return 0; }
static void kms_end(int page) { (void)page; }
static void kms_close(void) {}
static void kms_crash_close(void) {}
static int kms_guards(void) { return 0; }
static struct { uint8_t *map; } kms_buf[1];
#endif

#ifdef SS_KMS_BUILD
static unsigned kms_mode_width(void) { return kms_mode.hdisplay; }
static unsigned kms_mode_height(void) { return kms_mode.vdisplay; }
static unsigned kms_pitch(void) { return kms_buf[0].pitch; }
#else
static unsigned kms_mode_width(void) { return 0; }
static unsigned kms_mode_height(void) { return 0; }
static unsigned kms_pitch(void) { return 0; }
#endif

/* A signal while the mode changes waits until the game can leave in order; the panel's thread never takes one. */
static sigset_t open_mask;
static int open_masked;
static int kms_open_quietly(void)
{
    sigset_t leave;
    leave_signals(&leave);
    open_masked = pthread_sigmask(SIG_BLOCK, &leave, &open_mask) == 0;
    return kms_open();
}

static void open_unmask(void)
{
    if (open_masked)
        pthread_sigmask(SIG_SETMASK, &open_mask, NULL);
    open_masked = 0;
}

/* ---- the framebuffer ---- */
static uint8_t *page_base(int page)
{
    if (kms_on)
        return kms_buf[page].map;
    if (fb_shadow)
        return fb_shadow;
    return fb_map + (size_t)(fb_pages > 1 ? (uint32_t)page * fb_var.yres : fb_var.yoffset) * fb_fix.line_length
        + (size_t)fb_var.xoffset * (size_t)fb_bytes;
}

static void clear_rect(uint8_t *base, int x, int y, int w, int h)
{
    for (int row = 0; row < h; row++)
        memset(base + (size_t)(y + row) * fb_fix.line_length + (size_t)x * (size_t)fb_bytes, 0, (size_t)w * (size_t)fb_bytes);
}

static int parse_mode(const char *text, unsigned *w, unsigned *h, unsigned *bpp)
{
    unsigned a, b, c = 16;
    int n = text ? sscanf(text, "%ux%ux%u", &a, &b, &c) : 0;
    if (n < 2 || !a || !b || a > 8192 || b > 8192 || (c != 16 && c != 32))
        return 0;
    *w = a; *h = b; *bpp = c;
    return 1;
}

static int fb_open(void)
{
    const char *path = getenv("SS_FBDEV"), *text;
    struct stat st;
    int fd;
    uint64_t row_end, map_size;
    if (ss_fb_active())
        return 1;
    if (!path || !*path)
        return 0;
    text = getenv("SS_KMS");
    if (!(text && text[0] == '0') && stat(path, &st) == 0 && !S_ISREG(st.st_mode) && kms_open_quietly()) {
        memset(&fb_var, 0, sizeof fb_var);
        memset(&fb_fix, 0, sizeof fb_fix);
        fb_var.xres = fb_var.xres_virtual = kms_mode_width();
        fb_var.yres = fb_var.yres_virtual = kms_mode_height();
        fb_var.bits_per_pixel = 32;
        fb_var.red.offset = 16;
        fb_fix.line_length = kms_pitch();
        fb_bytes = 4;
        fb_format = SS_FB_XRGB8888;
        fb_pages = KMS_BUFFERS;
        fb_map = kms_buf[0].map;
        fb_map_size = 0;
        fd = -1;
        goto ready;
    }
    fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) != 0) {
        fprintf(stderr, "fbdev: cannot open %s: %s\n", path, strerror(errno));
        if (fd >= 0) close(fd);
        return 0;
    }
    memset(&fb_var, 0, sizeof fb_var);
    memset(&fb_fix, 0, sizeof fb_fix);
    fb_is_file = S_ISREG(st.st_mode);
    if (fb_is_file) {
        /* a file stands for the panel in tests: 640x480 RGB565 unless SS_FBDEV_MODE says otherwise */
        unsigned w = 640, h = 480, bpp = 16;
        if (getenv("SS_FBDEV_MODE") && !parse_mode(getenv("SS_FBDEV_MODE"), &w, &h, &bpp))
            fprintf(stderr, "fbdev: SS_FBDEV_MODE is WxHxBPP (16 or 32): 640x480x16 used\n");
        fb_var.xres = fb_var.xres_virtual = w;
        fb_var.yres = fb_var.yres_virtual = h;
        fb_var.bits_per_pixel = bpp;
        fb_var.red.offset = bpp == 16 ? 11 : 16;
        fb_var.green.offset = bpp == 16 ? 5 : 8;
        fb_fix.line_length = w * bpp / 8;
        fb_fix.smem_len = fb_fix.line_length * h;
        if ((uint64_t)st.st_size < fb_fix.smem_len && ftruncate(fd, fb_fix.smem_len) != 0) {
            fprintf(stderr, "fbdev: cannot size %s: %s\n", path, strerror(errno));
            close(fd);
            return 0;
        }
    } else if (ioctl(fd, FBIOGET_VSCREENINFO, &fb_var) != 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fb_fix) != 0) {
        fprintf(stderr, "fbdev: %s is not a framebuffer: %s\n", path, strerror(errno));
        close(fd);
        return 0;
    }
    if (fb_var.bits_per_pixel != 16 && fb_var.bits_per_pixel != 32) {
        fprintf(stderr, "fbdev: %s has %u bits per pixel; only 16 and 32 are drawn\n", path, fb_var.bits_per_pixel);
        close(fd);
        return 0;
    }
    fb_bytes = (int)fb_var.bits_per_pixel / 8;
    fb_format = fb_bytes == 2 ? (fb_var.red.offset == 0 ? SS_FB_BGR565 : SS_FB_RGB565)
                              : (fb_var.red.offset == 0 ? SS_FB_XBGR8888 : SS_FB_XRGB8888);
    row_end = ((uint64_t)fb_var.xoffset + fb_var.xres) * (uint64_t)fb_bytes;
    map_size = (uint64_t)fb_fix.line_length * fb_var.yres_virtual;
    if (fb_fix.smem_len && map_size > fb_fix.smem_len)
        map_size = fb_fix.smem_len;
    if (!fb_var.xres || !fb_var.yres || fb_var.xres > 8192 || fb_var.yres > 8192 || row_end > fb_fix.line_length
        || (uint64_t)fb_var.yoffset + fb_var.yres > fb_var.yres_virtual
        || ((uint64_t)fb_var.yoffset + fb_var.yres - 1) * fb_fix.line_length + row_end > map_size) {
        fprintf(stderr, "fbdev: %s has an unusable geometry (%ux%u, virtual %ux%u, line %u)\n", path, fb_var.xres, fb_var.yres,
                fb_var.xres_virtual, fb_var.yres_virtual, fb_fix.line_length);
        close(fd);
        return 0;
    }
    fb_first_yoffset = fb_var.yoffset;
    text = getenv("SS_FB_FLIP");
    fb_pages = !fb_is_file && !(text && text[0] == '0') && fb_var.yres_virtual >= 2 * fb_var.yres && fb_var.xoffset == 0
        && (uint64_t)fb_fix.line_length * 2 * fb_var.yres <= map_size ? 2 : 1;
    fb_shown = fb_pages > 1 && fb_var.yoffset >= fb_var.yres;
    fb_map_size = (size_t)map_size;
    fb_map = mmap(NULL, fb_map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fb_map == MAP_FAILED) {
        fb_map = NULL;
        fb_pages = 1;
        fb_shadow = calloc(fb_var.yres, fb_fix.line_length);
        if (!fb_shadow) {
            close(fd);
            return 0;
        }
        fprintf(stderr, "fbdev: %s cannot be mapped (%s): written instead\n", path, strerror(errno));
    }
    fb_fd = fd;
ready:
    text = getenv("SS_FB_VIEW");
    fb_view = text && atoi(text) > 0 ? atoi(text) : VIEW_DEFAULT;
    if (fb_view < VIEW_MIN) fb_view = VIEW_MIN;
    if (fb_view > VIEW_MAX) fb_view = VIEW_MAX;
    if (fb_view > (int)fb_var.xres && (int)fb_var.xres >= VIEW_MIN) fb_view = (int)fb_var.xres;
    fb_view &= ~1;
    /* the refresh is waited for unless SS_FB_VSYNC=0 (a file has none); ss_fb_refresh decides whether it can be */
    fb_vsync = !fb_is_file && !(getenv("SS_FB_VSYNC") && getenv("SS_FB_VSYNC")[0] == '0');
    fb_shot_at = fb_shot_until = getenv("SS_FB_SHOT") ? strtoul(getenv("SS_FB_SHOT"), NULL, 10) : 0;
    if (fb_shot_at && strchr(getenv("SS_FB_SHOT"), ':'))
        fb_shot_until = strtoul(strchr(getenv("SS_FB_SHOT"), ':') + 1, NULL, 10);
    {
        int scale_x = (int)fb_var.xres / fb_view, scale_y = (int)fb_var.yres / PICTURE_H;
        fprintf(stderr, "fbdev: %s %ux%u, %u bpp, line %u, scale %d, view %d%s%s\n", path, fb_var.xres, fb_var.yres, fb_var.bits_per_pixel,
                fb_fix.line_length, scale_x < scale_y ? scale_x : scale_y, fb_view, kms_on ? ", 3 buffers by KMS" : fb_pages > 1 ? ", 2 pages" : "",
                fb_is_file ? ", file" : "");
    }
    /* the whole screen once: from then on a picture alone writes only itself and the borders stay black */
    for (int page = 0; page < fb_pages; page++)
        clear_rect(page_base(page), 0, 0, (int)fb_var.xres, (int)fb_var.yres);
    if (fb_shadow && pwrite(fb_fd, fb_shadow, (size_t)fb_fix.line_length * fb_var.yres,
                            (off_t)fb_var.yoffset * fb_fix.line_length) < 0)
        fprintf(stderr, "fbdev: cannot write %s: %s\n", path, strerror(errno));
    fb_dirty = 0;
    if (!fb_is_file) {
        static const int signals[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
        console_graphics();
        for (unsigned i = 0; i < sizeof signals / sizeof signals[0]; i++) {
            struct sigaction old;
            /* a handler already there (the host's crash report) stays: it restores the console itself */
            if (sigaction(signals[i], NULL, &old) == 0 && (old.sa_flags & SA_SIGINFO ? old.sa_sigaction != NULL
                                                                                      : old.sa_handler != SIG_DFL))
                continue;
            signal(signals[i], i < 4 ? quit_signal : fatal_signal);     /* the first four ask to leave */
        }
    }
    atexit(ss_fb_close);
    return 1;
}

int ss_fb_open(void)
{
    int opened;
    signal(SIGPIPE, SIG_IGN);           /* the log's reader may end first: a line must not end the game with the panel taken */
    opened = fb_open();
    open_unmask();
    return opened;
}

static void write_shot(int page)
{
    FILE *file = fopen("shiningsource_fb.raw", fb_presented == fb_shot_at ? "wb" : "ab");
    const uint8_t *base = page_base(page);
    size_t row = (size_t)fb_var.xres * (size_t)fb_bytes;
    for (unsigned y = 0; file && y < fb_var.yres; y++)
        fwrite(base + (size_t)y * fb_fix.line_length, 1, row, file);
    if (file)
        fclose(file);
    fprintf(stderr, "fbdev: frame %lu %s shiningsource_fb.raw (%ux%u, %u bpp, rows packed)\n", fb_presented,
            file ? "written to" : "could not be written to", fb_var.xres, fb_var.yres, fb_var.bits_per_pixel);
}

static uint64_t clock_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

static int wait_refresh(void)
{
    __u32 screen = 0;
    return ioctl(fb_fd, FBIO_WAITFORVSYNC, &screen) == 0;
}

/* The panel's refresh rate in Hz, measured once over a few waits for it; 0 when it cannot be waited for (no
 * FBIO_WAITFORVSYNC, SS_FB_VSYNC=0, a file) or the waits are not regular. From then on every frame waits for the
 * refresh before it is written (one page: the frame is written while the panel shows the top rows, ahead of the
 * scan) only when this returned a rate; ss_fb_vsync(0) turns the waits off (a rate the game cannot follow). */
double ss_fb_refresh(void)
{
    uint64_t gaps[9], from;
    int n = 0;
    if (kms_on)
        return fb_vsync ? fb_refresh_hz : 0.0;
    if (fb_refresh_hz >= 0.0)
        return fb_refresh_hz;
    fb_refresh_hz = 0.0;
    if (!ss_fb_active() || !fb_vsync)
        return 0.0;
    if (!wait_refresh()) {
        fprintf(stderr, "fbdev: no wait for the refresh (%s): frames are paced by the clock alone\n", strerror(errno));
        fb_vsync = 0;
        return 0.0;
    }
    from = clock_ns();
    while (n < 9 && wait_refresh()) {
        uint64_t now = clock_ns();
        gaps[n++] = now - from;
        from = now;
    }
    for (int i = 1; i < n; i++)          /* the median: one late wake-up does not count */
        for (int j = i; j > 0 && gaps[j] < gaps[j - 1]; j--) {
            uint64_t t = gaps[j]; gaps[j] = gaps[j - 1]; gaps[j - 1] = t;
        }
    if (n < 9 || gaps[4] < 5000000u || gaps[4] > 50000000u || gaps[2] * 10 < gaps[6] * 9) {
        fprintf(stderr, "fbdev: the waits for the refresh are not regular (%d, median %.2f ms): no vsync\n", n,
                n ? gaps[n / 2] / 1e6 : 0.0);
        fb_vsync = 0;
        return 0.0;
    }
    fb_period_ns = gaps[4];
    fb_vblank_ns = from;
    fb_refresh_hz = 1e9 / (double)fb_period_ns;
    fprintf(stderr, "fbdev: the panel refreshes at %.2f Hz\n", fb_refresh_hz);
    return fb_refresh_hz;
}

void ss_fb_vsync(int on)
{
    fb_vsync = on && fb_period_ns;
}

void ss_fb_set_low_latency(int on)
{
#ifdef SS_KMS_BUILD
    pthread_mutex_lock(&kms_lock);
    kms_low = on;
    kms_calm = 0;
    kms_work_us = 0;
    pthread_mutex_unlock(&kms_lock);
#else
    (void)on;
#endif
}

/* The page to draw in: the hidden one when flipping. With one page, a wait for the refresh first; a frame that comes
 * more than a millisecond after the refresh it was meant for does not wait for the next one (that would show it a
 * whole refresh late and halve the rate): it is written at once, maybe parted near the top. */
static int frame_begin(void)
{
    if (kms_on)
        return kms_begin();
    if (fb_vsync && fb_period_ns && fb_pages == 1) {
        uint64_t now = clock_ns();
        if (fb_vblank_ns && now - fb_vblank_ns > fb_period_ns + 1000000u) {
            fb_vblank_ns += (now - fb_vblank_ns) / fb_period_ns * fb_period_ns;
            fb_vsync_missed++;
        } else if (wait_refresh()) {
            fb_vblank_ns = clock_ns();
            fb_vsync_waits++;
        } else {
            fprintf(stderr, "fbdev: the wait for the refresh failed (%s): frames are paced by the clock alone\n", strerror(errno));
            fb_vsync = 0;
        }
    }
    return fb_pages > 1 ? !fb_shown : 0;
}

static void frame_end(int page)
{
    if (kms_on) {
        kms_end(page);
        fb_presented++;
        if (fb_shot_at && fb_presented >= fb_shot_at && fb_presented <= fb_shot_until)
            write_shot(page);
        return;
    }
    if (fb_shadow && pwrite(fb_fd, fb_shadow, (size_t)fb_fix.line_length * fb_var.yres, (off_t)fb_var.yoffset * fb_fix.line_length) < 0) {
        static int told;
        if (!told++)
            fprintf(stderr, "fbdev: write failed: %s\n", strerror(errno));
    }
    if (fb_pages > 1) {
        struct fb_var_screeninfo pan = fb_var;
        pan.yoffset = (uint32_t)page * fb_var.yres;
        if (ioctl(fb_fd, FBIOPAN_DISPLAY, &pan) == 0) {
            fb_shown = page;
        } else {
            /* no flipping here: draw where the screen is from now on (this frame is not seen) */
            fprintf(stderr, "fbdev: page flipping refused (%s): one page\n", strerror(errno));
            fb_pages = 1;
            fb_var.yoffset = (uint32_t)fb_shown * fb_var.yres;
            fb_dirty = ~0u;
        }
    }
    fb_presented++;
    if (fb_shot_at && fb_presented >= fb_shot_at && fb_presented <= fb_shot_until)
        write_shot(fb_pages > 1 ? fb_shown : 0);
}

/* Rows of a frame of the panel's size, from its top down, that go over the next picture presented by a direct path:
 * what the renderer drew over the top of the picture (a notice, the status display), without composing the rest. */
static struct { const uint8_t *pixels; int pitch, rows; } fb_band;
static int fb_banded[KMS_BUFFERS];      /* per page: how many of its top rows hold a band */
static unsigned long fb_bands;

void ss_fb_band(const void *pixels, int pitch, int rows)
{
    fb_band.pixels = pixels;
    fb_band.pitch = pitch;
    fb_band.rows = rows < (int)fb_var.yres ? rows : (int)fb_var.yres;
}

/* Drawings that go over the next canvas (ss_fb_patch), and per page where it holds one, in the screen's pixels from
 * the canvas's top left corner. */
static struct ss_fb_patch fb_patch[2];
static int fb_patches;
static struct { int left, top, right, bottom; } fb_patched[KMS_BUFFERS];
static unsigned long fb_patched_frames;

void ss_fb_patch(const struct ss_fb_patch *patch)
{
    if (fb_patches < 2)
        fb_patch[fb_patches++] = *patch;
}

/* A page whose band is gone, or shorter than it was, or that holds a patch the next one does not cover, is written
 * whole again. `scale`: the canvas's; 0 for a picture without one, which takes no patches. */
static int band_left(int page, int scale)
{
    if (!scale)
        fb_patches = 0;
    return fb_banded[page] > fb_band.rows
        || (fb_patched[page].right > fb_patched[page].left
            && (!fb_patches || fb_patch[0].x * scale > fb_patched[page].left || fb_patch[0].y * scale > fb_patched[page].top
                || fb_patch[0].x * scale + fb_patch[0].w * fb_patch[0].zoom < fb_patched[page].right
                || fb_patch[0].y * scale + fb_patch[0].h * fb_patch[0].zoom < fb_patched[page].bottom));
}

static void band_write(int page)
{
    uint8_t *base = page_base(page);
    fb_banded[page] = fb_band.rows;
    if (!fb_band.rows)
        return;
    for (int y = 0; y < fb_band.rows; y++)
        ss_fb_row(base + (size_t)y * fb_fix.line_length, fb_format,
                  (const uint32_t *)(fb_band.pixels + (size_t)y * (size_t)fb_band.pitch), NULL, (int)fb_var.xres, 1, 1);
    fb_band.rows = 0;                   /* for one picture */
    fb_bands++;
}

int ss_fb_present_picture(const uint32_t *pixels, int width, int stride, const uint32_t *under)
{
    int scale, out_w, out_h, left, top, page;
    uint8_t *base;
    size_t row_bytes;
    if (!ss_fb_active() || width <= 0 || !pixels)
        return 0;
    scale = (int)fb_var.xres / width < (int)fb_var.yres / PICTURE_H ? (int)fb_var.xres / width : (int)fb_var.yres / PICTURE_H;
    if (scale < 1)
        return 0;
    out_w = width * scale;
    out_h = PICTURE_H * scale;
    left = ((int)fb_var.xres - out_w) / 2;
    top = ((int)fb_var.yres - out_h) / 2;
    if (width != fb_last_width || scale != fb_last_scale) {
        fb_dirty = ~0u;                 /* a narrower picture leaves the old one's edges: black again */
        fb_last_width = width;
        fb_last_scale = scale;
    }
    page = frame_begin();
    base = page_base(page);
    if (band_left(page, 0))
        fb_dirty |= 1u << page;
    fb_patched[page].right = fb_patched[page].left;
    if (fb_dirty & (1u << page)) {
        clear_rect(base, 0, 0, (int)fb_var.xres, top);
        clear_rect(base, 0, top + out_h, (int)fb_var.xres, (int)fb_var.yres - top - out_h);
        clear_rect(base, 0, top, left, out_h);
        clear_rect(base, left + out_w, top, (int)fb_var.xres - left - out_w, out_h);
        fb_dirty &= ~(1u << page);
    }
    row_bytes = (size_t)out_w * (size_t)fb_bytes;
    for (int y = 0; y < PICTURE_H; y++) {
        uint8_t *row = base + (size_t)(top + y * scale) * fb_fix.line_length + (size_t)left * (size_t)fb_bytes;
        ss_fb_row(row, fb_format, pixels + (size_t)y * (size_t)stride, under ? under + (size_t)y * (size_t)width : NULL, width, scale, 0);
        for (int k = 1; k < scale; k++)
            memcpy(row + (size_t)k * fb_fix.line_length, row, row_bytes);
    }
    fb_canvas[page].valid = 0;
    band_write(page);
    fb_fast++;
    frame_end(page);
    return 1;
}

/* The host's worker threads (runtime/android32/host.c), when the program has them: the canvas goes to the screen
 * in bands of rows, each on a free core. */
extern void ss_host_parallel(void (*work)(void *, int), void *context, int count) __attribute__((weak));
enum { CANVAS_BAND = 16 };
static struct {
    uint8_t *base;
    size_t line;
    int scale, full, canvas_w, canvas_h, stride, x, y, w, h;
    const uint32_t *decor, *pixels;
} canvas_job;

static void canvas_band(void *unused, int band)
{
    int from = band * CANVAS_BAND, to = from + CANVAS_BAND;
    (void)unused;
    if (to > canvas_job.canvas_h) to = canvas_job.canvas_h;
    ss_fb_canvas_rows(canvas_job.base, canvas_job.line, fb_format, canvas_job.scale, canvas_job.full, canvas_job.decor,
                      canvas_job.canvas_w, from, to, canvas_job.pixels, canvas_job.stride,
                      canvas_job.x, canvas_job.y, canvas_job.w, canvas_job.h);
}

/* The patches over the canvas just written, whose band (if any) is still in fb_band. */
static void patches_write(int page, int left, int top)
{
    struct ss_fb_ground ground = { .decor = canvas_job.decor, .pixels = canvas_job.pixels, .canvas_w = canvas_job.canvas_w,
                                   .scale = canvas_job.scale, .stride = canvas_job.stride,
                                   .x = canvas_job.x, .y = canvas_job.y, .w = canvas_job.w, .h = canvas_job.h };
    fb_patched[page].right = fb_patched[page].left;
    if (!fb_patches)
        return;
    if (fb_band.rows > top) {
        ground.composed_pitch = fb_band.pitch / 4;
        ground.composed_rows = fb_band.rows - top;
        ground.composed = (const uint32_t *)(fb_band.pixels + (size_t)top * (size_t)fb_band.pitch) + left;
    }
    for (int i = 0; i < fb_patches; i++)
        ss_fb_patch_write(canvas_job.base, canvas_job.line, fb_format, &ground, &fb_patch[i]);
    fb_patched[page].left = fb_patch[0].x * ground.scale;
    fb_patched[page].top = fb_patch[0].y * ground.scale;
    fb_patched[page].right = fb_patched[page].left + fb_patch[0].w * fb_patch[0].zoom;
    fb_patched[page].bottom = fb_patched[page].top + fb_patch[0].h * fb_patch[0].zoom;
    fb_patches = 0;                     /* for one picture */
    fb_patched_frames++;
}

int ss_fb_present_canvas(const uint32_t *decor, int canvas_w, int canvas_h, unsigned decor_id,
                         const uint32_t *pixels, int stride, int x, int y, int w, int h)
{
    int scale, left, top, page, full;
    if (!ss_fb_active() || !decor || canvas_w <= 0 || canvas_h <= 0)
        return 0;
    scale = (int)fb_var.xres / canvas_w < (int)fb_var.yres / canvas_h ? (int)fb_var.xres / canvas_w : (int)fb_var.yres / canvas_h;
    if (scale < 1)
        return 0;
    if (x < 0) { w += x; pixels -= x; x = 0; }
    if (y < 0) { h += y; pixels -= (ptrdiff_t)y * stride; y = 0; }
    if (x + w > canvas_w) w = canvas_w - x;
    if (y + h > canvas_h) h = canvas_h - y;
    if (w <= 0 || h <= 0 || !pixels)
        w = h = 0;
    left = ((int)fb_var.xres - canvas_w * scale) / 2;
    top = ((int)fb_var.yres - canvas_h * scale) / 2;
    page = frame_begin();
    if (band_left(page, scale))
        fb_dirty |= 1u << page;
    full = (fb_dirty >> page & 1) || !fb_canvas[page].valid || fb_canvas[page].id != decor_id
        || fb_canvas[page].canvas_w != canvas_w || fb_canvas[page].canvas_h != canvas_h || fb_canvas[page].scale != scale
        || fb_canvas[page].x != x || fb_canvas[page].y != y || fb_canvas[page].w != w || fb_canvas[page].h != h;
    if (full && (left > 0 || top > 0) && (fb_dirty >> page & 1)) {
        uint8_t *base = page_base(page);
        clear_rect(base, 0, 0, (int)fb_var.xres, top);
        clear_rect(base, 0, top + canvas_h * scale, (int)fb_var.xres, (int)fb_var.yres - top - canvas_h * scale);
        clear_rect(base, 0, top, left, canvas_h * scale);
        clear_rect(base, left + canvas_w * scale, top, (int)fb_var.xres - left - canvas_w * scale, canvas_h * scale);
    }
    canvas_job.base = page_base(page) + (size_t)top * fb_fix.line_length + (size_t)left * (size_t)fb_bytes;
    canvas_job.line = fb_fix.line_length;
    canvas_job.scale = scale;
    canvas_job.full = full;
    canvas_job.decor = decor;
    canvas_job.canvas_w = canvas_w;
    canvas_job.canvas_h = canvas_h;
    canvas_job.pixels = pixels;
    canvas_job.stride = stride;
    canvas_job.x = x; canvas_job.y = y; canvas_job.w = w; canvas_job.h = h;
    {
        int bands = (canvas_h + CANVAS_BAND - 1) / CANVAS_BAND;
        if (ss_host_parallel)
            ss_host_parallel(canvas_band, NULL, bands);
        else
            for (int band = 0; band < bands; band++)
                canvas_band(NULL, band);
    }
    fb_dirty &= ~(1u << page);
    fb_canvas[page].id = decor_id;
    fb_canvas[page].valid = 1;
    fb_canvas[page].canvas_w = canvas_w;
    fb_canvas[page].canvas_h = canvas_h;
    fb_canvas[page].scale = scale;
    fb_canvas[page].x = x;
    fb_canvas[page].y = y;
    fb_canvas[page].w = w;
    fb_canvas[page].h = h;
    fb_last_width = 0;                  /* a picture alone after this clears the screen first */
    if (full)
        fb_canvas_full++;
    {
        int rows = fb_band.rows;
        band_write(page);
        fb_band.rows = rows;            /* the patches are blended over it */
        patches_write(page, left, top);
        fb_band.rows = 0;
    }
    fb_fast++;
    frame_end(page);
    return 1;
}

void ss_fb_present_full(const void *pixels, int pitch, int w, int h)
{
    int page, left, top;
    uint8_t *base;
    if (!ss_fb_active() || !pixels || w <= 0 || h <= 0)
        return;
    page = frame_begin();
    base = page_base(page);
    if (w > (int)fb_var.xres) w = (int)fb_var.xres;
    if (h > (int)fb_var.yres) h = (int)fb_var.yres;
    left = ((int)fb_var.xres - w) / 2;
    top = ((int)fb_var.yres - h) / 2;
    if (left || top)
        clear_rect(base, 0, 0, (int)fb_var.xres, (int)fb_var.yres);
    for (int y = 0; y < h; y++)
        ss_fb_row(base + (size_t)(top + y) * fb_fix.line_length + (size_t)left * (size_t)fb_bytes, fb_format,
                  (const uint32_t *)((const uint8_t *)pixels + (size_t)y * (size_t)pitch), NULL, w, 1, 1);
    fb_banded[page] = 0;
    fb_patches = 0;
    fb_patched[page].right = fb_patched[page].left;
    fb_dirty |= 1u << page;             /* what was composed around the picture stays until cleared */
    fb_generic++;
    frame_end(page);
}

void ss_fb_close(void)
{
    if (!ss_fb_active())
        return;
    fprintf(stderr, "fbdev: %lu frames presented: %lu by the direct path (%lu with the canvas decor redrawn, %lu with a band over them, %lu with a patch), %lu composed\n",
            fb_presented, fb_fast, fb_canvas_full, fb_bands, fb_patched_frames, fb_generic);
    if (kms_on) {
        kms_close();
        console_restore();
        fb_map = NULL;
        return;
    }
    if (fb_period_ns)
        fprintf(stderr, "fbdev: %lu frames waited for the refresh, %lu came too late to wait\n", fb_vsync_waits, fb_vsync_missed);
    if (fb_pages > 1 && fb_var.yoffset != fb_first_yoffset) {
        struct fb_var_screeninfo pan = fb_var;
        pan.yoffset = fb_first_yoffset;
        ioctl(fb_fd, FBIOPAN_DISPLAY, &pan);
    }
    console_restore();
    if (fb_map)
        munmap(fb_map, fb_map_size);
    free(fb_shadow);
    fb_map = fb_shadow = NULL;
    close(fb_fd);
    fb_fd = -1;
}

/* ---- raw evdev input ----
 * For when SDL finds neither a controller nor a keyboard (the offscreen video driver reads no keyboard, and a
 * handheld's built-in buttons may be a gpio-keys device SDL does not take for a joystick). Every
 * /dev/input/event* with keys or a pad is read, without blocking. Keys go through a table, which SS_EVDEV_MAP
 * changes: "code=button,..." with the Linux code in decimal or 0x hex and the button one of a b select start
 * right left up down r l menu none. ABS_X/ABS_Y and ABS_HAT0X/ABS_HAT0Y are the directions. SS_INPUT_LOG=1 writes
 * every device and event to stderr. */
enum { EVDEV_MAX = 16, MAP_MAX = 96, BIT_NONE = -1, BIT_MENU = 10 };
static const char *const button_names[] = { "a", "b", "select", "start", "right", "left", "up", "down", "r", "l", "menu" };
static struct { uint16_t code; int8_t bit; } key_map[MAP_MAX] = {
    { KEY_UP, 6 }, { KEY_DOWN, 7 }, { KEY_LEFT, 5 }, { KEY_RIGHT, 4 },
    { BTN_DPAD_UP, 6 }, { BTN_DPAD_DOWN, 7 }, { BTN_DPAD_LEFT, 5 }, { BTN_DPAD_RIGHT, 4 },
    { BTN_EAST, 0 }, { BTN_SOUTH, 1 }, { BTN_TL, 9 }, { BTN_TR, 8 }, { BTN_TL2, 9 }, { BTN_TR2, 8 },
    { BTN_SELECT, 2 }, { BTN_START, 3 }, { BTN_MODE, BIT_MENU },
    { KEY_X, 0 }, { KEY_Z, 1 }, { KEY_C, 9 }, { KEY_V, 8 }, { KEY_ENTER, 3 }, { KEY_RIGHTSHIFT, 2 }, { KEY_ESC, BIT_MENU },
    { KEY_LEFTCTRL, 0 }, { KEY_LEFTALT, 1 }, { KEY_SPACE, 2 }, { KEY_PAGEUP, 9 }, { KEY_PAGEDOWN, 8 },
};
static int key_map_count = 29;
static struct evdev {
    int fd, number;
    int axis_min[4], axis_max[4], axis[4];          /* ABS_X, ABS_Y, ABS_HAT0X, ABS_HAT0Y */
    int logged[ABS_CNT];
    unsigned keys;                                  /* the mapped buttons this device holds */
    uint8_t held[KEY_CNT / 8 + 1];
} devices[EVDEV_MAX];
static int device_count, evdev_log;

static int map_bit(unsigned code)
{
    for (int i = 0; i < key_map_count; i++)
        if (key_map[i].code == code)
            return key_map[i].bit;
    return BIT_NONE;
}

static void read_map(const char *text)
{
    while (text && *text) {
        char *end, name[16];
        unsigned long code = strtoul(text, &end, 0);
        size_t length;
        int bit = -2, i;
        if (end == text || *end != '=')
            break;
        text = end + 1;
        length = strcspn(text, ",");
        if (length < sizeof name) {
            memcpy(name, text, length);
            name[length] = 0;
            if (!strcmp(name, "none")) bit = BIT_NONE;
            for (i = 0; i < (int)(sizeof button_names / sizeof button_names[0]); i++)
                if (!strcmp(name, button_names[i])) bit = i;
        }
        if (bit == -2 || code >= KEY_CNT) {
            fprintf(stderr, "evdev: SS_EVDEV_MAP entry %lu=%.*s not understood\n", code, (int)length, text);
        } else {
            for (i = 0; i < key_map_count && key_map[i].code != code; i++) {}
            if (i == key_map_count && key_map_count < MAP_MAX)
                key_map_count++;
            if (i < key_map_count) {
                key_map[i].code = (uint16_t)code;
                key_map[i].bit = (int8_t)bit;
            }
        }
        text += length;
        if (*text == ',')
            text++;
    }
}

#define BIT_SET(array, n) ((array)[(n) / (8 * sizeof *(array))] >> ((n) % (8 * sizeof *(array))) & 1)

int ss_evdev_start(void)
{
    static int started;
    const char *text = getenv("SS_EVDEV");
    if (started)
        return device_count;
    started = 1;
    if (text && text[0] == '0')
        return 0;
    evdev_log = getenv("SS_INPUT_LOG") && getenv("SS_INPUT_LOG")[0] == '1';
    read_map(getenv("SS_EVDEV_MAP"));
    for (int number = 0; number < 64 && device_count < EVDEV_MAX; number++) {
        char path[32], name[128] = "?";
        unsigned long types[EV_MAX / (8 * sizeof(long)) + 1] = { 0 }, keys[KEY_CNT / (8 * sizeof(long)) + 1] = { 0 },
                      axes[ABS_CNT / (8 * sizeof(long)) + 1] = { 0 };
        struct input_id id = { 0 };
        struct evdev *device = &devices[device_count];
        int fd, mapped = 0, pad = 0;
        snprintf(path, sizeof path, "/dev/input/event%d", number);
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
        ioctl(fd, EVIOCGID, &id);
        ioctl(fd, EVIOCGBIT(0, sizeof types), types);
        if (BIT_SET(types, EV_KEY))
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
        if (BIT_SET(types, EV_ABS))
            ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes);
        for (int i = 0; i < key_map_count; i++)
            mapped += key_map[i].bit != BIT_NONE && BIT_SET(keys, key_map[i].code);
        memset(device, 0, sizeof *device);
        for (int a = 0; a < 4; a++) {
            static const int codes[4] = { ABS_X, ABS_Y, ABS_HAT0X, ABS_HAT0Y };
            struct input_absinfo info;
            if (BIT_SET(axes, codes[a]) && ioctl(fd, EVIOCGABS(codes[a]), &info) == 0 && info.maximum > info.minimum) {
                device->axis_min[a] = info.minimum;
                device->axis_max[a] = info.maximum;
                device->axis[a] = info.value;
                pad = 1;
            }
        }
        if (evdev_log || mapped || pad)
            fprintf(stderr, "evdev: %s \"%s\" bus %04x vendor %04x product %04x version %04x: %d mapped keys%s%s\n", path, name,
                    id.bustype, id.vendor, id.product, id.version, mapped, pad ? ", directions" : "",
                    mapped || pad ? "" : ", not used");
        if (!mapped && !pad) {
            close(fd);
            continue;
        }
        device->fd = fd;
        device->number = number;
        for (int a = 0; a < ABS_CNT; a++)
            device->logged[a] = 1 << 30;
        device_count++;
    }
    fprintf(stderr, "evdev: reading %d device%s directly\n", device_count, device_count == 1 ? "" : "s");
    return device_count;
}

static unsigned axis_bits(const struct evdev *device)
{
    unsigned bits = 0;
    for (int a = 0; a < 4; a++) {
        int range = device->axis_max[a] - device->axis_min[a], middle = device->axis_min[a] + range / 2;
        if (range <= 0)
            continue;
        if (device->axis[a] > middle + range / 4)
            bits |= a & 1 ? 1u << 7 : 1u << 4;             /* down, right */
        if (device->axis[a] < middle - range / 4)
            bits |= a & 1 ? 1u << 6 : 1u << 5;             /* up, left */
    }
    return bits;
}

unsigned ss_evdev_poll(void)
{
    unsigned bits = 0;
    for (int d = 0; d < device_count; d++) {
        struct evdev *device = &devices[d];
        struct input_event events[32];
        ssize_t got;
        if (device->fd < 0)
            continue;
        while ((got = read(device->fd, events, sizeof events)) > 0) {
            for (int i = 0; i < (int)(got / (ssize_t)sizeof events[0]); i++) {
                const struct input_event *e = &events[i];
                if (e->type == EV_KEY && e->code < KEY_CNT && e->value != 2) {
                    int bit = map_bit(e->code);
                    if (e->value)
                        device->held[e->code / 8] |= (uint8_t)(1 << (e->code % 8));
                    else
                        device->held[e->code / 8] &= (uint8_t)~(1 << (e->code % 8));
                    if (evdev_log)
                        fprintf(stderr, "evdev: event%d key %u (0x%x) %s -> %s\n", device->number, e->code, e->code,
                                e->value ? "down" : "up", bit >= 0 ? button_names[bit] : "nothing");
                } else if (e->type == EV_ABS && e->code < ABS_CNT) {
                    int a = e->code == ABS_X ? 0 : e->code == ABS_Y ? 1 : e->code == ABS_HAT0X ? 2 : e->code == ABS_HAT0Y ? 3 : -1;
                    unsigned before = axis_bits(device);
                    if (a >= 0)
                        device->axis[a] = e->value;
                    if (evdev_log) {
                        int last = device->logged[e->code], step = a >= 0 && device->axis_max[a] - device->axis_min[a] > 8
                            ? (device->axis_max[a] - device->axis_min[a]) / 8 : 1;
                        if (axis_bits(device) != before || last == 1 << 30 || e->value - last >= step || last - e->value >= step) {
                            device->logged[e->code] = e->value;
                            fprintf(stderr, "evdev: event%d axis %u value %d%s\n", device->number, e->code, e->value,
                                    a >= 0 ? " (direction)" : "");
                        }
                    }
                }
            }
        }
        if (got < 0 && errno != EAGAIN && errno != EINTR) {
            fprintf(stderr, "evdev: event%d is gone: %s\n", device->number, strerror(errno));
            close(device->fd);
            device->fd = -1;
            continue;
        }
        device->keys = 0;
        for (int i = 0; i < key_map_count; i++)
            if (key_map[i].bit != BIT_NONE && (device->held[key_map[i].code / 8] >> (key_map[i].code % 8) & 1))
                device->keys |= 1u << key_map[i].bit;
        bits |= device->keys | axis_bits(device);
    }
    return bits;
}

#else
typedef int ss_fbdev_linux_unused;      /* ISO C wants something in a translation unit */
#endif
