"""Hoisting a prototype (tools/build.py) removes old declarations of the function and never a call to it."""
import re
import sys
import unittest
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import build


class HoistTests(unittest.TestCase):
    def test_declarations_go_and_calls_stay(self):
        gone = ["void f();", "extern void f();", "    extern void f();", "    void f(s32);", "extern u8 *f( );",
                "unsigned int f();", "    struct S *f(struct S *);"]
        stay = ["    f();", "\tf();", "f();", "    return f();", "    else f();", "    do f(); while (g());",
                "    return f(1);", "    else f(a, b);", "    x = f();", "    case 0: f(); break;", "    void f_other();",
                "void f(s32);"]
        text = build.drop_declarations("\n".join(gone + stay) + "\n", "f")
        self.assertEqual(text.splitlines(), stay)

    def test_no_call_of_the_game_is_lost(self):
        lines, checked = re.compile(r'^[ \t]*(?:return\s+|else\s+)?(\w+)\s*\([^;{}]*\)\s*;', re.M), 0
        for stem, names in build.hoists("ss2").items():
            path = build.GAMES["ss2"] / "src" / (stem + ".c")
            text = path.read_text(encoding="utf-8", errors="replace")
            after = text
            for name in names:
                after = build.drop_declarations(after, name)
            before = Counter(m for m in lines.findall(text))
            self.assertEqual(before - Counter(lines.findall(after)), Counter(), path.name)
            checked += sum(before.values())
        self.assertGreater(checked, 1000)


if __name__ == "__main__":
    unittest.main()
