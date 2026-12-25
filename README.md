<p align="center">
  <img src="docs/logo/shiningsource-logo.svg" alt="ShiningSource: native port, online co-op" width="560">
</p>

<p align="center">
  <a href="https://recomplauncher.com/game/shiningsource"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
</p>

<p align="center">
  <img alt="Platforms: Windows, Linux, Android" src="https://img.shields.io/badge/platforms-Windows%20%2F%20Linux%20%2F%20Android-194b40">
  <img alt="Graphics: SDL3" src="https://img.shields.io/badge/graphics-SDL3-476c65">
  <img alt="Online: 2–4 players" src="https://img.shields.io/badge/online-2%E2%80%934%20players-d6a647">
  <img alt="Status: in development" src="https://img.shields.io/badge/status-in%20development-194b40">
  <img alt="License: source-available" src="https://img.shields.io/badge/license-source--available-red">
</p>

**ShiningSource** is a native port of **Shining Soul II** for Windows, Linux and
Android, built from the [matching C decompilation](https://github.com/MatyMeatBoy/SS2Decomp).
It runs the game's own code on modern hardware, with real widescreen, online co-op
for 2–4 players, crossplay, achievements and configurable controls. The original
pixel art and game timing are preserved; no emulator or static recompilation is used.

[![ShiningSource project overview: native Shining Soul II, widescreen, online co-op and crossplay.](docs/showcase/overview.png)](docs/showcase/overview.png)

| Game | Source | Status |
|---|---|---|
| **Shining Soul II** (Europe, `AU2P`) | [SS2Decomp](https://github.com/MatyMeatBoy/SS2Decomp): 100% matching C | **Playable**, in active development |
| **Shining Soul** | [SS1Decomp](https://github.com/MatyMeatBoy/SS1Decomp): decompilation in progress | Joins the port when its decomp is ready ([games/ss1](games/ss1/README.md)) |

**No ROM, BIOS or game data is included, here or in the releases.** You supply
your own cartridge dump (Shining Soul II Europe, SHA-1
`aa1288be9257337abdfe3034898cf6c7aa778fbc`); graphics, text and music are read
from it when you play.

![The launcher](docs/img/launcher-play.png)

*The launcher, drawn in the port's own "Soul" look.*

## Project showcase

[![Comparison of the original GBA game and ShiningSource, including classic and wide views.](docs/showcase/comparison.png)](docs/showcase/comparison.png)

These are illustrated feature summaries; see the sections below for current platform and feature details.

## Download

[Releases](https://github.com/MatyMeatBoy/ShiningSource/releases): Windows x64
(`.zip`: unpack it and start `ShiningSource.exe`), Android (`.apk`,
armeabi-v7a, arm64-v8a and x86_64, Android 5 or later) and Linux x64 (`.tar.gz`, started
from a terminal: see `LINUX.txt` inside). The launcher asks for your ROM the
first time and checks it.

With a release that includes `recomplauncher.json`, you can also install
through RecompLauncher on Windows or Linux. Choose your European `.gba` in
Easy Setup. Display and audio settings are available on the game's page.

**0.9.7** fixes a co-op transition crash and adds Android achievements,
optional shared storage, town square spawn and display filters. More optional
changes, all off by default: [`docs/OPTIONS_FROM_PATRICK.md`](docs/OPTIONS_FROM_PATRICK.md). See the
[release notes](docs/RELEASE_0.9.7.md) for Windows x64, Linux x64, Android
and GA36. The public relay was unreachable during testing. For LAN play,
host locally and connect by IP.

**0.9.2 (Windows, Android and Linux)** adds in-game co-op rooms, an updated
Game Link screen, redesigned Windows and Android launchers, Wide Pro artwork,
GameCube adapter support and fixes to the port's equipment and link handling.
See the [release notes](docs/RELEASE_0.9.2.md).

**0.9 (Windows, Android and Linux)** releases cancelled Archer arrows and
preserves enemy deaths received during initialization in online co-op. Windows
and Linux add RecompLauncher setup and settings. Online rules remain 7.
See the [release notes](docs/RELEASE_0.9.md).

**0.8.14 (Windows, Android and Linux)** expands **Restored Multiplayer Audio**
(**Audio Multijugador Restaurado**): companion enemy hits, critical markers,
breakable-object impacts, ability cues and hurt/falling voices share the existing
toggle. Android and Linux also include the narrow-map fading fixes from 0.8.13.
See the [release notes](docs/RELEASE_0.8.14.md) and
[audio source audit](docs/MULTIPLAYER_AUDIO_AUDIT.md). Online rules remain 7.

**0.8.13 (Windows)** shortens narrow-map edge fading from 32 to 8 game pixels,
covers world sprites at the edge, and keeps the faded world behind menus without
darkening their colours. Translucent menus and HUD sprite bounds are handled
separately. See [release notes and verification limits](docs/RELEASE_0.8.13.md).
Android and Linux remain on 0.8.11; online rules remain 7.

**0.8.12 (Windows)** replaces the custom port achievements with the official
52-achievement RetroAchievements catalog and badges, included for offline play.
Local progress, the achievements tab and unlock popups use the same definitions.
See [release notes and verification limits](docs/RELEASE_0.8.12.md).
Android and Linux remain on 0.8.11; online rules remain 7.

**0.8.11** fixes garbled item descriptions opened with Select and adds automatic
Android crash reports with a persistent outbox and previous-session logs.
See [release notes](docs/RELEASE_0.8.11.md) and
[report details](docs/AUTOMATIC_ANDROID_REPORTS.md). Online rules remain 7,
compatible with 0.8.10; 0.8.8/0.8.9 clients must update.

**0.8.10** fixes portable multiplayer scene callbacks between Windows, Android
and Linux. **Everyone in the room must update to 0.8.10** (online rules 7).
See [release notes](docs/RELEASE_0.8.10.md).

**0.8.9** adds companion combat sounds under **Experimental: remote sounds**,
on by default, and fixes menu font access on rebased hosts. See the
[release notes](docs/RELEASE_0.8.9.md) and [verification](docs/ANDROID_0.8.9_VERIFICATION.md).

Android **0.8.8** improved startup compatibility with relocatable game images,
movable stacks and shareable diagnostics. Thanks to **RobNick** for the Android
bug report. Windows and Linux **0.8.8** share the corrected online room identity;
all players should update together. See the [release and verification notes](docs/RELEASE_0.8.8.md).

0.8 is the first public release; the versions before it were test builds.
Each release's notes say what was checked and, just as plainly, what was not.

## What it does

### The game
- Every function of the cartridge is the decompilation's C, compiled unchanged.
  The port is the layer underneath: memory, the task scheduler, interrupts,
  video, sound, saves, input and the link cable.
- **64-bit** hosts on Windows, Linux (x64 and ARM64) and Android run the game's
  32-bit code inside one process. The same scripted 32,000-frame play-through
  ends in the same frame hash on the builds that are tested with it.
- Saving works as on the cartridge, with a backup of the previous save kept
  beside it.

### Picture
- **Two screen modes.** *Classic*: the console's picture at a whole scale
  inside an adjustable border. *Enhanced*: the picture takes the width of your
  window at a whole scale, always pixel-exact.
- **Real widescreen.** In the field the extra columns show more of the map the
  game already has (up to twice the console's width), not a stretched picture.
  Characters, enemies and objects stay visible beside the console's columns.
- **The status display follows the screen**: HP, SP and Soul sit at the left
  edge, the L and R menus at the left and right edges; full-screen pages and
  menus keep their composition in the middle and are always drawn whole.
- **Real transparency.** The cartridge fakes transparency by showing a sprite
  every other frame (shadows, ghosts, markers, a character that was just hurt),
  which a modern display shows as hard blinking. Those sprites are drawn at
  half strength in every frame instead; fast blinking drawn any other way is
  smoothed the same way.
- Where a map ends beside the view, the picture fades into black; around a
  dark screen (a fade, a loading screen) the sides darken with it.
- VSync, variable refresh (G-Sync / FreeSync) or neither.
- Experimental, off by default: the status display drawn larger on a big
  window.
- A machine that cannot draw every picture in time leaves pictures out, never
  game time: the game and its sound keep their speed.

| Classic (the console's 240 columns) | Enhanced (here 427 columns) |
|---|---|
| ![Classic picture](docs/img/game-classic.png) | ![Wide picture](docs/img/game-wide.png) |

![The status page in wide view](docs/img/game-status.png)

*Full-screen pages keep their composition in the middle; the HP, SP and Soul
display stays at the left edge.*

![Video settings](docs/img/launcher-video.png)

### Online, 2 to 4 players
- Open **Multiplayer** from the title to browse the lobby, create a room, or
  select an open room. ShiningSource Server lists rooms from the public relay
  by default. The launcher’s Online tab can instead select a custom relay.
- Built around what the game's link code really does (see
  [GBANoCable, chapter 8](https://github.com/MatyMeatBoy/GBANoCable/blob/main/docs/08-decomp-to-native-port.md)):
  each player's state is handed over the moment it arrives, nobody waits for a
  slow player, and the game's one-time events (an enemy appears, an item is
  dropped or taken, a change of map) travel whole on a reliable channel instead
  of step by step. A message measured 16 ms between players on one machine.
- A player who leaves or crashes stays as a standing character and the others
  play on. (When player 1 leaves, the session ends: the game gives player 1
  the enemies and the items.)
- **A connection that drops comes back.** A player whose connection is gone
  for a while (up to two minutes; the host, up to one) is taken in again and
  receives everything it missed, in order, as long as the game is still
  running. Relaunching after a crash starts a fresh game process.
- Crossplay between Windows, Linux and Android.

![Online settings](docs/img/launcher-online.png)

### Comfort
- **Skip scene.** Start during the introduction or a story sequence offers to
  skip it; it stops at any question instead of answering for you. Online it is
  a vote of all players, and the game's own exits are used so nothing runs
  fast.
- **Launcher**: verifies your ROM (and finds one that sits beside it), screen
  mode, sound, every key and controller button reassignable, online, dated copies of your
  save, language
  (English / Spanish). It closes when the game starts.
- **Touch controls** on Android.
- **Reports**: a crash or a hang on Windows writes `shiningsource_crash.log`,
  and an online session writes `shiningsource_net.log`, beside the program.

### Achievements
- The RetroAchievements set of your ROM is followed while you play, with a
  notice and the achievement's badge when one unlocks. Sending unlocks to your
  account is **off by default**: this port is not a client RetroAchievements
  has approved, and an unlock cannot be taken back.
- Local achievements use the official RetroAchievements definitions and
  badges. Windows includes the 52-achievement catalog for offline play;
  signing in refreshes it. Unlocks are kept on this PC.
- **Rebel mode**: cheats (full HP, full SP, no defeat, gold), with their own
  record and their own save file. Nothing of a Rebel run reaches
  RetroAchievements, and cheats stop while the link is running.

![Achievements](docs/img/launcher-achievements.png)

## Platforms

| Platform | State |
|---|---|
| Windows x64 | Released; the main test platform |
| Android (armeabi-v7a, arm64-v8a, x86_64) | 0.8.8 compatibility work: Android 5/14/15 emulators, 4/16 KiB pages, save/restart and relocated Android/Windows online; physical-device confirmation pending ([verification](docs/ANDROID_0.8.8_VERIFICATION.md)) |
| Linux x64, ARM64 | x64 released (`.tar.gz`, no launcher yet); x64 passes the reference run, an online session and a lost connection that returns in a virtual machine (Debian 12, 0.8.4; ARM64 last run with 0.8); not tried with a window on a desktop |
| Browser (WebAssembly) | Builds from source and plays from your ROM file, saves kept in the browser; offline only; no hosted page |
| PS Vita | Untested alpha package from 0.8.5: built with the Vita SDK, never run on a console ([docs/CONSOLES_NX_VITA.md](docs/CONSOLES_NX_VITA.md)) |
| PS4, PS5, Switch | In progress: designed, not built yet |

## Honest state

This is a port in development, tested mostly by scripted runs on one machine
and by a small group of players. Known and open at the time of writing:

- Online has been played by three and four people, and each release answers
  what they found; several of those fixes come from reading the game's code and
  have not been confirmed in a real session yet. The release notes say which.
- Players reported areas without music. A survey of all 399 songs
  (`tools/tests/m4a_survey.py`) found none silent and no command the sound
  engine lacks, so the cause is in when the game asks for a song, not in how
  it is played. One likely cause is changed in 0.8 (a song asked for
  again while it was still fading out stayed silent); it was never seen
  happening in a test, so tell us where the music is missing.
- Returning after a lost connection, a player that is gone, and the changes
  of map around them are tested on one machine with a relay that cuts a
  player off, not yet on a real network.
- Joining a game that is already in progress is an experiment, off by default
  ([docs/JOIN_IN_PROGRESS.md](docs/JOIN_IN_PROGRESS.md)).

The order of work is in [docs/ROADMAP.md](docs/ROADMAP.md); the design and its
reasons in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md); measurements of
memory, frame pacing and crash handling in [docs/OPTIPORT.md](docs/OPTIPORT.md).

## Controls

Keyboard: arrows, `X` = A, `Z` = B, `C` = L, `V` = R, `Enter` = Start, right
`Shift` = Select, `F11` full screen, `Escape` (or Select + Start) opens the
port's options in the game. A controller works when plugged in. All of it can
be changed in the launcher.

**GameCube.** The GameCube profile maps the physical A and B buttons to GBA A
and B, Z to Select, and the L/R clicks to the GBA shoulders. Both the D-pad and
main stick move the character. If an adapter in PC mode exposes only analog
triggers, a firm pull acts as a click. Recognized GameCube adapters select this
profile automatically. For a compatible adapter that SDL reports as a generic
pad, choose GameCube under Controls and remap any buttons that differ.

On Windows, the original Nintendo WUP-028 and compatible adapters in Wii U
mode require a WinUSB-compatible driver and the SDL3 package with libusb.
An adapter already working in another program may be held open by it. The
[Dolphin adapter guide](https://dolphin-emu.org/docs/guides/how-use-official-gc-controller-adapter-wii-u/)
explains Windows driver setup.

## Building (developers)

Requirements: Python 3, git, [llvm-mingw](https://github.com/mstorsjo/llvm-mingw)
(`SHININGSOURCE_LLVM_MINGW`) and SDL3 development files (`SHININGSOURCE_SDL3`).

For a Windows build with native Nintendo adapter support, run
`python tools/build_gamecube_sdl.py --sdl-source PATH` with the SDL 3.4.18
source, CMake and Ninja. Set `SHININGSOURCE_GAMECUBE_SDL` to the output directory
when building the host, building the launcher and packaging the Windows release.
The regular SDL paths and builds continue to work with the standard runtime.

```sh
git clone --recurse-submodules https://github.com/MatyMeatBoy/ShiningSource
cd ShiningSource
python3 tools/build.py prepare      # the game's C, with the port's patches (games/ss2/port/patches.json)
python3 tools/build.py compile
python3 tools/link.py               # 32-bit development program: build/dev32/ss2/ss2_dev32.exe
python3 tools/build_win64.py        # 64-bit host + game image: build/win64/ss2/
python3 tools/build_launcher.py     # the launcher: ShiningSource.exe
```

Other targets: `tools/build_linux64.py`, `tools/build_arm64.py`,
`tools/build_android.py`, `tools/build_web.py`. After changing
`games/ss2/port/patches.json` run `prepare` and `compile` again before linking.

The port is tested without a window: `SS_FRAMES=N SS_INPUT_FILE=script
ss2_dev32.exe rom.gba` plays a scripted run and prints a hash of the video
state per frame; `tools/net_test.sh` runs several players through a local
relay. The decompilation itself is never edited from this repository: what the
port needs changed in the game's C is a list of small patches, each with its
reason.

## Layout

| Path | Content |
|---|---|
| `games/ss2/decomp` | submodule: the Shining Soul II decompilation |
| `games/ss2/port` | what this game needs to build natively: modules the runtime replaces, source patches with their reasons |
| `runtime/` | the port: core (video, sound, saves, scheduler, link), hosts, platform code, achievements |
| `launcher/` | the Windows launcher |
| `android/` | the Android package |
| `relay/` | the online relay |
| `tools/` | build drivers, generators and tests |
| `docs/` | architecture, roadmap, release notes |

## Credits and license

Built on the Shining Soul II decompilation and its contributors, including
[emmkay440](https://github.com/emmkay440), author of the original Shining Soul
decompilation. Sister projects: [ReKHCoM](https://github.com/MatyMeatBoy/ReKHCoM)
and [GBANoCable](https://github.com/MatyMeatBoy/GBANoCable).

The port's code is source-available: you may read it and build it for personal use, but not redistribute it or publish ports or forks without written permission ([LICENSE](LICENSE)); SDL3, Dear ImGui and rcheevos keep
their own licenses. The games belong to their owners. This project distributes
none of their data: without your own cartridge dump it does nothing. The
pictures of the game on this page are there to show what the port does.
