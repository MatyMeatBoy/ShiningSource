"""The reward of the umbrella (sub_080392B4), and the enemies a boss leaves running (sub_080161A4), against the cartridge."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_port_register_arguments import build, extract

HEAD = """
#include <assert.h>
#include <string.h>
#include <stdio.h>
typedef unsigned char u8; typedef unsigned short u16; typedef short s16; typedef int s32; typedef unsigned int u32;
"""


class PrFixTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = build.ROOT / "build"
        folder.mkdir(exist_ok=True)
        scratch = tempfile.TemporaryDirectory(prefix="prfix-test-", dir=folder)
        cls.addClassCleanup(scratch.cleanup)
        cls.scratch = Path(scratch.name)
        cls.generated = build.prepare("ss2", prefix=False, variant=cls.scratch.name) / "src"

    def run_c(self, name, text):
        source, exe = self.scratch / (name + ".c"), self.scratch / (name + ".exe")
        source.write_text(text, encoding="utf-8")
        subprocess.run([build.clang(), "--target=i686-w64-mingw32", "-std=gnu89", "-w", "-O1", "-fno-strict-aliasing",
                        str(source), "-o", str(exe)], check=True)
        done = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        return done.stdout.split()

    def test_summoned_enemies(self):
        """Slot 0's destructor clears the mask, as sub_080B22E8 does and as the cartridge's sub_080003A8 calls it."""
        original = (build.GAMES["ss2"] / "src/code_080153A4.c").read_text(encoding="utf-8")
        ported = (self.generated / "code_080153A4.c").read_text(encoding="utf-8")
        harness = HEAD + """
static s32 gUnk_03005724, gUnk_030056FC = 31, gUnk_030056F0, gUnk_030042E8, option; static u8 *gUnk_030056F4;
static u8 gUnk_03004220[5 * 0x28]; static int running = 31, ended;
int ss_fix_boss_summons(void) { return option; }
u32 sub_08000470(u32 a) { return running >> ((a - (u32)gUnk_03004220) / 0x28) & 1; }
void sub_080003A8(s32 a) { int n = (a - (s32)gUnk_03004220) / 0x28; if (n == 0) gUnk_030056FC = 0; running &= ~(1 << n); ended++; }
void sub_080688F8(int a) {} void sub_08001538(s32 a) {}
@SUBJECT@
int main(int argc, char **argv) { option = OPTION; sub_080161A4(); printf("%d %d", running, ended); return 0; }
"""
        results = {}
        for name, text, option in (("original", original, 0), ("off", ported, 0), ("on", ported, 1)):
            body = harness.replace("@SUBJECT@", extract(text, "void sub_080161A4(void) {"))
            results[name] = self.run_c("summons_" + name, body.replace("OPTION", str(option)))
        self.assertEqual(results["original"], ["30", "1"])          # the cartridge leaves the four summons running
        self.assertEqual(results["off"], results["original"])
        self.assertEqual(results["on"], ["0", "5"])

    def test_reward_records_are_whole(self):
        """sub_0805AB20 reads and writes a 16-byte record: every caller's record must be at least that large."""
        sizes = {}
        for path in sorted(self.generated.glob("*.c")):
            text = path.read_text(encoding="utf-8")
            names = set(re.findall(r'(\w+)\s*\([^;{}]*\)\s*asm\("_?sub_0805AB20"\)', text)) | {"sub_0805AB20"}
            checks = []
            for call in re.finditer(r'\b(?:%s)\s*\(\s*&(\w+)\s*\)\s*;' % "|".join(names), text):
                found = re.findall(r'[;{}]\s*(?:register\s+|volatile\s+)*(struct\s+\w+)\s*(?:\{[^{}]*\}\s*)?[^;{}()]*\b%s\b[^;{}()]*;'
                                   % call[1], text[:call.start()])
                if found:
                    checks.append(re.sub(r'\s+', ' ', found[-1]))
            sizes[path] = sorted(set(checks))
        checked = 0
        for path, types in sizes.items():
            text = path.read_text(encoding="utf-8")
            if not types:
                continue
            # only types of file scope can be asked for at the end of the file
            types = [t for t in types if re.search(r'^%s\s*\{' % re.escape(t), text, re.M)]
            tail = "\n".join('typedef char whole_%d[sizeof(%s) >= 16 ? 1 : -1];' % (i, t) for i, t in enumerate(types))
            probe = path.with_name("probe_" + path.name)
            probe.write_text(text + "\n" + tail + "\n", encoding="utf-8")
            done = subprocess.run([build.clang(), *build.CFLAGS, "-iquote", str(self.generated.parent / "include"), "-I",
                                   str(self.generated.parent / "include"), "-fsyntax-only", str(probe)], capture_output=True, text=True)
            self.assertNotRegex(done.stderr, r"whole_\d+", path.name)
            checked += len(types)
        self.assertGreater(checked, 10)

    def test_umbrella_reward(self):
        body = extract((self.generated / "code_0802FEA0.c").read_text(encoding="utf-8"), "void sub_080392B4(u32 arg){")
        self.assertIn("struct { s16 kind[2]; volatile u32 amount; u8 tail[8]; } cmd_rec", body)
        self.assertEqual(body.count("cmd_rec.amount=value;"), 2)
        self.assertNotRegex(body, r"[^.\w]amount=value")
        self.run_c("reward", HEAD + """
int main(void) { struct { s16 kind[2]; volatile u32 amount; u8 tail[8]; } r; assert(sizeof r == 16 && (u8 *)&r.amount - (u8 *)&r == 4); return 0; }""")


if __name__ == "__main__":
    unittest.main()
