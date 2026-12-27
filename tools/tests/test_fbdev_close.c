/* The panel given back in order (runtime/plat/fbdev_linux.c), against a pretended DRM card: no mode set while a flip
 * is pending, the leaving signals blocked while the menu comes back, buffers freed last, one closer only.
 * cc -O1 -g -Iruntime/include -o /tmp/t tools/tests/test_fbdev_close.c -lpthread && for w in exit term hung late pipe crash threadcrash restart slack; do /tmp/t $w; done
 * With the host's saves, on a card that is slow to write (the guard must not cut one):
 * sed -n '/^static FILE \*files\[32\]/,/^static int b_getenv/{/^static int b_getenv/!p}' runtime/host64/host_linux.c > /tmp/saves.inc
 * cc -O1 -g -DSAVES_SOURCE='"/tmp/saves.inc"' -Iruntime/include -o /tmp/s tools/tests/test_fbdev_close.c -lpthread && for w in slowsave slowthrough unsaved; do (cd $(mktemp -d) && /tmp/s $w); done */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#if __has_include(<libdrm/drm.h>)
#include <libdrm/drm.h>
#else
#include <drm/drm.h>
#endif

enum { CARD = 77, MENU = 500 };
struct shared { int bad, menu, sets, freed, closed, saved, through; char why[200]; };
static struct shared *seen;
static int flip_pending, current = MENU, next_fb = 10;
static uint64_t flip_due, flip_data;
static int slow = 1;                    /* "slack": time runs this many times slower, so that a busy machine's delays weigh less */
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (t.tv_sec * 1000000000ull + t.tv_nsec) / slow; }
static int fake_gettime(clockid_t id, struct timespec *t) { uint64_t n = now_ns(); (void)id; t->tv_sec = n / 1000000000u; t->tv_nsec = n % 1000000000u; return 0; }
static int fake_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t)
{
    uint64_t n = (t->tv_sec * 1000000000ull + t->tv_nsec) * slow;
    struct timespec real = { n / 1000000000u, n % 1000000000u };
    return pthread_cond_timedwait(c, m, &real);
}
static void bad(const char *why) { if (!seen->bad++) snprintf(seen->why, sizeof seen->why, "%s", why); }

static int fake_ioctl(int fd, unsigned long what, ...)
{
    va_list list; void *arg;
    va_start(list, what); arg = va_arg(list, void *); va_end(list);
    if (fd != CARD) return -1;
    if (what == DRM_IOCTL_MODE_GETRESOURCES) {
        struct drm_mode_card_res *r = arg;
        if (r->connector_id_ptr) { *(uint32_t *)(uintptr_t)r->connector_id_ptr = 1; *(uint32_t *)(uintptr_t)r->crtc_id_ptr = 2; *(uint32_t *)(uintptr_t)r->encoder_id_ptr = 3; }
        r->count_connectors = r->count_crtcs = r->count_encoders = 1;
    } else if (what == DRM_IOCTL_MODE_GETCONNECTOR) {
        struct drm_mode_get_connector *c = arg;
        struct drm_mode_modeinfo m = { .clock = 25000, .hdisplay = 640, .htotal = 800, .vdisplay = 480, .vtotal = 525, .type = DRM_MODE_TYPE_PREFERRED };
        if (c->modes_ptr) *(struct drm_mode_modeinfo *)(uintptr_t)c->modes_ptr = m;
        c->count_modes = 1; c->connection = 1; c->encoder_id = 3;
    } else if (what == DRM_IOCTL_MODE_GETENCODER) ((struct drm_mode_get_encoder *)arg)->crtc_id = 2;
    else if (what == DRM_IOCTL_MODE_GETCRTC) { struct drm_mode_crtc *c = arg; c->fb_id = current; c->mode_valid = 1; c->mode.clock = 25000; c->mode.hdisplay = 640; c->mode.htotal = 800; c->mode.vdisplay = 480; c->mode.vtotal = 525; }
    else if (what == DRM_IOCTL_MODE_CREATE_DUMB) { struct drm_mode_create_dumb *c = arg; c->handle = next_fb; c->pitch = c->width * 4; c->size = c->pitch * c->height; }
    else if (what == DRM_IOCTL_MODE_ADDFB) ((struct drm_mode_fb_cmd *)arg)->fb_id = next_fb++;
    else if (what == DRM_IOCTL_MODE_PAGE_FLIP) {
        struct drm_mode_crtc_page_flip *f = arg;
        if (seen->menu) bad("a flip after the menu came back");
        if (flip_pending) { errno = EBUSY; return -1; }
        flip_data = f->user_data; current = f->fb_id; flip_due = (now_ns() / 16683000 + 1) * 16683000; flip_pending = 1;
    } else if (what == DRM_IOCTL_MODE_SETCRTC) {
        struct drm_mode_crtc *c = arg; sigset_t mask;
        seen->sets++;
        if (flip_pending) bad("a mode set over a pending flip");
        if (c->fb_id == MENU) {
            pthread_sigmask(SIG_BLOCK, NULL, &mask);
            if (!sigismember(&mask, SIGTERM) || !sigismember(&mask, SIGINT)) bad("the menu comes back with the signals open");
            if (seen->menu++) bad("the menu came back twice");
        }
        current = c->fb_id;
    } else if (what == DRM_IOCTL_MODE_RMFB || what == DRM_IOCTL_MODE_DESTROY_DUMB) { seen->freed++; if (current != MENU) bad("a buffer freed on screen"); }
    return 0;
}
static int fake_open(const char *path, int flags, ...) { return strcmp(path, "/dev/dri/card0") ? open("/nonexistent", flags) : CARD; }
static int fake_close(int fd) { if (fd != CARD) return close(fd); seen->closed++; if (flip_pending) bad("closed with a pending flip"); return 0; }
static void *fake_mmap(void *a, size_t n, int p, int f, int fd, off_t o) { return mmap(a, n, p, fd == CARD ? MAP_PRIVATE | MAP_ANONYMOUS : f, fd == CARD ? -1 : fd, fd == CARD ? 0 : o); }
static int fake_poll(struct pollfd *p, nfds_t n, int ms)
{
    uint64_t end = now_ns() + ms * 1000000ull; (void)p; (void)n;
    while (now_ns() < end) { if (flip_pending && now_ns() >= flip_due) return 1; usleep(300); }
    return 0;
}
static ssize_t fake_read(int fd, void *to, size_t n)
{
    struct drm_event_vblank e = { { DRM_EVENT_FLIP_COMPLETE, sizeof e } };
    if (fd != CARD) return read(fd, to, n);
    e.user_data = flip_data; e.tv_sec = flip_due / 1000000000u; e.tv_usec = flip_due / 1000 % 1000000u;
    memcpy(to, &e, sizeof e); flip_pending = 0; return sizeof e;
}
#define ioctl fake_ioctl
#define open fake_open
#define close fake_close
#define mmap fake_mmap
#define poll(p, n, ms) fake_poll(p, n, ms)
#define read fake_read
#define clock_gettime fake_gettime
#define pthread_cond_timedwait fake_timedwait
#ifndef FBDEV_SOURCE
#define FBDEV_SOURCE "../../runtime/plat/fbdev_linux.c"
#endif
#include FBDEV_SOURCE

#ifdef SAVES_SOURCE
/* The host's own file services; the card takes card_ms for each file it closes or writes through. */
#undef open
#undef close
#undef read
static int card_ms;
static int slow_fsync(int fd) { usleep(card_ms * 1000); seen->through++; return fsync(fd); }
static int slow_fclose(FILE *f) { usleep(card_ms * 1000); return fclose(f); }
#define PTR(a) ((void *)(uintptr_t)(a))
#define fsync slow_fsync
#define fclose slow_fclose
#include SAVES_SOURCE
#undef fsync
#undef fclose
static uint32_t low(const char *text)           /* the image's addresses have 32 bits */
{
    static char *next;
    char *at;
    if (!next) next = (mmap)(NULL, 0x20000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    at = next; next += strlen(text) + 1;
    return (uint32_t)(uintptr_t)strcpy(at, text);
}
/* One save as core/flash.c writes it: two sectors, each the whole file, put in place by its name. */
static void save_twice(char with)
{
    char text[2] = { with, 0 };
    uint32_t part = low("t.tmp"), whole = low("t.sav"), letter = low(text), mode = low("wb");
    for (int i = 0; i < 2; i++) { int f = b_open(part, mode); b_write(f, letter, 1); b_close(f); b_rename(part, whole); }
    seen->saved = 1;
}
#endif

static uint32_t picture[320 * 240];
static void frames(int n) { while (n--) { ss_fb_present_canvas(picture, 320, 240, 1, picture, 320, 0, 0, 320, 240); } }
static void *noise(void *pid) { for (int i = 0; i < 400; i++) { kill(*(pid_t *)pid, SIGTERM); usleep(500); } return NULL; }

/* The slack given up (low_latency=1): no frame of 33 ms, no picture repeated, and the calls end with their frame shown. */
static int slack(void)
{
    uint64_t last = 0, longest = 0, all = 0;
    int over = 0;
    if (!ss_fb_open() || !kms_on) return 99;
    ss_fb_vsync(1); ss_fb_set_low_latency(1);
    for (int i = 0; i < 300; i++) {
        usleep(6000 * slow);
        frames(1);
        uint64_t now = now_ns();
        if (i > 5) { uint64_t took = now - last; all += took; if (took > longest) longest = took; over += took > 20000000; }
        last = now;
    }
    printf("slack: longest frame %.1f ms, %d over 20 ms, mean %.2f; %lu repeated, %lu changes, %lu without slack, at the end %s\n",
           longest / 1e6, over, all / 294 / 1e6, kms_repeats, kms_switches, kms_tight_frames, kms_pending < 0 ? "shown" : "waiting");
    int failed = longest > 25000000 || kms_repeats || kms_switches != 1 || kms_pending >= 0;
    ss_fb_close();
    return failed;
}

int main(int argc, char **argv)
{
    const char *how = argc > 1 ? argv[1] : "exit";
    int status, failures = 0;
    seen = mmap(NULL, sizeof *seen, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    setenv("SS_FBDEV", "/dev/null", 1);
    setenv("SS_PEAKS", "1", 0);
    if (!strcmp(how, "slack")) { slow = 8; return slack(); }
    for (int round = 0; round < (strstr(how, "slow") ? 3 : 12); round++) {
        pid_t child;
        memset(seen, 0, sizeof *seen);
        fflush(stdout);
        if (!(child = fork())) {
            pthread_t t; pid_t me = getpid();
            freopen("/dev/null", "w", stderr);
            if (!ss_fb_open() || !kms_on) _exit(99);
            frames(20 + round * 3);
            usleep(round * 1500);
            if (!strcmp(how, "exit")) { pthread_create(&t, NULL, noise, &me); exit(0); }
            if (!strcmp(how, "restart")) { ss_fb_close(); sigset_t m; pthread_sigmask(SIG_BLOCK, NULL, &m); _exit(sigismember(&m, SIGTERM) ? 98 : 0); }
            if (!strcmp(how, "term")) { pthread_create(&t, NULL, noise, &me); for (;;) { frames(1); if (ss_fb_quit_asked()) exit(0); } }
            if (!strcmp(how, "hung")) { raise(SIGTERM); raise(SIGTERM); if (round & 1) { frames(1); pthread_mutex_lock(&kms_lock); } for (;;) sleep(1); }
            if (!strcmp(how, "late")) { raise(SIGTERM); frames(1); usleep(1940000 + round * 12000); exit(0); }     /* the game answers as the guard acts */
            if (!strcmp(how, "pipe")) { int p[2]; pipe(p); close(p[0]); dup2(p[1], 2); setvbuf(stderr, NULL, _IONBF, 0); raise(SIGTERM); fprintf(stderr, "leaving\n"); exit(0); }
            if (!strcmp(how, "crash")) { if (round & 1) pthread_mutex_lock(&kms_lock); frames(round & 1 ? 0 : 1); *(volatile int *)8 = 1; }
            if (!strcmp(how, "threadcrash")) { frames(1); pthread_kill(kms_thread, SIGSEGV); for (;;) frames(1); }
#ifdef SAVES_SOURCE
            if (!strcmp(how, "slowsave")) { card_ms = 1500; raise(SIGTERM); save_twice('n'); card_ms = 0; frames(1); exit(0); }     /* 3 s of saving, then it leaves by itself */
            if (!strcmp(how, "slowthrough")) { save_twice('n'); card_ms = 3000; raise(SIGTERM); exit(0); }                      /* the exit waits for the card */
            if (!strcmp(how, "unsaved")) { save_twice('n'); raise(SIGTERM); if (round & 1) pthread_mutex_lock(&kms_lock); for (;;) sleep(1); }     /* saved, then hung */
#endif
            _exit(97);
        }
        waitpid(child, &status, 0);
        int crash = strstr(how, "crash") != NULL, hung = !strcmp(how, "hung") || !strcmp(how, "unsaved");
        int late = !strcmp(how, "late") && WIFEXITED(status) && WEXITSTATUS(status) == 143;
        int ended = late ? 1 : crash ? WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV : WIFEXITED(status) && WEXITSTATUS(status) == (hung ? 143 : 0);
        if ((!strncmp(how, "slow", 4) || !strcmp(how, "unsaved")) && (!seen->saved || !seen->through || access("t.sav", R_OK) != 0)) seen->bad++;
        remove("t.sav");
        if (seen->bad || seen->menu != 1 || !ended || (!crash && !hung && !late && (seen->freed != 6 || seen->closed != 1))) {
            failures++;
            printf("saved %d, through %d; ", seen->saved, seen->through);
            printf("%s %d: status %x, menu %d, freed %d, closed %d, %s\n", how, round, status, seen->menu, seen->freed, seen->closed, seen->why);
        }
    }
    printf("%s: %s\n", how, failures ? "FAIL" : "ok");
    return failures != 0;
}
