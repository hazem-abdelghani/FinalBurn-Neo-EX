FinalBurn Neo EX v1.1.0
=======================

A Windows front end for FinalBurn Neo, the arcade emulator (Capcom, SNK Neo Geo, Sega, Konami, Taito,
Irem, Cave, Toaplan and many more). The front end is based on Genesis Plus EX, without the Genesis Plus
GX core or PicoDrive; the emulator is FinalBurn Neo, run as a libretro core. See README.md for the
whole manual (it is also in the source folder); Help > User Guide in the program explains every menu.

WHICH FILE TO RUN
-----------------
  FinalBurn Neo EX.exe          64-bit Windows (use this one if you are not sure).
  FinalBurn Neo EX-32bit.exe    32-bit Windows (no Shaders).
No installer: put the program in a folder of its own and run it. It makes its data folders beside
itself (or in %LOCALAPPDATA%\FinalBurn Neo EX when its own folder cannot be written to).

THE CORE
--------
  Plugins\fbneo_libretro-64.dll   (64-bit program)
  Plugins\fbneo_libretro-32.dll   (32-bit program)
The libretro build of FinalBurn Neo. The release zips have it in the Plugins folder (with the Flycast core and, in the 64-bit zip, the shader DLLs: see PICTURE AND SOUND).
To use a newer one, take it from the libretro nightlies (buildbot.libretro.com/nightly/windows/x86_64/latest/ or .../x86/latest/), rename it as above, and put it in
the Plugins folder. Help > Check for Core Updates looks for a newer FinalBurn Neo core and a newer Flycast core (one dialog shows both; Flycast is also downloaded when Plugins has none) and, if you say Yes, downloads the newer ones
into the Plugins folder (the old one is kept as .bak). Save states made with the old core may not work
with the new version. FinalBurn Neo has a non-commercial license (see LICENSE below).

ATOMISWAVE (1.1.0)
------------------
  Plugins\flycast_libretro-64.dll   (64-bit program; -32 for the 32-bit one)
  System\awbios.zip                 (the Atomiswave BIOS, zipped)
The sets of the Sammy Atomiswave board (mslug6, kofxi, kofnw, ngbc, samsptk, rumblef ...) are run by the Flycast core, which needs Direct3D 11 as the
renderer (Settings > Video). Filters, shaders, screenshots, recordings and Rewind work on them (Rewind keeps a state four times a second, so letting go of it can take a moment); Run-Ahead is off for them.

GAMES
-----
Keep the sets zipped (goldnaxe.zip). A clone set needs its parent's zip: beside it, or in another of
your Game Folders (the program then links it for the core when the game starts).
BIOS sets (neogeo.zip ...) go in the System folder (beside the program unless Data Folders moved it).
High scores, NVRAM and memory cards go in the Saves folder.
Use File > Open Game (Ctrl+O), drop a zip on the window, or pick a folder with File > Game Folder (Ctrl+R).
Tools > Game Audit shows which sets are complete and which files are missing.

CONTROLS
--------
Player 1: W A S D or the arrow keys for the joystick, the numeric keypad for the fire buttons
(4 5 6 over 1 2 3; Neo Geo: A B C D = 1 2 4 5), Enter = Start, Right Shift = Coin. A gamepad needs no setup.
Input > Controls: up to six players (a tab each), eight fire buttons B1 to B8 named as the running game
names them, a Layout for the pad's picture (Standard, Neo Geo, Capcom, Sega), Auto Assign, turbo, combos,
profiles, Restore Defaults. Shift+click a button adds a second key or button. Input > Per-Game Controls
keeps a game's own controls (Profiles folder). Input > Hotkeys changes every shortcut (F1 lists them).
Hold Start of Player 1 for a second to open a game's own test menu; Input > Service Keys sets keys
and pad buttons for the cabinet's service buttons.

GAME OPTIONS AND CHEATS
-----------------------
Tools > Game Options lists a game's DIP switches and settings (OK keeps, Cancel puts back); Tools > Cheats
(Ctrl+C) lists its cheats. The cheat files are FinalBurn Neo's own (github.com/finalburnneo/FBNeo-cheats,
<set>.ini): put them in System\fbneo\cheats. A DIP switch is usually read when the game starts: use
Emulation > Reset after changing one. Each game keeps its values in System\fbneo\DIPs\<set>.cfg.
Tools > Cheat Search finds where a game keeps a value (lives, energy) and freezes or sets it; Add Cheat puts the address in the game's cheat file.

GUNS, MICE AND ANALOG
---------------------
Controls > Extras > Player Devices (Player 1 / Player 2): Gamepad, Light Gun or Mouse / Trackball. Player 2's
gun and mouse use the right stick of their pad; Settings > Input has Two Mice (a real mouse for each player), Mouse Speed, Confine Mouse and Light Gun for Gun
Games. Ctrl+G lets go of the mouse (and holds it again). Settings > Input > Left Stick is Analog sends sticks and
triggers to games that steer with them; 4-Way Stick (No Diagonals) removes diagonals.

PICTURE AND SOUND
-----------------
Video > Renderer: GDI, Direct3D 9, Direct3D 11 or Direct3D 12. Render filters (xBRZ, HQx, xBR, CRT ...),
scaling, scanlines, bezels and Picture Adjustments are in the Video menu. Video > Shaders loads RetroArch
.slangp presets (Preset Browser...); it needs the Direct3D 11 or 12 renderer, the 64-bit program and
Plugins\librashader.dll (Direct3D 12 also needs Plugins\dxcompiler.dll and Plugins\dxil.dll).
Settings > Audio: volume, latency, sample rate, interpolation, stereo width, crossfeed, bass boost, the
core's low-pass filter, and the output device.

SAVING
------
10 save-state slots with thumbnails (F5 / F8, Manage States), undo, Auto Resume, rolling backup states,
Rewind (hold Backspace; Settings > Emulation), Fast Forward (hold Tab; its speed is in Settings >
Emulation), Run-Ahead (Settings > Emulation > Input Lag), Pause Menu (Ctrl+P).

NETPLAY
-------
Tools > Netplay: host (2 to 4 PCs) or join (Find Hosts, or type the host's address). All PCs need the same
program, game and game options. Pause, reset, states, rewind, fast forward and cheats are off during netplay.

COMMAND LINE
------------
FinalBurn Neo EX.exe [options] <set.zip>   (--help lists them): -f / -w fullscreen or window, -x exit when
the game stops, -s N load a state slot, -m mute, -p paused, --scale N, --config FILE, --profile NAME,
--runahead N, --fast-forward N, --no-sound.

IF A GAME DOES NOT START
------------------------
Settings > Emulation > Enable Log (or log=1 in the ini file), start the game, and send Logs\*.log.
A set with missing files shows the core's own error screen that lists them.

LICENSE
-------
FinalBurn Neo has a non-commercial license. This program and the core may not be sold or used commercially.
The Atomiswave core, Flycast (Plugins\flycast_libretro-64.dll, a separate DLL, not part of this program), is under the GNU GPL version 2 or later:
its source is at github.com/flyinghead/flycast and github.com/libretro/flycast.
Other libraries keep their own licenses; see README.md.
