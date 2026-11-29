/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  fbcore.c -- FinalBurn Neo, run as a libretro core (fbneo_libretro-64.dll / -32.dll).
 *
 *  The core follows the libretro interface: the program hands it the game, calls retro_run() once per frame, and
 *  receives the picture and the sound through callbacks. The picture is copied into the program's frame buffer
 *  (video_core_frame), and the sound into the buffer run_one_frame() plays, so everything after that (render
 *  filters, shaders, scaling, screenshots, recording, volume) works on it.
 *
 *  FinalBurn Neo opens the game's zip itself (need_fullpath): the program passes only the path. BIOS sets (neogeo.zip
 *  and the like) are looked for in the system directory (the System folder), high scores and NVRAM go to the save
 *  directory (the Saves folder).
 ****************************************************************************/

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "shared.h"
#include "gui.h"
#include "fbcore.h"
#include "netplay.h"
#include "libretro/libretro.h"
#include "safecopy.h"
#include "atomiswave.h"

/* The libretro functions of the library. */
static struct
{
  HMODULE dll;
  void   (*set_environment)(retro_environment_t);
  void   (*set_video_refresh)(retro_video_refresh_t);
  void   (*set_audio_sample)(retro_audio_sample_t);
  void   (*set_audio_sample_batch)(retro_audio_sample_batch_t);
  void   (*set_input_poll)(retro_input_poll_t);
  void   (*set_input_state)(retro_input_state_t);
  void   (*init)(void);
  void   (*deinit)(void);
  void   (*set_controller_port_device)(unsigned, unsigned);
  void   (*reset)(void);
  void   (*run)(void);
  size_t (*serialize_size)(void);
  bool   (*serialize)(void *, size_t);
  bool   (*unserialize)(const void *, size_t);
  bool   (*load_game)(const struct retro_game_info *);
  void   (*unload_game)(void);
  void   (*get_system_av_info)(struct retro_system_av_info *);
  void   (*get_system_info)(struct retro_system_info *);
  void  *(*get_memory_data)(unsigned);
  size_t (*get_memory_size)(unsigned);
} rt;

unsigned fb_pad[FB_MAX_PLAYERS];
fb_gun_t fb_gun;
fb_analog_t fb_analog[6];       /* (FB_MAX_PLAYERS) */
fb_mouse_t fb_mouse;
fb_gun_t fb_gun2;
fb_mouse_t fb_mouse2;
static int dev_kind[FB_MAX_PLAYERS];        /* FB_DEV_PAD or FB_DEV_GUN for each port */
static int dev_explicit[FB_MAX_PLAYERS];    /* the player chose this port's device for this game (it is in the game's file, a pad too) */
static int dev_auto[FB_MAX_PLAYERS];        /* the device was set by Light Gun for Gun Games: this run only, never saved */
static int autogun_on;
static unsigned char log_gun[FB_MAX_PLAYERS];     /* the core said "P1 Gun X" while the game loaded: the game has a light gun (many games give no input descriptions at all) */

static int loaded;                  /* (declared again below) */
static int core_aw;                 /* the core in use is Flycast (the game is an Atomiswave set), not FinalBurn Neo */
#define CORE_LABEL (core_aw ? "Flycast" : "FinalBurn Neo")      /* what the log calls the core */

/* ---- the core's options ---- */

#define MAX_OPTS FB_MAX_OPTS
#define MAX_VALS 130                  /* (a list of percentages such as the CPU clock's runs from 25% to 400%: more than 100 values; a version 2 core lists up to 128) */

typedef struct { char *key, *desc, *cat; int hidden; int nvals; char *vals[MAX_VALS]; int cur, def, user, base; char *info; char **labels; } opt_t;      /* info and labels only from a version 2 core */

static opt_t opts[MAX_OPTS];
static int   opt_n;
static int   opt_dirty;
static int   opt_restore;           /* frames to run before the values the player chose go back in (the core reset the cheats while it started: a game checks its memory for a few seconds after a start or reset, and a cheat that writes there makes it report a work RAM error) */
static int   opt_save_cheats = 1;   /* "Save Cheats for Next Start" (kept in the game's file as save_cheats=0 when off) */
static int   opt_offline;           /* the Cheats window is open for a game that is not running: the options are read from its cheat file */
static char  opt_set[64];           /* the set that runs (its name), for the file the values are kept in */

static void opts_free(void)
{
  int i, k;

  for (i = 0; i < opt_n; i++)
  {
    free(opts[i].key); free(opts[i].desc); free(opts[i].cat); free(opts[i].info);
    for (k = 0; k < opts[i].nvals; k++) { free(opts[i].vals[k]); if (opts[i].labels) free(opts[i].labels[k]); }
    free(opts[i].labels);
  }
  memset(opts, 0, sizeof(opts));
  opt_n = 0;
}

static void opt_file(char *out, int n)
{
  gui_snprintf(out, n, "%s\\fbneo\\DIPs\\%s.cfg", osd_path("System"), opt_set);
}

static void opts_save(void)
{
  char path[GUI_PATH_LEN];
  char *keep = NULL;
  size_t keep_n = 0;
  FILE *fp;
  int i;

  if (!opt_set[0]) return;
  { char d[GUI_PATH_LEN]; FBN_SNPRINTF(d, "%s\\fbneo\\DIPs", osd_path("System")); gui_make_dirs(d); }
  opt_file(path, sizeof(path));
  if (opt_offline)                       /* only the cheats are listed: the other lines of the game's file (DIP switches, devices) stay as they are */
  {
    FILE *rf = fopen(path, "r");
    char line[600];

    if (rf)
    {
      keep = (char *)malloc(65536);
      while (keep && fgets(line, sizeof(line), rf))
        if (line[0] != '#' && strncmp(line, "fbneo-cheat-", 12) && strncmp(line, "save_cheats=", 12) && keep_n + strlen(line) < 65530) { memcpy(keep + keep_n, line, strlen(line)); keep_n += strlen(line); }
      fclose(rf);
    }
  }
  fp = fopen(path, "w");
  if (!fp) { free(keep); return; }
  fputs("# FinalBurn Neo EX: the options of this game that are not what the program's own settings give (the default, or Settings > Emulation and the like)\n", fp);
  if (opt_offline) { if (keep && keep_n) fwrite(keep, 1, keep_n, fp); free(keep); }
  else
    for (i = 0; i < FB_MAX_PLAYERS; i++)
      if (dev_auto[i]) continue;                                    /* (set for this run only) */
      else if (dev_kind[i] != FB_DEV_PAD || dev_explicit[i]) fprintf(fp, "device%d=%s\n", i, dev_kind[i] == FB_DEV_GUN ? "gun" : dev_kind[i] == FB_DEV_MOUSE ? "mouse" : "pad");
  if (!opt_save_cheats) fputs("save_cheats=0\n", fp);
  for (i = 0; i < opt_n; i++)
    if (opts[i].user != opts[i].base && opts[i].user >= 0 && opts[i].user < opts[i].nvals && (opt_save_cheats || strncmp(opts[i].key, "fbneo-cheat-", 12)))
      fprintf(fp, "%s=%s\n", opts[i].key, opts[i].vals[opts[i].user]);
  fclose(fp);
}

int fb_device(int port) { return port >= 0 && port < FB_MAX_PLAYERS ? dev_kind[port] : FB_DEV_PAD; }

static unsigned dev_libretro(int kind)
{
  return kind == FB_DEV_GUN ? RETRO_DEVICE_LIGHTGUN : kind == FB_DEV_MOUSE ? RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 1) : RETRO_DEVICE_JOYPAD;
}

void fb_set_device(int port, int kind)
{
  if (port < 0 || port >= FB_MAX_PLAYERS || dev_kind[port] == kind) return;
  dev_kind[port] = kind;
  dev_explicit[port] = 1;                   /* a choice: kept for the game, and the automatic light gun leaves the port alone */
  dev_auto[port] = 0;
  if (loaded) rt.set_controller_port_device((unsigned)port, dev_libretro(kind));
  memset(&fb_gun, 0, sizeof(fb_gun));
  memset(&fb_mouse, 0, sizeof(fb_mouse));
  memset(&fb_gun2, 0, sizeof(fb_gun2));
  memset(&fb_mouse2, 0, sizeof(fb_mouse2));
  opts_save();
  gui_log("FinalBurn Neo: player %d has %s", port + 1, kind == FB_DEV_GUN ? "a light gun" : kind == FB_DEV_MOUSE ? "a mouse" : "a pad");
}

/* The devices kept for this game ("device<N>=gun" in its options file). */
static void dev_load(void)
{
  char path[GUI_PATH_LEN], line[600];
  FILE *fp;

  memset(dev_kind, 0, sizeof(dev_kind));
  memset(dev_explicit, 0, sizeof(dev_explicit));
  memset(dev_auto, 0, sizeof(dev_auto));
  if (!opt_set[0]) return;
  opt_file(path, sizeof(path));
  fp = fopen(path, "r");
  if (!fp) return;
  while (fgets(line, sizeof(line), fp))
    if (!strncmp(line, "device", 6) && line[6] >= '0' && line[6] < '0' + FB_MAX_PLAYERS && line[7] == '=')
      dev_explicit[line[6] - '0'] = 1, dev_kind[line[6] - '0'] = !strncmp(line + 8, "gun", 3) ? FB_DEV_GUN : !strncmp(line + 8, "mouse", 5) ? FB_DEV_MOUSE : FB_DEV_PAD;
  fclose(fp);
}

/* The saved values of this game go onto the options the core has just listed. */
static void opts_apply_saved(void)
{
  char path[GUI_PATH_LEN], line[600];
  FILE *fp;

  opt_save_cheats = 1;
  if (!opt_set[0]) return;
  opt_file(path, sizeof(path));
  fp = fopen(path, "r");
  if (!fp) return;
  while (fgets(line, sizeof(line), fp))                       /* (first the switch for the cheats, which may come after them) */
    if (!strncmp(line, "save_cheats=0", 13)) opt_save_cheats = 0;
  rewind(fp);
  while (fgets(line, sizeof(line), fp))
  {
    char *v = strchr(line, '='), *e;
    int i, k;

    if (line[0] == '#' || !v) continue;
    if (!opt_save_cheats && !strncmp(line, "fbneo-cheat-", 12)) continue;     /* (a cheat saved before the box was ticked off is not used) */
    *v++ = '\0';
    for (e = v + lstrlenA(v); e > v && (e[-1] == '\n' || e[-1] == '\r'); ) *--e = '\0';
    for (i = 0; i < opt_n; i++)
      if (!strcmp(opts[i].key, line))
      {
        for (k = 0; k < opts[i].nvals; k++) if (!strcmp(opts[i].vals[k], v)) { opts[i].cur = opts[i].user = k; break; }
        break;
      }
    if (i == opt_n && !strncmp(line, "fbneo-cheat-", 12) && !opt_offline) gui_log("FinalBurn Neo: the saved cheat %s matches no cheat of the game", line);
  }
  fclose(fp);
}

/* RETRO_ENVIRONMENT_SET_VARIABLES: "key", "Description; value1|value2|..." (the first value is the default). The values chosen so far are kept
   when the core lists its options again. */
static void apply_frameskip(void);
static void apply_socd(void);
static void apply_globals(void);
static void take_memory_map(const struct retro_memory_map *m);
/* The groups the core puts its options in. The core only tells them in its version 2 option list, and taking that list changed the defaults of
   some options, so the plain list is used (as before) and the groups are worked out from the option's name: the names the core uses (its
   source lists them) and the prefixes of the DIP switches, cheats, IPS patches and RomData. */
static const struct { const char *key, *desc; } cat_table[] =
{
  { "video", "Video" }, { "audio", "Audio" }, { "input", "Input" }, { "neogeo", "Neo Geo" }, { "frameskip", "Frameskip" },
  { "dipswitch", "DIP Switches" }, { "ips", "IPS Patches" }, { "romdata", "RomData" }, { "debug", "Debug" }
};

static const char *category_of(const char *key)
{
  static const struct { const char *key, *cat; } exact[] =
  {
    { "fbneo-allow-depth-32", "video" }, { "fbneo-force-60hz", "video" }, { "fbneo-resolution", "video" }, { "fbneo-vertical-mode", "video" },
    { "fbneo-fm-interpolation", "audio" }, { "fbneo-lowpass-filter", "audio" }, { "fbneo-sample-interpolation", "audio" }, { "fbneo-samplerate", "audio" },
    { "fbneo-analog-speed", "input" }, { "fbneo-rumble", "input" }, { "fbneo-socd", "input" },
    { "fbneo-fixed-frameskip", "frameskip" }, { "fbneo-frameskip-manual-threshold", "frameskip" }, { "fbneo-frameskip-type", "frameskip" },
    { "fbneo-memcard-mode", "neogeo" }, { "fbneo-neogeo-mode", "neogeo" }
  };
  int i;

  if (!strncmp(key, "fbneo-dipswitch", 15)) return "dipswitch";
  if (!strncmp(key, "fbneo-cheat-", 12)) return "cheat";
  if (!strncmp(key, "fbneo-ips", 9)) return "ips";
  if (!strncmp(key, "fbneo-romdata", 13)) return "romdata";
  if (!strncmp(key, "fbneo-debug-dip", 15)) return "neogeo";
  if (!strncmp(key, "fbneo-debug-", 12)) return "debug";
  for (i = 0; i < (int)(sizeof(exact) / sizeof(exact[0])); i++) if (!strcmp(key, exact[i].key)) return exact[i].cat;
  return NULL;
}

#define MAX_CATS 24
static char *cat_key[MAX_CATS], *cat_desc[MAX_CATS];      /* the groups the core puts its options in (core options version 2) */
static int   cat_n;
static char *keep_key[MAX_OPTS], *keep_val[MAX_OPTS];     /* the choices made so far (copies: the old options are freed) */
static int   nkeep;

static void opts_begin(void)
{
  int i;

  nkeep = 0;
  for (i = 0; i < opt_n && i < MAX_OPTS; i++)
    if (opts[i].user != opts[i].base && opts[i].user < opts[i].nvals)
    { keep_key[nkeep] = _strdup(opts[i].key); keep_val[nkeep] = _strdup(opts[i].vals[opts[i].user]); nkeep++; }
  opts_free();
  for (i = 0; i < cat_n; i++) { free(cat_key[i]); free(cat_desc[i]); }
  cat_n = 0;
  for (i = 0; i < (int)(sizeof(cat_table) / sizeof(cat_table[0])) && cat_n < MAX_CATS; i++)
  { cat_key[cat_n] = _strdup(cat_table[i].key); cat_desc[cat_n] = _strdup(cat_table[i].desc); cat_n++; }
}

static void opts_finish(void)
{
  int i;

  for (i = 0; i < opt_n; i++) opts[i].base = opts[i].def;           /* what a game starts with, before the program's own settings (apply_globals) change it: opt_force moves it */
  apply_socd();                             /* the settings of the program come first: what this game has saved (System\\fbneo\\DIPs\\<set>.cfg) can still change them */
  apply_globals();
  opts_apply_saved();
  for (i = 0; i < nkeep; i++)
  {
    int j, k;
    for (j = 0; j < opt_n; j++)
      if (keep_key[i] && keep_val[i] && !strcmp(opts[j].key, keep_key[i])) for (k = 0; k < opts[j].nvals; k++) if (!strcmp(opts[j].vals[k], keep_val[i])) opts[j].cur = k;
    free(keep_key[i]);
    free(keep_val[i]);
  }
  for (i = 0; i < opt_n; i++) opts[i].user = opts[i].cur;
  apply_frameskip();
  opt_dirty = 1;
  gui_log("%s: the core lists %d option(s) in %d group(s)", CORE_LABEL, opt_n, cat_n);
}

static void take_variables(const struct retro_variable *v)
{
  opts_begin();
  for (; v && v->key && opt_n < MAX_OPTS; v++)
  {
    opt_t *o = &opts[opt_n];
    const char *semi = v->value ? strstr(v->value, "; ") : NULL;
    char *list, *tok, *save;

    if (!semi) continue;
    o->key = _strdup(v->key);
    { const char *cg = category_of(v->key); o->cat = cg ? _strdup(cg) : NULL; }
    o->desc = (char *)malloc((size_t)(semi - v->value) + 1);
    if (!o->key || !o->desc) { free(o->key); free(o->desc); o->key = o->desc = NULL; break; }
    memcpy(o->desc, v->value, (size_t)(semi - v->value));
    o->desc[semi - v->value] = '\0';
    list = _strdup(semi + 2);
    if (!list) break;
    for (tok = list; tok && o->nvals < MAX_VALS; tok = save)
    {
      save = strchr(tok, '|');
      if (save) *save++ = '\0';
      o->vals[o->nvals++] = _strdup(tok);
    }
    free(list);
    opt_n++;
  }
  opts_finish();
}

/* RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: the options with a value list in their natural
   order and the default stated on its own (default_value), the long help of each option (info) and the groups the core makes (categories). The default is
   the value default_value names: taking the first value as the default (as the older list does) made the CPU clock 25% and the games ran in slow motion. */
static char *dup_or_null(const char *s) { return s && s[0] ? _strdup(s) : NULL; }

static void take_options_v2(const struct retro_core_options_v2 *c)
{
  int i, k;

  if (!c) return;
  opts_begin();
  if (c->categories && c->categories[0].key)         /* the core's own groups replace the program's table */
  {
    for (i = 0; i < cat_n; i++) { free(cat_key[i]); free(cat_desc[i]); }
    cat_n = 0;
    for (i = 0; c->categories[i].key && cat_n < MAX_CATS; i++)
    { cat_key[cat_n] = _strdup(c->categories[i].key); cat_desc[cat_n] = _strdup(c->categories[i].desc ? c->categories[i].desc : c->categories[i].key); cat_n++; }
  }
  for (i = 0; c->definitions && c->definitions[i].key && opt_n < MAX_OPTS; i++)
  {
    const struct retro_core_option_v2_definition *d = &c->definitions[i];
    opt_t *o = &opts[opt_n];
    int def = 0;

    o->key = _strdup(d->key);
    o->desc = _strdup(d->desc ? d->desc : d->key);
    if (!o->key || !o->desc) { free(o->key); free(o->desc); o->key = o->desc = NULL; break; }
    { const char *cg = d->category_key && d->category_key[0] ? d->category_key : category_of(d->key); o->cat = cg ? _strdup(cg) : NULL; }
    o->info = dup_or_null(d->info ? d->info : d->info_categorized);
    o->labels = (char **)calloc(MAX_VALS, sizeof(char *));
    for (k = 0; k < RETRO_NUM_CORE_OPTION_VALUES_MAX && k < MAX_VALS && d->values[k].value; k++)
    {
      o->vals[k] = _strdup(d->values[k].value);
      o->labels[k] = _strdup(d->values[k].label ? d->values[k].label : d->values[k].value);
      if (d->default_value && !strcmp(d->values[k].value, d->default_value)) def = k;
      o->nvals = k + 1;
    }
    if (!o->nvals) { free(o->key); free(o->desc); free(o->cat); free(o->info); free(o->labels); memset(o, 0, sizeof(*o)); continue; }
    o->def = o->cur = o->user = def;
    if (def > 0 && strncmp(d->key, "fbneo-dipswitch", 15) && strncmp(d->key, "fbneo-cheat-", 12))     /* (the log shows where a default is not the first value) */
      gui_log("%s option (v2): %s has %d value(s), the default is %s (number %d)", CORE_LABEL, d->key, o->nvals, o->vals[def], def + 1);
    opt_n++;
  }
  opts_finish();
}

/* Video > Frameskip is FinalBurn Neo's own: its "Frameskip" option (Off, Fixed, Auto, Manual) and its Fixed Frameskip and Frameskip Threshold. The
   choices are numbered: 0 Off, 1 Auto, 2..7 Manual (15, 24, 33, 42, 51, 60 % of the sound buffer), 8..12 Fixed (1 to 5 frames skipped of 2 to 6). */
static int fs_choice;

static void opt_force(const char *key, const char *val)       /* set an option of the core without writing the game's own file */
{
  int i, k;

  for (i = 0; i < opt_n; i++)
    if (!strcmp(opts[i].key, key))
    {
      for (k = 0; k < opts[i].nvals; k++)
        if (!strcmp(opts[i].vals[k], val)) { opts[i].cur = opts[i].user = opts[i].base = k; opt_dirty = 1; return; }      /* (a value of the program's own settings is the new starting point: the game's file keeps only what differs from it) */
      return;
    }
}

static void apply_frameskip(void)
{
  static const char *const thr[6] = { "15", "24", "33", "42", "51", "60" };
  char buf[8];

  if (fs_choice <= 0) { opt_force("fbneo-frameskip-type", "disabled"); return; }
  if (fs_choice == 1) { opt_force("fbneo-frameskip-type", "Auto"); return; }
  if (fs_choice <= 7) { opt_force("fbneo-frameskip-type", "Manual"); opt_force("fbneo-frameskip-manual-threshold", thr[fs_choice - 2]); return; }
  wsprintfA(buf, "%d", fs_choice - 7);
  opt_force("fbneo-frameskip-type", "Fixed");
  opt_force("fbneo-fixed-frameskip", buf);
}

static int socd_choice = -1;
static void apply_socd(void)
{
  char buf[4];
  if (socd_choice < 0 || socd_choice > 6) return;
  wsprintfA(buf, "%d", socd_choice);
  opt_force("fbneo-socd", buf);
}

static int neomode_on, memcard_on, patched_on, cpu_on, analog_on, diag_on, xhair_on;
static int force60_on, hiscores_on = 1, globals_set, depth32_on = 1, sint_on = 2, fmint_on = 1, rate_on = 1, lowpass_on;
static void apply_globals(void)
{
  if (!globals_set) return;
  opt_force("fbneo-force-60hz", force60_on ? "enabled" : "disabled");
  opt_force("fbneo-hiscores", hiscores_on ? "enabled" : "disabled");
  opt_force("fbneo-allow-depth-32", depth32_on ? "enabled" : "disabled");
  opt_force("fbneo-samplerate", rate_on ? "48000" : "44100");
  opt_force("fbneo-lowpass-filter", lowpass_on ? "enabled" : "disabled");
  opt_force("fbneo-sample-interpolation", sint_on == 0 ? "disabled" : sint_on == 1 ? "2-point 1st order" : "4-point 3rd order");
  opt_force("fbneo-fm-interpolation", fmint_on == 0 ? "disabled" : "4-point 3rd order");
  {                                                           /* Neo Geo: only what was chosen is forced (an unknown value is left alone by opt_force) */
    static const char *const mode[6] = { "DIPSWITCH", "MVS_EUR", "MVS_USA", "MVS_JAP", "AES_EUR", "AES_JAP" };
    static const char *const card[2] = { "shared", "per-game" };

    if (neomode_on >= 1 && neomode_on <= 6) opt_force("fbneo-neogeo-mode", mode[neomode_on - 1]);
    if (memcard_on >= 1 && memcard_on <= 2) opt_force("fbneo-memcard-mode", card[memcard_on - 1]);
  }
  {                                                           /* more of the core's own options: only what was chosen is sent */
    static const char *const cpu[8] = { "50%", "75%", "90%", "100%", "110%", "125%", "150%", "200%" };
    static const char *const analog[6] = { "25%", "50%", "75%", "100%", "125%", "150%" };
    static const char *const diag[7] = { "None", "Hold Start", "Hold Start + A + B", "Hold Start + L + R", "Hold Select", "Hold Select + A + B", "Hold Select + L + R" };

    if (patched_on >= 1 && patched_on <= 2) opt_force("fbneo-allow-patched-romsets", patched_on == 2 ? "enabled" : "disabled");
    if (cpu_on >= 1 && cpu_on <= 8) opt_force("fbneo-cpu-speed-adjust", cpu[cpu_on - 1]);
    if (analog_on >= 1 && analog_on <= 6) opt_force("fbneo-analog-speed", analog[analog_on - 1]);
    if (diag_on >= 1 && diag_on <= 7) opt_force("fbneo-diagnostic-input", diag[diag_on - 1]);
    if (xhair_on >= 1 && xhair_on <= 3)
    {
      static const char *const xh[3] = { "hide with lightgun device", "always hide", "always show" };
      opt_force("fbneo-lightgun-crosshair-emulation", xh[xhair_on - 1]);
    }
  }
}
void fb_set_audio_extra(int rate_index, int lowpass)
{
  int r = rate_index ? 1 : 0, l = lowpass ? 1 : 0;

  if (r == rate_on && l == lowpass_on && globals_set) return;          /* (asked every frame) */
  rate_on = r; lowpass_on = l; globals_set = 1; apply_globals();
}
void fb_set_audio_interp(int sample, int fm) { sint_on = sample < 0 ? 0 : sample > 2 ? 2 : sample; fmint_on = fm ? 1 : 0; globals_set = 1; apply_globals(); }
void fb_set_more(int patched, int cpu, int analog, int diag, int xhair)
{
  xhair_on = xhair < 0 || xhair > 3 ? 0 : xhair;
  patched_on = patched < 0 || patched > 2 ? 0 : patched; cpu_on = cpu < 0 || cpu > 8 ? 0 : cpu;
  analog_on = analog < 0 || analog > 6 ? 0 : analog; diag_on = diag < 0 || diag > 7 ? 0 : diag;
  globals_set = 1; apply_globals();
}
void fb_set_autogun(int on) { autogun_on = on ? 1 : 0; }
void fb_set_neogeo(int mode, int card) { neomode_on = mode < 0 || mode > 6 ? 0 : mode; memcard_on = card < 0 || card > 2 ? 0 : card; globals_set = 1; apply_globals(); }
void fb_set_depth32(int on) { depth32_on = on ? 1 : 0; globals_set = 1; apply_globals(); }
void fb_set_force60(int on) { force60_on = on ? 1 : 0; globals_set = 1; apply_globals(); }
void fb_set_hiscores(int on)
{
  int v = on ? 1 : 0;

  if (v == hiscores_on && globals_set) return;          /* (netplay asks every frame) */
  hiscores_on = v; globals_set = 1; apply_globals();
}

void fb_set_socd(int choice)
{
  int c = choice < 0 || choice > 6 ? -1 : choice;

  if (c == socd_choice) return;               /* (netplay asks every frame) */
  socd_choice = c;
  apply_socd();
}

void fb_set_frameskip(int choice)
{
  fs_choice = choice < 0 || choice > 12 ? 0 : choice;
  apply_frameskip();
}

/* The sound queue's fill, handed to the core before each frame (its Auto and Manual frameskip use it). */
static retro_audio_buffer_status_callback_t abs_cb;
static int abs_occupancy = 100, abs_underrun;

void fb_set_audio_status(int occupancy_percent, int underrun_likely)
{
  abs_occupancy = occupancy_percent < 0 ? 0 : occupancy_percent > 100 ? 100 : occupancy_percent;
  abs_underrun = underrun_likely ? 1 : 0;
}

/* Cheat files live in one folder, the one FinalBurn Neo reads them from: System\fbneo\cheats\<set>.ini (the form of FinalBurn Neo's official cheat pack at
   github.com/finalburnneo/FBNeo-cheats; <set>.dat is read too). Files an earlier build kept in a Cheats folder beside the program are moved here. */
static const char *const cheat_ext[2] = { "ini", "dat" };

void fb_cheats_dir(char *out, int n)
{
  gui_snprintf(out, n, "%s\\fbneo\\cheats", osd_path("System"));
}

/* Moves the files of the old Cheats folder (beside the program) into the core's folder; one that is already there is not replaced (the old one stays and the log says so). */
void fb_cheats_migrate(void)
{
  char pat[GUI_PATH_LEN], dir[GUI_PATH_LEN];
  WIN32_FIND_DATAA fd;
  HANDLE h;
  int e;

  fb_cheats_dir(dir, sizeof(dir));
  for (e = 0; e < 2; e++)
  {
    FBN_SNPRINTF(pat, "%s\\*.%s", osd_path("Cheats"), cheat_ext[e]);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) continue;
    do
    {
      char src[GUI_PATH_LEN], dst[GUI_PATH_LEN];

      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
      FBN_SNPRINTF(src, "%s\\%s", osd_path("Cheats"), fd.cFileName);
      FBN_SNPRINTF(dst, "%s\\%s", dir, fd.cFileName);
      gui_make_dirs(dir);
      if (GetFileAttributesA(dst) != INVALID_FILE_ATTRIBUTES) { gui_log("Cheat file %s is in both the old Cheats folder and %s: the old one was left where it is", fd.cFileName, dir); continue; }
      if (MoveFileA(src, dst)) gui_log("Cheat file %s moved from the old Cheats folder to %s", fd.cFileName, dir);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
  RemoveDirectoryA(osd_path("Cheats"));                      /* (only when it is empty now) */
}

/* The cheat file of a game, in the core's folder. 1: found, and out is its path. */
int fb_cheats_file(const char *set, char *out, int out_len)
{
  char dir[GUI_PATH_LEN];
  int e;

  fb_cheats_dir(dir, sizeof(dir));
  for (e = 0; e < 2; e++)
  {
    gui_snprintf(out, out_len, "%s\\%s.%s", dir, set, cheat_ext[e]);
    if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return 1;
  }
  (void)out_len;
  out[0] = '\0';
  return 0;
}

/* ---- the Cheats window for a game that is not running ----
   The core makes each cheat of the game's cheat file an option; they are listed here from the file in the same way (the same keys, so what is chosen
   is kept in System\\fbneo\\DIPs\\<set>.cfg and is in force when the game starts). */
static void off_add(const char *key, const char *desc, int nv, char names[][100], int def, int num_unused)
{
  opt_t *o;
  int k;

  (void)num_unused;
  if (opt_n >= MAX_OPTS) return;
  o = &opts[opt_n];
  o->key = _strdup(key);
  o->desc = _strdup(desc);
  o->nvals = nv > MAX_VALS ? MAX_VALS : nv;
  for (k = 0; k < o->nvals; k++)
  {
    char v[130];

    wsprintfA(v, "%d - %s", k, names[k]);
    o->vals[k] = _strdup(v);
  }
  o->def = o->cur = o->user = o->base = def < o->nvals ? def : 0;
  opt_n++;
}

int fb_cheats_offline_begin(const char *set)
{
  char file[GUI_PATH_LEN], line[600], heading[200] = "", name[200] = "";
  static char names[128][100];
  FILE *fp;
  int num = 0, nopts = 0, def = 0, inentry = 0;

  if (loaded || !set || !set[0] || !fb_cheats_file(set, file, sizeof(file))) return 0;
  fp = fopen(file, "r");
  if (!fp) return 0;
  opts_free();
  opt_offline = 1;
  lstrcpynA(opt_set, set, sizeof(opt_set));
  for (;;)
  {
    char *p;
    int eof = !fgets(line, sizeof(line), fp);

    for (p = line; *p == ' ' || *p == '\t'; p++) ;
    if (eof || !strncmp(p, "cheat \"", 7))
    {
      if (inentry)                                      /* the entry before this line is complete */
      {
        if (nopts == 0 && name[0] && name[0] != ' ') lstrcpynA(heading, name, sizeof(heading));
        else if (nopts > 0 && nopts < 128)
        {
          char key[400], desc[620], clean[200];
          int i;

          lstrcpynA(clean, name, sizeof(clean));
          for (i = 0; clean[i]; i++) if (clean[i] == ' ' || clean[i] == '=' || clean[i] == ':' || clean[i] == '#') clean[i] = '_';
          wsprintfA(key, "fbneo-cheat-%d-%s-%s", num, set, clean);
          wsprintfA(desc, "[Cheat][%s] %s%s", set, heading, name);
          off_add(key, desc, nopts, names, def, 0);
        }
        num++;
      }
      if (eof) break;
      {
        char *q = strchr(p + 7, '"');

        if (q) *q = '\0';
        lstrcpynA(name, p + 7, sizeof(name));
        inentry = 1;
        nopts = 0;
        def = 0;
      }
    }
    else if (inentry && !strncmp(p, "default", 7)) def = atoi(p + 7);
    else if (inentry && p[0] >= '0' && p[0] <= '9')
    {
      char *q = strchr(p, '"'), *e;

      if (q && nopts < 128)
      {
        e = strchr(q + 1, '"');
        if (e) *e = '\0';
        lstrcpynA(names[nopts], q + 1, sizeof(names[0]));
        nopts++;
      }
    }
  }
  fclose(fp);
  opts_apply_saved();
  return opt_n;
}

void fb_cheats_offline_end(void)
{
  if (!opt_offline) return;
  opts_free();
  opt_offline = 0;
  opt_set[0] = '\0';
}

int fb_cheats_offline_active(void) { return opt_offline; }

int fb_option_count(void) { return opt_n; }
const char *fb_option_key(int i) { return i >= 0 && i < opt_n ? opts[i].key : ""; }
const char *fb_option_desc(int i) { return i >= 0 && i < opt_n ? opts[i].desc : ""; }
const char *fb_option_cat(int i) { return i >= 0 && i < opt_n && opts[i].cat ? opts[i].cat : ""; }
int fb_category_count(void) { return cat_n; }
const char *fb_category_key(int k) { return k >= 0 && k < cat_n ? cat_key[k] : ""; }
const char *fb_category_desc(int k) { return k >= 0 && k < cat_n ? cat_desc[k] : ""; }
/* The options of Flycast that belong to the Dreamcast (memory cards, cable, language, network and the like) and mean nothing for an Atomiswave game: Game Options leaves them out. */
static int aw_irrelevant(const char *key)
{
  static const char *const prefix[] = { "reicast_vmu", "reicast_device_port", "reicast_per_content_vmus", "reicast_linked_v", "reicast_show_vmu", "reicast_region", "reicast_language",
                                        "reicast_cable_type", "reicast_broadcast", "reicast_upnp", "reicast_dcnet", "reicast_emulate_bba", "reicast_network_output", "reicast_gdrom",
                                        "reicast_hle_bios", "reicast_force_wince", "reicast_dc_32mb_mod", "reicast_dump_", "reicast_preload_custom_textures", "reicast_custom_textures",
                                        "reicast_widescreen_cheats" };
  int k;

  for (k = 0; k < (int)(sizeof(prefix) / sizeof(prefix[0])); k++) if (!strncmp(key, prefix[k], strlen(prefix[k]))) return 1;
  return 0;
}

int fb_option_hidden(int i) { return i >= 0 && i < opt_n && (opts[i].hidden || (core_aw && aw_irrelevant(opts[i].key))); }
int fb_option_is_dip(int i) { return i >= 0 && i < opt_n && !strncmp(opts[i].key, "fbneo-dipswitch", 15); }
int fb_option_is_cheat(int i) { return i >= 0 && i < opt_n && !strncmp(opts[i].key, "fbneo-cheat-", 12); }

int fb_cheats_save_get(void) { return opt_save_cheats; }
void fb_cheats_save_set(int on)
{
  opt_save_cheats = on ? 1 : 0;
  opts_save();
}

void fb_cheats_off(void)
{
  int i;
  for (i = 0; i < opt_n; i++) if (fb_option_is_cheat(i)) opts[i].cur = opts[i].user = opts[i].def;
  opt_dirty = 1;
  opts_save();
}

int fb_option_nvals(int i) { return i >= 0 && i < opt_n ? opts[i].nvals : 0; }
const char *fb_option_info(int i) { return i >= 0 && i < opt_n && opts[i].info ? opts[i].info : ""; }
const char *fb_option_label(int i, int k) { return i >= 0 && i < opt_n && k >= 0 && k < opts[i].nvals ? (opts[i].labels && opts[i].labels[k] ? opts[i].labels[k] : opts[i].vals[k]) : ""; }
const char *fb_option_val(int i, int k) { return i >= 0 && i < opt_n && k >= 0 && k < opts[i].nvals ? opts[i].vals[k] : ""; }
/* What the window shows: the player's choice. While a game starts or resets the core holds the cheats off (see opt_restore); they still show as chosen. */
int fb_option_cur(int i)
{
  if (i < 0 || i >= opt_n) return 0;
  return (opt_restore > 0 && !opt_offline && !strncmp(opts[i].key, "fbneo-cheat-", 12)) ? opts[i].user : opts[i].cur;
}
int fb_option_def(int i) { return i >= 0 && i < opt_n ? opts[i].def : 0; }

void fb_option_set(int i, int k)
{
  int held;

  if (i < 0 || i >= opt_n || k < 0 || k >= opts[i].nvals || fb_option_cur(i) == k) return;
  held = opt_restore > 0 && !opt_offline && !strncmp(opts[i].key, "fbneo-cheat-", 12);      /* (a cheat chosen while the core holds them off waits too) */
  opts[i].user = k;
  if (!held) { opts[i].cur = k; opt_dirty = 1; }
  opts_save();
  gui_log("FinalBurn Neo: option %s = %s", opts[i].key, opts[i].vals[k]);
}

/* Settings > Emulation > Troubleshooting > Clean Up Game Option Files: takes the lines of the options the program's own Settings control (CPU Clock, Neo Geo
   Mode, Memory Card, Low-Pass ... ) out of the option file of every game (older builds wrote them there as a choice of that game, and they then kept
   overriding Settings). A copy of each file that changes goes into DIPs\backup <date time>. The DIP switches, cheats, devices and all other options stay.
   Returns the number of files changed (-1: nothing could be done); *lines is the number of lines taken out. */
int fb_clean_game_files(int *lines, char *backup, int backup_n)
{
  static const char *const keys[] =
  {
    "fbneo-force-60hz", "fbneo-hiscores", "fbneo-allow-depth-32", "fbneo-samplerate", "fbneo-lowpass-filter", "fbneo-sample-interpolation",
    "fbneo-fm-interpolation", "fbneo-neogeo-mode", "fbneo-memcard-mode", "fbneo-allow-patched-romsets", "fbneo-cpu-speed-adjust", "fbneo-analog-speed",
    "fbneo-diagnostic-input", "fbneo-lightgun-crosshair-emulation", "fbneo-socd", "fbneo-rumble", "fbneo-frameskip-type", "fbneo-fixed-frameskip",
    "fbneo-frameskip-manual-threshold"
  };
  char dir[GUI_PATH_LEN], pat[GUI_PATH_LEN + 8], bdir[GUI_PATH_LEN];
  WIN32_FIND_DATAA fd;
  HANDLE h;
  SYSTEMTIME st;
  int changed = 0, made_backup = 0;

  *lines = 0;
  if (backup && backup_n > 0) backup[0] = '\0';
  FBN_SNPRINTF(dir, "%s\\fbneo\\DIPs", osd_path("System"));
  FBN_SNPRINTF(pat, "%s\\*.cfg", dir);
  GetLocalTime(&st);
  FBN_SNPRINTF(bdir, "%s\\backup %04d-%02d-%02d %02d-%02d", dir, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
  h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  do
  {
    char path[GUI_PATH_LEN], *text, *out;
    FILE *fp;
    long len;
    int removed = 0;
    char *line, *next;

    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    FBN_SNPRINTF(path, "%s\\%s", dir, fd.cFileName);
    fp = fopen(path, "rb");
    if (!fp) continue;
    fseek(fp, 0, SEEK_END); len = ftell(fp); fseek(fp, 0, SEEK_SET);
    if (len < 0 || len > 1024 * 1024) { fclose(fp); continue; }
    text = (char *)malloc((size_t)len + 1);
    out = (char *)malloc((size_t)len + 1);
    if (!text || !out) { fclose(fp); free(text); free(out); continue; }
    if (fread(text, 1, (size_t)len, fp) != (size_t)len) { fclose(fp); free(text); free(out); continue; }
    fclose(fp);
    text[len] = '\0';
    out[0] = '\0';
    for (line = text; *line; line = next)
    {
      size_t ll, k;
      int drop = 0;

      next = strchr(line, '\n');
      ll = next ? (size_t)(next - line) + 1 : strlen(line);
      next = line + ll;
      for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
      {
        size_t kl = strlen(keys[k]);
        if (!strncmp(line, keys[k], kl) && line[kl] == '=') { drop = 1; break; }
      }
      if (drop) removed++; else strncat(out, line, ll);
    }
    if (removed)
    {
      char bpath[GUI_PATH_LEN];

      if (!made_backup) { CreateDirectoryA(bdir, NULL); made_backup = 1; }
      FBN_SNPRINTF(bpath, "%s\\%s", bdir, fd.cFileName);
      CopyFileA(path, bpath, FALSE);
      fp = fopen(path, "wb");
      if (fp) { fwrite(out, 1, strlen(out), fp); fclose(fp); changed++; *lines += removed; }
    }
    free(text);
    free(out);
  } while (FindNextFileA(h, &fd));
  FindClose(h);
  if (made_backup && backup && backup_n > 0) lstrcpynA(backup, bdir, backup_n);
  return changed;
}

/* Game Options / Cheats: OK keeps what was changed, Cancel puts every option (and the "Save Cheats" box) back as it was when the window opened. */
static char *snap_key[MAX_OPTS], *snap_val[MAX_OPTS];
static int   snap_n, snap_savecheats = 1;

void fb_options_snapshot(void)
{
  int i;

  for (i = 0; i < snap_n; i++) { free(snap_key[i]); free(snap_val[i]); }
  snap_n = 0;
  for (i = 0; i < opt_n && snap_n < MAX_OPTS; i++)
    if (opts[i].user >= 0 && opts[i].user < opts[i].nvals) { snap_key[snap_n] = _strdup(opts[i].key); snap_val[snap_n] = _strdup(opts[i].vals[opts[i].user]); snap_n++; }
  snap_savecheats = opt_save_cheats;
}

void fb_options_restore(void)
{
  int i, j, k, changed = 0;

  for (i = 0; i < snap_n; i++)
    for (j = 0; j < opt_n; j++)
      if (!strcmp(opts[j].key, snap_key[i]))
      {
        for (k = 0; k < opts[j].nvals; k++)
          if (!strcmp(opts[j].vals[k], snap_val[i])) { if (opts[j].user != k || opts[j].cur != k) { opts[j].cur = opts[j].user = k; changed = 1; } break; }
        break;
      }
  if (opt_save_cheats != snap_savecheats) { opt_save_cheats = snap_savecheats; changed = 1; }
  if (changed) { opt_dirty = 1; opts_save(); }
}

void fb_options_defaults_except_cheats(void)
{
  int i;
  for (i = 0; i < opt_n; i++) if (!fb_option_is_cheat(i)) opts[i].cur = opts[i].user = opts[i].def;
  opt_dirty = 1;
  opts_save();
}

/* The names the core gives the buttons of the game (RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS), for the joypad of each port. */
static char desc_text[FB_MAX_PLAYERS][16][40];
static int  desc_ports;
static unsigned desc_dev[FB_MAX_PLAYERS];      /* what else a port has besides the joypad (FB_DESC_*), from the devices and words of its descriptors */

unsigned fb_port_devices(unsigned port)
{
  return port < FB_MAX_PLAYERS ? (desc_dev[port] | (log_gun[port] ? FB_DESC_GUN : 0)) : 0;
}

static int has_word(const char *s, const char *w)      /* case-insensitive search for a word (it does not start in the middle of another word) */
{
  const char *start = s;
  size_t n = strlen(w), i;

  for (; *s; s++)
  {
    if (s > start && ((s[-1] | 0x20) >= 'a' && (s[-1] | 0x20) <= 'z')) continue;
    for (i = 0; i < n && s[i] && (s[i] | 0x20) == (w[i] | 0x20); i++) ;
    if (i == n) return 1;
  }
  return 0;
}

const char *fb_button_name(unsigned port, unsigned id)
{
  return port < FB_MAX_PLAYERS && id < 16 && desc_text[port][id][0] ? desc_text[port][id] : NULL;
}

int fb_player_count(void)
{
  return desc_ports;
}

static void take_descriptors(const struct retro_input_descriptor *d)
{
  memset(desc_text, 0, sizeof(desc_text));
  memset(desc_dev, 0, sizeof(desc_dev));
  desc_ports = 0;
  for (; d && d->description; d++)
  {
    if (d->port < FB_MAX_PLAYERS)
    {
      unsigned dv = d->device & 0xff;
      if (dv == RETRO_DEVICE_MOUSE) desc_dev[d->port] |= FB_DESC_MOUSE;
      else if (dv == RETRO_DEVICE_LIGHTGUN) desc_dev[d->port] |= FB_DESC_GUN;
      else if (dv == RETRO_DEVICE_ANALOG)
      {
        if (!(desc_dev[d->port] & FB_DESC_ANALOG)) gui_log("FinalBurn Neo: Player %u has an analog input: \"%s\" (index %u, id %u)", d->port + 1, d->description, d->index, d->id);       /* (the first one: the note in the Controls window says analog controls are used) */
        desc_dev[d->port] |= FB_DESC_ANALOG;
      }
      if (has_word(d->description, "trackball") || has_word(d->description, "track ball")) desc_dev[d->port] |= FB_DESC_TRACKBALL;
      if (has_word(d->description, "spinner") || has_word(d->description, "dial") || has_word(d->description, "paddle")) desc_dev[d->port] |= FB_DESC_SPINNER;
      if (has_word(d->description, "light gun") || has_word(d->description, "lightgun")) desc_dev[d->port] |= FB_DESC_GUN;      /* (not just "gun": "Machine Gun" is a button of a shooter) */
      if (has_word(d->description, "steer") || has_word(d->description, "wheel") || has_word(d->description, "pedal") || has_word(d->description, "accelerat") || has_word(d->description, "brake"))
      {
        if (!(desc_dev[d->port] & FB_DESC_WHEEL)) gui_log("FinalBurn Neo: Player %u has a steering, pedal or brake input: \"%s\" (device %u, id %u)", d->port + 1, d->description, d->device & 0xff, d->id);
        desc_dev[d->port] |= FB_DESC_WHEEL;
      }
    }
    if (d->port >= FB_MAX_PLAYERS || (d->device & 0xff) != RETRO_DEVICE_JOYPAD || d->id >= 16) continue;
    lstrcpynA(desc_text[d->port][d->id], d->description, sizeof(desc_text[0][0]));
    if ((int)d->port + 1 > desc_ports) desc_ports = (int)d->port + 1;
  }
}

static int display_changed;
static bool (RETRO_CALLCONV *display_cb)(void);

/* Asks the core which options to show now (it hides the ones that do not apply for the choices made so far). 1 when the list of options changed. */
int fb_options_refresh_display(void)
{
  display_changed = 0;
  if (display_cb && loaded) display_cb();
  return display_changed;
}

static bool set_rumble_cb(unsigned port, enum retro_rumble_effect effect, uint16_t strength)
{
  if (port >= FB_MAX_PLAYERS) return false;
  {
    static int logged;
    if (strength && logged < 3) { logged++; gui_log("FinalBurn Neo: rumble: Player %u, %s motor, strength %u%s", port + 1, effect == RETRO_RUMBLE_STRONG ? "strong" : "weak", (unsigned)strength, gui.rumble ? "" : " (Rumble is off)"); }
  }
  gui_input_rumble((int)port, effect == RETRO_RUMBLE_STRONG, strength);
  return true;
}

static int    core_rot_ccw;        /* quarter turns counter-clockwise the core asked for (a vertical game) */
static int    loaded;              /* a game is running in the library */
static int    no_machine;          /* ... but it is the core's error screen, not a game */
static int    state_quiet;         /* saving and loading states is not written to the log (rewind) */
static size_t state_len_cache;     /* the length of the state saved last */
static size_t state_max_seen;      /* the largest state seen for this game (see fb_state_max) */
static double core_fps = 60.0;
static short *audio_out;           /* where this frame's sound goes */
static int    audio_cap, audio_got;
static char   sys_dir[GUI_PATH_LEN];
static char   save_dir[GUI_PATH_LEN];
static int    dirs_ready;
static int    frames_logged;
static int    start_blank;        /* the first pictures of a game are shown black: the core's first frames can be uninitialized video memory (a green screen of scrambled tiles) */
static int    core_lines;
static int    geo_w, geo_h;
static double geo_aspect;
static char   last_path[GUI_PATH_LEN];   /* the game that is running, to start it again (netplay) */
static int    restarting;
static int    np_saves;                  /* a netplay game: the core is given an empty save folder, so no PC starts from what an earlier game wrote (NVRAM, memory card) */
static char   np_save_dir[GUI_PATH_LEN];
static int    run_rate = 48000;           /* the sample rate the core makes its sound at */
static int    rate_changed;
static PVOID  veh_handle;

/* ---- the second core: Flycast, for the Atomiswave sets (atomiswave.h) ----
   FinalBurn Neo does not emulate the Atomiswave board, so a set of that list is run by the Flycast libretro core, which draws with the graphics card:
   the program gives it its own Direct3D 11 device (the interface of libretro's RETRO_HW_RENDER_INTERFACE_D3D11, version 1) and, when the core says a
   frame is ready (video_refresh with RETRO_HW_FRAME_BUFFER_VALID), takes the picture the core left bound at pixel shader slot 0 and draws it like any other. */
static int    hw_on;                      /* the core asked for a Direct3D 11 context (it draws, there is no picture in memory) */
static struct retro_hw_render_callback hw_cb;
static struct { int type; unsigned version; void *handle; void *device; void *context; int feature_level; void *d3dcompile; } hw_iface;      /* retro_hw_render_interface_d3d11, version 1 */
static int    hw_reset_done;

int fb_is_atomiswave(const char *set)
{
#define AW_TEST(n, t, p, g, y, m) if (!lstrcmpA(set, n)) return 1;
  if (!set) return 0;
  AW_SETS(AW_TEST)
#undef AW_TEST
  return 0;
}

int fb_core_is_flycast(void) { return core_aw; }

int fb_aw_lightgun(const char *set)
{
#define AW_GUN(n) if (set && !lstrcmpA(set, n)) return 1;
  AW_GUN_SETS(AW_GUN)
#undef AW_GUN
  return 0;
}

/* 1 while an Atomiswave light gun game runs with Player 1 made a light gun by the program (this run only): the crosshair shows over the picture. */
int fb_aw_gun_run(void) { return core_aw && dev_auto[0] && dev_kind[0] == FB_DEV_GUN && fb_aw_lightgun(opt_set); }

/* If the library itself crashes, say where in the log (the program's own crash report may not get the chance). Only
   a note is made; the exception is passed on. */
static LONG CALLBACK core_exception(EXCEPTION_POINTERS *ep)
{
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  HMODULE hm = NULL;
  char mod[MAX_PATH] = "?";
  ULONG_PTR a = (ULONG_PTR)ep->ExceptionRecord->ExceptionAddress;

  if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
      code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_IN_PAGE_ERROR && code != EXCEPTION_PRIV_INSTRUCTION &&
      code != EXCEPTION_ARRAY_BOUNDS_EXCEEDED && code != EXCEPTION_INT_OVERFLOW)
    return EXCEPTION_CONTINUE_SEARCH;

  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &hm) && hm)
    GetModuleFileNameA(hm, mod, sizeof(mod));

  if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR)
    gui_log("FBNeo core exception %08lX at %s + %08lX (%s of %08lX%08lX)", (unsigned long)code, mod, (unsigned long)(a - (ULONG_PTR)hm),
            ep->ExceptionRecord->ExceptionInformation[0] == 0 ? "read" : ep->ExceptionRecord->ExceptionInformation[0] == 1 ? "write" : "run",
            (unsigned long)((unsigned long long)ep->ExceptionRecord->ExceptionInformation[1] >> 32), (unsigned long)(ep->ExceptionRecord->ExceptionInformation[1] & 0xFFFFFFFFUL));
  else
    gui_log("FBNeo core exception %08lX at %s + %08lX", (unsigned long)code, mod, (unsigned long)(a - (ULONG_PTR)hm));
  return EXCEPTION_CONTINUE_SEARCH;
}

/* ---- the callbacks of the library ---- */

static void RETRO_CALLCONV core_log(enum retro_log_level level, const char *fmt, ...)
{
  char line[400];
  va_list ap;

  (void)level;
  va_start(ap, fmt);
  _vsnprintf(line, sizeof(line) - 1, fmt, ap);
  va_end(ap);
  line[sizeof(line) - 1] = '\0';
  {
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
  }
  {                                          /* "[FBNeo] nAxisNum 0x01 : P1 Gun X": the game reads a light gun for that player */
    const char *g = strstr(line, " Gun X");

    if (g && g - line >= 3 && g[-2] == 'P' && g[-1] >= '1' && g[-1] <= '0' + FB_MAX_PLAYERS && g[-3] == ' ') log_gun[g[-1] - '1'] = 1;
  }
  /* The core can say the same thing every frame: after a few hundred lines it is not written any more, or every line would be a disk write. */
  if (line[0] && core_lines < 400)
  {
    gui_log("%s core: %s", core_aw ? "Flycast" : "FBNeo", line);
    if (++core_lines == 400) gui_log("%s core: (more messages of the library are not written)", core_aw ? "Flycast" : "FBNeo");
  }
}

/* Run-ahead: the frame that is shown is run 1 or 2 frames ahead of the one the game is really at, with the same input, and the game is then
   put back (a saved state is loaded), so a button shows its effect that many frames sooner. The runs that are not shown make no picture and no sound. */
static int            ss_ctx;              /* RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT: what the state being saved or loaded is for (the core's high score file needs to know a run-ahead one is not a real save) */
static int            ra_n;                /* frames ahead asked for (0 off) */
static int            ra_mute;             /* a run whose picture and sound are thrown away */
static unsigned char *ra_buf;
static size_t         ra_len, ra_cap;
static int            ra_bad;              /* the core could not save its state: no run-ahead for this game */

void fb_set_runahead(int frames)
{
  ra_n = frames < 0 ? 0 : frames > 2 ? 2 : frames;
}

static int ra_ready(void)
{
  if (ra_bad || no_machine) return 0;
  if (!ra_len)
  {
    size_t n = rt.serialize_size();
    if (n == 0) { ra_bad = 1; return 0; }
    free(ra_buf);
    ra_buf = (unsigned char *)malloc(n + 4096);
    if (!ra_buf) { ra_bad = 1; return 0; }
    ra_cap = n + 4096;
    ra_len = n;
    memset(ra_buf, 0, ra_cap);                          /* (tried once before any frame is run: a game whose state cannot be saved never loses a frame to it) */
    ss_ctx = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
    if (!rt.serialize(ra_buf, ra_cap)) { ra_bad = 1; gui_log("FinalBurn Neo: run-ahead is off for this game (its state cannot be saved)"); }
    ss_ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;
    if (ra_bad) return 0;
  }
  return 1;
}

static int pix32;                  /* the core makes XRGB8888 pictures: they are turned into the frame buffer's RGB565 here */
static unsigned short conv[720 * 576];

static void RETRO_CALLCONV core_video(const void *data, unsigned width, unsigned height, size_t pitch)
{
  if (ra_mute) return;
  static int logged;

  if (logged < 3 && data) { logged++; gui_log("%s: picture %ux%u%s", core_aw ? "Flycast" : "FinalBurn Neo", width, height, data == RETRO_HW_FRAME_BUFFER_VALID ? " (drawn on the graphics card)" : ""); }
  if (data == RETRO_HW_FRAME_BUFFER_VALID && hw_on)
  {
    /* The core drew on the graphics card and left its picture bound at pixel shader slot 0 of the shared Direct3D 11 context: it is read back into
       the frame buffer (RGB565, like every other picture), so everything after that works on it as it does for a picture in memory. */
    if (width > 720) width = 720;
    if (height > 576) height = 576;
    if (width > 0 && height > 0 && video_core_hw_read(conv, (int)width, (int)height)) video_core_frame(conv, (int)width, (int)height, (int)(width * 2));
    return;
  }
  if (!data || data == RETRO_HW_FRAME_BUFFER_VALID) return;
  if (start_blank > 0 && width > 0 && height > 0 && width <= 720 && height <= 576)
  {
    start_blank--;
    memset(conv, 0, (size_t)width * height * 2);
    video_core_frame(conv, (int)width, (int)height, (int)(width * 2));
    return;
  }
  if (pix32)
  {
    unsigned x, y;

    if (width > 720) width = 720;
    if (height > 576) height = 576;
    for (y = 0; y < height; y++)
    {
      const unsigned *src = (const unsigned *)((const unsigned char *)data + (size_t)y * pitch);
      unsigned short *dst = conv + (size_t)y * width;

      for (x = 0; x < width; x++)
      {
        unsigned p = src[x];
        dst[x] = (unsigned short)(((p >> 8) & 0xF800) | ((p >> 5) & 0x07E0) | ((p >> 3) & 0x001F));
      }
    }
    video_core_frame(conv, (int)width, (int)height, (int)(width * 2));
    return;
  }
  video_core_frame(data, (int)width, (int)height, (int)pitch);
}

static void RETRO_CALLCONV core_audio_sample(int16_t left, int16_t right)
{
  if (ra_mute) return;
  if (audio_out && audio_got < audio_cap)
  {
    audio_out[2 * audio_got]     = left;
    audio_out[2 * audio_got + 1] = right;
    audio_got++;
  }
}

static size_t RETRO_CALLCONV core_audio_batch(const int16_t *data, size_t frames)
{
  if (ra_mute) return frames;
  if (audio_out && data)
  {
    size_t n = frames;
    if ((int)n > audio_cap - audio_got) n = (size_t)(audio_cap - audio_got);
    if ((int)n > 0)
    {
      memcpy(audio_out + 2 * audio_got, data, n * 2 * sizeof(int16_t));
      audio_got += (int)n;
    }
  }
  return frames;
}

static void RETRO_CALLCONV core_input_poll(void)
{
}

/* A light gun: the aim from the mouse, the trigger and the other buttons from the mouse and the keys of the pad's fire buttons. */
static int16_t gun_state(unsigned port, unsigned id)
{
  unsigned p = fb_pad[port];
  const fb_gun_t *g = port == 1 ? &fb_gun2 : &fb_gun;
  int pressed;

  if (port > 1) return 0;
  switch (id)
  {
    case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X:     return (int16_t)g->x;
    case RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y:     return (int16_t)g->y;
    case RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN: return (int16_t)g->offscreen;
    case RETRO_DEVICE_ID_LIGHTGUN_TRIGGER:      pressed = (g->btn & 1) || (p & (1u << RETRO_DEVICE_ID_JOYPAD_B)); break;
    case RETRO_DEVICE_ID_LIGHTGUN_RELOAD:       pressed = g->offscreen && ((g->btn & 1) || (p & (1u << RETRO_DEVICE_ID_JOYPAD_B))); break;
    case RETRO_DEVICE_ID_LIGHTGUN_AUX_A:        pressed = (g->btn & 2) || (p & (1u << RETRO_DEVICE_ID_JOYPAD_A)); break;
    case RETRO_DEVICE_ID_LIGHTGUN_AUX_B:        pressed = (g->btn & 4) || (p & (1u << RETRO_DEVICE_ID_JOYPAD_Y)); break;
    case RETRO_DEVICE_ID_LIGHTGUN_AUX_C:        pressed = (p & (1u << RETRO_DEVICE_ID_JOYPAD_X)) != 0; break;
    case RETRO_DEVICE_ID_LIGHTGUN_START:        pressed = (p & (1u << RETRO_DEVICE_ID_JOYPAD_START)) != 0; break;
    case RETRO_DEVICE_ID_LIGHTGUN_SELECT:       pressed = (p & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT)) != 0; break;
    case RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP:      pressed = (p & (1u << RETRO_DEVICE_ID_JOYPAD_UP)) != 0; break;
    case RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN:    pressed = (p & (1u << RETRO_DEVICE_ID_JOYPAD_DOWN)) != 0; break;
    case RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT:    pressed = (p & (1u << RETRO_DEVICE_ID_JOYPAD_LEFT)) != 0; break;
    case RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT:   pressed = (p & (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT)) != 0; break;
    default: return 0;
  }
  return (int16_t)(pressed ? 1 : 0);
}

/* A mouse / trackball: the movement since the last frame (read once for each frame), the buttons from the mouse and the pad's first two fire keys. */
static int16_t mouse_state(unsigned port, unsigned id)
{
  unsigned p = fb_pad[port];
  const fb_mouse_t *m = port == 1 ? &fb_mouse2 : &fb_mouse;

  if (port > 1) return 0;
  switch (id)
  {
    case RETRO_DEVICE_ID_MOUSE_X:      return (int16_t)(m->dx > 32767 ? 32767 : m->dx < -32768 ? -32768 : m->dx);
    case RETRO_DEVICE_ID_MOUSE_Y:      return (int16_t)(m->dy > 32767 ? 32767 : m->dy < -32768 ? -32768 : m->dy);
    case RETRO_DEVICE_ID_MOUSE_LEFT:   return (m->btn & 1) || (p & (1u << RETRO_DEVICE_ID_JOYPAD_B)) ? 1 : 0;
    case RETRO_DEVICE_ID_MOUSE_RIGHT:  return (m->btn & 2) || (p & (1u << RETRO_DEVICE_ID_JOYPAD_A)) ? 1 : 0;
    case RETRO_DEVICE_ID_MOUSE_MIDDLE: return (m->btn & 4) ? 1 : 0;
    default: return 0;
  }
}

/* The analog sticks and triggers of the pad of a player. */
static int16_t analog_state(unsigned port, unsigned index, unsigned id)
{
  const fb_analog_t *a = &fb_analog[port];

  if (index == RETRO_DEVICE_INDEX_ANALOG_LEFT)  return (int16_t)(id == RETRO_DEVICE_ID_ANALOG_X ? a->lx : id == RETRO_DEVICE_ID_ANALOG_Y ? a->ly : 0);
  if (index == RETRO_DEVICE_INDEX_ANALOG_RIGHT) return (int16_t)(id == RETRO_DEVICE_ID_ANALOG_X ? a->rx : id == RETRO_DEVICE_ID_ANALOG_Y ? a->ry : 0);
  if (index == RETRO_DEVICE_INDEX_ANALOG_BUTTON)                 /* a pedal or other analog button: the trigger, or the button as all or nothing */
  {
    if (id == RETRO_DEVICE_ID_JOYPAD_L2 && a->lt) return (int16_t)a->lt;
    if (id == RETRO_DEVICE_ID_JOYPAD_R2 && a->rt) return (int16_t)a->rt;
    return (int16_t)(id < 16 && (fb_pad[port] >> id) & 1u ? 0x7FFF : 0);
  }
  return 0;
}

static int16_t RETRO_CALLCONV core_input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
  if (port < FB_MAX_PLAYERS && (device & 0xff) == RETRO_DEVICE_MOUSE) return index == 0 ? mouse_state(port, id) : 0;
  if (port < FB_MAX_PLAYERS && (device & 0xff) == RETRO_DEVICE_ANALOG) return analog_state(port, index, id);
  if (port < FB_MAX_PLAYERS && (device & 0xff) == RETRO_DEVICE_LIGHTGUN) return index == 0 ? gun_state(port, id) : 0;
  if (port >= FB_MAX_PLAYERS || index != 0 || (device & 0xff) != RETRO_DEVICE_JOYPAD) return 0;
  if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)fb_pad[port];
  if (id > 15) return 0;
  return (int16_t)((fb_pad[port] >> id) & 1u);
}

static void make_dirs(void)
{
  if (dirs_ready) return;
  lstrcpynA(sys_dir, osd_path("System"), sizeof(sys_dir));
  lstrcpynA(save_dir, osd_path("Saves"), sizeof(save_dir));
  gui_make_dirs(sys_dir);
  gui_make_dirs(save_dir);
  dirs_ready = 1;
}

static bool RETRO_CALLCONV core_environment(unsigned cmd, void *data)
{
  switch (cmd)
  {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      /* FinalBurn Neo asks for XRGB8888 (and its own screens, like the one that lists missing files, are made in it whatever is answered):
         it is accepted and turned into the frame buffer's RGB565 as it comes (core_video). */
      if (!data) return false;
      if (*(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888) { pix32 = 1; return true; }
      if (*(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565) { pix32 = 0; return true; }
      return false;

    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      if (!data) return false;
      make_dirs();
      *(const char **)data = sys_dir;
      return true;

    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      if (!data) return false;
      make_dirs();
      *(const char **)data = np_saves ? np_save_dir : save_dir;
      return true;

    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
      return true;

    case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
      if (data) *(int *)data = ss_ctx;
      return true;

    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:        /* an option the game does not use (a DIP switch that depends on another) is hidden or shown */
    {
      const struct retro_core_option_display *od = (const struct retro_core_option_display *)data;
      int i;

      if (od && od->key)
        for (i = 0; i < opt_n; i++)
          if (!strcmp(opts[i].key, od->key)) { if (opts[i].hidden != !od->visible) { opts[i].hidden = !od->visible; display_changed = 1; } break; }
      return true;
    }

    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
      display_cb = data ? ((const struct retro_core_options_update_display_callback *)data)->callback : NULL;
      return true;

    case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
    {
      static struct retro_rumble_interface ri = { set_rumble_cb };
      if (!data) return false;
      *(struct retro_rumble_interface *)data = ri;
      return true;
    }

    case RETRO_ENVIRONMENT_GET_VARIABLE:
    {
      struct retro_variable *v = (struct retro_variable *)data;
      int i;

      if (!v || !v->key) return false;
      for (i = 0; i < opt_n; i++)
        if (!strcmp(opts[i].key, v->key) && opts[i].cur >= 0 && opts[i].cur < opts[i].nvals) { v->value = opts[i].vals[opts[i].cur]; return true; }
      v->value = NULL;
      return false;
    }

    case RETRO_ENVIRONMENT_SET_VARIABLE:
    {
      /* The core puts an option back to its default itself (it does so for the cheats while a game starts or resets: a cheat on can keep a game from
         booting). The value is taken for now and the player's own choice goes back in about five seconds (300 frames) later (see fb_run_frame). */
      const struct retro_variable *v = (const struct retro_variable *)data;
      int i, k;

      if (!v) return true;                       /* (a core asks whether the call is there with no variable) */
      if (!v->key || !v->value) return false;
      for (i = 0; i < opt_n; i++)
        if (!strcmp(opts[i].key, v->key))
        {
          for (k = 0; k < opts[i].nvals; k++)
            if (!strcmp(opts[i].vals[k], v->value)) { opts[i].cur = k; opt_restore = 300; break; }
          return k < opts[i].nvals;
        }
      return false;
    }

    case RETRO_ENVIRONMENT_SET_VARIABLES:
      take_variables((const struct retro_variable *)data);
      return true;

    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:          /* this program knows version 2: the core then uses it */
      if (!data) return false;
      *(unsigned *)data = 2;
      return true;

    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
      take_options_v2((const struct retro_core_options_v2 *)data);
      return true;

    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
      take_options_v2(data ? ((const struct retro_core_options_v2_intl *)data)->us : NULL);
      return true;

    case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
    {
      const struct retro_audio_buffer_status_callback *c = (const struct retro_audio_buffer_status_callback *)data;

      abs_cb = c ? c->callback : NULL;          /* (NULL: the core asks only whether it is there, or lets go of it) */
      return true;
    }

    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
      if (data) *(bool *)data = opt_dirty ? true : false;
      opt_dirty = 0;
      return true;

    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
      if (!data) return false;
      ((struct retro_log_callback *)data)->log = core_log;
      return true;

    case RETRO_ENVIRONMENT_SET_MESSAGE:
    {
      const struct retro_message *m = (const struct retro_message *)data;
      if (m && m->msg && m->msg[0]) gui_log("%s core message: %s", core_aw ? "Flycast" : "FBNeo", m->msg);
      return true;
    }

    case RETRO_ENVIRONMENT_SET_ROTATION:
      /* A vertical game: the core draws the picture the way the tube was built and asks the front end to turn it
         (the value is quarter turns counter-clockwise). Video > Rotation is applied on top of it. */
      if (!data) return false;
      core_rot_ccw = (int)(*(const unsigned *)data & 3);
      return true;

    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    {
      const struct retro_game_geometry *g = (const struct retro_game_geometry *)data;
      if (g) { geo_w = (int)g->max_width; geo_h = (int)g->max_height; geo_aspect = g->aspect_ratio; }
      return true;
    }

    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    {
      const struct retro_system_av_info *a = (const struct retro_system_av_info *)data;
      if (a)
      {
        geo_w = (int)a->geometry.max_width; geo_h = (int)a->geometry.max_height; geo_aspect = a->geometry.aspect_ratio;
        if (a->timing.fps > 20.0) core_fps = a->timing.fps;
        if (a->timing.sample_rate > 8000.0 && (int)(a->timing.sample_rate + 0.5) != run_rate) { run_rate = (int)(a->timing.sample_rate + 0.5); rate_changed = 1; }
      }
      return true;
    }

    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
      take_descriptors((const struct retro_input_descriptor *)data);
      return true;

    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
      take_memory_map((const struct retro_memory_map *)data);
      return true;

    case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:           /* Flycast: which of its renderers to make (the program offers Direct3D 11) */
      if (!data || !core_aw) return false;
      *(unsigned *)data = RETRO_HW_CONTEXT_D3D11;
      return true;

    case RETRO_ENVIRONMENT_SET_HW_RENDER:
    {
      const struct retro_hw_render_callback *c = (const struct retro_hw_render_callback *)data;

      if (!core_aw || !c) return false;
      gui_log("Flycast asks for a graphics context of kind %d", (int)c->context_type);
      if (c->context_type != RETRO_HW_CONTEXT_D3D11) return false;        /* (OpenGL and Vulkan are not offered: the core goes on to the next kind) */
      hw_cb = *c;
      hw_on = 1;
      return true;
    }

    case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
    {
      void *dev = NULL, *ctx = NULL, *d3dc = NULL;
      int fl = 0;

      if (!data || !core_aw || !hw_on) return false;
      if (!video_d3d11_core_ready(&dev, &ctx, &fl, &d3dc)) return false;
      hw_iface.type = RETRO_HW_RENDER_INTERFACE_D3D11;
      hw_iface.version = 1;
      hw_iface.handle = NULL;
      hw_iface.device = dev;
      hw_iface.context = ctx;
      hw_iface.feature_level = fl;
      hw_iface.d3dcompile = d3dc;
      *(void **)data = &hw_iface;
      return true;
    }

    case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
    case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      return true;

    default:
      return false;                          /* nothing else is offered */
  }
}

/* ---- the core's memory, for the cheat search ---- */

#define FB_MAX_RAM 48
typedef struct { unsigned char *ptr; size_t len; unsigned long long start; int big; char name[28]; } ram_region;
static ram_region ramr[FB_MAX_RAM];
static int ramr_n;
static int ram_gen;                    /* raised whenever the regions change: a search made before is not valid any more */

static void ram_clear(void) { ramr_n = 0; ram_gen++; }

static void take_memory_map(const struct retro_memory_map *m)
{
  ram_region old[FB_MAX_RAM];
  int old_n = ramr_n, same, i;
  unsigned k0;

  memcpy(old, ramr, sizeof(old));
  ramr_n = 0;
  if (m && m->descriptors)
    for (k0 = 0; k0 < m->num_descriptors && ramr_n < FB_MAX_RAM; k0++)
    {
      const struct retro_memory_descriptor *d = &m->descriptors[k0];
      int k, dup = 0;

      if (!d->ptr || !d->len || (d->flags & RETRO_MEMDESC_CONST)) continue;
      for (k = 0; k < ramr_n; k++) if (ramr[k].ptr == (unsigned char *)d->ptr + d->offset) dup = 1;      /* (a mirror of a region already listed) */
      if (dup) continue;
      ramr[ramr_n].ptr = (unsigned char *)d->ptr + d->offset;
      ramr[ramr_n].len = d->len;
      ramr[ramr_n].start = d->start;
      ramr[ramr_n].big = (d->flags & RETRO_MEMDESC_BIGENDIAN) ? 1 : 0;
      if (d->addrspace && d->addrspace[0]) lstrcpynA(ramr[ramr_n].name, d->addrspace, sizeof(ramr[0].name));
      else FBN_CPY(ramr[ramr_n].name, (d->flags & RETRO_MEMDESC_VIDEO_RAM) ? "Video RAM" : (d->flags & RETRO_MEMDESC_SAVE_RAM) ? "Save RAM" : "RAM");
      ramr_n++;
    }
  same = old_n == ramr_n;                         /* the same areas told again (a core may do it more than once): a search made before stays valid */
  for (i = 0; same && i < ramr_n; i++) same = old[i].ptr == ramr[i].ptr && old[i].len == ramr[i].len && old[i].start == ramr[i].start;
  if (!same) ram_gen++;
}

/* When the core gave no memory map: its system RAM, if it has one. */
static void ram_fallback(void)
{
  void *p;
  size_t n;

  if (ramr_n || !rt.get_memory_data || !rt.get_memory_size) return;
  p = rt.get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
  n = rt.get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
  if (!p || !n) return;
  ramr[0].ptr = (unsigned char *)p;
  ramr[0].len = n;
  ramr[0].start = core_aw ? 0x0C000000ULL : 0;          /* (the SH-4 address of the main RAM of an Atomiswave board) */
  ramr[0].big = 0;
  lstrcpynA(ramr[0].name, "System RAM", sizeof(ramr[0].name));
  ramr_n = 1;
  ram_gen++;
}

int fb_ram_count(void) { return loaded ? ramr_n : 0; }
int fb_ram_generation(void) { return ram_gen; }

unsigned char *fb_ram_region(int i, size_t *len, unsigned long long *start, int *big, char *name, int name_len)
{
  if (!loaded || i < 0 || i >= ramr_n) return NULL;
  if (len) *len = ramr[i].len;
  if (start) *start = ramr[i].start;
  if (big) *big = ramr[i].big;
  if (name) lstrcpynA(name, ramr[i].name, name_len);
  return ramr[i].ptr;
}

/* ---- loading ---- */

static void module_dir(char *out, int len)
{
  char *slash;

  GetModuleFileNameA(NULL, out, (DWORD)len);
  slash = strrchr(out, '\\');
  if (slash) slash[1] = '\0'; else out[0] = '\0';
}

/* Why resolve() found no usable library: 1 no such file in any of the places, 2 a file that Windows would not load (the wrong kind, damaged,
   blocked), 3 a library that is not a libretro core (the functions it must have are missing). */
static int resolve_why;
static char resolve_file[GUI_PATH_LEN];
static DWORD resolve_error;

static int resolve(void)
{
  char path[GUI_PATH_LEN];

  resolve_why = 1;
  resolve_file[0] = '\0';
  resolve_error = 0;
  path[0] = '\0';

  /* In the Plugins folder next to the program, then next to the program itself; under the name of its own size first
     (so the 32-bit and the 64-bit library can share a folder), then the plain name. */
  {
    static const char *const names_fb[] = { sizeof(void *) == 8 ? "fbneo_libretro-64.dll" : "fbneo_libretro-32.dll", "fbneo_libretro.dll" };
    static const char *const names_aw[] = { sizeof(void *) == 8 ? "flycast_libretro-64.dll" : "flycast_libretro-32.dll", "flycast_libretro.dll" };
    const char *const *names = core_aw ? names_aw : names_fb;
    static const char *const dirs[] = { "Plugins\\", "" };
    int i, d;

    for (d = 0; d < 2 && !rt.dll; d++)
    for (i = 0; i < 2 && !rt.dll; i++)
    {
      module_dir(path, sizeof(path));
      if (lstrlenA(path) + 64 >= (int)sizeof(path)) continue;      /* (a program folder too long for the library's name) */
      FBN_CAT(path, dirs[d]);
      FBN_CAT(path, names[i]);
      if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;
      rt.dll = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
      if (!rt.dll && !resolve_error) { resolve_why = 2; resolve_error = GetLastError(); lstrcpynA(resolve_file, path, sizeof(resolve_file)); }
    }
  }
  if (!rt.dll) return 0;
  lstrcpynA(resolve_file, path, sizeof(resolve_file));
  resolve_why = 3;

#define SYM(field, name) do { FARPROC fp_ = GetProcAddress(rt.dll, name); if (!fp_) return 0; memcpy(&rt.field, &fp_, sizeof(fp_)); } while (0)
  SYM(set_environment,           "retro_set_environment");
  SYM(set_video_refresh,         "retro_set_video_refresh");
  SYM(set_audio_sample,          "retro_set_audio_sample");
  SYM(set_audio_sample_batch,    "retro_set_audio_sample_batch");
  SYM(set_input_poll,            "retro_set_input_poll");
  SYM(set_input_state,           "retro_set_input_state");
  SYM(init,                      "retro_init");
  SYM(deinit,                    "retro_deinit");
  SYM(set_controller_port_device, "retro_set_controller_port_device");
  SYM(reset,                     "retro_reset");
  SYM(run,                       "retro_run");
  SYM(serialize_size,            "retro_serialize_size");
  SYM(serialize,                 "retro_serialize");
  SYM(unserialize,               "retro_unserialize");
  SYM(load_game,                 "retro_load_game");
  SYM(unload_game,               "retro_unload_game");
  SYM(get_system_av_info,        "retro_get_system_av_info");
  SYM(get_system_info,           "retro_get_system_info");
  SYM(get_memory_data,           "retro_get_memory_data");
  SYM(get_memory_size,           "retro_get_memory_size");
#undef SYM
  gui_log("%s library: %s", core_aw ? "Flycast" : "FinalBurn Neo", path);
  return 1;
}

static void fail(char *err, int len, const char *text)
{
  if (err && len > 0) lstrcpynA(err, text, len);
}

/* What to tell the player when the library cannot be used: what is wrong and what to do about it. */
static void resolve_failure_text(char *err, int len)
{
  const char *want = core_aw ? (sizeof(void *) == 8 ? "flycast_libretro-64.dll" : "flycast_libretro-32.dll") : (sizeof(void *) == 8 ? "fbneo_libretro-64.dll" : "fbneo_libretro-32.dll");
  const char *name = core_aw ? "Flycast" : "FinalBurn Neo";
  const char *file = strrchr(resolve_file, '\\');
  char text[900], folder[GUI_PATH_LEN];

  module_dir(folder, sizeof(folder));
  FBN_CAT(folder, "Plugins");
  file = file ? file + 1 : resolve_file;
  if (resolve_why == 2)
    wsprintfA(text, "The %s library (%s) could not be loaded: Windows error %lu%s.\n\n"
                    "It may be the wrong kind (this is the %s-bit program: it needs %s), damaged, or blocked by Windows or a security program "
                    "(right-click the file, choose Properties and tick Unblock if it is there). Put it again in the Plugins folder:\n%s",
              name, file, (unsigned long)resolve_error, resolve_error == 193 ? " (not a library for this kind of program)" : "",
              sizeof(void *) == 8 ? "64" : "32", want, folder);
  else if (resolve_why == 3)
    wsprintfA(text, "The file %s in the Plugins folder is not a libretro core this program can use.\n\n"
                    "Put %s (the %s libretro core) in the Plugins folder:\n%s", file, want, name, folder);
  else
    wsprintfA(text, core_aw ? "Atomiswave games are run by Flycast, and its library was not found.\n\n"
                              "Put %s (the libretro build of Flycast, renamed; its name without -64 or -32 is also looked for) in the Plugins folder:\n%s\n\nThen open the game again."
                            : "The games are run by FinalBurn Neo, and its library was not found.\n\n"
                              "Put %s (the libretro build of FinalBurn Neo, renamed) in the Plugins folder:\n%s\n\nThen open the game again.", want, folder);
  fail(err, len, text);
}

/* ---- cheats of an Atomiswave game ----
   The Flycast core has no cheat engine of its own (its libretro cheat calls do nothing), so the program applies them: the cheat file of the game
   (System\fbneo\cheats\<set>.ini, the same format and the same file as for the other games, which Add Cheat of the Cheat Search writes)
       cheat "Name" / default 0 / 0 "Disabled" / 1 "Enabled", <cpu>, <address>, <value byte> [, <cpu>, <address>, <value byte> ...]
   is read when the game starts and each cheat becomes an option of the Cheats window. A cheat that is on writes its bytes into the main RAM (the address is the
   SH-4 one, 0x0C000000 and up; the CPU number is not used) after each run of the core, once the game has had time to start. */
#define AW_MAX_CHEATS 128
#define AW_MAX_VALUES 8
#define AW_MAX_POKES  16
static struct { int opt, nv; struct { int n; unsigned addr[AW_MAX_POKES]; unsigned char val[AW_MAX_POKES]; } v[AW_MAX_VALUES]; } aw_ch[AW_MAX_CHEATS];
static int aw_ch_n;
static unsigned aw_runs;
static unsigned char aw_ch_seen[AW_MAX_CHEATS];      /* (a cheat that was applied once and logged) */
static int aw_ch_logged;

static void aw_cheats_load(const char *set)
{
  char file[GUI_PATH_LEN], line[900], heading[200] = "", name[200] = "";
  static char names[AW_MAX_VALUES][100];
  FILE *fp;
  int num = 0, nopts = 0, def = 0, inentry = 0;

  aw_ch_n = 0;
  if (!set || !set[0] || !fb_cheats_file(set, file, sizeof(file))) return;
  fp = fopen(file, "r");
  if (!fp) return;
  memset(aw_ch, 0, sizeof(aw_ch));
  for (;;)
  {
    char *p;
    int eof = !fgets(line, sizeof(line), fp);

    for (p = line; *p == ' ' || *p == '\t'; p++) ;
    if (eof || !strncmp(p, "cheat \"", 7))
    {
      if (inentry)                                      /* the entry before this line is complete */
      {
        if (nopts == 0 && name[0] && name[0] != ' ') lstrcpynA(heading, name, sizeof(heading));
        else if (nopts > 0 && aw_ch_n < AW_MAX_CHEATS)
        {
          char key[400], desc[620], clean[200];
          int i;

          lstrcpynA(clean, name, sizeof(clean));
          for (i = 0; clean[i]; i++) if (clean[i] == ' ' || clean[i] == '=' || clean[i] == ':' || clean[i] == '#') clean[i] = '_';
          wsprintfA(key, "fbneo-cheat-%d-%s-%s", num, set, clean);
          wsprintfA(desc, "[Cheat][%s] %s%s", set, heading, name);
          if (opt_n < MAX_OPTS)
          {
            aw_ch[aw_ch_n].opt = opt_n;
            aw_ch[aw_ch_n].nv = nopts;
            off_add(key, desc, nopts, names, def, 0);
            aw_ch_n++;
          }
        }
        num++;
      }
      if (eof) break;
      {
        char *q = strchr(p + 7, '"');

        if (q) *q = '\0';
        lstrcpynA(name, p + 7, sizeof(name));
        inentry = 1;
        nopts = 0;
        def = 0;
      }
    }
    else if (inentry && !strncmp(p, "default", 7)) def = atoi(p + 7);
    else if (inentry && p[0] >= '0' && p[0] <= '9')
    {
      char *q = strchr(p, '"'), *e;

      if (q && nopts < AW_MAX_VALUES && aw_ch_n < AW_MAX_CHEATS)        /* (more cheats than the table holds are left out) */
      {
        e = strchr(q + 1, '"');
        if (e)
        {
          char *t = e + 1;
          int n = 0;

          *e = '\0';
          while (*t && n < AW_MAX_POKES)             /* , <cpu>, <address>, <value> repeated */
          {
            char *end;
            unsigned long a, b, c;

            if (*t == ',' || *t == ' ') { t++; continue; }
            if (*t == '\r' || *t == '\n') break;
            a = strtoul(t, &end, 0); if (end == t) break; t = end;
            while (*t == ',' || *t == ' ') t++;
            b = strtoul(t, &end, 0); if (end == t) break; t = end;
            while (*t == ',' || *t == ' ') t++;
            c = strtoul(t, &end, 0); if (end == t) break; t = end;
            (void)a;                                  /* (the CPU: an Atomiswave board has one memory to write to) */
            aw_ch[aw_ch_n].v[nopts].addr[n] = (unsigned)b;
            aw_ch[aw_ch_n].v[nopts].val[n] = (unsigned char)c;
            n++;
          }
          aw_ch[aw_ch_n].v[nopts].n = n;
        }
        lstrcpynA(names[nopts], q + 1, sizeof(names[0]));
        nopts++;
      }
    }
  }
  fclose(fp);
  if (aw_ch_n > 0)
  {
    opts_apply_saved();                               /* the cheats this game had switched on */
    gui_log("Flycast: %d cheat(s) read from the cheat file of %s (the program applies them)", aw_ch_n, set);
  }
}

static void aw_cheats_apply(void)
{
  int i, k;

  if (aw_ch_n == 0 || aw_runs < 360 || ramr_n < 1 || !ramr[0].ptr) return;       /* (not while the game is still starting: the BIOS clears the memory) */
  for (i = 0; i < aw_ch_n; i++)
  {
    int c = aw_ch[i].opt < opt_n ? opts[aw_ch[i].opt].cur : 0;

    if (c < 1 || c >= aw_ch[i].nv) continue;
    for (k = 0; k < aw_ch[i].v[c].n; k++)
    {
      size_t off = (size_t)(aw_ch[i].v[c].addr[k] & 0x00FFFFFFu);

      if (off < ramr[0].len)
      {
        if (aw_ch_logged < 64 && !aw_ch_seen[i])        /* (the first time: what the memory held, to tell a code that does not fit the game from one that is not applied) */
        {
          gui_log("Flycast cheat %d: 0x%08X held %02X, now %02X", i + 1, (unsigned)(aw_ch[i].v[c].addr[k] | 0x0C000000u), ramr[0].ptr[off], aw_ch[i].v[c].val[k]);
          aw_ch_logged++;
        }
        ramr[0].ptr[off] = aw_ch[i].v[c].val[k];
      }
      else if (aw_ch_logged < 64 && !aw_ch_seen[i]) { gui_log("Flycast cheat %d: address 0x%08X is outside the %u bytes of memory", i + 1, (unsigned)aw_ch[i].v[c].addr[k], (unsigned)ramr[0].len); aw_ch_logged++; }
    }
    aw_ch_seen[i] = 1;
  }
}

static int aw_clear_saves;                 /* (below, with fb_restart_clear) */
static void aw_clear_saved_memory(void);

/* Flycast looks for the Atomiswave BIOS in System\dc\awbios.zip. One kept in System (where the BIOS sets of FinalBurn Neo are) is copied there. */
static int aw_bios_ready(char *err, int len)
{
  char a[GUI_PATH_LEN], b[GUI_PATH_LEN], d[GUI_PATH_LEN];

  make_dirs();
  FBN_SNPRINTF(a, "%s\\dc\\awbios.zip", sys_dir);
  FBN_SNPRINTF(b, "%s\\awbios.zip", sys_dir);
  if (GetFileAttributesA(a) != INVALID_FILE_ATTRIBUTES) return 1;
  if (GetFileAttributesA(b) != INVALID_FILE_ATTRIBUTES)
  {
    FBN_SNPRINTF(d, "%s\\dc", sys_dir);
    gui_make_dirs(d);
    if (CopyFileA(b, a, TRUE)) { gui_log("Flycast: awbios.zip copied from System to System\\dc, where the core looks for it"); return 1; }
    gui_log("Flycast: awbios.zip could not be copied to System\\dc (Windows error %lu)", (unsigned long)GetLastError());
  }
  {
    char text[700];

    wsprintfA(text, "Atomiswave games need the Atomiswave BIOS.\n\nPut awbios.zip (not unpacked) in the System folder:\n%s\n\nThen open the game again.", sys_dir);
    fail(err, len, text);
  }
  return 0;
}

/* Flycast draws on the graphics card from the thread that calls it; the program shares its Direct3D 11 context with it, which is only safe when the core
   does not draw from a thread of its own: its "threaded rendering" option is kept off (and out of Game Options), and its internal resolution is the game's own. */
static void aw_force_options(void)
{
  int i, k;

  for (i = 0; i < opt_n; i++)
    if (!strcmp(opts[i].key, "reicast_threaded_rendering"))
    {
      for (k = 0; k < opts[i].nvals; k++)
        if (!strcmp(opts[i].vals[k], "disabled") || !strcmp(opts[i].vals[k], "false")) { opts[i].cur = k; opts[i].user = k; opts[i].def = k; break; }
      opts[i].hidden = 1;
      gui_log("Flycast: threaded rendering is off (the picture is drawn on the program's thread)");
    }
    else if (!strcmp(opts[i].key, "reicast_internal_resolution"))      /* the picture is read back into a frame buffer of 720 x 576: the game's own 640 x 480 */
    {
      for (k = 0; k < opts[i].nvals; k++)
        if (!strcmp(opts[i].vals[k], "640x480")) { opts[i].cur = k; opts[i].user = k; opts[i].def = k; break; }
      opts[i].hidden = 1;
    }
}

int fb_load(const char *path, char *err, int err_len)
{
  struct retro_game_info info;
  struct retro_system_av_info av;
  struct retro_system_info si;
  unsigned i;

  fb_unload();
  fail(err, err_len, "");
  run_rate = 48000;
  core_rot_ccw = 0;
  desc_ports = 0;
  memset(desc_text, 0, sizeof(desc_text));
  opt_offline = 0;
  ram_clear();
  opts_free();
  memset(&fb_gun, 0, sizeof(fb_gun));
  memset(&fb_mouse, 0, sizeof(fb_mouse));
  memset(fb_analog, 0, sizeof(fb_analog));
  {
    const char *sl = strrchr(path, '\\'), *dt;
    int k, n;

    sl = sl ? sl + 1 : path;
    dt = strrchr(sl, '.');
    n = dt ? (int)(dt - sl) : lstrlenA(sl);
    if (n >= (int)sizeof(opt_set)) n = (int)sizeof(opt_set) - 1;
    for (k = 0; k < n; k++) opt_set[k] = (char)((sl[k] >= 'A' && sl[k] <= 'Z') ? sl[k] + 32 : sl[k]);
    opt_set[n] = '\0';
  }
  core_aw = fb_is_atomiswave(opt_set);
  if (core_aw && aw_clear_saves) aw_clear_saved_memory();
  aw_clear_saves = 0;
  hw_on = 0;
  hw_reset_done = 0;
  memset(&hw_cb, 0, sizeof(hw_cb));
  geo_w = geo_h = 0;
  geo_aspect = 0;
  memset(fb_pad, 0, sizeof(fb_pad));
  dev_load();
  fb_cheats_migrate();

  if (core_aw)
  {
    void *dev = NULL, *ctx = NULL, *d3dc = NULL;
    int fl = 0;

    if (!video_d3d11_core_ready(&dev, &ctx, &fl, &d3dc))
    {
      fail(err, err_len, "Atomiswave games are drawn by the Flycast core with Direct3D 11.\n\n"
                         "Choose Direct3D 11 as the renderer (Settings > Video > Renderer, or the Video menu), make sure it is working, and open the game again.");
      return 0;
    }
    if (!aw_bios_ready(err, err_len)) return 0;
  }

  if (!resolve())
  {
    if (rt.dll) { FreeLibrary(rt.dll); rt.dll = NULL; }
    resolve_failure_text(err, err_len);
    return 0;
  }

  if (!veh_handle) veh_handle = AddVectoredExceptionHandler(1, core_exception);

  rt.set_environment(core_environment);
  rt.set_video_refresh(core_video);
  rt.set_audio_sample(core_audio_sample);
  rt.set_audio_sample_batch(core_audio_batch);
  rt.set_input_poll(core_input_poll);
  rt.set_input_state(core_input_state);
  rt.init();
  aw_ch_n = 0;
  aw_runs = 0;
  memset(aw_ch_seen, 0, sizeof(aw_ch_seen));
  aw_ch_logged = 0;
  if (core_aw) { aw_force_options(); aw_cheats_load(opt_set); }

  memset(&si, 0, sizeof(si));
  rt.get_system_info(&si);
  gui_log("%s core: %s %s (extensions %s)", core_aw ? "Flycast" : "FinalBurn Neo", si.library_name ? si.library_name : "?", si.library_version ? si.library_version : "?",
          si.valid_extensions ? si.valid_extensions : "?");

  for (i = 0; i < FB_MAX_PLAYERS; i++) rt.set_controller_port_device(i, dev_libretro(dev_kind[i]));

  memset(log_gun, 0, sizeof(log_gun));       /* (before the game loads: the core writes its "P1 Gun X" lines while it does; they stay for the whole run) */
  memset(&info, 0, sizeof(info));
  info.path = path;       /* the core opens the zip itself (need_fullpath) */

  if (!rt.load_game(&info))
  {
    rt.deinit();
    FreeLibrary(rt.dll);
    memset(&rt, 0, sizeof(rt));
    hw_on = 0;
    if (core_aw)
    {
      fail(err, err_len, "Flycast could not start this Atomiswave game.\n\nThe set may be incomplete or from another version of MAME / Flycast, awbios.zip may be missing or wrong "
                         "(System\\dc), or the core did not accept the Direct3D 11 renderer. Turn on Enable Log and look at the log for what the core said.");
      return 0;
    }
    fail(err, err_len, "FinalBurn Neo could not start this game.\n\nThe set may be incomplete or from another version of FinalBurn Neo, "
                       "its parent set (for a clone) may be missing from the same folder, or it may need a BIOS set (neogeo.zip and the like) in the System folder. "
                       "Turn on Enable Log and look at the log for what the core said.");
    return 0;
  }

  /* A set that is missing files (or is from another version of FinalBurn Neo) does not make the core refuse it: it runs a screen that lists
     what is wrong, and that has no state to save. That screen is shown as it is (it says exactly which files are missing); the program is told. */
  if (core_aw)
  {
    if (!hw_on)                          /* the core did not take the Direct3D 11 context: nothing could be drawn */
    {
      rt.unload_game();
      rt.deinit();
      FreeLibrary(rt.dll);
      memset(&rt, 0, sizeof(rt));
      fail(err, err_len, "Flycast did not accept the Direct3D 11 renderer (see the log), so this game cannot be drawn.\n\nIt may be a version of the core without Direct3D 11.");
      return 0;
    }
    if (hw_cb.context_reset) { hw_cb.context_reset(); hw_reset_done = 1; gui_log("Flycast: the Direct3D 11 context was given to the core"); }
  }
  no_machine = core_aw ? 0 : rt.serialize_size() == 0;
  if (no_machine) gui_log("FinalBurn Neo: the core made no machine of this set (its state has no size): it is incomplete, unknown or from another version");

  if (autogun_on && !dev_explicit[0] && dev_kind[0] == FB_DEV_PAD && (fb_port_devices(0) & FB_DESC_GUN))     /* the core says Player 1 has a light gun: this run only */
  {
    dev_kind[0] = FB_DEV_GUN;
    dev_auto[0] = 1;
    gui_log("FinalBurn Neo: a light gun game: player 1 has a light gun for this run (Settings > Input > Light Gun for Gun Games)");
    gui_notify("Light gun game: Player 1 is a light gun for this run");
  }
  if (core_aw && fb_aw_lightgun(opt_set) && !dev_explicit[0] && dev_kind[0] == FB_DEV_PAD)          /* an Atomiswave light gun game: Player 1 is the gun for this run (never saved) */
  {
    dev_kind[0] = FB_DEV_GUN;
    dev_auto[0] = 1;
    gui_log("Flycast: a light gun game: player 1 has a light gun for this run, with the program's crosshair over the picture");
    gui_notify("Light gun game: Player 1 is a light gun for this run");
  }
  for (i = 0; i < FB_MAX_PLAYERS; i++)           /* (the core knows its controllers only now: asked again) */
    if (dev_kind[i] != FB_DEV_PAD) rt.set_controller_port_device(i, dev_libretro(dev_kind[i]));

  memset(&av, 0, sizeof(av));
  rt.get_system_av_info(&av);
  core_fps = av.timing.fps > 20.0 ? av.timing.fps : 60.0;
  if (av.timing.sample_rate > 8000.0) run_rate = (int)(av.timing.sample_rate + 0.5);
  geo_w = (int)av.geometry.max_width; geo_h = (int)av.geometry.max_height; geo_aspect = av.geometry.aspect_ratio;
  rate_changed = 0;
  loaded = 1;
  ram_fallback();
  state_len_cache = 0;
  state_max_seen = 0;
  if (!restarting) lstrcpynA(last_path, path, sizeof(last_path));
  frames_logged = 0;
  start_blank = 24;
  core_lines = 0;
  {
    static const char *const ids[16] = { "B", "Y", "Select", "Start", "Up", "Down", "Left", "Right", "A", "X", "L", "R", "L2", "R2", "L3", "R3" };
    int pl, k;

    gui_log("%s: the game names the controls of %d player(s)", CORE_LABEL, desc_ports);
    for (pl = 0; pl < desc_ports; pl++)
      for (k = 0; k < 16; k++)
        if (desc_text[pl][k][0]) gui_log("%s: player %d, libretro %s = %s", CORE_LABEL, pl + 1, ids[k], desc_text[pl][k]);
  }
  gui_log("%s game loaded (%d.%03d fps, sample rate %d, picture up to %dx%d, state size %u bytes)", CORE_LABEL, (int)core_fps, (int)(core_fps * 1000.0 + 0.5) % 1000,
          run_rate, geo_w, geo_h, (unsigned)rt.serialize_size());
  return 1;
}

void fb_unload(void)
{
  if (loaded)
  {
    gui_log("FinalBurn Neo: closing the game");
    gui_input_rumble_stop();
    ra_len = 0; ra_bad = 0; ra_mute = 0;
    ram_clear();                       /* (the core's memory goes with the game) */
    if (hw_on && hw_reset_done && hw_cb.context_destroy) hw_cb.context_destroy();
    if (hw_on) video_core_hw_release();
    hw_on = 0;
    hw_reset_done = 0;
    rt.unload_game();
    rt.deinit();
    loaded = 0;
    gui_log("FinalBurn Neo: closed");
  }
  if (rt.dll)
  {
    FreeLibrary(rt.dll);
    memset(&rt, 0, sizeof(rt));
  }
  if (veh_handle) { RemoveVectoredExceptionHandler(veh_handle); veh_handle = NULL; }
  audio_out = NULL;
}

static int core_info_of(const char *const *names, int default_name_len, char *out, int len)
{
  static const char *const dirs[] = { "Plugins\\", "" };
  char path[GUI_PATH_LEN];
  int d, i;

  out[0] = '\0';
  for (d = 0; d < 2; d++)
  for (i = 0; i < 2; i++)
  {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    HMODULE m;
    void (*gsi)(struct retro_system_info *);
    struct retro_system_info si;
    module_dir(path, sizeof(path));
    if (lstrlenA(path) + 64 >= (int)sizeof(path)) continue;
    FBN_CAT(path, dirs[d]);
    FBN_CAT(path, names[i]);
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) continue;
    m = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) continue;
    gsi = (void (*)(struct retro_system_info *))GetProcAddress(m, "retro_get_system_info");
    memset(&si, 0, sizeof(si));
    if (gsi) gsi(&si);
    if (!gsi || !si.library_version) { FreeLibrary(m); continue; }
    _snprintf(out, len - 1, "%s %s", si.library_name ? si.library_name : (default_name_len == 7 ? "Flycast" : "FinalBurn Neo"), si.library_version);
    {                                       /* "v1.0.0.03 261117 GITe0ecdb1": the parts are set apart with dashes */
      char *sp;
      int n = lstrlenA(out);

      for (sp = out + (si.library_name ? lstrlenA(si.library_name) : default_name_len) + 1; *sp && n + 3 < len; sp++)
        if (*sp == ' ') { memmove(sp + 2, sp, lstrlenA(sp) + 1); sp[0] = ' '; sp[1] = '-'; sp += 2; n += 2; }
    }
    out[len - 1] = '\0';
    FreeLibrary(m);                         /* (a count: the core a running game uses stays loaded) */
    return 1;
  }
  return 0;
}

/* The core in the Plugins folder (or beside the program): its version and the date of its file, for the About window. Looks at the library
   without starting a game: it is loaded for a moment (or the one a running game has loaded is asked). Returns 1 with the text in out. */
int fb_core_info(char *out, int len)
{
  static const char *const names[] = { sizeof(void *) == 8 ? "fbneo_libretro-64.dll" : "fbneo_libretro-32.dll", "fbneo_libretro.dll" };

  return core_info_of(names, 13, out, len);
}

/* The same for the Flycast core (the Atomiswave games); 0 when there is none. */
int fb_core_info_flycast(char *out, int len)
{
  static const char *const names[] = { sizeof(void *) == 8 ? "flycast_libretro-64.dll" : "flycast_libretro-32.dll", "flycast_libretro.dll" };

  return core_info_of(names, 7, out, len);
}

int fb_active(void)
{
  return loaded;
}

int fb_no_machine(void)
{
  return loaded && no_machine;
}

/* The game starts again as if the program had just been started (netplay: both PCs begin from the same state): the library is
   let go and loaded again, so nothing of what was played before is left in it. 0 when that did not work (the game is then gone). */
/* A netplay game starts with an empty save folder (Saves\netplay-temp, emptied here): both PCs then start from the same power-on state whatever each
   one saved before, and nothing of the session is written over the real saves. Off again when the game is closed (fb_netplay_saves(0)). */
void fb_netplay_saves(int on)
{
  np_saves = 0;
  if (!on) return;
  make_dirs();
  FBN_SNPRINTF(np_save_dir, "%s\\netplay-temp", save_dir);
  {
    SHFILEOPSTRUCTA op;
    char from[GUI_PATH_LEN + 2];

    memset(from, 0, sizeof(from));
    lstrcpynA(from, np_save_dir, GUI_PATH_LEN);                  /* (double NUL ended) */
    memset(&op, 0, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    SHFileOperationA(&op);
  }
  gui_make_dirs(np_save_dir);
  np_saves = 1;
  gui_log("Netplay: the game starts with an empty save folder (%s)", np_save_dir);
}

/* aw_clear_saves: the next fb_load deletes the saved memory of an Atomiswave game (after the core wrote it as it closed) */

/* Flycast keeps what the game saves (credits, its settings, high scores) in Saves\reicast\<set>.nvmem and .nvmem2 and reads it back when the game loads, a reset included. */
static void aw_clear_saved_memory(void)
{
  char pat[GUI_PATH_LEN], file[GUI_PATH_LEN];
  WIN32_FIND_DATAA fd;
  HANDLE h;

  make_dirs();
  FBN_SNPRINTF(pat, "%s\\reicast\\%s.*", save_dir, opt_set);
  h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) { gui_log("Flycast: no saved memory of %s to clear (%s)", opt_set, pat); return; }
  do
  {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    FBN_SNPRINTF(file, "%s\\reicast\\%s", save_dir, fd.cFileName);
    gui_log("Flycast: saved memory cleared: %s (%s)", file, DeleteFileA(file) ? "deleted" : "not deleted");
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

int fb_restart_clear(void)
{
  int ok;

  aw_clear_saves = core_aw;
  ok = fb_restart();
  aw_clear_saves = 0;
  return ok;
}

int fb_restart(void)
{
  char path[GUI_PATH_LEN], err[900];
  int ok;

  if (!loaded || !last_path[0]) return 0;
  lstrcpynA(path, last_path, sizeof(path));
  restarting = 1;
  ok = fb_load(path, err, sizeof(err));
  restarting = 0;
  return ok;
}

/* A fingerprint of the whole machine (FNV-1a over its state), for the two PCs of a netplay game to compare. */
unsigned long long fb_state_hash(void)
{
  static unsigned char *buf;
  static size_t cap;
  unsigned long long h = 14695981039346656037ULL;
  size_t i, n;

  if (!loaded) return 0;
  n = rt.serialize_size();
  if (n == 0) return 0;
  if (n + 64 > cap)
  {
    free(buf);
    buf = (unsigned char *)malloc(n + 64);
    cap = buf ? n + 64 : 0;
  }
  if (!buf) return 0;
  memset(buf, 0, n);
  if (!rt.serialize(buf, n)) return 0;
  for (i = 0; i < n; i++) { h ^= buf[i]; h *= 1099511628211ULL; }
  return h;
}

int fb_run_frame(short *out, int max_frames)
{
  if (!loaded) return 0;
  if (frames_logged < 3) gui_log("%s: frame %d is being run", CORE_LABEL, ++frames_logged);
  if (frames_logged == 3 && !state_quiet)       /* once: the values of the core options that touch speed and sound */
  {
    static const char *const keys[] = { "fbneo-samplerate", "fbneo-cpu-speed-adjust", "fbneo-sample-interpolation", "fbneo-fm-interpolation", "fbneo-lowpass-filter", "fbneo-fixed-frameskip", "fbneo-frameskip-type", "fbneo-force-60hz" };
    int i, k;

    frames_logged++;
    for (k = 0; k < (int)(sizeof(keys) / sizeof(keys[0])); k++)
      for (i = 0; i < opt_n; i++)
        if (!strcmp(opts[i].key, keys[k])) gui_log("FinalBurn Neo option: %s = %s (default %s)", keys[k], opts[i].vals[opts[i].cur], opts[i].vals[opts[i].def]);
  }

  audio_out = out;
  audio_cap = max_frames;
  audio_got = 0;

  win32_input_update();        /* what the keyboard and the pads say this frame (fb_pad[]) */
  if (abs_cb) abs_cb(true, (unsigned)abs_occupancy, abs_underrun != 0);
  if (ra_n > 0 && !core_aw && ra_ready())
  {
    int i, ok;

    memset(ra_buf, 0, ra_cap);
    ra_mute = 1;
    rt.run();                                          /* the frame the game is really at */
    ss_ctx = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
    ok = rt.serialize(ra_buf, ra_cap) ? 1 : 0;           /* (with the room the buffer has: a state that grew a little still fits) */
    ss_ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;
    if (!ok) { ra_bad = 1; gui_log("FinalBurn Neo: run-ahead is off for this game (its state cannot be saved)"); }
    for (i = 1; ok && i < ra_n; i++) rt.run();         /* ahead, not shown */
    ra_mute = 0;
    if (ok)
    {
      rt.run();                                        /* the frame that is shown */
      ss_ctx = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
      ok = rt.unserialize(ra_buf, ra_cap) ? 1 : 0;
      ss_ctx = RETRO_SAVESTATE_CONTEXT_NORMAL;
      if (!ok) { ra_bad = 1; gui_log("FinalBurn Neo: run-ahead is off for this game (its state was not accepted back)"); }
    }
  }
  else rt.run();
  if (core_aw) { aw_runs++; aw_cheats_apply(); }
  if (opt_restore > 0 && --opt_restore == 0)     /* the machine is up: the player's own values (the cheats) go back */
  {
    int i;

    for (i = 0; i < opt_n; i++) opts[i].cur = opts[i].user;
    opt_dirty = 1;
  }

  audio_out = NULL;
  return audio_got;
}

void fb_reset(void)
{
  if (loaded) rt.reset();
}

double fb_fps(void)
{
  return core_fps;
}

int fb_sample_rate(void) { return run_rate; }
int fb_core_rotation(void) { return (4 - core_rot_ccw) & 3; }      /* the same in quarter turns clockwise */
int fb_take_rate_change(void) { int r = rate_changed; rate_changed = 0; return r; }

void fb_geometry(int *max_w, int *max_h, double *aspect)
{
  if (max_w) *max_w = geo_w;
  if (max_h) *max_h = geo_h;
  if (aspect) *aspect = geo_aspect;
}

size_t fb_state_max(void)
{
  size_t n;

  if (!loaded) return 0;
  n = rt.serialize_size();
  if (n > state_max_seen) state_max_seen = n;
  if (state_len_cache > state_max_seen) state_max_seen = state_len_cache;
  return state_max_seen + 4096;
}

/* Rewind saves and loads a state at every frame: that is not written to the log, and the size is asked of the library once
   (asking runs the whole state through once) and kept while it stays right. */
void fb_state_quiet(int on)
{
  state_quiet = on;
}

int fb_state_save(unsigned char *buf, size_t cap)
{
  size_t n;

  if (!loaded || no_machine || !buf) return 0;
  n = state_quiet && state_len_cache ? state_len_cache : rt.serialize_size();
  if (n == 0 || n > cap) { if (!state_quiet) gui_log("FinalBurn Neo state: size %u does not fit %u", (unsigned)n, (unsigned)cap); return 0; }
  memset(buf, 0, n);
  if (!rt.serialize(buf, n))
  {
    state_len_cache = 0;
    if (!state_quiet) gui_log("FinalBurn Neo state: could not be written");
    return 0;
  }
  state_len_cache = n;
  if (!state_quiet) gui_log("FinalBurn Neo state written (%u bytes)", (unsigned)n);
  return (int)n;
}

int fb_state_load(const unsigned char *buf, size_t len)
{
  int ok;

  rewind_external_load();                  /* (a rewound game is not at the picture that was on show any more, unless the rewind itself is loading) */
  if (!loaded || !buf || len == 0) return 0;
  if (!state_quiet) gui_log("FinalBurn Neo state: loading %u bytes", (unsigned)len);
  ok = rt.unserialize(buf, len) ? 1 : 0;
  if (!state_quiet) gui_log("FinalBurn Neo state: %s", ok ? "loaded" : "not accepted");
  return ok;
}
