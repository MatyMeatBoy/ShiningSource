/* The table of services the 64-bit host gives the game image.
 *
 * The image is 64-bit code with 32-bit pointers; the host is an ordinary 64-bit program linked below 4 GiB, so
 * each entry is the 32-bit address of a host function. Every function uses the System V calling convention
 * on every operating system, and takes pointers as 32-bit integers. Add entries at the end only.
 */
#ifndef SS_BRIDGE_H
#define SS_BRIDGE_H
#include <stdint.h>

enum {
    SS_B_VERSION,           /* uint32_t (void)                                   table version, checked at start */
    SS_B_WRITE,             /* int (int handle, u32 data, u32 size)              1 = stdout, 2 = stderr, else a file */
    SS_B_OPEN,              /* int (u32 path, u32 mode)                          0 on failure */
    SS_B_READ,              /* int (int handle, u32 data, u32 size) */
    SS_B_CLOSE,             /* int (int handle) */
    SS_B_REMOVE,            /* int (u32 path) */
    SS_B_RENAME,            /* int (u32 from, u32 to) */
    SS_B_GETENV,            /* int (u32 name, u32 out, u32 capacity)             length, or -1 if not set */
    SS_B_EXIT,              /* void (int code) */
    SS_B_VIDEO_INIT,        /* int (u32 title) */
    SS_B_PRESENT,           /* u32 (u32 pixels, int width)                       returns the held buttons */
    SS_B_AUDIO,             /* void (u32 samples, int frames) */
    SS_B_STACK_ALLOC,       /* u32 (u32 size)                                    low memory for a coroutine stack */
    SS_B_STACK_FREE,        /* void (u32 base, u32 size) */
    SS_B_STACK_BOUNDS,      /* void (u32 low, u32 high)                          tell the system which stack runs now */
    SS_B_POW, SS_B_SIN, SS_B_COS, SS_B_FMOD,    /* double (double[, double]) */
    SS_B_VIEW_WIDTH,        /* int (void)                                        picture width that fills the window */
    SS_B_PUMP,              /* void (void) */
    SS_B_NET_OPEN,          /* int (u32 host, int port) */
    SS_B_NET_SEND,          /* int (u32 data, int size) */
    SS_B_NET_RECV,          /* int (u32 data, int capacity) */
    SS_B_NET_WAIT,          /* void (int milliseconds) */
    SS_B_NET_FAREWELL,      /* void (u32 data, int size) */
    SS_B_TICKS,             /* u32 (void)                                        milliseconds */
    SS_B_STATUS,            /* void (u32 text) */
    SS_B_OVERLAY,           /* void (int darkness, u32 text) */
    SS_B_ACHIEVEMENTS,      /* void (int run_flags)                              once per frame; SS_RUN_* of runtime.h */
    SS_B_OPTION_HOOK,       /* void (u32 function)                               the image's int (int which, int value), SS_OPTION_* */
    SS_B_PARALLEL,          /* void (u32 function, u32 context, int count)      run the image's void (u32 context, int index)
                                                                                    for every index on the host's cores; 0: none */
    SS_B_COUNT
};
#define SS_BRIDGE_VERSION 7u

/* The one way from the host into the image: the options menu lives in the host (the platform's window) and what
 * it changes or asks lives in the game image. The image hands the host this function when it starts. */
enum {
    SS_OPTION_SMOOTH,       /* ss_frame_set_smooth(value) */
    SS_OPTION_VIEW,         /* ss_frame_set_view(value) */
    SS_OPTION_SKIP,         /* ss_skip_set_enabled(value) */
    SS_OPTION_ONLINE,       /* returns ss_net_active() */
    SS_OPTION_HUD,          /* ss_frame_set_hud(value) */
    SS_OPTION_REMOTE_SFX,   /* ss_remote_sfx_set_enabled(value) */
    SS_OPTION_COUCH_CAN_ADD,/* ss_net_couch_can_add() */
    SS_OPTION_GBA_ADDRESS,  /* the host's address of the GBA address `value` (the achievements read the work RAMs where
                               a rebased image keeps them); an image without the option answers 0 */
    SS_OPTION_QOL_TOWN_SPAWN, /* ss_qol_set_town_spawn(value) */
    SS_OPTION_QOL_STASH,    /* ss_qol_set_stash(value) */
    SS_OPTION_BOSS_SUMMONS, /* ss_set_fix_boss_summons(value) */
    SS_OPTION_QOL_EVADE_FIX,/* ss_qol_set_evade_fix(value) */
    SS_OPTION_QOL_COUNTER_FIX,/* ss_qol_set_counter_fix(value) */
    SS_OPTION_QOL_NEXT_EXP,/* ss_qol_set_next_exp(value) */
    SS_OPTION_QOL_QUICK_SWAP,/* ss_qol_set_quick_swap(value) */
    SS_OPTION_QOL_FORGE,/* ss_qol_set_forge(value) */
    SS_OPTION_QOL_FAST_DIALOGS,/* ss_qol_set_fast_dialogs(value) */
    SS_OPTION_QOL_CARDS,/* ss_qol_set_cards(value) */
    SS_OPTION_QOL_LEVEL_CAP /* ss_qol_set_level_cap(value) */
};

extern const uint32_t *ss_bridge;
#define SS_HOST(index, type) ((type)(uintptr_t)ss_bridge[index])

#endif
