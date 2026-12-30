# Evil Twin Modern

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

An unofficial native 64-bit Windows 11 port (C++20, SDL2, Direct3D 11) of *Evil Twin:
Cyprien's Chronicles* (In Utero, 2001).

**This repository and its releases hold no part of the game**: no code, art, sound or levels
of the original. You need your own copy of the PC version.

It is a fan project, not made or approved by the makers or the publisher of the game.

## Screenshots

| | |
|--|--|
| ![The main menu](docs/screenshots/menu.jpg) | ![A conversation in the village](docs/screenshots/village.jpg) |
| ![Cyprien meets a friend](docs/screenshots/garden.jpg) | ![The classroom](docs/screenshots/class.jpg) |

![The great root](docs/screenshots/root.jpg)

Taken in this port on a player's own copy. The game and its art belong to their owners.

## Playing

### What you need

- A 64-bit Windows 10 or 11 PC, and about 2 GB of free disk space.
- **Your own copy of the game** (PC version), put together in **one folder**. Any of these will do:

| In your folder | Example |
|--|--|
| Images of the two discs (`.img`, `.iso` or `.bin`) | `disc1.img`, `disc2.img` |
| The two discs copied out, each in its own folder | `cd1\data1.hdr`, `cd2\cines\...` |
| The installed game | `Default.sce` next to `NiveauxIles` |

The discs themselves work too: choose the drive with disc 1. Disc 2 holds the spoken dialogue;
without it the game has subtitles only.

### Install

1. Download `EvilTwinModern-…-Windows-x64.zip` from the releases and unzip it wherever you like.
2. Start `eviltwin_modern.exe`.
3. **Step 1:** choose the folder with your game files.
4. **Step 2:** choose where the game is to be built. A folder `Evil Twin` is made there.
5. Wait for the bar to fill. The game starts by itself; next time it starts right away.

Your own files are only read. If your folder already holds the installed game, step 2 is skipped.

With [RecompLauncher](https://recomplauncher.com) (language, video and autosave can be set on the game's page there): add the game, choose disc 1 and, for the
spoken dialogue, disc 2 (an image or a copied folder each). The launcher builds the game in its
own folder; after that the discs are no longer needed.

### Music tracks you can add yourself

The levels ask for four tracks that are not on the discs, and they are not in this download. The
game works without them: another track of the game plays instead. If you have them, make a folder
`musics` next to `eviltwin_modern.exe` and put them in it under exactly these names:

| File in `musics` | Plays instead when it is missing |
|--|--|
| `LA GRANDE PEUR (8 db).mp3` | `LA GRANDE PEUR.mp3` |
| `LA TOUR 2.mp3` | `LA TOUR 1.mp3` |
| `JINGLE.mp3` | `JINGLE (11db).mp3` |
| `EN PLEIN CIEL.mp3` | `THEME DES VOLANTS (6 db).mp3` |

## What it adds

Widescreen and any resolution, frame rate apart from the simulation, a camera you turn
freely, ledges taken by themselves, lock-on, rebalanced combat, three save slots and
autosave, a notebook, an optional compass, MSAA, SMAA and 16x anisotropic filtering.

## State

| Part | State |
|--|--|
| Window, controller and mouse, Direct3D 11 renderer, settings | works |
| Original levels: models, textures, fog, collision | works; every level opens and the exits connect |
| Cyprien with his original model, animations, hair and slingshot | works |
| Game logic: doors, lifts, switches, triggers, check points, progress per mission | works with the rules out of the level files |
| Enemies | walk, see, chase, hit, shoot and die with the values out of the level files |
| All 8 boss fights | behaviour, weapons and damage from the original code and level files; not compared side by side |
| Sound, music and voices | works |
| Signs, notebook, menu, HUD, inventory, island map, saving | works |
| SuperCyp: charging, flap flap, SuperJump, fireball, death ray | works |
| Lamps, particles, lightning, shadows, seesaws, skipping ropes | works with the values out of the level files |
| The three trials: wine cellar, rudder and propellers | works with the original rules; not compared side by side |
| Films and conversations, story scenes between the islands | works, with faces, lips and subtitles; the story scenes not compared side by side |
| Logo films (`.4xm`) | works |

It has **not** been played through from start to end. Reports are welcome: name the level and
add a screenshot and `eviltwin_modern.log`.

## Saving, menu and other things to know

- The title menu has New Game, Load Game, Cheats, Graphical Options and Quit. New Game takes the first
  empty slot; only when all three are taken it asks which may be replaced. In the game Esc or Start opens
  Continue, Save Game, Load Game, Cheats, Graphical Options and Quit.
- You can save at any time (menu, or F6). The game also saves by itself in every new level and at a check
  point, and otherwise at most once in three minutes after a puzzle or a long stretch of platforms
  (`AutosaveSeconds`). With a save bonus you can, as in the original, press the use button near Wilbur and
  his camera to open the album. Loading starts the level anew with everything the original remembers too;
  Cyprien stands where you were.
- The notebook shows the newest note first, then the older ones of this island.
- The compass (off unless you turn it on) is a bar of light at the bottom: a blue glow for each open
  passage to another level, a pale one for the way back, a red one for where a boss can be hit.
- Stephos' shot is a paper plane: the camera flies right behind it, as in the original, and you steer it.
- Press twice to skip a film; after the first press the game asks whether you are sure.
- Cheats: endless lives, energy and ammunition, and four of the cheats of the original.
- "Graphical Options" sets MSAA, SMAA, compass, autosave, full screen and resolution. They are kept in
  `eviltwin_options.ini`, also when you unzip a new version, and go before `eviltwin_modern.ini`.
- On a wide screen the menu pages keep their own shape.

Deliberately different from the original: quicker to speed up, brake and turn, no run-up before a jump,
ledges taken by themselves, not sliding off an edge by accident, lock-on, fully drawn slingshot shots
twice as strong with knockback, and hits on the exact shape of an enemy. Running speed, jump height and
gravity are those of the original. `eviltwin_modern.ini` names the original value of each setting.

## Building

Visual Studio 2022 with "Desktop development with C++":

```
cmake -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```

SDL2 is fetched by CMake. With MinGW-w64 on Linux:
`cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake`

Or run `./build-mingw.sh` to build the Windows x64 release in `build-win`.
Run `./build-mingw.sh --help` for dependencies and options.
Both Debian's `-posix` compiler names and Arch/CachyOS's unsuffixed names are supported.
An installed static Windows/MinGW SDL2 is preferred; otherwise CMake downloads SDL2.
For a custom installation, use `SDL2_DIR=/path/to/SDL2/cmake ./build-mingw.sh`.

## Controls

| Action | Xbox controller | Keyboard and mouse |
|--|--|--|
| Move / camera | left stick / right stick | WASD / mouse |
| Jump, climb up a ledge | A, or stick towards the wall | space |
| Let go of a ledge | B or stick away from the wall | C |
| Use (levers, items) | LB or B | E or C |
| Aim / draw and shoot | hold and release LT or RT | hold and release right or left button |
| Lock-on and release | RB; right stick sideways picks another | F, Tab or middle button; mouse sideways |
| Choose ammunition | D-pad left / right | Q or wheel |
| Change into SuperCyp and back (costs energy) | Y | T |
| Climb walls and ladders | run or jump against it, then left stick; A jumps off, B lets go | WASD; space, C |
| Cyprien: jump attack | B or X in the air | C or left Shift |
| SuperCyp: SuperJump with shockwave | B, X or LB in the air | C, left Shift or E |
| SuperCyp: flap flap (hover, energy per stroke) | A in the air, hold to go on | space |
| SuperCyp: death ray | stand still and hold LB, aim with the camera | E |
| SuperCyp: charge | hold X | left Shift |
| Inventory | View | I |
| In the inventory: take or put away an item (past the edge: the map) | A | Enter |
| Island map | in the inventory | M |
| Notebook: what should I do? | press right stick | N |
| Dialogue: next line, skip all | A, B | space, C |
| Pedalling at the rudder and propellers | left stick quickly to and fro | A and D in turn |
| Give up a trial | LB or B | E or C |
| Menu, back | Start, B | Esc |
| Next / previous level | View + D-pad right / left | PageDown / PageUp |
| Next start point in the level | View + D-pad up | Home |
| Quick save | menu, Save | F6 |
| Reload settings, full screen | | F5, F11 or Alt+Enter |

## Settings and files

Settings: `eviltwin_modern.ini`; hit area of enemies: `config.ini`; messages: `eviltwin_modern.log`.
The folder of your game is remembered in `eviltwin_gamefolder.txt`. `Level` in `eviltwin_modern.ini`
picks a level (path within the game folder).
`eviltwin_modern.exe --game-dir "C:\path\to\game" --survey` writes `eviltwin_survey.txt` with name, size
and first 32 bytes of every game file. `scene_info <files>` checks levels.

## Layout

- `src/original/`: the formats and rules of the original, read from its files
- `src/game/`, `src/render/`, `src/platform/`, `src/assets/`, `src/core/`: the port
- `docs/`: what was found out about the file formats and the program
- `tools/`: Ghidra export, entity table, comparison with the original x86 code
- `third_party/`: minimp3, SMAA and puff, each with its licence

## License

The code of this port is under the [MIT license](LICENSE). The libraries in `third_party` keep
their own licenses. The license covers nothing of the original game: not its files, its art in
the screenshots or its name.
