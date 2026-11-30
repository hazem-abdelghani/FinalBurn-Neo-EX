/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  main.c -- window, menu handling, ROM lifecycle and the emulation loop.
 *
 *  Emulation runs on the UI thread from a PeekMessage loop rather than on a
 *  worker thread. That trades a little responsiveness while a menu is open
 *  (Windows runs its own modal loop there, which we handle explicitly) for
 *  having no locking anywhere around the framebuffer or the core's state.
 ****************************************************************************/

#include <windows.h>
#include <wincrypt.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <mmsystem.h>

#include "shared.h"
#include "gui.h"
#include "setcheck.h"
#include "resource.h"
#include "theme.h"
#include "recorder.h"
#include "netplay.h"
#include "toolbar.h"
#include "coverart.h"
#include "d3d11_video.h"
#include "shader_chain.h"
#include "fbcore.h"
#include "libretro/libretro.h"
#include <zlib.h>
#include "safecopy.h"

/* Required by main.h / the core (sdl/error.c reads log_error). */
int log_error = 0;
int debug_on  = 0;

HWND      g_hwnd;
HWND      g_status;
HINSTANCE g_inst;

int emu_running;
int emu_paused;

int gui_dpi = 96;         /* the display scale of the main window's monitor (96 = 100%) */

/* The system's display scale, for the start (the window's own is known once it is made, and changes when it moves to another monitor). */
static void dpi_init(void)
{
  typedef UINT (WINAPI *GetDpiForSystem_t)(void);
  GetDpiForSystem_t get_dpi = (GetDpiForSystem_t)GetProcAddress(GetModuleHandleA("user32.dll"), "GetDpiForSystem");

  if (get_dpi) gui_dpi = (int)get_dpi();
  else
  {
    HDC dc = GetDC(NULL);
    if (dc) { gui_dpi = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(NULL, dc); }
  }
  if (gui_dpi < 96) gui_dpi = 96;
}

/* Shared UI font -- the normal system default at 100%; at another display scale, or (when gui.large_ui is on) a version of it made
   bigger (the height times the scale, times 1.5 for the Large interface), applied uniformly rather than guessing a different amount per control.
   One is kept for the scale it was made for (a font that was in use before the scale changed is left alone: controls may still hold it). */
static HFONT ui_font_base(void)
{
  static HFONT scaled_font;
  static int scaled_dpi;
  HFONT stock = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

  if (!gui.large_ui && gui_dpi == 96) return stock;

  if (!scaled_font || scaled_dpi != gui_dpi)
  {
    LOGFONTA lf;
    HFONT f;
    GetObjectA(stock, sizeof(lf), &lf);
    /* lfHeight is conventionally negative (character height, not cell
       height) -- scaling while preserving sign keeps this correct
       regardless of which convention the stock font happens to use. */
    if (gui.large_ui) lf.lfHeight = (LONG)(lf.lfHeight * 1.5);
    lf.lfHeight = MulDiv(lf.lfHeight, gui_dpi, 96);
    lf.lfWidth = 0;                                           /* the width follows the height: a fixed width would squeeze the letters */
    f = CreateFontIndirectA(&lf);
    if (!f) return stock;
    scaled_font = f;
    scaled_dpi = gui_dpi;
  }

  return scaled_font;
}

/* The program's text font: the system one at the style's size (Classic 9 pt; Modern in Segoe UI, a little bigger). */
HFONT gui_get_ui_font(void)
{
  return theme_style_font(ui_font_base());
}

static BOOL CALLBACK dpi_font_child(HWND c, LPARAM unused)
{
  (void)unused;
  RemovePropA(c, "fbnx_basefont");                                  /* (the font it kept was made for the old scale) */
  SendMessage(c, WM_SETFONT, (WPARAM)ui_font_base(), FALSE);
  return TRUE;
}

/* The window moved to a monitor with another display scale: the text and the sizes the program works out follow it. */
static void dpi_changed(HWND hwnd, int dpi)
{
  if (dpi < 96 || dpi == gui_dpi) return;
  gui_dpi = dpi;
  EnumChildWindows(hwnd, dpi_font_child, 0);
  theme_apply_to_window(hwnd);                                     /* the style's font and size on top of it */
  browser_density_changed();
  browser_bars_changed();
}

/* Set only when emu_paused was switched on by losing focus, not by the
   person pressing pause themselves -- distinguishes "resume automatically
   when focus comes back" from "leave a deliberate pause alone". */
static int auto_paused_by_focus;
static int paused_by_pad;          /* the game was paused because Player 1's pad went away: it carries on when a pad is back */
static int pm_open, pm_was_paused, pm_sel;      /* the in-game pause menu */
#define PM_N 8
static const char *pm_items[PM_N] = { "Resume", "Save State", "Load State", "Save Screenshot", "Sound Off", "Fullscreen", "Reset", "Quit" };     /* (the sound item says what choosing it does: pause_menu_labels) */
static int speed_pct = 100;          /* Game Speed: 25 - 400 percent (not saved) */
static int fast_osd_state;           /* the Fast Forward on-screen message last shown (1 = fast) */
static int auto_paused_by_minimize;

static HACCEL g_accel;
static HMENU  g_menu;

/* The menu bar, even while it is detached in fullscreen (settings.c reads the
   options' state from it). */
HMENU gui_main_menu(void) { return g_menu; }

static char rom_path[GUI_PATH_LEN];

/*
 * Filename without directory or extension. Deliberately much shorter than a
 * full path: it gets formatted into window titles, status text and save-file
 * names, and wvsprintf has a hard 1024-byte output limit.
 */
static char rom_base[128];

static int16 soundframe[4096];

static int   in_modal_loop;
static int   menu_stepping;         /* a frame is being run from the timer of an open menu: no state shortcuts or pad hotkeys then (a Stop or a Reset would change the window under the menu); the same while one of the program's own windows is open (pace_depth) */
static int   menu_popups_open;      /* drop-down menus open now (the game waits only while one is) */
static double menu_next_step;       /* the clock time the game may run its next frame at while a menu is open */
static int   menu_loop_active;      /* a menu is open (the loop of the menu bar or of a drop-down is running) */
static int   menu_rebuild_pending;  /* the Style changed while a menu was open: the menu bar is made again when the menu closes */
static int   menu_keyboard_mode;   /* the menu bar was opened with Alt or F10 and is still open: losing the focus to it is not leaving the program */
static double diag_draw;        /* the slowest drawing of a picture in the last second (logged after a change, with Enable Log) */
static int   skip_autosave_once;   /* set by the exit question when "Resume this game next time" is unticked: the game is closed without being kept for Auto Resume */
static int   frames_this_second;
static unsigned long session_frames, session_slow;     /* the game's frames, and those that took more than 25 ms to run (for the log) */

/* 1 once the game that runs has drawn a frame (before that the core's picture size is still the one of the game before it). */
static double session_work_max;                          /* the longest a frame took to run */
static DWORD session_start;                              /* when the game started */
static DWORD fps_tick;
static LARGE_INTEGER perf_freq;
static int list_busy;                 /* a long list is open in a window of the program (Game Options): the game goes on, but its picture is drawn only a few times a second */
static double next_frame_time;

static double next_rewind_time;
static int rewind_bar_ref;       /* frames of history there were when this rewind began: a full bar */
static int    rewind_hit_limit_notified;

/****************************************************************************
 * Paths
 ****************************************************************************/

/* wsprintf with an output size: wsprintfA has none and would write past a
   path buffer when the folders are deep or the names long. */
void gui_snprintf(char *out, int out_len, const char *fmt, ...)
{
  char buf[1024];        /* wvsprintf's own limit */
  va_list ap;

  va_start(ap, fmt);
  wvsprintfA(buf, tr(fmt), ap);
  va_end(ap);
  lstrcpynA(out, buf, out_len);
}

/* The folders beside the program that can be put somewhere else (Settings > General > Data Folders). The name is also the key in the ini file. */
const char *const gui_dir_names[GUI_DIR_N] =
{ "System", "Images", "Languages", "Profiles", "Recordings", "Saves", "Screenshots", "Shaders", "States" };     /* (by name) */

/* Where the program's own folder cannot be written to (Program Files), what it keeps (settings, saves, covers ...) goes to
   %LOCALAPPDATA%\FinalBurn Neo EX instead; the folders it only reads (System, Languages, Plugins, Shaders, Bezels) are still looked for beside the program first. */
int gui_data_in_appdata;                     /* 1: the data folder is the one in %LOCALAPPDATA% */
static char exe_dir[GUI_PATH_LEN];

static int dir_writable(const char *dir)
{
  char t[GUI_PATH_LEN];
  HANDLE h;

  FBN_SNPRINTF(t, "%s\\fbnex-write-test.tmp", dir);
  h = CreateFileA(t, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  CloseHandle(h);
  return 1;
}

/* The folder the program keeps its data in: beside the exe if that can be written to, else the one in %LOCALAPPDATA%. */
static void data_base_choose(char *base, int n)
{
  char app[GUI_PATH_LEN];

  lstrcpynA(exe_dir, base, sizeof(exe_dir));
  if (dir_writable(base)) return;
  if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, NULL, 0, app)) && lstrlenA(app) + 20 < GUI_PATH_LEN)
  {
    FBN_CAT(app, "\\FinalBurn Neo EX");
    CreateDirectoryA(app, NULL);
    if (dir_writable(app)) { lstrcpynA(base, app, n); gui_data_in_appdata = 1; }
  }
}

/* Factory Reset: the settings file in use, and (when that is one of the two usual places) the other usual one too: the one beside the program and the one in
   %LOCALAPPDATA%\\FinalBurn Neo EX, so that no old copy is picked up again later (say when the program folder becomes writable). 0 when the one in use cannot be deleted. */
int gui_delete_settings_files(void)
{
  const char *use = config_ini_path();
  char beside[GUI_PATH_LEN], app[GUI_PATH_LEN], local[GUI_PATH_LEN];
  int standard;

  osd_path("finalburn-neo-ex.ini");                       /* (makes sure the data folder is chosen) */
  gui_snprintf(beside, sizeof(beside), "%s\\finalburn-neo-ex.ini", exe_dir);
  local[0] = '\0';
  if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, app)) && lstrlenA(app) + 40 < GUI_PATH_LEN)
    gui_snprintf(local, sizeof(local), "%s\\FinalBurn Neo EX\\finalburn-neo-ex.ini", app);
  standard = !lstrcmpiA(use, beside) || (local[0] && !lstrcmpiA(use, local));      /* (not a file chosen with --config) */

  if (GetFileAttributesA(use) != INVALID_FILE_ATTRIBUTES && !DeleteFileA(use)) return 0;
  gui_log("Factory Reset: deleted %s", use);
  if (standard)
  {
    const char *other[2] = { beside, local };
    int i;

    for (i = 0; i < 2; i++)
      if (other[i][0] && lstrcmpiA(other[i], use) && GetFileAttributesA(other[i]) != INVALID_FILE_ATTRIBUTES)
      {
        if (DeleteFileA(other[i])) gui_log("Factory Reset: deleted %s", other[i]);
        else gui_log("Factory Reset: %s could not be deleted (error %lu)", other[i], GetLastError());
      }
  }
  return 1;
}

static __thread int osd_default_only;               /* set by osd_path_default(): the chosen folders are left out, for this thread only */

char *osd_path(const char *filename)
{
  /*
   * Rotating buffers: the core occasionally has one path in flight while
   * building the next, and a single static buffer would corrupt both.
   */
  static __thread char slots[4][GUI_PATH_LEN];      /* (one set for each thread: the cover, log and settings threads ask too, and shared slots could be handed to two at once) */
  static __thread int  next;
  static char base[GUI_PATH_LEN];
  static int  base_ready;

  char *out = slots[next];
  next = (next + 1) & 3;

  if (!base_ready)
  {
    char *slash;
    DWORD len = GetModuleFileNameA(NULL, base, sizeof(base) - 1);

    if (len == 0 || len >= sizeof(base) - 1)
    {
      base[0] = '.';
      base[1] = '\0';
    }
    else
    {
      slash = strrchr(base, '\\');
      if (slash) *slash = '\0';
      else FBN_CPY(base, ".");
    }
    data_base_choose(base, (int)sizeof(base));
    base_ready = 1;
  }

  {
    /* The first part of the name is a folder that may have been moved: "Saves\\Arcade\\x.nv" is looked for in the folder chosen for Saves. */
    int i, n = 0;
    while (filename[n] && filename[n] != '\\') n++;
    for (i = 0; i < GUI_DIR_N; i++)
      if (!osd_default_only && gui.dir_path[i][0] && (int)lstrlenA(gui_dir_names[i]) == n && !_strnicmp(filename, gui_dir_names[i], (size_t)n))
      {
        const char *d = gui.dir_path[i];
        if (d[0] && d[1] != ':' && !(d[0] == '\\' && d[1] == '\\'))        /* not a full path: beside the program, not in the current folder */
          gui_snprintf(out, GUI_PATH_LEN, "%s\\%s%s", base, d, filename + n);
        else
          gui_snprintf(out, GUI_PATH_LEN, "%s%s", d, filename + n);
        return out;
      }
  }
  if (gui_data_in_appdata)                       /* a folder the program only reads: the one beside the program, when it has the file (or is itself there) */
  {
    static const char *const read_only[] = { "System", "Languages", "Plugins", "Shaders", "Images\\Bezels" };
    int k;

    for (k = 0; k < (int)(sizeof(read_only) / sizeof(read_only[0])); k++)
    {
      int n = lstrlenA(read_only[k]);
      if (!_strnicmp(filename, read_only[k], (size_t)n) && (filename[n] == '\0' || filename[n] == '\\'))
      {
        gui_snprintf(out, GUI_PATH_LEN, "%s\\%s", exe_dir, filename);
        if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return out;
        break;
      }
    }
  }
  gui_snprintf(out, GUI_PATH_LEN, "%s\\%s", base, filename);
  return out;
}

/* The folder beside the program, whatever has been chosen for it in Settings > General > Data Folders. */
char *osd_path_default(const char *filename)
{
  char *r;

  osd_default_only = 1;
  r = osd_path(filename);
  osd_default_only = 0;
  return r;
}

/* Edit Cheats (the game list's menu): the Cheats window of Tools > Cheats. For a game that is not running nothing is started (as with Game
   Information): the cheats are read from the game's cheat file, and what is chosen is kept for the next time the game starts. */
void emu_edit_cheats(const char *rom_file)
{
  char set[80], file[GUI_PATH_LEN], path[GUI_PATH_LEN];
  const char *sl = strrchr(rom_file, '\\'), *dt;
  int k, n;

  lstrcpynA(path, rom_file, sizeof(path));
  sl = sl ? sl + 1 : path;
  dt = strrchr(sl, '.');
  n = dt ? (int)(dt - sl) : lstrlenA(sl);
  if (n >= (int)sizeof(set)) n = (int)sizeof(set) - 1;
  for (k = 0; k < n; k++) set[k] = (char)((sl[k] >= 'A' && sl[k] <= 'Z') ? sl[k] + 32 : sl[k]);
  set[n] = '\0';

  if (emu_running)
  {
    if (!lstrcmpiA(rom_path, path)) dlg_game_options(g_hwnd, 1);
    else gui_notify("Close the running game first, then use Edit Cheats on %s", set);
    return;
  }
  if (!fb_cheats_file(set, file, sizeof(file)) || !fb_cheats_offline_begin(set))
  {
    fb_cheats_dir(file, sizeof(file));
    gui_make_dirs(file);
    gui_notify("No cheats for %s: put %s.ini (from github.com/finalburnneo/FBNeo-cheats) in %s", set, set, file);
    return;
  }
  dlg_game_options(g_hwnd, 1);
  fb_cheats_offline_end();
}

/* Makes a folder and the ones above it that are missing ("Logs" beside the program, or a chosen place). */
void gui_make_dirs(const char *path)
{
  char tmp[GUI_PATH_LEN];
  char *p;

  lstrcpynA(tmp, path, sizeof(tmp));
  for (p = tmp + (lstrlenA(tmp) > 3 ? 3 : lstrlenA(tmp)); *p; p++)                       /* (past "C:\\" or "\\\\") */
    if (*p == '\\' ) { *p = '\0'; CreateDirectoryA(tmp, NULL); *p = '\\'; }
  CreateDirectoryA(tmp, NULL);
}

static void ensure_dir(const char *name)
{
  gui_make_dirs(osd_path(name));
}

/* A text cut at a number of bytes can end in the middle of a character (UTF-8: 2 to 4 bytes): this takes that half character off. */
void gui_utf8_trim(char *s)
{
  int n = lstrlenA(s), i, need;
  unsigned char c;

  if (n == 0) return;
  i = n - 1;
  while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;                 /* back to the first byte of the last character */
  c = (unsigned char)s[i];
  need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
  if (c >= 0xC0 && n - i < need) s[i] = '\0';
}

static void split_basename(const char *path, char *out, int out_len)
{
  const char *start = path;
  const char *slash = strrchr(path, '\\');
  const char *fwd   = strrchr(path, '/');
  const char *dot;
  int n;

  if (fwd > slash) slash = fwd;
  if (slash) start = slash + 1;

  dot = strrchr(start, '.');
  n = dot ? (int)(dot - start) : (int)strlen(start);
  if (n >= out_len)
  {
    n = out_len - 1;
    while (n > 0 && ((unsigned char)start[n] & 0xC0) == 0x80) n--;      /* (a long name is cut between two characters, not through the middle of one) */
  }

  memcpy(out, start, (size_t)n);
  out[n] = '\0';
}

/****************************************************************************
 * Status bar and notices
 ****************************************************************************/

static char status_persistent[128];
static void record_stop(void);   /* defined with the frame loop below */

/* Netplay: game data saved during a session belongs to a made-up start state
   (fresh backup RAM on both sides), so it is never written over the player's
   real saves. Cleared when a game is loaded or hard-reset from the real saves. */
static int np_no_save;
static int skip_frames_left;     /* Skip Intro: frames still to run at full speed */

static int backup_exists(int k);
static int np_rom_sha_ready;
static unsigned char np_rom_sha[32];

/* Pane 0 while something is going on that the person should always see:
   "[Netplay: ...] [REC 00:12] Running <game>". */
static void status_apply_prefixes(void)
{
  char buf[400];

  if (!g_status) return;
  buf[0] = '\0';

  if (netplay_state() != NP_IDLE)
  {
    FBN_CAT(buf, "[");
    FBN_CAT(buf, netplay_status_text());
    FBN_CAT(buf, "] ");
  }
  if (recorder_active())
  {
    unsigned s = recorder_seconds();
    char t[40];

    if (s >= 3600) wsprintfA(t, "[REC %u:%02u:%02u] ", s / 3600, (s / 60) % 60, s % 60);
    else           wsprintfA(t, "[REC %02u:%02u] ", s / 60, s % 60);
    FBN_CAT(buf, t);
  }
  FBN_CAT(buf, status_persistent);
  SendMessageA(g_status, SB_SETTEXTA, 0, (LPARAM)buf);
}
static DWORD status_transient_until;

/* The baseline message pane 0 should show once any transient message
   above it clears -- "Running <game>" or the browsing prompt. */
void gui_status_persistent(const char *fmt, ...)
{
  char buf[1024];        /* wvsprintf's own limit */
  va_list ap;

  va_start(ap, fmt);
  wvsprintfA(buf, tr(fmt), ap);
  va_end(ap);
  lstrcpynA(status_persistent, buf, sizeof(status_persistent));   /* never overruns */

  status_transient_until = 0;
  if (g_status) SendMessageA(g_status, SB_SETTEXTA, 0, (LPARAM)status_persistent);
}

void gui_status(const char *fmt, ...)
{
  char buf[1024];
  va_list ap;

  va_start(ap, fmt);
  wvsprintfA(buf, tr(fmt), ap);
  va_end(ap);

  /* Transient -- reverts to the persistent baseline on its own after a
     few seconds instead of sitting there until something else happens
     to overwrite it, which was the actual bug: there was no revert path
     at all, so whatever the last one-off message was (e.g. "Audio
     settings saved") just stayed there indefinitely. */
  status_transient_until = GetTickCount() + 4000;
  if (g_status) SendMessageA(g_status, SB_SETTEXTA, 0, (LPARAM)buf);
}

static void status_set_fps(int fps);

void gui_pad_lost(const char *name)
{
  gui_log("Player 1's controller went away: %s", name);
  if (!gui.pause_pad || !emu_running || emu_paused || netplay_active()) return;
  emu_paused = 1;
  gui_input_rumble_stop();
  paused_by_pad = 1;
  auto_paused_by_focus = 0;
  waveout_flush();
  next_frame_time = 0.0;
  gui_update_menu();
  status_set_fps(0);
  gui_notify("Paused: Player 1's controller was disconnected (%s)", name);
}

/* A pad is connected again: a game paused only because Player 1's pad went away carries on. */
void gui_pad_back(const char *name)
{
  if (!paused_by_pad) return;
  paused_by_pad = 0;
  if (!gui.pause_pad || !emu_running || !emu_paused) return;
  gui_diag_start();
  emu_paused = 0;
  next_frame_time = 0.0;
  gui_update_menu();
  gui_notify("Resumed: a controller is connected again (%s)", name && name[0] ? name : "Gamepad");
}

static int notify_count;       /* messages shown so far: a command that showed none gets a generic one */

void gui_notify(const char *fmt, ...)
{
  notify_count++;
  char full[1024];       /* wvsprintf's own limit */
  char buf[256];
  va_list ap;

  va_start(ap, fmt);
  wvsprintfA(full, tr(fmt), ap);
  va_end(ap);
  lstrcpynA(buf, full, sizeof(buf));   /* long names are cut, never overrun */
  gui_log("%s", buf);

  if (gui.osd && emu_running)           /* no game running: the message is for the status bar only (there is no picture to draw it on) */
  {
    char shown[256];
    int i, start = 1;
    /* Title Case: "saved to slot 3" is shown as "Saved to Slot 3" (a, an, the, to, of, in, on, at, by, for, from, and,
       or, as stay small unless they start the message). */
    for (i = 0; buf[i] && i < (int)sizeof(shown) - 1; i++)
    {
      int cap = start && buf[i] >= 'a' && buf[i] <= 'z';
      if (cap && i > 0)
      {
        static const char *const small[] = { "a", "an", "the", "to", "of", "in", "on", "at", "by", "for", "from", "and", "or", "as" };
        int k, n = 0;
        while (buf[i + n] && buf[i + n] != ' ' && buf[i + n] != ')' && buf[i + n] != ',' && buf[i + n] != ':') n++;
        for (k = 0; k < (int)(sizeof(small) / sizeof(small[0])); k++)
          if ((int)lstrlenA(small[k]) == n && !strncmp(buf + i, small[k], (size_t)n)) { cap = 0; break; }
      }
      shown[i] = cap ? (char)(buf[i] - 32) : buf[i];
      start = (buf[i] == ' ' || buf[i] == '(');
    }
    shown[i] = '\0';
    if (i > 56)       /* a long file name: the middle is left out so the message stays within the picture */
    {
      memmove(shown + 27, shown + i - 28, 29);   /* the last 28 characters and the end mark */
      shown[24] = '.'; shown[25] = '.'; shown[26] = '.';
    }
    video_show_notice(shown, (gui.osd_time >= 0 && gui.osd_time < 7 ? gui.osd_time : 2) * 1000 + 1000);
  }
  gui_status("%s", buf);
}

static void status_set_slot(void)
{
  char buf[32];
  if (browser_panel_visible()) { browser_status_count_show(); return; }       /* the game list is shown: that pane holds the game count, not the slot */
  wsprintfA(buf, "Slot %d", gui.state_slot);
  if (g_status) SendMessageA(g_status, SB_SETTEXTA, 1, (LPARAM)buf);
}

/* Lets the browser panel show the game count in the same pane Slot N
   normally occupies -- the slot number means nothing without a ROM
   running anyway, so the two never need the space at the same time. */
static void layout_status(void);
static int status_slot_w;       /* what the game count needs */

/* The width of a text in the status bar's own font. */
static int status_px(const char *text)
{
  HDC dc;
  HFONT f, old = NULL;
  SIZE sz = { 0, 0 };

  if (!g_status) return 0;
  dc = GetDC(g_status);
  if (!dc) return 0;
  f = (HFONT)SendMessage(g_status, WM_GETFONT, 0, 0);
  if (f) old = (HFONT)SelectObject(dc, f);
  GetTextExtentPoint32A(dc, text, lstrlenA(text), &sz);
  if (old) SelectObject(dc, old);
  ReleaseDC(g_status, dc);
  return sz.cx;
}

void gui_status_slot(const char *text)
{
  int w;

  if (!g_status) return;
  w = status_px(text) + DPIS(24);              /* the pane grows to fit the text, whatever the screen's scaling: it was cut off */
  if (w != status_slot_w) { status_slot_w = w; layout_status(); }
  SendMessageA(g_status, SB_SETTEXTA, 1, (LPARAM)text);
}

static int status_last_fps;

static void status_set_fps(int fps)
{
  static char last_buf[32], last_speed[16];
  char buf[32], speed[16];

  status_last_fps = fps;

  speed[0] = '\0';
  if (emu_running && !emu_paused)
  {
    double nominal = emu_frame_rate();      /* the speed as a percentage of the console's own */
    wsprintfA(buf, "%d FPS", fps);
    wsprintfA(speed, "%d%%", nominal > 0 ? (int)(fps * 100.0 / nominal + 0.5) : 100);
  }
  else FBN_CPY(buf, emu_running ? "Paused" : "");

  if (lstrcmpA(buf, last_buf) != 0)
  {
    FBN_CPY(last_buf, buf);
    if (g_status) SendMessageA(g_status, SB_SETTEXTA, 2, (LPARAM)buf);
  }
  if (lstrcmpA(speed, last_speed) != 0)
  {
    FBN_CPY(last_speed, speed);
    if (g_status) SendMessageA(g_status, SB_SETTEXTA, 3, (LPARAM)speed);
  }
}

/*
 * Remembers where the window is so it can reopen there next time. Skipped
 * during fullscreen (that geometry is a full-monitor rect, not a window
 * position) and while minimized (GetWindowRect would just capture the
 * taskbar-parked position, overwriting the last real one for no reason).
 */
static int user_win_w, user_win_h;       /* the outer size of a window the player dragged (0: none) */
static void capture_window_geometry(void)
{
  if (gui.fullscreen) return;
  if (IsIconic(g_hwnd)) return;

  gui.window_maximized = IsZoomed(g_hwnd) ? 1 : 0;

  if (!gui.window_maximized)
  {
    RECT r;
    GetWindowRect(g_hwnd, &r);
    gui.window_x = r.left;
    gui.window_y = r.top;
    if (user_win_w > 0)                              /* the size too, when the player dragged the window to one: it opens like that next time */
    {                                                /* (Window Size in the menu clears it) */
      gui.window_w = user_win_w;
      gui.window_h = user_win_h;
    }
  }
}

static void layout_status(void)
{
  RECT rc;
  int parts[4];

  if (!g_status) return;

  if (gui.large_ui) SendMessage(g_status, SB_SETMINHEIGHT, DPIS(30), 0);     /* (follows the display scale when the window moves) */
  SendMessage(g_status, WM_SIZE, 0, 0);
  GetClientRect(g_hwnd, &rc);

  /* Middle pane widened from its original "Slot N"-only sizing -- it now
     also carries the browser panel's game count, which runs noticeably
     longer ("15 of 934 games", "999+ games found (list capped)"). */
  {
    int w3 = status_px("9999%") + DPIS(24);       /* the speed, in a pane of its own */
    int w2 = status_px("9999 FPS") + DPIS(24);    /* the frame rate */
    int w1 = status_px("Slot 0") + DPIS(24);      /* the slot, or the game count */
    if (w3 < DPIS(60)) w3 = DPIS(60);
    if (w2 < DPIS(70)) w2 = DPIS(70);
    if (w1 < DPIS(150)) w1 = DPIS(150);
    if (status_slot_w > w1) w1 = status_slot_w;
    parts[2] = rc.right - w3;
    parts[1] = parts[2] - w2;
    parts[0] = parts[1] - w1;
  }
  parts[3] = -1;
  if (parts[0] < 0) parts[0] = 0;
  if (parts[1] < parts[0]) parts[1] = parts[0];
  if (parts[2] < parts[1]) parts[2] = parts[1];

  SendMessage(g_status, SB_SETPARTS, 4, (LPARAM)parts);
}

/* Same area video.c's present() renders into -- client area minus the
   status bar, when it's visible. The browser panel occupies exactly this
   region so nothing black shows through around its edges. */
static void get_content_rect(RECT *out)
{
  GetClientRect(g_hwnd, out);
  out->top += browser_toolbar_height();   /* the toolbar is above the picture / the browser */

  if (g_status && IsWindowVisible(g_status))
  {
    RECT sb;
    GetWindowRect(g_status, &sb);
    out->bottom -= (sb.bottom - sb.top);
  }
  if (out->bottom < out->top) out->bottom = out->top;
}

/* Lets browser.c (which can't see the static get_content_rect above)
   trigger a relayout of its own controls -- needed after picking a folder
   from the "Choose Game Folder" button, which switches the panel from that
   button to the normal search+list view without a window resize to
   otherwise trigger it. */
void browser_relayout(void)
{
  RECT content;
  get_content_rect(&content);
  browser_panel_layout(&content);
}

/****************************************************************************
 * Window title
 ****************************************************************************/

/* The name of the running game as the list shows it: its full name (without the (...) and [...] tags when Show Clean Names is on); the set's file name when the list does not know it. */
static void game_display_name(char *out, int out_len)
{
  char hw[8];

  out[0] = '\0';
  if (!emu_running) return;
  browser_game_name_for_path(rom_path, out, out_len, hw, (int)sizeof(hw));
  if (!out[0]) lstrcpynA(out, rom_base, out_len);
}

static void update_title(void)
{
  WCHAR title[600], name[240];
  char shown[240];

  name[0] = 0;
  if (emu_running)
  {
    game_display_name(shown, sizeof(shown));
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, shown, -1, name, 240)) MultiByteToWideChar(CP_ACP, 0, shown, -1, name, 240);
  }

  if (emu_running) wsprintfW(title, L"%s - " APP_NAME_W, name);
  else lstrcpyW(title, APP_NAME_W);
  SetWindowTextW(g_hwnd, title);
  if (emu_running) gui_log("Title bar: %s - " APP_NAME, shown);
}

/****************************************************************************
 * Menu state
 ****************************************************************************/

static int cover_size_index(void);

static void check_radio(HMENU menu, int base, int count, int selected)
{
  CheckMenuRadioItem(menu, base, base + count - 1, base + selected, MF_BYCOMMAND);
}

/* Empties a menu. With the Large interface the items are owner-drawn and each carries a
   malloc'd copy of its text in itemData (see theme.c), which has to be freed
   here or every rebuild leaks it. */
static void clear_menu(HMENU menu)
{
  while (GetMenuItemCount(menu) > 0)
  {
    MENUITEMINFOA mii;

    memset(&mii, 0, sizeof(mii));
    mii.cbSize = sizeof(mii);
    mii.fMask  = MIIM_FTYPE | MIIM_DATA;
    {
      HMENU sub = GetSubMenu(menu, 0);
      if (sub) clear_menu(sub);                     /* its own texts first (the Large interface keeps one for every item) */
    }
    if (GetMenuItemInfoA(menu, 0, TRUE, &mii) && (mii.fType & MFT_OWNERDRAW) && mii.dwItemData)
      { theme_menu_forget(mii.dwItemData); free((void *)mii.dwItemData); }     /* (its picture must not stay for the next text at that address) */
    DeleteMenu(menu, 0, MF_BYPOSITION);
  }
}

static void rebuild_recent_menu(void)
{
  HMENU file_menu = GetSubMenu(g_menu, 0);
  /* The File menu's only submenu is Recent Files; found by that, not by a position that moves. */
  HMENU recent = NULL;
  int i, added = 0;

  for (i = 0; file_menu && i < GetMenuItemCount(file_menu) && !recent; i++)
  {
    recent = GetSubMenu(file_menu, i);
  }

  if (!recent) return;

  clear_menu(recent);

  for (i = 0; i < GUI_RECENT_MAX; i++)
  {
    char label[GUI_PATH_LEN + 64];
    char name[GUI_PATH_LEN];
    char hw[64];

    if (!gui.recent[i][0]) continue;

    {                                               /* the game's full name from the game list (its hardware on the right); a file that is not in the list shows its file name */
      char title[GUI_PATH_LEN];

      browser_game_name_for_path(gui.recent[i], title, sizeof(title), hw, sizeof(hw));
      if (!title[0])
      {
        const char *fn = strrchr(gui.recent[i], '\\'), *fs = strrchr(gui.recent[i], '/');

        if (fs > fn) fn = fs;
        fn = fn ? fn + 1 : gui.recent[i];
        browser_display_name(fn, title, sizeof(title));
      }
      {                                             /* (an & in a game's name is not a menu shortcut: "Sonic & Knuckles") */
        const char *q = title;
        char *o = name;

        for (; *q && o < name + sizeof(name) - 2; q++) { if (*q == '&') *o++ = '&'; *o++ = *q; }
        *o = '\0';
      }
    }

    if (hw[0])
      wsprintfA(label, "%s%d.%s%s\t%s", added + 1 < 10 ? "&" : "", added + 1, added + 1 < 10 ? "     " : "   ", name, hw);      /* after the tab: the right-hand column, where shortcuts go */
    else
      wsprintfA(label, "%s%d.%s%s", added + 1 < 10 ? "&" : "", added + 1, added + 1 < 10 ? "     " : "   ", name);
    AppendMenuA(recent, MF_STRING, (UINT_PTR)(IDM_FILE_RECENT_BASE + i), label);
    added++;
  }

  if (!added)
  {
    AppendMenuA(recent, MF_STRING | MF_GRAYED, (UINT_PTR)IDM_FILE_RECENT_BASE, "(Nothing Yet)");
  }
  else
  {
    AppendMenuA(recent, MF_SEPARATOR, 0, NULL);
    AppendMenuA(recent, MF_STRING, (UINT_PTR)IDM_FILE_RECENT_CLEAR, "&Clear Recent Files");
  }

  if (theme_menus_owner()) theme_ownerdraw_menu(recent);

  DrawMenuBar(g_hwnd);
}

/* Room reserved for filter entries: IDM_VIDEO_FILTER_BASE .. +95. The menu
   command for entry i is IDM_VIDEO_FILTER_BASE + i, where i is the filter's
   index in filters.c's table. */
#define FILTER_MENU_MAX 96

/* Finds the "Video" top-level menu by what's actually in it (a known,
   always-direct-child item) rather than by position -- a hardcoded
   position here is exactly the same fragility find_render_filter_menu
   already works around one level down, and broke the same way when
   the View menu was inserted before Video, shifting its position. */
static HMENU find_video_menu(void)
{
  int i, count = GetMenuItemCount(g_menu);

  for (i = 0; i < count; i++)
  {
    HMENU sub = GetSubMenu(g_menu, i);
    if (sub && GetMenuState(sub, IDM_VIDEO_FULLSCREEN, MF_BYCOMMAND) != (UINT)-1) return sub;
  }
  return NULL;
}

/* Finds "Render Filter" by what's actually in it (its first item's command
   ID never changes) rather than by position -- a hardcoded position here
   broke silently the last time an item got added above it in the Video
   menu, and rebuilt the wrong submenu's contents without any error. */
static HMENU find_render_filter_menu(HMENU video_menu)
{
  int i, count = GetMenuItemCount(video_menu);

  for (i = 0; i < count; i++)
  {
    HMENU sub = GetSubMenu(video_menu, i);
    if (sub && GetMenuItemID(sub, 0) == (UINT)IDM_VIDEO_FILTER_NONE) return sub;
  }
  return NULL;
}

/* The marks of the render filters, put right in the menu that is there (the menu is open, and made again it would be pulled from under the pointer). */
static void filter_marks_walk(HMENU m, int current, int count)
{
  int n = GetMenuItemCount(m), i;

  for (i = 0; i < n; i++)
  {
    HMENU sub = GetSubMenu(m, i);
    UINT id;
    int on;

    if (sub) { filter_marks_walk(sub, current, count); continue; }
    id = GetMenuItemID(m, i);
    if (id == (UINT)IDM_VIDEO_FILTER_NONE) on = (current < 0 || current >= count);
    else if (id >= (UINT)IDM_VIDEO_FILTER_BASE && id < (UINT)(IDM_VIDEO_FILTER_BASE + FILTER_MENU_MAX)) on = ((int)id - IDM_VIDEO_FILTER_BASE == current);
    else continue;
    if (on) CheckMenuRadioItem(m, (UINT)i, (UINT)i, (UINT)i, MF_BYPOSITION);
    else    CheckMenuItem(m, (UINT)i, MF_BYPOSITION | MF_UNCHECKED);
  }
}

static void rebuild_filter_menu(void)
{
  HMENU video_menu = find_video_menu();
  HMENU filters = video_menu ? find_render_filter_menu(video_menu) : NULL;
  int current, count, i;

  if (!filters) return;

  if (menu_loop_active)                      /* a menu is open (the Video menu stays open after a choice): only the marks change */
  {
    filter_marks_walk(filters, video_filter_current(), video_filter_count());
    return;
  }

  clear_menu(filters);

  current = video_filter_current();
  count   = video_filter_count();
  if (count > FILTER_MENU_MAX) count = FILTER_MENU_MAX;

  AppendMenuA(filters, MF_STRING, (UINT_PTR)IDM_VIDEO_FILTER_NONE, "None");

  if (count > 0)
  {
    /* Sorted by name, the families in a sub-menu of their own (and the families sorted among the filters that have none, by the name of the family);
       a filter with no family of its own is listed directly. The members of a family come in the order of the table in filters.c, which is by name. */
    HMENU groups[24];
    const char *gname[24];
    struct { const char *name; int group, filter; } top[FILTER_MENU_MAX + 24];
    int ng = 0, nt = 0, k, j;

    AppendMenuA(filters, MF_SEPARATOR, 0, NULL);
    for (i = 0; i < count; i++)
    {
      const char *g = video_filter_group(i);

      if (g)
      {
        for (k = 0; k < ng; k++) if (!lstrcmpA(gname[k], g)) break;
        if (k == ng && ng < 24)
        {
          groups[ng] = CreatePopupMenu();
          gname[ng] = g;
          top[nt].name = g; top[nt].group = ng; top[nt].filter = -1; nt++;
          ng++;
        }
        if (k < ng) { AppendMenuA(groups[k], MF_STRING, (UINT_PTR)(IDM_VIDEO_FILTER_BASE + i), video_filter_name(i)); continue; }
      }
      top[nt].name = video_filter_name(i); top[nt].group = -1; top[nt].filter = i; nt++;
    }
    for (k = 1; k < nt; k++)                                   /* (a few dozen entries: a plain insertion sort) */
    {
      typeof(top[0]) t = top[k];

      for (j = k - 1; j >= 0 && lstrcmpiA(top[j].name, t.name) > 0; j--) top[j + 1] = top[j];
      top[j + 1] = t;
    }
    for (k = 0; k < nt; k++)
    {
      if (top[k].group >= 0) AppendMenuA(filters, MF_POPUP | MF_STRING, (UINT_PTR)groups[top[k].group], top[k].name);
      else AppendMenuA(filters, MF_STRING, (UINT_PTR)(IDM_VIDEO_FILTER_BASE + top[k].filter), top[k].name);
    }

    for (k = 0; k < ng; k++)
      if (current >= 0 && current < count)
        CheckMenuRadioItem(groups[k], (UINT)(IDM_VIDEO_FILTER_BASE + current), (UINT)(IDM_VIDEO_FILTER_BASE + current), (UINT)(IDM_VIDEO_FILTER_BASE + current), MF_BYCOMMAND);      /* (a dot, not a check mark: one filter is on) */
  }

  if (current < 0 || current >= count)
  {
    CheckMenuRadioItem(filters, IDM_VIDEO_FILTER_NONE, IDM_VIDEO_FILTER_NONE, IDM_VIDEO_FILTER_NONE, MF_BYCOMMAND);
  }
  else
  {
    CheckMenuRadioItem(filters, (UINT)(IDM_VIDEO_FILTER_BASE + current), (UINT)(IDM_VIDEO_FILTER_BASE + current), (UINT)(IDM_VIDEO_FILTER_BASE + current), MF_BYCOMMAND);
  }

  if (theme_menus_owner()) theme_ownerdraw_menu(filters);

  DrawMenuBar(g_hwnd);
}

/* Finds the "Select State Slot" submenu by the first command ID it holds, rather
   than by position or by which top-level menu it lives in, so moving it
   between menus (it used to be under File, now Emulation) doesn't break
   this. */
/* Which of the three slot lists (Select / Load from / Save to) this menu is: the command it starts with, or 0. */
static int slot_menu_base(HMENU m)
{
  UINT first;
  if (!m || GetMenuItemCount(m) < 1) return 0;
  first = GetMenuItemID(m, 0);
  if (first == (UINT)IDM_FILE_SLOT_BASE || first == (UINT)IDM_FILE_LOADSLOT_BASE || first == (UINT)IDM_FILE_SAVESLOT_BASE) return (int)first;
  return 0;
}

static HMENU find_slot_menu_in(HMENU menu, int base)
{
  int i, count = GetMenuItemCount(menu);

  for (i = 0; i < count; i++)
  {
    HMENU sub = GetSubMenu(menu, i), found;
    if (!sub) continue;
    if (slot_menu_base(sub) == base) return sub;
    found = find_slot_menu_in(sub, base);
    if (found) return found;
  }
  return NULL;
}

static HMENU find_slot_menu(int base)
{
  return find_slot_menu_in(g_menu, base);
}

/* Sets an item's text. With large_ui the menu is owner-drawn and paints
   from the string stored in itemData (see theme.c), so that has to be
   replaced too or the old text would keep showing. */
static void menu_set_text(HMENU menu, UINT id, const char *text)
{
  MENUITEMINFOA mii;

  memset(&mii, 0, sizeof(mii));
  mii.cbSize = sizeof(mii);
  mii.fMask  = MIIM_FTYPE | MIIM_DATA;
  if (!GetMenuItemInfoA(menu, id, FALSE, &mii)) return;

  if (mii.fType & MFT_OWNERDRAW)
  {
    char *stored = (char *)malloc((size_t)lstrlenA(text) + 1);
    if (!stored) return;
    lstrcpyA(stored, text);
    theme_menu_text_moved(mii.dwItemData, (ULONG_PTR)stored);       /* (its picture goes with it) */
    if (mii.dwItemData) free((void *)mii.dwItemData);
    mii.fMask      = MIIM_FTYPE | MIIM_DATA;                          /* (the type again: the menu measures its items anew for the longer text) */
    mii.dwItemData = (ULONG_PTR)stored;
  }
  else
  {
    mii.fMask      = MIIM_STRING;
    mii.dwTypeData = (LPSTR)text;
  }
  SetMenuItemInfoA(menu, id, FALSE, &mii);
}

/* "Slot 0 - hh:mm:ss  DD/MM/YYYY" for each slot that holds a save. */
static void update_slot_menu_labels(HMENU slot_menu, int base)
{
  int i;

  if (!slot_menu) return;

  for (i = 0; i < GUI_SLOT_MAX; i++)
  {
    char path[GUI_PATH_LEN], stamp[32], label[64];

    if (!emu_running)
    {
      wsprintfA(label, "Slot &%d", i);
    }
    else
    {
      state_path(i, path, sizeof(path));
      if (state_file_time(path, stamp, sizeof(stamp)))
        wsprintfA(label, "Slot &%d - %s", i, stamp);
      else
        wsprintfA(label, "Slot &%d - Empty", i);
    }
    {
      char keys[64];
      hotkey_menu_keys(base + i, keys, sizeof(keys));
      if (keys[0] && lstrlenA(label) + lstrlenA(keys) + 2 < (int)sizeof(label)) { FBN_CAT(label, "\t"); FBN_CAT(label, keys); }
    }
    menu_set_text(slot_menu, base + i, label);
    if (base == IDM_FILE_LOADSLOT_BASE)      /* nothing to load from an empty slot */
    {
      int has = 0;
      if (emu_running) { state_path(i, path, sizeof(path)); has = state_file_time(path, stamp, sizeof(stamp)); }
      EnableMenuItem(slot_menu, base + i, MF_BYCOMMAND | (has ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
    }
    else if (base == IDM_FILE_SAVESLOT_BASE)
      EnableMenuItem(slot_menu, base + i, MF_BYCOMMAND | (emu_running ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  }
}

int gui_game_running(void) { return emu_running; }

/* A submenu whose items are all grayed is grayed itself (Record, with no game running). Returns 1 when every item of `menu` is. */
static int menu_autogray(HMENU menu)
{
  int i, n = GetMenuItemCount(menu), items = 0, usable = 0;

  for (i = 0; i < n; i++)
  {
    MENUITEMINFOA mii;
    HMENU sub = GetSubMenu(menu, i);

    ZeroMemory(&mii, sizeof(mii));
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_FTYPE | MIIM_STATE;
    if (!GetMenuItemInfoA(menu, (UINT)i, TRUE, &mii) || (mii.fType & MFT_SEPARATOR)) continue;
    items++;
    if (sub)
    {
      int all = menu_autogray(sub);
      EnableMenuItem(menu, (UINT)i, MF_BYPOSITION | (all ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED));
      if (!all) usable++;
    }
    else if (!(mii.fState & (MFS_GRAYED | MFS_DISABLED))) usable++;
  }
  return items > 0 && usable == 0;
}

/* The rate the sound device is opened at: the core's rate, but a rate within 1 % of a standard one (the core makes 47995 Hz for a
   59.18 fps Neo Geo game) is opened as that standard rate. The sound is played a hundredth of a percent off, which nobody hears, and the
   device (and Windows' own rate converter) never has to take an odd rate, and a game that starts does not reopen a stream that already runs
   at 48000. */
static int run_rate_now(void)
{
  static const int std_rates[] = { 48000, 44100, 32000, 22050, 11025 };
  int r = fb_active() && fb_sample_rate() > 0 ? fb_sample_rate() : 48000, i;

  for (i = 0; i < (int)(sizeof(std_rates) / sizeof(std_rates[0])); i++)
    if (r >= std_rates[i] - std_rates[i] / 100 && r <= std_rates[i] + std_rates[i] / 100) return std_rates[i];
  return r;
}

static void apply_clean_window(void);
static int clean_window;         /* (see below) */

void gui_update_menu(void)
{
  UINT rom_state = emu_running ? MF_ENABLED : (MF_GRAYED | MF_DISABLED);
  UINT browsing_state = emu_running ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED;

  if (!g_menu) return;

  EnableMenuItem(g_menu, IDM_VIEW_LIST, MF_BYCOMMAND | browsing_state);
  EnableMenuItem(g_menu, IDM_VIEW_GRID, MF_BYCOMMAND | browsing_state);
  {
    /* The whole Game List menu is for the list, which is not showing while a game runs. */
    static const int ids[] = { IDM_VIEW_DENSITY_BASE, IDM_VIEW_DENSITY_BASE + 1, IDM_VIEW_DENSITY_BASE + 2, IDM_VIEW_COL_FAV,
      IDM_VIEW_COL_BASE, IDM_VIEW_COL_BASE + 1, IDM_VIEW_COL_EXTRA, IDM_VIEW_COL_EXTRA + 1, IDM_VIEW_COL_EXTRA + 2, IDM_VIEW_COL_EXTRA + 3, IDM_VIEW_COL_EXTRA + 4, IDM_VIEW_COL_EXTRA + 5,
      IDM_VIEW_FAVONLY, IDM_VIEW_SORT_RECENT, IDM_VIEW_CLEANNAMES, IDM_VIEW_HIDEINCOMPLETE, IDM_VIEW_GROUPCLONES, IDM_VIEW_GRIDLINES, IDM_VIEW_GROUPCONSOLE, IDM_VIEW_LETTERSTRIP };
    size_t gi;
    int k;
    for (gi = 0; gi < sizeof(ids) / sizeof(ids[0]); gi++) EnableMenuItem(g_menu, ids[gi], MF_BYCOMMAND | browsing_state);
    /* The grid's cover sizes: only with the grid view chosen (and no game running). */
    for (k = 0; k < 7; k++)
      EnableMenuItem(g_menu, IDM_SET_COVERSIZE_BASE + k, MF_BYCOMMAND | (gui.browser_grid_view ? browsing_state : (MF_GRAYED | MF_DISABLED)));
  }

  EnableMenuItem(g_menu, IDM_EMU_STOP, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_FILE_ROMINFO, MF_BYCOMMAND | ((!emu_running && browser_has_selection()) ? MF_ENABLED : rom_state));
  EnableMenuItem(g_menu, IDM_EMU_SPEEDDOWN, MF_BYCOMMAND | rom_state);       /* Game Speed: only while a game runs */
  EnableMenuItem(g_menu, IDM_EMU_SPEEDRESET, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_EMU_SPEEDUP, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_FILE_SAVESTATE, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_FILE_LOADSTATE, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_EMU_UNDOSAVE, MF_BYCOMMAND |
                 ((emu_running && emu_can_undo_save()) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  EnableMenuItem(g_menu, IDM_EMU_UNDOLOAD, MF_BYCOMMAND |
                 ((emu_running && emu_can_undo_load()) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  EnableMenuItem(g_menu, IDM_FILE_STATEMGR, MF_BYCOMMAND | rom_state);
  {
    int b;
    for (b = 0; b < 3; b++)
      EnableMenuItem(g_menu, IDM_FILE_LOADBACKUP_BASE + b, MF_BYCOMMAND | ((emu_running && !netplay_active() && backup_exists(b)) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  }
  EnableMenuItem(g_menu, IDM_FILE_LOADSTATEFILE, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_FILE_SAVESTATEFILE, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_FILE_SCREENSHOT, MF_BYCOMMAND | rom_state);
  {
    int rec = recorder_active();

    EnableMenuItem(g_menu, IDM_FILE_REC_VIDEO,
                   MF_BYCOMMAND | ((emu_running && (rec == REC_NONE || rec == REC_VIDEO)) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
    EnableMenuItem(g_menu, IDM_FILE_REC_AUDIO,
                   MF_BYCOMMAND | ((emu_running && (rec == REC_NONE || rec == REC_AUDIO)) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
    EnableMenuItem(g_menu, IDM_FILE_REC_GIF,
                   MF_BYCOMMAND | ((emu_running && (rec == REC_NONE || rec == REC_GIF)) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
    CheckMenuItem(g_menu, IDM_FILE_REC_GIF, MF_BYCOMMAND | (rec == REC_GIF ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(g_menu, IDM_FILE_REC_STOP,
                   MF_BYCOMMAND | ((rec != REC_NONE) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
    CheckMenuItem(g_menu, IDM_FILE_REC_VIDEO, MF_BYCOMMAND | (rec == REC_VIDEO ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_menu, IDM_FILE_REC_AUDIO, MF_BYCOMMAND | (rec == REC_AUDIO ? MF_CHECKED : MF_UNCHECKED));
  }
  EnableMenuItem(g_menu, IDM_TOOLS_NETPLAY,
                 MF_BYCOMMAND | ((emu_running && netplay_state() == NP_IDLE) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  EnableMenuItem(g_menu, IDM_TOOLS_NETPLAY_STOP,
                 MF_BYCOMMAND | (netplay_state() != NP_IDLE ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  EnableMenuItem(g_menu, IDM_EMU_PAUSE, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_EMU_RESET, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_EMU_RESET_CLEAR, MF_BYCOMMAND | ((emu_running && fb_core_is_flycast() && !netplay_active()) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));      /* (an Atomiswave game only) */
  EnableMenuItem(g_menu, IDM_EMU_CHEATS, MF_BYCOMMAND | ((!emu_running && browser_has_selection()) ? MF_ENABLED : rom_state));
  EnableMenuItem(g_menu, IDM_VIDEO_FULLSCREEN, MF_BYCOMMAND | rom_state);

  CheckMenuItem(g_menu, IDM_EMU_PAUSE,
                MF_BYCOMMAND | (emu_paused ? MF_CHECKED : MF_UNCHECKED));

  update_slot_menu_labels(find_slot_menu(IDM_FILE_SLOT_BASE), IDM_FILE_SLOT_BASE);
  update_slot_menu_labels(find_slot_menu(IDM_FILE_LOADSLOT_BASE), IDM_FILE_LOADSLOT_BASE);
  update_slot_menu_labels(find_slot_menu(IDM_FILE_SAVESLOT_BASE), IDM_FILE_SAVESLOT_BASE);
  check_radio(g_menu, IDM_FILE_SLOT_BASE, GUI_SLOT_MAX, gui.state_slot);
  check_radio(g_menu, IDM_VIEW_DENSITY_BASE, 3, gui.row_density);
  check_radio(g_menu, IDM_SET_FSMODE_BASE, 2, gui.fs_exclusive);
  { int k; for (k = 0; k < 3; k++) EnableMenuItem(g_menu, IDM_VIEW_DENSITY_BASE + k, MF_BYCOMMAND | ((emu_running || gui.browser_grid_view) ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED)); }
  check_radio(g_menu, IDM_EMU_REWINDMEM_BASE, 5, gui.rewind_memory);

  CheckMenuItem(g_menu, IDM_INPUT_GUNCURSOR,
                MF_BYCOMMAND | (config.gun_cursor[0] ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_EMU_PAUSE_UNFOCUSED,
                MF_BYCOMMAND | (gui.pause_on_focus_loss ? MF_CHECKED : MF_UNCHECKED));

  check_radio(g_menu, IDM_VIEW_LIST, 2, gui.browser_grid_view);
  check_radio(g_menu, IDM_SET_COVERSIZE_BASE, 7, cover_size_index());
  check_radio(g_menu, IDM_SET_TBSIZE_BASE, 3, gui.toolbar_size);
  {
    int c;
    for (c = 0; c < 2; c++)
      CheckMenuItem(g_menu, IDM_VIEW_COL_BASE + c,
                    MF_BYCOMMAND | ((c == 0 || !browser_column_hidden(c)) ? MF_CHECKED : MF_UNCHECKED));
    EnableMenuItem(g_menu, IDM_VIEW_COL_BASE, MF_BYCOMMAND | MF_GRAYED);   /* Name is always shown */
    CheckMenuItem(g_menu, IDM_VIEW_COL_FAV, MF_BYCOMMAND | (browser_column_hidden(2) ? MF_UNCHECKED : MF_CHECKED));   /* the star column is 2, Genre 3 */
    for (c = 0; c < 6; c++)
      CheckMenuItem(g_menu, IDM_VIEW_COL_EXTRA + c, MF_BYCOMMAND | (browser_column_hidden(3 + c) ? MF_UNCHECKED : MF_CHECKED));
    /* The columns only exist in the list view: gray while the grid is shown. */
    {
      static const int col_ids[] = { IDM_VIEW_COL_FAV, IDM_VIEW_COL_BASE + 1, IDM_VIEW_COL_EXTRA, IDM_VIEW_COL_EXTRA + 1, IDM_VIEW_COL_EXTRA + 2, IDM_VIEW_COL_EXTRA + 3, IDM_VIEW_COL_EXTRA + 4, IDM_VIEW_COL_EXTRA + 5 };
      int k;
      for (k = 0; k < 8; k++)
        EnableMenuItem(g_menu, col_ids[k], MF_BYCOMMAND | ((gui.browser_grid_view || emu_running) ? MF_GRAYED : MF_ENABLED));
    }
  }
  CheckMenuItem(g_menu, IDM_VIEW_SORT_RECENT, MF_BYCOMMAND | (gui.recent_mode ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_TOOLS_MOVIE_REC, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_TOOLS_MOVIE_PLAY, MF_BYCOMMAND | rom_state);
  EnableMenuItem(g_menu, IDM_TOOLS_MOVIE_STOP, MF_BYCOMMAND | rom_state);
  CheckMenuItem(g_menu, IDM_VIEW_GROUPCONSOLE, MF_BYCOMMAND | (gui.group_console ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_LETTERSTRIP, MF_BYCOMMAND | (gui.letter_strip ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_GRIDLINES, MF_BYCOMMAND | (gui.browser_gridlines ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_VIEW_GRIDLINES, MF_BYCOMMAND | ((gui.browser_grid_view || emu_running) ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED));
  CheckMenuItem(g_menu, IDM_VIEW_CLEANNAMES, MF_BYCOMMAND | (gui.clean_names ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_HIDEINCOMPLETE, MF_BYCOMMAND | (gui.hide_incomplete ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_TOOLS_GAMEOPT, MF_BYCOMMAND | ((emu_running && fb_option_count() > 0) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  EnableMenuItem(g_menu, IDM_EMU_CHEATS, MF_BYCOMMAND | (emu_running ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  EnableMenuItem(g_menu, IDM_TOOLS_RAMSEARCH, MF_BYCOMMAND | ((emu_running && netplay_state() == NP_IDLE) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  CheckMenuItem(g_menu, IDM_INPUT_TWOMICE, MF_BYCOMMAND | (gui_input_two_mice_active() ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_INPUT_FOURWAY, MF_BYCOMMAND | (gui.four_way ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_INPUT_ANALOG, MF_BYCOMMAND | (gui.analog_sticks ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_INPUT_PERGAME, MF_BYCOMMAND | (gui_pergame_active() ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_HELP_COREUPDATE, MF_BYCOMMAND | (emu_running ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED));      /* (the core is in use while a game runs) */
  EnableMenuItem(g_menu, IDM_INPUT_PERGAME, MF_BYCOMMAND | (emu_running ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  CheckMenuItem(g_menu, IDM_VIEW_GROUPCLONES, MF_BYCOMMAND | (gui.group_clones ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_FAVONLY, MF_BYCOMMAND | (browser_favorites_only() ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_VIEW_FAVONLY, MF_BYCOMMAND | (emu_running ? MF_GRAYED : MF_ENABLED));
  CheckMenuItem(g_menu, IDM_VIEW_TOOLBAR, MF_BYCOMMAND | (gui.hide_toolbar ? MF_UNCHECKED : MF_CHECKED));
  CheckMenuItem(g_menu, IDM_OPT_TBLABELS, MF_BYCOMMAND | (gui.toolbar_labels ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_FSTOOLBAR, MF_BYCOMMAND | (gui.fullscreen_toolbar ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_SEARCHBAR, MF_BYCOMMAND | (browser_search_shown() ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_STATUSBAR, MF_BYCOMMAND | (gui.hide_statusbar ? MF_UNCHECKED : MF_CHECKED));
  CheckMenuItem(g_menu, IDM_VIEW_FILTERBAR, MF_BYCOMMAND | (gui.hide_filterbar ? MF_UNCHECKED : MF_CHECKED));
  /* The search and filter bars belong to the ROM browser: nothing to switch while a game runs. */
  EnableMenuItem(g_menu, IDM_VIEW_SEARCHBAR, MF_BYCOMMAND | (emu_running ? MF_GRAYED : MF_ENABLED));
  EnableMenuItem(g_menu, IDM_VIEW_FILTERBAR, MF_BYCOMMAND | (emu_running ? MF_GRAYED : MF_ENABLED));
  browser_toolbar_update();
  check_radio(g_menu, IDM_VIDEO_SCALE_BASE, 10, gui.scale - 1);
  check_radio(g_menu, IDM_VIDEO_ASPECT_BASE, 4, gui.aspect);
  check_radio(g_menu, IDM_VIDEO_ROTATE_BASE, 4, gui.rotation);

  CheckMenuItem(g_menu, IDM_VIDEO_FULLSCREEN,
                MF_BYCOMMAND | (gui.fullscreen ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIDEO_FULLSCREEN_START,
                MF_BYCOMMAND | (gui.fullscreen_on_load ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIDEO_ALWAYS_ON_TOP,
                MF_BYCOMMAND | (gui.always_on_top ? MF_CHECKED : MF_UNCHECKED));
  check_radio(g_menu, IDM_VIDEO_FILTER_MODE_BASE, 5, gui.smooth);
  CheckMenuItem(g_menu, IDM_INPUT_BACKGROUND,
                MF_BYCOMMAND | (gui.background_input ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIDEO_FLICKER,
                MF_BYCOMMAND | (gui.flicker_blend ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIDEO_DITHER,
                MF_BYCOMMAND | (gui.dither_smooth ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIDEO_BRIGHTEN,
                MF_BYCOMMAND | (gui.brighten ? MF_CHECKED : MF_UNCHECKED));
  check_radio(g_menu, IDM_VIDEO_RENDERER_BASE, 4, gui.renderer);
  CheckMenuItem(g_menu, IDM_VIDEO_VSYNC,
                MF_BYCOMMAND | (gui.vsync ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIDEO_VRR, MF_BYCOMMAND | (gui.vrr ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_VIDEO_VSYNC, MF_BYCOMMAND | ((gui.vrr && RENDERER_IS_DX(gui.renderer) && video_dx_vrr_active()) ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED));      /* (VSync is not used while the display follows the game: it keeps its tick) */
  EnableMenuItem(g_menu, IDM_VIDEO_VRR, MF_BYCOMMAND | (RENDERER_IS_DX(gui.renderer) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));       /* (only the Direct3D 11 and 12 renderers have it) */
  { int k; for (k = 0; k < 5; k++)         /* (a shader scales the picture itself: the Scaling Filter is not used while one runs) */
      EnableMenuItem(g_menu, IDM_VIDEO_FILTER_MODE_BASE + k, MF_BYCOMMAND | (gui_shader_scales() ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED)); }
  if (!gui_shader_scales())
  EnableMenuItem(g_menu, IDM_VIDEO_FILTER_MODE_BASE + 4, MF_BYCOMMAND | (gui.renderer != RENDERER_GDI ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));       /* Bicubic is a pixel shader: Direct3D 9 and 11 have it, the classic renderer does not */
  check_radio(g_menu, IDM_VIDEO_SCANLINE_BASE, 5, gui.scanline_pct / 25);
  check_radio(g_menu, IDM_VIDEO_THEME_BASE, THEME_COUNT, gui_theme_for_ini());
  check_radio(g_menu, IDM_SET_STYLE_BASE, 2, gui_style_for_ini());
  {
    int hc_wait = gui.follow_hc ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED, k;

    for (k = 0; k < THEME_COUNT; k++) EnableMenuItem(g_menu, IDM_VIDEO_THEME_BASE + k, MF_BYCOMMAND | hc_wait);
    for (k = 0; k < 2; k++) EnableMenuItem(g_menu, IDM_SET_STYLE_BASE + k, MF_BYCOMMAND | hc_wait);      /* (while Windows' high-contrast colors are followed) */
  }
  CheckMenuItem(g_menu, IDM_VIDEO_SHOWFPS,
                MF_BYCOMMAND | (gui.show_fps ? MF_CHECKED : MF_UNCHECKED));
  check_radio(g_menu, IDM_VIDEO_LCDCOLOR_BASE, 3, gui.lcd_color);
  check_radio(g_menu, IDM_VIDEO_FRAMESKIP_BASE, 13, gui.frameskip);
  CheckMenuItem(g_menu, IDM_EMU_REWIND,
                MF_BYCOMMAND | (gui.rewind ? MF_CHECKED : MF_UNCHECKED));
  check_radio(g_menu, IDM_TOOLS_SHOT_BASE, 3, gui.shot_mode);
  CheckMenuItem(g_menu, IDM_VIDEO_SHADER_NONE,
                MF_BYCOMMAND | (shader_chain_active() ? MF_UNCHECKED : MF_CHECKED));
  EnableMenuItem(g_menu, IDM_VIDEO_SHADERPARAMS, MF_BYCOMMAND | (shader_chain_param_count() ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  CheckMenuItem(g_menu, IDM_VIDEO_SHADER_PRESET,
                MF_BYCOMMAND | (shader_chain_active() ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_VIDEO_SHADERNOFILTER, MF_BYCOMMAND | (gui.shader_nofilter ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_VIDEO_SHADERNOFILTER, MF_BYCOMMAND | (gui.shader_preset_path[0] ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));

  CheckMenuItem(g_menu, IDM_AUDIO_ENABLE,
                /* Menu label is "Mute", so the checkmark means the opposite of
                   what it did as "Enable Sound" -- checked now means sound is
                   OFF. Same underlying gui.sound_enabled and the same click
                   handler (still a plain toggle either way), just presented
                   the other way round, so nothing else in the audio pipeline
                   needed to change. */
                MF_BYCOMMAND | (!gui.sound_enabled ? MF_CHECKED : MF_UNCHECKED));
  check_radio(g_menu, IDM_SET_STEREO_BASE, 4, gui.stereo_idx >= 0 && gui.stereo_idx < 4 ? gui.stereo_idx : 1);
  check_radio(g_menu, IDM_SET_BASS_BASE, 4, gui.bass >= 0 && gui.bass < 4 ? gui.bass : 0);
  CheckMenuItem(g_menu, IDM_OPT_OVERDRIVE, MF_BYCOMMAND | (gui.overdrive ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_OPT_NORMALIZE, MF_BYCOMMAND | (gui.normalize ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_AUDIO_MONO,
                MF_BYCOMMAND | (config.mono ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_EMU_FASTFWD, MF_BYCOMMAND | (gui_input_ff_latched() ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_EMU_REWINDNOW, MF_BYCOMMAND | (gui_input_rewind_latched() ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_EMU_FASTFWD, MF_BYCOMMAND | ((emu_running && !netplay_active()) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  EnableMenuItem(g_menu, IDM_EMU_REWINDNOW, MF_BYCOMMAND | ((emu_running && gui.rewind && !netplay_active()) ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  CheckMenuItem(g_menu, IDM_VIDEO_INTSCALE, MF_BYCOMMAND | (gui.integer_scale ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_EMU_AUTOSAVE, MF_BYCOMMAND | (gui.autosave ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_OPTIONS_OSD, MF_BYCOMMAND | (gui.osd ? MF_CHECKED : MF_UNCHECKED));
  CheckMenuItem(g_menu, IDM_AUDIO_LOWPASS,
                MF_BYCOMMAND | (config.filter == 1 ? MF_CHECKED : MF_UNCHECKED));

  CheckMenuRadioItem(g_menu, IDM_EMU_SPEEDDOWN, IDM_EMU_SPEEDUP,
                     speed_pct < 100 ? IDM_EMU_SPEEDDOWN : (speed_pct > 100 ? IDM_EMU_SPEEDUP : IDM_EMU_SPEEDRESET), MF_BYCOMMAND);
  {
    int top, nt = GetMenuItemCount(g_menu);
    for (top = 0; top < nt; top++)
    {
      HMENU sub = GetSubMenu(g_menu, top);
      if (sub) menu_autogray(sub);          /* the menus themselves stay as they are */
    }
  }
  {                                                     /* what does not work with an Atomiswave game is grayed (and put back for the next game) */
    static int was_aw;
    static const struct { int base, n; } aw_items[] = { { IDM_VIDEO_FRAMESKIP_BASE, 13 }, { IDM_SET_SAMPLEINT_BASE, 3 }, { IDM_SET_FMINT_BASE, 2 }, { IDM_SET_CORERATE_BASE, 2 }, { IDM_AUDIO_LOWPASS, 1 },
                                                        { IDM_OPT_HISCORES, 1 }, { IDM_OPT_FORCE60, 1 }, { IDM_OPT_DEPTH32, 1 }, { IDM_SET_RUNAHEAD_BASE, 3 } };
    int aw = emu_running && fb_core_is_flycast(), k, j;

    if (aw || was_aw)
      for (k = 0; k < (int)(sizeof(aw_items) / sizeof(aw_items[0])); k++)
        for (j = 0; j < aw_items[k].n; j++)
          EnableMenuItem(g_menu, (UINT)(aw_items[k].base + j), MF_BYCOMMAND | (aw ? (MF_GRAYED | MF_DISABLED) : MF_ENABLED));
    was_aw = aw;
  }
  theme_menu_icon_marks(g_menu);
  status_set_slot();
  if (!emu_running) clean_window = 0;                    /* (it is for a game that runs: the next game starts with its bars) */
  CheckMenuItem(g_menu, IDM_VIEW_CLEANWINDOW, MF_BYCOMMAND | (clean_window ? MF_CHECKED : MF_UNCHECKED));
  EnableMenuItem(g_menu, IDM_VIEW_CLEANWINDOW, MF_BYCOMMAND | (emu_running ? MF_ENABLED : (MF_GRAYED | MF_DISABLED)));
  apply_clean_window();
}

/****************************************************************************
 * Window sizing
 ****************************************************************************/

/* In dark mode the top-level bar is themed by hand (Windows paints its own
   light-mode chrome around a plain dark background otherwise), and that
   theming goes through an undocumented per-item message (WM_UAHDRAWMENUITEM)
   that -- confirmed by direct testing -- Windows simply does not send for
   every item once the bar has wrapped to a second row: whichever titles land
   on the row Windows drops come up blank until something else (a click, a
   hover, a resize) forces a repaint of that one item, at which point it
   appears for good. This is not specific to the Large interface -- it reproduces in
   plain dark mode at a narrow window, the Large interface just makes it easier to hit
   because the bigger font needs more width. There is no fix for the message
   not being sent, so the window is kept wide enough that the bar never wraps
   in the first place, both when it is first created (create_main_window())
   and whenever it is resized to a scale afterward (gui_resize_to_scale(),
   which otherwise sizes purely from the game picture and knows nothing about
   the menu bar). Measured against the menu's plain text, before the Large interface's
   theme_ownerdraw_menu() converts the items: once converted, their text is no
   longer retrievable through GetMenuStringA(). Returns 0 outside dark mode,
   where the bar is never touched by hand and this does not apply. */
static int menu_bar_min_width(HMENU menu)
{
  HDC mhdc;
  HFONT mfont, mold;
  int needed = 0;
  int mcount, mi;

  if (!theme_is_dark() || !menu) return 0;

  mhdc  = GetDC(NULL);
  mfont = theme_menus_owner() ? gui_get_ui_font() : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
  mold  = (HFONT)SelectObject(mhdc, mfont);
  mcount = GetMenuItemCount(menu);

  for (mi = 0; mi < mcount; mi++)
  {
    char mtext[128];
    SIZE msz;

    if (GetMenuStringA(menu, (UINT)mi, mtext, sizeof(mtext), MF_BYPOSITION) > 0 &&
        GetTextExtentPoint32A(mhdc, mtext, lstrlenA(mtext), &msz))
    {
      needed += msz.cx + (theme_menus_owner() ? 44 : 40);   /* generous: the real bar's own
        inter-item and edge spacing runs well past itemWidth's own +20 formula,
        confirmed by direct testing (20 left 2 of 9 items still wrapped, 20+a
        flat +60 still left 1 of 9 wrapped) -- a window wider than strictly
        necessary costs nothing, so this errs well on the generous side rather
        than chasing the exact figure further. */
    }
  }

  needed += 40;   /* extra flat margin, on top of the generous per-item one above */

  SelectObject(mhdc, mold);
  ReleaseDC(NULL, mhdc);
  return needed;
}

static int drag_w0, drag_h0;             /* its size when the drag began */

/* Keeps the window inside the screen's work area (a tall vertical game's window could end up with its title and menu bar above the screen). */
static void fit_window_on_screen(void)
{
  MONITORINFO mi;
  RECT wr;
  int w, h, x, y, aw, ah;

  if (gui.fullscreen || IsZoomed(g_hwnd) || IsIconic(g_hwnd)) return;
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
  GetWindowRect(g_hwnd, &wr);
  w = wr.right - wr.left;
  h = wr.bottom - wr.top;
  aw = mi.rcWork.right - mi.rcWork.left;
  ah = mi.rcWork.bottom - mi.rcWork.top;
  if (w > aw) w = aw;
  if (h > ah) h = ah;
  x = wr.left;
  y = wr.top;
  if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
  if (y + h > mi.rcWork.bottom) y = mi.rcWork.bottom - h;
  if (x < mi.rcWork.left) x = mi.rcWork.left;
  if (y < mi.rcWork.top) y = mi.rcWork.top;
  if (x != wr.left || y != wr.top || w != wr.right - wr.left || h != wr.bottom - wr.top)
    SetWindowPos(g_hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

static RECT browser_rect;                /* the window as it was before a game started (put back when the game is closed) */
static int browser_rect_valid;

/* The window size for a game that starts or ends: the size the player dragged the window to, if any (until Window Size is picked again),
   else the Window Size choice. */
static void gui_resize_to_player_size(void)
{
  if (user_win_w > 0 && !gui.fullscreen)
    SetWindowPos(g_hwnd, NULL, 0, 0, user_win_w, user_win_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  else
    gui_resize_to_scale(gui.scale);
  fit_window_on_screen();
}

void gui_resize_to_scale(int scale)
{
  RECT want;
  int w, h, w0, sb = 0;

  if (gui.fullscreen) return;

  video_preferred_size(scale, &w, &h);
  w0 = w;

  /* With no game running the ROM browser is what is shown: wide enough for
     its toolbar. A game's window is the size asked for: when that is narrower than the toolbar the toolbar goes onto more rows (it does so for
     any narrow window). Widening it to the toolbar would make small windows come out larger than the Window Size chosen. */
  if (!gui.hide_toolbar && w < TBS(480) && !emu_running) w = TBS(480);

  /* The Large interface's toolbar is wide: the window is made wide enough for it to stay on one row (as far as the screen allows). */
  if (gui.large_ui && !gui.hide_toolbar)
  {
    int tw = browser_toolbar_one_row_width();
    MONITORINFO mi;

    mi.cbSize = sizeof(mi);
    if (GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi) && tw > mi.rcWork.right - mi.rcWork.left - 16)
      tw = mi.rcWork.right - mi.rcWork.left - 16;
    if (w < tw) w = tw;
  }

  /* A game's picture keeps its shape: a window made wider for the toolbar is made taller by the same factor (as far as the screen allows). */
  if (emu_running && w > w0 && w0 > 0)
  {
    MONITORINFO mi;
    int th = (int)((long long)h * w / w0);

    mi.cbSize = sizeof(mi);
    if (GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi) && th + browser_toolbar_height_at(w) + DPIS(160) <= mi.rcWork.bottom - mi.rcWork.top) h = th;
  }

  if (g_status && IsWindowVisible(g_status))
  {
    RECT r;
    GetWindowRect(g_status, &r);
    sb = r.bottom - r.top;
  }

  want.left = 0;
  want.top = 0;
  want.right = w;
  want.bottom = h + sb + browser_toolbar_height_at(w);          /* the toolbar grows with the window: its height at the width wanted */

  AdjustWindowRectEx(&want,
                     (DWORD)GetWindowLongPtr(g_hwnd, GWL_STYLE), TRUE,
                     (DWORD)GetWindowLongPtr(g_hwnd, GWL_EXSTYLE));

  {
    int mw = menu_bar_min_width(GetMenu(g_hwnd));
    if (mw > want.right - want.left) want.right = want.left + mw;
  }

  SetWindowPos(g_hwnd, NULL, 0, 0,
               want.right - want.left, want.bottom - want.top,
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

  /* The menu bar can be taller than the system's own (the Large interface's is 1.5 times) or wrap onto a second row, which
     AdjustWindowRectEx() does not know: what is left for the client area is then too small. Grow the window by what is missing. */
  {
    int pass, ch = h + sb + browser_toolbar_height_at(w);

    for (pass = 0; pass < 3; pass++)
    {
      RECT cr, wr;
      int dh, dw;

      GetClientRect(g_hwnd, &cr);
      dh = ch - cr.bottom;
      dw = w - cr.right;
      if (dh == 0 && dw <= 0) break;
      GetWindowRect(g_hwnd, &wr);
      SetWindowPos(g_hwnd, NULL, 0, 0, wr.right - wr.left + (dw > 0 ? dw : 0), wr.bottom - wr.top + dh,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
  }
  fit_window_on_screen();
}

/* Keeps the window above all others, or lets it behave normally again --
   called once at startup to restore the saved setting, and again whenever
   the person toggles it from the Video menu. */
void apply_always_on_top(void)
{
  SetWindowPos(g_hwnd, gui.always_on_top ? HWND_TOPMOST : HWND_NOTOPMOST,
               0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

/****************************************************************************
 * Save files
 ****************************************************************************/


/* fopen() of the whole program (the core opens the tracks of a disc with it). A .cue sheet whose FILE line names its data file with no
   extension (FILE "Game" BINARY, for Game.bin: some rippers write it so) names a file that does not exist; the core then finds no data track
   and the disc shows a black screen. A name with no extension that is not found is tried with .bin and .iso after it. */
FILE *__real_fopen(const char *path, const char *mode);

/****************************************************************************
 * Per-game data files: <kind>\<Console>\<name>\<name><ext>
 ****************************************************************************/

static const char *rom_console = "";       /* folder name, "" if not known  */
static char rom_console_buf[64];           /* (what rom_console points at for the running game) */
static unsigned long rom_crc;              /* CRC32 of the game file, to tell which game a state belongs to */
static int rom_crc_pending;                /* a big file: its CRC32 is read the first time it is needed, not while the game starts (the window would freeze) */

/* CRC32 of a whole file (the game set), read in pieces. */
static unsigned long file_crc32(const char *path)
{
  static unsigned char buf[65536];
  unsigned long crc = crc32(0L, Z_NULL, 0);
  FILE *fp = fopen(path, "rb");
  size_t n;

  if (!fp) return 0;
  while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) crc = crc32(crc, buf, (uInt)n);
  fclose(fp);
  return crc;
}

unsigned long emu_rom_crc32(void)
{
  if (rom_crc_pending) { rom_crc_pending = 0; rom_crc = rom_path[0] ? file_crc32(rom_path) : 0; }
  return rom_crc;
}

static int file_exists(const char *path)
{
  return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

/* Where a game's saves and states live: <kind>\<Console>\<Game name>\<Game name><ext>, one folder for each game
   inside its console's folder. */
static void data_path_new(const char *kind, const char *console, const char *ext, char *out, int out_len)
{
  char tmp[GUI_PATH_LEN * 2];

  if (rom_base[0])
    wsprintfA(tmp, "%s\\%s\\%s\\%s%s", osd_path(kind), console, rom_base, rom_base, ext);
  else
    wsprintfA(tmp, "%s\\%s%s", osd_path(kind), rom_base, ext);
  lstrcpynA(out, tmp, out_len);
}

void emu_data_path(const char *kind, const char *ext, int for_read, char *out, int out_len)
{
  (void)for_read;
  data_path_new(kind, rom_console[0] ? rom_console : "Other", ext, out, out_len);
}

/* The name of a hardware as a folder name ("Capcom CPS-2"): characters a folder cannot have are left out; no hardware known: "Other". */
void gui_hardware_folder(const char *hw, char *out, int out_len)
{
  int n = 0;

  if (out_len < 2) return;
  for (; hw && *hw && n < out_len - 1 && n < 60; hw++)
  {
    if (strchr("\\/:*?\"<>|", *hw) || (unsigned char)*hw < 32) { if (n && out[n - 1] != ' ') out[n++] = ' '; continue; }
    out[n++] = *hw;
  }
  while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
  out[n] = '\0';
  if (!n || !lstrcmpiA(out, "Arcade") || !lstrcmpiA(out, "Unknown") || !lstrcmpiA(out, "Archive")) lstrcpynA(out, "Other", out_len);
}

/* A game's per-game files are kept in a folder for the kind of file and one named for the game's hardware. */
static const char *console_folder_for_label(const char *label)
{
  static char buf[64];

  gui_hardware_folder(label, buf, sizeof(buf));
  return buf;
}

void emu_game_data_path(const char *rom_file, const char *console_label, const char *kind, const char *ext, int for_read, char *out, int out_len)
{
  const char *old_console = rom_console;
  char old_base[sizeof(rom_base)];

  lstrcpynA(old_base, rom_base, sizeof(old_base));
  rom_console = console_folder_for_label(console_label);
  split_basename(rom_file, rom_base, sizeof(rom_base));
  emu_data_path(kind, ext, for_read, out, out_len);
  rom_console = old_console;
  lstrcpynA(rom_base, old_base, sizeof(rom_base));
}

/* The folder of a game inside Saves or States: <kind>\<Console>\<Game name>. */
void emu_game_data_dir(const char *rom_file, const char *console_label, const char *kind, char *out, int out_len)
{
  char base[sizeof(rom_base)];

  split_basename(rom_file, base, sizeof(base));
  gui_snprintf(out, out_len, "%s\\%s\\%s", osd_path(kind), console_folder_for_label(console_label), base);
}

/* <exe>\<kind>\<Console>\<ROM name><ext>: named after the game alone, inside its console's folder (the cheat files).
   Makes the folders. */
void emu_console_file_path(const char *kind, const char *ext, char *out, int out_len)
{
  char tmp[GUI_PATH_LEN * 2];

  wsprintfA(tmp, "%s\\%s", osd_path(kind), rom_console[0] ? rom_console : "Other");
  gui_make_dirs(tmp);
  wsprintfA(tmp, "%s\\%s\\%s%s", osd_path(kind), rom_console[0] ? rom_console : "Other", rom_base, ext);
  lstrcpynA(out, tmp, out_len);
}

/* A new recording's file: Recordings\<Kind>\<Console>\<game>_<date>_<time>.<ext> (the folders are made). */
static void recording_file_path(const char *kind, const char *ext, char *out, int out_len)
{
  char dir[GUI_PATH_LEN];
  SYSTEMTIME st;

  FBN_SNPRINTF(dir, "Recordings\\%s", kind);
  ensure_dir("Recordings");
  ensure_dir(dir);
  FBN_SNPRINTF(dir, "Recordings\\%s\\%s", kind, rom_console[0] ? rom_console : "Other");
  ensure_dir(dir);
  GetLocalTime(&st);
  gui_snprintf(out, out_len, "%s\\%s_%04d%02d%02d_%02d%02d%02d.%s", osd_path(dir), rom_base,
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, ext);
}

static int is_directory(const char *path);

/* Where Play Input Recording starts looking: the Input folder inside recordings, or recordings itself while that folder is not made yet
   (a folder is made when it is first used). */
static void input_recordings_dir(char *out, int out_len)
{
  lstrcpynA(out, osd_path("Recordings\\Input"), out_len);
  if (!is_directory(out)) lstrcpynA(out, osd_path("Recordings"), out_len);
}

void emu_ensure_data_dir(const char *kind)
{
  char tmp[GUI_PATH_LEN];

  FBN_SNPRINTF(tmp, "%s\\%s", osd_path(kind), rom_console[0] ? rom_console : "Other");
  gui_make_dirs(tmp);
  if (rom_base[0])                                /* and the game's own folder in it */
  {
    FBN_SNPRINTF(tmp, "%s\\%s\\%s", osd_path(kind), rom_console[0] ? rom_console : "Other", rom_base);
    CreateDirectoryA(tmp, NULL);
  }
}

/* Writes a file so that a crash or power cut part-way through can never leave
   it half-written: the data goes to "<path>.tmp" first, is flushed, and then
   replaces the real file in one step. Returns 1 only if everything succeeded. */
static int write_file_atomic(const char *path, const void *data, size_t len)
{
  char tmp[GUI_PATH_LEN + 8];
  FILE *fp;
  int ok;

  wsprintfA(tmp, "%s.tmp", path);
  fp = fopen(tmp, "wb");
  if (!fp) return 0;

  ok = (len == 0) || (fwrite(data, 1, len, fp) == len);
  if (fflush(fp) != 0) ok = 0;
  if (fclose(fp) != 0) ok = 0;

  if (ok && !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) ok = 0;
  if (!ok) DeleteFileA(tmp);
  return ok;
}


/* Called about every 5 seconds while a game runs: if the game has changed its
   save data since the last write, write it now, so a crash, a power cut or
   Windows shutting down does not lose the progress. */
#define AUTOSAVE_INTERVAL_MS 5000

/****************************************************************************
 * Save states
 ****************************************************************************/

/* The existing state file for a slot (see emu_data_path()). */
void state_path(int slot, char *out, int out_len)
{
  char ext[16];

  wsprintfA(ext, ".fbs%d", slot);
  emu_data_path("States", ext, 1, out, out_len);
}

void thumb_path(int slot, char *out, int out_len)
{
  char ext[24];

  wsprintfA(ext, ".fbs%d.bmp", slot);
  emu_data_path("States", ext, 1, out, out_len);
}

/* Removes a slot's state and thumbnail, including any copy under an older
   name -- otherwise the old copy would show up in the slot again. */
void state_delete(int slot)
{
  char p[GUI_PATH_LEN];
  int i;

  for (i = 0; i < 8; i++)
  {
    state_path(slot, p, sizeof(p));
    if (!file_exists(p)) break;
    DeleteFileA(p);
    { char side[GUI_PATH_LEN + 8]; wsprintfA(side, "%s.crc", p); DeleteFileA(side); }
  }
  for (i = 0; i < 8; i++)
  {
    thumb_path(slot, p, sizeof(p));
    if (!file_exists(p)) break;
    DeleteFileA(p);
  }
}

int state_file_time(const char *path, char *out, int out_len)
{
  WIN32_FILE_ATTRIBUTE_DATA fad;
  SYSTEMTIME utc, st;

  if (out_len > 0) out[0] = '\0';
  if (!path || !GetFileAttributesExA(path, GetFileExInfoStandard, &fad)) return 0;

  FileTimeToSystemTime(&fad.ftLastWriteTime, &utc);
  if (!SystemTimeToTzSpecificLocalTime(NULL, &utc, &st)) st = utc;

  if (out_len >= 24)
    wsprintfA(out, "%02d:%02d:%02d  %02d/%02d/%04d",
              st.wHour, st.wMinute, st.wSecond, st.wDay, st.wMonth, st.wYear);
  return 1;
}

/* A state is the one FinalBurn Neo makes (its size differs from board to board). */
static size_t host_state_cap(void)
{
  return fb_state_max();
}

static int host_state_save(uint8 *buf)
{
  return fb_state_save(buf, fb_state_max());
}

static int host_state_load(uint8 *buf, size_t len)
{
  return fb_state_load(buf, len);
}

#define AUTO_SLOT 10   /* the "resume where you left off" state: not one of the ten slots of the menu */
static int resume_prompt_blocked;   /* set when the command line asked for a state of its own */
static char resume_marker[GUI_PATH_LEN];     /* see emu_load_rom: the file that says a resume point is being used */
static int  resume_marker_frames;

/* What a slot held before the last save, so that save can be undone. */
static uint8 *usave_state, *usave_thumb;
static size_t usave_state_len, usave_thumb_len;
static int    usave_slot = -1, usave_valid, usave_existed;

static uint8 *read_whole_file(const char *path, size_t *len)
{
  FILE *fp = fopen(path, "rb");
  long n;
  uint8 *buf = NULL;

  *len = 0;
  if (!fp) return NULL;
  if (fseek(fp, 0, SEEK_END) == 0 && (n = ftell(fp)) > 0 && fseek(fp, 0, SEEK_SET) == 0)
  {
    buf = (uint8 *)malloc((size_t)n);
    if (buf && fread(buf, 1, (size_t)n, fp) == (size_t)n) *len = (size_t)n;
    else { free(buf); buf = NULL; }
  }
  fclose(fp);
  return buf;
}

int emu_can_undo_save(void)
{
  return usave_valid;
}

void emu_undo_save_state(void)
{
  char sp[GUI_PATH_LEN], tp[GUI_PATH_LEN];

  if (!emu_running || !usave_valid) return;
  usave_valid = 0;
  state_path(usave_slot, sp, sizeof(sp));
  thumb_path(usave_slot, tp, sizeof(tp));

  if (usave_existed && usave_state)
  {
    write_file_atomic(sp, usave_state, usave_state_len);
    if (usave_thumb) write_file_atomic(tp, usave_thumb, usave_thumb_len);
    else DeleteFileA(tp);
  }
  else
  {
    DeleteFileA(sp);       /* the slot was empty before that save */
    DeleteFileA(tp);
  }
  gui_notify("Save undone (slot %d)", usave_slot);
}

static void state_crc_write(const char *state_file);

int emu_save_state(int slot)
{
  char path[GUI_PATH_LEN];
  uint8 *buffer;
  int len, ok = 0;

  if (!emu_running) return 0;

  buffer = (uint8 *)malloc(host_state_cap());
  if (!buffer) { gui_notify("Not enough memory to save the state"); return 0; }

  len = host_state_save(buffer);

  emu_ensure_data_dir("States");
  {
    char ext[16];
    wsprintfA(ext, ".fbs%d", slot);
    emu_data_path("States", ext, 0, path, sizeof(path));
  }

  /* Keep what the slot holds now, so this save can be undone. */
  if (len > 0 && slot != AUTO_SLOT)
  {
    char tp[GUI_PATH_LEN];
    free(usave_state); free(usave_thumb);
    usave_state = usave_thumb = NULL;
    state_path(slot, tp, sizeof(tp));
    usave_state = read_whole_file(tp, &usave_state_len);
    usave_existed = (usave_state != NULL);
    thumb_path(slot, tp, sizeof(tp));
    usave_thumb = read_whole_file(tp, &usave_thumb_len);
    usave_slot = slot;
    usave_valid = 0;
  }

  if (len > 0 && write_file_atomic(path, buffer, (size_t)len))
  {
    state_crc_write(path);
    gui_log(slot == AUTO_SLOT ? "State saved: the resume point (%d bytes)" : "State saved: slot %d", slot == AUTO_SLOT ? len : slot);
    if (slot != AUTO_SLOT) usave_valid = 1;
    /* state_path() now finds the new file, so the thumbnail lands beside it. */
    thumb_path(slot, path, sizeof(path));
    video_save_thumbnail(path);
    if (slot != AUTO_SLOT) gui_notify("Saved to slot %d", slot);
    ok = 1;
  }
  else
  {
    if (slot != AUTO_SLOT) gui_notify("Could not write slot %d", slot);
  }

  free(buffer);
  return ok;
}

/* The game as it was just before the last successful state load. */
static uint8 *undo_state;
static size_t undo_cap, undo_len;
static int    undo_valid;

static int undo_buffer(void)
{
  size_t need = host_state_cap();

  if (!undo_state || undo_cap < need)
  {
    free(undo_state);
    undo_state = (uint8 *)malloc(need);
    undo_cap = undo_state ? need : 0;
  }
  return undo_state != NULL;
}

void emu_undo_load_state(void)
{
  if (!emu_running || !undo_valid || !undo_state) return;

  undo_valid = 0;
  if (host_state_load(undo_state, undo_len))
  {
    waveout_flush();
    video_viewport_changed();
    gui_notify("Load undone");
  }
  else
  {
    gui_notify("Could not undo the load");
  }
}

int emu_can_undo_load(void)
{
  return undo_valid;
}

#define STATE_FILE (-2)   /* "slot" used for a state file picked by the player */

/* Which game a state was saved from: the checksum of the game's file is kept in a small file beside the state (<state>.crc). A state of another
   game (two files of one set name that hold different dumps share their save folder) must not be loaded. */
static void state_crc_write(const char *state_file)
{
  char side[GUI_PATH_LEN + 8], text[16];

  if (!emu_rom_crc32()) return;
  wsprintfA(side, "%s.crc", state_file);
  wsprintfA(text, "%08lX\n", emu_rom_crc32());
  write_file_atomic(side, (const uint8 *)text, strlen(text));
}

/* 1 when the state may be loaded: it was saved from this ROM, or nothing says otherwise (states of an earlier version have no checksum). */
static int state_crc_ok(const char *state_file, int slot)
{
  char side[GUI_PATH_LEN + 8], text[32] = "";
  FILE *fp;
  unsigned long saved, now;

  if (!emu_rom_crc32()) return 1;
  wsprintfA(side, "%s.crc", state_file);
  fp = fopen(side, "rb");
  if (!fp) return 1;
  if (!fgets(text, sizeof(text), fp)) { fclose(fp); return 1; }
  fclose(fp);
  saved = strtoul(text, NULL, 16);
  now = emu_rom_crc32();
  if (!saved || saved == now) return 1;
  gui_log("State not loaded: it was saved from a game with checksum %08lX, this one has %08lX (%s)", saved, now, state_file);
  if (slot == AUTO_SLOT) return 0;                      /* the resume point of another ROM: the game just starts */
  {
    char msg[GUI_PATH_LEN + 300];
    wsprintfA(msg, "This state was saved from a different game (checksum %08lX; this game's is %08lX).\n\nTwo files with the same name but different contents share their saves. "
                   "Loading it will most likely crash the game.\n\nLoad it anyway?", saved, now);
    {
      int hidden = gui_cursor_show();                    /* (the pointer may have been hidden by the idle timer: the question needs it) */
      int yes = MessageBoxA(g_hwnd, msg, APP_NAME, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
      gui_cursor_restore(hidden);
      return yes;
    }
  }
}

static int last_state_load_ok;          /* the result of the last load_state_path() */

static void load_state_path(const char *path, int slot)
{
  uint8 *buffer;
  FILE *fp;
  size_t got;
  int have_undo = 0;
  int loaded = 0;

  last_state_load_ok = 0;
  if (!emu_running) return;
  if (netplay_active()) { gui_notify("Not available during netplay"); return; }       /* (a state loaded on one PC would end the session) */

  fp = fopen(path, "rb");
  if (!fp)
  {
    if (slot == STATE_FILE) gui_notify("Could not open that state file");
    else if (slot != AUTO_SLOT) gui_notify("Slot %d is empty", slot);
    return;
  }

  buffer = (uint8 *)malloc(host_state_cap());
  if (!buffer) { fclose(fp); gui_notify("Not enough memory to load the state"); return; }

  /* Zero the buffer first so a truncated file (disk full mid-write, an interrupted copy) leaves its unread tail as zeroes. */
  memset(buffer, 0, host_state_cap());

  got = fread(buffer, 1, host_state_cap(), fp);
  fclose(fp);

  if (got > 0 && !state_crc_ok(path, slot)) { free(buffer); return; }          /* a state of another ROM that was not accepted */

  if (got > 0)
  {
    /* Keep the game as it is now, so a load pressed by mistake can be undone. */
    if (undo_buffer())
    {
      int n = host_state_save(undo_state);
      if (n > 0) { undo_len = (size_t)n; have_undo = 1; }
    }

    loaded = host_state_load(buffer, got) ? 1 : 0;

    /* A state that was refused can leave the machine half loaded: what it was before goes back. */
    if (!loaded && have_undo)
      host_state_load(undo_state, undo_len);
  }

  if (loaded)
  {
    gui_log(slot == STATE_FILE ? "State loaded from a file" : slot == AUTO_SLOT ? "State loaded: the resume point" : "State loaded: slot %d", slot);
    undo_valid = have_undo;
    if (slot == STATE_FILE) gui_notify("State loaded from the file");
    else if (slot != AUTO_SLOT) gui_notify("Loaded slot %d", slot);
    waveout_flush();
    video_viewport_changed();
    gui_update_menu();
  }
  else if (slot == STATE_FILE)
  {
    gui_notify(got == 0 ? "That state file could not be read" : "That state file was saved by a different version or another game");
  }
  else
  {
    gui_notify(got == 0 ? "Slot %d could not be read" : "Slot %d was saved by a different version", slot);
  }

  last_state_load_ok = loaded;
  free(buffer);
}

void emu_load_state(int slot)
{
  char path[GUI_PATH_LEN];

  if (!emu_running) return;
  state_path(slot, path, sizeof(path));
  load_state_path(path, slot);
}

int emu_load_state_file(const char *path)
{
  load_state_path(path, STATE_FILE);
  return last_state_load_ok;
}

void emu_save_state_file(const char *path)
{
  uint8 *buffer;
  int len;

  if (!emu_running) return;
  buffer = (uint8 *)malloc(host_state_cap());
  if (!buffer) { gui_notify("Not enough memory to save the state"); return; }
  len = host_state_save(buffer);
  if (len > 0 && write_file_atomic(path, buffer, (size_t)len)) gui_notify("State saved to the file");
  else gui_notify("Could not write the state file");
  free(buffer);
}

/* Backup States: while a game runs, a state is saved every few minutes (Settings > Emulation > Backup State) into three
   rolling files, newest first, so a crash or a mistake never costs much. */
static void backup_path(int k, char *out, int len)
{
  char ext[16];
  wsprintfA(ext, ".bk%d", k + 1);
  emu_data_path("States", ext, 1, out, len);
}

/* The menu asks often (every refresh of it): the disk is looked at again after a second, for another game, or after a
   backup has been written. */
static DWORD bk_stamp;
static char  bk_rom[GUI_PATH_LEN];
static int   bk_have[3];

static int backup_exists(int k)
{
  char p[GUI_PATH_LEN];
  DWORD now = GetTickCount();
  int i;

  if (!emu_running || k < 0 || k >= 3) return 0;
  if (!bk_stamp || now - bk_stamp > 1000 || lstrcmpA(bk_rom, rom_path))
  {
    for (i = 0; i < 3; i++)
    {
      backup_path(i, p, sizeof(p));
      bk_have[i] = GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
    }
    lstrcpynA(bk_rom, rom_path, sizeof(bk_rom));
    bk_stamp = now | 1;
  }
  return bk_have[k];
}

static void backup_state_save(void)
{
  char p1[GUI_PATH_LEN], p2[GUI_PATH_LEN];
  uint8 *buffer;
  int len, k;

  bk_stamp = 0;                 /* the menu looks at the disk again */

  buffer = (uint8 *)malloc(host_state_cap());
  if (!buffer) return;
  len = host_state_save(buffer);
  if (len > 0)
  {
    for (k = 2; k > 0; k--)                   /* older ones move down one place */
    {
      backup_path(k - 1, p1, sizeof(p1));
      backup_path(k, p2, sizeof(p2));
      MoveFileExA(p1, p2, MOVEFILE_REPLACE_EXISTING);
    }
    backup_path(0, p1, sizeof(p1));
    if (write_file_atomic(p1, buffer, (size_t)len)) gui_log("Backup state saved");
    else gui_log("Backup state could not be written");
  }
  free(buffer);
}

static void backup_state_tick(DWORD now)
{
  static const int mins[5] = { 0, 1, 2, 5, 10 };
  static DWORD last;
  int m = mins[gui.autosave_min >= 0 && gui.autosave_min < 5 ? gui.autosave_min : 0];

  if (m == 0 || !emu_running || emu_paused || netplay_active() || np_no_save || pm_open) { last = now; return; }
  if (now - last < (DWORD)m * 60000UL) return;
  last = now;
  backup_state_save();
}

static void backup_state_load(int k)
{
  char p[GUI_PATH_LEN];
  if (!emu_running || netplay_active()) return;
  backup_path(k, p, sizeof(p));
  load_state_path(p, STATE_FILE);
}

/****************************************************************************
 * Audio plumbing
 ****************************************************************************/

/* Puts the sound settings (volume, mono, stereo width, low-pass filter) to the audio path. */
void emu_apply_audio_settings(void)
{
  if (!gui.sound_enabled)
  {
    waveout_close();
    return;
  }

  /* Only touch the device when the format actually changed -- reopening it
     on every ROM load produces an audible click for no reason. */
  if (waveout_rate() != run_rate_now())
  {
    waveout_close();

    if (!waveout_open(run_rate_now()))
    {
      gui.sound_enabled = 0;
      gui_status("No audio device available, sound is off");
      return;
    }
  }

  waveout_set_volume(gui.volume);
}

/****************************************************************************
 * Region changes
 ****************************************************************************/

/****************************************************************************
 * ROM lifecycle
 ****************************************************************************/

/* The machine: processor, memory, display adapters and screens, sound devices. */
static void log_machine(void)
{
  char cpu[128] = "";
  DWORD n = sizeof(cpu), i;
  SYSTEM_INFO si;
  MEMORYSTATUSEX ms;
  DISPLAY_DEVICEA dd;
  DEVMODEA dm;
  char names[16][96];
  int count;

  if (RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", RRF_RT_REG_SZ, NULL, cpu, &n) != ERROR_SUCCESS) cpu[0] = '\0';
  GetNativeSystemInfo(&si);
  ZeroMemory(&ms, sizeof(ms));
  ms.dwLength = sizeof(ms);
  GlobalMemoryStatusEx(&ms);
  gui_log("Machine: %s, %lu logical processors, %lu MB of memory (%lu MB free), %s process on %s Windows", cpu[0] ? cpu : "unknown processor", (unsigned long)si.dwNumberOfProcessors,
          (unsigned long)(ms.ullTotalPhys / (1024 * 1024)), (unsigned long)(ms.ullAvailPhys / (1024 * 1024)),
#ifdef _WIN64
          "64-bit",
#else
          "32-bit",
#endif
          si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "64-bit" : (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "ARM64" : "32-bit"));

  ZeroMemory(&dd, sizeof(dd));
  dd.cb = sizeof(dd);
  for (i = 0; EnumDisplayDevicesA(NULL, i, &dd, 0) && i < 8; i++)
  {
    if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) { dd.cb = sizeof(dd); continue; }
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsA(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm))
      gui_log("Screen %s: %s, %lux%lu at %lu Hz%s", dd.DeviceName, dd.DeviceString, (unsigned long)dm.dmPelsWidth, (unsigned long)dm.dmPelsHeight, (unsigned long)dm.dmDisplayFrequency,
              (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ? " (primary)" : "");
    dd.cb = sizeof(dd);
  }

  count = waveout_list_devices(names, 16);
  for (i = 0; (int)i < count && i < 16; i++) gui_log("Sound device %lu: %s", (unsigned long)i, names[i]);
  gui_log("Sound: %s, rate %d Hz, latency %d, backend %d", gui.sound_enabled ? "on" : "off", gui.sample_rate, gui.latency, gui.audio_backend);
}

/* The settings file as it is, line by line: every option, not only the ones the program thought of. */
static void log_settings_file(void)
{
  FILE *fp = fopen(config_ini_path(), "rb");
  char line[400];
  int n = 0;

  if (!fp) { gui_log("Settings file: none yet"); return; }
  gui_log("Settings file (%s):", config_ini_path());
  while (fgets(line, sizeof(line), fp) && n < 700)
  {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) line[--len] = '\0';
    if (!len) continue;
    gui_log("  %s", line);
    n++;
  }
  fclose(fp);
}

/* What was loaded: the file, the cartridge or disc, how the console is set up, the picture and sound it runs with. */
static void log_game_report(void)
{
  if (!gui.log_on) return;

  if (rom_crc_pending) gui_log("Game: %s (CRC32 of the file is read when it is first needed: a big file)", rom_path);
  else gui_log("Game: %s (CRC32 of the file %08lX)", rom_path, rom_crc);
  gui_log("Core: %s, %d.%03d fps, sound rate %d Hz", fb_core_is_flycast() ? "Flycast" : "FinalBurn Neo", (int)fb_fps(), (int)(fb_fps() * 1000.0 + 0.5) % 1000, fb_sample_rate());
  gui_log("Video: renderer %d, filter '%s', window scale %d, fullscreen %d, vsync %d, variable refresh %d (in use %d)", gui.renderer, gui.render_filter[0] ? gui.render_filter : "none",
          gui.scale, gui.fullscreen, gui.vsync, gui.vrr, video_dx_vrr_active());
  gui_log("Sound: backend %d, latency %d, volume %d%%, queue %d", gui.audio_backend, gui.latency, gui.volume, gui.sound_enabled ? waveout_pending() : -1);
  gui_log("Sound path: low-pass filter %d, mono %d, stereo width %d, crossfeed %d, bass boost %d, overdrive %d, even out loudness %d, game speed %d%%",
          (int)config.filter, (int)config.mono, gui.stereo_idx, gui.crossfeed, gui.bass, gui.overdrive, gui.normalize, speed_pct);
  gui_log("Input: Player 1 device %d, Player 2 device %d", gui.pad[0].device, gui.pad[1].device);
}

/* How the game went: its time, its frames, the slow ones. */
static void log_game_summary(void)
{
  DWORD secs = session_start ? (GetTickCount() - session_start) / 1000 : 0;

  gui_log("Played %lu:%02lu: %lu frames (%lu fps on average), slowest frame %d ms, %lu frames over 25 ms, %d messages shown", (unsigned long)(secs / 60), (unsigned long)(secs % 60),
          session_frames, secs ? (unsigned long)(session_frames / secs) : 0UL, (int)(session_work_max * 1000.0), session_slow, notify_count);
}

/* For the log: the window's size when it changes. While the edge is dragged a line comes at most four times a second; the size the drag ends with is
   always written (force). */
static void log_window_size(HWND hwnd, int cw, int ch, int force)
{
  static int last_cw, last_ch;
  static DWORD last_t;
  DWORD now;
  RECT wr;

  if (!gui.log_on || (cw == last_cw && ch == last_ch && !force)) return;
  now = GetTickCount();
  if (!force && (DWORD)(now - last_t) < 250) return;
  last_cw = cw; last_ch = ch; last_t = now;
  GetWindowRect(hwnd, &wr);
  {
    MONITORINFO mi;

    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) memset(&mi.rcWork, 0, sizeof(mi.rcWork));
    gui_log("Window: client %dx%d, outer %dx%d at %d,%d, screen work area %dx%d, menu bar %s, toolbar %d, status bar %s, game %s%s, Window Size %dx, %s", cw, ch,
            (int)(wr.right - wr.left), (int)(wr.bottom - wr.top), (int)wr.left, (int)wr.top, (int)(mi.rcWork.right - mi.rcWork.left), (int)(mi.rcWork.bottom - mi.rcWork.top),
            GetMenu(hwnd) ? "shown" : "hidden", browser_toolbar_height(), (g_status && IsWindowVisible(g_status)) ? "shown" : "hidden", emu_running ? "running" : "none",
            emu_paused ? " (paused)" : "", gui.scale, gui.fullscreen ? "fullscreen" : (IsZoomed(hwnd) ? "maximized" : "in a window"));
  }
}

/* The window's size now, for the log, written even when it did not change (a window closed: a dialog is done). */
void gui_log_window_size(void)
{
  RECT cr;

  if (!gui.log_on || !g_hwnd) return;
  GetClientRect(g_hwnd, &cr);
  log_window_size(g_hwnd, cr.right, cr.bottom, 1);
}

/* The program file: its size, its date and its SHA-256, so a log says whether it comes from the exe of an official release (the hash of that exe
   is the same on every machine). The file is read once when the log starts; the hash is by the Windows crypto library. */
static void log_program_hash(const char *exe)
{
  HANDLE f;
  HCRYPTPROV prov = 0;
  HCRYPTHASH hash = 0;
  static unsigned char buf[65536];
  DWORD got;
  unsigned long long size = 0;
  FILETIME wt;
  SYSTEMTIME st;
  char hex[80] = "";
  int ok = 0;

  if (!gui.log_on || !exe[0]) return;
  f = CreateFileA(exe, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f == INVALID_HANDLE_VALUE) { gui_log("Program file: could not be read for its hash"); return; }
  if (CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) && CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash))
  {
    while (ReadFile(f, buf, sizeof(buf), &got, NULL) && got) { CryptHashData(hash, buf, got, 0); size += got; }
    {
      BYTE d[32];
      DWORD n = sizeof(d);
      int i;

      if (CryptGetHashParam(hash, HP_HASHVAL, d, &n, 0) && n == 32)
      {
        for (i = 0; i < 32; i++) wsprintfA(hex + i * 2, "%02x", (unsigned)d[i]);
        ok = 1;
      }
    }
  }
  if (hash) CryptDestroyHash(hash);
  if (prov) CryptReleaseContext(prov, 0);
  memset(&st, 0, sizeof(st));
  if (GetFileTime(f, NULL, NULL, &wt)) FileTimeToSystemTime(&wt, &st);
  CloseHandle(f);
  if (ok) gui_log("Program file: %lu bytes, written %04d-%02d-%02d %02d:%02d (UTC), SHA-256 %s", (unsigned long)size, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, hex);
  else gui_log("Program file: its hash could not be made");
}

/* The program and machine, and the settings that matter most: written when the log starts and when it is switched on, so a
   log sent with a bug report says what it came from. */
static void log_system_info(void)
{
  typedef LONG (WINAPI *rtl_version_fn)(OSVERSIONINFOW *);
  rtl_version_fn rtl = (rtl_version_fn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
  OSVERSIONINFOW vi;
  char exe[MAX_PATH];

  ZeroMemory(&vi, sizeof(vi));
  vi.dwOSVersionInfoSize = sizeof(vi);
  if (rtl) rtl(&vi);
  if (!GetModuleFileNameA(NULL, exe, sizeof(exe))) exe[0] = '\0';
  gui_log("Version %s, Windows %lu.%lu build %lu, %s", APP_VERSION, (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion, (unsigned long)vi.dwBuildNumber, exe);
  log_program_hash(exe);
  if (GetACP() != 65001) gui_log("Warning: the system code page is %u, not UTF-8 (Windows 10 version 1903 or later gives the program UTF-8): file and folder names with letters outside that code page may not open", (unsigned)GetACP());
  gui_log("Settings: renderer %d, %s style, theme %d, %s interface, display scale %d%%, sound rate %d", gui.renderer, gui.ui_style ? "Modern" : "Classic",
          gui.theme_mode, gui.large_ui ? "larger" : "normal", gui_dpi * 100 / 96, gui.sample_rate);
  log_machine();
  log_settings_file();
}

void emu_close_rom(void)
{
  if (!emu_running) return;
  fb_netplay_saves(0);                                   /* (a netplay game used an empty save folder of its own) */

  log_game_summary();
  gui_log("Game closed: %s", rom_base);

  fast_osd_state = 0;
  speed_pct = 100;
  movie_stop();
  if (pm_open) { pm_open = 0; video_show_menu(NULL, 0, 0); }
  SetThreadExecutionState(ES_CONTINUOUS);   /* the PC may sleep again */

  /* "Auto Resume": the game as it is now, kept for the next time it is opened. */
  if (gui.autosave && netplay_state() == NP_IDLE)
  {
    if (skip_autosave_once) state_delete(AUTO_SLOT);            /* "Resume this game next time" was unticked: no old resume point is left either */
    else if (!emu_save_state(AUTO_SLOT)) state_delete(AUTO_SLOT);       /* (it could not be written: an older resume point must not be offered next time) */
  }
  skip_autosave_once = 0;

  if (resume_marker[0]) { DeleteFileA(resume_marker); resume_marker[0] = '\0'; }       /* closed in the normal way */
  record_stop();
  netplay_disconnect(NULL);
  history_game_ended();

  gui_pergame_end();         /* the controls of a game that has its own are kept, the program's come back */
  fb_unload();               /* the core writes the game's high scores and NVRAM as it closes */
  waveout_flush();

  emu_running = 0;
  emu_paused = 0;
  auto_paused_by_focus = 0;
  ramsearch_reset();                         /* (what a search found and the frozen values belong to the game that was closed) */

  /* Closing from fullscreen: back to the windowed size first. */
  if (gui.fullscreen) video_set_fullscreen(0);
  undo_valid = 0;
  usave_valid = 0;
  gui_input_clear_latches();
  rewind_reset();
  rom_path[0] = '\0';
  rom_base[0] = '\0';
  rom_console = "";
  rom_crc = 0;
  rom_crc_pending = 0;

  update_title();
  gui_update_menu();
  status_set_fps(0);                       /* no frame rate or speed once nothing runs */
  gui_status_persistent("Open a game to start, or drop one on this window");

  /* Back to the window size the Video > Window Size setting asks for, rather
     than leaving the window at whatever size the game's own picture happened
     to leave it at. A maximized window stays maximized. */
  if (!IsZoomed(g_hwnd))
  {
    if (browser_rect_valid)        /* back to the window the game list had */
    {
      SetWindowPos(g_hwnd, NULL, browser_rect.left, browser_rect.top, browser_rect.right - browser_rect.left, browser_rect.bottom - browser_rect.top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      fit_window_on_screen();
    }
    else gui_resize_to_player_size();
  }
  browser_rect_valid = 0;

  {
    RECT content;
    get_content_rect(&content);
    if (RENDERER_IS_DX(gui.renderer)) video_dx_show_surface(0);
    browser_panel_layout(&content);
    browser_panel_show(1);
  }

  InvalidateRect(g_hwnd, NULL, TRUE);
}

/* ---- MD+ games in an archive ---------------------------------------------------------------------------------------------------
   An MD+ game is a ROM with a .cue sheet of the same name beside it (with MegaSD lines: REM LOOP / REM NOLOOP) and the audio files of the
   sheet. The core looks for the sheet next to the ROM it is given, so a ROM taken out of the archive alone has no music. Such an archive is
   unpacked as a whole into a temporary folder; the ROM in it is the game, and the folder stays until the game is closed (the core reads
   the audio from the files while it plays). */

#define MDPLUS_MAX_ENTRIES 400

typedef struct { char name[GUI_PATH_LEN]; unsigned long size; int dir; } mdp_entry;

/* The first FILE line of a .cue sheet: the file name it asks for, and whether that file is beside the sheet. 0 when the sheet has no FILE line. */

/* "A game is running": Stop Emulation (back to the list), Exit (the program closes) or Cancel. Returns 1, 2 or 0. With Auto
   Resume on, a box offers to keep the game for the next time (*keep). */
static int exit_ask(HWND owner, int *keep)
{
  typedef HRESULT (WINAPI *TaskDialogIndirect_t)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
  static const TASKDIALOG_BUTTON buttons[] = { { 101, L"Stop Emulation" }, { 102, L"Exit" } };
  TaskDialogIndirect_t td = NULL;
  HMODULE cc = GetModuleHandleA("comctl32.dll");
  int answer = IDCANCEL;
  BOOL checked = TRUE;

  *keep = 1;
  if (cc) td = (TaskDialogIndirect_t)GetProcAddress(cc, "TaskDialogIndirect");
  if (td)
  {
    TASKDIALOGCONFIG cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = owner;
    cfg.pszWindowTitle = L"FinalBurn Neo EX";
    cfg.pszMainIcon = TD_INFORMATION_ICON;
    if (gui.autosave && netplay_state() == NP_IDLE)
    {
      cfg.pszVerificationText = L"Resume this game next time";
      cfg.dwFlags |= TDF_VERIFICATION_FLAG_CHECKED;
    }
    cfg.pszMainInstruction = L"A game is running.";
    cfg.pszContent = L"Stop the emulation and go back to the game list, or exit the program?";
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.cButtons = 2;
    cfg.pButtons = buttons;
    cfg.nDefaultButton = IDCANCEL;
    if (FAILED(td(&cfg, &answer, NULL, &checked))) answer = IDCANCEL;
    if (cfg.pszVerificationText) *keep = checked ? 1 : 0;
    return answer == 101 ? 1 : (answer == 102 ? 2 : 0);
  }
  /* Without task dialogs: Yes = Stop Emulation, No = Exit. */
  answer = MessageBoxA(owner, "A game is running.\n\nYes: Stop Emulation (back to the game list)\nNo: Exit\nCancel: carry on", APP_NAME,
                       MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
  return answer == IDYES ? 1 : (answer == IDNO ? 2 : 0);
}

/* The Auto Resume question, with a "Do not ask again" box that remembers the answer. Returns 1 to resume. */
static int resume_ask(void)
{
  typedef HRESULT (WINAPI *TaskDialogIndirect_t)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
  static const TASKDIALOG_BUTTON buttons[] = { { IDYES, L"Resume" }, { IDNO, L"Start Fresh" } };
  TaskDialogIndirect_t td = NULL;
  HMODULE cc;
  int answer = IDNO, remember = 0;

  if (gui.resume_choice == 1) return 1;
  if (gui.resume_choice == 2) return 0;

  cc = GetModuleHandleA("comctl32.dll");
  if (cc) td = (TaskDialogIndirect_t)GetProcAddress(cc, "TaskDialogIndirect");
  if (td)
  {
    TASKDIALOGCONFIG cfg;
    BOOL checked = FALSE;
    memset(&cfg, 0, sizeof(cfg));
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = g_hwnd;
    cfg.pszWindowTitle = L"FinalBurn Neo EX";
    cfg.pszMainIcon = TD_INFORMATION_ICON;
    cfg.pszMainInstruction = L"Resume where you left off?";
    cfg.pszVerificationText = L"Do not ask again";
    cfg.cButtons = 2;
    cfg.pButtons = buttons;
    cfg.nDefaultButton = IDYES;
    if (SUCCEEDED(td(&cfg, &answer, NULL, &checked))) remember = checked ? 1 : 0;
    else answer = IDNO;
  }
  else
  {
    answer = MessageBoxA(g_hwnd, "Resume where you left off?", APP_NAME, MB_YESNO | MB_ICONQUESTION);
  }

  if (remember && (answer == IDYES || answer == IDNO))
  {
    gui.resume_choice = (answer == IDYES) ? 1 : 2;
    config_save();
  }
  return answer == IDYES;
}


int emu_load_rom(const char *path)
{
  char attempt[GUI_PATH_LEN];
  int was_fullscreen = 0;
  int resumed = 0;

  gui_combos_release();
  if (!path || !path[0]) return 0;

  lstrcpynA(attempt, path, sizeof(attempt));

  /* Checked before the current game is closed: a missing file, a folder, or a
     file that is not a game type must not end the game that is running. */
  {
    DWORD attr = GetFileAttributesA(attempt);

    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
    {
      char msg[GUI_PATH_LEN + 160];
      int i, in_recent = 0, in_played = history_last(attempt) != 0;
      for (i = 0; i < GUI_RECENT_MAX; i++)
        if (gui.recent[i][0] && !lstrcmpiA(gui.recent[i], attempt)) in_recent = 1;

      if (!in_recent && !in_played)
      {
        wsprintfA(msg, "Could not find:\n\n%s", attempt);
        MessageBoxA(g_hwnd, msg, APP_NAME, MB_OK | MB_ICONWARNING);
      }
      else
      {
        wsprintfA(msg, "Could not find:\n\n%s\n\nRemove it from the %s?", attempt,
                  in_recent && in_played ? "recent files and the recently played list" : in_recent ? "recent files" : "recently played list");
        if (MessageBoxA(g_hwnd, msg, APP_NAME, MB_YESNO | MB_ICONWARNING) == IDYES)
        {
          int k = 0;
          for (i = 0; i < GUI_RECENT_MAX; i++)
            if (gui.recent[i][0] && lstrcmpiA(gui.recent[i], attempt)) { if (k != i) lstrcpynA(gui.recent[k], gui.recent[i], GUI_PATH_LEN); k++; }
          for (; k < GUI_RECENT_MAX; k++) gui.recent[k][0] = '\0';
          if (in_played) history_remove(attempt);
          rebuild_recent_menu();
          config_save();
          browser_refilter();
        }
      }
      return 0;
    }

    if (!browser_console_for_path(attempt)) return 0;     /* not a game: nothing happens, and it is not remembered */
  }

  was_fullscreen = gui.fullscreen;      /* opening another game from fullscreen stays in fullscreen */
  emu_close_rom();

  {
    char err[1000];

    fb_set_frameskip(gui.frameskip);
    fb_set_socd(gui.socd);
    fb_set_force60(gui.force60);
    fb_set_hiscores(gui.hiscores);
    fb_set_depth32(gui.depth32);
    fb_set_neogeo(gui.neogeo_mode, gui.memcard);
    fb_set_autogun(gui.auto_gun && !netplay_active());
    fb_set_more(gui.patched, gui.cpu_clock, gui.analog_speed, gui.diag_input, gui.core_xhair);
    fb_set_audio_interp(gui.sample_interp, gui.fm_interp);
    fb_set_audio_extra(gui.core_rate, config.filter == 1);
    setcheck_link_dependencies(attempt);       /* (a parent set kept in another game folder is made known to the core) */
    if (!fb_load(attempt, err, sizeof(err)))
    {
      MessageBoxA(g_hwnd, err[0] ? err : "FinalBurn Neo could not start this game.", APP_NAME, MB_OK | MB_ICONWARNING);
      gui_status("Loading failed");
      return 0;
    }
  }

  lstrcpynA(rom_path, attempt, sizeof(rom_path));
  split_basename(rom_path, rom_base, sizeof(rom_base));
  {
    char hw[96];
    browser_hardware_for_path(rom_path, hw, sizeof(hw));
    gui_hardware_folder(hw, rom_console_buf, sizeof(rom_console_buf));
    rom_console = rom_console_buf;
  }
  if (fb_no_machine()) gui_notify("This set did not start: the screen says what is wrong with it");
  rom_crc = 0;
  rom_crc_pending = 0;
  {
    WIN32_FILE_ATTRIBUTE_DATA fa;                    /* (a big set, or one on a slow drive, is read later: reading it here froze the window) */

    if (GetFileAttributesExA(rom_path, GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > (128u << 20))) rom_crc_pending = 1;
    else rom_crc = file_crc32(rom_path);
  }
  np_no_save = 0;
  np_rom_sha_ready = 0;
  gui_pergame_begin(rom_base);        /* the controls of this game, if it has a file of them */

  emu_running = 1;
  gui_input_service_log_reset();
  gui_input_layout_follow();                  /* (the default buttons of the players follow the picture of this game: Standard, Neo Geo and Capcom, Sega) */
  emu_paused = 0;
  browser_panel_show(0);
  rewind_reset();

  emu_apply_audio_settings();        /* the sound output follows the rate the core makes its sound at */
  video_viewport_changed();

  input_press_logged = 0;
  if (rom_crc_pending) gui_log("Game file: %s (CRC32 of the file is read when it is first needed)", rom_path);
  else gui_log("Game file: %s (CRC32 of the file %08lX)", rom_path, rom_crc);
  session_frames = session_slow = 0;
  session_work_max = 0.0;
  session_start = GetTickCount();
  log_game_report();
  gui_diag_start();          /* with Enable Log: the frame rate and the sound queue of the first seconds are logged (crackling sound shows as an empty queue) */
  config_add_recent(rom_path);
  history_game_started(rom_path);
  config_save();

  rebuild_recent_menu();
  update_title();
  gui_update_menu();
  if (!browser_rect_valid && !IsZoomed(g_hwnd) && !gui.fullscreen && !IsIconic(g_hwnd)) { GetWindowRect(g_hwnd, &browser_rect); browser_rect_valid = 1; }
  if (!IsZoomed(g_hwnd)) gui_resize_to_player_size();      /* a maximized window stays maximized */
  {
    char shown[240];

    game_display_name(shown, sizeof(shown));
    gui_status_persistent("Running %s", shown);
  }

  if ((gui.fullscreen_on_load || was_fullscreen) && !gui.fullscreen)
  {
    video_set_fullscreen(1);
    gui_update_menu();
  }

  next_frame_time = 0.0;

  if (gui.autosave && !resume_prompt_blocked && netplay_state() == NP_IDLE)
  {
    char sp[GUI_PATH_LEN];
    FILE *rf;

    state_path(AUTO_SLOT, sp, sizeof(sp));
    rf = fopen(sp, "rb");
    if (rf)
    {
      char mk[GUI_PATH_LEN];

      fclose(rf);
      /* While a resume point is in use a small marker file lies next to it (it goes after a couple of seconds of play). One
         still there at the next start means the program ended right after resuming: that resume point is dropped, so a bad
         one cannot keep the game from starting. */
      gui_snprintf(mk, (int)sizeof(mk), "%s.resuming", sp);
      if (file_exists(mk))
      {
        DeleteFileA(mk);
        state_delete(AUTO_SLOT);
        gui_log("The resume point of this game was dropped: the program ended right after using it last time");
        gui_notify("The saved resume point was dropped (the program ended right after using it last time)");
      }
      else if (resume_ask())
      {
        FILE *mf = fopen(mk, "wb");
        if (mf) { fputc('1', mf); fclose(mf); lstrcpynA(resume_marker, mk, sizeof(resume_marker)); resume_marker_frames = 0; }
        emu_load_state(AUTO_SLOT);
        resumed = 1;
      }
    }
  }

  /* Skip Intro on Launch: runs the first seconds at full speed (a press of a game button ends it). */
  if (!resumed && !resume_prompt_blocked && gui.skip_len > 0 && netplay_state() == NP_IDLE)
  {
    static const int secs[6] = { 5, 10, 15, 20, 25, 30 };
    skip_frames_left = (int)(secs[(gui.skip_len - 1) % 6] * emu_frame_rate());
    gui_notify("Skipping the intro (press a button to stop)");
  }
  return 1;
}


const char *emu_rom_filename(void)
{
  return rom_base;
}

const char *emu_rom_path(void)
{
  return rom_path;
}

/* Emulation > Clean Reset (Reset and Clear Saved Memory): an Atomiswave game is started again with what it keeps in its saved memory (credits, its own settings, high scores) cleared. */
void emu_reset_clear(void)
{
  if (!emu_running || !fb_core_is_flycast() || netplay_active()) return;
  if (MessageBoxA(g_hwnd, "Start the game again and clear its saved memory?\n\nWhat the game keeps there is lost: its credits, its own settings and its high scores.",
                  APP_NAME, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
  gui_log("Game reset, with its saved memory cleared");
  if (!fb_restart_clear())
  {
    MessageBoxA(g_hwnd, "The game could not be started again.", APP_NAME, MB_OK | MB_ICONWARNING);
    emu_close_rom();
    return;
  }
  undo_valid = 0;
  waveout_flush();
  emu_paused = 0;
  rewind_reset();
  next_frame_time = 0.0;
  emu_apply_audio_settings();
  video_viewport_changed();
  gui_update_menu();
  gui_notify("Reset, saved memory cleared");
}

void emu_reset(void)
{
  if (!emu_running) return;

  gui_log("Game reset");

  fb_reset();
  undo_valid = 0;   /* the state "Undo Load State" would restore no longer matches this machine */
  waveout_flush();
  gui_notify("Reset");
}

/****************************************************************************
 * Open dialog
 ****************************************************************************/

static int is_directory(const char *path)
{
  DWORD attr;

  if (!path || !path[0]) return 0;
  attr = GetFileAttributesA(path);
  return (attr != INVALID_FILE_ATTRIBUTES) && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void browse_for_rom(void)
{
  char file[GUI_PATH_LEN] = "";
  const char *start_dir = NULL;

  /* Always start in the ROM directory chosen for the browser, no matter
     where the last ROM was picked from. */
  if (is_directory(gui.rom_dir)) start_dir = gui.rom_dir;
  else if (is_directory(osd_path("ROMs"))) start_dir = osd_path("ROMs");      /* no ROM directory chosen: the ROMs folder beside the program, not Documents */

  if (gui_pick_file(g_hwnd, GUI_PICK_ROM, "Open Game",
        "Game Sets\0*.zip;*.7z\0"
        "All Files\0*.*\0\0",
        start_dir, file, sizeof(file)))
    emu_load_rom(file);
}

/****************************************************************************
 * Emulation
 ****************************************************************************/

/****************************************************************************
 * Netplay glue -- everything netplay.c needs to know about the emulator
 ****************************************************************************/

static void np_message(const char *text, int level);

static int np_preflight(char *err, int err_len)
{
  if (!emu_running)
  {
    lstrcpynA(err, "Load a game first.", err_len);
    return 0;
  }
  return 1;
}

static void np_add(np_info *info, const char *name, unsigned value)
{
  if (info->n_settings < NP_MAX_SETTINGS)
  {
    info->name[info->n_settings] = name;
    info->value[info->n_settings] = value;
    info->n_settings++;
  }
}

static void np_collect(np_info *info)
{
  /* Anything here that differs between the two PCs changes what the game
     does, so the connection is refused (and the name shown) if it does. */
  if (!np_rom_sha_ready)
  {
    size_t n = 0;
    uint8 *data = read_whole_file(rom_path, &n);        /* the game's file as it is: both PCs need the same set */

    memset(np_rom_sha, 0, sizeof(np_rom_sha));
    if (data) { np_sha256(data, n, np_rom_sha); free(data); }
    np_rom_sha_ready = 1;
  }
  memcpy(info->rom_sha, np_rom_sha, 32);

  np_add(info, "Sample Rate", (unsigned)fb_sample_rate());
  np_add(info, "Player 1 Device", (unsigned)fb_device(0));        /* (a gun or a mouse is sent for each of the first two players: both PCs need the same devices) */
  np_add(info, "Player 2 Device", (unsigned)fb_device(1));
  {
    unsigned h = 2166136261u;
    int i;

    for (i = 0; i < fb_option_count(); i++)
    {
      const char *t = fb_option_key(i), *v = fb_option_val(i, fb_option_cur(i));
      static const char *const local_only[] = { "fbneo-socd", "fbneo-sample-interpolation", "fbneo-fm-interpolation", "fbneo-lowpass-filter", "fbneo-rumble", "fbneo-hiscores", "fbneo-allow-depth-32", "fbneo-lightgun-crosshair-emulation" };
      int k, skip = 0;

      for (k = 0; k < (int)(sizeof(local_only) / sizeof(local_only[0])); k++) if (!strcmp(t, local_only[k])) skip = 1;
      if (skip) continue;                                      /* (what only changes this PC's sound, picture or controller does not have to match) */
      for (; *t; t++) { h ^= (unsigned char)*t; h *= 16777619u; }
      for (; *v; v++) { h ^= (unsigned char)*v; h *= 16777619u; }
    }
    np_add(info, "Game Options (DIP switches)", h);
  }
}

static int np_start_logged;          /* the first state hash of a session is written to the log (the two logs show whether the games started alike) */

static void np_begin(void)
{
  /* Both machines start from the same power-on state: the core is loaded again, so nothing of what was played is left in it. */
  fb_set_socd(3);
  fb_set_hiscores(0);
  fb_netplay_saves(1);                                     /* (the saves of an earlier game would make the two PCs start differently) */
  np_start_logged = 0;
  if (!fb_restart())
  {
    np_message("The game could not be started again for netplay.", 1);
    netplay_disconnect(NULL);
    return;
  }
  undo_valid = 0;   /* the state "Undo Load State" would restore no longer matches this machine */
  waveout_flush();
  emu_paused = 0;
  auto_paused_by_focus = 0;
  auto_paused_by_minimize = 0;
  np_no_save = 1;
  rewind_reset();
  next_frame_time = 0.0;

  gui_update_menu();
  status_apply_prefixes();
}

static void np_end(void)
{
  gui_update_menu();
  status_apply_prefixes();
}

static unsigned long long np_state_hash(void)
{
  unsigned long long h = fb_state_hash();

  if (!np_start_logged) { np_start_logged = 1; gui_log("Netplay: the state of the game when the session started: hash %08lX%08lX", (unsigned long)(h >> 32), (unsigned long)(h & 0xFFFFFFFFu)); }
  return h;
}

static const char *np_game_title(void)
{
  return rom_base;
}

/* Frames per second the game really runs at, as the core reports it. */
double emu_frame_rate(void)
{
  return fb_active() ? fb_fps() : 60.0;
}

/* File name of the loaded game without folder or extension. */
const char *emu_rom_base(void)
{
  return rom_base;
}

/* Problems the person has to read are shown from emulation_step(), between
   frames. netplay code can report one from inside the core's frame (the input
   callback), and a modal dialog there would run the message loop -- repaints
   and all -- in the middle of an emulated frame. */
static char np_pending_msg[700];

static void np_message(const char *text, int level)
{
  if (level) lstrcpynA(np_pending_msg, text, sizeof(np_pending_msg));
  else       gui_notify("%s", text);
  status_apply_prefixes();
}

static const np_host_t np_iface =
{
  np_preflight, np_collect, np_begin, np_end, np_state_hash, np_game_title, np_message
};

/* Things that would change the game's state on one PC only. Blocked while a
   session is running. */
/* The settings that are options of the FinalBurn Neo core (or need its machine) and do nothing for an Atomiswave game, which the Flycast core runs: grayed in the
   menus and in Settings while one runs (the choice stays as it is, and counts again for the next FinalBurn Neo game). */
int gui_aw_inapplicable(int id)
{
  if (!emu_running || !fb_core_is_flycast()) return 0;
  if (id >= IDM_SET_RUNAHEAD_BASE && id < IDM_SET_RUNAHEAD_BASE + 3) return 1;          /* Run-Ahead (off for these games) */
  if (id >= IDM_SET_NEOMODE_BASE && id < IDM_SET_NEOMODE_BASE + 7) return 1;            /* Neo Geo mode, memory card */
  if (id >= IDM_SET_MEMCARD_BASE && id < IDM_SET_MEMCARD_BASE + 3) return 1;
  if (id >= IDM_SET_PATCHED_BASE && id < IDM_SET_PATCHED_BASE + 3) return 1;            /* patched romsets, CPU clock */
  if (id >= IDM_SET_CPUCLOCK_BASE && id < IDM_SET_CPUCLOCK_BASE + 9) return 1;
  if (id >= IDM_SET_ANALOGSPD_BASE && id < IDM_SET_ANALOGSPD_BASE + 7) return 1;        /* analog speed, diagnostic input, the core's crosshair */
  if (id >= IDM_SET_DIAGINPUT_BASE && id < IDM_SET_DIAGINPUT_BASE + 8) return 1;
  if (id >= IDM_SET_COREXH_BASE && id < IDM_SET_COREXH_BASE + 4) return 1;
  if (id >= IDM_SET_CORERATE_BASE && id < IDM_SET_CORERATE_BASE + 2) return 1;          /* the core's sample rate, sample and FM interpolation, low-pass filter */
  if (id >= IDM_SET_SAMPLEINT_BASE && id < IDM_SET_SAMPLEINT_BASE + 3) return 1;
  if (id >= IDM_SET_FMINT_BASE && id < IDM_SET_FMINT_BASE + 2) return 1;
  if (id == IDM_AUDIO_LOWPASS) return 1;
  if (id == IDM_OPT_HISCORES || id == IDM_OPT_FORCE60 || id == IDM_OPT_DEPTH32) return 1;       /* high scores, 60 Hz, 32-bit color: options of the FinalBurn Neo core */
  if (id >= IDM_VIDEO_FRAMESKIP_BASE && id < IDM_VIDEO_FRAMESKIP_BASE + 13) return 1;   /* Frameskip (FinalBurn Neo's own) */
  return 0;
}

static int np_command_locked(int id)
{
  if (!netplay_active()) return 0;

  if (id == IDM_EMU_PAUSE || id == IDM_EMU_RESET || id == IDM_EMU_RESET_CLEAR) return 1;
  if (id == IDM_FILE_SAVESTATE || id == IDM_FILE_LOADSTATE || id == IDM_FILE_STATEMGR || id == IDM_FILE_LOADSTATEFILE || id == IDM_FILE_SAVESTATEFILE) return 1;
  if (id == IDM_INPUT_PAUSEMENU || id == IDM_TOOLS_GAMEOPT || id == IDM_EMU_CHEATS) return 1;
  if (id == IDM_EMU_SPEEDUP || id == IDM_EMU_SPEEDDOWN || id == IDM_EMU_SPEEDRESET) return 1;
  if (id == IDM_EMU_UNDOLOAD || id == IDM_EMU_UNDOSAVE || id == IDM_EMU_FASTFWD || id == IDM_EMU_REWINDNOW) return 1;
  if (id >= IDM_FILE_LOADSLOT_BASE && id < IDM_FILE_LOADSLOT_BASE + GUI_SLOT_MAX) return 1;
  if (id >= IDM_FILE_LOADBACKUP_BASE && id < IDM_FILE_LOADBACKUP_BASE + 3) return 1;
  if (id >= IDM_FILE_SAVESLOT_BASE && id < IDM_FILE_SAVESLOT_BASE + GUI_SLOT_MAX) return 1;
  if (id >= IDM_ACCEL_QUICKSAVE && id <= IDM_ACCEL_SLOT_PREV) return 1;
  if (id >= IDM_FILE_SLOT_BASE && id < IDM_FILE_SLOT_BASE + GUI_SLOT_MAX) return 1;
  /* What changes the game itself: the other PC would not have it (the options of both PCs were compared when the session began, and a change now ends it with "lost sync"). */
  if (id >= IDM_SET_NEOMODE_BASE && id < IDM_SET_NEOMODE_BASE + 7) return 1;
  if (id >= IDM_SET_MEMCARD_BASE && id < IDM_SET_MEMCARD_BASE + 3) return 1;
  if (id >= IDM_SET_PATCHED_BASE && id < IDM_SET_PATCHED_BASE + 3) return 1;
  if (id >= IDM_SET_CPUCLOCK_BASE && id < IDM_SET_CPUCLOCK_BASE + 9) return 1;
  return 0;
}

/****************************************************************************
 * Recording
 ****************************************************************************/

/* Something blocking just ran on the frame thread (finishing a recording, writing a screenshot): the frame clock and the
   fps count start again, so the pause is not made up for by a burst of frames or shown as a drop in fps. */
static void frame_clock_restart(void)
{
  next_frame_time = 0.0;
  frames_this_second = 0;
  fps_tick = GetTickCount();
  gui_diag_start();                       /* with Enable Log, the next seconds are logged: fps, slowest frame, sound queue */
}

static void record_stop_ex(int async)
{
  char path[GUI_PATH_LEN], err[256];
  int failed;

  if (!recorder_active()) return;

  failed = recorder_failed();
  lstrcpynA(path, recorder_path(), sizeof(path));
  lstrcpynA(err, recorder_error(), sizeof(err));

  if (async) recorder_stop_async(); else recorder_stop();
  frame_clock_restart();

  status_apply_prefixes();
  gui_update_menu();

  if (failed)
  {
    char msg[GUI_PATH_LEN + 384];
    wsprintfA(msg, "Recording stopped: %s\n\nWhat was recorded up to that point was kept in:\n%s", err, path);
    MessageBoxA(g_hwnd, msg, APP_NAME, MB_OK | MB_ICONWARNING);
  }
  else
  {
    gui_log("Recording file: %s", path);
    gui_notify("Recording saved");
  }
}

static void record_stop(void)
{
  record_stop_ex(0);
  recorder_stop();       /* also waits for a recording that was stopped in the background and is still being finished */
}

static void record_start(int mode)
{
  char path[GUI_PATH_LEN];

  if (!emu_running || recorder_active()) return;

  /* Each kind in a folder of its own inside recordings, and in it a folder for the console. */
  recording_file_path((mode == REC_VIDEO) ? "Video" : (mode == REC_GIF) ? "GIF" : "Audio",
                      (mode == REC_VIDEO) ? "mp4" : (mode == REC_GIF) ? "gif" : "wav", path, (int)sizeof(path));

  recorder_set_video_options(gui.rec_scale + 1, gui.rec_quality ? 2 << gui.rec_quality : 0, gui.rec_tv);
  if (!recorder_start(mode, path, fb_sample_rate(), emu_frame_rate()))
  {
    char msg[512];
    wsprintfA(msg, "Could not start recording:\n\n%s", recorder_error());
    MessageBoxA(g_hwnd, msg, APP_NAME, MB_OK | MB_ICONWARNING);
    return;
  }

  gui_update_menu();
  gui_notify("Recording %s", (mode == REC_VIDEO) ? "video + audio" : (mode == REC_GIF) ? "an animated GIF" : "audio only");
}

/* `record`: this is a normal-speed frame, so it belongs in a recording.
   Fast-forward and frame-advance frames are left out, which keeps the picture
   and sound continuous instead of leaving gaps or sped-up sections. */
static double timer_lag_frames;   /* how far behind schedule, in frames; only used when sound is off */

/* Waiting for the display's refresh (VSync) can take up to a whole refresh.
   Only allowed when there is room for that: at least two frames of sound queued
   (or, with sound off, the frame timer not running behind). */
static void set_vsync_allowed(void)
{
  int ok;

  if (gui.sound_enabled && !waveout_broken()) ok = (waveout_pending() >= 2);
  else                   ok = (timer_lag_frames < 0.5);
  video_set_vsync_allowed(ok);
}




/* What the taskbar button shows: rewind history left, fast forward, or a recording under way. */
static void taskbar_update(int rewinding, int rewind_pct, int fast)
{
  int rec = recorder_active();

  if (rewinding)          taskbar_progress(g_hwnd, 1, rewind_pct);
  else if (fast)          taskbar_progress(g_hwnd, 2, 0);
  else if (rec == REC_GIF) { int p = (int)(recorder_seconds() * 100 / 6); taskbar_progress(g_hwnd, 1, p > 100 ? 100 : p); }
  else if (rec)           taskbar_progress(g_hwnd, 2, 0);
  else                    taskbar_progress(g_hwnd, 0, 0);
}

static double now_seconds(void);

static void p2_crosshair_draw(void);
static void p2_crosshair_restore(void);
static unsigned diag_samples;                   /* sound samples the core made in the last second (for the log) */

static void run_one_frame(int present_video, int record)
{
  int samples;

  rewind_resume();      /* (a game that was rewound goes back to the picture that was shown before it runs on) */
  /* FinalBurn Neo runs the frame and hands over the picture (into the frame buffer) and the sound. A change
     of the picture setting is dealt with first: clearing the buffer afterwards would blank the frame just drawn. */
  if (bitmap.viewport.changed & 1)
  {
    bitmap.viewport.changed &= ~1;
    video_viewport_changed();
  }
  /* The sound queue's fill goes to the core before the frame: its Auto and Manual frameskip skip drawing when it runs low (never in a netplay session or while recording). */
  if (gui.sound_enabled && gui.latency > 0 && !waveout_broken() && !netplay_active() && !recorder_active())
  {
    int occ = waveout_pending() * 100 / gui.latency;

    fb_set_audio_status(occ, occ < 25);
  }
  else fb_set_audio_status(100, 0);
  fb_set_runahead(netplay_active() ? 0 : gui.runahead);
  fb_set_audio_extra(gui.core_rate, config.filter == 1);            /* (Sample Rate and the LowPass filter are the core's options; the first applies at the next start) */
  fb_set_hiscores(netplay_active() ? 0 : gui.hiscores);          /* (the high scores change what is in the game's memory: no PC of a netplay game loads them) */
  fb_set_socd(netplay_active() ? 3 : gui.socd);                /* (both PCs of a netplay game use the same SOCD, the core's own: what each PC chose would split them) */
  samples = fb_run_frame(soundframe, (int)(sizeof(soundframe) / sizeof(soundframe[0]) / 2));
  if (!netplay_active()) ramsearch_frame();                  /* (frozen values from the Cheat Search) */
  if (samples > 0) diag_samples += (unsigned)samples;
  if (fb_take_rate_change()) emu_apply_audio_settings();      /* the core changed its sound rate: the sound output takes the new one */
  if (config.mono)                          /* Mono Output */
  {
    int j;
    for (j = 0; j < samples; j++)
    {
      int m = (soundframe[2 * j] + soundframe[2 * j + 1]) / 2;
      soundframe[2 * j] = soundframe[2 * j + 1] = (int16)m;
    }
  }

  /* Sound at every game speed (Emulation > Game Speed, Slow Motion). Faster than normal: only every Nth frame's sound is
     played, at its own pitch (so it is choppy). Slower: the sound is stretched to last longer, so it plays lower. */
  if (gui.sound_enabled && waveout_pending() < gui.latency && samples > 0)
  {
    double eff = netplay_active() ? 100.0 : (double)speed_pct;     /* the speed in percent */
    int play = 1;

    if (eff > 101.0)
    {
      static int phase;
      int n = (int)(eff / 100.0 + 0.5);
      play = (phase++ % n) == 0;
    }

    if (play)
    {
      static int16 stretched[2 * 4200], silent[2 * 4200];
      const int16 *src = soundframe;
      int n_out = samples;

      if (eff < 99.0 && samples <= 1024)
      {
        int j;
        n_out = (int)(samples * 100.0 / eff + 0.5);
        if (n_out > 4200) n_out = 4200;
        for (j = 0; j < n_out; j++)          /* linear interpolation between neighboring samples */
        {
          double pos = (double)j * (double)samples / (double)n_out;
          int a = (int)pos, b = (a + 1 < samples) ? a + 1 : a;
          double f = pos - (double)a;
          stretched[2 * j]     = (int16)(soundframe[2 * a]     + (soundframe[2 * b]     - soundframe[2 * a])     * f);
          stretched[2 * j + 1] = (int16)(soundframe[2 * a + 1] + (soundframe[2 * b + 1] - soundframe[2 * a + 1]) * f);
        }
        src = stretched;
      }

      /* "Mute When Inactive": silence of the same length keeps the timing the sound sets. */
      if (gui.mute_unfocused && GetActiveWindow() == NULL && n_out * 2 <= (int)(sizeof(silent) / sizeof(silent[0])))
      {
        memset(silent, 0, (size_t)n_out * 2 * sizeof(int16));
        src = silent;
      }

      while (n_out > 0)                      /* the device takes up to 2048 frames at a time */
      {
        int c = n_out > 2048 ? 2048 : n_out;
        waveout_submit(src, c);
        src += 2 * c;
        n_out -= c;
      }
    }
  }

  if (record && recorder_active())
  {
    recorder_capture(soundframe, samples);
    if (recorder_failed() || recorder_done()) record_stop_ex(1);
  }

  /* Limit Redraws: the game runs on, but the picture is only drawn this often (also while a long list is open in Game Options: drawing the picture
     for the window of the list took the time the list needed to scroll, and the game fell to 40 frames a second). */
  if (present_video && (gui.frame_cap > 0 || list_busy) && !recorder_active())
  {
    static double last_present;
    double now = now_seconds(), gap = list_busy ? 0.1 : 1.0 / (double)(20 + 10 * gui.frame_cap);
    if (now - last_present < gap * 0.92) present_video = 0;
    else last_present = now;
  }

  if (present_video)
  {
    double d0 = now_seconds(), d1;
    set_vsync_allowed();
    p2_crosshair_draw();
    video_frame();
    p2_crosshair_restore();
    d1 = now_seconds() - d0;
    if (d1 > diag_draw) diag_draw = d1;
  }

  frames_this_second++;
  session_frames++;

  if (resume_marker[0] && ++resume_marker_frames >= 120)      /* the resumed game has run for a while: the resume point is fine */
  {
    DeleteFileA(resume_marker);
    resume_marker[0] = '\0';
  }

  /* A frame that was skipped was never drawn, so its picture is stale. */
  rewind_capture_tick(soundframe, samples);
}

static double now_seconds(void)
{
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return (double)c.QuadPart / (double)perf_freq.QuadPart;
}

static double diag_last, diag_gap, diag_work;   /* the slowest frame, and the longest wait between two frames, in the last second */
static DWORD diag_until;            /* log the frame rate and the sound queue each second until this time (after a controller change) */

void gui_diag_start(void)
{
  diag_until = GetTickCount() + 12000;
}

static void tick_fps(void)
{
  DWORD now = GetTickCount();

  if (now - fps_tick > 1500)      /* the clock stood still (a pause, a dragged window): a fresh second, not one stretched over the gap */
  {
    frames_this_second = 0;
    fps_tick = now;
    return;
  }

  if (now - fps_tick >= 1000)
  {
    int fps = (int)(((DWORD)frames_this_second * 1000) / (now - fps_tick));
    video_report_fps(fps);
    status_set_fps(fps);
    if (gui.log_on && (int)(diag_until - now) > 0)
      gui_log("The first seconds, or after a controller change: %d fps, sound queue %d of %d, slowest frame %d ms (drawing %d ms), longest wait between frames %d ms, core sound %u samples/s of %d Hz, %s%s", fps,
              gui.sound_enabled ? waveout_pending() : -1, gui.latency, (int)(diag_work * 1000.0), (int)(diag_draw * 1000.0), (int)(diag_gap * 1000.0), diag_samples, fb_sample_rate(),
              emu_paused ? "paused" : "running", (gui.sound_enabled && waveout_broken()) ? ", sound device lost" : "");
    diag_work = diag_gap = diag_draw = 0.0;
    diag_samples = 0;
    frames_this_second = 0;
    fps_tick = now;

    if (recorder_active() || netplay_state() != NP_IDLE) status_apply_prefixes();
  }
}

/* Input > Hotkeys changed a shortcut: the table Windows reads them from, and the menu labels. */
void gui_hotkeys_changed(void)
{
  HACCEL old = g_accel;
  g_accel = hotkeys_build_accel();
  if (old) DestroyAcceleratorTable(old);
  hotkeys_apply_menu();
}

/* The screen row just under the menu bar of the window, from the bar itself (its height follows the display scale and the
   Large interface, which a fixed system metric does not); the system's height when the bar is not there. */
static int fs_menu_bottom(const RECT *wr)
{
  MENUBARINFO mbi;

  mbi.cbSize = sizeof(mbi);
  if (GetMenu(g_hwnd) && GetMenuBarInfo(g_hwnd, OBJID_MENU, 0, &mbi) && mbi.rcBar.bottom > wr->top) return mbi.rcBar.bottom + 1;
  return wr->top + GetSystemMetrics(SM_CYMENU);
}

/* Shows or hides the menu bar while fullscreen. Driven by the mouse: see
   tick_fullscreen_menu_hover() below. */
static void set_fullscreen_menu(int show)
{
  int showing = (GetMenu(g_hwnd) != NULL);
  RECT bar_rc;

  if (show == showing) return;

  GetWindowRect(g_hwnd, &bar_rc);
  bar_rc.bottom = fs_menu_bottom(&bar_rc);                     /* where the bar ends, before it goes */
  SetMenu(g_hwnd, show ? g_menu : NULL);
  if (show) theme_paint_menubar(g_hwnd, 1);

  if (!show)
  {
    /* Menu bar just got detached. Every way of asking Windows to redraw
       the non-client area on its own (DrawMenuBar()+InvalidateRect(),
       RedrawWindow() with RDW_FRAME, an actual resize-and-restore)
       failed to reliably clear it in testing -- painting directly over
       where it was doesn't depend on any of that, it's just an ordinary
       GDI fill like every other frame in this app already does. */
    HDC hdc = GetDC(NULL);

    if (hdc)
    {
      FillRect(hdc, &bar_rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
      ReleaseDC(NULL, hdc);
    }
  }

  video_invalidate();
  InvalidateRect(g_hwnd, NULL, TRUE);
}

/* The mouse pointer hides after it has been still for a while (Settings > Input > Hide Mouse Pointer), in fullscreen
   and over a running game in a window. Hiding repeats ShowCursor(FALSE) because its internal counter has to go
   negative; any movement brings the pointer back. */
static void tick_cursor_hide(void)
{
  static const int ms[6] = { 0, 0, 2000, 3000, 5000, 10000 };      /* Never, Always (hidden at once), After 2, 3, 5, 10 seconds */
  static POINT last;
  static DWORD last_move;
  static int hidden;
  POINT p;
  RECT rc;
  DWORD now = GetTickCount();
  int idx = (gui.cursor_idle >= 0 && gui.cursor_idle < 6) ? gui.cursor_idle : 3;
  int over_game = 0, limit = ms[idx], always = (idx == 1);

  if (always) limit = 1;

  if (GetCursorPos(&p) && GetClientRect(g_hwnd, &rc))
  {
    POINT c = p;
    ScreenToClient(g_hwnd, &c);
    if (gui.fullscreen) over_game = 1;
    else if (emu_running && PtInRect(&rc, c) && GetForegroundWindow() == g_hwnd)
    {
      HWND w = WindowFromPoint(p);
      char cls[32] = "";
      if (w && w != g_hwnd) GetClassNameA(w, cls, sizeof(cls));
      over_game = (w == g_hwnd) || lstrcmpA(cls, "FBNEXD3D11Surface") == 0 || lstrcmpA(cls, "FBNEXD3D12Surface") == 0;   /* the picture, not the status bar or toolbar */
    }
  }

  if (limit == 0 || !over_game || in_modal_loop || menu_loop_active || gui_cursor_depth > 0)    /* (a window that asked for the pointer is open) */
  {
    last_move = now;
    if (hidden) { while (ShowCursor(TRUE) < 0) { } hidden = 0; }
    last = p;
    return;
  }

  if (always)                                  /* hidden at once and kept so, moving or not */
  {
    if (!hidden) { while (ShowCursor(FALSE) >= 0) { } hidden = 1; }
    last = p;
    last_move = now;
    return;
  }

  if (p.x != last.x || p.y != last.y)
  {
    last = p;
    last_move = now;
    if (hidden) { while (ShowCursor(TRUE) < 0) { } hidden = 0; }
    else if (ShowCursor(TRUE) < 1) { while (ShowCursor(TRUE) < 0) { } }      /* hidden by something else (a window's own count): moving shows it */
    else ShowCursor(FALSE);                                                   /* it was visible: the count goes back */
  }
  else if (!hidden && now - last_move >= (DWORD)limit)
  {
    while (ShowCursor(FALSE) >= 0) { }
    hidden = 1;
  }
}

/* Fullscreen: the menu bar appears when the cursor touches the top edge of
   the screen and goes away again once the cursor leaves the bar. The cursor
   itself stays visible, and hides after a few idle seconds (repeated
   ShowCursor(FALSE) calls, since its internal counter needs to go negative
   to actually hide); any movement brings it back. */
static void tick_fullscreen_menu_hover(void)
{
  POINT p;
  RECT rc;

  if (!gui.fullscreen) return;
  if (in_modal_loop || menu_loop_active) return;             /* a menu or dialog is open: the person is using the mouse */
  if (gui_clean_window_on())                                 /* Hide All Bars: the bars stay away, the mouse at the top edge brings nothing */
  {
    if (GetMenu(g_hwnd)) { browser_fullscreen_toolbar(0); set_fullscreen_menu(0); }
    return;
  }
  if (!GetCursorPos(&p) || !GetWindowRect(g_hwnd, &rc)) return;

  if (GetMenu(g_hwnd)) theme_paint_menubar(g_hwnd, 0);   /* the item under the mouse lights up */

  if (!GetMenu(g_hwnd))
  {
    if (p.y <= rc.top + 1 && p.x >= rc.left && p.x < rc.right)
    {
      set_fullscreen_menu(1);
      browser_fullscreen_toolbar(1);   /* the toolbar comes with the menu bar */
    }
  }
  else if (p.y > fs_menu_bottom(&rc) + browser_fullscreen_toolbar_shown_height() + 1 ||
           p.x < rc.left || p.x >= rc.right)
  {
    browser_fullscreen_toolbar(0);
    set_fullscreen_menu(0);
  }
  else
  {
    static DWORD last_refresh;
    DWORD now = GetTickCount();

    if (now - last_refresh > 400) { last_refresh = now; browser_fullscreen_toolbar_refresh(); }
  }
}

static void tick_status_expiry(void)
{
  DWORD now = GetTickCount();

  if (status_transient_until && now >= status_transient_until)
  {
    status_transient_until = 0;
    status_apply_prefixes();
  }
}


/* Sound normally sets the pace. If the device disappears (headset unplugged,
   driver reset) it would otherwise either stall the game or let it run flat
   out, so the frame timer takes over until the device can be opened again.
   Returns 1 while the timer should be used. */
static int audio_pacing_lost(void)
{
  static DWORD last_try;
  DWORD now;

  if (!gui.sound_enabled || !waveout_broken()) return 0;

  now = GetTickCount();
  if (now - last_try > 2000)
  {
    last_try = now;
    gui_log("Sound: the device is lost, trying to open it again");
    waveout_close();
    if (waveout_open(run_rate_now()))
    {
      waveout_set_volume(gui.volume);
      return 0;
    }
  }
  return 1;
}

/* Buffers are queued but the device is not finishing any. */
static void audio_recover(void)
{
  static DWORD last;
  static int stage;
  DWORD now = GetTickCount();

  if (now - last > 10000) stage = 0;
  last = now;
  gui_log("Sound: the device stopped finishing buffers, recovering (step %d)", stage + 1);

  if (stage++ == 0)
  {
    waveout_flush();                       /* first try: just clear the queue */
  }
  else
  {
    waveout_close();                       /* then reopen the device */
    if (waveout_open(run_rate_now())) waveout_set_volume(gui.volume);
    else gui_status("The sound device is not responding; running without it for now");
  }
}

/* Rewind History Size: the memory the history may use. Returns 0 when it could not be had. */
static int rewind_apply_memory(void)
{
  static const int mb[5] = { 128, 256, 512, 768, 1024 };
  return rewind_set_memory(mb[gui.rewind_memory < 0 || gui.rewind_memory > 4 ? 1 : gui.rewind_memory]);
}

static void on_command(int id);
static void emulation_step(void);

/****************************************************************************
 * Frame pacer
 *
 * While a window of this program is open (Settings, Controls...) or being dragged, Windows runs that window's own message
 * loop, and the game only gets a turn when a message reaches the main window. A timer (WM_TIMER) is the lowest priority
 * message there is and ticks at the system clock's 15 ms at best, so the game stuttered. This thread posts an ordinary
 * message every 2 ms instead, which the loops dispatch ahead of timers, painting and mouse moves.
 ****************************************************************************/

#define WM_APP_PACE (WM_APP + 41)
#define WM_APP_FSBAR (WM_APP + 42)           /* fullscreen: paint the menu bar dark again */
static int fs_bar_sel = -1;              /* the title of the menu bar that is open (fullscreen) */

static HANDLE pace_ev, pace_thr;
static volatile LONG pace_quit, pace_pending;
static int pace_depth;

static DWORD WINAPI pace_proc(LPVOID arg)
{
  (void)arg;
  for (;;)
  {
    WaitForSingleObject(pace_ev, INFINITE);        /* signalled while a window is open */
    if (pace_quit) break;
    if (g_hwnd && !InterlockedExchange(&pace_pending, 1)) PostMessage(g_hwnd, WM_APP_PACE, 0, 0);
    Sleep(2);
  }
  return 0;
}

/* A window of this program that runs its own message loop opens (on) or closes (off). */
void gui_pace(int on)
{
  if (!pace_ev)
  {
    pace_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (pace_ev) pace_thr = CreateThread(NULL, 0, pace_proc, NULL, 0, NULL);
    if (pace_thr) SetThreadPriority(pace_thr, THREAD_PRIORITY_ABOVE_NORMAL);
  }
  if (!pace_ev) return;
  if (on) { if (pace_depth++ == 0) SetEvent(pace_ev); }
  else if (pace_depth > 0 && --pace_depth == 0) ResetEvent(pace_ev);
}

static void pace_shutdown(void)
{
  if (!pace_thr) return;
  pace_quit = 1;
  SetEvent(pace_ev);
  if (WaitForSingleObject(pace_thr, 500) != WAIT_OBJECT_0) return;         /* (still running: its handles stay open, the process is ending anyway) */
  CloseHandle(pace_thr);
  CloseHandle(pace_ev);
  pace_thr = NULL;
  pace_ev = NULL;
}

/* The clock, power and scheduling the frame loop depends on. By default Windows wakes a waiting thread on a 15.6 ms
   tick (a 1 ms wait lasts up to 15 ms, so a frame comes late and the sound queue runs dry at the first hiccup), and
   recent versions let the system ignore a program's own request for a finer clock when its window is hidden or the
   machine is saving power. */
static void timing_boost(void)
{
  typedef struct { ULONG Version, ControlMask, StateMask; } PWR_THROTTLE;
  typedef BOOL (WINAPI *set_info_fn)(HANDLE, int, LPVOID, DWORD);
  typedef HANDLE (WINAPI *mm_char_fn)(LPCSTR, LPDWORD);
  HMODULE k = GetModuleHandleA("kernel32.dll"), av;
  set_info_fn set_info = k ? (set_info_fn)(void *)GetProcAddress(k, "SetProcessInformation") : NULL;

  timeBeginPeriod(1);
  if (set_info)
  {
    PWR_THROTTLE p;
    p.Version = 1;
    p.ControlMask = 0x1 | 0x4;       /* execution speed, ignore timer resolution */
    p.StateMask = 0;                 /* ... both left to this program, not throttled */
    set_info(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &p, sizeof(p));
  }
  SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);

  av = LoadLibraryExA("avrt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);       /* the multimedia scheduler: a game thread is kept on time */
  if (av)
  {
    mm_char_fn fn = (mm_char_fn)(void *)GetProcAddress(av, "AvSetMmThreadCharacteristicsA");
    DWORD idx = 0;
    if (fn) fn("Games", &idx);
  }
}

static int step_nested;
void gui_list_busy(int on)
{
  if (on) list_busy++;
  else if (list_busy > 0) list_busy--;
}

void gui_run_step(void)
{
  static int busy;
  if (busy || !emu_running) return;
  busy = 1;
  step_nested++;
  emulation_step();
  step_nested--;
  busy = 0;
}

/* Settings-window choices that have no menu item: a base command plus one per item,
   each backed by one number in gui. */
/* The menus are drawn by the program (with the Modern font) or by the system: after the Style changed. */
static void apply_menu_font(void)
{
  HMENU old = g_menu;
  int attached = GetMenu(g_hwnd) != NULL;               /* (not in fullscreen: the bar is detached then) */

  if (gui.large_ui) return;                              /* (The Large interface draws the menus itself, in either style) */

  /* A new menu is made, as at the start: changing the items of the old one in place left the sizes Windows had worked out for them. */
  g_menu = LoadMenuA(g_inst, MAKEINTRESOURCEA(IDR_MAINMENU));
  if (!g_menu) { g_menu = old; return; }
  video_menu_replaced(old, g_menu);                       /* (in fullscreen the old bar is only kept for the way back) */
  i18n_language_menu(g_menu, gui.language);
  i18n_menu(g_menu);
  theme_set_menu_bar(g_menu);
  if (theme_menus_owner()) theme_ownerdraw_menu(g_menu);
  theme_menu_icons(g_menu);
  hotkeys_apply_menu();
  if (attached) SetMenu(g_hwnd, g_menu);
  rebuild_recent_menu();
  rebuild_filter_menu();
  gui_update_menu();
  DrawMenuBar(g_hwnd);
  theme_unconvert_menu(old);                             /* (gives back the strings and pictures the owner-drawn items held) */
  DestroyMenu(old);
}

static const struct { int base, n; int *val; } setgroups[] =
{
  { IDM_SET_STEREO_BASE,    4, &gui.stereo_idx },
  { IDM_SET_MOUSESENS_BASE, 7, &gui.mouse_sens },
  { IDM_SET_RUNAHEAD_BASE,  3, &gui.runahead },
  { IDM_SET_CORERATE_BASE,  2, &gui.core_rate },
  { IDM_SET_NEOMODE_BASE,   7, &gui.neogeo_mode },
  { IDM_SET_MEMCARD_BASE,   3, &gui.memcard },
  { IDM_SET_PATCHED_BASE,   3, &gui.patched },
  { IDM_SET_CPUCLOCK_BASE,  9, &gui.cpu_clock },
  { IDM_SET_ANALOGSPD_BASE, 7, &gui.analog_speed },
  { IDM_SET_DIAGINPUT_BASE, 8, &gui.diag_input },
  { IDM_SET_COREXH_BASE,    4, &gui.core_xhair },
  { IDM_SET_GUNPTR_BASE,    3, &gui.gun_pointer },
  { IDM_SET_SAMPLEINT_BASE, 3, &gui.sample_interp },
  { IDM_SET_FMINT_BASE,     2, &gui.fm_interp },
  { IDM_SET_GUNX_BASE,      7, &gui.gun_ox },
  { IDM_SET_GUNY_BASE,      7, &gui.gun_oy },
  { IDM_SET_GUNBORDER_BASE, 5, &gui.gun_border },
  { IDM_SET_STICKSHAPE_BASE, 4, &gui.stick_shape },
  { IDM_SET_CROSSFEED_BASE, 4, &gui.crossfeed },
  { IDM_SET_XHSTYLE_BASE,   9, &gui.xh_style },
  { IDM_SET_XHCOLOR_BASE,   6, &gui.xh_color },
  { IDM_SET_XHSIZE_BASE,    4, &gui.xh_size },
  { IDM_SET_BARCOLOR_BASE,  7, &gui.bar_color },
  { IDM_SET_FSMODE_BASE,    2, &gui.fs_exclusive },
  { IDM_SET_COVERSHAPE_BASE, 3, &gui.cover_shape },
  { IDM_SET_ACCENT_BASE,    GUI_ACCENT_MAX + 1, &gui.accent },      
  { IDM_SET_TBSIZE_BASE,    3, &gui.toolbar_size },
  { IDM_SET_CURSORIDLE_BASE, 6, &gui.cursor_idle },
  { IDM_SET_FRAMECAP_BASE,  5, &gui.frame_cap },
  { IDM_SET_BASS_BASE,      4, &gui.bass },
  { IDM_SET_AUTOSAVE_BASE,  5, &gui.autosave_min },
  { IDM_SET_SKIPLEN_BASE,   7, &gui.skip_len },
  { IDM_SET_REWINDSPEED_BASE, 4, &gui.rewind_speed },
  { IDM_SET_OSDPOS_BASE,    4, &gui.osd_pos },
  { IDM_SET_OSDTIME_BASE,   7, &gui.osd_time },
  { IDM_SET_BACKEND_BASE,   4, &gui.audio_backend },
  { IDM_SET_OSDSIZE_BASE,   4, &gui.osd_size },
  { IDM_SET_OSDCOLOR_BASE,  8, &gui.osd_color },
  { IDM_SET_OSDLINES_BASE,  7, &gui.osd_lines },
  { IDM_VIDEO_LCDCOLOR_BASE, 3, &gui.lcd_color },
  { IDM_VIDEO_FILTER_MODE_BASE, 5, &gui.smooth },
  { IDM_SET_FPSPOS_BASE,    4, &gui.fps_pos },
  { IDM_SET_STYLE_BASE,     2, &gui.ui_style },
};

/* The Picture Adjustments sliders: the command id of each, the number it sets, and its range. */
static const struct { int id; int *val; int lo, hi, def, step; } sliders[] =
{
  { IDM_SET_BRIGHT_BASE,   &gui.adj_bright,  -50,  50,   0,  5 },
  { IDM_SET_CONTRAST_BASE, &gui.adj_contrast, 50, 150, 100, 10 },
  { IDM_SET_SATUR_BASE,    &gui.adj_sat,       0, 200, 100, 10 },
  { IDM_SET_GAMMA_BASE,    &gui.adj_gamma,    50, 150, 100, 10 },
  { IDM_SET_HUE_BASE,      &gui.adj_hue,     -30,  30,   0, 10 },
};

/* The step of a slider: how much one notch changes its value. */
int gui_slider_step(int id)
{
  size_t k;
  for (k = 0; k < sizeof(sliders) / sizeof(sliders[0]); k++) if (sliders[k].id == id) return sliders[k].step;
  return 10;
}

int gui_slider_range(int id, int *lo, int *hi, int *def)
{
  size_t k;
  for (k = 0; k < sizeof(sliders) / sizeof(sliders[0]); k++)
    if (sliders[k].id == id) { *lo = sliders[k].lo; *hi = sliders[k].hi; *def = sliders[k].def; return 1; }
  return 0;
}

int gui_slider_get(int id)
{
  size_t k;
  for (k = 0; k < sizeof(sliders) / sizeof(sliders[0]); k++) if (sliders[k].id == id) return *sliders[k].val;
  return 0;
}

void gui_slider_set(int id, int v)
{
  size_t k;
  for (k = 0; k < sizeof(sliders) / sizeof(sliders[0]); k++)
    if (sliders[k].id == id)
    {
      v = (v >= 0 ? v + sliders[k].step / 2 : v - sliders[k].step / 2) / sliders[k].step * sliders[k].step;      /* in steps (10: 1.10, 1.20 ... for Gamma; 5 for Brightness) */
      if (v < sliders[k].lo) v = sliders[k].lo;
      if (v > sliders[k].hi) v = sliders[k].hi;
      *sliders[k].val = v;
      video_adjust_changed();
    }
}

/* The sliders are saved when the thumb is let go (every step of a drag would write the file). */
void gui_slider_commit(void)
{
  config_save();
}

/* The entries of a drop-down filled at run time; returns how many, and which is chosen. */
int gui_dyn_list(int base, char names[][96], int max, int *cur)
{
  int n = 0, i;

  *cur = 0;
  if (base == IDM_SET_DEVICE_BASE)
  {
    char dev[16][96];
    int nd = waveout_list_devices(dev, 16);
    FBN_CPY(names[n++], "Windows Default");
    for (i = 0; i < nd && n < max; i++)
    {
      lstrcpynA(names[n], dev[i], 96);
      if (gui.audio_device[0] && !*cur && !strncmp(dev[i], gui.audio_device, strlen(gui.audio_device))) *cur = n;      /* (a name saved earlier may be cut short) */
      n++;
    }
  }
  else if (base == IDM_OPT_LANGUAGE_BASE)                          /* English, then the files of the Languages folder */
  {
    char found[31][48];
    int nl = i18n_list(found, 30);

    FBN_CPY(names[n++], "System");
    FBN_CPY(names[n++], "English");
    *cur = !lstrcmpiA(gui.language, "System") ? 0 : 1;
    for (i = 0; i < nl && n < max; i++)
    {
      { char shown[48]; i18n_language_name(found[i], shown, sizeof(shown)); lstrcpynA(names[n], shown, 96); }
      if (!lstrcmpiA(found[i], gui.language)) *cur = n;
      n++;
    }
  }
  else if (base == IDM_SET_ADAPTER_BASE)
  {
    char an[8][96];
    int na = d3d11_adapter_list(an, 8);

    FBN_CPY(names[n++], "Auto");
    for (i = 0; i < na && n < max; i++)
    {
      lstrcpynA(names[n], an[i], 96);
      if (gui.video_adapter[0] && !lstrcmpiA(gui.video_adapter, an[i])) *cur = n;
      n++;
    }
  }
  else if (base == IDM_SET_FSMON_BASE)
  {
    char mn[8][96];
    int nm = video_monitor_list(mn, 8);

    FBN_CPY(names[n++], "Current Monitor");
    for (i = 0; i < nm && n < max; i++) lstrcpynA(names[n++], mn[i], 96);
    *cur = video_monitor_chosen() + 1;
  }
  else if (base == IDM_SET_FSRES_BASE)
  {
    int ws[60], hs[60], nm = video_fullscreen_modes(ws, hs, 59);
    FBN_CPY(names[n++], "Desktop Resolution");
    for (i = 0; i < nm && n < max; i++)
    {
      snprintf(names[n], 64, "%d x %d", ws[i], hs[i]);
      if (ws[i] == gui.fs_res_w && hs[i] == gui.fs_res_h) *cur = n;
      n++;
    }
  }
  return n;
}

/* The cover size choices of the grid view (Settings > General): pixels for Tiny to Extra Large (Medium is the default). Ctrl + wheel can
   set sizes in between; those show as the nearest choice. */
static const int cover_sizes[7] = { 48, 64, 96, 128, 176, 216, 256 };

/* Settings > Emulation > Fast Forward Speed: the choices; a ratio from the settings file or the command line in between shows as the nearest. */
static const int ff_ratios[7] = { 2, 3, 4, 6, 8, 12, 16 };
static int ff_index(void)
{
  int i, best = 0;
  for (i = 1; i < 7; i++)
    if (abs(gui.fast_forward_ratio - ff_ratios[i]) < abs(gui.fast_forward_ratio - ff_ratios[best])) best = i;
  return best;
}

static int cover_size_index(void)
{
  int i, best = 0;
  for (i = 1; i < 7; i++)
    if (abs(gui.browser_grid_size - cover_sizes[i]) < abs(gui.browser_grid_size - cover_sizes[best])) best = i;
  return best;
}

int gui_setgroup_state(int id)
{
  size_t k;

  /* choices that are no longer in a menu */
  if (id >= IDM_TOOLS_SHOT_BASE && id < IDM_TOOLS_SHOT_BASE + 3) return gui.shot_mode == id - IDM_TOOLS_SHOT_BASE;
  if (id >= IDM_TOOLS_SHOTSIZE_BASE && id < IDM_TOOLS_SHOTSIZE_BASE + 4) return gui.shot_size == id - IDM_TOOLS_SHOTSIZE_BASE;
  if (id >= IDM_SET_RECSIZE_BASE && id < IDM_SET_RECSIZE_BASE + 4) return gui.rec_scale == id - IDM_SET_RECSIZE_BASE;
  if (id >= IDM_SET_RECQUAL_BASE && id < IDM_SET_RECQUAL_BASE + 5) return gui.rec_quality == id - IDM_SET_RECQUAL_BASE;
  if (id >= IDM_SET_RECSHAPE_BASE && id < IDM_SET_RECSHAPE_BASE + 3) return gui.rec_tv == id - IDM_SET_RECSHAPE_BASE;
  if (id >= IDM_EMU_REWINDMEM_BASE && id < IDM_EMU_REWINDMEM_BASE + 5) return gui.rewind_memory == id - IDM_EMU_REWINDMEM_BASE;       /* the Rewind submenu is gone: Settings asks here */

  if (id >= IDM_SET_UISIZE_BASE && id < IDM_SET_UISIZE_BASE + 2) return (gui.large_ui ? 1 : 0) == id - IDM_SET_UISIZE_BASE;
  if (id >= IDM_SET_COVERSIZE_BASE && id < IDM_SET_COVERSIZE_BASE + 7) return cover_size_index() == id - IDM_SET_COVERSIZE_BASE;
  if (id >= IDM_SET_FFSPEED_BASE && id < IDM_SET_FFSPEED_BASE + 7) return ff_index() == id - IDM_SET_FFSPEED_BASE;
  for (k = 0; k < sizeof(setgroups) / sizeof(setgroups[0]); k++)
    if (id >= setgroups[k].base && id < setgroups[k].base + setgroups[k].n)
      return *setgroups[k].val == id - setgroups[k].base;
  return -1;
}

static void stereo_apply(void)
{
  static const int pct[4] = { 50, 100, 150, 200 };
  waveout_set_width(pct[gui.stereo_idx >= 0 && gui.stereo_idx < 4 ? gui.stereo_idx : 1]);
  waveout_set_enhance(gui.bass, gui.normalize, gui.overdrive);
  waveout_set_crossfeed(gui.crossfeed);
}

static BOOL CALLBACK redraw_all_cb(HWND w, LPARAM lp)
{
  (void)lp;
  RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);      /* the program's windows, with the new accent color */
  return TRUE;
}

int gui_setgroup_set(int id)
{
  size_t k;

  if (id >= IDM_SET_RUNAHEAD_BASE && id < IDM_SET_RUNAHEAD_BASE + 3) gui.cli_keep_runahead = -1;      /* (a choice made in Settings is kept, whatever the command line said) */
  if (id >= IDM_SET_FFSPEED_BASE && id < IDM_SET_FFSPEED_BASE + 7)
  {
    gui.fast_forward_ratio = ff_ratios[id - IDM_SET_FFSPEED_BASE];
    gui.cli_keep_ff = 0;                                  /* (a choice made in Settings is kept, whatever the command line said) */
    return 1;
  }
  if (id >= IDM_SET_COVERSIZE_BASE && id < IDM_SET_COVERSIZE_BASE + 7)
  {
    gui.browser_grid_size = cover_sizes[id - IDM_SET_COVERSIZE_BASE];
    browser_cover_style_changed();                    /* rebuilds the covers at the new size when the grid is showing */
    return 1;
  }

  for (k = 0; k < sizeof(setgroups) / sizeof(setgroups[0]); k++)
    if (id >= setgroups[k].base && id < setgroups[k].base + setgroups[k].n)
    {
      *setgroups[k].val = id - setgroups[k].base;
      if (setgroups[k].base == IDM_SET_STEREO_BASE || setgroups[k].base == IDM_SET_CROSSFEED_BASE) stereo_apply();
      else if (setgroups[k].base == IDM_SET_BACKEND_BASE)
      {
        if (gui.sound_enabled)
        {
          waveout_close();
          if (waveout_open(run_rate_now())) waveout_set_volume(gui.volume);
          else gui_status("That sound output is not available; sound is off");
        }
      }
      else if (setgroups[k].base == IDM_SET_SAMPLEINT_BASE || setgroups[k].base == IDM_SET_FMINT_BASE) fb_set_audio_interp(gui.sample_interp, gui.fm_interp);
      else if (setgroups[k].base == IDM_SET_GUNPTR_BASE) config.gun_cursor[0] = config.gun_cursor[1] = (uint8)(gui.gun_pointer == 1);
      else if (setgroups[k].base == IDM_SET_NEOMODE_BASE || setgroups[k].base == IDM_SET_MEMCARD_BASE) fb_set_neogeo(gui.neogeo_mode, gui.memcard);
      else if (setgroups[k].base == IDM_SET_PATCHED_BASE || setgroups[k].base == IDM_SET_CPUCLOCK_BASE || setgroups[k].base == IDM_SET_ANALOGSPD_BASE || setgroups[k].base == IDM_SET_DIAGINPUT_BASE || setgroups[k].base == IDM_SET_COREXH_BASE)
        fb_set_more(gui.patched, gui.cpu_clock, gui.analog_speed, gui.diag_input, gui.core_xhair);
      else if (setgroups[k].base == IDM_SET_BARCOLOR_BASE || setgroups[k].base == IDM_VIDEO_LCDCOLOR_BASE) video_adjust_changed();
      else if (setgroups[k].base == IDM_SET_GUNBORDER_BASE || setgroups[k].base == IDM_VIDEO_FILTER_MODE_BASE)
      {
        video_force_redraw();
        if (setgroups[k].base == IDM_VIDEO_FILTER_MODE_BASE)                         /* (the log says what really draws it; a message only when it is not what was chosen) */
        {
          int note;
          const char *path = video_scaling_path(&note);

          gui_log("Scaling Filter %d: %s", gui.smooth, path);
          if (note) gui_status("Scaling Filter: %s", path);
        }
      }
      else if (setgroups[k].base == IDM_SET_OSDSIZE_BASE) { video_osd_font_changed(); video_invalidate(); }
      else if (setgroups[k].base == IDM_SET_OSDPOS_BASE || setgroups[k].base == IDM_SET_FPSPOS_BASE || setgroups[k].base == IDM_SET_OSDCOLOR_BASE || setgroups[k].base == IDM_SET_OSDLINES_BASE) video_invalidate();
      else if (setgroups[k].base == IDM_SET_COVERSHAPE_BASE) browser_cover_style_changed();
      else if (setgroups[k].base == IDM_SET_TBSIZE_BASE) browser_bars_changed();        /* the toolbar is laid out again at its new size */
      else if (setgroups[k].base == IDM_SET_ACCENT_BASE) EnumThreadWindows(GetCurrentThreadId(), redraw_all_cb, 0);
      else if (setgroups[k].base == IDM_SET_STYLE_BASE)
      {
        theme_apply_to_window(g_hwnd);                  /* the window frame, controls and fonts at once (Settings follows itself) */
        if (menu_loop_active) menu_rebuild_pending = 1;                  /* (the open menu stays, like the other View choices: the new menu bar is made when it closes) */
        else apply_menu_font();
        RedrawWindow(g_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
      }
      return 1;
    }
  return 0;
}

/* The in-game pause menu: opened with a pad button (Controls > Gamepad Hotkeys > Pause Menu) or its shortcut, moved with
   the D-pad / arrow keys, and left with B / Esc. The game is paused while it is up. */
static void pause_menu_labels(void)
{
  pm_items[4] = gui.sound_enabled ? "Sound Off" : "Sound On";
  pm_items[5] = gui.fullscreen ? "Leave Fullscreen" : "Fullscreen";
}

static void pause_menu_hide(void)
{
  if (!pm_open) return;
  pm_open = 0;
  video_show_menu(NULL, 0, 0);
}

static void pause_menu_close(int resume)
{
  pause_menu_hide();
  emu_paused = resume ? 0 : pm_was_paused;
  gui_update_menu();
}

static void pause_menu_choose(void)
{
  int sel = pm_sel;

  pause_menu_close(1);
  switch (sel)
  {
    case 1: on_command(IDM_ACCEL_QUICKSAVE); break;
    case 2: on_command(IDM_ACCEL_QUICKLOAD); break;
    case 3: on_command(IDM_FILE_SCREENSHOT); break;
    case 4: on_command(IDM_AUDIO_ENABLE); break;
    case 5: on_command(IDM_VIDEO_FULLSCREEN); break;
    case 6: on_command(IDM_EMU_RESET); break;
    case 7: on_command(IDM_EMU_STOP); break;
    default: break;
  }
}

static void pause_menu_move(int d)
{
  pm_sel = (pm_sel + d + PM_N) % PM_N;
  video_show_menu(pm_items, PM_N, pm_sel);
}

/* A key press while the pause menu is up: 1 = used it. */
static int pause_menu_key(WPARAM vk)
{
  if (!pm_open) return 0;
  switch (vk)
  {
    case VK_UP:     pause_menu_move(-1); return 1;
    case VK_DOWN:   pause_menu_move(1); return 1;
    case VK_RETURN: pause_menu_choose(); return 1;
    case VK_ESCAPE: pause_menu_close(0); return 1;
  }
  return 0;
}

/* Keeps the pointer inside the picture while a mouse or light gun game has the focus. */
static int mouse_confined;

static int confine_released;      /* the pointer was let go (another program had the focus, or the Windows key was pressed): it is held again by a click in the picture */

/* 1 while the game holds the mouse (a mouse / trackball keeps the pointer in the middle of the picture, a light gun hides the pointer): not while a
   menu or window of the program is open, another program has the focus, or the pointer was let go with the Windows key or Alt+Enter (see mouse_confine_update). */
int gui_mouse_held(void)
{
  return emu_running && !confine_released && !menu_loop_active && !in_modal_loop && GetForegroundWindow() == g_hwnd && !IsIconic(g_hwnd);
}

static void mouse_confine_update(void)
{
  int want = 0;

  if (!emu_running) confine_released = 0;                       /* a new game holds the pointer from its start */
  else
  {
    HWND fg = GetForegroundWindow();
    DWORD fpid = 0;

    if (fg) GetWindowThreadProcessId(fg, &fpid);
    /* The Start menu, Alt+Tab, another program: the pointer is free until the picture is clicked. One of the program's own windows
       (Settings, a dialog) is not that: the pointer is held again when the game has the focus back, as it always was. */
    if (fpid != GetCurrentProcessId() || (GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000) ||
        ((GetAsyncKeyState(VK_MENU) & 0x8000) && (GetAsyncKeyState(VK_RETURN) & 0x8000)))      /* (or Alt+Enter) */
    {
      if (!confine_released && gui_input_pointer_device()) gui_notify("Mouse released: click the picture to hold it again");
      confine_released = 1;
    }
    else if (confine_released && fg == g_hwnd && ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000)))
    {
      RECT d;
      POINT p, a, b;

      video_get_output_rect(&d, NULL, NULL);
      a.x = d.left; a.y = d.top; b.x = d.right; b.y = d.bottom;
      ClientToScreen(g_hwnd, &a);
      ClientToScreen(g_hwnd, &b);
      if (GetCursorPos(&p) && p.x >= a.x && p.x < b.x && p.y >= a.y && p.y < b.y) confine_released = 0;
    }
  }

  if (gui.confine_mouse && emu_running && !emu_paused && !confine_released && !menu_loop_active && GetForegroundWindow() == g_hwnd && !IsIconic(g_hwnd))
    want = gui_input_pointer_device();

  if (want)
  {
    RECT d;
    POINT a, b;
    RECT sr;

    video_get_output_rect(&d, NULL, NULL);
    a.x = d.left; a.y = d.top; b.x = d.right; b.y = d.bottom;
    ClientToScreen(g_hwnd, &a);
    ClientToScreen(g_hwnd, &b);
    sr.left = a.x; sr.top = a.y; sr.right = b.x; sr.bottom = b.y;
    if (sr.right > sr.left && sr.bottom > sr.top) { ClipCursor(&sr); mouse_confined = 1; }
  }
  else if (mouse_confined)
  {
    ClipCursor(NULL);
    mouse_confined = 0;
  }
}

/* Waits for input or the next frame. From a window's own message loop (the game keeps running behind Settings, say) the loop
   is the caller's, so there is nothing to wait for here. */
static void step_wait(DWORD n, const HANDLE *h, DWORD ms)
{
  if (step_nested) return;
  MsgWaitForMultipleObjects(n, h, FALSE, ms, QS_ALLINPUT);
}

static void emulation_step(void)
{
  int fast, i, count;
  DWORD now_ms = GetTickCount();

  stereo_apply();
  mouse_confine_update();

  tick_status_expiry();
  tick_cursor_hide();
  tick_fullscreen_menu_hover();
  backup_state_tick(now_ms);

  /* Keeps Windows from sleeping, dimming the screen or starting the screen saver while a game is open. */
  if (emu_running && gui.keep_awake)
  {
    static DWORD awake_tick;
    if (!awake_tick || now_ms - awake_tick > 5000)
    {
      awake_tick = now_ms ? now_ms : 1;
      SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    }
  }

  /* Accept a joining player, read the socket, run the handshake. */
  netplay_poll();

  if (np_pending_msg[0])
  {
    char text[300];

    lstrcpynA(text, np_pending_msg, sizeof(text));
    np_pending_msg[0] = '\0';
    MessageBoxA(g_hwnd, text, APP_NAME, MB_OK | MB_ICONWARNING);
    next_frame_time = 0.0;
  }

  if (emu_running && !in_modal_loop && !menu_stepping && pace_depth == 0 && !netplay_active())
  {
    int slot;

    slot = gui_input_save_slot_shortcut();
    if (slot >= 0)
    {
      gui.state_slot = slot;
      emu_save_state(slot);      /* reports its own result */
      gui_update_menu();
    }

    slot = gui_input_load_slot_shortcut();
    if (slot >= 0)
    {
      gui.state_slot = slot;
      emu_load_state(slot);      /* reports its own result */
      gui_update_menu();
    }
  }

  /* Gamepad hotkeys: a press of the button set for a shortcut. */
  if (emu_running && !in_modal_loop && !menu_stepping && pace_depth == 0 && !netplay_active())
  {
    int c = gui_input_pad_hotkey();
    if (c) on_command(c);
    if (pm_open)
    {
      int e = gui_input_menu_pad();
      if (e & 1) pause_menu_move(-1);
      else if (e & 2) pause_menu_move(1);
      else if (e & 4) pause_menu_choose();
      else if (e & 8) pause_menu_close(0);
    }
  }

  /* A session can't pause: the other player's game keeps waiting on this one. */
  if (netplay_active() && emu_paused)
  {
    emu_paused = 0;
    gui_update_menu();
  }

  if (!emu_running || emu_paused || in_modal_loop)
  {
    taskbar_update(0, 0, 0);
    if (emu_running && emu_paused && !netplay_active() && gui_input_frame_advance())
    {
      run_one_frame(1, 0);
      return;
    }

    /* Paused: the rewind key goes back one frame for each press (held longer, a frame after frame), the way the frame advance key goes on. */
    if (emu_running && emu_paused && !netplay_active() && gui.rewind)
    {
      static int rw_prev;
      static double rw_next;
      int down = gui_input_rewind() ? 1 : 0, fire = 0;
      double now = now_seconds();

      if (down && !rw_prev) { fire = 1; rw_next = now + 0.4; rewind_bar_ref = 0; }      /* (a new rewind: its bar starts full) */
      else if (down && now >= rw_next) { fire = 1; rw_next = now + 0.06; }
      rw_prev = down;
      if (fire)
      {
        if (rewind_step())
        {
          int left = rewind_status();
          if (left > rewind_bar_ref) rewind_bar_ref = left;
          if (gui.osd) video_show_rewind(rewind_bar_ref > 0 ? left * 1000 / rewind_bar_ref : 0, left * 10 / (int)(emu_frame_rate() + 0.5));
          set_vsync_allowed();
          video_frame();                      /* (rewind_step() already put the picture in bitmap.data) */
        }
        else gui_notify("Rewind limit reached");
        return;
      }
    }

    step_wait(0, NULL, 16);
    return;
  }

  if (gui.rewind && !netplay_active() && gui_input_rewind())
  {
    /* Matches normal playback's own cadence -- snapshots are now captured
       every single frame (see rewind.c), so popping one every 60th of a
       second reads as real-time-speed reverse motion instead of jumping. */
    double now = now_seconds();
    double base = rewind_step_seconds();                                   /* (a run of Flycast is two or three frames long: the step takes as long as the sound it holds) */
    double period = (gui.rewind_speed == 0 ? 2.0 : 1.0) * (base > 0.004 ? base : 1.0 / 60.0);         /* slow: a step every other 60th of a second */
    int steps = gui.rewind_speed == 2 ? 2 : gui.rewind_speed == 3 ? 4 : 1;      /* fast: two steps at a time, very fast: four */
    int rewind_ok, k;

    if (next_rewind_time == 0.0 || now - next_rewind_time > 0.5)
    {
      next_rewind_time = now;
      rewind_bar_ref = 0;                 /* a new rewind: its bar starts full */
    }
    else if (now < next_rewind_time)
    {
      step_wait(0, NULL, 1);
      return;
    }
    next_rewind_time += period;

    rewind_ok = rewind_step();
    for (k = 1; rewind_ok && k < steps; k++) if (!rewind_step()) break;       /* (the last step's picture and sound are the ones shown) */
    if (rewind_ok)
    {
      int audio_frames;
      const int16 *audio;

      rewind_hit_limit_notified = 0;

      {
        int left = rewind_status();
        if (left > rewind_bar_ref) rewind_bar_ref = left;
        taskbar_update(1, rewind_bar_ref > 0 ? left * 100 / rewind_bar_ref : 0, 0);
        if (gui.osd) video_show_rewind(rewind_bar_ref > 0 ? left * 1000 / rewind_bar_ref : 0, left * 10 / (int)(emu_frame_rate() + 0.5));
      }

      /* rewind_step() already restored bitmap.data directly -- no
         forward frame needed to regenerate it, just present what's
         there. */
      set_vsync_allowed();
      video_frame();

      /* Reversed sample order, not forward playback -- this is what
         actually produces the characteristic reversed-sound rewind
         effect, matching the reversed picture. */
      audio = rewind_get_audio(&audio_frames);
      if (gui.sound_enabled && audio_frames > 0 && waveout_pending() < gui.latency)
      {
        waveout_submit(audio, audio_frames);
      }
    }
    else if (!rewind_hit_limit_notified)
    {
      rewind_hit_limit_notified = 1;
      gui_notify("Rewind limit reached");
    }

    next_frame_time = 0.0;
    tick_fps();
    return;
  }

  if (!emu_running || netplay_active()) skip_frames_left = 0;
  fast = netplay_active() ? 0 : (gui_input_fast_forward() || skip_frames_left > 0);
  taskbar_update(0, 0, fast);

  {
    /* Fast forward shows a notice when it starts and when it stops, whether it is the held key or the tick. */
    if (fast != fast_osd_state)
    {
      fast_osd_state = fast;
      gui_notify(fast ? "Fast forward" : "Normal speed");
    }
  }

  if (!fast)
  {
    /* Lockstep: wait for the other player's input for this frame *before*
       touching the frame timer, or every stall would push the schedule
       forward without a frame being run and the game would slow down. */
    if (netplay_active() && !netplay_frame_ready())
    {
      HANDLE h = netplay_wait_handle();

      if (h) step_wait(1, &h, 4);
      else   step_wait(0, NULL, 4);
      return;
    }

    if (gui.sound_enabled && !audio_pacing_lost() && (speed_pct == 100 || netplay_active()))
    {
      /* Let the sound card set the pace. */
      if (waveout_pending() >= gui.latency)
      {
        if (waveout_stalled()) audio_recover();
        step_wait(0, NULL, 1);
        return;
      }
    }
    else
    {
      double now = now_seconds();
      double period = (1.0 / emu_frame_rate()) * 100.0 / (netplay_active() ? 100 : speed_pct);

      if (next_frame_time == 0.0 || now - next_frame_time > 0.5)
      {
        next_frame_time = now;
      }
      else if (now < next_frame_time)
      {
        step_wait(0, NULL, 1);
        return;
      }
      timer_lag_frames = (now - next_frame_time) / period;
      next_frame_time += period;
    }

    if (netplay_active())
    {
      /* Readiness was checked above. */
      netplay_frame_begin();
      run_one_frame(1, 1);
      netplay_frame_end();
    }
    else
    {
      double t0 = now_seconds();

      if (diag_last > 0.0 && t0 - diag_last > diag_gap) diag_gap = t0 - diag_last;
      run_one_frame(1, 1);
      diag_last = now_seconds();
      if (diag_last - t0 > diag_work) diag_work = diag_last - t0;
      if (diag_last - t0 > session_work_max) session_work_max = diag_last - t0;
      if (diag_last - t0 > 0.025) session_slow++;
    }
  }
  else
  {
    /* Draw one frame in every fast_forward_ratio to keep the window alive. */
    count = gui.fast_forward_ratio;
    for (i = 0; i < count; i++)
    {
      run_one_frame(i == count - 1, 0);
      if (skip_frames_left > 0)
      {
        /* A press of any game button ends the skip. */
        if (--skip_frames_left == 0 || (fb_pad[0] & ~(1u << RETRO_DEVICE_ID_JOYPAD_SELECT)))
          skip_frames_left = 0;
      }
    }
    next_frame_time = 0.0;
  }

  tick_fps();
}

/****************************************************************************
 * Commands
 ****************************************************************************/

/* Shaders need librashader.dll and the Direct3D 11 or 12 renderer; says so (once
   per attempt) when either is missing. Returns 1 when shaders can be used. */
int gui_shader_available(void)
{
  void *device;

  if (!shader_chain_available())
  {
    char text[MAX_PATH + 400];
    shader_chain_missing_text(text, (int)sizeof(text));
    MessageBoxA(g_hwnd, text, APP_NAME, MB_OK | MB_ICONWARNING);
    return 0;
  }
  if (!RENDERER_IS_DX(gui.renderer) || !video_dx_shader_device(&device))
  {
    MessageBoxA(g_hwnd, "Shaders need the Direct3D 11 or Direct3D 12 renderer.\n\n"
                        "Pick one under Video > Renderer first.",
                APP_NAME, MB_OK | MB_ICONWARNING);
    return 0;
  }
  return 1;
}

/* Switches to the shader preset at `path`, or turns shaders off when `path`
   is NULL or empty. Returns 1 on success. */
int gui_shader_scales(void)
{
  return gui.shader_preset_path[0] && RENDERER_IS_DX(gui.renderer);
}


int gui_set_shader(const char *path)
{
  if (!path || !path[0])
  {
    shader_chain_unload();
    gui.shader_preset_path[0] = '\0';
    gui_update_menu();
    config_save();
    return 1;
  }

  if (!gui_shader_available()) return 0;

  if (video_dx_load_shader(path))
  {
    lstrcpynA(gui.shader_preset_path, path, sizeof(gui.shader_preset_path));
    gui_update_menu();
    config_save();
    return 1;
  }

  {
    char msg[GUI_PATH_LEN + 128];
    wsprintfA(msg, "Could not load that shader preset:\n\n%s", shader_chain_last_error());
    MessageBoxA(g_hwnd, msg, APP_NAME, MB_OK | MB_ICONWARNING);
  }
  return 0;
}

/* A preset tried while the Preset Browser is open: loaded on the running game, no message box and no saving (the browser says what went wrong in its own
   window, and puts the old preset back when it is cancelled). Returns 1 when it is loaded (or none is wanted). */
int gui_set_shader_quiet(const char *path, char *err, int errlen)
{
  void *device;

  if (err && errlen > 0) err[0] = '\0';
  if (!path || !path[0])
  {
    shader_chain_unload();
    gui.shader_preset_path[0] = '\0';
    return 1;
  }
  if (!shader_chain_available()) { if (err) lstrcpynA(err, "librashader.dll is not available", errlen); return 0; }
  if (!RENDERER_IS_DX(gui.renderer) || !video_dx_shader_device(&device)) { if (err) lstrcpynA(err, "shaders need the Direct3D 11 or Direct3D 12 renderer", errlen); return 0; }
  if (video_dx_load_shader(path))
  {
    lstrcpynA(gui.shader_preset_path, path, sizeof(gui.shader_preset_path));
    return 1;
  }
  gui.shader_preset_path[0] = '\0';                     /* (the chain that was loaded is gone: nothing is loaded now) */
  if (err) lstrcpynA(err, shader_chain_last_error(), errlen);
  return 0;
}

void gui_shader_commit(void)
{
  gui_update_menu();
  config_save();
}

/* Set from the command line (see parse_command_line()). */
static int cli_fullscreen = -1;    /* -1: as set in the program */
static int cli_exit_on_close;
static char cli_profile[64];         /* --profile NAME: a controls profile to use (Controls window, Profiles) */
static int cli_state = -1;
static int cli_help;
static int cli_restarted;       /* --restarted: started by the Large interface's restart, so not handed to the copy that is closing */
static int restart_closing;     /* this copy is closing for that restart: no "stop the game?" question */
static int cli_mute, cli_paused, cli_scale = -1, cli_no_sound, cli_runahead = -1, cli_ff;
static char cli_state_file[GUI_PATH_LEN];

static void on_command_inner(int id);

/* The text of a menu item without its & and its shortcut. */
static void menu_item_text(HMENU menu, int pos_or_id, int by_pos, char *out, int len)
{
  char *p;
  out[0] = '\0';
  GetMenuStringA(menu, (UINT)pos_or_id, out, len, by_pos ? MF_BYPOSITION : MF_BYCOMMAND);
  if ((p = strchr(out, '\t')) != NULL) *p = '\0';
  for (p = out; *p; )
  {
    if (*p == '&') memmove(p, p + 1, strlen(p));     /* (a doubled && is rare enough to ignore) */
    else p++;
  }
}

/* The title of the popup that holds command `id` directly. */
static int menu_parent_title(HMENU menu, int id, char *out, int len)
{
  int i, n = GetMenuItemCount(menu);

  for (i = 0; i < n; i++)
  {
    HMENU sub = GetSubMenu(menu, i);
    int j, k;
    if (!sub) continue;
    k = GetMenuItemCount(sub);
    for (j = 0; j < k; j++)
      if ((int)GetMenuItemID(sub, j) == id) { menu_item_text(menu, i, 1, out, len); return 1; }
    if (menu_parent_title(sub, id, out, len)) return 1;
  }
  return 0;
}

/* Commands go through here: an option that changed and said nothing gets an on-screen message of its own
   ("Smooth Scaling: On", "Scanlines: 50%"). */
static void on_command(int id)
{
  UINT before = g_menu ? GetMenuState(g_menu, (UINT)id, MF_BYCOMMAND) : (UINT)-1;
  int shown = notify_count;

  if (gui.log_on)                                                         /* for the log: every command, with the name of its menu item */
  {
    char item[96] = "", group[96] = "";

    if (g_menu && before != (UINT)-1)
    {
      menu_item_text(g_menu, id, 0, item, sizeof(item));
      menu_parent_title(g_menu, id, group, sizeof(group));
    }
    gui_log("Command %d: %s%s%s", id, group, group[0] && item[0] ? " > " : "", item);
  }

  on_command_inner(id);

  if (!gui.osd_opts || before == (UINT)-1 || notify_count != shown || !g_menu) return;
  {
    UINT after = GetMenuState(g_menu, (UINT)id, MF_BYCOMMAND);
    MENUITEMINFOA mi;
    char item[96], group[96];

    if (after == (UINT)-1 || !((before ^ after) & MF_CHECKED)) return;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    mi.fMask = MIIM_FTYPE;
    GetMenuItemInfoA(g_menu, (UINT)id, FALSE, &mi);
    menu_item_text(g_menu, id, 0, item, sizeof(item));

    if (mi.fType & MFT_RADIOCHECK)           /* one of a group: the group's name and the choice */
    {
      if ((after & MF_CHECKED) && menu_parent_title(g_menu, id, group, sizeof(group)))
        gui_notify("%s: %s", group, item);
    }
    else if (!lstrcmpiA(item, "None") || !lstrcmpiA(item, "Off") || !lstrcmpiA(item, "Auto") || !lstrcmpiA(item, "Default"))
    {
      /* a label that means nothing on its own: said with the name of the menu it is in */
      if ((after & MF_CHECKED) && menu_parent_title(g_menu, id, group, sizeof(group))) gui_notify("%s: %s", group, item);
    }
    else
      gui_notify("%s: %s", item, (after & MF_CHECKED) ? "On" : "Off");
  }
}

/* ---- Light gun crosshair: a cursor made to the chosen shape, color and size (Settings > Input > Light Gun) ---- */

/* Is the pixel (x, y) of a size x size picture on the shape (grown by `grow` pixels, for the outline)? */
static int xh_hit(int style, int x, int y, int size, int grow)
{
  int c = size / 2, dx = x - c, dy = y - c, adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
  int t = size >= 32 ? 3 : 2, ht = t / 2 + grow, gap = size / 8;
  int rr = c - 3, d2 = dx * dx + dy * dy, lo = rr - ht, hi = rr + ht;
  int dr = size / 6 < 2 ? 2 : size / 6;
  int dotr = size / 10 < 1 ? 1 : size / 10;
  int ring = 0, arms = 0, ticks = 0, dot = 0;
  if (lo < 0) lo = 0;
  if (gap < 2) gap = 2;

  switch (style)
  {
    case 1:                                              /* plus */
      return (ady <= ht && adx <= c - 1 + grow) || (adx <= ht && ady <= c - 1 + grow);
    case 2:                                              /* plus with a gap in the middle */
      return (ady <= ht && adx <= c - 1 + grow && adx >= gap - grow) || (adx <= ht && ady <= c - 1 + grow && ady >= gap - grow);
    case 3:                                              /* dot */
      return d2 <= (dr + grow) * (dr + grow);
    case 4:  ring = 1; dot = 1; break;                   /* circle with a dot */
    case 5:  ring = 1; ticks = 1; break;                 /* circle with ticks */
    case 6:  ring = 1; arms = 2; dot = 1; break;         /* crosshair target: circle, long lines, dot */
    case 7:                                              /* diamond: a thick outline and a short tick inside each side; 8: and a small diamond in the middle */
    case 8:
    {
      int R = c - 1, d = adx + ady, th = t * 3 / 2, tw = ht - grow, cr = R / 6 < 2 ? 2 : R / 6;
      int t0 = R * 42 / 100, t1 = R * 62 / 100;

      if (d <= R + 2 * grow && d >= R - th - 2 * grow) return 1;                                   /* the outline */
      if (style == 8 && d <= cr + grow) return 1;                                           /* the middle */
      if (adx <= tw + grow && ady >= t0 - grow && ady <= t1 + grow) return 1;              /* the ticks (top, bottom) */
      if (ady <= tw + grow && adx >= t0 - grow && adx <= t1 + grow) return 1;             /* (left, right) */
      return 0;
    }
    default: return 0;
  }
  if (ring && d2 >= lo * lo && d2 <= hi * hi) return 1;
  if (dot && d2 <= (dotr + grow) * (dotr + grow)) return 1;
  if (ticks)                                             /* short marks across the circle at the four sides */
  {
    int tl = size / 5 < 3 ? 3 : size / 5;
    if (adx <= ht && ady >= rr - tl && ady <= rr + tl + grow) return 1;
    if (ady <= ht && adx >= rr - tl && adx <= rr + tl + grow) return 1;
  }
  if (arms == 2)                                         /* lines from the middle gap to the edge of the picture */
  {
    if (ady <= ht && adx >= gap - grow && adx <= c - 1 + grow) return 1;
    if (adx <= ht && ady >= gap - grow && ady <= c - 1 + grow) return 1;
  }
  return 0;
}

/* Player 2's crosshair (a light gun aimed with the right stick): drawn into the frame buffer in the shape, color and size of the Settings >
   Input crosshair just before the picture is shown, and the pixels under it put back right after, so it never stays in the picture. It
   is in the core's own picture, so Video > Rotation and the filters carry it along, and a screenshot or a recording shows it. */
static uint16 p2xh_save[2][120 * 120];
static int p2xh_x[2], p2xh_y[2], p2xh_w[2], p2xh_h[2];

static void p2_crosshair_draw_one(int pl)
{
  const fb_gun_t *g = pl ? &fb_gun2 : &fb_gun;
  static const int pct[4] = { 7, 10, 14, 20 };
  int pw = bitmap.viewport.w, ph = bitmap.viewport.h, size, cx, cy, x, y, style;
  unsigned fill, edge;
  COLORREF cc;

  p2xh_w[pl] = p2xh_h[pl] = 0;
  if (!bitmap.data || !emu_running || !(config.gun_cursor[1] || (fb_aw_gun_run() && gui.gun_pointer != 2)) || fb_device(pl) != FB_DEV_GUN || g->offscreen || pw < 16 || ph < 16) return;
  if (netplay_active())
  {
    if (pl == netplay_node()) return;                            /* (this PC's own gun is the pointer: only the others' are drawn) */
  }
  else if (pl == 0 && !gui_input_two_mice_active()) return;   /* (Player 1's gun is the pointer itself, unless it is a second mouse's) */
  size = ph * pct[gui.xh_size >= 0 && gui.xh_size < 4 ? gui.xh_size : 1] / 100;
  if (size < 9) size = 9;
  if (size > 119) size = 119;
  cx = (int)(((long long)(g->x + 0x7FFF) * (pw - 1)) / 65534);
  cy = (int)(((long long)(g->y + 0x7FFF) * (ph - 1)) / 65534);
  style = gui.xh_style ? gui.xh_style : 1;              /* (the Windows cross cannot be drawn into the picture: a plus is used) */
  cc = gui_xh_color_of(gui.xh_color);
  fill = (unsigned)(((GetRValue(cc) >> 3) << 11) | ((GetGValue(cc) >> 2) << 5) | (GetBValue(cc) >> 3));
  edge = fill == 0 ? 0xFFFFu : 0u;
  p2xh_x[pl] = cx - size / 2;
  p2xh_y[pl] = cy - size / 2;
  p2xh_w[pl] = size;
  p2xh_h[pl] = size;
  for (y = 0; y < size; y++)
  {
    int py = p2xh_y[pl] + y;

    if (py < 0 || py >= ph) continue;
    for (x = 0; x < size; x++)
    {
      int px = p2xh_x[pl] + x;
      uint16 *d;

      if (px < 0 || px >= pw) continue;
      d = (uint16 *)(bitmap.data + (size_t)py * bitmap.pitch) + px;
      p2xh_save[pl][y * 120 + x] = *d;
      if (xh_hit(style, x, y, size, 0)) *d = (uint16)fill;
      else if (xh_hit(style, x, y, size, 1)) *d = (uint16)edge;
    }
  }
}

static void p2_crosshair_draw(void)
{
  p2_crosshair_draw_one(0);
  p2_crosshair_draw_one(1);
}

static void p2_crosshair_restore(void)
{
  int x, y, pl, pw = bitmap.viewport.w, ph = bitmap.viewport.h;

  for (pl = 1; pl >= 0; pl--)                              /* (the last drawn is put back first) */
  {
    if (bitmap.data)
      for (y = 0; y < p2xh_h[pl]; y++)
      {
        int py = p2xh_y[pl] + y;

        if (py < 0 || py >= ph) continue;
        for (x = 0; x < p2xh_w[pl]; x++)
        {
          int px = p2xh_x[pl] + x;

          if (px < 0 || px >= pw) continue;
          *((uint16 *)(bitmap.data + (size_t)py * bitmap.pitch) + px) = p2xh_save[pl][y * 120 + x];
        }
      }
    p2xh_w[pl] = p2xh_h[pl] = 0;
  }
}

/* The color of entry i of the Crosshair Color list (the square shown beside its name). */
COLORREF gui_xh_color_of(int i)
{
  static const COLORREF c[6] = { RGB(255, 255, 255), RGB(255, 32, 32), RGB(32, 255, 32), RGB(255, 255, 32), RGB(32, 255, 255), RGB(0, 0, 0) };

  return c[i >= 0 && i < 6 ? i : 0];
}

/* The picture of crosshair shape `style` (in the chosen color, with its outline) in a square of `size` pixels at x, y of dc: the Settings list shows it beside the name. */
void gui_xh_preview(HDC dc, int x, int y, int size, int style)
{
  static HBITMAP cache[9];
  static unsigned cache_key[9];
  COLORREF fill = gui_xh_color_of(gui.xh_color), edge = fill == RGB(0, 0, 0) ? RGB(255, 255, 255) : RGB(0, 0, 0);
  unsigned key = (unsigned)(fill & 0xFFFFFF) | ((unsigned)size << 24);

  if (style == 0)                                        /* the cross Windows has: a thin plus in the window text color, in its own look */
  {
    HPEN pen = CreatePen(PS_SOLID, 1, theme_is_dark() ? RGB(255, 255, 255) : RGB(0, 0, 0));
    HGDIOBJ old = SelectObject(dc, pen);

    MoveToEx(dc, x, y + size / 2, NULL); LineTo(dc, x + size, y + size / 2);
    MoveToEx(dc, x + size / 2, y, NULL); LineTo(dc, x + size / 2, y + size);
    SelectObject(dc, old); DeleteObject(pen);
    return;
  }
  if (style < 0 || style >= 9) return;
  if (!cache[style] || cache_key[style] != key)           /* the shape is drawn once for each color and size, then only copied */
  {
    BITMAPINFO bi;
    unsigned *px = NULL;
    HBITMAP bmp;

    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader); bi.bmiHeader.biWidth = size; bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    if (!bmp || !px) { if (bmp) DeleteObject(bmp); return; }
    {
      int px_x, px_y;
      unsigned f = 0xFF000000u | ((unsigned)GetRValue(fill) << 16) | ((unsigned)GetGValue(fill) << 8) | GetBValue(fill);
      unsigned e = 0xFF000000u | ((unsigned)GetRValue(edge) << 16) | ((unsigned)GetGValue(edge) << 8) | GetBValue(edge);

      for (px_y = 0; px_y < size; px_y++)
        for (px_x = 0; px_x < size; px_x++)
          px[px_y * size + px_x] = xh_hit(style, px_x, px_y, size, 0) ? f : (xh_hit(style, px_x, px_y, size, 1) ? e : 0u);
    }
    if (cache[style]) DeleteObject(cache[style]);
    cache[style] = bmp;
    cache_key[style] = key;
  }
  {
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = mem ? SelectObject(mem, cache[style]) : NULL;
    BLENDFUNCTION bf;

    bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0; bf.SourceConstantAlpha = 255; bf.AlphaFormat = AC_SRC_ALPHA;
    if (mem) { AlphaBlend(dc, x, y, size, size, mem, 0, 0, size, size, bf); SelectObject(mem, old); DeleteDC(mem); }
  }
}

static HCURSOR gun_cursor(void)
{
  static HCURSOR cur;
  static int cur_key = -1;
  static const int sizes[4] = { 16, 24, 32, 48 };
  int size = DPIS(sizes[gui.xh_size >= 0 && gui.xh_size < 4 ? gui.xh_size : 1]), key;
  BITMAPINFO bi;
  HDC dc;
  HBITMAP color, mask;
  unsigned *px = NULL;
  ICONINFO ii;
  unsigned fill, edge;
  int x, y;

  if (size < 12) size = 12;
  if (size > 96) size = 96;
  key = gui.xh_style | (gui.xh_color << 4) | (gui.xh_size << 8) | (size << 12);
  if (cur && key == cur_key) return cur;

  memset(&bi, 0, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = size;
  bi.bmiHeader.biHeight = -size;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  dc = GetDC(NULL);
  color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
  ReleaseDC(NULL, dc);
  mask = CreateBitmap(size, size, 1, 1, NULL);
  if (!color || !px || !mask)
  {
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    return LoadCursor(NULL, IDC_CROSS);
  }
  { COLORREF cc = gui_xh_color_of(gui.xh_color); fill = 0xFF000000u | ((unsigned)GetRValue(cc) << 16) | ((unsigned)GetGValue(cc) << 8) | GetBValue(cc); }
  edge = (fill & 0xFFFFFF) == 0 ? 0xFFFFFFFFu : 0xFF000000u;                 /* (an outline of the opposite brightness) */
  for (y = 0; y < size; y++)
    for (x = 0; x < size; x++)
      px[y * size + x] = xh_hit(gui.xh_style, x, y, size, 0) ? fill : (xh_hit(gui.xh_style, x, y, size, 1) ? edge : 0u);
  ii.fIcon = FALSE;
  ii.xHotspot = (DWORD)(size / 2);
  ii.yHotspot = (DWORD)(size / 2);
  ii.hbmMask = mask;
  ii.hbmColor = color;
  {
    HCURSOR made = (HCURSOR)CreateIconIndirect(&ii), old = cur;

    DeleteObject(color);
    DeleteObject(mask);
    if (!made) return LoadCursor(NULL, IDC_CROSS);
    cur = made;
    cur_key = key;
    SetCursor(cur);                                      /* (the old one may be the one in use: it goes after) */
    if (old) DestroyCursor(old);
  }
  return cur;
}

/* ---- Hide All Bars: a window with the game only (not saved; the game list keeps its bars) ---- */

static int clean_window;         /* asked for with View > Toolbars > Hide All Bars or its hotkey */
static int clean_applied;        /* what the window shows now */

int gui_clean_window_on(void) { return clean_window && emu_running; }

static void apply_clean_window(void)
{
  static int busy;
  int on = gui_clean_window_on();
  RECT rc;

  if (busy || !g_hwnd) return;
  if (gui.fullscreen) { clean_applied = 0; return; }              /* (fullscreen shows the bars at the top edge: tick_fullscreen_menu_hover keeps them away while this is on) */
  if (on == clean_applied && ((GetMenu(g_hwnd) == NULL) == (on != 0))) return;
  busy = 1;
  clean_applied = on;
  SetMenu(g_hwnd, on ? NULL : g_menu);
  if (!on) theme_paint_menubar(g_hwnd, 1);
  if (g_status) ShowWindow(g_status, (on || gui.hide_statusbar) ? SW_HIDE : SW_SHOW);
  browser_bars_changed();
  GetClientRect(g_hwnd, &rc);
  SendMessage(g_hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(rc.right, rc.bottom));       /* the picture takes the room */
  RedrawWindow(g_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
  busy = 0;
}

/* ---- Follow Windows high-contrast mode: the Light theme and the Classic style while it is on (Windows draws the controls then, in its colors) ---- */

static int hc_applied, hc_prev_theme, hc_prev_style, hc_prev_accent;

int gui_theme_for_ini(void) { return hc_applied ? hc_prev_theme : gui.theme_mode; }
int gui_style_for_ini(void) { return hc_applied ? hc_prev_style : gui.ui_style; }
int gui_accent_for_ini(void) { return hc_applied ? hc_prev_accent : gui.accent; }

static void follow_high_contrast(void)
{
  HIGHCONTRASTA hc;
  int on = 0;

  memset(&hc, 0, sizeof(hc));
  hc.cbSize = sizeof(hc);
  if (SystemParametersInfoA(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0)) on = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
  on = on && gui.follow_hc;
  if (on == hc_applied) return;
  if (on)
  {
    hc_prev_theme = gui.theme_mode;
    hc_prev_style = gui.ui_style;
    hc_prev_accent = gui.accent;
    hc_applied = 1;
    theme_set_hc(1);
    theme_set_mode(THEME_LIGHT);
    gui.ui_style = 0;
    gui.accent = 0;
  }
  else
  {
    hc_applied = 0;
    theme_set_hc(0);
    theme_set_mode(hc_prev_theme);
    gui.ui_style = hc_prev_style;
    gui.accent = hc_prev_accent;
  }
  EnumThreadWindows(GetCurrentThreadId(), redraw_all_cb, 0);
  theme_apply_to_window(g_hwnd);
  if (menu_loop_active) menu_rebuild_pending = 1;
  else apply_menu_font();
  theme_menu_icons(g_menu);
  RedrawWindow(g_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
  gui_update_menu();
}

/* Starts the program again (with the game that is running, if one is) and closes this copy. */
static void restart_program(void)
{
  char exe_path[GUI_PATH_LEN];
  char cmdline[GUI_PATH_LEN * 3 + 80];                    /* (the program, the settings file and the game, each a path) */
  STARTUPINFOA si;
  PROCESS_INFORMATION pi;

  GetModuleFileNameA(NULL, exe_path, sizeof(exe_path));

  /* Only hand the new instance a ROM if one is actually running. rom_path
     is also set by ROM Information / Edit Cheats on a game that was only
     inspected (emu_peek_rom), and that must not launch it. */
  /* The new copy waits for this one to be gone (--after-pid) before it reads the settings file, which this one writes while it closes, and keeps using
     the same settings file (--config), also when it was not the usual one. */
  if (emu_running && rom_path[0])
    _snprintf(cmdline, sizeof(cmdline) - 1, "\"%s\" --restarted --after-pid %lu --config \"%s\" \"%s\"", exe_path, (unsigned long)GetCurrentProcessId(), config_ini_path(), rom_path);
  else
    _snprintf(cmdline, sizeof(cmdline) - 1, "\"%s\" --restarted --after-pid %lu --config \"%s\"", exe_path, (unsigned long)GetCurrentProcessId(), config_ini_path());
  cmdline[sizeof(cmdline) - 1] = '\0';

  ZeroMemory(&si, sizeof(si));
  si.cb = sizeof(si);
  ZeroMemory(&pi, sizeof(pi));

  /* Launch the replacement first, and only close this instance if
     that actually succeeded -- if CreateProcess failed for some
     reason, the setting is still saved (just applies next time the
     user starts the app some other way) rather than leaving them
     with no running instance at all. */
  if (CreateProcessA(NULL, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
  {
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    restart_closing = 1;
    PostMessage(g_hwnd, WM_CLOSE, 0, 0);
  }
}

static void on_command_inner(int id)
{
  {
    char lang[48];

    if (i18n_language_from_command(id, lang, sizeof(lang)))      /* Options > Language */
    {
      lstrcpynA(gui.language, lang, sizeof(gui.language));
      config_save();
      i18n_language_menu(g_menu, gui.language);
      if (MessageBoxA(g_hwnd, "FinalBurn Neo EX needs to restart for this to take effect.\n\nRestart now?", "Language", MB_YESNO | MB_ICONQUESTION) == IDYES)
        restart_program();
      return;
    }
  }
  if (gui.follow_hc && ((id >= IDM_SET_STYLE_BASE && id < IDM_SET_STYLE_BASE + 2) || (id >= IDM_VIDEO_THEME_BASE && id < IDM_VIDEO_THEME_BASE + THEME_COUNT) || (id >= IDM_SET_ACCENT_BASE && id <= IDM_SET_ACCENT_BASE + GUI_ACCENT_MAX)))
  {
    gui_notify("Turn off High Contrast Mode (Settings > General) to change this");        /* (the style, theme and accent color wait while Windows' colors are followed) */
    gui_update_menu();
    return;
  }
  if (id == IDM_VIEW_CLEANWINDOW)
  {
    if (!clean_window)
    {
      char keys[64] = "";

      hotkey_menu_keys(IDM_VIEW_CLEANWINDOW, keys, sizeof(keys));
      if (!keys[0]) { gui_notify("Set a hotkey for Hide / Show All Bars first (Options > Hotkeys): it is the way back"); return; }
    }
    clean_window = !clean_window;
    apply_clean_window();
    if (gui.fullscreen && clean_window && GetMenu(g_hwnd)) { browser_fullscreen_toolbar(0); set_fullscreen_menu(0); }       /* (the bars that showed at the top edge go at once) */
    gui_update_menu();
    return;
  }
  if (id == IDM_OPT_KEEPASPECT)
  {
    gui.keep_aspect = !gui.keep_aspect;
    gui_update_menu();
    config_save();
    return;
  }
  if (id == IDM_OPT_CLEANDIPS)
  {
    char msg[900], backup[GUI_PATH_LEN];
    int lines = 0, files;

    if (emu_running) return;                              /* (the item is grayed while a game runs) */
    if (MessageBoxA(g_hwnd, "Clean up the option files of the games?\n\n"
                            "Older builds wrote the values of the program's own settings (CPU Clock, Neo Geo Mode, Memory Card, Analog Speed, Test Menu Buttons, "
                            "Sample Rate, Low-Pass, Rumble, SOCD, Frameskip ...) into the option file of every game they ran, where they kept overriding Settings. "
                            "This takes those lines out of every file in System\\fbneo\\DIPs. A game's DIP switches, cheats, devices and its other options stay. "
                            "A copy of every file that changes is kept in a backup folder there.\n\nContinue?",
                    "Clean Up Game Option Files", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
      return;
    files = fb_clean_game_files(&lines, backup, sizeof(backup));
    if (files > 0) wsprintfA(msg, "%d line(s) were taken out of %d file(s).\n\nThe originals are in:\n%s", lines, files, backup);
    else wsprintfA(msg, "Nothing to clean up: no option file of a game holds a value of the program's own settings.");
    MessageBoxA(g_hwnd, msg, "Clean Up Game Option Files", MB_OK | MB_ICONINFORMATION);
    gui_log("Clean Up Game Option Files: %d line(s) out of %d file(s)", lines, files);
    return;
  }
  if (id == IDM_OPT_FACTORYRESET)
  {
    if (MessageBoxA(g_hwnd, "Put EVERYTHING back as a new copy of the program starts?\n\n"
                            "This deletes the settings file and restarts the program. All settings, the controls, the hotkeys, the picture adjustments, "
                            "the audio levels, the folders and game folders, the favorites and the lists of recent and played games are forgotten.\n\n"
                            "Your games, saves, save states, covers, game options and saved controller profiles are not touched.\n\nContinue?",
                    "Factory Reset", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
      return;
    config_save_wait();
    config_no_save = 1;                                   /* (this copy writes nothing while it closes) */
    if (!gui_delete_settings_files())
    {
      config_no_save = 0;
      gui_notify("The settings file could not be deleted (is it read-only?)");
      return;
    }
    restart_program();
    if (!restart_closing)                                 /* the new copy did not start: nothing was lost, the settings are written again */
    {
      config_no_save = 0;
      config_save();
      gui_notify("The program could not be restarted");
    }
    return;
  }
  if (id == IDM_OPT_FOLLOWHC)
  {
    gui.follow_hc = !gui.follow_hc;
    follow_high_contrast();
    gui_update_menu();
    config_save();
    return;
  }

  if (np_command_locked(id))
  {
    gui_notify("Not available during netplay");
    return;
  }

  if (mouse_confined) { ClipCursor(NULL); mouse_confined = 0; }   /* a menu or dialog is about to need the pointer */

  if (gui_setgroup_set(id))
  {
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_OPT_CONFINE)
  {
    gui.confine_mouse = !gui.confine_mouse;
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_SET_DEVICE_BASE && id < IDM_SET_DEVICE_BASE + 40)
  {
    char names[16][96];
    int n = waveout_list_devices(names, 16), k = id - IDM_SET_DEVICE_BASE;

    lstrcpynA(gui.audio_device, (k >= 1 && k <= n) ? names[k - 1] : "", sizeof(gui.audio_device));
    if (gui.sound_enabled)
    {
      waveout_close();
      if (waveout_open(run_rate_now())) waveout_set_volume(gui.volume);
      else gui_status("That sound device is not available; sound is off");
    }
    config_save();
    return;
  }

  if (id >= IDM_SET_ADAPTER_BASE && id < IDM_SET_ADAPTER_BASE + 9)
  {
    char an[8][96];
    int na = d3d11_adapter_list(an, 8), k = id - IDM_SET_ADAPTER_BASE;

    lstrcpynA(gui.video_adapter, (k >= 1 && k <= na) ? an[k - 1] : "", sizeof(gui.video_adapter));
    if (gui.renderer != RENDERER_GDI)
    {
      video_set_renderer(gui.renderer);                  /* the device is made again, on the card chosen */
      if (RENDERER_IS_DX(gui.renderer) && !emu_running) video_dx_show_surface(0);
      video_viewport_changed();
      video_invalidate();
    }
    gui_log("Video: adapter '%s'", gui.video_adapter[0] ? gui.video_adapter : "Auto");
    config_save();
    return;
  }

  if (id >= IDM_SET_FSMON_BASE && id < IDM_SET_FSMON_BASE + 9)
  {
    video_monitor_choose(id - IDM_SET_FSMON_BASE - 1);
    config_save();
    return;
  }

  if (id >= IDM_SET_FSRES_BASE && id < IDM_SET_FSRES_BASE + 60)
  {
    int ws[60], hs[60], n = video_fullscreen_modes(ws, hs, 59), k = id - IDM_SET_FSRES_BASE;

    gui.fs_res_w = (k >= 1 && k <= n) ? ws[k - 1] : 0;
    gui.fs_res_h = (k >= 1 && k <= n) ? hs[k - 1] : 0;
    config_save();
    return;
  }

  /* Ranged commands first. */
  if (id >= IDM_FILE_RECENT_BASE && id < IDM_FILE_RECENT_BASE + GUI_RECENT_MAX)
  {
    int i = id - IDM_FILE_RECENT_BASE;
    if (gui.recent[i][0])
    {
      char path[GUI_PATH_LEN];
      lstrcpynA(path, gui.recent[i], sizeof(path));
      emu_load_rom(path);
    }
    return;
  }

  if (id >= IDM_FILE_LOADSLOT_BASE && id < IDM_FILE_LOADSLOT_BASE + GUI_SLOT_MAX)
  {
    emu_load_state(id - IDM_FILE_LOADSLOT_BASE);
    return;
  }

  if (id >= IDM_FILE_SAVESLOT_BASE && id < IDM_FILE_SAVESLOT_BASE + GUI_SLOT_MAX)
  {
    emu_save_state(id - IDM_FILE_SAVESLOT_BASE);
    gui_update_menu();
    return;
  }

  if (id >= IDM_FILE_SLOT_BASE && id < IDM_FILE_SLOT_BASE + GUI_SLOT_MAX)
  {
    gui.state_slot = id - IDM_FILE_SLOT_BASE;
    gui_update_menu();
    gui_notify("Slot %d selected", gui.state_slot);
    config_save();
    return;
  }

  /* Window size (Video > Window Size). */
  if (id >= IDM_VIDEO_SCALE_BASE && id < IDM_VIDEO_SCALE_BASE + 10)
  {
    gui.scale = id - IDM_VIDEO_SCALE_BASE + 1;
    user_win_w = user_win_h = gui.window_w = gui.window_h = 0;   /* the chosen size wins over a dragged one */
    if (gui.fullscreen) video_set_fullscreen(0);
    if (IsZoomed(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);   /* picking a size leaves the maximized state properly */
    gui_resize_to_scale(gui.scale);
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIDEO_ASPECT_BASE && id < IDM_VIDEO_ASPECT_BASE + 4)
  {
    gui.aspect = id - IDM_VIDEO_ASPECT_BASE;
    video_force_redraw();
    if (!IsZoomed(g_hwnd)) gui_resize_to_player_size();      /* a maximized window stays maximized; a size the player dragged to is kept */
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIDEO_ROTATE_BASE && id < IDM_VIDEO_ROTATE_BASE + 4)
  {
    gui.rotation = id - IDM_VIDEO_ROTATE_BASE;
    video_force_redraw();
    if (!IsZoomed(g_hwnd)) gui_resize_to_scale(gui.scale);   /* a maximized window stays maximized */
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIDEO_FILTER_BASE && id < IDM_VIDEO_FILTER_BASE + FILTER_MENU_MAX)
  {
    int i = id - IDM_VIDEO_FILTER_BASE;
    if (i < video_filter_count())
    {
      video_set_filter(i);
      rebuild_filter_menu();
      config_save();
    }
    return;
  }

  if (id >= IDM_TOOLS_SHOTSIZE_BASE && id < IDM_TOOLS_SHOTSIZE_BASE + 4)
  {
    gui.shot_size = id - IDM_TOOLS_SHOTSIZE_BASE;
    config_save();
    return;
  }

  if (id >= IDM_SET_RECSIZE_BASE && id < IDM_SET_RECSIZE_BASE + 4)   { gui.rec_scale = id - IDM_SET_RECSIZE_BASE; config_save(); return; }
  if (id >= IDM_SET_RECQUAL_BASE && id < IDM_SET_RECQUAL_BASE + 5)   { gui.rec_quality = id - IDM_SET_RECQUAL_BASE; config_save(); return; }
  if (id >= IDM_SET_RECSHAPE_BASE && id < IDM_SET_RECSHAPE_BASE + 3) { gui.rec_tv = id - IDM_SET_RECSHAPE_BASE; config_save(); return; }

  if (id >= IDM_TOOLS_SHOT_BASE && id < IDM_TOOLS_SHOT_BASE + 3)
  {
    gui.shot_mode = id - IDM_TOOLS_SHOT_BASE;
    gui_update_menu();
    config_save();
    return;
  }

  /* Interlaced Mode: single field, or double field (both fields, twice the height). */
  if (id >= IDM_VIDEO_FRAMESKIP_BASE && id < IDM_VIDEO_FRAMESKIP_BASE + 13)
  {
    gui.frameskip = id - IDM_VIDEO_FRAMESKIP_BASE;
    fb_set_frameskip(gui.frameskip);
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIDEO_SCANLINE_BASE && id < IDM_VIDEO_SCANLINE_BASE + 5)
  {
    gui.scanline_pct = (id - IDM_VIDEO_SCANLINE_BASE) * 25;
    video_invalidate();
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIDEO_THEME_BASE && id < IDM_VIDEO_THEME_BASE + THEME_COUNT)
  {
    int was_colored = theme_colored();
    theme_set_mode(id - IDM_VIDEO_THEME_BASE);
    gui.accent = 0;                                 /* a new theme brings its own colors: the accent color goes back to the default too */
    EnumThreadWindows(GetCurrentThreadId(), redraw_all_cb, 0);
    theme_apply_to_window(g_hwnd);
      if (!gui.large_ui && was_colored != theme_colored())      /* the menus are drawn by the program in a colored theme (the system's cannot take the tint): made again only when that changes */
    {
      if (menu_loop_active) menu_rebuild_pending = 1;                    /* (the open menu stays: the new menu bar is made when it closes) */
      else apply_menu_font();
    }
    theme_menu_icons(g_menu);                    /* the pictures follow the text color of the theme */
    RedrawWindow(g_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIEW_COL_BASE && id < IDM_VIEW_COL_BASE + 2)
  {
    browser_toggle_column(id - IDM_VIEW_COL_BASE);
    gui_update_menu();
    return;
  }

  if (id == IDM_VIEW_SEARCHBAR)
  {
    browser_toggle_searchbar();
    gui_update_menu();
    return;
  }

  if (id == IDM_VIEW_FSTOOLBAR)
  {
    gui.fullscreen_toolbar = !gui.fullscreen_toolbar;
    browser_fullscreen_toolbar(0);
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIEW_COL_EXTRA && id < IDM_VIEW_COL_EXTRA + 6)
  {
    browser_toggle_column(3 + (id - IDM_VIEW_COL_EXTRA));
    gui_update_menu();
    return;
  }

  if (id == IDM_OPT_TBLABELS)
  {
    gui.toolbar_labels = !gui.toolbar_labels;
    browser_bars_changed();
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_OPT_COVERCACHE)
  {
    gui.cover_cache = !gui.cover_cache;
    coverart_set_cache(gui.cover_cache);
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_OPT_COVERCACHE_CLEAR)
  {
    char msg[96];
    int n = coverart_clear_cache();
    browser_list_cache_clear();
    wsprintfA(msg, n ? "Removed %d saved cover%s." : "There were no saved covers.", n, n == 1 ? "" : "s");
    MessageBoxA(g_hwnd, msg, APP_NAME, MB_OK | MB_ICONINFORMATION);
    return;
  }

  if (id == IDM_OPT_CRASHREPORT)
  {
    gui.crash_report = !gui.crash_report;
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_VIEW_GROUPCONSOLE || id == IDM_VIEW_LETTERSTRIP || id == IDM_OPT_COVERROUND || id == IDM_OPT_COVERCAP || id == IDM_OPT_COVERCARD || id == IDM_OPT_CONSOLEBADGE || id == IDM_OPT_REGIONFLAGS)
  {
    if (id == IDM_VIEW_GROUPCONSOLE) { gui.group_console = !gui.group_console; browser_refilter(); }
    else if (id == IDM_VIEW_LETTERSTRIP) { gui.letter_strip = !gui.letter_strip; browser_layout_changed(); }
    else if (id == IDM_OPT_COVERCAP) { gui.cover_caption = !gui.cover_caption; browser_cover_style_changed(); }
    else if (id == IDM_OPT_CONSOLEBADGE) { gui.console_badge = !gui.console_badge; browser_redraw_covers(); }
    else if (id == IDM_OPT_REGIONFLAGS) { gui.region_flags = !gui.region_flags; browser_redraw_covers(); }
    else if (id == IDM_OPT_COVERCARD) { gui.cover_card = !gui.cover_card; browser_cover_style_changed(); }
    else { gui.cover_round = !gui.cover_round; browser_cover_style_changed(); }
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_FILE_DIRECTORIES)
  {
    dlg_directories(g_hwnd);
    return;
  }

  if (id == IDM_FILE_ROMFOLDERS)
  {
    dlg_rom_folders(g_hwnd);
    return;
  }

  if (id == IDM_VIEW_SORT_RECENT)
  {
    browser_toggle_recent();
    gui_update_menu();
    return;
  }

  if (id == IDM_VIEW_COL_FAV)
  {
    browser_toggle_column(2);
    gui_update_menu();
    return;
  }

  if (id == IDM_VIEW_GRIDLINES)
  {
    gui.browser_gridlines = !gui.browser_gridlines;
    browser_redraw();
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_VIEW_DENSITY_BASE && id < IDM_VIEW_DENSITY_BASE + 3)
  {
    gui.row_density = id - IDM_VIEW_DENSITY_BASE;
    browser_density_changed();
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_OPT_COLORICONS)
  {
    gui.color_icons = !gui.color_icons;
    theme_menu_icons(g_menu);                    /* the menu pictures again, in color or black and white */
    gui_update_menu();
    RedrawWindow(g_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_UPDATENOW);      /* the toolbar and the star of the list */
    config_save();
    return;
  }

  if (id == IDM_OPT_LOG || id == IDM_OPT_PAUSEPAD || id == IDM_OPT_NORMALIZE ||
      id == IDM_OPT_OVERDRIVE || id == IDM_OPT_OSDOPTS)
  {
    if (id == IDM_OPT_LOG) { gui.log_on = !gui.log_on; if (gui.log_on) { gui_log("Logging switched on"); log_system_info(); } }
    else if (id == IDM_OPT_PAUSEPAD) gui.pause_pad = !gui.pause_pad;
    else if (id == IDM_OPT_NORMALIZE) gui.normalize = !gui.normalize;
    else if (id == IDM_OPT_OVERDRIVE) gui.overdrive = !gui.overdrive;
    else if (id == IDM_OPT_OSDOPTS) gui.osd_opts = !gui.osd_opts;
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_OPT_CONFIRMEXIT || id == IDM_OPT_KEEPAWAKE || id == IDM_OPT_MUTEUNFOCUSED || id == IDM_OPT_SINGLEINSTANCE)
  {
    if (id == IDM_OPT_CONFIRMEXIT) gui.confirm_exit = !gui.confirm_exit;
    else if (id == IDM_OPT_SINGLEINSTANCE) gui.single_instance = !gui.single_instance;
    else if (id == IDM_OPT_KEEPAWAKE) { gui.keep_awake = !gui.keep_awake; if (!gui.keep_awake) SetThreadExecutionState(ES_CONTINUOUS); }
    else gui.mute_unfocused = !gui.mute_unfocused;
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_INPUT_TWOMICE)
  {
    gui_input_two_mice(!gui_input_two_mice_active());
    gui_update_menu();
    return;
  }

  if (id == IDM_INPUT_AUTOGUN)
  {
    gui.auto_gun = !gui.auto_gun;
    gui_notify("Light gun for gun games %s (next game)", gui.auto_gun ? "on" : "off");
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_INPUT_FOURWAY)
  {
    gui.four_way = !gui.four_way;
    gui_notify("4-way stick %s", gui.four_way ? "on" : "off");
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_OPT_FORCE60 || id == IDM_OPT_HISCORES || id == IDM_OPT_DEPTH32)
  {
    if (id == IDM_OPT_FORCE60) gui.force60 = !gui.force60; else if (id == IDM_OPT_DEPTH32) gui.depth32 = !gui.depth32; else gui.hiscores = !gui.hiscores;
    fb_set_depth32(gui.depth32);
    fb_set_force60(gui.force60);
    fb_set_hiscores(gui.hiscores);
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_INPUT_RUMBLE)
  {
    gui.rumble = !gui.rumble;
    if (!gui.rumble) gui_input_rumble_stop();
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_INPUT_ANALOG)
  {
    gui.analog_sticks = !gui.analog_sticks;
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_VIEW_GROUPCLONES)
  {
    gui.group_clones = !gui.group_clones;
    browser_refilter();
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_VIEW_HIDEINCOMPLETE)
  {
    gui.hide_incomplete = !gui.hide_incomplete;
    browser_refilter();
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_VIEW_CLEANNAMES)
  {
    gui.clean_names = !gui.clean_names;
    browser_refresh_names();
    rebuild_recent_menu();                            /* File > Recent Files follows it */
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_VIEW_FAVONLY)
  {
    browser_toggle_favorites_only();
    gui_update_menu();
    return;
  }

  if (id == IDM_VIEW_STATUSBAR)
  {
    RECT rc;
    gui.hide_statusbar = !gui.hide_statusbar;
    if (g_status && !gui.fullscreen) ShowWindow(g_status, gui.hide_statusbar ? SW_HIDE : SW_SHOW);
    GetClientRect(g_hwnd, &rc);
    SendMessage(g_hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(rc.right, rc.bottom));       /* the picture and the list take the room */
    InvalidateRect(g_hwnd, NULL, TRUE);
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_VIEW_TOOLBAR || id == IDM_VIEW_FILTERBAR)
  {
    if (id == IDM_VIEW_TOOLBAR)   gui.hide_toolbar   = !gui.hide_toolbar;
    if (id == IDM_VIEW_FILTERBAR) gui.hide_filterbar = !gui.hide_filterbar;
    browser_bars_changed();
    gui_update_menu();
    config_save();
    return;
  }

  if (id == IDM_OPTIONS_SETTINGS)
  {
    dlg_settings(g_hwnd);
    return;
  }

  if (id == IDM_OPTIONS_SETTINGS_VIDEO || id == IDM_OPTIONS_SETTINGS_AUDIO)
  {
    dlg_settings_tab(g_hwnd, id == IDM_OPTIONS_SETTINGS_VIDEO ? 1 : 2);   /* Video, Audio */
    return;
  }

  if (id == IDM_VIEW_FINDSEARCH)
  {
    if (!browser_panel_visible()) return;
    /* Ctrl+F never changes the saved View > Toolbars > Show Search Bar setting: the bar comes and goes for this run only. */
    if (browser_search_shown()) browser_hide_search_now();                    /* shown -> hidden */
    else browser_focus_search();                                              /* hidden -> shown, ready to type; goes away again when left empty */
    gui_update_menu();
    return;
  }

  if (id == IDM_VIEW_RESETWINDOW)
  {
    /* Back to the window size the Video > Window Size setting asks for. */
    user_win_w = user_win_h = gui.window_w = gui.window_h = 0;   /* (a size the player dragged to is forgotten) */
    if (gui.fullscreen) video_set_fullscreen(0);
    if (IsZoomed(g_hwnd) || IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    gui_resize_to_scale(gui.scale);
    gui_center_window(g_hwnd);               /* and in the middle of the screen */
    gui_update_menu();
    return;
  }

  if (id == IDM_VIEW_LIST || id == IDM_VIEW_GRID)
  {
    gui.browser_grid_view = (id == IDM_VIEW_GRID);
    browser_apply_view_mode();
    gui_update_menu();
    config_save();
    return;
  }

  if (id >= IDM_SET_UISIZE_BASE && id < IDM_SET_UISIZE_BASE + 2)
  {
    if ((id - IDM_SET_UISIZE_BASE) != (gui.large_ui ? 1 : 0)) on_command(IDM_VIDEO_LARGE_UI);      /* the switch below, which asks to restart */
    return;
  }

  if (id == IDM_VIDEO_LARGE_UI)
  {
    gui.large_ui = !gui.large_ui;
    gui_update_menu();
    config_save();

    if (MessageBoxA(g_hwnd,
          "FinalBurn Neo EX needs to restart for this to take effect.\n\nRestart now?",
          "Interface Size", MB_YESNO | MB_ICONQUESTION) == IDYES)
      restart_program();
    return;
  }

  switch (id)
  {
    case IDM_FILE_OPEN:
      browse_for_rom();
      break;

    case IDM_FILE_BROWSER:
      browser_panel_change_folder();
      break;

    case IDM_FILE_ROMINFO:
      if (!emu_running && browser_has_selection()) browser_show_rom_info();
      else dlg_rom_info(g_hwnd);
      break;

    case IDM_FILE_STATEMGR:
      dlg_state_manager(g_hwnd);
      break;

    case IDM_EMU_STOP:
      emu_close_rom();
      if (cli_exit_on_close) PostMessage(g_hwnd, WM_CLOSE, 0, 0);   /* back to the frontend */
      break;

    case IDM_FILE_RECENT_CLEAR:
    {
      int i;
      for (i = 0; i < GUI_RECENT_MAX; i++) gui.recent[i][0] = '\0';
      rebuild_recent_menu();
      config_save();
      break;
    }

    case IDM_FILE_SAVESTATE:
    case IDM_ACCEL_QUICKSAVE:
      emu_save_state(gui.state_slot);
      break;

    case IDM_FILE_LOADSTATE:
    case IDM_ACCEL_QUICKLOAD:
      emu_load_state(gui.state_slot);
      break;

    case IDM_FILE_LOADSTATEFILE:
    {
      char p[GUI_PATH_LEN];
      if (!emu_running) break;
      if (gui_pick_file(g_hwnd, GUI_PICK_STATE, "Load State from File",
                        "FinalBurn Neo EX State\0*.fbstate;*.fbs0;*.fbs1;*.fbs2;*.fbs3;*.fbs4;*.fbs5;*.fbs6;*.fbs7;*.fbs8;*.fbs9\0All Files\0*.*\0\0",
                        NULL, p, sizeof(p)))
        emu_load_state_file(p);
      break;
    }

    case IDM_FILE_SAVESTATEFILE:
    {
      char p[GUI_PATH_LEN], suggest[GUI_PATH_LEN];
      if (!emu_running) break;
      wsprintfA(suggest, "%s.fbstate", rom_base);
      if (gui_save_file(g_hwnd, "Save State to File", "FinalBurn Neo EX State\0*.fbstate\0All Files\0*.*\0\0",
                        "fbstate", suggest, p, sizeof(p)))
        emu_save_state_file(p);
      break;
    }

    case IDM_INPUT_RELEASEMOUSE:
      if (!emu_running || !gui_input_pointer_device()) break;
      confine_released = !confine_released;
      gui_notify(confine_released ? "Mouse released: press the key again or click the picture to hold it" : "Mouse held");
      break;

    case IDM_INPUT_PAUSEMENU:
      if (!emu_running || netplay_active()) break;
      if (pm_open) { pause_menu_close(0); break; }
      pm_was_paused = emu_paused;
      emu_paused = 1;
      pm_open = 1;
      pm_sel = 0;
      pause_menu_labels();
      video_show_menu(pm_items, PM_N, 0);
      gui_update_menu();
      break;

    case IDM_VIDEO_SHADERNOFILTER:
      gui.shader_nofilter = !gui.shader_nofilter;
      video_invalidate();
      InvalidateRect(g_hwnd, NULL, TRUE);
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_SHADERPARAMS:
      extras_shader_params(g_hwnd);
      break;

    case IDM_TOOLS_MOVIE_REC:
    case IDM_TOOLS_MOVIE_PLAY:
    case IDM_TOOLS_MOVIE_STOP:
    {
      char f[GUI_PATH_LEN], err[120], start[GUI_PATH_LEN];

      if (id == IDM_TOOLS_MOVIE_STOP) { movie_stop(); break; }
      if (!emu_running) { gui_notify("Open a game first"); break; }
      if (id == IDM_TOOLS_MOVIE_REC)
      {
        /* Like the other recordings: a file named after the game and the time, in the Input folder inside recordings. */
        recording_file_path("Input", "fbnm", f, (int)sizeof(f));
        if (!movie_record(f)) MessageBoxA(g_hwnd, "The recording could not be started.", APP_NAME, MB_OK | MB_ICONWARNING);
        else gui_notify("Recording the input");
      }
      else
      {
        input_recordings_dir(start, sizeof(start));
        if (gui_pick_file(g_hwnd, GUI_PICK_STATE, "Play Input Recording", "Input Recordings\0*.fbnm\0\0", start, f, sizeof(f)) &&
            !movie_play(f, err, sizeof(err)))
          MessageBoxA(g_hwnd, err, APP_NAME, MB_OK | MB_ICONWARNING);
      }
      break;
    }

    case IDM_INPUT_COMBOS:
      dlg_input_combos(g_hwnd);
      break;

    case IDM_VIDEO_FLICKER: gui.flicker_blend = !gui.flicker_blend; video_adjust_changed(); gui_update_menu(); config_save(); break;
    case IDM_VIDEO_DITHER:  gui.dither_smooth = !gui.dither_smooth; video_adjust_changed(); gui_update_menu(); config_save(); break;
    case IDM_VIDEO_BEZEL:
    {
      char f[GUI_PATH_LEN];
      if (gui_pick_file(g_hwnd, GUI_PICK_COVER, "Choose a Bezel Image", "Images\0*.png;*.jpg;*.bmp\0All Files\0*.*\0\0", osd_path("Images\\Bezels"), f, sizeof(f)))
      {
        lstrcpynA(gui.bezel_path, f, sizeof(gui.bezel_path));
        video_adjust_changed();
        config_save();
      }
      break;
    }
    case IDM_VIDEO_BEZEL_OFF: gui.bezel_path[0] = '\0'; video_adjust_changed(); config_save(); break;

    case IDM_ACCEL_SLOT_NEXT:
      gui.state_slot = (gui.state_slot + 1) % GUI_SLOT_MAX;
      gui_update_menu();
      gui_notify("Slot %d selected", gui.state_slot);
      break;

    case IDM_ACCEL_SLOT_PREV:
      gui.state_slot = (gui.state_slot + GUI_SLOT_MAX - 1) % GUI_SLOT_MAX;
      gui_update_menu();
      gui_notify("Slot %d selected", gui.state_slot);
      break;

    case IDM_FILE_REC_VIDEO:
      if (recorder_active() == REC_VIDEO) record_stop_ex(1);
      else if (!recorder_active()) record_start(REC_VIDEO);
      break;

    case IDM_FILE_REC_GIF:
      if (recorder_active() == REC_GIF) record_stop_ex(1);
      else if (!recorder_active()) record_start(REC_GIF);
      break;

    case IDM_FILE_REC_AUDIO:
      if (recorder_active() == REC_AUDIO) record_stop_ex(1);
      else if (!recorder_active()) record_start(REC_AUDIO);
      break;

    case IDM_FILE_REC_STOP:
      record_stop_ex(1);
      gui_update_menu();
      break;

    case IDM_TOOLS_RAMSEARCH:
      if (!emu_running) gui_notify("Load a game first");
      else dlg_ram_search(g_hwnd);
      break;

    case IDM_TOOLS_SCAN:
      dlg_scan_roms(g_hwnd);
      break;

    case IDM_TOOLS_NETPLAY:
      if (!emu_running) gui_notify("Load a game first");
      else if (netplay_state() != NP_IDLE) gui_notify("Netplay is already running");
      else dlg_netplay(g_hwnd);
      break;

    case IDM_TOOLS_NETPLAY_STOP:
      netplay_disconnect("Netplay stopped");
      break;

    case IDM_FILE_SCREENSHOT:
    {
      char path[GUI_PATH_LEN];
      char name[GUI_PATH_LEN];

      if (video_screenshot(path, sizeof(path)))
      {
        char *slash = strrchr(path, '\\');
        lstrcpynA(name, slash ? slash + 1 : path, sizeof(name));
        gui_notify("Saved %s", name);
      }
      else
      {
        gui_notify("Could not save the screenshot");
      }
      frame_clock_restart();
      break;
    }

    case IDM_INPUT_TURBO_ALL:
    {
      /* Turbo switched off and on again as a whole: which buttons have Turbo (Controls) is not touched. */
      int on = gui_input_toggle_turbo();
      if (on && !(gui.pad[0].turbo & 0x33F0u)) gui_notify("Turbo on (no button has Turbo set)");
      else gui_notify(on ? "Turbo on" : "Turbo off");
      break;
    }

    case IDM_EMU_FASTFWD:
      gui_input_toggle_ff();
      next_frame_time = 0.0;
      gui_update_menu();   /* the "Fast forward" notice comes from the frame loop, whichever way it was switched on ... */
      if (emu_paused)      /* ... which does not run while paused */
      {
        fast_osd_state = gui_input_fast_forward() ? 1 : 0;
        gui_notify(fast_osd_state ? "Fast forward" : "Normal speed");
      }
      break;

    case IDM_EMU_REWINDNOW:
      gui_input_toggle_rewind();
      next_rewind_time = 0.0;
      gui_notify(gui_input_rewind_latched() ? "Rewinding" : "Rewind off");
      gui_update_menu();
      break;

    case IDM_EMU_SPEEDUP:
    case IDM_EMU_SPEEDDOWN:
    case IDM_EMU_SPEEDRESET:
    {
      static const int steps[] = { 25, 50, 75, 100, 125, 150, 200, 300, 400 };
      int k, cur = 3, n = (int)(sizeof(steps) / sizeof(steps[0]));
      char t[16];

      if (netplay_active()) break;
      for (k = 0; k < n; k++) if (steps[k] <= speed_pct) cur = k;
      if (id == IDM_EMU_SPEEDUP && cur + 1 < n) cur++;
      else if (id == IDM_EMU_SPEEDDOWN && cur > 0) cur--;
      else if (id == IDM_EMU_SPEEDRESET) cur = 3;
      speed_pct = steps[cur];
      waveout_flush();
      next_frame_time = 0.0;
      snprintf(t, sizeof(t), "%d%%", speed_pct);
      gui_notify(speed_pct == 100 ? "Normal speed" : "Speed %s", t);
      gui_update_menu();
      break;
    }

    case IDM_INPUT_HOTKEYS:
      dlg_hotkeys(g_hwnd);
      break;

    case IDM_VIDEO_INTSCALE:
      gui.integer_scale = !gui.integer_scale;
      video_invalidate();
      InvalidateRect(g_hwnd, NULL, TRUE);
      gui_update_menu();
      config_save();
      break;

    case IDM_EMU_AUTOSAVE:
      gui.autosave = !gui.autosave;
      gui_update_menu();
      config_save();
      break;

    case IDM_OPTIONS_OSD:
      gui.osd = !gui.osd;
      gui_update_menu();
      config_save();
      break;

    case IDM_FILE_OPENDIR:
      /* The folder holding FinalBurn Neo EX.exe, finalburn-neo-ex.ini, states, saves, cheats, ... */
      ShellExecuteA(g_hwnd, "open", osd_path(""), NULL, NULL, SW_SHOWNORMAL);
      break;

    case IDM_FILE_EXIT:
      PostMessage(g_hwnd, WM_CLOSE, 0, 0);
      break;

    case IDM_EMU_PAUSE:
      if (!emu_running) break;
      emu_paused = !emu_paused;
      if (emu_paused) gui_input_rumble_stop();
      auto_paused_by_focus = 0;
      paused_by_pad = 0;
      if (emu_paused) waveout_flush();
      next_frame_time = 0.0;
      gui_update_menu();
      status_set_fps(0);
      gui_notify(emu_paused ? "Paused" : "Resumed");
      break;

    case IDM_EMU_RESET:
      emu_reset();
      break;

    case IDM_EMU_RESET_CLEAR:
      emu_reset_clear();
      break;

    case IDM_INPUT_GUNCURSOR:
      gui.gun_pointer = gui.gun_pointer == 1 ? 0 : 1;
      config.gun_cursor[0] = config.gun_cursor[1] = (uint8)(gui.gun_pointer == 1);
      gui_update_menu();
      config_save();
      break;

    case IDM_FILE_LOADBACKUP_BASE + 0:
    case IDM_FILE_LOADBACKUP_BASE + 1:
    case IDM_FILE_LOADBACKUP_BASE + 2:
      backup_state_load(id - IDM_FILE_LOADBACKUP_BASE);
      break;

    case IDM_EMU_UNDOLOAD:
      emu_undo_load_state();
      gui_update_menu();
      break;

    case IDM_EMU_UNDOSAVE:
      emu_undo_save_state();
      gui_update_menu();
      break;

    case IDM_EMU_REWINDMEM_BASE + 0:
    case IDM_EMU_REWINDMEM_BASE + 1:
    case IDM_EMU_REWINDMEM_BASE + 2:
    case IDM_EMU_REWINDMEM_BASE + 3:
    case IDM_EMU_REWINDMEM_BASE + 4:
      gui.rewind_memory = id - IDM_EMU_REWINDMEM_BASE;
      if (!rewind_apply_memory() && gui.rewind)
      {
        gui.rewind = 0;
        if (gui_input_rewind_latched()) gui_input_toggle_rewind();
        gui_status("Not enough memory for that rewind history: rewind is off");
      }
      gui_update_menu();
      config_save();
      break;

    case IDM_EMU_REWIND:
      gui.rewind = !gui.rewind;
      rewind_enable(gui.rewind);
      if (gui.rewind && !rewind_ready())
      {
        gui.rewind = 0;
        gui_status("Not enough memory for the rewind history");
      }
      if (!gui.rewind && gui_input_rewind_latched()) gui_input_toggle_rewind();   /* nothing to rewind with */
      gui_update_menu();
      config_save();
      break;

    case IDM_EMU_PAUSE_UNFOCUSED:
      gui.pause_on_focus_loss = !gui.pause_on_focus_loss;
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_FULLSCREEN:
      if (!emu_running) break;
      video_set_fullscreen(!gui.fullscreen);
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_FULLSCREEN_START:
      gui.fullscreen_on_load = !gui.fullscreen_on_load;
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_ALWAYS_ON_TOP:
      gui.always_on_top = !gui.always_on_top;
      apply_always_on_top();
      gui_update_menu();
      config_save();
      break;

    case IDM_ACCEL_LEAVE_FULLSCREEN:
      /* Esc: same as Alt+Enter. */
      if (!emu_running) break;
      video_set_fullscreen(!gui.fullscreen);
      gui_update_menu();
      config_save();
      break;

    case IDM_INPUT_BACKGROUND:
      gui.background_input = !gui.background_input;
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_BRIGHTEN:
      gui.brighten = !gui.brighten;
      video_force_redraw();   /* repaint the current frame (also while paused) */
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_RENDERER_BASE + 0:
    case IDM_VIDEO_RENDERER_BASE + 1:
    case IDM_VIDEO_RENDERER_BASE + 2:
    case IDM_VIDEO_RENDERER_BASE + 3:
      gui.renderer = id - IDM_VIDEO_RENDERER_BASE;
      video_set_renderer(gui.renderer);
      video_force_redraw();
      if (!video_renderer_working())
        gui_notify("%s is not available here: the classic renderer draws%s", gui.renderer == RENDERER_D3D9 ? "Direct3D 9" : (gui.renderer == RENDERER_D3D11 ? "Direct3D 11" : "Direct3D 12"),
                   gui.renderer == RENDERER_D3D12 ? " (Direct3D 12 needs Windows 10)" : "");
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_VSYNC:
      gui.vsync = !gui.vsync;
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_VRR:
      gui.vrr = !gui.vrr;
      if (RENDERER_IS_DX(gui.renderer))
      {
        video_vrr_changed();                               /* the swap chain is made again, the other kind */
        video_force_redraw();
        if (gui.vrr && !video_dx_vrr_active()) gui_notify("Variable refresh is not available here (it needs Windows 10 and a driver that supports it)");
      }
      gui_update_menu();
      config_save();
      break;

    case IDM_VIDEO_FILTER_NONE:
      video_set_filter(-1);
      rebuild_filter_menu();
      config_save();
      break;

    case IDM_VIDEO_SHADER_NONE:
      gui_set_shader(NULL);
      gui_notify("Shader: None");
      break;

    case IDM_VIDEO_SHADERBROWSER:
      if (!gui_shader_available()) break;
      extras_shader_browser(g_hwnd);
      break;

    case IDM_VIDEO_SHADER_PRESET:
    {
      char path[GUI_PATH_LEN] = "";

      /* shaders/ is created at startup (see WinMain) like every other data
         folder; passed here only as the picker's starting point, and only
         used the very first time -- after that Windows remembers whatever
         folder was last used for this specific picker (GUI_PICK_SHADER's
         own remembered-state slot) on its own. */
      if (!gui_shader_available()) break;

      if (gui_pick_file(g_hwnd, GUI_PICK_SHADER, "Open Shader Preset",
            "Slang Shader Presets\0*.slangp\0"
            "All Files\0*.*\0\0",
            osd_path("Shaders"), path, sizeof(path)))
      {
        char name[GUI_PATH_LEN], *dot;
        const char *slash;
        gui_set_shader(path);
        slash = strrchr(path, '\\');
        lstrcpynA(name, slash ? slash + 1 : path, sizeof(name));
        dot = strrchr(name, '.');
        if (dot) *dot = '\0';
        gui_notify("Shader: %s", name);
      }
      break;
    }

    case IDM_VIDEO_SHOWFPS:
      gui.show_fps = !gui.show_fps;
      gui_update_menu();
      config_save();
      break;

    case IDM_AUDIO_ENABLE:
      gui.cli_keep_sound = -1;                                   /* (what is chosen now is what is kept) */
      gui.sound_enabled = !gui.sound_enabled;
      gui_notify(gui.sound_enabled ? "Sound unmuted" : "Sound muted");
      emu_apply_audio_settings();
      gui_update_menu();
      config_save();
      break;

    case IDM_AUDIO_SETTINGS:
      dlg_audio(g_hwnd);
      break;

    case IDM_VIDEO_PICTUREADJ:
      dlg_picture_adjust(g_hwnd);
      break;

    case IDM_AUDIO_MONO:
      config.mono = (uint8)(!config.mono);
      gui_update_menu();
      config_save();
      break;

    case IDM_AUDIO_LOWPASS:
      config.filter = (uint8)(config.filter == 1 ? 0 : 1);       /* (the core's LowPass filter: given to it by fb_set_audio_extra) */
      gui_update_menu();
      config_save();
      break;

    case IDM_INPUT_SVCKEYS:
      dlg_service_keys(g_hwnd);
      break;

    case IDM_TOOLS_GAMEOPT:
      dlg_game_options(g_hwnd, 0);
      break;

    case IDM_EMU_CHEATS:
      dlg_game_options(g_hwnd, 1);
      break;

    case IDM_INPUT_PERGAME:
      if (emu_running) { gui_pergame_toggle(rom_base); gui_update_menu(); }
      break;

    case IDM_INPUT_P1:
      dlg_input(g_hwnd, 0);
      break;

    case IDM_HELP_SHORTCUTS:
      dlg_shortcuts(g_hwnd);
      break;

    case IDM_HELP_USERGUIDE:
      dlg_user_guide(g_hwnd);
      break;

    case IDM_HELP_COREUPDATE:
      if (gui_check_core_update(g_hwnd) &&
          MessageBoxA(g_hwnd, tr("The core was updated. Restart the program now to use it?"), tr("Check for Core Updates"), MB_YESNO | MB_ICONQUESTION) == IDYES)
        restart_program();
      break;

    case IDM_HELP_ABOUT:
      dlg_about(g_hwnd);
      break;

    default:
      break;
  }
}

/****************************************************************************
 * Window procedure
 ****************************************************************************/

static BOOL CALLBACK repaint_menu_popup_cb(HWND w, LPARAM lp)
{
  char cls[16];
  (void)lp;
  if (IsWindowVisible(w) && GetClassNameA(w, cls, sizeof(cls)) && !lstrcmpA(cls, "#32768"))
  {
    theme_menu_frame(w);
    RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
  }
  return TRUE;
}

/* View menu: its on/off choices (and the list / grid and spacing ones) stay open after a click, so several can be changed in
   a row; the menu closes when the mouse is clicked outside it or Esc is pressed. Windows closes a menu at every click, so while
   a menu is open a message hook (MSGF_MENU) catches the click on such an item, runs the command itself and keeps the click
   from reaching the menu. WM_MENUSELECT tells which item is highlighted. */
static int menu_sel_id = -1;
static HHOOK menu_hook;

static int menu_stays_open(int id)
{
  return id == IDM_VIEW_LIST || id == IDM_VIEW_GRID ||
         id == IDM_VIEW_TOOLBAR || id == IDM_OPT_TBLABELS || id == IDM_VIEW_FSTOOLBAR || id == IDM_VIEW_SEARCHBAR || id == IDM_VIEW_FILTERBAR || id == IDM_VIEW_STATUSBAR ||
         (id >= IDM_VIEW_DENSITY_BASE && id < IDM_VIEW_DENSITY_BASE + 3) ||
         id == IDM_VIEW_COL_FAV || (id >= IDM_VIEW_COL_BASE && id < IDM_VIEW_COL_BASE + 2) || (id >= IDM_VIEW_COL_EXTRA && id < IDM_VIEW_COL_EXTRA + 6) ||
         id == IDM_VIEW_FAVONLY || id == IDM_VIEW_SORT_RECENT || id == IDM_VIEW_CLEANNAMES || id == IDM_VIEW_HIDEINCOMPLETE || id == IDM_VIEW_GROUPCLONES || id == IDM_VIEW_GRIDLINES ||
         id == IDM_VIEW_GROUPCONSOLE || id == IDM_VIEW_LETTERSTRIP || (id >= IDM_SET_COVERSIZE_BASE && id < IDM_SET_COVERSIZE_BASE + 7) ||
         (id >= IDM_SET_TBSIZE_BASE && id < IDM_SET_TBSIZE_BASE + 3) ||
         (id >= IDM_SET_STYLE_BASE && id < IDM_SET_STYLE_BASE + 2) || (id >= IDM_VIDEO_THEME_BASE && id < IDM_VIDEO_THEME_BASE + THEME_COUNT) ||
         /* the Video menu: Render Filter, Visual Effects, Scanlines, Aspect Ratio, Rotation and Borders */
         id == IDM_VIDEO_FILTER_NONE || (id >= IDM_VIDEO_FILTER_BASE && id < IDM_VIDEO_FILTER_BASE + FILTER_MENU_MAX) ||
         (id >= IDM_VIDEO_FILTER_MODE_BASE && id < IDM_VIDEO_FILTER_MODE_BASE + 5) || id == IDM_VIDEO_DITHER || id == IDM_VIDEO_INTSCALE || id == IDM_VIDEO_FLICKER ||
         id == IDM_VIDEO_BRIGHTEN || (id >= IDM_VIDEO_LCDCOLOR_BASE && id < IDM_VIDEO_LCDCOLOR_BASE + 3) ||
         (id >= IDM_VIDEO_SCANLINE_BASE && id < IDM_VIDEO_SCANLINE_BASE + 5) ||
         (id >= IDM_VIDEO_ASPECT_BASE && id < IDM_VIDEO_ASPECT_BASE + 4) || (id >= IDM_VIDEO_ROTATE_BASE && id < IDM_VIDEO_ROTATE_BASE + 4);
}

/* Switches the check (or the radio dot) of a View menu choice in the menu that is open, before its command has run. */
static void menu_flip_mark(int id)
{
  static const struct { int base, n; } radios[] =
  {
    { IDM_VIEW_LIST, 2 }, { IDM_SET_COVERSIZE_BASE, 7 }, { IDM_VIEW_DENSITY_BASE, 3 }, { IDM_SET_TBSIZE_BASE, 3 },
    { IDM_SET_STYLE_BASE, 2 }, { IDM_VIDEO_THEME_BASE, THEME_COUNT },
    { IDM_VIDEO_LCDCOLOR_BASE, 3 }, { IDM_VIDEO_FILTER_MODE_BASE, 5 }, { IDM_VIDEO_SCANLINE_BASE, 5 }, { IDM_VIDEO_ASPECT_BASE, 4 },
    { IDM_VIDEO_ROTATE_BASE, 4 }
  };
  int i;

  if (id == IDM_VIDEO_FILTER_NONE || (id >= IDM_VIDEO_FILTER_BASE && id < IDM_VIDEO_FILTER_BASE + FILTER_MENU_MAX)) return;        /* (a render filter: its marks are made after the command, see rebuild_filter_menu) */

  for (i = 0; i < (int)(sizeof(radios) / sizeof(radios[0])); i++)
    if (id >= radios[i].base && id < radios[i].base + radios[i].n)
    {
      CheckMenuRadioItem(g_menu, radios[i].base, radios[i].base + radios[i].n - 1, id, MF_BYCOMMAND);
      return;
    }
  CheckMenuItem(g_menu, id, MF_BYCOMMAND | ((GetMenuState(g_menu, id, MF_BYCOMMAND) & MF_CHECKED) ? MF_UNCHECKED : MF_CHECKED));
}

static LRESULT CALLBACK menu_stay_hook(int code, WPARAM wp, LPARAM lp)
{
  if (code == MSGF_MENU && menu_sel_id >= 0 && menu_stays_open(menu_sel_id))
  {
    const MSG *m = (const MSG *)lp;

    if (m->message == WM_LBUTTONUP || (m->message == WM_KEYDOWN && (m->wParam == VK_RETURN || m->wParam == VK_SPACE)))
    {
      /* The command can take a while (the game list is rebuilt, the window laid out again). The mark in the open menu is
         switched first and drawn at once, so the click is answered straight away; gui_update_menu() then puts the real state. */
      menu_flip_mark(menu_sel_id);
      EnumThreadWindows(GetCurrentThreadId(), repaint_menu_popup_cb, 0);
      SendMessage(g_hwnd, WM_COMMAND, MAKEWPARAM(menu_sel_id, 0), 0);
      gui_update_menu();
      EnumThreadWindows(GetCurrentThreadId(), repaint_menu_popup_cb, 0);        /* the check marks in the open menu */
      SetTimer(g_hwnd, 9002, 30, NULL);                                          /* and again, once a layout the command started has settled */
      SetTimer(g_hwnd, 9003, 160, NULL);
      return 1;                                                                  /* the menu never sees the click */
    }
  }
  return CallNextHookEx(menu_hook, code, wp, lp);
}

/* A file dropped on the window: a game is opened; a cheat file or a state file goes to the game that runs. */
static void handle_dropped_file(const char *path)
{
  const char *dot = strrchr(path, '.');

  if (netplay_active())
  {
    gui_notify("Not available during netplay");        /* (a state or another game would end the session for the other players) */
    return;
  }
  if (dot && (!lstrcmpiA(dot, ".cht") || !lstrcmpiA(dot, ".fbstate") ||
              (!_strnicmp(dot, ".fbs", 4) && dot[4] >= '0' && dot[4] <= '9' && !dot[5])))
  {
    if (!emu_running)
    {
      gui_status("Open a game first, then drop the file on it");
      return;
    }
    if (!lstrcmpiA(dot, ".cht")) gui_notify("Cheat files are not supported yet");
    else emu_load_state_file(path);
    return;
  }

  emu_load_rom(path);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_COMMAND:
    {
      WORD id = LOWORD(wp);
      WORD notify = HIWORD(wp);

      if (browser_panel_handle_command(id, notify)) return 0;

      if (notify == 0 || notify == 1) on_command(id);
      return 0;
    }

    case WM_INPUT:
      gui_input_raw_mouse(lp);
      break;                                  /* (the system still has to clean up the message) */

    case WM_SIZING:
      /* Dragging an edge: keep the picture's own shape, so there are no bars and no stretching. */
      if (gui.keep_aspect && emu_running && !gui.fullscreen && !IsZoomed(hwnd))
      {
        double ar = video_display_aspect();
        if (ar > 0.1)
        {
          RECT *r = (RECT *)lp, wr, cr;
          int extra_w, extra_h, aw, ah, sbh = 0;

          GetWindowRect(hwnd, &wr);
          GetClientRect(hwnd, &cr);
          if (g_status && IsWindowVisible(g_status)) { RECT sb; GetWindowRect(g_status, &sb); sbh = sb.bottom - sb.top; }
          extra_w = (wr.right - wr.left) - (cr.right - cr.left);
          extra_h = (wr.bottom - wr.top) - (cr.bottom - cr.top) + browser_toolbar_height() + sbh;

          aw = (r->right - r->left) - extra_w;
          ah = (r->bottom - r->top) - extra_h;
          if (aw < 64) aw = 64;
          if (ah < 64) ah = 64;

          if (wp == WMSZ_TOP || wp == WMSZ_BOTTOM) aw = (int)(ah * ar + 0.5);
          else ah = (int)(aw / ar + 0.5);

          if (wp == WMSZ_LEFT || wp == WMSZ_TOPLEFT || wp == WMSZ_BOTTOMLEFT) r->left = r->right - (aw + extra_w);
          else r->right = r->left + (aw + extra_w);
          if (wp == WMSZ_TOP || wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT) r->top = r->bottom - (ah + extra_h);
          else r->bottom = r->top + (ah + extra_h);
          return TRUE;
        }
      }
      break;

    case WM_SETCURSOR:
      /* Over the picture with a light gun plugged in: crosshair or no pointer. */
      if (LOWORD(lp) == HTCLIENT)
      {
        int gc = gui_input_gun_cursor();
        if (gc) { SetCursor(gc == 1 ? (gui.xh_style ? gun_cursor() : LoadCursor(NULL, IDC_CROSS)) : NULL); return TRUE; }
      }
      break;

    case WM_DEVICECHANGE:
      /* DBT_DEVNODES_CHANGED: something was plugged in or out. Wait a moment: a pad announces itself in several steps. */
      if (wp == 0x0007) SetTimer(hwnd, 9001, 1000, NULL);
      return TRUE;

    case WM_TIMER:
      if (wp == 9100)
      {
        /* A menu is open: the game keeps running behind it, unless "Pause When Inactive" is on (then it waits while a drop-down is
           open; the bar alone, opened with Alt or F10, does not stop it). */
        if (menu_loop_active && emu_running && !emu_paused &&
            (!gui.pause_on_focus_loss || (menu_keyboard_mode && menu_popups_open == 0)))
        {
          /* The game is paced by the clock here too: the timer ticks every 8 to 16 ms and the sound does not hold it back while the menu is
             open, so two steps for every tick ran a 60 Hz game at 120% or more (the frame rate went up when the empty part of the menu bar was clicked). */
          double now = now_seconds();
          double period = (1.0 / emu_frame_rate()) * 100.0 / (netplay_active() ? 100 : speed_pct);
          int rep;

          if (menu_next_step == 0.0 || now - menu_next_step > 0.1) menu_next_step = now;
          in_modal_loop = 0;
          menu_stepping = 1;
          for (rep = 0; rep < 2 && now >= menu_next_step; rep++)      /* (two at most: a tick that came late catches up) */
          {
            unsigned long before = session_frames;

            gui_run_step();
            if (session_frames == before) break;                       /* (no frame ran: the sound has enough for now) */
            menu_next_step += period;
          }
          menu_stepping = 0;
          in_modal_loop = 1;
        }
        return 0;
      }
      if (wp == 9004)
      {
        KillTimer(hwnd, 9004);
        if (menu_rebuild_pending) { menu_rebuild_pending = 0; apply_menu_font(); }
        return 0;
      }
      if (wp == 9003)
      {
        KillTimer(hwnd, 9003);
        gui_update_menu();
        EnumThreadWindows(GetCurrentThreadId(), repaint_menu_popup_cb, 0);
        return 0;
      }
      if (wp == 9002)
      {
        KillTimer(hwnd, 9002);
        EnumThreadWindows(GetCurrentThreadId(), repaint_menu_popup_cb, 0);
        return 0;
      }
      if (wp == 9101)
      {
        KillTimer(hwnd, 9101);
        if (gui.fullscreen && GetMenu(hwnd)) theme_paint_menubar_selected(hwnd, fs_bar_sel);
        return 0;
      }
      if (wp == 9001)
      {
        KillTimer(hwnd, 9001);
        if (in_modal_loop) { SetTimer(hwnd, 9001, 1000, NULL); return 0; }       /* (a menu or a drag is open: looked at again a second later, not forgotten) */
        gui_input_devices_changed();   /* a window with its own device list (Controls) has its Refresh button */
        return 0;
      }
      break;

    case WM_NCPAINT:
    case WM_NCACTIVATE:
    {
      /* Fullscreen has no title bar and no frame: the only thing in the non-client area is the menu bar, and the system
         paints it light. Painting it dark afterwards left the light one on the screen for a moment (the white flash), so
         in fullscreen the system is not asked to paint it at all (WM_NCACTIVATE with lParam -1 means "do not repaint"). */
      LRESULT r;
      if (gui.fullscreen && GetMenu(hwnd) && theme_is_dark())
      {
        if (msg == WM_NCACTIVATE) r = DefWindowProc(hwnd, msg, wp, (LPARAM)-1);
        else r = 0;
        theme_paint_menubar(hwnd, 1);
        return r;
      }
      r = DefWindowProc(hwnd, msg, wp, lp);
      if (gui.fullscreen) theme_paint_menubar(hwnd, 1);
      else theme_paint_menu_line(hwnd, NULL);
      return r;
    }

    case WM_NCMOUSEMOVE:
    case WM_NCMOUSELEAVE:
    case 0x02A0:   /* WM_NCMOUSEHOVER */
    case WM_NCLBUTTONUP:
      if (gui.fullscreen && GetMenu(hwnd))
      {
        /* The system lights the item under the mouse white when the bar has no title bar above it (fullscreen). Letting it
           do so and painting the bar dark again afterwards showed as a flash, so the pointer moving over the bar (or
           leaving it) is not passed on at all: the bar is painted here, dark, with the title under the pointer lit. The
           bar is also painted at every tick of the hover timer, which covers a pointer that left without a message. */
        if (msg == WM_NCMOUSELEAVE || ((msg == WM_NCMOUSEMOVE || msg == 0x02A0) && wp == HTMENU))
        {
          theme_paint_menubar(hwnd, 0);
          return 0;
        }
        {
          LRESULT r = DefWindowProc(hwnd, msg, wp, lp);
          theme_paint_menubar(hwnd, 1);
          return r;
        }
      }
      break;

    case 0x0091:   /* WM_UAHDRAWMENU -- undocumented, no public name */
      if (theme_draw_menu_bar(hwnd, lp)) return 0;
      break;

    case 0x0092:   /* WM_UAHDRAWMENUITEM -- undocumented, no public name */
      if (theme_draw_menu_item(lp)) return 0;
      break;

    case WM_UNINITMENUPOPUP:
      if (menu_popups_open > 0) menu_popups_open--;
      break;

    case WM_INITMENUPOPUP:
    {
      if (!HIWORD(lp)) menu_popups_open++;
      /* A menu opened right after another program's menu was dismissed (a second copy of this program, say)
         could stay unpainted (white) until the mouse moved over it: repaint the popup a moment after it shows. */
      SetTimer(hwnd, 9002, 30, NULL);
      /* Refresh the slot timestamps each time the state slot menus opens. */
      int base = slot_menu_base((HMENU)wp);
      if (base)
      {
        update_slot_menu_labels((HMENU)wp, base);
        if (base == IDM_FILE_SLOT_BASE) check_radio((HMENU)wp, IDM_FILE_SLOT_BASE, GUI_SLOT_MAX, gui.state_slot);
        return 0;
      }
      break;
    }

    case WM_MEASUREITEM:
      if (theme_combo_measure((MEASUREITEMSTRUCT *)lp)) return TRUE;
      if (theme_measure_menu_ownerdraw(lp)) return TRUE;
      break;

    case WM_DRAWITEM:
      if (tb_draw((const DRAWITEMSTRUCT *)lp)) return TRUE;
      if (theme_combo_draw((const DRAWITEMSTRUCT *)lp)) return TRUE;
      if (theme_draw_menu_ownerdraw(lp)) return TRUE;
      break;

    case WM_NOTIFY:
    {
      LRESULT sb = theme_statusbar_customdraw((NMHDR *)lp, g_status);
      if (sb != -1) return sb;
      sb = theme_header_customdraw((NMHDR *)lp);
      if (sb != -1) return sb;
      sb = browser_list_customdraw((NMHDR *)lp);
      if (sb != -1) return sb;
      if (browser_panel_handle_notify((NMHDR *)lp)) return 0;
      return 0;
    }

    case WM_PAINT:
    {
      PAINTSTRUCT ps;
      HDC hdc = BeginPaint(hwnd, &ps);
      video_repaint(hdc);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_ERASEBKGND:
      return 1;   /* video.c paints every pixel it owns */

    case WM_CTLCOLORBTN:       /* the corners around the filter bar's push buttons */
    case WM_CTLCOLORLISTBOX:   /* the drop-down lists of the filter bar */
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    {
      HBRUSH br = browser_panel_ctlcolor((HWND)lp, (HDC)wp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_CONTEXTMENU:
      if (browser_panel_handle_contextmenu((HWND)wp,
            (lp == (LPARAM)-1) ? -1 : (int)(short)LOWORD(lp),
            (lp == (LPARAM)-1) ? -1 : (int)(short)HIWORD(lp))) return 0;
      break;

    case WM_SIZE:
      if (wp == SIZE_RESTORED || wp == SIZE_MAXIMIZED) log_window_size(hwnd, LOWORD(lp), HIWORD(lp), 0);       /* (for the log: a window that shrinks by itself) */
      if (wp == SIZE_MINIMIZED)
      {
        if (emu_running && !emu_paused && !netplay_active())
        {
          emu_paused = 1;
          auto_paused_by_minimize = 1;
          waveout_flush();
          gui_update_menu();
          status_set_fps(0);
        }
        return 0;
      }

      if (auto_paused_by_minimize)
      {
        auto_paused_by_minimize = 0;
        if (emu_running && emu_paused)
        {
          emu_paused = 0;
          gui_update_menu();
        }
      }

      layout_status();
      browser_toolbar_layout();
      video_invalidate();
      capture_window_geometry();
      if (browser_panel_visible())
      {
        RECT content;
        get_content_rect(&content);
        browser_panel_layout(&content);
      }

      /* In dark mode the menu bar is painted by hand, and how many rows it
         wraps into changes with the window's width. A live resize does not
         reliably repaint the whole bar on its own -- confirmed by direct
         testing, a stray white patch from the bar's *previous* size and row
         count is left behind, since Windows only invalidates what its own
         (unaware of the hand-painted content) layout thinks changed. Forcing
         a full non-client repaint here, on every size change, clears it. */
      if (theme_is_dark())
      {
        RedrawWindow(hwnd, NULL, NULL, RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE | RDW_ALLCHILDREN);
      }
      return 0;

    case WM_MOVE:
      capture_window_geometry();
      return 0;

    case 0x02E0:   /* WM_DPICHANGED, not in every mingw headers version */
    {
      /* The manifest claims per-monitor awareness, so Windows expects us to
         resize ourselves when the window moves to a different-DPI display. */
      RECT *suggested = (RECT *)lp;

      dpi_changed(hwnd, LOWORD(wp));
      if (suggested && !gui.fullscreen)
      {
        SetWindowPos(hwnd, NULL,
                     suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
      }
      layout_status();
      video_invalidate();
      return 0;
    }

    case WM_GETMINMAXINFO:
    {
      MINMAXINFO *mmi = (MINMAXINFO *)lp;
      mmi->ptMinTrackSize.x = 256;
      mmi->ptMinTrackSize.y = 224;
      /* Windows keeps a window no larger than about the screen unless told otherwise: Window Size 7x to 10x would all come out the same. */
      mmi->ptMaxTrackSize.x = 16384;
      mmi->ptMaxTrackSize.y = 16384;
      return 0;
    }

    case WM_ACTIVATE:
    {
      int active = (LOWORD(wp) != WA_INACTIVE);

      gui_input_set_focus(active);
      if (gui.log_on)                                                    /* for the log: who has the focus (a game that pauses or a gun that does not answer) */
      {
        char other[80] = "";

        if (!active && (HWND)lp) GetWindowTextA((HWND)lp, other, sizeof(other));
        gui_log("Window %s%s%s%s (game %s%s)", active ? (LOWORD(wp) == WA_CLICKACTIVE ? "activated by a click" : "activated") : "deactivated",
                other[0] ? ", the focus goes to \"" : "", other, other[0] ? "\"" : "", emu_running ? "running" : "none", emu_paused ? ", paused" : "");
      }


      if (!active && menu_keyboard_mode) { next_frame_time = 0.0; return 0; }          /* (the menu bar taking the focus) */

      if (!active && gui.pause_on_focus_loss && emu_running && !emu_paused && !netplay_active() &&
          !((HWND)lp && GetWindow((HWND)lp, GW_OWNER) == hwnd))          /* (a window of the program itself, the Cheat Search, takes the focus: the game goes on) */
      {
        emu_paused = 1;
        auto_paused_by_focus = 1;
        waveout_flush();
        gui_update_menu();
        status_set_fps(0);
      }
      else if (active && auto_paused_by_focus)
      {
        auto_paused_by_focus = 0;
        if (emu_running && emu_paused)
        {
          emu_paused = 0;
          gui_update_menu();
        }
      }
      next_frame_time = 0.0;
      return 0;
    }

    case WM_APP_FSBAR:
      if (gui.fullscreen && GetMenu(hwnd)) theme_paint_menubar_selected(hwnd, fs_bar_sel);
      return 0;


    case WM_APP_PACE:
      InterlockedExchange(&pace_pending, 0);
      if (pace_depth > 0) gui_run_step();      /* a window of this program is open: the game goes on behind it */
      return 0;

    case WM_MENUSELECT:
      if (gui.fullscreen && GetMenu(hwnd))
      {
        /* Fullscreen has no title bar, so the system paints the title of the menu that opens (and, as the pointer moves along
           the bar, the next one) white. Which title is open is known here: paint the bar dark again, with that one lit, right
           after the system has painted it (a posted message and a short timer, the system paints a moment after this one). */
        if ((HIWORD(wp) & MF_POPUP) && (HMENU)lp == GetMenu(hwnd)) fs_bar_sel = (int)LOWORD(wp);
        else if (HIWORD(wp) == 0xFFFF && !lp) fs_bar_sel = -1;
        PostMessage(hwnd, WM_APP_FSBAR, 0, 0);
        SetTimer(hwnd, 9101, 25, NULL);
      }
      /* Which command is highlighted in the open menu (-1: none, a submenu title or a separator). */
      if (HIWORD(wp) == 0xFFFF && !lp) menu_sel_id = -1;
      else if (HIWORD(wp) & (MF_POPUP | MF_SEPARATOR | MF_GRAYED | MF_DISABLED)) menu_sel_id = -1;
      else menu_sel_id = LOWORD(wp);
      break;

    case WM_ENTERMENULOOP:
    case WM_ENTERSIZEMOVE:
      if (msg == WM_ENTERSIZEMOVE) { RECT er; GetWindowRect(hwnd, &er); drag_w0 = er.right - er.left; drag_h0 = er.bottom - er.top; }
      in_modal_loop = 1;
      /* The sound queue is emptied when the game stops for a drag or a dialog. A menu leaves the game running (the timer below), and emptying
         the queue at every click on the menu bar made the game run extra frames to fill it again: click after click it ran faster than normal. */
      if (msg != WM_ENTERMENULOOP) waveout_flush();       /* (a menu does not empty it, with Pause When Inactive on either: the game that waits for a drop-down lets it run down by itself) */
      if (msg == WM_ENTERMENULOOP) { menu_popups_open = 0; menu_loop_active = 1; menu_next_step = 0.0; SetTimer(hwnd, 9100, 8, NULL); }
      if (msg == WM_ENTERMENULOOP && !menu_hook)
      {
        menu_sel_id = -1;
        menu_hook = SetWindowsHookExA(WH_MSGFILTER, menu_stay_hook, NULL, GetCurrentThreadId());
      }
      return 0;

    case WM_EXITMENULOOP:
    case WM_EXITSIZEMOVE:
      if (msg == WM_EXITMENULOOP) { fs_bar_sel = -1; if (gui.fullscreen && GetMenu(hwnd)) PostMessage(hwnd, WM_APP_FSBAR, 0, 0); }
      if (msg == WM_EXITMENULOOP && menu_hook) { UnhookWindowsHookEx(menu_hook); menu_hook = NULL; menu_sel_id = -1; }
      if (msg == WM_EXITMENULOOP)
      {
        menu_keyboard_mode = 0;
        menu_popups_open = 0;
        menu_loop_active = 0;
        if (gui.pause_on_focus_loss)
        {
          next_frame_time = 0.0;
          if (emu_running && gui.sound_enabled && !netplay_active() && speed_pct == 100)
          {
            /* The game waited for the menu and the sound queue ran dry. Running frames to fill it made the game gain a few frames at every click, so it is
               filled with silence instead: the game goes on at its own speed. */
            static short silence[4096];
            int n = (int)(waveout_rate() / emu_frame_rate() + 0.5), k;

            if (n > 2048) n = 2048;
            for (k = 0; n > 0 && k < gui.latency && waveout_pending() < gui.latency; k++) waveout_submit(silence, n);
          }
        }
        KillTimer(hwnd, 9100);
        if (menu_rebuild_pending) SetTimer(hwnd, 9004, 1, NULL);        /* (not inside the menu's own shutdown) */
        if (auto_paused_by_focus && GetForegroundWindow() == hwnd)       /* a pause the focus change made while the menu was open ends with it */
        {
          auto_paused_by_focus = 0;
          if (emu_running && emu_paused) { emu_paused = 0; gui_update_menu(); }
        }
      }
      if (msg == WM_EXITSIZEMOVE) { RECT cr; GetClientRect(hwnd, &cr); log_window_size(hwnd, cr.right, cr.bottom, 1); }          /* (the size a drag ended with) */
      if (msg == WM_EXITSIZEMOVE && !IsZoomed(hwnd) && !gui.fullscreen)
      {
        RECT er;
        GetWindowRect(hwnd, &er);
        if (er.right - er.left != drag_w0 || er.bottom - er.top != drag_h0)       /* resized by the edge (not just moved) */
        {
          user_win_w = er.right - er.left;
          user_win_h = er.bottom - er.top;
          capture_window_geometry();
        }
      }
      in_modal_loop = 0;
      next_frame_time = 0.0;
      return 0;

    case WM_COPYDATA:
    {
      /* A second launch (Keep Only One Instance) hands over the game it was asked to open. */
      const COPYDATASTRUCT *cd = (const COPYDATASTRUCT *)lp;

      if (cd && cd->dwData == 0x47505831 && cd->lpData && cd->cbData > 1 && cd->cbData < GUI_PATH_LEN &&
          ((const char *)cd->lpData)[cd->cbData - 1] == '\0')
      {
        /* Only another copy of this very program may hand a game over (its window is in wp), and only a file that exists. */
        char path[GUI_PATH_LEN], mine[MAX_PATH], theirs[MAX_PATH];
        DWORD pid = 0, n = sizeof(theirs), attr;
        HANDLE ph;
        int same = 0;

        GetWindowThreadProcessId((HWND)wp, &pid);
        ph = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
        if (ph)
        {
          same = GetModuleFileNameA(NULL, mine, sizeof(mine)) && QueryFullProcessImageNameA(ph, 0, theirs, &n) && !lstrcmpiA(mine, theirs);
          CloseHandle(ph);
        }
        lstrcpynA(path, (const char *)cd->lpData, sizeof(path));
        attr = GetFileAttributesA(path);
        if (!same || attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return FALSE;
        handle_dropped_file(path);
        return TRUE;
      }
      return FALSE;
    }

    case WM_DROPFILES:
    {
      HDROP drop = (HDROP)wp;
      char path[GUI_PATH_LEN];

      UINT dropped = DragQueryFileA(drop, 0xFFFFFFFF, NULL, 0);

      if (DragQueryFileA(drop, 0, path, sizeof(path)))
      {
        handle_dropped_file(path);
        SetForegroundWindow(hwnd);
        if (dropped > 1) gui_notify("Only the first of %u dropped files was opened", (unsigned)dropped);
      }
      DragFinish(drop);
      return 0;
    }

    case WM_SYSCOMMAND:
      /* Do not let the screensaver interrupt a game. */
      if ((wp & 0xFFF0) == SC_SCREENSAVE || (wp & 0xFFF0) == SC_MONITORPOWER)
      {
        if (emu_running && !emu_paused) return 0;
      }

      /* F10 and Alt open the menu bar for the keyboard (SC_KEYMENU). That briefly takes the focus from the game window, which
         would trigger "Pause emulation when in background" and leave the game paused; while the bar is open the game waits
         anyway (the menu loop), so the focus change is not counted as leaving the program, and when the bar closes the game
         carries on. */
      if ((wp & 0xFFF0) == SC_KEYMENU && GetMenu(hwnd)) menu_keyboard_mode = 1;

      break;

    case WM_QUERYENDSESSION:
      return TRUE;

    case WM_ENDSESSION:
      /* Windows is shutting down or logging off and will end the process
         without a WM_CLOSE: write out everything worth keeping now. */
      if (wp)
      {
        emu_close_rom();                /* (the game's high scores and memory card, the resume point and a recording in progress: the process is ended right after this) */
        config_save();
        config_save_wait();
      }
      return 0;

    case WM_CLOSE:
      if (emu_running && gui.confirm_exit && !cli_exit_on_close && !restart_closing)
      {
        int keep = 1, what = exit_ask(hwnd, &keep);
        if (what && !keep) skip_autosave_once = 1;
        if (what == 1) { emu_close_rom(); return 0; }       /* Stop Emulation: back to the game list, the program stays */
        if (what == 0) return 0;                            /* Cancel */
      }
      DestroyWindow(hwnd);
      return 0;

    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;

    case WM_DISPLAYCHANGE:
      video_display_changed();
      if (!gui.fullscreen && !IsZoomed(hwnd) && !IsIconic(hwnd)) fit_window_on_screen();
      break;

    case WM_ACTIVATEAPP:
      video_app_activate(wp != 0);
      break;

    case WM_SETTINGCHANGE:
      theme_handle_settingchange(hwnd);
      follow_high_contrast();
      return 0;

    default:
      break;
  }

  return DefWindowProc(hwnd, msg, wp, lp);
}

/****************************************************************************
 * Startup
 ****************************************************************************/

static int create_main_window(void)
{
  int center_window_at_start = 0;
  POINT pt_origin = { 0, 0 };
  WNDCLASSEXA wc;
  RECT rc;
  int w, h;
  int x, y;

  ZeroMemory(&wc, sizeof(wc));
  wc.cbSize        = sizeof(wc);
  wc.style         = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
  wc.lpfnWndProc   = wnd_proc;
  wc.hInstance     = g_inst;
  wc.hIcon         = LoadIconA(g_inst, MAKEINTRESOURCEA(IDI_APPICON));
  wc.hIconSm       = wc.hIcon;
  wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
  wc.lpszClassName = APP_CLASS; i18n_keep_ltr(APP_CLASS);

  if (!RegisterClassExA(&wc)) return 0;

  g_menu = LoadMenuA(g_inst, MAKEINTRESOURCEA(IDR_MAINMENU));
  i18n_language_menu(g_menu, gui.language);
  i18n_menu(g_menu);

  video_preferred_size(gui.scale, &w, &h);
  rc.left = 0; rc.top = 0; rc.right = w; rc.bottom = h;
  AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, TRUE, 0);

  {
    int mw = menu_bar_min_width(g_menu);
    if (mw > rc.right - rc.left) rc.right = rc.left + mw;
  }

  theme_set_menu_bar(g_menu);
  if (theme_menus_owner()) theme_ownerdraw_menu(g_menu);
  theme_menu_icons(g_menu);                 /* the pictures (in the Large interface the owner-drawn items paint them themselves) */
  hotkeys_apply_menu();   /* the labels show the shortcuts as they are set now */

  /*
   * Use the saved position only if it still lands on a real monitor --
   * otherwise a since-unplugged second monitor would put the window
   * somewhere the person can never reach. MonitorFromRect returns NULL for
   * a rect that intersects nothing, which is exactly the check needed.
   */
  x = CW_USEDEFAULT;
  y = CW_USEDEFAULT;
  center_window_at_start = 1;      /* until a saved position turns out to be usable */

  if (gui.window_x > -32000 && gui.window_y > -32000)
  {
    RECT candidate;
    candidate.left   = gui.window_x;
    candidate.top    = gui.window_y;
    candidate.right  = gui.window_x + (rc.right - rc.left);
    candidate.bottom = gui.window_y + (rc.bottom - rc.top);

    if (MonitorFromRect(&candidate, MONITOR_DEFAULTTONULL) != NULL)
    {
      x = gui.window_x;
      y = gui.window_y;
      center_window_at_start = 0;
    }
  }

  g_hwnd = CreateWindowExA(0, APP_CLASS, APP_NAME, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           x, y,
                           rc.right - rc.left, rc.bottom - rc.top,
                           NULL, g_menu, g_inst, NULL);
  if (!g_hwnd) return 0;

  g_status = CreateWindowExA(WS_EX_COMPOSITED | (i18n_rtl ? WS_EX_LAYOUTRTL | WS_EX_RTLREADING : 0), STATUSCLASSNAMEA, NULL,
                             WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                             0, 0, 0, 0, g_hwnd, NULL, g_inst, NULL);
  SendMessage(g_status, WM_SETFONT, (WPARAM)gui_get_ui_font(), TRUE);
  if (gui.hide_statusbar) ShowWindow(g_status, SW_HIDE);

  browser_panel_create(g_hwnd);

  g_accel = hotkeys_build_accel();

  DragAcceptFiles(g_hwnd, TRUE);
  layout_status();

  /* Skipped when about to restore maximized: WinMain will maximize right
     after this returns, which would just discard this resize. */
  if (!gui.window_maximized)
  {
    /* Now that the status bar exists its real height is known, so the
       client area can be sized to give exactly the requested scale. */
    gui_resize_to_scale(gui.scale);
    if (gui.window_w > 100 && gui.window_h > 100)               /* the size the window had when it was closed (a dragged one included) */
    {
      RECT sz;

      SetWindowPos(g_hwnd, NULL, 0, 0, gui.window_w, gui.window_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      fit_window_on_screen();                                   /* (a size saved on a bigger screen is brought inside this one) */
      GetWindowRect(g_hwnd, &sz);
      user_win_w = sz.right - sz.left;                          /* (kept when a game starts, as a size dragged to in this run is) */
      user_win_h = sz.bottom - sz.top;
    }

    /* The first run (no Window Size saved yet) opens at the size that fits the screen: the default is 3x, which is taller than a
       small screen. A Window Size that was chosen is kept as it is, even when it is bigger than the screen. */
    if (!gui_scale_saved)
    {
      MONITORINFO fit;
      RECT wr;
      HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);

      fit.cbSize = sizeof(fit);
      while (gui.scale > 1 && GetMonitorInfo(mon, &fit) && GetWindowRect(g_hwnd, &wr) &&
             (wr.bottom - wr.top > fit.rcWork.bottom - fit.rcWork.top ||
              wr.right - wr.left > fit.rcWork.right - fit.rcWork.left))
      {
        gui.scale--;
        gui_resize_to_scale(gui.scale);
      }
    }
  }

  /* No saved position: open in the middle of the screen, not wherever Windows
     cascades a new window. Done after the final resize so the size is settled. */
  if (center_window_at_start && !gui.window_maximized)
  {
    RECT wr, area;
    MONITORINFO mi;
    HMONITOR mon = MonitorFromPoint(pt_origin, MONITOR_DEFAULTTOPRIMARY);

    mi.cbSize = sizeof(mi);
    if (GetWindowRect(g_hwnd, &wr) && GetMonitorInfo(mon, &mi))
    {
      int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
      int px, py;

      area = mi.rcWork;
      /* The chosen window size is kept even when it is bigger than the screen; then the top left corner stays on the screen
         (the title bar and the menu), and the bottom edge goes past the taskbar. */
      px = area.left + ((area.right - area.left) - ww) / 2;
      py = area.top + ((area.bottom - area.top) - wh) / 2;
      if (px < area.left) px = area.left;
      if (py < area.top)  py = area.top;
      SetWindowPos(g_hwnd, NULL, px, py, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
  }

  return 1;
}

/* Pulls the first command-line argument out, if there is one. */
/* Command line, for launching from a frontend (LaunchBox, Pegasus, Playnite,
   ES-DE, Steam ROM Manager and the like):

     "FinalBurn Neo EX.exe" [options] <rom>

   Options (a leading - or --, and unknown ones are ignored):
     -f, --fullscreen      start the game in fullscreen
     -w, --windowed        start the game in a window
     -x, --exit-on-close   quit the program when the game is closed
                           (Stop) -- hands control back to the frontend
     -m, --mute            start with the sound muted
     --no-sound            no sound at all: the sound device is not opened
     --runahead N          Run-Ahead for this launch only: 0 (off), 1 or 2 frames
     -s N, --state N       load save state slot N once the game has started
     -h, --help            show this list
   The ROM is the first argument that is not an option. */

static void parse_command_line(char *rom, int rom_len)
{
  LPWSTR *argv;
  int argc = 0, i;

  rom[0] = '\0';

  argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv) return;

  for (i = 1; i < argc; i++)
  {
    const wchar_t *a = argv[i];

    if (a[0] == L'-' && a[1])
    {
      const wchar_t *o = a + (a[1] == L'-' ? 2 : 1);

      if (!lstrcmpiW(o, L"f") || !lstrcmpiW(o, L"fullscreen"))          cli_fullscreen = 1;
      else if (!lstrcmpiW(o, L"w") || !lstrcmpiW(o, L"windowed"))       cli_fullscreen = 0;
      else if (!lstrcmpiW(o, L"x") || !lstrcmpiW(o, L"exit-on-close") ||
               !lstrcmpiW(o, L"quit-on-close"))                         cli_exit_on_close = 1;
      else if (!lstrcmpiW(o, L"h") || !lstrcmpiW(o, L"help") || !lstrcmpiW(o, L"?")) cli_help = 1;
      else if (!lstrcmpiW(o, L"restarted"))                            cli_restarted = 1;
      else if (!lstrcmpiW(o, L"m") || !lstrcmpiW(o, L"mute"))          cli_mute = 1;
      else if (!lstrcmpiW(o, L"p") || !lstrcmpiW(o, L"paused"))         cli_paused = 1;
      else if (!lstrcmpiW(o, L"no-sound") || !lstrcmpiW(o, L"nosound")) cli_no_sound = 1;
      else if ((!lstrcmpiW(o, L"fast-forward") || !lstrcmpiW(o, L"ff")) && i + 1 < argc)
      {
        cli_ff = _wtoi(argv[++i]);
        if (cli_ff < 2 || cli_ff > 16) cli_ff = 0;
      }
      else if (!lstrcmpiW(o, L"runahead") && i + 1 < argc)
      {
        cli_runahead = _wtoi(argv[++i]);
        if (cli_runahead < 0 || cli_runahead > 2) cli_runahead = -1;
      }
      else if (!lstrcmpiW(o, L"scale") && i + 1 < argc)
      {
        cli_scale = _wtoi(argv[++i]);
        if (cli_scale < 1 || cli_scale > 10) cli_scale = -1;
      }
      else if (!lstrcmpiW(o, L"config") && i + 1 < argc) i++;                   /* (read by the settings code: config.c) */
      else if (!lstrcmpiW(o, L"after-pid") && i + 1 < argc) i++;                /* (used by wait_for_closing_copy) */
      else if (!lstrcmpiW(o, L"profile") && i + 1 < argc)
      {
        if (!WideCharToMultiByte(CP_ACP, 0, argv[++i], -1, cli_profile, (int)sizeof(cli_profile), NULL, NULL)) cli_profile[0] = '\0';          /* (too long for the room: no name, not half of one) */
      }
      else if (!lstrcmpiW(o, L"state-file") && i + 1 < argc)
      {
        if (!WideCharToMultiByte(CP_ACP, 0, argv[++i], -1, cli_state_file, (int)sizeof(cli_state_file), NULL, NULL)) cli_state_file[0] = '\0';
      }
      else if ((!lstrcmpiW(o, L"s") || !lstrcmpiW(o, L"state")) && i + 1 < argc)
      {
        cli_state = _wtoi(argv[++i]);
        resume_prompt_blocked = 1;
        if (cli_state < 0 || cli_state >= GUI_SLOT_MAX) cli_state = -1;
      }
      continue;   /* anything else starting with - is not for us */
    }

    if (!rom[0])
    {
      if (!WideCharToMultiByte(CP_ACP, 0, a, -1, rom, rom_len, NULL, NULL)) rom[0] = '\0';
    }
  }

  LocalFree(argv);
}

/* Ctrl+C / X / V / A / Z, and the digits, with the focus in a text box are copy and typing, not a program shortcut
   (Ctrl+C is Cheats). */
static int is_text_edit_key(const MSG *m)
{
  char cls[16];
  HWND f;

  /* Page Up / Page Down are the list's own (scrolling). */
  if (m->message == WM_KEYDOWN && (m->wParam == VK_PRIOR || m->wParam == VK_NEXT) &&
      !(GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000) && !(GetKeyState(VK_SHIFT) & 0x8000))
    return 1;

  if (m->message == WM_KEYDOWN && m->wParam >= '0' && m->wParam <= '9' &&
      !(GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000))
  {
    /* Digits (the state slot shortcuts) are typing when a text box has the focus, and, with no game
       running, the list's type-ahead ("1943", "688 Attack Sub"): a state shortcut has nothing to do then. */
    if (!emu_running) return 1;
    f = GetFocus();
    return f && GetClassNameA(f, cls, sizeof(cls)) && !lstrcmpiA(cls, "Edit");
  }
  if (m->message != WM_KEYDOWN || !(GetKeyState(VK_CONTROL) & 0x8000)) return 0;
  if (m->wParam != 'C' && m->wParam != 'X' && m->wParam != 'V' && m->wParam != 'A' && m->wParam != 'Z') return 0;
  f = GetFocus();
  return f && GetClassNameA(f, cls, sizeof(cls)) && !lstrcmpiA(cls, "Edit");
}

/* A crash leaves a line in the log: what went wrong and where. */
/* A crash is always written down, with or without Enable Log: finalburn-neo-ex-crash.txt (what happened and where, as module
   + offset) and finalburn-neo-ex-crash.dmp (a small minidump that opens in Visual Studio or WinDbg). Only the last crash is
   kept. Nothing else is done here: the program is in an unknown state, so no save is attempted. */
static LONG WINAPI crash_logger(EXCEPTION_POINTERS *ep)
{
  static volatile LONG busy;
  char dir[MAX_PATH], txt[MAX_PATH + 32], dmp[MAX_PATH + 32], mod[MAX_PATH] = "?", line[600];
  ULONG_PTR a = (ULONG_PTR)ep->ExceptionRecord->ExceptionAddress;
  HMODULE hm = NULL;
  DWORD n, wrote;
  HANDLE f;
  char *slash;

  if (InterlockedExchange(&busy, 1)) return EXCEPTION_CONTINUE_SEARCH;       /* a crash while handling a crash */
  gui_restore_combo_animation();                                              /* the Windows setting a window had turned off */
  if (!gui.crash_report)                                                      /* Settings > Emulation > Enable Crash Report */
  {
    gui_log("CRASH: exception %08lX", (unsigned long)ep->ExceptionRecord->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
  }

  n = GetModuleFileNameA(NULL, dir, sizeof(dir));
  if (n == 0 || n >= sizeof(dir)) FBN_CPY(dir, ".\\");
  else if ((slash = strrchr(dir, '\\')) != NULL) slash[1] = '\0';
  {
    char logs[GUI_PATH_LEN];
    lstrcpynA(logs, osd_path("Logs"), sizeof(logs));
    gui_make_dirs(logs);                                                      /* the "Logs" folder next to the program (or the one chosen) */
    wsprintfA(txt, "%s\\finalburn-neo-ex-crash.txt", logs);
    wsprintfA(dmp, "%s\\finalburn-neo-ex-crash.dmp", logs);
  }

  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &hm) && hm)
    GetModuleFileNameA(hm, mod, sizeof(mod));
  {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wsprintfA(line, "%04d-%02d-%02d %02d:%02d:%02d  FinalBurn Neo EX crashed (%s)\r\nException %08lX at address %08lX%08lX\r\nModule %s + %08lX\r\n"
                    "Game running: %s\r\n",
              t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, sizeof(void *) == 8 ? "64-bit" : "32-bit",
              (unsigned long)ep->ExceptionRecord->ExceptionCode, (unsigned long)((unsigned long long)a >> 32), (unsigned long)(a & 0xFFFFFFFFUL),
              mod, (unsigned long)(a - (ULONG_PTR)hm), emu_running ? "yes" : "no");
  }
  f = CreateFileA(txt, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (f != INVALID_HANDLE_VALUE)
  {
    WriteFile(f, line, (DWORD)lstrlenA(line), &wrote, NULL);
    CloseHandle(f);
  }
  gui_log("CRASH: exception %08lX at address %08lX%08lX", (unsigned long)ep->ExceptionRecord->ExceptionCode,
          (unsigned long)((unsigned long long)a >> 32), (unsigned long)(a & 0xFFFFFFFFUL));

  /* The minidump: dbghelp.dll is looked for only now, so the program does not depend on it. */
  {
    typedef BOOL (WINAPI *dump_fn)(HANDLE, DWORD, HANDLE, int, void *, void *, void *);
    HMODULE dh = LoadLibraryExA("dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    dump_fn dump = dh ? (dump_fn)(void *)GetProcAddress(dh, "MiniDumpWriteDump") : NULL;

    if (dump)
    {
      /* MINIDUMP_EXCEPTION_INFORMATION is declared with 4-byte packing: on 64-bit the pointer sits right after the
         thread id, not at an 8-byte boundary. With the natural layout dbghelp read a wrong pointer and wrote nothing
         (a dump of 0 bytes). */
      #pragma pack(push, 4)
      struct { DWORD ThreadId; EXCEPTION_POINTERS *ExceptionPointers; BOOL ClientPointers; } mei;
      #pragma pack(pop)
      HANDLE df = CreateFileA(dmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

      mei.ThreadId = GetCurrentThreadId();
      mei.ExceptionPointers = ep;
      mei.ClientPointers = FALSE;
      if (df != INVALID_HANDLE_VALUE)
      {
        BOOL ok = dump(GetCurrentProcess(), GetCurrentProcessId(), df, 0 /* MiniDumpNormal */, &mei, NULL, NULL);
        DWORD err = ok ? 0 : GetLastError();

        CloseHandle(df);
        if (!ok)
        {
          char note[96];
          DeleteFileA(dmp);                                   /* no empty file left behind */
          wsprintfA(note, "Minidump not written (error %08lX)\r\n", (unsigned long)err);
          f = CreateFileA(txt, FILE_APPEND_DATA, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
          if (f != INVALID_HANDLE_VALUE) { WriteFile(f, note, (DWORD)lstrlenA(note), &wrote, NULL); CloseHandle(f); }
        }
      }
    }
    else
    {
      f = CreateFileA(txt, FILE_APPEND_DATA, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
      if (f != INVALID_HANDLE_VALUE) { WriteFile(f, "Minidump not written (dbghelp.dll not found)\r\n", 46, &wrote, NULL); CloseHandle(f); }
    }
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

/* Keep Only One Instance: one named mutex per program folder (a copy in another folder has its own settings and
   saves, so it may run alongside). Returns 1 when another copy is already running and has been handed the work. */
static int hand_over_to_running_copy(void)
{
  char exe[MAX_PATH], rom[GUI_PATH_LEN], name[64];
  unsigned h = 2166136261u;
  const char *s;
  HANDLE mx;
  HWND me;
  int tries;

  if (!gui.single_instance || !GetModuleFileNameA(NULL, exe, sizeof(exe))) return 0;
  parse_command_line(rom, sizeof(rom));
  if (cli_help || cli_exit_on_close) return 0;               /* a frontend wants its own process, and its exit */

  for (s = exe; *s; s++) { h ^= (unsigned char)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s); h *= 16777619u; }
  wsprintfA(name, "Local\\FinalBurnNeoEXGUI-%08X", h);
  mx = CreateMutexA(NULL, FALSE, name);                       /* kept for as long as the program runs */
  if (!mx || GetLastError() != ERROR_ALREADY_EXISTS || cli_restarted) return 0;   /* (a restart takes over the mutex from the copy that is closing) */

  /* A window of its own to tell the other copy who is calling (message-only: never shown). */
  me = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 0, 0, HWND_MESSAGE, NULL, g_inst, NULL);

  /* The other copy may still be starting up: look for its window for a few seconds. */
  for (tries = 0; tries < 30; tries++)
  {
    HWND w = NULL;

    while ((w = FindWindowExA(NULL, w, APP_CLASS, NULL)) != NULL)
    {
      DWORD pid = 0;
      HANDLE ph;
      char other[MAX_PATH];
      DWORD n = sizeof(other);
      int same = 0;

      GetWindowThreadProcessId(w, &pid);
      ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      if (ph)
      {
        same = QueryFullProcessImageNameA(ph, 0, other, &n) && !lstrcmpiA(other, exe);
        CloseHandle(ph);
      }
      if (!same || pid == GetCurrentProcessId()) continue;

      if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
      if (rom[0])
      {
        COPYDATASTRUCT cd;
        cd.dwData = 0x47505831;
        cd.cbData = (DWORD)lstrlenA(rom) + 1;
        cd.lpData = rom;
        SendMessageTimeoutA(w, WM_COPYDATA, (WPARAM)me, (LPARAM)&cd, SMTO_ABORTIFHUNG, 5000, NULL);
      }
      AllowSetForegroundWindow(pid);
      SetForegroundWindow(w);
      return 1;
    }
    Sleep(100);
  }
  return 0;          /* no window turned up: carry on as a copy of our own */
}

static int folder_readonly;   /* the program's own folder cannot be written to (settings, saves and covers would be lost) */

/* A copy started by a restart (a language, the interface size) waits for the copy that is closing to be gone, so it reads the settings file after that copy
   has written it, not while it does (a half-written file read as empty gave an empty list of recently played games). */
static void wait_for_closing_copy(void)
{
  int argc = 0, i;
  LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);

  if (!argv) return;
  for (i = 1; i + 1 < argc; i++)
  {
    if (argv[i][0] == L'-' && !lstrcmpiW(argv[i] + (argv[i][1] == L'-' ? 2 : 1), L"after-pid"))
    {
      HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)_wtoi(argv[i + 1]));

      if (h)
      {
        WaitForSingleObject(h, 8000);               /* (not for ever: a copy that does not close is left) */
        CloseHandle(h);
      }
    }
  }
  LocalFree(argv);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
  INITCOMMONCONTROLSEX icc;
  MSG msg;
  char startup_rom[GUI_PATH_LEN];

  (void)prev;
  (void)cmdline;

  g_inst = inst;
  CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);        /* kept for the whole run: the sound device code starts and ends COM at each open, which then never takes it down */
  dpi_init();

  QueryPerformanceFrequency(&perf_freq);
  timing_boost();
  if (perf_freq.QuadPart == 0) perf_freq.QuadPart = 1;

  icc.dwSize = sizeof(icc);
  icc.dwICC  = ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_LINK_CLASS;
  InitCommonControlsEx(&icc);

  wait_for_closing_copy();
  config_load();
  i18n_init(gui.language);                   /* the language of the menus, windows and messages (Languages folder) */
  if (hand_over_to_running_copy()) return 0;
  {
    HANDLE t = CreateFileA(osd_path("fbnex-write-test.tmp"), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (t == INVALID_HANDLE_VALUE) folder_readonly = 1;
    else CloseHandle(t);
  }
  SetUnhandledExceptionFilter(crash_logger);
  gui_log("FinalBurn Neo EX started (%s)", sizeof(void *) == 8 ? "64-bit" : "32-bit");
  if (gui_data_in_appdata) gui_log("The program's folder cannot be written to: settings, saves and the rest are kept in %s", osd_path(""));
  log_system_info();
  history_load();
  netplay_init(&np_iface);
  gui.fullscreen = 0;   /* never restored across runs -- see the note near WinMain's end */

  ensure_dir("ROMs");                     /* (a place for the games; nothing needs it: game folders are chosen in the list) */
  ensure_dir("Saves");
  ensure_dir("States");
  ensure_dir("Screenshots");
  ensure_dir("System");
  ensure_dir("System\\fbneo");
  ensure_dir("System\\fbneo\\DIPs");      /* (the per-game option files of the core) */
  fb_cheats_migrate();                      /* (cheat files of an earlier build move to the core's own folder) */
  ensure_dir("Images\\Covers");
  ensure_dir("Recordings");
  ensure_dir("Images\\Bezels");
  ensure_dir("Plugins");
#ifdef _WIN64
  ensure_dir("Shaders");
#endif
  /* Before create_main_window(), not after -- that call loads and
     attaches the menu resource, and the app-wide dark mode preference
     needs to already be active for the menu *bar* itself (not just its
     dropdown popups, which pick it up regardless of timing) to render
     dark. */
  theme_init();

  if (!create_main_window())
  {
    MessageBoxA(NULL, "The main window could not be created.",
                APP_NAME, MB_OK | MB_ICONERROR);
    return 1;
  }

  theme_apply_to_window(g_hwnd);
  follow_high_contrast();                    /* (Windows may be in a high-contrast mode already) */

  if (!video_init())
  {
    MessageBoxA(g_hwnd, "The video buffer could not be created.",
                APP_NAME, MB_OK | MB_ICONERROR);
    return 1;
  }

  /* Restore whichever render filter was active last session. A name that no
     longer matches anything (a filter that was removed or renamed, or a
     leftover .rpi filename) just leaves filtering off and clears the saved
     value. */
  if (gui.render_filter[0])
  {
    char saved[64];
    lstrcpynA(saved, gui.render_filter, sizeof(saved));
    if (!video_set_filter_by_name(saved))
    {
      gui_log("The render filter \"%s\" of the settings file is not in this version (removed or renamed): no filter is used", saved);
      gui_status("The render filter \"%s\" is not in this version: no filter is used", saved);
    }
  }

  gui_input_init();
  rewind_init();
  rewind_apply_memory();
  rewind_enable(gui.rewind);

  if (cli_no_sound && gui.sound_enabled) { gui.cli_keep_sound = gui.sound_enabled; gui.sound_enabled = 0; }       /* (for this launch only: the settings file keeps what it had) */
  if (cli_runahead >= 0) { gui.cli_keep_runahead = gui.runahead; gui.runahead = cli_runahead; }
  if (cli_ff > 0) { gui.cli_keep_ff = gui.fast_forward_ratio; gui.fast_forward_ratio = cli_ff; }       /* (for this launch only) */
  if (gui.sound_enabled && !waveout_open(gui.sample_rate))
  {
    gui.sound_enabled = 0;
    gui_status("No audio device available, sound is off");
  }
  waveout_set_volume(gui.volume);

  rebuild_recent_menu();
  rebuild_filter_menu();
  gui_update_menu();
  update_title();

  ShowWindow(g_hwnd, gui.window_maximized ? SW_MAXIMIZE : show);
  UpdateWindow(g_hwnd);
  apply_always_on_top();
  if (folder_readonly)
  {
    char wmsg[GUI_PATH_LEN + 300];
    wsprintfA(wmsg,
      "The program cannot write to its own folder or to the Local AppData folder:\n%s\n\nYour settings, hotkeys, saves and covers would not be kept. "
      "Move the program to a folder you can write to, such as Documents or the Desktop (not Program Files), and start it from there.",
      osd_path(""));
    MessageBoxA(g_hwnd, wmsg, "Folder Not Writable", MB_OK | MB_ICONWARNING);
  }

  /* Confirmed by direct testing: any real resize (either direction)
     fixes a stale-paint artifact that's otherwise present from first
     launch -- so trigger the exact same layout/repaint path a genuine
     WM_SIZE runs, once, right here, rather than waiting for the user
     to happen to resize the window themselves. */
  SendMessage(g_hwnd, WM_SIZE, 0, 0);

  /* Confirmed by direct testing (the Large interface + a dark theme, a window narrow
     enough that the owner-drawn menu bar wraps to more than one row): some
     of the bar's own titles -- not popup items, the top-level titles
     themselves -- come up blank on the very first paint and stay that way
     until something (a click, a hover, or an actual resize) makes Windows
     lay the bar out again, at which point the missing titles appear for
     good. WM_SIZE above does not reach this: it is the non-client menu area,
     not the client area, that came up wrong. A same-size SWP_FRAMECHANGED
     asks for a repaint but not a new layout, and does not fix it either --
     what does is a real size change, so the window is grown by a pixel and
     immediately put back, forcing Windows to lay the bar out again at its
     real width rather than repaint whatever it already (incompletely) had. */
  if (gui.large_ui)
  {
    RECT wr;
    GetWindowRect(g_hwnd, &wr);
    SetWindowPos(g_hwnd, NULL, 0, 0, wr.right - wr.left + 1, wr.bottom - wr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(g_hwnd, NULL, 0, 0, wr.right - wr.left, wr.bottom - wr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  }

  parse_command_line(startup_rom, sizeof(startup_rom));
  if (cli_profile[0] && !gui_apply_profile(cli_profile)) gui_log("Controls profile '%s' not found in the Profiles folder", cli_profile);

  if (cli_help)
  {
    MessageBoxA(g_hwnd,
      "FinalBurn Neo EX [options] <game set>\n\n"
      "  -f, --fullscreen     start the game in fullscreen\n"
      "  -w, --windowed       start the game in a window\n"
      "  -x, --exit-on-close  quit when the game is closed (for frontends)\n"
      "  -s N, --state N      load save state slot N after starting\n"
      "  --state-file FILE    load a state file after starting\n"
      "  -m, --mute           start with the sound muted\n"
      "  --no-sound           no sound at all (the sound device is not opened)\n"
      "  --runahead N         Run-Ahead for this launch: 0 (off), 1 or 2 frames\n"
      "  --fast-forward N     Fast Forward speed for this launch: 2 to 16 frames per shown frame\n"
      "  -p, --paused         start the game paused\n"
      "  --scale N            window size, 1 to 10 times the game's picture\n"
      "  --config FILE        use another settings file\n"
      "  --profile NAME       use a controls profile (Profiles folder)\n"
      "  -h, --help           show this list",
      APP_NAME, MB_OK | MB_ICONINFORMATION);
  }

  if (startup_rom[0])
  {
    int keep_fs = gui.fullscreen_on_load;

    /* The command line decides fullscreen for this launch only. */
    if (cli_fullscreen >= 0) gui.fullscreen_on_load = cli_fullscreen;
    if (cli_mute && gui.sound_enabled) { if (gui.cli_keep_sound < 0) gui.cli_keep_sound = gui.sound_enabled; gui.sound_enabled = 0; }
    if (cli_scale > 0) gui.scale = cli_scale;
    emu_load_rom(startup_rom);
    gui.fullscreen_on_load = keep_fs;

    if (emu_running && cli_state_file[0]) emu_load_state_file(cli_state_file);
    if (emu_running && cli_paused) { emu_paused = 1; gui_update_menu(); }

    if (emu_running && cli_state >= 0)
    {
      gui.state_slot = cli_state;
      SendMessage(g_hwnd, WM_COMMAND, MAKEWPARAM(IDM_FILE_LOADSTATE, 0), 0);
    }

    /* A frontend started this to play that game: if it did not load, there
       is nothing to stay open for. */
    if (!emu_running && cli_exit_on_close) PostMessage(g_hwnd, WM_CLOSE, 0, 0);
  }

  if (!emu_running)
  {
    RECT content;
    gui_status_persistent("Open a game to start, or drop one on this window");
    get_content_rect(&content);
    browser_panel_layout(&content);
    browser_panel_show(1);
  }

  /* Fullscreen deliberately does not carry over between runs -- always
     start windowed regardless of what gui.fullscreen was saved as. The
     field itself still gets tracked and saved during the session (menu
     checkmark state, various runtime guards elsewhere read it), it's only
     the startup restore that's skipped. */
  fps_tick = GetTickCount();

  for (;;)
  {
    int quit = 0;

    while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))
    {
      if (msg.message == WM_QUIT) { quit = 1; break; }

      if (ramsearch_hwnd && IsDialogMessage(ramsearch_hwnd, &msg)) continue;        /* (the Cheat Search window stays open while the game runs) */

      if (msg.message == WM_KEYDOWN && pause_menu_key(msg.wParam)) continue;

      if (browser_panel_visible())
      {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && browser_panel_handle_return())
          continue;

        browser_type_ahead(&msg);   /* a letter goes to the game list, wherever the focus was */

        /* Shortcuts first, ahead of the dialog-style key handling, so they work whichever control
           has the focus (Ctrl+F toggles the search bar, whatever it is set to under Input > Hotkeys). */
        if ((msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) && g_accel && !is_text_edit_key(&msg) &&
            TranslateAccelerator(g_hwnd, g_accel, &msg))
          continue;

        /* IsDialogMessage is documented as usable on any top-level window
           that manages child controls the way a dialog does, not only real
           dialog boxes -- this is what gives Tab/Shift+Tab navigation
           between the search box, list and buttons without hand-rolling
           focus management. Gated on the panel being visible so it can
           never intercept a keystroke meant for the emulator itself, which
           only reads input while this panel is hidden. */
        if (IsDialogMessage(g_hwnd, &msg)) continue;
      }

      int text_edit = is_text_edit_key(&msg);

      if (text_edit || !g_accel || !TranslateAccelerator(g_hwnd, g_accel, &msg))
      {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
      }
    }

    if (quit) break;

    emulation_step();
  }

  pace_shutdown();
  browser_covers_shutdown();
  emu_close_rom();
  netplay_shutdown();
  config_save();
  config_save_wait();

  waveout_close();
  gui_input_shutdown();
  video_wait_screenshots();
  video_shutdown();

  return (int)msg.wParam;
}
