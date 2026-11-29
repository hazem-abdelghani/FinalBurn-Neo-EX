/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  fbcore.h -- the emulator: FinalBurn Neo, run as a libretro core
 *  (Plugins\fbneo_libretro-64.dll / -32.dll). The program hands it the path
 *  of a ROM set (a zip), calls fb_run_frame() once per frame, and receives the
 *  picture and the sound through callbacks. The picture goes to the program's
 *  own frame buffer (video_core_frame), so render filters, shaders, scaling,
 *  screenshots and recording all work on it.
 ****************************************************************************/

#ifndef FBCORE_H
#define FBCORE_H

#include <stddef.h>

/* Starts the game (path of the zip, 7z or CD image). Returns 1 on success; on failure 0, and err (if given) says why. */
int  fb_load(const char *path, char *err, int err_len);

/* Stops it and unloads the library. */
void fb_unload(void);

/* 1 while a game is running. */
int  fb_active(void);
int  fb_aw_gun_run(void);                 /* an Atomiswave light gun game runs with Player 1 made a light gun by the program (this run only) */
int  fb_core_is_flycast(void);           /* the game that runs is an Atomiswave set: the Flycast core runs it (it draws with Direct3D 11) */
int  fb_core_info_flycast(char *out, int len);    /* the same for the Flycast core of the Atomiswave games (0 when it is not in the Plugins folder) */
int  fb_core_info(char *out, int len);    /* the core in the Plugins folder: its name and version (for the About window); 0 when there is none */

/* 1 when what runs is the core's own error screen (the set is incomplete, unknown or from another version): it says what is wrong, and has no state. */
int  fb_no_machine(void);

/* Starts the game again from power-on (netplay). 0 when that did not work. */
int  fb_restart(void);
int  fb_restart_clear(void);            /* the same, with the saved memory of an Atomiswave game (its credits, settings and high scores: Saves\reicast\<set>.*) deleted between the two */

/* A fingerprint of the machine, to compare the two PCs of a netplay game. */
unsigned long long fb_state_hash(void);

/* Runs one frame (reads the controls, draws into the program's own frame buffer) and returns how many sound
   frames (stereo pairs) it made, written to out. */
int  fb_run_frame(short *out, int max_frames);

void fb_reset(void);

/* Frames per second of the game (most are 60; some boards run at other rates). */
double fb_fps(void);

/* The sound rate the running game uses (0: none); the sound output follows it. */
int  fb_sample_rate(void);
int  fb_core_rotation(void);
int  fb_cheats_offline_begin(const char *set);   /* the Cheats window for a game that is not running: its cheat file's cheats are listed as options (0: no cheat file) */
void fb_cheats_offline_end(void);
int  fb_cheats_offline_active(void);
void fb_cheats_dir(char *out, int n);    /* the one cheat folder: the one FinalBurn Neo reads (System\fbneo\cheats) */
void fb_cheats_migrate(void);            /* moves the files of an old Cheats folder beside the program into it */
int  fb_cheats_file(const char *set, char *out, int out_len);   /* the game's cheat file in that folder; 1 when it exists */
void fb_set_runahead(int frames);        /* Settings > Emulation > Run-Ahead: 0 off, 1 or 2 frames (off in a netplay game) */
void fb_set_audio_extra(int rate_index, int lowpass);   /* the core's fbneo-samplerate (0 44100, 1 48000) and fbneo-lowpass-filter (0 off, 1 on) */
void fb_set_audio_interp(int sample, int fm);   /* Audio > Sample / FM Interpolation: the core's fbneo-sample-interpolation (0 off, 1 2-point, 2 4-point) and fbneo-fm-interpolation (0 off, 1 4-point) */
void fb_set_depth32(int on);             /* Settings > Video: the core's fbneo-allow-depth-32 */
void fb_set_force60(int on);             /* Settings > Video > Force 60 Hz: the core's fbneo-force-60hz */
void fb_set_more(int patched, int cpu, int analog, int diag, int xhair);   /* Settings: the core's fbneo-allow-patched-romsets, fbneo-cpu-speed-adjust, fbneo-analog-speed and fbneo-diagnostic-input and fbneo-lightgun-crosshair-emulation (0: leave to the core; used when the game starts) */
void fb_set_autogun(int on);              /* Settings > Input: a game described as a light gun game starts with Player 1 as a light gun when no device was chosen for it (not saved) */
void fb_set_neogeo(int mode, int card);   /* Settings > Emulation > Neo Geo: the core's fbneo-neogeo-mode and fbneo-memcard-mode (0: leave them to the core; used when the game starts) */
void fb_set_hiscores(int on);            /* Settings > Emulation > Save High Scores: the core's fbneo-hiscores */
void fb_set_socd(int choice);            /* Settings > Input > SOCD: 0..6, as the core's fbneo-socd option */
void fb_set_frameskip(int choice);       /* Video > Frameskip, as FinalBurn Neo has it: 0 off, 1 auto, 2-7 manual (15..60 %), 8-12 fixed (1..5 frames of 2..6) */
void fb_set_audio_status(int occupancy_percent, int underrun_likely);   /* the sound queue's fill, for the core's Auto and Manual frameskip */            /* quarter turns clockwise the core wants the picture turned by (vertical games), 0 for the others */
int  fb_take_rate_change(void);          /* 1 once after the rate changed */

/* The picture size the core said it makes, and its aspect ratio (0 when it does not say). */
void fb_geometry(int *max_w, int *max_h, double *aspect);

/* Save states: the size a state needs at most, writing one, reading one. */
size_t fb_state_max(void);
void   fb_state_quiet(int on);           /* 1: saving and loading states is not written to the log (rewind does it at every frame) */
int    fb_state_save(unsigned char *buf, size_t cap);          /* the length written, 0 on failure */
int    fb_state_load(const unsigned char *buf, size_t len);    /* 1 when it was loaded */

/* The game's battery-backed memory / high scores (NVRAM), if it has any. */

/* The core's options for the game: its DIP switches (keys "fbneo-dipswitch-<set>-<name>") and the rest of its settings. The program keeps the
   value of each, answers the core when it asks, and saves them for each game (System\fbneo\DIPs\<set>.cfg). */
#define FB_MAX_OPTS 1024              /* the most options (DIP switches, cheats, settings) of a game the program lists */
int  fb_ram_count(void);                 /* the RAM search: the memory areas the core shows (0 when it shows none) */
int  fb_ram_generation(void);            /* changes when the areas change (a new game): an old search is not valid */
unsigned char *fb_ram_region(int i, size_t *len, unsigned long long *start, int *big, char *name, int name_len);   /* NULL when there is none */
int  fb_option_count(void);
const char *fb_option_key(int i);
const char *fb_option_desc(int i);
const char *fb_option_cat(int i);        /* the key of the group the core puts the option in ("" when it names none) */
int  fb_category_count(void);            /* the groups the core lists (core options version 2) */
const char *fb_category_key(int k);
const char *fb_category_desc(int k);
int  fb_option_hidden(int i);             /* 1: the core says the option does not apply now (Game Options leaves it out) */
int  fb_options_refresh_display(void);   /* asks the core again which options apply; 1 when that changed */
int  fb_option_is_dip(int i);
int  fb_option_is_cheat(int i);          /* a cheat (FinalBurn Neo makes each cheat of the game's cheat file an option) */
int  fb_cheats_save_get(void);            /* 1: the cheats chosen are kept for the next start of the game (default) */
void fb_cheats_save_set(int on);
void fb_cheats_off(void);                /* every cheat back to its default (off) */
int  fb_option_nvals(int i);
const char *fb_option_val(int i, int k);
const char *fb_option_label(int i, int k);   /* the value as the window shows it (a version 2 core gives a label: "MVS Europe/Asia (English)" for MVS_EUR); the value itself otherwise */
const char *fb_option_info(int i);           /* the core's long help for the option (version 2 only; "" when there is none) */
int  fb_option_cur(int i);               /* the number of the value in use */
int  fb_option_def(int i);               /* the number of the default value (the first the core lists) */
void fb_option_set(int i, int k);        /* the value is used at once (the core is told) and kept for the next time */
void fb_netplay_saves(int on);            /* a netplay game starts with an empty save folder (both PCs the same power-on state); 0 back to the real Saves folder */
int  fb_clean_game_files(int *lines, char *backup, int backup_n);   /* Settings > Emulation > Troubleshooting: take the lines of the options Settings controls out of every game's option file (a copy is kept); returns the files changed */
void fb_options_snapshot(void);          /* Game Options / Cheats window opens: remember the options */
void fb_options_restore(void);           /* Cancel: put them back as they were (and save the game's file again) */
void fb_options_defaults_except_cheats(void);

/* What the core calls the buttons of the game (its input descriptors): the text for libretro button id of player port (0-3), NULL when it has none. */
const char *fb_button_name(unsigned port, unsigned id);
/* What else a port of the running game uses, from the descriptors the core gave: fb_port_devices() is a mix of these. */
#define FB_DESC_MOUSE      1
#define FB_DESC_GUN        2
#define FB_DESC_ANALOG     4
#define FB_DESC_TRACKBALL  8
#define FB_DESC_SPINNER    16
#define FB_DESC_WHEEL      32
unsigned fb_port_devices(unsigned port);
int  fb_player_count(void);              /* how many players the game's descriptors name (0 when it gives none) */

/* What is plugged into a player's port: the pad (0), a light gun (1) or a mouse / trackball (2). FinalBurn Neo maps the aim of a gun game (and its trigger) only when the
   port is a light gun, so it is chosen for each game and kept with the game's options. Only player 1 has a gun here (one mouse). */
#define FB_DEV_PAD 0
#define FB_DEV_GUN 1
#define FB_DEV_MOUSE 2                   /* a mouse or trackball (the pointer's movement) */
int  fb_device(int port);
void fb_set_device(int port, int kind);

/* Where the gun points and what it presses, filled by input.c at each frame (player 1): x, y as libretro gives them (-0x7FFF..0x7FFF), btn: 1 left, 2 right, 4 middle button. */
typedef struct { int x, y, offscreen; unsigned btn; } fb_gun_t;
extern fb_gun_t fb_gun;

/* The analog controls of each player, filled by input.c at each frame: the two sticks (-0x7FFF..0x7FFF, down and right positive as libretro has it) and the
   two triggers (0..0x7FFF), for the games that steer or accelerate with them (wheels, pedals, flight sticks). */
typedef struct { int lx, ly, rx, ry, lt, rt; } fb_analog_t;
extern fb_analog_t fb_analog[6];       /* (FB_MAX_PLAYERS) */

/* The mouse / trackball: how far the pointer moved since the last frame, and its buttons (1 left, 2 right, 4 middle). */
typedef struct { int dx, dy; unsigned btn; } fb_mouse_t;
extern fb_mouse_t fb_mouse;
extern fb_gun_t fb_gun2;                  /* Player 2's gun and mouse: aimed with the right stick of Player 2's pad (input.c) */
extern fb_mouse_t fb_mouse2;

/* The controls. input.c fills this for the core: one libretro joypad mask per player (bit n = RETRO_DEVICE_ID_JOYPAD_n). */
#define FB_MAX_PLAYERS 6
extern unsigned fb_pad[FB_MAX_PLAYERS];

/* Hook set by input.c: called once per frame before the core runs. */
int win32_input_update(void);

#endif
