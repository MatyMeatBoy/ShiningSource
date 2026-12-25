/* The port's credit in the opening: one line on the black between the publisher's logo and the title.
 *
 * Shown for two seconds when the settings file says credito_intro=1 (the handheld's launcher writes it once; 0 takes
 * the line away, and without the key there is none). Any button passes it over. The game's task waits meanwhile
 * (games/ss2/port/patches.json, code_08002118.c); frame.c hands the line to the platform with each picture.
 * SS_CREDITO_INTRO=1/0 decides over the file. */
#include "shiningsource/runtime.h"
#include "shiningsource/language_file.h"
#include "shiningsource/ini.h"

#include <stdlib.h>

enum { CREDIT_FRAMES = 120, CREDIT_FADE = 12 };
static int credit_left;
static enum ss_game_language credit_language;

static int credit_wanted(void)
{
    const char *asked = getenv("SS_CREDITO_INTRO");
    static const char key[] = "credito_intro";
    static char text[4096];
    int wanted = 0;
    size_t size;
    FILE *file;
    if (asked)
        return asked[0] == '1';
    if ((file = fopen("shiningsource.ini", "rb")) == NULL)
        return 0;
    /* (the game image's C library has neither fgets nor strchr) */
    size = fread(text, 1, sizeof text - 1, file);
    fclose(file);
    text[size] = 0;
    for (const char *line = text; *line; line += *line == '\n') {
        const char *equals = line;
        while (*equals && *equals != '=' && *equals != '\n')
            equals++;
        if (*equals == '=' && (size_t)(ss_ini_key_end(line, equals) - line) == sizeof key - 1 && !memcmp(line, key, sizeof key - 1))
            wanted = *ss_ini_value(equals) == '1';
        for (line = equals; *line && *line != '\n'; line++)
            ;
    }
    return wanted;
}

void ss_intro_credit_start(void)
{
    credit_left = credit_wanted() ? CREDIT_FRAMES : 0;
    credit_language = ss_game_language_preference();
}

/* Once a frame, before the game waits for the next one. 0: it is over. */
int ss_intro_credit_step(int pressed)
{
    if (pressed || credit_left <= 0) {
        credit_left = 0;
        return 0;
    }
    credit_left--;
    return 1;
}

/* What ss_plat_overlay is given while it shows; 0 when it does not. */
int ss_intro_credit_overlay(const char **text)
{
    int age = CREDIT_FRAMES - 1 - credit_left, near_end = age < credit_left ? age : credit_left;
    if (credit_left <= 0)
        return 0;
    *text = ss_language_text(credit_language, "R36H port: MatyMeatBoy", "Portage R36H : MatyMeatBoy", "R36H-Portierung: MatyMeatBoy",
                             "Port per R36H: MatyMeatBoy", "Port para R36H: MatyMeatBoy");
    return SS_OVERLAY_CREDIT | (near_end >= CREDIT_FADE ? 255 : 255 * (near_end + 1) / (CREDIT_FADE + 1));
}
