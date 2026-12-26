# Options from @patrickksmdev

All of them are **off by default**. With an option off, the game runs as before it was added.

| In Options | Setting / variable | What it does |
| --- | --- | --- |
| Evade works | `qol_evade_fix` / `SS_QOL_EVADE_FIX` | The Brawler's Evade avoids 4% of enemy hits per level. The cartridge never reads that skill. |
| Counter works | `qol_counter_fix` / `SS_QOL_COUNTER_FIX` | The Warrior's Counter answers a blocked hit, 8% per level. The cartridge never fills that value. |
| Missing EXP | `qol_next_exp` / `SS_QOL_NEXT_EXP` | Status screen: the experience the next level still asks. |
| Quick swap | `qol_quick_swap` / `SS_QOL_QUICK_SWAP` | L and R change the slot on the first press, with the bar closed. |
| Forge helper | `qol_forge` / `SS_QOL_FORGE` | Forging screen: what the three things would make, their value and the chance. |
| Fast dialogs | `qol_fast_dialogs` / `SS_QOL_FAST_DIALOGS` | Text at once; A, B or Start held turns the pages. It stops at questions. Also lets Skip scenes work when a boss falls. |
| Shared cards | `qol_cards` / `SS_QOL_CARDS` | One collection of monster cards for every character, in `<save>.cards`. The save keeps its format. |
| Level up to 300 | `qol_level_cap` / `SS_QOL_LEVEL_CAP` | The cartridge stops at 200. A character above 200 keeps its level if the option is turned off. |

Shared cards keep the highest count of each card. Cards already merged into a character stay there when the option is turned off.

The forging screen names what a recipe can give: `Arm/Sh` is a robe, armour or a shield; `Hlm/Gl` a hood, a helmet or gloves (one third each).

Checked in the game on Windows, December 2026, always off against on: Evade at level 8 avoids 103 of 339 hits (0 of 312 off); Counter at level 8 answers 57 of 89 blocks (0 of 69 off); quick swap steps on the first press; the forging screen names what 25 combinations really gave, and its 30% came out in 1,393 of 4,400 tries; a character goes from 200 to 201, is saved and loaded, stops at 300 and keeps its level with the option off; two players online with the same and with different options. Not tried on a handheld yet.
