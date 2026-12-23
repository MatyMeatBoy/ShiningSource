"""The save file (runtime/core/flash.c): what is left of it when a save is interrupted or the file is damaged."""
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_port_register_arguments import build

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "shiningsource/runtime.h"
uint32_t gFlash, ProgramFlashSector, EraseFlashChip, EraseFlashSector;
const uint32_t gSetup512KInfos[2] = { 0, 0 };
uint16_t IdentifyFlash(void);
static unsigned long now;
unsigned long ss_frame_number(void) { return now; }
int main(int argc, char **argv)
{
    static uint8_t sector[4096];
    int first, i;
    IdentifyFlash();
    for (i = 1; i < argc; i++) {        /* each argument: one save of the game, two sectors filled with that number */
        sscanf(argv[i], "%d", &first);
        memset(sector, first, sizeof sector);
        now += 1000;
        ((uint16_t (*)(uint16_t, const uint8_t *))(uintptr_t)ProgramFlashSector)(0, sector);
        now += 2;
        ((uint16_t (*)(uint16_t, const uint8_t *))(uintptr_t)ProgramFlashSector)(1, sector);
    }
    return 0;
}
"""


class SaveFileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="save-test-", dir=build.ROOT / "build")
        cls.addClassCleanup(cls.scratch.cleanup)
        folder = Path(cls.scratch.name)
        (folder / "main.c").write_text(HARNESS, encoding="utf-8")
        cls.exe = folder / "save.exe"
        subprocess.run([build.clang(), "--target=i686-w64-mingw32", "-w", "-O1", "-I", str(build.ROOT / "runtime/include"),
                        str(folder / "main.c"), str(build.ROOT / "runtime/core/flash.c"), "-o", str(cls.exe)], check=True)

    def setUp(self):
        self.box = tempfile.TemporaryDirectory(dir=self.scratch.name)
        self.addCleanup(self.box.cleanup)
        self.save = Path(self.box.name) / "shiningsource.sav"

    def play(self, *saves):
        subprocess.run([str(self.exe), *map(str, saves)], cwd=self.box.name, check=True, timeout=30,
                       capture_output=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

    def sectors(self, ending=""):
        data = Path(str(self.save) + ending).read_bytes()
        self.assertEqual(len(data), 0x10000)
        return data[0], data[0x1000]

    def test_the_backup_is_the_previous_save_whole(self):
        self.play(1, 2, 3)
        self.assertEqual(self.sectors(), (3, 3))
        self.assertEqual(self.sectors(".bak"), (2, 2))

    def test_a_damaged_save_is_kept_and_does_not_replace_the_backup(self):
        self.play(1, 2)
        for damaged in (b"\x02" * 100, b"\0" * 0x10000):
            self.save.write_bytes(damaged)
            self.play()
            self.assertEqual(Path(str(self.save) + ".damaged").read_bytes(), damaged)
            self.assertEqual(self.sectors(".bak"), (1, 1))
        self.play(3)
        self.assertEqual(self.sectors(), (3, 3))


if __name__ == "__main__":
    unittest.main()
