/* Quality of life, experimental: buttons the console never had.
 *
 * The game only knows the console's ten buttons. The platform (or a test script) may report two more, above
 * them in the same mask: SS_KEY_L_BACK and SS_KEY_R_BACK, "step the L bar backwards" and "step the R bar
 * backwards" (a controller's triggers, see ss_plat_present). They are turned into things the game understands:
 *
 *   - the game is given the bar's own button (L or R) for as long as the extra one is held, so everything that
 *     button does still happens exactly as the game does it: the bar opens, its timer restarts, the sound plays,
 *     the same conditions forbid it;
 *   - and a flag says that the step this press causes goes the other way. The game asks for it at the one place
 *     where it moves the selection (games/<game>/port/patches.json), and there steps forwards (slots - 1) times
 *     instead of once. The result is a state the game can reach by itself, so nothing new has to be saved or
 *     sent to the other players.
 *
 * The flag is raised when the extra button starts giving the bar's button and stays up until the player holds
 * the real button, which is the only other way to cause a step. So it does not matter in which frame the game
 * notices the press.
 *
 * Who decides whether the option is on: the platform for its own buttons (it reports them only when on, see
 * ss_qol_set_bars) and SS_QOL_BARS=1 for a test script (ss_qol_scripted). With the option off, or no extra
 * button held, ss_qol_keys returns what it was given and the flags stay down: the game runs as it always did.
 */
#include "shiningsource/runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SS_REBASED
extern void *ss_host(uint32_t address);
static int storage_menu_open(void) { return *(volatile const uint32_t *)ss_host(0x03006440u) != 0; }
#else
static int storage_menu_open(void) { return 0; }
#endif

enum { KEY_R = 0x0100, KEY_L = 0x0200 };

static int back[2];             /* the next step of the L bar (0) or the R bar (1) goes backwards */

/* The extra buttons of a test script's mask, or none when SS_QOL_BARS is not 1. */
uint16_t ss_qol_scripted(unsigned long mask)
{
    static int on = -1;
    if (on < 0) {
        const char *text = getenv("SS_QOL_BARS");
        on = text && text[0] == '1';
    }
    return on ? (uint16_t)(mask & (SS_KEY_L_BACK | SS_KEY_R_BACK)) : 0;
}

static void ss_qol_stash_sync(void);
static void ss_qol_cards_sync(void);

/* Once per frame: the buttons held, extra ones included; returns the console's buttons the game is given. */
uint16_t ss_qol_keys(uint16_t held)
{
    static const uint16_t extra[2] = { SS_KEY_L_BACK, SS_KEY_R_BACK }, key[2] = { KEY_L, KEY_R };
    uint16_t given = held & 0x03FF;
    int bar;
    ss_qol_stash_sync();
    ss_qol_cards_sync();
    for (bar = 0; bar < 2; bar++) {
        if (held & key[bar])
            back[bar] = 0;                          /* the real button: forwards, as in the game */
        else if (held & extra[bar]) {
            given |= key[bar];
            back[bar] = 1;
        }
    }
    return given;
}

/* Asked by the game where it steps a bar: 1 if this step is to go backwards. */
int ss_qol_bar_back(int bar)
{
    return back[bar & 1];
}

/* Town square respawn (map 0, area 0) instead of the inn bed (areas 2/4), off unless SS_QOL_TOWN_SPAWN=1. */
static int town_spawn_enabled = -1;

void ss_qol_set_town_spawn(int on)
{
    town_spawn_enabled = on ? 1 : 0;
}

int ss_qol_town_spawn(void)
{
    if (town_spawn_enabled < 0) {
        const char *text = getenv("SS_QOL_TOWN_SPAWN");
        town_spawn_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return town_spawn_enabled;
}

/* A fault of the cartridge, corrected only on request: leaving a map ends the five enemy tasks by the bits of a mask,
 * and the destructor of some bosses clears that whole mask when the first task ends, so the enemies they summoned are
 * left running. With this on, a task that is still scheduled is ended too. On with SS_FIX_BOSS_SUMMONS=1 or from the options menu, and with the
 * town square respawn, whose own clean-up (code_08087CC0.c) relies on no enemy being left. */
static int boss_summons = -1;

void ss_set_fix_boss_summons(int on)
{
    boss_summons = on ? 1 : 0;
}

int ss_fix_boss_summons(void)
{
    if (boss_summons < 0) {
        const char *text = getenv("SS_FIX_BOSS_SUMMONS");
        boss_summons = text && text[0] == '1';
    }
    return boss_summons || ss_qol_town_spawn();
}

/* Shared storage (stash) across all character slots, off unless SS_QOL_STASH=1 or enabled in Options.
 * Each character keeps its own personal storage in personal_stash (preserved in shiningsource.sav), while
 * shared storage lives in <save_path>.stash. Live toggling (Esc or F9) swaps between them outside shops/storage. */
enum { STASH_BYTES = 0x4B0 };
static int stash_enabled = -1;
static int pending_stash_mode = -1;     /* deferred live swap from host menu/hotkey */
static int applied_stash_mode;          /* 0 = personal in active_stash, 1 = shared in active_stash */
static int has_personal_stash;
static int has_shared_stash;
static int shared_stash_dirty;
static int has_personal_tabs;
static uint8_t personal_stash[STASH_BYTES];
static uint8_t shared_stash[STASH_BYTES];
static uint16_t personal_stash_tabs;
static uint8_t *active_stash;
static uint32_t active_stash_size;
static uint16_t *active_stash_tabs;

static void apply_stash_tabs(void)
{
    if (!active_stash_tabs || !has_personal_tabs)
        return;
    if (applied_stash_mode == 1)
        *active_stash_tabs = 5;
    else
        *active_stash_tabs = personal_stash_tabs;
}

static void ss_qol_stash_sync(void)
{
    if (pending_stash_mode >= 0 && active_stash && active_stash_size > 0 && has_personal_stash && has_shared_stash) {
        if (storage_menu_open())
            return;                     /* do not swap while storage/shop/item menu is open */
        int target = pending_stash_mode;
        pending_stash_mode = -1;
        if (target == applied_stash_mode)
            return;
        if (target == 1) {
            memcpy(personal_stash, active_stash, active_stash_size);
            if (active_stash_tabs) {
                personal_stash_tabs = *active_stash_tabs;
                has_personal_tabs = 1;
            }
            memcpy(active_stash, shared_stash, active_stash_size);
            applied_stash_mode = 1;
        } else {
            memcpy(shared_stash, active_stash, active_stash_size);
            shared_stash_dirty = 1;
            memcpy(active_stash, personal_stash, active_stash_size);
            applied_stash_mode = 0;
        }
        apply_stash_tabs();
    }
}

void ss_qol_set_stash(int on)
{
    int next = on ? 1 : 0;
    stash_enabled = next;
    if (active_stash && has_personal_stash)
        pending_stash_mode = next;
}

int ss_qol_stash(void)
{
    if (stash_enabled < 0) {
        const char *text = getenv("SS_QOL_STASH");
        stash_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return stash_enabled;
}

static int read_stash_file(const char *path, uint8_t *stash, uint32_t size)
{
    FILE *file = fopen(path, "rb");
    size_t got;
    if (!file)
        return 0;
    got = fread(stash, 1, size, file);
    fclose(file);
    return got == size;
}

void ss_qol_stash_load(uint8_t *stash, uint32_t size)
{
    char path[616], backup[620];
    if (!stash || size == 0 || size > STASH_BYTES)
        return;
    active_stash = stash;
    active_stash_size = size;
    memcpy(personal_stash, stash, size);
    has_personal_stash = 1;
    applied_stash_mode = 0;
    pending_stash_mode = -1;
    shared_stash_dirty = 0;
    snprintf(path, sizeof path, "%s.stash", ss_flash_get_path());
    snprintf(backup, sizeof backup, "%s.stash.bak", ss_flash_get_path());
    if (!read_stash_file(path, shared_stash, size)) {
        if (read_stash_file(backup, shared_stash, size))
            fprintf(stderr, "stash: %s was missing or incomplete, the previous stash was loaded\n", path);
        else
            memset(shared_stash, 0, size);
    }
    has_shared_stash = 1;
    if (!ss_qol_stash())
        return;
    applied_stash_mode = 1;
    memcpy(stash, shared_stash, size);
}

void ss_qol_stash_save(const uint8_t *stash, uint32_t size)
{
    char path[616], temporary[620], backup[620];
    FILE *file;
    int complete;
    if (!stash || size == 0)
        return;
    snprintf(path, sizeof path, "%s.stash", ss_flash_get_path());
    snprintf(temporary, sizeof temporary, "%s.stash.tmp", ss_flash_get_path());
    snprintf(backup, sizeof backup, "%s.stash.bak", ss_flash_get_path());
    file = fopen(temporary, "wb");
    complete = file && fwrite(stash, 1, size, file) == size;
    if (file && fclose(file) != 0)
        complete = 0;
    if (!complete) {
        if (file)
            remove(temporary);
        fprintf(stderr, "stash: could not write %s; keeping previous stash\n", path);
        return;
    }
    remove(backup);
    rename(path, backup);
    if (rename(temporary, path) != 0)
        fprintf(stderr, "stash: could not replace %s\n", path);
}

void ss_qol_stash_before_flash_save(uint8_t *flash_stash, uint32_t size)
{
    if (!flash_stash || size == 0 || size > STASH_BYTES)
        return;
    if (applied_stash_mode == 1) {
        memcpy(shared_stash, flash_stash, size);
        has_shared_stash = 1;
        ss_qol_stash_save(shared_stash, size);
        shared_stash_dirty = 0;
        if (has_personal_stash)
            memcpy(flash_stash, personal_stash, size);
    } else {
        memcpy(personal_stash, flash_stash, size);
        has_personal_stash = 1;
        if (has_shared_stash && shared_stash_dirty) {
            ss_qol_stash_save(shared_stash, size);
            shared_stash_dirty = 0;
        }
    }
}
void ss_qol_stash_tabs_sync(uint16_t *tabs)
{
    if (!tabs)
        return;
    active_stash_tabs = tabs;
    personal_stash_tabs = *tabs;
    has_personal_tabs = 1;
    apply_stash_tabs();
}

void ss_qol_stash_tabs_before_flash_save(uint16_t *flash_tabs)
{
    if (!flash_tabs)
        return;
    if (applied_stash_mode == 1) {
        if (has_personal_tabs)
            *flash_tabs = personal_stash_tabs;
    } else {
        personal_stash_tabs = *flash_tabs;
        has_personal_tabs = 1;
    }
}

/* Fix-QoL: Brawler Evade skill bonus (4% per level), off unless SS_QOL_EVADE_FIX=1. */
static int evade_fix_enabled = -1;

void ss_qol_set_evade_fix(int on)
{
    evade_fix_enabled = on ? 1 : 0;
}

int ss_qol_evade_fix(void)
{
    if (evade_fix_enabled < 0) {
        const char *text = getenv("SS_QOL_EVADE_FIX");
        evade_fix_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return evade_fix_enabled;
}

/* Fix-QoL: Warrior Counter skill trigger on shield block (8% per level), off unless SS_QOL_COUNTER_FIX=1. */
static int counter_fix_enabled = -1;

void ss_qol_set_counter_fix(int on)
{
    counter_fix_enabled = on ? 1 : 0;
}

int ss_qol_counter_fix(void)
{
    if (counter_fix_enabled < 0) {
        const char *text = getenv("SS_QOL_COUNTER_FIX");
        counter_fix_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return counter_fix_enabled;
}

/* The experience the next level still asks, under the experience on the status screen: off unless
 * SS_QOL_NEXT_EXP=1 or enabled in Options. */
static int next_exp_enabled = -1;

void ss_qol_set_next_exp(int on)
{
    next_exp_enabled = on ? 1 : 0;
}

int ss_qol_next_exp(void)
{
    if (next_exp_enabled < 0) {
        const char *text = getenv("SS_QOL_NEXT_EXP");
        next_exp_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return next_exp_enabled;
}

/* Instant L/R quick-bar swap on first press (even when the bar is closed), off unless
 * SS_QOL_QUICK_SWAP=1 or enabled in Options. */
static int quick_swap_enabled = -1;

void ss_qol_set_quick_swap(int on)
{
    quick_swap_enabled = on ? 1 : 0;
}

int ss_qol_quick_swap(void)
{
    if (quick_swap_enabled < 0) {
        const char *text = getenv("SS_QOL_QUICK_SWAP");
        quick_swap_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return quick_swap_enabled;
}

/* Forge assistant overlay (recipe category, tier, and success chance), off unless
 * SS_QOL_FORGE=1 or enabled in Options. */
static int forge_enabled = -1;

void ss_qol_set_forge(int on)
{
    forge_enabled = on ? 1 : 0;
}

int ss_qol_forge(void)
{
    if (forge_enabled < 0) {
        const char *text = getenv("SS_QOL_FORGE");
        forge_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return forge_enabled;
}

/* Fast dialogs (instant text and holding B/Start advances/closes normal dialog boxes),
 * off unless SS_QOL_FAST_DIALOGS=1 or enabled in Options. */
static int fast_dialogs_enabled = -1;

void ss_qol_set_fast_dialogs(int on)
{
    fast_dialogs_enabled = on ? 1 : 0;
}

int ss_qol_fast_dialogs(void)
{
    if (fast_dialogs_enabled < 0) {
        const char *text = getenv("SS_QOL_FAST_DIALOGS");
        fast_dialogs_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return fast_dialogs_enabled;
}

/* Global monster card collection (145 bytes at +0xC10), off unless SS_QOL_CARDS=1 or enabled in Options. */
enum { CARDS_MAX = 0x91 };
static int cards_enabled = -1;
static int pending_cards_sync;
static uint8_t *active_cards;
static uint32_t active_cards_size;

static void ss_qol_cards_sync(void)
{
    if (pending_cards_sync) {
        pending_cards_sync = 0;
        if (active_cards && active_cards_size > 0)
            ss_qol_cards_load(active_cards, active_cards_size);
    }
}

void ss_qol_set_cards(int on)
{
    int next = on ? 1 : 0;
    cards_enabled = next;
    if (next && active_cards && active_cards_size > 0)
        pending_cards_sync = 1;
}

int ss_qol_cards(void)
{
    if (cards_enabled < 0) {
        const char *text = getenv("SS_QOL_CARDS");
        cards_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return cards_enabled;
}

static int read_cards_file(const char *path, uint8_t *out, uint32_t size)
{
    FILE *file = fopen(path, "rb");
    size_t got;
    if (!file)
        return 0;
    got = fread(out, 1, size, file);
    fclose(file);
    return got == size;
}

void ss_qol_cards_load(uint8_t *cards, uint32_t size)
{
    char path[616], backup[620];
    uint8_t disk[CARDS_MAX];
    uint32_t i;
    if (!cards || size == 0 || size > CARDS_MAX)
        return;
    active_cards = cards;
    active_cards_size = size;
    if (!ss_qol_cards())
        return;
    snprintf(path, sizeof path, "%s.cards", ss_flash_get_path());
    snprintf(backup, sizeof backup, "%s.cards.bak", ss_flash_get_path());
    if (!read_cards_file(path, disk, size)) {
        if (read_cards_file(backup, disk, size))
            fprintf(stderr, "cards: %s was missing or incomplete, the previous cards were loaded\n", path);
        else
            return;
    }
    for (i = 0; i < size; i++)
        if (disk[i] > cards[i])
            cards[i] = disk[i];
}

void ss_qol_cards_save(const uint8_t *cards, uint32_t size)
{
    char path[616], temporary[620], backup[620];
    uint8_t merged[CARDS_MAX];
    uint32_t i;
    FILE *file;
    int complete;
    if (!ss_qol_cards() || !cards || size == 0 || size > CARDS_MAX)
        return;
    memcpy(merged, cards, size);
    snprintf(path, sizeof path, "%s.cards", ss_flash_get_path());
    snprintf(temporary, sizeof temporary, "%s.cards.tmp", ss_flash_get_path());
    snprintf(backup, sizeof backup, "%s.cards.bak", ss_flash_get_path());
    {
        uint8_t disk[CARDS_MAX];
        if (read_cards_file(path, disk, size) || read_cards_file(backup, disk, size)) {
            for (i = 0; i < size; i++)
                if (disk[i] > merged[i])
                    merged[i] = disk[i];
        }
    }
    file = fopen(temporary, "wb");
    complete = file && fwrite(merged, 1, size, file) == size;
    if (file && fclose(file) != 0)
        complete = 0;
    if (!complete) {
        if (file)
            remove(temporary);
        fprintf(stderr, "cards: could not write %s; keeping previous cards\n", path);
        return;
    }
    remove(backup);
    rename(path, backup);
    if (rename(temporary, path) != 0)
        fprintf(stderr, "cards: could not replace %s\n", path);
}

/* Level cap 300 (extended EXP curve, +4 stat points per level, +1 SP up to Lv 225),
 * off unless SS_QOL_LEVEL_CAP=1 or enabled in Options. */
static int level_cap_enabled = -1;

void ss_qol_set_level_cap(int on)
{
    level_cap_enabled = on ? 1 : 0;
}

int ss_qol_level_cap(void)
{
    if (level_cap_enabled < 0) {
        const char *text = getenv("SS_QOL_LEVEL_CAP");
        level_cap_enabled = (text && text[0] == '1') ? 1 : 0;
    }
    return level_cap_enabled;
}

uint32_t ss_qol_level_cap_max_n(void)
{
    return ss_qol_level_cap() ? 298u : 198u;
}

uint32_t ss_qol_exp_threshold(uint32_t level_n, const uint32_t *orig_table)
{
    uint32_t total, step, delta, i;
    if (level_n <= 198u)
        return orig_table[level_n];
    total = orig_table[198];
    step = orig_table[198] - orig_table[197];
    delta = step - (orig_table[197] - orig_table[196]);
    for (i = 199u; i <= level_n; i++) {
        delta += 16u;
        step += delta;
        total += step;
    }
    return total;
}
