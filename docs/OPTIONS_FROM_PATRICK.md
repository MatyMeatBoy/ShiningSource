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

## What was checked

On Windows: 3,000 frames identical to 0.9.7 with every option off; the status and forging screens in the five languages; 12,000 frames and a save with all eight on; unit tests of the rules (`tools/tests/test_qol_options.py`). Not played yet: a fight with Evade or Counter, quick swap, forging with materials on the bench, levels above 200, any of them online or on a handheld.
