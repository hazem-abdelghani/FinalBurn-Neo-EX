/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  config.h -- emulation settings (t_config, read directly by the core) and
 *              frontend settings (t_gui_config, used only by the GUI).
 *
 *  t_config must keep the same fields the core expects; add frontend options
 *  to t_gui_config instead.
 ****************************************************************************/

#ifndef _CONFIG_H_
#define _CONFIG_H_

#include "types.h"

/****************************************************************************
 * Emulation settings -- shared with the core
 ****************************************************************************/

typedef struct
{
  uint8 padtype;
} t_input_config;

typedef struct
{
  uint8 filter;
  uint8 mono;
  uint8 system;
  uint8 gun_cursor[2];
  t_input_config input[MAX_INPUTS];
} t_config;

/****************************************************************************
 * Frontend settings -- GUI only
 ****************************************************************************/

#define GUI_PATH_LEN    512
#define GUI_PLAYERS     6       /* players with controls of their own (the Controls window has a tab for each) */
#define GUI_DIR_N       9       /* the folders beside the program that Settings > General > Data Folders can move (not Plugins; Images holds Bezels and Covers) */
extern const char *const gui_dir_names[GUI_DIR_N];
#define GUI_RECENT_MAX  10
#define GUI_SLOT_MAX    10

/* Indices into t_pad_map.key[] and t_pad_map.button[] */
enum
{
  PAD_UP = 0,
  PAD_DOWN,
  PAD_LEFT,
  PAD_RIGHT,
  PAD_A,
  PAD_B,
  PAD_C,
  PAD_X,
  PAD_Y,
  PAD_Z,
  PAD_START,
  PAD_MODE,
  PAD_G,                 /* Button 7 (the core's seventh fire button) */
  PAD_H,                 /* Button 8 */
  PAD_KEYS
};

/* A pad button (or POV direction, or stick direction) as a bit of a mask, for one device. 64 bits: bits 0-31 are what has always been stored
   (the saved settings, profiles and gamepad hotkeys of earlier versions load as they were); bits 32 and up are for the analog axes used as buttons. */
typedef unsigned long long padmask_t;
#define PADBIT(n) ((padmask_t)1 << (n))
extern void pad_mask_to_text(padmask_t value, char *out);                 /* as the settings file and the profiles hold it (config.c) */
extern padmask_t pad_mask_from_text(const char *s, const char **end);

typedef struct
{
  int key[PAD_KEYS];    /* Windows virtual-key code per button */
  padmask_t button[PAD_KEYS]; /* button/POV/stick mask per button (namespace depends
                            on device: XInput below GUI_INPUT_XPAD_COUNT,
                            DirectInput at or above it), 0 = unassigned */
  int key2[PAD_KEYS];   /* a second key for the same button (multi-mapping): either key presses it; 0 = none */
  padmask_t button2[PAD_KEYS];  /* a second pad button for the same button (same device as button[]) */
  unsigned turbo;       /* bit per PAD_* index: that button fires on and off while held (A B C X Y Z) */
  int device;           /* -1 keyboard only, else an XInput slot or a
                            DirectInput joystick -- see GUI_INPUT_XPAD_COUNT
                            in gui.h */
  char joy_name[64];     /* DirectInput product name device was last set to,
                            empty for keyboard/XInput -- lets a saved mapping
                            find the same physical joystick again even if it
                            re-enumerates at a different index */
} t_pad_map;

/* video.aspect */
enum { ASPECT_PAR = 0, ASPECT_SQUARE, ASPECT_43, ASPECT_STRETCH };   /* ASPECT_PAR: the shape the core reports (Core Provided); ASPECT_STRETCH: the whole window */

/* gui.renderer */
enum { RENDERER_GDI = 0, RENDERER_D3D9 = 1, RENDERER_D3D11 = 2, RENDERER_D3D12 = 3 };
#define RENDERER_IS_DX(r) ((r) == RENDERER_D3D11 || (r) == RENDERER_D3D12)      /* the two modern ones: flip-model swap chain, Variable Refresh Rate, True Exclusive Fullscreen, shaders */

typedef struct
{
  /* video */
  int scale;              /* 1-4, integer window scale at 320x224 */
  int aspect;             /* one of the ASPECT_* values */
  int rotation;           /* Video > Rotation: the picture turned clockwise by 0, 90, 180 or 270 degrees (0-3) */
  int smooth;             /* scaling filter: 0 nearest, 1 sharp nearest (a whole multiple by nearest first, the rest bilinear), 2 bilinear (HALFTONE in GDI), 3 sharp bilinear, 4 bicubic (3 and 4: Direct3D 11) */
  int scanline_pct;       /* 0/25/50/75/100 -- darkens alternating output rows */
  int shot_size;          /* screenshot size: 0..3 = 1x..4x of the output's own size */
  int rec_scale;          /* video recording size: 0..3 = 1x..4x of the picture's own size */
  int rec_quality;        /* video recording quality: 0 = chosen from the size, 1..4 = 4, 8, 16, 32 megabits a second */
  int rec_tv;             /* video recording shape: 0 = the picture's own, 1 = stretched to 4:3, 2 = stretched to 16:9 */
  int shot_mode;          /* screenshot output: 0 final, 1 corrected (640x480, the default), 2 raw */
  int frameskip;          /* FinalBurn Neo's frameskip: 0 off, 1 auto, 2-7 manual (15..60% of the sound buffer), 8-12 fixed (1..5 of 2..6 frames) */
  int background_input;   /* 1 = controller input keeps working while the window is not focused */
  int brighten;           /* 1 = lift the picture's brightness (offsets scanline darkening) */

  /* netplay (LAN) -- last values used in the Netplay dialog */
  int  np_port;
  int  np_delay;          /* input delay in frames, 1-4 */
  int  np_nodes;          /* PCs in a hosted session, 2-4 */
  char np_addr[64];       /* last host address joined */
  int browser_col_hidden; /* bitmask, one bit per ROM browser list column (Name, Console, Favorite) */
  int browser_col_extra;  /* bitmask of the extra columns that are shown: Genre, Last Played, Play Time, Plays */
  int browser_sort_column; /* which column the ROM browser list is sorted by */
  int browser_sort_ascending;
  int browser_sort_extra[2];     /* the 2nd and 3rd sort column (Shift+click a header), -1 = none */
  int browser_sort_extra_asc[2];
  int browser_col_pct[2]; /* user-adjustable column width, as a percent of the list's width */
  int renderer;            /* which output path to use: RENDERER_GDI, RENDERER_D3D9 or
                               RENDERER_D3D11 -- always falls back to GDI automatically
                               if the chosen one is unavailable or fails */
  int vsync;                /* wait for the compositor's refresh after each frame (Direct3D
                               or GDI). Off by default: the app is paced by audio, so this
                               only helps if the display refresh is close to the game's rate;
                               skipped automatically when the sound buffer is running low */
  int gun_border;           /* Light Gun Border: 0 off, 1..4 = a white frame of 2, 4, 6 or 8% round the picture while a light gun is plugged in
                               (for the camera of a Sinden or similar gun) */
  int stick_shape;          /* how the left stick makes diagonals: 0 classic (each axis against the deadzone), 1 wide straight zones, 2 even 8 directions, 3 wide diagonal zones */
  int crossfeed;            /* headphone crossfeed: 0 off, 1 light, 2 medium, 3 strong */
  int xh_style, xh_color, xh_size;   /* the light gun crosshair: shape (0 = the Windows cross), color and size */
  int follow_hc;            /* follow Windows high-contrast mode (off by default) */
  int vrr;                  /* Variable Refresh Rate (G-Sync / FreeSync): Direct3D 11 shows each frame
                               the moment it is ready, with the display following (off by default) */
  int fullscreen;
  int theme_mode;          /* THEME_AUTO/LIGHT/DARK, see theme.h */
  int ui_style;            /* 0 = Classic, 1 = Modern (rounded window frame, Segoe UI Variable text; more of it in later versions) */
  int large_ui;            /* 0 = normal size, 1 = ~15-20% larger throughout */
  int cursor_idle, frame_cap, bass, log_on, pause_pad, keep_aspect, normalize, autosave_min, skip_len, np_upnp, overdrive, osd_opts, osd_pos, osd_time, osd_size, fps_pos, osd_color, osd_lines, rewind_speed;   /* see settings.c (rewind_speed: 0 slow, 1 normal, 2 fast, 3 very fast) */
  int hide_toolbar;        /* the ROM browser's toolbar / search bar / filter bar are hidden */
  int hide_searchbar;
  int hide_filterbar;
  int shader_nofilter;     /* the CPU Render Filter is skipped while a shader runs (the shader gets the game's own picture) */
  int hide_statusbar;      /* View > Toolbars > Show Status Bar is off */
  int browser_grid_view;   /* 0 = report/list view, 1 = icon/grid view with cover art */
  int browser_grid_size;   /* icon size in pixels, adjustable via Ctrl+wheel while in grid view */
  int fullscreen_on_load;  /* persists across runs, unlike fullscreen itself --
                               enters fullscreen automatically whenever a ROM loads */
  int show_fps;
  int turbo_rate;          /* 0-4: how fast Turbo buttons fire (Controls): 7.5, 10, 15, 22.5 or 30 presses a second */
  int confirm_exit;        /* ask before exiting while a game is running */
  int single_instance;     /* a second launch hands its game to the copy already running */
  int keep_awake;          /* no sleep, screen saver or screen off while a game runs */
  int mute_unfocused;      /* the sound is muted while another program has the focus */
  int browser_col_w[12];   /* pixel width of each fixed-width list column the person set, 0 = the default */
  int browser_col_order[12]; /* the left-to-right order of the list columns the person set; [0] = -1: the default */
  int flicker_blend, dither_smooth;   /* picture clean-ups: blend flickering objects, smooth dither, black frame insertion */
  char bezel_path[GUI_PATH_LEN];           /* an image drawn over the picture as a frame ("" = none) */
  char combo_text[512];                    /* combo buttons, one per line: "Q = A+B" */
  char shader_params[1024];                /* "name=value;" for the shader settings changed from the preset's own */
  char shader_params_for[GUI_PATH_LEN];    /* the preset they belong to */
  int hotkeys_off;         /* Hotkeys window: Disable Hotkeys (the keyboard shortcuts do nothing; 0 by default) */
  int padhk_hold_on;       /* gamepad hotkeys only work while the Hold Button is held */
  padmask_t padhk_hold[2];       /* that button: [0] XInput pad, [1] DirectInput joystick */
  int group_console;       /* 1 = the list is grouped into collapsible sections, one per console */
  int letter_strip;            /* 1 = a letter strip beside the list jumps to games starting with that letter */
  int cover_shape;         /* grid covers: 0 square, 1 box (portrait), 2 wide */
  int toolbar_size;        /* toolbar icon size: 0 small, 1 normal (the default), 2 large */
  int toolbar_labels;      /* 1 = the name of each toolbar button is written under its icon */
  int cover_cache;         /* keep finished cover thumbnails on disk (covers\thumbs.dat) so they load fast the next time */
  int region_flags;         /* a small flag for each region of a game, in the Region column and on grid covers (on by default) */
  int console_badge;        /* grid covers: a small tag naming the game's console in a corner of the cover (on by default) */
  int cover_card;          /* grid covers: a frame around the cover and its name */
  int color_icons;         /* 1: the menu icons, the toolbar and the star are in color, 0: in the color of the text */
  int crash_report;        /* write finalburn-neo-ex-crash.txt and .dmp after a crash */
  int accent;              /* accent color: 0 default (blue in the dark theme, the Windows color in the light one), 1 to 13 a color, 14 a hidden one */
  int cover_round;         /* grid covers: 0 square corners, 1 rounded */
  int cover_caption;       /* grid covers: 0 name below the cover, 1 no name */
  char dir_path[GUI_DIR_N][GUI_PATH_LEN];   /* Settings > General > Data Folders: where each folder beside the program is instead ("" = beside the program) */
  char rom_extra[6][GUI_PATH_LEN];   /* more ROM folders */
  int rom_extra_n;
  char rom_exclude[6][GUI_PATH_LEN]; /* folders left out of the scan */
  int rom_exclude_n;
  int stereo_idx;          /* stereo width: 0 narrow, 1 normal, 2 wide, 3 extra wide */
  int socd;                /* FinalBurn Neo's SOCD setting: 0..6 (3 = the core's own default, last input priority 8 way) */
  int runahead;            /* run-ahead frames: 0 off, 1, 2 */
  int neogeo_mode;         /* the core's fbneo-neogeo-mode: 0 not forced (the core's own or the game's Game Options), 1 BIOS DIP switch, 2 MVS Europe/Asia, 3 MVS USA, 4 MVS Japan, 5 AES Europe/Asia, 6 AES Japan */
  int memcard;             /* the core's fbneo-memcard-mode: 0 not forced, 1 shared, 2 per game */
  int patched;             /* the core's fbneo-allow-patched-romsets: 0 not forced, 1 off, 2 on */
  int cpu_clock;           /* the core's fbneo-cpu-speed-adjust: 0 not forced, 1..8 one of 50% 75% 90% 100% 110% 125% 150% 200% */
  int analog_speed;        /* the core's fbneo-analog-speed: 0 not forced, 1..6 one of 25% 50% 75% 100% 125% 150% */
  int gun_pointer;         /* over the picture with a light gun: 0 the arrow, 1 the program's crosshair (config.gun_cursor), 2 nothing */
  int core_xhair;          /* the core's fbneo-lightgun-crosshair-emulation: 0 not forced, 1 hide with a light gun device, 2 always hide, 3 always show */
  int diag_input;          /* the core's fbneo-diagnostic-input: 0 not forced, 1..7 None, Hold Start, Hold Start + A + B, Hold Start + L + R, Hold Select, Hold Select + A + B, Hold Select + L + R */
  int mouse_sens;          /* mouse / light gun speed: 0..6 = 25, 50, 75, 100, 150, 200, 300 % */
  int gun_ox, gun_oy;      /* light gun aim offset, 0..6 = -12, -8, -4, 0, 4, 8, 12 pixels */
  int lcd_color;            /* color correction, the look of an arcade monitor: 0 off, 1 light, 2 full */
  int adj_bright, adj_contrast, adj_sat, adj_gamma, adj_hue;   /* picture adjustments: brightness -50 to 50 %, contrast 50-150 %, saturation 0-200 %, gamma 50-150 (/100), hue -30 to 30 degrees; 100, 100, 100, 0 = unchanged */
  int bar_color;           /* color of the bars around the picture (index into video.c's list) */
  int fs_res_w, fs_res_h;  /* exclusive fullscreen resolution; 0 = the desktop's own */
  int fs_exclusive;        /* 1 = fullscreen changes the display mode instead of a borderless window */
  char fs_monitor[32];     /* the Windows name of the monitor fullscreen goes to ("\\.\DISPLAY2"); empty = where the window is (video.c, fs_monitor) */
  int confine_mouse;       /* keep the pointer inside the picture while a mouse / light gun game runs */
  char video_adapter[96];  /* name of the graphics card the Direct3D renderers use ("" = Auto: Windows picks) */
  char audio_device[96];   /* name of the sound output device ("" = the Windows default) */
  int row_density;         /* 0 compact, 1 normal, 2 roomy rows in the game list */
  int browser_gridlines;   /* lines between the columns of the game list */
  int scan_subfolders;     /* the ROM directory is searched including its subfolders */
  char language[48];       /* the language file in the Languages folder ("" = English) */
  char filter_console[40]; /* the filter bar choices, kept between runs ("" = all) */
  char filter_genre[72];   /* the maker chosen in the filter bar (the name kept from when the column was called Genre) */
  int  filter_genre_on;    /* filter_genre is "" for an unknown maker, so it needs its own flag */
  int pad_layout;          /* Controls: which picture of the pad is shown: 0 follow the game, 1 standard, 2 four buttons (Neo Geo), 3 six buttons (Capcom), 4 six buttons (Sega) */
  char filter_gtype[28];   /* the genre chosen in the filter bar ("": all genres) */
  char filter_region[24];
  int group_clones;        /* the game list shows the clones of a set under it */
  padmask_t svc_pad[2][4]; /* the same on Player 1's gamepad: [0] an XInput pad, [1] a DirectInput joystick (0 = none) */
  int svc_key[4];          /* keys for the cabinet's service / test buttons: libretro R3, L3, L2, R2 of player 1 (0 = none) */
  int auto_gun;            /* a game the core describes as a light gun game starts with Player 1 as a light gun, when no device was chosen for it (for that run only) */
  int four_way;            /* the D-pad and the stick never give a diagonal (4-way arcade sticks) */
  int core_rate;           /* the core's sample rate: 0 44100 Hz, 1 48000 Hz (its own default) */
  int sample_interp;       /* 0 off, 1 2-point 1st order, 2 4-point 3rd order (the core's own default) */
  int fm_interp;           /* 0 off, 1 4-point 3rd order (the default) */
  int depth32;             /* the core makes 32-bit pictures when it can (its default); off: 16-bit ones */
  int force60;             /* the core runs the game at 60 Hz whatever its own rate is (it speeds up or slows down) */
  int hiscores;            /* the core keeps the high scores of the games that have them (hiscore.dat in System\fbneo) */
  int rumble;              /* the vibration of a game goes to an XInput gamepad */
  int analog_sticks;       /* the left stick goes to the game as an analog stick (steering, flight sticks); off: it is a D-pad */
  int hide_incomplete;     /* the game list leaves out the sets that are missing files */
  int clean_names;         /* the game list shows names without the (...) and [...] tags */
  int recent_mode;         /* the last few games are grouped at the top of the list */
  int favorites_only;      /* the game list shows only the favorites */
  int hotkey[96];          /* the keyboard shortcuts: virtual key + 0x10000 Ctrl / 0x20000 Shift / 0x40000 Alt (hotkeys.c) */
  padmask_t padhk_di[24];        /* the same for a DirectInput pad as Player 1 (its own button numbers); 0 = none, nothing is set by default */
  padmask_t padhk[24];           /* the pad button (XInput mask) for each gamepad hotkey action, 0 = none; the first two are Fast Forward and Rewind (hotkeys.c) */
  int integer_scale;       /* the picture is enlarged by whole multiples only (sharp pixels) */
  int resume_choice;       /* the Auto Resume question: 0 = ask, 1 = always resume, 2 = never (set by "Do not ask again") */
  int autosave;            /* save the game when it is closed and offer to resume it next time */
  int osd;                 /* messages over the picture (saved, slot, screenshot ...) */
  int fullscreen_toolbar;  /* the toolbar slides in at the top edge of the screen in fullscreen, like the menu bar */

  /* window geometry, restored on the next launch */
  int window_x;            /* top-left of the window, INT_MIN = "not set" */
  int window_y;
  int window_w, window_h;       /* the outer size of the window when it was closed (0: not saved yet: the size of the Window Size chosen) */
  int window_maximized;

  /* Built-in CPU render filter (filters.c). Stored by name rather than by
     table position so adding or reordering filters never silently changes
     what an existing settings file selects. */
  char render_filter[64];   /* empty = none */

  /* audio */
  int cli_keep_sound;      /* the command line (--mute, --no-sound) switched the sound off for this run: what the settings file keeps (-1: nothing was changed) */
  int cli_keep_runahead;   /* the same for --runahead */
  int cli_keep_ff;         /* the same for --fast-forward: the ratio the settings file keeps (0 = the command line did not change it) */
  int sound_enabled;
  int volume;             /* 0-100, applied on the mixed output */
  int sample_rate;        /* 44100 or 48000 */
  int audio_backend;      /* 0 Windows Classic (waveOut), 1 XAudio2, 2 WASAPI shared (default), 3 WASAPI exclusive */
  int latency;            /* number of queued frame buffers, 2-8 */

  /* behavior */
  int rewind_memory;      /* 0..3: how much memory the Rewind history may use (128, 256, 512, 768 MB) */
  int rewind;             /* 1 = keep the history Backspace rewinds through (uses ~200 MB) */
  int pause_on_focus_loss;
  int always_on_top;
  int fast_forward_ratio; /* frames run per displayed frame in fast forward */
  int state_slot;         /* 0-9 */

  /* input */
  t_pad_map pad[GUI_PLAYERS];
  int deadzone[GUI_PLAYERS];        /* 0-100%, how far a thumbstick has to move off-center before it
                              registers at all -- per player, since two different controllers
                              (or the same model with worn-in sticks) can drift by different
                              amounts. Applied both to the stick-as-D-pad digital directions and
                              to the analog reading itself (for the few games/peripherals that
                              read the stick as an analog axis rather than a D-pad). */

  /* paths */
  char rom_dir[GUI_PATH_LEN];
  char recent[GUI_RECENT_MAX][GUI_PATH_LEN];
  char shader_preset_path[GUI_PATH_LEN];   /* .slangp shader (D3D11 only); "" = none */
} t_gui_config;


/* Global variables */
extern t_config config;
extern t_gui_config gui;

extern void set_config_defaults(void);
extern int gui_scale_saved;                  /* 1 when the settings file had a Window Size: the first run has none */
const char *config_ini_path(void);          /* the settings file in use (finalburn-neo-ex.ini, or the one --config names) */
extern void config_load(void);
extern void config_save(void);
extern void config_save_wait(void);       /* waits until the settings file is written (the write runs on its own thread) */
extern int  config_no_save;               /* 1: nothing is written to the settings file any more (it was deleted for a factory reset, and the program is closing) */
extern void config_add_recent(const char *path);

/* Favorite games, kept by full path in finalburn-neo-ex.ini ([favorites]). */
extern int  config_fav_has(const char *path);
extern unsigned config_path_hash(const char *path);   /* the same for two paths that compare equal ignoring case (non-ASCII letters are left out of it): a quick way to rule out most paths before comparing them */
extern int  config_fav_set(const char *path, int on);   /* 1 when it is now as asked (0: the list is full); does not save */

#endif /* _CONFIG_H_ */
