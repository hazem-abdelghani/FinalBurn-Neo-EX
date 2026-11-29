![FinalBurn Neo EX](source/images/logos/FinalBurn-Neo-EX-Logo.png)

# FinalBurn Neo EX

**FinalBurn Neo EX: a native Windows front end for the FinalBurn Neo arcade emulator**

FinalBurn Neo EX plays the arcade and console sets that [FinalBurn Neo](https://github.com/finalburnneo/FBNeo)
emulates: Capcom (CPS-1, CPS-2, CPS-3), SNK Neo Geo, Sega System 16 / 18 / 24 / 32 / X-Board / Y-Board, Konami,
Taito, Irem, Cave, Toaplan, PGM, Data East and many more. It is a native Windows program with no SDL and no
installer: one `.exe` that uses only DLLs that ship with Windows, and keeps everything it saves in plain folders
next to itself. The emulator is the libretro build of FinalBurn Neo, loaded at run time from the `Plugins` folder;
the program does not change it. Since version 1.1.0 it also plays the **Sammy Atomiswave** arcade games (Metal Slug 6,
The King of Fighters XI, Samurai Shodown VI and more), which FinalBurn Neo does not emulate, with the
[Flycast](https://github.com/flyinghead/flycast) libretro core (see [Atomiswave games](#atomiswave-games)).

By [Hazem Abdelghani](https://github.com/hazem-abdelghani). The front end is based on
[Genesis Plus EX](https://github.com/hazem-abdelghani/Genesis-Plus-EX). The emulator is [FinalBurn Neo](https://github.com/finalburnneo/FBNeo) by the
FBNeo team, from FinalBurn Alpha by Dave and others; the Atomiswave games are run by [Flycast](https://github.com/flyinghead/flycast) (flyinghead and the Flycast contributors). See [License](#license) for the other libraries used.

---
## Contents

1. [Highlights](#highlights)
2. [Screenshots](#screenshots)
3. [Quick Start](#quick-start) (with [Atomiswave games](#atomiswave-games))
4. [Folders](#folders)
5. [Controls](#controls)
6. [The Game List](#the-game-list)
7. [Game Options and Cheats](#game-options-and-cheats)
8. [Saving Your Game](#saving-your-game)
9. [Picture](#picture)
10. [Sound](#sound)
11. [Recording and Screenshots](#recording-and-screenshots)
12. [Netplay](#netplay)
13. [Frontends and Command Line](#frontends-and-command-line)
14. [Known Gaps](#known-gaps)
15. [Building from Source](#building-from-source)
16. [Source Layout](#source-layout)
17. [License](#license)

---

## Highlights

| | |
|---|---|
| **Games** | Every set FinalBurn Neo knows (30,136 in the built-in list), and the sets of the Sammy Atomiswave board (Metal Slug 6, KOF XI and others, run by the Flycast core: see [Atomiswave games](#atomiswave-games-first-step-version-110)); `.zip` sets opened by the core itself (keep them zipped); clone sets need their parent's zip, in the same folder or in another Game Folder |
| **Library** | List or grid game browser with cover art, search with `field:value` words, filters (hardware, maker, genre, region), favorites, recently played, clones grouped under their parent, several game folders, a Game Audit that says which sets are complete and which files are missing |
| **Picture** | GDI, Direct3D 9, Direct3D 11 or Direct3D 12; 40+ built-in render filters in families (xBRZ, HQx, xBR, LQ2x, ScaleFX, CRT Geom, Super Eagle, 2xSaI, scanlines, aperture grille and more); RetroArch `.slangp` shader presets (Direct3D 11 and 12, 64-bit) with a Preset Browser; vertical games turned as the core asks; scaling filters, integer scaling, bezels; Picture Adjustments |
| **Sound** | Volume, latency, sample rate, interpolation, mono, stereo width, crossfeed, bass boost, the core's own low-pass filter, WASAPI / XAudio2 / waveOut output |
| **Input** | Keyboard and gamepads (Xbox pads through XInput; PlayStation, Nintendo and other pads through DirectInput), up to six players, eight fire buttons named as the game names them, layouts for Standard, Neo Geo, Capcom and Sega pads, a second key or button per control, per-game controls, turbo, combos, service and test keys, 4-way stick, mouse / trackball / light gun, two real mice |
| **Game Options** | A game's DIP switches and the core's settings in one window with search, "changed only" and per-game saving; the core's cheat list; Cheat Search |
| **Saving** | 10 save-state slots with thumbnails, rewind, auto resume, rolling backup states, undo for a state load, high scores |
| **Netplay** | Two to four PCs over a LAN or the Internet, a host list, optional session code, router port opening (UPnP) |
| **Extras** | Run-Ahead (less input lag), recording (video + audio, audio, GIF, input), screenshots, a Pause Menu, a core update checker |
| **Looks** | Light, Dark and seven colored dark themes (Sapphire, Ruby, Emerald, Amethyst, Amber, Aquamarine, Diamond), accent colors, a Classic or Modern style, a Large interface |
| **Languages** | Translations are plain `.po` files in a `Languages` folder (Options > Language); only English ships, `Template.pot` is the template |
| **Portable** | No installation; copy the folder to a USB stick and it keeps working |

---

## Screenshots

| | |
|---|---|
| ![Game list, light theme](source/images/screenshots/gamelist-light.png) | ![Grid view with cover art](source/images/screenshots/grid-covers.png) |
| Game list (light theme) | Grid view with cover art |
| ![Controls window](source/images/screenshots/controls.png) | ![Settings window](source/images/screenshots/settings.png) |
| Controls window | Settings window |

---

## Quick Start

1. Put `FinalBurn Neo EX.exe` in a folder of its own, and the FinalBurn Neo libretro core in its `Plugins` folder
   (see [The core](#the-core); the Flycast core for the Atomiswave games goes there too). Run the program: it creates its data folders next to itself on first start.
2. Put your game sets (`goldnaxe.zip` ...) in a folder, and your BIOS sets (`neogeo.zip` ...) in `System`.
3. Open a game in any of these ways:
   - **File > Open Game** (Ctrl+O),
   - drag a zip onto the window,
   - **File > Game Folder** (Ctrl+R) to choose a folder of games,
   - pass the game on the command line.
   For an Atomiswave game (`mslug6.zip`...) also put the BIOS set `awbios.zip` (zipped) in `System` and choose Direct3D 11 as the renderer
   (see [Atomiswave games](#atomiswave-games)).
4. Play. The keyboard works at once (see [Controls](#controls)); a connected gamepad needs no setup either.

Both a 64-bit (`FinalBurn Neo EX.exe`) and a 32-bit (`FinalBurn Neo EX-32bit.exe`) build exist. Use the 64-bit one
if you are not sure; the 32-bit one has no shaders, because the shader library has no 32-bit version.

Most settings are in **Options > Settings...** (tabs: General, Video, Audio, Input, Emulation, OSD). Hover over any
option for a short description. **Help > User Guide** inside the program explains every menu item and the Settings,
Controls, Game Options, Cheats and Netplay windows.

### The core

The emulators are separate files: the libretro builds of FinalBurn Neo and of Flycast (for the Atomiswave games). A release zip has them in `Plugins`; if you build from source, take them from the
libretro nightlies. FinalBurn Neo: ([64-bit](https://buildbot.libretro.com/nightly/windows/x86_64/latest/fbneo_libretro.dll.zip),
[32-bit](https://buildbot.libretro.com/nightly/windows/x86/latest/fbneo_libretro.dll.zip)), rename it and put it in
`Plugins`:

| Program | File in `Plugins` |
|---|---|
| 64-bit | `fbneo_libretro-64.dll` |
| 32-bit | `fbneo_libretro-32.dll` |

Flycast ([64-bit](https://buildbot.libretro.com/nightly/windows/x86_64/latest/flycast_libretro.dll.zip),
[32-bit](https://buildbot.libretro.com/nightly/windows/x86/latest/flycast_libretro.dll.zip)) is renamed the same way: `flycast_libretro-64.dll` and `flycast_libretro-32.dll`.

**Help > Check for Core Updates...** looks for a newer FinalBurn Neo core and then for a newer Flycast core, `flycast_libretro-64.dll` (`-32`), which it offers to download when `Plugins` has none (one dialog shows both cores and asks once) and, if you say Yes, downloads the newer ones into `Plugins` (the old
one is kept as `.bak`) and offers to restart. It is grayed while a game runs, because the core is in use. Save
states made with the old core may not work with the new version.

FinalBurn Neo has a non-commercial license and Flycast is under the GNU GPL 2 or later; see [License](#license).

### Games

Keep the sets **zipped**: FinalBurn Neo opens the zip itself. A clone set needs its parent's zip: beside it, or in
another of your Game Folders (the program then links it for the core when the game starts). A set with missing files
shows the core's own error screen, which lists them; **Tools > Game Audit** checks every set at once.

Windows 10 version 1903 or later is recommended: it lets game and folder names use any language.

### Atomiswave games

FinalBurn Neo does not emulate the Sammy **Atomiswave** board (Metal Slug 6, The King of Fighters XI and NeoWave, Samurai Shodown VI, NeoGeo Battle
Coliseum, The Rumble Fish 1 and 2, Guilty Gear Isuka and the other sets of MAME's `awbios` family). These sets are run by the **Flycast** libretro core instead;
the program chooses it by the set's name. What it needs:

* `Plugins\flycast_libretro-64.dll` (`-32` for the 32-bit program; the plain name `flycast_libretro.dll` is also looked for), from the libretro nightlies
  (a release zip has it; **Help > Check for Core Updates** downloads it if it is missing).
* The BIOS set `awbios.zip` (zipped) in the **System** folder. The program copies it to `System\dc`, where Flycast looks for it.
* The game's zip in a Game Folder, named as MAME names it (`mslug6.zip`).
* **Direct3D 11** as the renderer (Settings > Video): Flycast draws with the graphics card and the program gives it its own Direct3D 11 device. With
  another renderer the game does not start and the box says so.

The picture the core draws is read back from the graphics card into the program's frame buffer (RGB565, like the picture of every other game), so the render
filters, shaders, scanlines, brightness and color settings, screenshots, recordings and the save-state pictures work on these games as on the others. The core
draws the game's own 640 x 480 (its internal resolution is kept there). **Rewind** works, in a lighter way than for the other games (their state is 37 MB, too much to keep at every frame): the picture and the sound of every frame are kept, and the game's state only about four times a second. While the key is held the pictures go back and the sound plays backwards; when it is let go the game goes on from the picture that was on show (the core runs a few frames to catch up, which can take a moment). The History Size setting is used for both parts (the part with the states is at least 190 MB whatever is chosen, and the part with the pictures takes half of it; together about 600 MB at 256 MB). Run-Ahead is off for them. **Netplay** is allowed but has not been tried: both PCs need the same game, the same Flycast core, the same program and the same Game Options, and the 37 MB state of the game is compared between the PCs every 60 frames (a moment of work, about every two seconds); a "desync" message would mean the core is not deterministic enough for it.

**Light gun games** (Ranger Mission, Extreme Hunting 1 and 2, Sports Shooting USA, Sega Clay Challenge): when one starts, Player 1 is made a light gun by itself, for that run only and nothing is saved, so the next game starts as before (a Player 1 device you chose yourself for the game is kept). **Settings > Input > Light Gun > Pointer** is Crosshair by default (it was Arrow; a saved Arrow is changed to Crosshair once): the program's crosshair shows over the picture; Arrow and None are kept if you choose them.

**Cheats.** The Flycast core has no cheat engine, so the program applies them: **Add Cheat** in the Cheat Search writes the address into the game's cheat file (the same file and format as for the other games), and the cheats of that file are read when the game starts and listed in **Tools > Cheats**. A cheat that is on writes its bytes into the main RAM (the address is the SH-4 one, from 0C000000) after each frame, a few seconds after the game has started. The Cheat Search itself works on that RAM (First Scan, Next Scan, Freeze, Change Value); the CPU number of Add Cheat is not used. There is no cheat database for these games. The Dreamcast CodeBreaker list (`fcdcheats`, from GameHacking.org and others) has seven cheats for **Metal Slug 6** (Dreamcast version): they are in the zip as `Cheats (Atomiswave)\mslug6.ini` (copy it to `System\fbneo\cheats`). It is untried: its addresses are the Dreamcast version's (they may differ from the arcade game's, and they patch the game's program code, which the core's code cache may not notice).

The settings that are options of the FinalBurn Neo core and do nothing for these games are **grayed** while one runs (the choice stays and counts again for the next FinalBurn Neo game): Run-Ahead, Neo Geo Mode, Memory Card, Allow Patched Romsets, CPU Clock, Analog Speed, Diagnostic Input, the core's crosshair, Core Sample Rate, Sample and FM Interpolation, the low-pass filter, Save High Scores, Force 60 Hz, 32-Bit Color Depth, Frameskip, and SOCD in the Controls window.

**Game Options** lists Flycast's own settings; the ones that belong to the Dreamcast (memory cards, cable, language, network) are left out. The game list has the year and maker of the sets where they are known.

**Controls.** The board has five buttons, A B C D E (KOF XI: A light punch, B light kick, C strong punch, D strong kick, E special attack). The core names four of them (A, B, X, Y: the program's A, B, X, Y one for one), and takes the fifth, E, from the R button of the libretro pad without naming it (checked in Flycast's source), so the Controls window shows its own **5 Buttons (Atomiswave)** picture (A C E over B D, as the board and KOF XI show them; the Layout list has it too). Keyboard: A, B, C, D are the numeric keypad 1, 2, 4 and 5 and **E is Numpad 3** (Start is Enter); on an Xbox pad the buttons of the same names and **E is Right Bumper**. Games that use only four buttons are not affected. The left stick of a pad also works as the D-pad (and goes to the game as a stick as well, for the few Atomiswave games that read one). The core's L Trigger and R Trigger do nothing on this board. Atomiswave games run in free play at first (Flycast's own setting), so no coin is needed; Coin is Select. **Clean Reset** (Emulation menu, Atomiswave games only): Reset keeps the credits, because the game keeps them in a file that is read again when it restarts (`Saves\reicast\<set>.nvmem`); this item starts the game again with that file deleted, which also clears the game's own settings and high scores (it asks first).

**Clean Reset** (Emulation menu, grayed for other games): **Reset** keeps the credits, because Flycast writes what the game saves (credits, its own settings, high scores) to `Saves\reicast\<set>.nvmem` and `.nvmem2` when the game ends or restarts and reads it back when the game loads. Clean Reset asks first, then restarts the game and deletes `Saves\reicast\<set>.*` after the core has written it and before it loads the game again, so the game starts as new. It is not available in Netplay.

**Netplay** works for these games like for the others (it is the same program on both PCs; the state is 37 MB).

**Service and test menu:** it works only when Flycast's own "allow service buttons" setting is on in Game Options (the service and test buttons are L3 and R3 of the pad); the program does not set it for you.
The sets have no completeness check (Game Audit skips them). Flycast's own settings are in Game Options (its threaded rendering is kept off). The Region column of the game list follows the tags in the set's name, so only the sets named "(Japan)" show a region.

---

## Folders

Everything is relative to the program, so the folder can be moved or copied.

If the program's own folder cannot be written to (for example in `Program Files`), the program keeps these folders
and files in `%LOCALAPPDATA%\FinalBurn Neo EX` instead (**File > Open FinalBurn Neo EX Folder** opens the one in
use). `System`, `Languages`, `Plugins`, `Shaders` and `Images\Bezels` are still read from beside the program first.

```
FinalBurn Neo EX.exe
Plugins/               the DLLs the program loads when needed: fbneo_libretro-64.dll (the emulator),
                       flycast_libretro-64.dll (the Atomiswave games) and librashader.dll (shaders; with
                       Direct3D 12 also dxcompiler.dll and dxil.dll)
finalburn-neo-ex.ini   all settings
ROMs/                  a place for your games (add it under Game Folders; any other folder works just as well)
System/                BIOS sets (neogeo.zip, pgm.zip ...) and the core's own data:
  fbneo/               hiscore.dat, cheats/ (<set>.ini), IPS patches, samples ...
  fbneo/DIPs/          the options of each game (<set>.cfg), see Game Options
  dc/                  awbios.zip, the Atomiswave BIOS (copied here from System when needed)
Saves/                 NVRAM, memory cards and high scores written by the core (Saves/netplay-temp is used by netplay;
                       Saves/reicast holds the saved memory of the Atomiswave games)
States/                save states
Screenshots/           PNG screenshots
Images/                Covers/ (cover art, matched to games by file name) and Bezels/ (bezel images)
Recordings/            Video, Audio, GIF and Input recordings
Languages/             translations (Name.po), see Languages below
Profiles/              controller profiles, and the controls of single games (Per-Game Controls)
Shaders/               shader presets you pick (created on first use)
Logs/                  finalburn-neo-ex.log (with Enable Log) and the crash report (with Enable Crash Report)
```

**Settings > General > Data Folders...** moves any of these folders (System, Images, Languages, Profiles, Recordings,
Saves, Screenshots, Shaders and States) somewhere else: a list of the folders and their paths, with **Change...**
and **Restore Defaults**. A path starting with `.\` (or an empty box) means beside the program; files already in the
old place are not moved. **Settings > Emulation > Troubleshooting > Factory Reset...** deletes the settings file and
starts the program again as a new copy.

Covers are grouped per hardware and per game: `Images/Covers/<hardware>/<set>.png` (or `.jpg`, `.bmp`, `.gif`; a
file named like the set in `Images/Covers` itself works too).

---

## Controls

### Keyboard Defaults (Player 1)

Player 1 starts on the arrow keys or W, A, S, D for the joystick and on the numeric keypad for the fire buttons,
laid out like the picture of the pad. **Start** is Enter and **Coin** is Select (Right Shift).

| Layout | Keypad |
|---|---|
| Standard, Capcom, Sega | `4 5 6` over `1 2 3` (the buttons at the top of the picture have no key, B7 / B8 and the extra Capcom ones too) |
| Neo Geo | A B C D = `1 2 4 5` (the top row has no key) |

Keys you set yourself are never changed by an update.

### Gamepad Defaults (XInput)

The left stick and D-pad move. On an Xbox pad the **Standard** layout is: X, A, B for B1, B2, B3 and Y, RB, RT for
B4, B5, B6. The **Sega** layout gives A X, B A, C B over X Y, Y RB, Z RT. **Neo Geo** and **Capcom** keep the
older layout (B1 A, B2 B, B3 X, B4 Y, B5 RT, B6 RB); in the Neo Geo layout the picture's AB and CD (B5 and B6) have no pad button, as they have no key, until you give them one. Start is Start and Back is Coin. LB fast-forwards and LT rewinds.
The right stick is a set of four extra buttons that can be assigned like any other, and by default it does the
save-state shortcuts.

### Other Pads (DirectInput)

Pads that Windows does not show as an Xbox pad are read through DirectInput: PlayStation pads, Nintendo pads and other
joysticks. Pick one in **Input > Controls... > Input Devices** and its buttons start in a layout that fits it: the
left, bottom and right face buttons and the top button in the same places as on an Xbox pad, and the right shoulder
and trigger as B5 and B6. The pad's layout comes first from its maker, then from a small copy of SDL's game controller
database built into the program (`controllerdb.bin`, looked up by the pad's USB vendor and product id). Everything can
be changed in the same window. The log (**Settings > Emulation > Enable Log**) lists each pad with its vendor and
product ids. DirectInput joysticks give no trigger values (XInput pads do).

### Changing the Controls

**Input > Controls...** has a tab for each of up to six players (and an Extras tab).

- Click a button, then press the key or gamepad button you want. The same press works for keyboard and pad; there is no
  separate mode. **Esc** or a right click cancels. **Auto Assign** goes through all the buttons in turn.
- A pad button can have a second key (or a second gamepad button): **Shift+click** it, or right-click it and choose
  **Set Second Key** (**Set Second Button** for a gamepad); either one presses it and the row shows both. **Clear**
  removes both.
- **Layout** chooses the picture of the pad: Automatic follows the running game (Neo Geo, Capcom, Sega and Atomiswave
  boards get their own pad; everything else the Standard one), or pick Standard, 4 Buttons (Neo Geo), 6 Buttons (Capcom: LK MK LP
  MP HK HP), 6 Buttons (Sega: A B C under X Y Z) or 5 Buttons (Atomiswave: A C E over B D). While a game runs the buttons it does not use are dimmed, and the
  window shows the names the game itself gives each button.
- **Turbo** is a box beside each fire button; **Turbo Rate** sets how fast.
- **Deadzone** sets how far a stick must move before it counts.
- **Input > Per-Game Controls** gives the running game controls of its own, kept in `Profiles\<game name>.cfg`.
- **Profiles** (Load / New / Save / Delete) keep whole control setups in the `Profiles` folder.
- **Restore Defaults** puts the controls back to the layout's defaults, keeping your hotkeys and other settings.
- **Input > Service Keys...** sets keys and pad buttons for the cabinet's four extra buttons (the defaults are F9 and
  F11 for the first two); hold Start of Player 1 for a second to open a game's own test menu.
- **Settings > Input > 4-Way Stick (No Diagonals)** removes diagonals; **SOCD** (in the Controls window) chooses what
  happens when Left and Right (or Up and Down) are held together. **Left Stick is Analog** (Settings > Input) sends
  sticks and triggers to games that steer with them.
- **Gamepad Hotkeys...** puts shortcuts on pad buttons: fast forward, rewind, turbo, states and slots, pause, reset,
  screenshot, fullscreen, mute and more. An optional hold button keeps the pad free for the game until it is held.
- **Input > Enable Background Input** keeps pad input working while another window has focus.

### Guns, Mice and Analog

**Controls > Extras > Player Devices** (Player 1 / Player 2) chooses Gamepad, Light Gun or Mouse / Trackball.
**Light Gun for Gun Games** (Settings > Input, off by default) picks a light gun for a game that asks for one. A gun is
aimed with the mouse pointer over the picture (Player 2's gun or mouse uses the right stick of their pad); the program
draws a crosshair, or the core's own crosshair can be used (**Core's Own Crosshair**). **Settings > Input > Two Mice** gives each
player a real mouse (Raw Input). **Settings > Input > Mouse Speed** (25% to 300%) scales a mouse or trackball.
**Confine Mouse to the Picture** keeps the pointer inside the picture; **Ctrl+G** lets go of the mouse (and holds it
again), as does the Windows key. A mouse or trackball game keeps the pointer in the middle of the picture.

### Combo Buttons

On the Extras tab, one key or pad button can press several game buttons. Pick a row, choose the **Trigger**, then click
the game buttons to add. **Hold** keeps a button down for a time or until you press it yourself, and **Pause** waits
before the next one. Up to 12 combos; **How It Works** in the window has an example.

### Keyboard Shortcuts

Every shortcut can be changed in **Input > Hotkeys...**, where a **Disable Hotkeys** check box turns all the keyboard
shortcuts off at once (Esc to leave fullscreen keeps working). The defaults:

| Shortcut | Action |
|---|---|
| Ctrl+O / Ctrl+R | Open a game / Game Folder |
| F2 (or Pause) / F3 | Pause / Stop |
| F4 | Reset |
| F5 / F8 | Save / load the selected state slot |
| 0 - 9 / Shift+0 - 9 | Load / save that slot directly |
| F6 / F7 | Previous / next slot |
| Ctrl+F5 / Ctrl+F8 | Undo the last save / load |
| Tab (hold) | Fast forward (the speed is Settings > Emulation > Fast Forward Speed) |
| Backspace (hold) | Rewind |
| Ctrl++ / Ctrl+- / Ctrl+0 | Game speed faster / slower / normal |
| `\` | Advance one frame while paused |
| Ctrl+P | Pause Menu (Resume, Save State, Load State, Save Screenshot, Sound, Fullscreen, Reset, Quit) |
| Alt+Enter, Esc | Fullscreen / leave fullscreen |
| Ctrl+M | Mute |
| Ctrl+T | Show / hide the frame rate |
| Ctrl+C | Cheats |
| Ctrl+F | Search the game list |
| Ctrl+H | Hide / show all the bars (menu bar, toolbar and status bar) |
| Ctrl+G | Release / hold the mouse |
| F12 | Screenshot |
| Shift+F11 / Ctrl+F11 / Ctrl+F12 / Alt+F11 | Record video / audio / GIF / stop |
| F1 | List of shortcuts |

---

## The Game List

**File > Game Folder** (Ctrl+R) chooses the folder of your games and shows them. Double-click one to play, or right-click for more: play with a saved
state, edit its cheats, cover image, favorite, remove from recently played, create a desktop shortcut, open its game
location, Game Information.

- **List or grid.** **View > View Mode**. The grid shows cover art; its size runs from Tiny to Extra Large and the
  shape, rounded corners and captions are in Settings > General. *Hardware Badge on Covers* puts a short tag in the
  corner of each cover (CPS2, NG, SYS16 ...) and *Region Flags* draws a small flag per region.
- **Columns.** Name, Hardware, Manufacturer, Genre, Region, Year, File Size and File Type, from FinalBurn Neo's own
  list: full name, hardware, maker, year and parent. Right-click the column header to choose them; the columns keep
  their widths and follow the window.
- **Search and filters.** Type in the search bar (Ctrl+F). Search words narrow by one field: `year:1991`,
  `hardware:cps1`, `maker:capcom`, `genre:fighter`, `region:usa`, `type:zip`, `fav:yes`. The filter bar narrows by
  hardware, manufacturer, genre and region, and lists only what your folders have.
- **Several folders.** **Settings > General > Game Folders...** adds more folders, removes any of them, and excludes
  folders from the scan. Subfolders are scanned too.
- **Clones.** *Group Clones Under Parent* puts a clone under its parent; a clone's parent or BIOS zip may be in another
  Game Folder.
- **Completeness.** Each set is checked against the arcade `.dat` (only the zip directories are read) and an
  incomplete one is shown as "[incomplete: N missing]"; *Hide Incomplete Sets* hides them (off by default).
  **Tools > Game Audit** lists every set with its state, the missing files by name and checksum, the parent and BIOS
  zips it needs, and saves a report.
- **Tidy names.** *Clean Game Names* hides tags like `(World 910522)`.
- **Recently played, favorites, groups.** A *Recently Played* group at the top, stars for favorites (and *Show Favorites
  Only*), *Group by Hardware*, a letter strip, sortable columns, and the *Hide Mouse Pointer* option for playing.
- **Typing** a letter jumps to the game that starts with it. **Dropping** a zip on the window opens it.

---

## Game Options and Cheats

**Tools > Game Options** lists a game's DIP switches and the core's settings (a list with a drop-down for each value).
It has a search box, *Changed only*, a Default column and *Reset This One*; **OK** keeps the changes and **Cancel** puts
them back. The values are kept per game in `System\fbneo\DIPs\<set>.cfg` and put back at the next start. A DIP switch is
usually read when the game starts: use **Emulation > Reset** after changing one. Settings that the program has a row for
(CPU Clock, Neo Geo Mode, Memory Card, Allow Patched Romsets, Analog Speed, Test Menu Buttons, the core's crosshair, ...)
are in **Settings** and apply to every game; the game's own file keeps only what differs.

**Tools > Cheats** (Ctrl+C) lists the cheats of the game's cheat file: FinalBurn Neo's own
([FBNeo-cheats](https://github.com/finalburnneo/FBNeo-cheats), `<set>.ini`), which go in `System\fbneo\cheats`. *Edit
Cheats* in the game list's right-click menu opens the same window without starting the game. The core has no raw
cheat codes: cheats are the core's own list.

**Tools > Cheat Search** finds where a game keeps a value (lives, energy): *First Scan*, play until it changes, *Next
Scan* for the new value or for *Changed* (the Find setting), repeat; then freeze the address. *Add Cheat* puts the address in the game's
cheat file. It needs the core to show the game's memory, and is not available during netplay. Values can be
frozen or set, and a scan can be undone.

**Settings > Emulation > Troubleshooting > Clean Up Game Option Files...** removes, from every game's file, the lines
that older builds wrote for the program's own settings.

---

## Saving Your Game

- **Save states.** Ten slots, each with a thumbnail and the time it was saved. **Manage States...** shows them all;
  left-click a slot to load it, right-click to save to it, save it to a file or delete it. States can also be saved to
  and loaded from a file.
- **Undo.** *Undo Load State* and *Undo Save State* go back one step.
- **Run-Ahead (Settings > Emulation > Input Lag; off by default).** Cuts the delay between a button press and the
  picture: each frame the game is run 1 or 2 frames ahead in secret with the same buttons, the picture of the last one is
  shown, and the game goes back (a saved state) to where it really is. It makes the PC work 2 or 3 times as hard per
  frame. Not used in netplay or at another game speed than 100%.
- **Rewind.** Hold Backspace to run recent play backwards. A bar shows how much history is left. *Enable Rewind* (Settings
  > Emulation) switches it on; *Rewind Speed* is Slow, Normal (the default), Fast or Very Fast; *Rewind History Size* is
  128 MB to 1 GB (256 MB by default). Heavy boards need a large history. Not available in netplay.
- **Fast Forward.** Hold Tab; *Fast Forward Speed* (Settings > Emulation) is 2x to 16x (4x by default).
- **Auto Resume.** The game is saved when you close it and you are asked whether to carry on next time.
- **Backup State.** Optionally saves quietly every few minutes into rolling backups (**Emulation > Load State > Load
  Backup State**).
- **Skip intro.** Optionally runs the first few seconds (of game time) of a game at full speed.
- **High scores.** *Save High Scores* (Settings > Emulation > Game and Core) keeps the high scores of the games that have
  them (needs `hiscore.dat` in `System\fbneo`). NVRAM and memory cards are written by the core into `Saves`.

---

## Picture

### Renderer, Size and Shape

- **Video > Renderer:** GDI (CPU), Direct3D 9, Direct3D 11 or Direct3D 12 (Windows 10; the same picture, filters,
  overlays and shaders as Direct3D 11). Each falls back to GDI by itself when it is not available. **Settings > Video >
  Adapter** picks the graphics card; **Fullscreen Monitor** the screen; **Variable Refresh Rate** (Direct3D 11 and 12)
  follows the screen's own refresh.
- **Window Size** 1x to 10x, fullscreen as a borderless window or exclusive with its own resolution, hide the mouse
  pointer after a few seconds. *Start Game in Fullscreen*, *Lock Window Shape When Resizing*.
- **Aspect Ratio:** *Core Provided* (the default: the shape the core asks for), 1:1, 4:3 or 16:9. **Integer Scaling**
  keeps every pixel the same size. **Scaling Filter** (Nearest, Sharp Nearest, Bilinear, Sharp Bilinear or Bicubic).
- **Rotation.** Vertical games are turned as the core asks; *Rotation* turns the picture by hand.
- **Light Gun Border:** a white frame round a smaller picture while a light gun is in use, for guns that find the
  screen with a camera (off by default).
- **Picture Adjustments:** Brightness, Contrast, Saturation, Gamma and Hue (sliders, with *Restore Defaults* and
  *Cancel*), Brighten, Color Correction.
- **Visual Effects:** Scanlines (25 - 100%), a bezel image drawn around the picture in fullscreen, *Reset Window Size*.
- **Frameskip** (FinalBurn Neo's own: Auto, Manual, Fixed), *Force 60 Hz*, *Limit Redraws* while lists are open.

### Render Filters

**Video > Render Filter** applies a pixel filter before the picture is scaled to the window. They are built into the
program.

| Filter | Result |
|---|---|
| Scale2x, Scale3x, Scale4x | Smooths diagonals of pixel art and keeps the rest (Scale4x is Scale2x run twice) |
| MMPX 2x, MMPX Enhanced 2x | A pixel-art magnifier that keeps lines and shapes clean without adding colors; Enhanced also blends dithering and soft edges |
| ScaleFX 3x | Follows edges up to level 6 with smooth changes of slope, and only uses colors that were in the picture (a little heavy) |
| Eagle 2x / 4x | Classic Eagle rules; can thin single-pixel lines |
| 2xSaI / 4xSaI, Super 2xSaI / 4xSaI | The classic "Scale and Interpolate" look; the Super ones are softer |
| Super Eagle / Super Eagle 4x | A smoother Eagle: keeps diagonals going and blends the corners |
| Smooth 2x / 4x | Edge-directed corner smoothing; crisp and cheap |
| HQ2x / HQ3x / HQ4x | The real hqx by Maxim Stepin: smooth corners that keep the pixel art's shapes |
| LQ2x | A lighter, faster cousin of hq2x |
| xBR 2x / 3x / 4x | Hyllian's xBR: smooth diagonals and curves, sharp edges |
| **xBRZ 2x to 6x** | The real xBRZ: smooth curves and clean thin lines; slightly softer |
| Scanlines 2x / 3x / 4x, Glow Scanlines 3x | Rows dimmed; Glow lets bright pixels bleed a little sideways |
| CRT 3x (RGB Mask), CRT Aperture Grille 3x, CRT Shadow Mask 3x | Phosphor stripes or dots plus scanlines |
| CRT Geom 3x | The classic CRT-Geom: curved glass, beams that widen with brightness, a dot mask (**very heavy**) |
| LCD Grid 2x - 6x | The pixel grid of a handheld screen |

The 5x and 6x sizes (and xBRZ) make a large picture, so they ask a lot of the processor. The **Render Filter** menu
lists the families in sub-menus; the resizing methods are in **Scaling Filter**, which scales the picture to the window
after the render filter.

### Shaders

**Video > Shaders > Preset...** loads a RetroArch-style `.slangp` preset (CRT looks, phosphor masks, upscalers) through
[librashader](https://github.com/SnowflakePowered/librashader). It needs the **Direct3D 11 or Direct3D 12** renderer and
the **64-bit** program, and `librashader.dll` in the `Plugins` folder (with Direct3D 12 also `dxcompiler.dll` and
`dxil.dll`, Microsoft's DirectX Shader Compiler, in the same folder).

**Preset Browser...** lists every preset of the `Shaders` folder and the folders below it in one window with a search
box; the preset you pick is used on the running game at once and marked "(in use)". **OK** keeps it, **Cancel** puts back
the one that was in use when the window opened, **None** switches shaders off, **Parameters** opens the preset's own
settings, **Open Folder** the `Shaders` folder. **Shader Parameters...** is a list of the preset's settings with a
search box and a slider (OK keeps the changes, Cancel puts them back). **Skip Render Filter with Shaders** gives the
shader the game's own picture instead of one the render filter already enlarged.

### Looks of the Program

- **Theme** (View > Theme, or Settings > General): *System* (follows Windows), *Light*, *Dark*, or one of seven colored
  dark themes: **Sapphire** (blue), **Ruby** (red), **Emerald** (green), **Amethyst** (purple), **Amber** (yellow),
  **Aquamarine** (cyan) and **Diamond** (silver). A colored theme tints the grays toward its color: the background, text
  boxes, lists, menus, toolbar, title bar (Windows 11), buttons, drop-downs and scroll bars all follow it.
- **Style:** *Classic*, or *Modern* with flat rounded buttons, check boxes, drop-downs and tabs, rounded window corners
  and a themed title bar (Windows 11), and Segoe UI text.
- **Accent Color:** *Default*, Blue, Brown, Crimson, Gold, Gray, Green, Indigo, Lime, Magenta, Navy, Olive, Orange, Pink,
  Purple, Red, Sky Blue, Teal, Violet or Yellow, for selections, tabs and list headings.
- **Colorful Icons**, **High Contrast Mode** (the program follows Windows' high-contrast colors while they are on), and
  **Interface Size:** Normal or Large (the program restarts to change it).
- **On-screen messages (Settings > OSD):** position, size, color, time, how many show at once, and a frame-rate counter.

### Languages

The text of the program is English. **Options > Language** lists the languages found in the `Languages` folder: a
translation is a plain `Name.po` file (UTF-8) with `msgid` / `msgstr` pairs. `Languages/Template.pot` has every text
of the program; copy it to `Name.po`, translate the `msgstr` lines and put the file in `Languages`. `tools/check_po.py`
checks a translation (the `%s` and `%d` markers have to match, or the text stays English), and `tools/make_pseudo.py`
makes a test language with longer texts to see where something is cut off. The program changes language when you pick it
(it asks to restart).

---

## Sound

**Settings > Audio** and the **Audio** menu: volume, latency, *Sample Rate* (44100 or 48000 Hz), *Interpolation* (the
core's sample and FM interpolation), *Mono*, *Stereo Width*, *Crossfeed* (headphones), *Bass Boost*, *Overdrive*,
*Even Out Loudness*, and the core's own *Low-Pass Filter*. **Audio Backend:** Windows Classic (waveOut), XAudio2, WASAPI
(Shared) or WASAPI (Exclusive); **Sound Device** picks the speakers or headphones. *Mute When Inactive* and *Pause When
Inactive* are in Settings > Emulation. If the sound device changes while a game runs, the program follows it.

---

## Recording and Screenshots

- **Screenshots:** F12 saves a PNG into `Screenshots`; *Screenshot Output* and *Screenshot Size* (Settings > Video) choose
  what it contains and how big it is.
- **Recording:** **Tools > Record** has *Video + Audio* (MP4: H.264 + AAC, through Media Foundation), *Audio Only* (`.wav`)
  and *Animated GIF*; the size and quality are in Settings. Files go into `Recordings`.
- **Input recording:** **Tools > Record > Record Input...** records your presses for a game and **Play Input Recording...** plays
  them back. Not available during netplay.

---

## Netplay

**Tools > Netplay...** has *Host a Game* and *Join a Game*. Two to four PCs play together over a LAN or the Internet;
every PC runs the same game with the same program. The input delay is in frames (more is smoother on a slow network).

- **Host:** choose the port (55455 by default), the number of PCs (2 to 4), the input delay, an optional **Session Code**
  and, if friends outside your network should join, **Open the Port on My Router Automatically (UPnP)**. Press **Host**;
  the game starts when everyone has joined.
- **Join:** **Find Hosts** lists hosts on your network (the list scrolls when it has to); pick one, or type its address,
  port and the session code, and press **Join**.
- With two PCs each PC has two players (the host Players 1 and 3, the guest 2 and 4); with three or four PCs each PC has
  one player (on their own Player 1 keys).
- The host and the guests compare the state of the game when the session starts (a hash is written to the log) and the
  session ends on a difference. The session uses an empty `Saves\netplay-temp` folder so each PC starts from the same
  saves. **Player 1 and Player 2 Device** must match on all PCs.
- A lost connection in a two-PC session is given a minute to come back; with more PCs a player who drops ends the
  session. Pause, reset, save states, rewind, fast forward, game speed, Game Options, cheats, Run-Ahead and the Settings that change the game itself (Neo Geo Mode, Memory Card, Allow
  Patched Romsets, CPU Clock) are not available during netplay.
- Light gun, mouse and analog sticks are sent for the host's Player 1 and the first guest's Player 2.

---

## Frontends and Command Line

The game is the last argument. Options go in front (a leading `-` or `--`).

| Option | Effect |
|---|---|
| `-f`, `--fullscreen` | Start in fullscreen (for this launch only) |
| `-w`, `--windowed` | Start in a window |
| `-x`, `--exit-on-close` | Quit when the game stops, so the launcher gets control back |
| `-s N`, `--state N` | Load save-state slot N (0 - 9) once the game has started |
| `--state-file FILE` | Load a state file |
| `-m`, `--mute` | Start muted |
| `--no-sound` | No sound at all: the sound device is not opened (this launch only) |
| `--runahead N` | Run-Ahead for this launch: 0 (off), 1 or 2 frames |
| `--fast-forward N`, `--ff N` | Fast Forward speed for this launch: 2 to 16 frames per shown frame |
| `-p`, `--paused` | Start paused |
| `--scale N` | Window size, 1 to 10 times the picture |
| `--config FILE` | Use another settings file (the folders of saves, states and covers stay where they are) |
| `--profile NAME` | Use a controls profile from the Profiles folder (it replaces the saved controls) |
| `-h`, `--help` | List the options |

```
"FinalBurn Neo EX.exe" --fullscreen --exit-on-close "C:\Games\goldnaxe.zip"
```

| Launcher | Setup |
|---|---|
| LaunchBox | Add the program as an emulator, put `--fullscreen --exit-on-close` in the default command-line parameters |
| Pegasus | `launch: "C:\Emulators\FinalBurn Neo EX.exe" --fullscreen --exit-on-close "{file.path}"` |
| Playnite | Arguments `--fullscreen --exit-on-close "{ImagePath}"` |
| ES-DE, EmulationStation, RetroBat | `"C:\Emulators\FinalBurn Neo EX.exe" --fullscreen --exit-on-close %ROM%` |
| Anything else | Anything that runs `"FinalBurn Neo EX.exe" [options] "<set>.zip"` |

**Settings > General > Keep Only One Instance** makes a second start (or a double-clicked game) open the game in the
copy that is already running.

---

## Known Gaps

* Only a first-run smoke test was done on Windows: other pads, two real mice, light guns, many game sets and other PCs and networks have had little testing.
* Completeness is by the `.dat`'s checksums: a real set missing an optional file the core can do without would be
  marked incomplete (so Hide Incomplete Sets is off by default).
* Netplay: gun and mouse only for the host's Player 1 and the first guest's Player 2; a player who drops from a session
  of three or four PCs ends it. Input delay only: there is no rollback.
* The 32-bit program has no shaders.
* Atomiswave games (the Flycast core): they need Direct3D 11, the picture is the 16-bit color of the program's frame buffer at the game's own 640 x 480, Run-Ahead is off, Rewind keeps a state only four times a second (letting go can take a moment), and cheats are applied by the program (the core has none). Tried on Windows: Metal Slug 6 and Guilty Gear Isuka, 64-bit and 32-bit, Netplay, light gun mode, Clean Reset and cheats; the other sets have had little testing.
* The artwork (logo, icon and the controller pictures) is original but simple (`tools/make_branding.py`,
  `tools/make_padpic.py`).

---

## Building from Source

You need MinGW-w64 (with `g++`, for the xBRZ filters) and zlib. Nothing else. The same source builds a 32-bit or a
64-bit program: **the compiler you use decides which one**.

### Cross-Compiling on Linux

```sh
sudo apt install mingw-w64 libz-mingw-w64-dev make
make -f Makefile.win32 CROSS=x86_64-w64-mingw32- -j8      # 64-bit
make -f Makefile.win32 CROSS=i686-w64-mingw32-   -j8      # 32-bit
```

### On Windows (MSYS2)

1. Install [MSYS2](https://www.msys2.org/) with the defaults.
2. Open **MSYS2 MINGW64** for the 64-bit program or **MSYS2 MINGW32** for the 32-bit one (each shell has only its own
   compiler on the path).
3. First time only: `pacman -Syu`, then install the tools in that shell:
   ```sh
   pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-zlib make     # in MINGW64
   pacman -S mingw-w64-i686-gcc   mingw-w64-i686-zlib   make     # in MINGW32
   ```
4. Go to the source folder and build: `make -f Makefile.win32 -j4`.

What you get (the name and the folders follow the compiler, so the two sizes never share files):

| Size | Program | Object files |
|---|---|---|
| 64-bit | `FinalBurn Neo EX.exe` | `build_win32_64/` |
| 32-bit | `FinalBurn Neo EX-32bit.exe` | `build_win32_32/` |

Both can be built one after the other with no cleaning in between. `make -f Makefile.win32 CROSS=... pack` strips the
program and copies `librashader.dll` (and `dxcompiler.dll` and `dxil.dll`, when they are in `librashader/`) to
`Plugins`. `make ... clean` removes the object folder of the size you build.

### Options

| Option | Effect |
|---|---|
| `DEBUG=1` | Keep symbols, no optimization |
| `XBRZ=0` | Leave out the xBRZ render filters (skips `xbrz/` and needs no C++ compiler). xBRZ is GPLv3: read `xbrz/README-xbrz.txt` first |
| `NAME=file.exe`, `OBJDIR=folder` | The program's file name and the folder of the object files (the defaults depend on the size; never share an `OBJDIR` between a 32-bit and a 64-bit build) |

### Checks without a game

`tools/selftest.sh` (MinGW-w64 and Wine) runs the checks that need no game: the real `netplay.c` as a host and guests
(2, 3 and 4 PCs, and a cut connection that has to come back) and the 4-way filter. `tools/testcore` is a tiny stand-in
libretro core for trying the windows without FinalBurn Neo.

---

## Source Layout

Everything is in this folder. The generated data files (`games.bin`, `crcs.bin`, `controllerdb.bin`, the pad pictures)
are built into the program as resources; the `tools/` scripts make them.

| File | Role |
|---|---|
| `main.c` | Window, menus, game start and stop, the emulation loop, command line |
| `fbcore.c`, `fbcore.h` | The libretro host: loads the core (FinalBurn Neo, or Flycast for the Atomiswave sets, with its Direct3D 11 interface), runs a set, core options (version 2), save states, memory, input and sound callbacks, the cheats of the Atomiswave games |
| `atomiswave.h`, `tools/add_atomiswave.py` | The list of the Atomiswave sets (name, title, genre, year, maker, light gun games) and the script that puts it in `games.bin` |
| `video.c`, `d3d9_video.c`, `d3d11_video.c`, `d3d12_video.c` | Picture: scaling, renderers, fullscreen, on-screen text, screenshots |
| `filters.c`, `xbrz_glue.cpp`, `mmpx_ex.cpp`, `xbrz/`, `xbr/` | Built-in render filters, including xBRZ, xBR, HQx and MMPX |
| `shader_chain.c`, `librashader/` | Shader presets through `librashader.dll` |
| `audio.c`, `audio_be.c` | Sound output and the sound backends |
| `input.c`, `hotkeys.c` | Keyboard, XInput, DirectInput, pointer devices, combos, shortcuts |
| `browser.c`, `coverart.c`, `history.c` | Game list, grid and covers, play history |
| `setcheck.c`, `ramsearch.c` | The set audit (completeness against the `.dat`); Cheat Search |
| `dialogs.c`, `settings.c`, `theme.c`, `toolbar.c`, `scrollfit.c` | Windows, the Settings dialog (made from a table of options), themes and styles, toolbar, scroll bars for windows that do not fit |
| `extras.c` | The Shader Preset Browser and Shader Parameters windows, file types, shortcuts, taskbar |
| `recorder.c`, `movie.c` | Recording video, audio and GIF; input recording |
| `netplay.c`, `upnp.c` | Network play and router port opening |
| `coreupdate.c` | Help > Check for Core Updates |
| `rewind.c` | Rewind |
| `config.c`, `config.h`, `log.c` | The settings file (INI) with its defaults; the optional log |
| `i18n.c`, `i18n.h`, `tools/` | Translations: the `.po` loader and the scripts that make `Languages/Template.pot` and the test language |
| `safecopy.h` | Bounded string copies for fixed buffers |
| `games.bin`, `crcs.bin`, `controllerdb.bin`, `pad_*.bin`, `tools/make_*.py` | The built-in game list, the set checksums, the pad layouts and the controller pictures, and the scripts that make them |
| `fbnex.rc`, `resource.h`, `fbnex.manifest` | Menus, dialogs, icon and visual styles |
| `libretro/` | `libretro.h` |

---

## License

The Windows front end (apart from the code listed below as taken from other projects) is Copyright (c) 2026 Hazem
Abdelghani.

**FinalBurn Neo has a non-commercial license: it may not be sold or used commercially**, and the core must keep its own
license text. The core is a separate file (a DLL loaded at run time) and is not part of this program: read FinalBurn
Neo's license before redistributing it with the program. The Atomiswave core, Flycast, is a separate DLL too, under the GNU GPL version 2 or later: if you give it away with the program, give its source (or the link above) with it.

Other code used here (libraries, and code ported from other projects):

| Code | By | License |
|---|---|---|
| FinalBurn Neo (the libretro core, not included) | The FBNeo team, from FinalBurn Alpha (Dave and others) | Non-commercial license of FinalBurn Neo |
| Flycast (the libretro core for the Atomiswave sets, `Plugins\flycast_libretro-64.dll`, not part of this source; [source](https://github.com/flyinghead/flycast) and [libretro port](https://github.com/libretro/flycast)) | flyinghead and the Flycast contributors (from Reicast and nullDC) | GPL 2 or later |
| `libretro_d3d11` interface (the structure the program fills in for Flycast, written in `fbcore.c` after libretro's `libretro_d3d11.h`) | The libretro authors | MIT |
| `libretro/libretro.h` | The libretro authors | MIT |
| xBR and HQx render filters (`xbr/`) | Hyllian, Maxim Stepin, Cameron Zemek and Treeki | LGPL 2.1 or later (`xbr/README-libxbr.txt`) |
| xBRZ (`xbrz/`) | Zenju (HqMAME) | GPLv3, with the MAME linking exception (`xbrz/README-xbrz.txt`); build with `XBRZ=0` to leave it out |
| stb_image (`stb_image.h`) | Sean Barrett | Public domain |
| librashader (`Plugins/librashader.dll`, `librashader/`) | chyyran | MIT, Apache-2.0 or MPL-2.0 |
| DirectX Shader Compiler (`dxcompiler.dll`, `dxil.dll`) | Microsoft | LLVM license (Apache-2.0 with LLVM exceptions) |
| MMPX and MMPX Enhanced (`filters.c`, `mmpx_ex.cpp`) | MMPX by Morgan McGuire and Mara Gagiu; MMPX Enhanced by CrashGG (adapted for Slang by hunterk) | MIT (MMPX) |
| ScaleFX 3x (`filters.c`) | A port of Sp00kyFox's ScaleFX shader passes | MIT (Copyright (c) 2016 Sp00kyFox) |
| CRT Geom 3x (`filters.c`) | A port of the CRT-Geom shader by cgwg, Themaister and DOLLS | GPL 2 or later |
| SDL_GameControllerDB (`controllerdb.bin`) | Sam Lantinga and the contributors of the database | zlib license |
| Lettering of the logo and icon | Inter ExtraBold | SIL Open Font License |

The shader presets are the RetroArch `.slangp` / Slang format, which librashader runs.

Capcom, SNK, Sega and the other names of makers and games are trademarks of their owners. FinalBurn Neo EX is not
affiliated with or endorsed by any of them. Use it only with games you own.
