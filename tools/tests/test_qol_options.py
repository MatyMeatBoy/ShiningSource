"""The options that came from patrickksmdev's branches: off, the game is the cartridge's; on, they do what they say."""
import glob
import os
import re
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_port_register_arguments import build

ROOT = build.ROOT
NAMES = ("EVADE_FIX", "COUNTER_FIX", "NEXT_EXP", "QUICK_SWAP", "FORGE", "FAST_DIALOGS", "CARDS", "LEVEL_CAP")

STUBS = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime/core/qol.c"
const char *ss_flash_get_path(void) { return "test.sav"; }
"""


class QolOptionTests(unittest.TestCase):
    def run_c(self, text, env=None, files=()):
        folder = ROOT / "build"
        folder.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="qol-test-", dir=folder) as scratch:
            source, exe = Path(scratch) / "t.c", Path(scratch) / "t.exe"
            source.write_text(text, encoding="utf-8")
            subprocess.run([build.clang(), "--target=i686-w64-mingw32", "-w", "-O1", "-fno-strict-aliasing", f"-I{ROOT}",
                            f"-I{ROOT / 'runtime/include'}", f"-I{ROOT / 'runtime/core'}", str(source), "-o", str(exe)], check=True)
            clean = {k: v for k, v in os.environ.items() if not k.startswith("SS_")}
            done = subprocess.run([str(exe)], cwd=scratch, env={**clean, **(env or {})}, capture_output=True, text=True, timeout=30)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            return done.stdout.split("\n")

    def test_everything_is_off_until_asked(self):
        ask = "".join(f'printf("%d", ss_qol_{n.lower()}());' for n in NAMES)
        text = STUBS + "int main(void) { " + ask + " return 0; }"
        self.assertEqual(self.run_c(text)[0], "0" * len(NAMES))
        self.assertEqual(self.run_c(text, {"SS_QOL_" + n: "1" for n in NAMES})[0], "1" * len(NAMES))

    def test_level_curve(self):
        roms = glob.glob(str(ROOT.parent / "Shining*Europe*.gba"))
        if not roms:
            self.skipTest("needs the cartridge's experience table")
        table = struct.unpack("<199I", Path(roms[0]).read_bytes()[0x48FF54:0x48FF54 + 199 * 4])
        text = STUBS + "static const uint32_t table[] = {" + ",".join(f"{v}u" for v in table) + r"""};
int main(void) {
    uint32_t n, before = 0;
    assert(ss_qol_level_cap_max_n() == 198);
    for (n = 0; n < 199; n++) assert(ss_qol_exp_threshold(n, table) == table[n]);
    for (n = 0; n < 299; n++) { uint32_t v = ss_qol_exp_threshold(n, table); assert(v > before || !n); assert(v < 0x7FFFFFFFu); before = v; }
    ss_qol_set_level_cap(1); assert(ss_qol_level_cap_max_n() == 298);
    printf("%u", before); return 0; }"""
        self.assertGreater(int(self.run_c(text)[0]), table[-1])

    def test_shared_cards(self):
        self.run_c(STUBS + r"""
int main(void) {
    uint8_t a[0x91] = { 3, 0, 1 }, b[0x91] = { 1, 2, 0 }, c[0x91] = { 0 };
    FILE *f;
    ss_qol_cards_save(a, sizeof a); assert(!fopen("test.sav.cards", "rb"));     /* off: no file */
    ss_qol_cards_load(b, sizeof b); assert(b[0] == 1);
    ss_qol_set_cards(1);
    ss_qol_cards_save(a, sizeof a); ss_qol_cards_load(b, sizeof b);
    assert(b[0] == 3 && b[1] == 2 && b[2] == 1);
    ss_qol_cards_save(b, sizeof b);
    f = fopen("test.sav.cards", "wb"); fwrite(a, 1, 5, f); fclose(f);           /* cut short: the copy before it is read */
    ss_qol_cards_load(c, sizeof c); assert(c[0] == 3);
    return 0; }""")

    def test_forging_helper_speaks_the_games_language(self):
        out = self.run_c(r"""
#include <assert.h>
#include <stdio.h>
#include "runtime/core/qol_text.c"
static int language;
enum ss_game_language ss_game_language_current(void) { return language; }
int ss_qol_next_exp(void) { return 0; } int ss_qol_forge(void) { return 0; }
void sub_08065504(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e) {} int32_t sub_0801E4B0(void) { return 0; } uint32_t ss_qol_level_cap_max_n(void) { return 198; }
uint32_t sub_08084200(const uint8_t *s) { return 0; }
int main(void) {
    static const int made[] = { 0, 1, 5, 11, 17, 23 }, value[] = { 0, 50, 100, 300, 500, 99999 }, luck[] = { 0, 30000, 65534, 65535, 70000 };
    int m, v, l, f, i, k;
    ss_qol_next_exp_draw(); ss_qol_forge_draw(1, 0, 0, 0, 0, 0); ss_qol_forge_clear();  /* off: they touch nothing */
    for (language = 0; language < SS_LANG_COUNT; language++) {
        const char *word = ss_qol_next_exp_word();
        assert(strlen(word) <= 8);
        for (; *word; word++) assert(*word == ' ' || letter(*word) >= 0);
        for (m = 0; m < 6; m++) for (v = 0; v < 6; v++) for (l = 0; l < 5; l++) for (f = 2; f < 4; f++) {
            char s[LINES][WIDTH + 1];
            ss_qol_forge_lines(s, f, 1, value[v], made[m], luck[l]);
            for (i = 0; i < LINES; i++) { assert(strlen(s[i]) == WIDTH); for (k = 0; k < WIDTH; k++) assert(s[i][k] == ' ' || letter(s[i][k]) >= 0); }
            assert(strchr(s[2], '%'));
            if (m == 2 && v == 3 && l == 3 && f == 3) printf("%s|%s|%s\n", s[0], s[1], s[2]);
        }
    }
    return 0; }""")
        self.assertEqual(out[:5], ["Weapon L2|V300/500 |Favor100%", "Arme N2  |V300/500 |Grace100%", "Waffe S2 |W300/500 |Gunst100%",
                                   "Arma L2  |V300/500 |Stima100%", "Arma N2  |V300/500 |Favor100%"])

    def test_evade_and_counter(self):
        """The two conditions as they are built into the game, with the class, the skill and the die given by hand."""
        gen = build.prepare("ss2", prefix=False, variant="qol-options") / "src"
        evade = re.search(r"if\(roll20680\(\(s16 \*\)\(e\+0x206\),\(s16 \*\)\(p\+0x3A\)\).*\) \{", (gen / "code_0801E244.c").read_text(encoding="utf-8"))[0]
        counter = re.search(r"\{ extern int ss_qol_counter_fix\(void\);.*\}", (gen / "code_0801AAF8.c").read_text(encoding="utf-8"))[0]
        self.run_c(r"""
#include <assert.h>
typedef unsigned char u8; typedef unsigned short u16; typedef short s16; typedef int s32; typedef unsigned int u32;
static int on, job, level, die, asked; static u8 inventory[256], *inv20680 = inventory, e[0x300], p[0x100];
int ss_qol_evade_fix(void) { return on; } int ss_qol_counter_fix(void) { return on; }
u32 sub_0801DE60(void) { return job; } u32 sub_080008C8(void) { return die; }
u16 sub_0801E0AC(s32 a, s32 skill) { asked = skill; return level; }
static int roll20680(s16 *a, s16 *b) { return 1; }
static int hit(void) { """ + evade + r""" return 1; } return 0; }
static int answer(void) { struct { u8 f17; } mod = { 0 }, *arg3 = &mod; s32 arg4 = 0; """ + counter + r""" return mod.f17; }
int main(void) {
    int i, missed = 0;
    job = 5; level = 8; assert(hit()); assert(!asked);              /* off: nothing is even asked */
    on = 1; for (die = 0; die < 100; die++) missed += !hit();
    assert(missed == 32 && asked == 2);                             /* level 8, the highest: 32 of 100 */
    level = 0; die = 0; assert(hit()); level = 8; job = 0; assert(hit());
    assert(answer() == 64 && asked == 4); job = 5; assert(answer() == 0); job = 0; on = 0; assert(answer() == 0);
    return 0; }""")


if __name__ == "__main__":
    unittest.main()
