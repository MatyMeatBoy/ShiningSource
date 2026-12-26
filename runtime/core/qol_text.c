/* Two optional displays by patrickksmdev, in the game's own small lettering and in its five languages:
 * the experience the next level still asks (status screen) and the forging helper (blacksmith's screen).
 * Letters are 5 x 5 pixels with an outline, made as tiles in the colours of the screen's own "EXP" label. */
#include "shiningsource/runtime.h"
#include "shiningsource/language.h"

#include <string.h>

enum { WIDTH = 9, LINES = 3, COLUMN = 21, ROW = 2 };    /* where the forging helper stands, in tiles */

void sub_08065504(int32_t x, int32_t y, int32_t value, int32_t colour, int32_t digits);  /* a right-aligned number */
int32_t sub_0801E4B0(void);                                     /* experience missing for the next level */
uint32_t sub_08084200(const uint8_t *slots);                    /* what the three things in the forge would make */

static const char letters[] = "ABCDEFGHIKLMNOPRSTUVWXZabcdefghiklmnoprstuvwxz0123456789!%/";
static const uint8_t shapes[][5] = {
    {14,17,31,17,17}, {30,17,30,17,30}, {15,16,16,16,15}, {30,17,17,17,30}, {31,16,30,16,31}, {31,16,30,16,16},     /* A-F */
    {15,16,19,17,15}, {17,17,31,17,17}, {14,4,4,4,14}, {17,18,28,18,17}, {16,16,16,16,31}, {17,27,21,17,17}, {17,25,21,19,17},        /* G-I K-N */
    {14,17,17,17,14}, {30,17,30,16,16}, {30,17,30,18,17}, {15,16,14,1,30}, {31,4,4,4,4}, {17,17,17,17,14},          /* O P R-U */
    {17,17,17,10,4}, {17,17,21,27,17}, {17,10,4,10,17}, {31,2,4,8,31},                                              /* V-X Z */
    {0,14,18,18,13}, {16,30,17,17,30}, {0,14,16,16,14}, {2,14,18,18,14}, {14,17,31,16,14}, {6,8,30,8,8},            /* a-f */
    {15,17,15,1,14}, {16,30,17,17,17}, {4,0,4,4,4}, {16,18,28,18,17}, {8,8,8,8,6}, {0,26,21,21,21},                 /* g-i k-m */
    {0,30,17,17,17}, {0,14,17,17,14}, {0,30,17,30,16}, {0,22,25,16,16}, {0,14,24,6,28}, {8,30,8,8,6},               /* n-p r-t */
    {0,17,17,17,15}, {0,17,17,10,4}, {0,21,21,21,10}, {0,18,12,12,18}, {0,30,4,8,30},                               /* u-x z */
    {14,19,21,25,14}, {4,12,4,4,14}, {30,1,14,16,31}, {30,1,14,1,30}, {18,18,31,2,2},                               /* 0-4 */
    {31,16,30,1,30}, {14,16,30,17,14}, {31,1,2,4,4}, {14,17,14,17,14}, {14,17,15,1,14},                             /* 5-9 */
    {4,4,4,0,4}, {25,18,4,9,19}, {1,2,4,8,16},                                                                      /* ! % / */
};
typedef char every_letter_has_a_shape[sizeof shapes / sizeof shapes[0] == sizeof letters - 1 ? 1 : -1];

static int letter(char c)
{
    int i;
    for (i = 0; letters[i]; i++)        /* the game image's C library has no strchr */
        if (letters[i] == c)
            return i;
    return -1;
}

/* The outline's and the letter's colour, read from the tile of the screen's own label. */
static void label_colours(uint32_t *outline, uint32_t *ink)
{
    const uint8_t *label = (const uint8_t *)(uintptr_t)0x0600AA80u;
    int k;
    *outline = *ink = 0;
    for (k = 0; k < 4 && !*outline; k++)
        *outline = label[k] & 15 ? label[k] & 15 : label[k] >> 4;
    for (k = 4; k < 28 && !*ink; k++) {
        uint32_t left = label[k] & 15, right = label[k] >> 4;
        *ink = left && left != *outline ? left : right && right != *outline ? right : 0;
    }
    if (!*outline) *outline = 2;
    if (!*ink) *ink = 1;
}

static void make_tile(volatile uint32_t *tile, int which, uint32_t outline, uint32_t ink)
{
    int row, column;
    for (row = 0; row < 8; row++) {
        uint32_t here = row >= 1 && row <= 5 ? (uint32_t)shapes[which][row - 1] << 1 : 0;
        uint32_t around = here << 1 | here >> 1, line = 0;
        if (row >= 2 && row <= 6) around |= (uint32_t)shapes[which][row - 2] << 1;
        if (row <= 4) around |= (uint32_t)shapes[which][row] << 1;
        for (column = 0; column < 8; column++) {
            int bit = 7 - column;
            line |= (here >> bit & 1 ? ink : around >> bit & 1 ? outline : 0) << (column * 4);
        }
        tile[row] = line;
    }
}

/* It names the experience: a tall picture shows this row apart from the game's own. */
const char *ss_qol_next_exp_word(void)
{
    return ss_game_text("EXP LEFT", "EXP REST", "EXP NOCH", "ESP MANC", "ESP FALT");
}

/* Status screen, right after the game writes the experience in row 1. */
void ss_qol_next_exp_draw(void)
{
    volatile uint16_t *map = (volatile uint16_t *)(uintptr_t)0x03005740u;
    volatile uint32_t *tiles = (volatile uint32_t *)(uintptr_t)0x0600BE00u;       /* 16 tiles that screen leaves empty in every language */
    const char *word;
    uint32_t outline, ink;
    int32_t missing;
    int i;
    if (!ss_qol_next_exp())
        return;
    word = ss_qol_next_exp_word();
    label_colours(&outline, &ink);
    for (i = 0; word[i]; i++)
        if (word[i] != ' ') {
            make_tile(tiles + i * 8, letter(word[i]), outline, ink);
            map[2 * 32 + 12 + i] = (uint16_t)(0xF1F0 + i);
        }
    missing = *(const uint32_t *)(uintptr_t)(*(const uint32_t *)(uintptr_t)0x030034E0u + 0x20) > ss_qol_level_cap_max_n()
            ? 0 : sub_0801E4B0();           /* nothing more to reach at the highest level */
    sub_08065504(0x1C, 2, missing > 0 ? missing : 0, 2, 10);
}

static int put(char *line, int at, const char *text)
{
    while (*text && at < WIDTH)
        line[at++] = *text++;
    return at;
}

static int put_number(char *line, int at, uint32_t value)
{
    char digits[11];
    int n = 10;
    digits[10] = 0;
    do digits[--n] = (char)('0' + value % 10); while ((value /= 10) != 0 && n > 0);
    return put(line, at, digits + n);
}

/* The three lines for what is in the forge. `made` is the game's own answer (0: nothing). */
void ss_qol_forge_lines(char lines[LINES][WIDTH + 1], int filled, int other, uint32_t value, uint32_t made, uint32_t favour)
{
    uint32_t limit = value < 100 ? 100 : value < 300 ? 300 : value < 500 ? 500 : 0, percent;
    int at;
    memset(lines, ' ', LINES * (WIDTH + 1));
    if (filled < 3) {
        if (other)              /* something that is not a material */
            put(lines[0], 0, ss_game_text("NeedMat!", "Materiau!", "Material!", "Materiale", "Material!"));
    } else if (made == 0) {
        put(lines[0], 0, ss_game_text("NoRecipe", "Inconnu", "Unbekannt", "Nessuna", "Ninguna"));
    } else if (value < 100 && made != 23 && made != 24) {
        put(lines[0], 0, ss_game_text("LowValue", "Faible", "Zu wenig", "Basso", "PocoValor"));
    } else {
        const char *kind = made <= 4 ? "Set" : made <= 10 ? ss_game_text("Weapon", "Arme", "Waffe", "Arma", "Arma")
                         : made <= 16 ? ss_game_text("Arm/Sh", "Cui/Bo", "Pan/Sc", "Cor/Sc", "Cor/Es")     /* robe, armour or shield */
                         : made <= 22 ? ss_game_text("Hlm/Gl", "Cas/Ga", "Hlm/Ha", "Elm/Gu", "Cas/Gu") : "Extra";     /* hood, helmet or gloves */
        at = put(lines[0], 0, kind);
        at = put(lines[0], at, ss_game_text(" L", " N", " S", " L", " N"));
        put_number(lines[0], at, value < 100 ? 0 : value < 300 ? 1 : value < 500 ? 2 : 3);
    }
    at = put(lines[1], 0, ss_game_text("V", "V", "W", "V", "V"));
    at = put_number(lines[1], at, value > 9999 ? 9999 : value);
    if (limit)
        put_number(lines[1], put(lines[1], at, "/"), limit);
    else
        put(lines[1], at < 6 ? at + 1 : at, "MAX");
    percent = favour >= 65535 ? 100 : (favour + 1) * 100 / 65536;
    at = put(lines[2], 0, ss_game_text("Favor", "Grace", "Gunst", "Stima", "Favor"));
    at = put_number(lines[2], percent < 100 ? at + 1 : at, percent);
    put(lines[2], at, "%");
    for (at = 0; at < LINES; at++)
        lines[at][WIDTH] = 0;
}

static int forge_drawn;

/* Takes the helper off the screen, only if it was put there. */
void ss_qol_forge_clear(void)
{
    volatile uint16_t *copy = (volatile uint16_t *)(uintptr_t)0x03005740u, *map = (volatile uint16_t *)(uintptr_t)0x0600E000u;
    int line, i;
    if (!forge_drawn)
        return;
    forge_drawn = 0;
    for (line = 0; line < LINES; line++)
        for (i = 0; i < WIDTH; i++)
            copy[(ROW + line) * 32 + COLUMN + i] = map[(ROW + line) * 32 + COLUMN + i] = 0;
}

/* The blacksmith's screen, every time the game draws it. `slots`: the three things in the forge, `size` bytes each. */
void ss_qol_forge_draw(int forging, const uint8_t *slots, int filled, int other, uint32_t value, uint32_t favour)
{
    volatile uint16_t *copy = (volatile uint16_t *)(uintptr_t)0x03005740u, *map = (volatile uint16_t *)(uintptr_t)0x0600E000u;
    volatile uint32_t *tiles = (volatile uint32_t *)(uintptr_t)0x0600BC00u;
    char lines[LINES][WIDTH + 1];
    signed char tile_of[sizeof letters];
    uint32_t outline, ink;
    int line, i, used = 0;
    if (!forging || !ss_qol_forge()) {
        ss_qol_forge_clear();
        return;
    }
    ss_qol_forge_lines(lines, filled, other, value, filled == 3 ? sub_08084200(slots) : 0, favour);
    label_colours(&outline, &ink);
    memset(tile_of, -1, sizeof tile_of);
    forge_drawn = 1;
    for (line = 0; line < LINES; line++)
        for (i = 0; i < WIDTH; i++) {
            int which = letter(lines[line][i]);
            uint16_t entry = 0;
            if (which >= 0) {
                if (tile_of[which] < 0) {       /* at most 27 different ones: 32 tiles are free */
                    tile_of[which] = (signed char)used++;
                    make_tile(tiles + tile_of[which] * 8, which, outline, ink);
                }
                entry = (uint16_t)(0xF1E0 + tile_of[which]);
            }
            copy[(ROW + line) * 32 + COLUMN + i] = map[(ROW + line) * 32 + COLUMN + i] = entry;
        }
}
