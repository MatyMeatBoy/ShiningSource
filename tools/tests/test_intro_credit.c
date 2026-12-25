/* The opening's credit (core/credit.c): off without the key or with 0, two seconds with 1, any button passes it over.
 * cc -Iruntime/include -o t tools/tests/test_intro_credit.c && ./t   (in an empty folder) */
#include "../../runtime/core/credit.c"

static int run(const char *ini, int press_at, const char **text)
{
    FILE *f = fopen("shiningsource.ini", "wb");
    int n = 0, last = 0;
    fputs(ini, f); fclose(f);
    for (ss_intro_credit_start(); ss_intro_credit_step(n == press_at); n++) {
        int now = ss_intro_credit_overlay(text);
        if (now && !(now & SS_OVERLAY_CREDIT)) return -1;
        if (n == 60 && (now & 255) != 255) return -2;
        if (n > 0 && n < 12 && (now & 255) <= last) return -3;
        last = now & 255;
    }
    return ss_intro_credit_overlay(text) ? -4 : n;
}

int main(void)
{
    static const char *const code[] = { "en", "fr", "de", "it", "es" };
    const char *text = "";
    int r[6] = { run("low_latency=1\n", -1, &text), run("low_latency=1\r\ncredito_intro=0\r\n", -1, &text), run("x=1\ncredito_intro = 1", -1, &text),
                 run("credito_intro=1\n", 30, &text), run("credito_intro_x=1\n", -1, &text), run("", -1, &text) };
    printf("%d %d %d %d %d %d\n", r[0], r[1], r[2], r[3], r[4], r[5]);
    if (r[0] || r[1] || r[2] != 120 || r[3] != 30 || r[4] || r[5]) return 1;
    for (int i = 0; i < 5; i++) {
        FILE *f = fopen(SS_GAME_LANGUAGE_FILE, "wb"); fputs(code[i], f); fclose(f);
        run("credito_intro=1\n", -1, &text); puts(text);
        if (!strstr(text, ": MatyMeatBoy") || strlen(text) > 40) return 2;
    }
    return 0;
}
