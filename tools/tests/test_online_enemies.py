"""Online: one enemy, once, for every player (the patch of code_080153A4.c that starts with ss_enemy_wanted)."""
import json, pathlib, subprocess, sys, tempfile, unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build


class OnlineEnemies(unittest.TestCase):
    def test_who_makes_and_who_drops(self):
        patches = json.loads((ROOT / "games/ss2/port/patches.json").read_text(encoding="utf-8"))["code_080153A4.c"]
        code = next(p["replace"] for p in patches if "int ss_enemy_wanted(" in p["replace"])
        # the names of the game's memory become plain variables, and pointers have the size of this machine here
        code = code.replace('extern u16 ss_link153A4 asm("gUnk_030027D0");', "static u16 ss_link153A4;")
        code = code.replace('extern s32 ss_send_remove(s32) asm("sub_08067C68");', "")
        self.assertNotIn("asm(", code)
        source = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8; typedef int8_t s8; typedef uint16_t u16; typedef uint32_t u32; typedef int32_t s32;
static u8 pool[5][0x2E0], table1641C[4 * 0xD8]; static u32 poolFlags1641C;
#define poolObjects1641C pool
static int online, host, near_, sent, seen_w, seen_h;
static s32 sub_0800CE30(void) { return 0; } s32 sub_08002204(void) { return host; } int ss_net_msg_online(void) { return online; }
static s32 ss_send_remove(s32 id) { sent = id; return 1; }
""" + code + r"""
s32 sub_08017EC8(u8 *e) { seen_w = e[0x22E]; seen_h = e[0x22F]; return near_; }
int main(void) {
    u8 record[0x38] = { 0 }, *e = pool[2]; s32 pos[2] = { 7, 9 }; int k;
    *(u16 *)(record + 8 + 2 * 8) = 2; table1641C[0xD8 + 0x2A] = 16; table1641C[0xD8 + 0x2B] = 24;
    /* not online: always as the cartridge */
    assert(ss_enemy_wanted(record, 2, pos) == 1 && ss_enemy_drop(e, 1) == 1 && ss_enemy_drop(e, 0) == 0 && sent == 0);
    online = 1; ss_link153A4 = 2; host = 1;
    /* the host asks with the enemy's own size, and says when it drops one */
    assert(ss_enemy_wanted(record, 2, pos) == 0 && seen_w == 16 && seen_h == 24); near_ = 1; assert(ss_enemy_wanted(record, 2, pos) == 1); near_ = 0;
    *(u16 *)(record + 8 + 2 * 8) = 0x2002; assert(ss_enemy_wanted(record, 2, pos) == 1);     /* one that never leaves */
    *(u16 *)e = 2; *(u16 *)(e + 2) = 14; *(u32 *)(e + 0x2C) = 0x849EFF0; poolFlags1641C = 1 << 2;
    assert(ss_enemy_drop(e, 0) == 0 && sent == 0 && ss_enemy_drop(e, 1) == 1 && sent == 14);
    assert(ss_enemy_still_here(14, 0x849EFF0) == 0 && *(u16 *)(e + 0x7A) == 0);
    /* the others wait for that word, two seconds at most */
    host = 0; sent = 0;
    for (k = 1; k < 120; k++) assert(ss_enemy_drop(e, 1) == 0);
    assert(ss_enemy_drop(e, 0) == 0); for (k = 1; k < 120; k++) assert(ss_enemy_drop(e, 1) == 0); assert(ss_enemy_drop(e, 1) == 1 && sent == 0);
    /* asked again for one that is still here: that one goes first */
    assert(ss_enemy_still_here(15, 0x849EFF0) == 0 && ss_enemy_still_here(14, 0x849EFB8) == 0 && *(u16 *)(e + 0x7A) == 0);
    assert(ss_enemy_still_here(14, 0x849EFF0) == 1 && *(u16 *)(e + 0x7A) == 1);
    poolFlags1641C = 0; assert(ss_enemy_still_here(14, 0x849EFF0) == 0);
    return 0; }
"""
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as folder:
            c = pathlib.Path(folder) / "t.c"
            c.write_text(source, encoding="utf-8")
            exe = c.with_suffix(".exe")
            made = subprocess.run([build.clang(), "-w", "-O1", str(c), "-o", str(exe)], capture_output=True, text=True)
            self.assertEqual(made.returncode, 0, made.stderr)
            done = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)


if __name__ == "__main__":
    unittest.main()
