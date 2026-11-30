/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  dialogs.c -- the modal dialogs reachable from the menu.
 ****************************************************************************/

#include <windows.h>
#include <mmsystem.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <commctrl.h>
#include <richedit.h>
#include <shellapi.h>
#include <commdlg.h>
#define COBJMACROS
#include <shobjidl.h>

#include <uxtheme.h>
#include <zlib.h>

#include "shared.h"
#include "gui.h"
#include "setcheck.h"
#include "fbcore.h"
#include "libretro/libretro.h"
#include "resource.h"
#include "theme.h"
#include "netplay.h"
#include "toolbar.h"
#include "stb_image.h"
#include "safecopy.h"

/****************************************************************************
 * Tooltips for the dialogs: one tooltip window per dialog, hiding itself
 * after 30 seconds. A tip goes on a control by id, and/or on the plain text
 * label (a static with that text) next to it.
 ****************************************************************************/

#define TipDef GuiTip
#define dlg_add_tips gui_dialog_tips

static void dlg_add_tip(HWND tt, HWND dlg, HWND ctl, const char *text)
{
  TOOLINFOA ti;

  if (!ctl || !text) return;
  memset(&ti, 0, sizeof(ti));
  ti.cbSize = sizeof(ti);
  ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
  ti.hwnd = dlg;
  ti.uId = (UINT_PTR)ctl;
  ti.lpszText = (LPSTR)text;
  SendMessageA(tt, TTM_ADDTOOLA, 0, (LPARAM)&ti);
}

void gui_dialog_tips(HWND dlg, const GuiTip *defs, int n)
{
  HWND tt = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                            0, 0, 0, 0, dlg, NULL, GetModuleHandle(NULL), NULL);
  int i;

  if (!tt) return;
  SendMessage(tt, TTM_SETMAXTIPWIDTH, 0, TBS(320));
  SendMessage(tt, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
  SendMessage(tt, TTM_SETDELAYTIME, TTDT_INITIAL, 400);
  SendMessage(tt, WM_SETFONT, SendMessage(dlg, WM_GETFONT, 0, 0), FALSE);

  for (i = 0; i < n; i++)
  {
    if (defs[i].id) dlg_add_tip(tt, dlg, GetDlgItem(dlg, defs[i].id), defs[i].tip);
    if (defs[i].label)
    {
      HWND c;
      for (c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
      {
        char cls[16], txt[96];
        GetClassNameA(c, cls, sizeof(cls));
        if (lstrcmpiA(cls, "Static") != 0) continue;
        GetWindowTextA(c, txt, sizeof(txt));
        { char *a, *o; for (a = o = txt; *a; a++) if (*a != '&') *o++ = *a; *o = 0; }       /* ("&Name:" is "Name:" here) */
        if (lstrcmpA(txt, defs[i].label) != 0) continue;
        SetWindowLongPtr(c, GWL_STYLE, GetWindowLongPtr(c, GWL_STYLE) | SS_NOTIFY);   /* so it gets the mouse */
        dlg_add_tip(tt, dlg, c, defs[i].tip);
      }
    }
  }
}

/****************************************************************************
 * Input configuration
 *
 * Assigning works by listening rather than by asking the user to pick from a
 * list: choose a button, press what you want it to be. The same listening
 * pass covers the keyboard and the gamepad, so there is no separate mode to
 * switch into for controllers.
 ****************************************************************************/

/* Listening state machine */
enum { LISTEN_OFF = 0, LISTEN_WAIT_RELEASE, LISTEN_ACTIVE };

static struct
{
  int       player;     /* the tab showing */
  int       sel;        /* the mapping being assigned */
  int       test;       /* Test Keys is ticked: the keyboard only lights spots, it does not operate the window */
  unsigned  live;       /* bit per pad button: its key or gamepad button is held right now */
  HBITMAP   picture;    /* the controller, scaled to pic */
  HBITMAP   glow;       /* a soft white glow round its outline (shown in the dark themes), made from the picture; glow_m: how far it reaches */
  int       glow_m;
  HFONT     font;       /* the dialog font, 21% larger */
  RECT      pic;        /* where it is drawn, in dialog client coordinates */
  int       layout;     /* which picture is shown: 0 the plain one, 4 a four-button board (Neo Geo), 6 a six-button board (Capcom, Sega) */
  struct { RECT rc; UINT fmt; char text[32]; } label[16];   /* the names beside the buttons: painted, not controls, so they never cover the picture */
  int       labels;
  struct { t_pad_map map; uint8 padtype; int deadzone; } other[GUI_PLAYERS];   /* each player's working copy while its tab is not showing */
  t_pad_map map;        /* working copy of the showing player, committed on Save */
  uint8     padtype;
  int       deadzone;   /* working copy, 0-100% */
  int       listen;
  int       listen_target;  /* which row listening is for, fixed at start */
  int       listen_slot;    /* 0: the first key / pad button of the row, 1: the second one (Set Second Key or Button) */
  int       next_slot;      /* the slot the next input_set_listening(on) is for (a click gives 0, Shift+click and Set Second Key or Button 1) */
  DWORD     listen_deadline;  /* GetTickCount() value; listening cancels itself past this */
  char      notice[300];        /* what the last assignment displaced or collides with, shown as the hint */
  int       listen_shown_secs;  /* countdown value the hint currently shows, -1 forces a redraw */
  int       shown_dev;      /* the device the list shows: -1 also while the saved pad is not connected */
  int       dev_shadow;     /* the saved device is not in the list: the list shows Keyboard Only, the saved one is kept until another is picked */
  int       auto_advance;   /* set by Auto Assign only; Assign/double-click leave it off */
  HWND      dlg;
  int       ports;          /* the Extras tab is showing */
  int       port_open[2];   /* the port devices when the window opened: Cancel puts them back, they apply at once */
} inp;

/* Shared by every dialog with a slider-plus-percentage-readout control
   (Volume and Latency, and this one) -- sets the slider's range and
   starting position and writes the matching text into its paired readout,
   all in one call instead of five repeated at every call site. */
static void audio_set_slider(HWND dlg, int id, int text_id, int lo, int hi,
                             int value, const char *suffix)
{
  HWND bar = GetDlgItem(dlg, id);
  char buf[32];

  SendMessage(bar, TBM_SETRANGE, TRUE, MAKELPARAM(lo, hi));
  {
    /* About eight ticks, spaced so that the last one is the end of the range (a step that does not divide it leaves two ticks side by side there). */
    int step = (hi - lo) / 8;
    if (step < 1) step = 1;
    while (step > 1 && (hi - lo) % step) step--;
    if (lo <= 100 && hi >= 100 && step > 0 && (100 - lo) % step)       /* 100% is the value most levels are at: it gets a tick of its own (the knob sits on it) */
    {
      int a = hi - lo, b = 100 - lo, g;

      while (b) { int t = a % b; a = b; b = t; }
      g = a;
      while (g > (hi - lo) / 6 && g % 2 == 0) g /= 2;
      if (g >= 5) step = g;
    }
    SendMessage(bar, TBM_SETTICFREQ, (WPARAM)step, 0);
  }
  SendMessage(bar, TBM_SETPOS, TRUE, (LPARAM)value);

  wsprintfA(buf, "%d%s", value, suffix);
  SetDlgItemTextA(dlg, text_id, buf);
}

static int input_list_count(void)
{
  return PAD_KEYS;
}

static const char *input_list_entry_name(int sel)
{
  return input_button_label(sel);
}

/* The Large interface draws this window 21% bigger than the other dialogs; the normal UI draws it at the dialogs' own size. */
#define IS(v) (gui.large_ui ? TBS(v) * 121 / 100 : DPIS(v))     /* larger UI keeps the old size; the normal one is smaller */

/* The credits, as the About window and the first page of the User Guide show them. */
#define CREDITS_TEXT "2026 - FinalBurn Neo EX by Hazem Abdelghani, the front end based on Genesis Plus EX\r\n" \
                     "FinalBurn Neo by the FBNeo team, from FinalBurn Alpha by Dave, FinalBurn by Dave and many others\r\n"

#define INPUT_HINT_BASE ""     /* (the explanation is in the tooltips; this line shows messages: profiles, assigning keys, test mode) */
#define INPUT_HINT_TEST "Test mode: press any key or pad button and its spot lights. Keys do nothing else here. Click Test Keys again to leave."
#define INPUT_HINT_IDLE (inp.test ? INPUT_HINT_TEST : INPUT_HINT_BASE)

/* The names of the buttons under the controller picture: the game's own while it runs (the core names them when it starts), or the usual ones of the
   hardware of the game picked in the list. Button 1 to 6, then Start and Coin. */
static const struct { int pad; unsigned lib; } input_name_map[10] =
{
  { PAD_A, RETRO_DEVICE_ID_JOYPAD_B }, { PAD_B, RETRO_DEVICE_ID_JOYPAD_A }, { PAD_X, RETRO_DEVICE_ID_JOYPAD_Y }, { PAD_Y, RETRO_DEVICE_ID_JOYPAD_X },
  { PAD_C, RETRO_DEVICE_ID_JOYPAD_R }, { PAD_Z, RETRO_DEVICE_ID_JOYPAD_L }, { PAD_G, RETRO_DEVICE_ID_JOYPAD_R2 }, { PAD_H, RETRO_DEVICE_ID_JOYPAD_L2 },       /* B1 to B8 */
  { PAD_START, RETRO_DEVICE_ID_JOYPAD_START }, { PAD_MODE, RETRO_DEVICE_ID_JOYPAD_SELECT }
};

static void input_redraw_picture(HWND dlg);
static void input_place_face(HWND dlg);
static HBITMAP input_make_picture(int dw, int dh, int layout);
static void input_set_picture(int dw, int dh, int layout);

/* How many fire buttons the board has, for the colors of the picture: from the buttons the running game names (B5 or B6 named: six; else
   any of B1 to B4: four), or, with no game running, from the hardware of the game picked in the list. 0: not known. */
static int input_layout(void)
{
  if (gui.pad_layout == 1) return 0;                 /* chosen under the picture: the standard one, four buttons or six */
  if (gui.pad_layout == 2) return 4;
  if (gui.pad_layout == 3) return 6;
  if (gui.pad_layout == 4) return 7;
  if (gui.pad_layout == 5) return 8;
  static const char *const capcom[] = { "CPS" };
  static const char *const sega[] = { "Genesis", "Mega Drive", "Megadrive" };         /* (the pad of the Mega Drive only: the Sega arcade boards are on the standard picture, as every other board) */
  char path[GUI_PATH_LEN], hw[80];
  int k;

  /* Only while a game runs: the hardware first (the names a game gives its buttons cannot tell it: a Neo Geo game also names B5 to B8
     "Buttons AB", "Buttons CD" and so on). Without a running game the picture is the standard one, whatever is picked in the list. */
  if (!emu_running) return 0;
  if (fb_core_is_flycast()) return 8;               /* an Atomiswave game: its own picture, with the five buttons A B C D E */
  lstrcpynA(path, emu_rom_path(), sizeof(path));
  browser_hardware_for_path(path, hw, sizeof(hw));
  if (hw[0])
  {
    if (strstr(hw, "Neo Geo") || strstr(hw, "NeoGeo")) return 4;
    for (k = 0; k < (int)(sizeof(capcom) / sizeof(capcom[0])); k++) if (strstr(hw, capcom[k])) return 6;
    for (k = 0; k < (int)(sizeof(sega) / sizeof(sega[0])); k++) if (strstr(hw, sega[k])) return 7;
  }
  if (emu_running)                                  /* a board not in the lists: from the buttons the game names (B5 or B6 named alone, not as a combination of the others: six; else four) */
  {
    int any4 = 0, any6 = 0;

    for (k = 0; k < 8; k++)
    {
      const char *n = fb_button_name((unsigned)(inp.player < FB_MAX_PLAYERS ? inp.player : 0), input_name_map[k].lib);

      if (!n || !n[0]) continue;
      if (k == 4 || k == 5) { if (strncmp(n, "Buttons ", 8) != 0) any6 = 1; }
      else if (k < 4) any4 = 1;
    }
    return any6 ? 6 : any4 ? 4 : 0;
  }
  return 0;
}

/* The picture of the pad follows the board (or the choice made under it): the colors of its buttons. */
/* A note under the Layout drop-down: the controls the running game asks for besides the buttons, and where they are set. */
static void input_update_note(HWND dlg)
{
  unsigned f;
  int p = inp.player < FB_MAX_PLAYERS ? inp.player : 0;
  char text[260] = "";

  if (!GetDlgItem(dlg, IDC_INPUT_NOTE)) return;
  f = emu_running ? fb_port_devices((unsigned)p) : 0;
  if (f & FB_DESC_GUN)
    wsprintfA(text, "Light gun game: set Player %d Device to Light Gun (Controls > Extras).", p + 1);
  else if (f & (FB_DESC_TRACKBALL | FB_DESC_MOUSE))
    wsprintfA(text, "Trackball or mouse game: set Player %d Device to Mouse / Trackball (Controls > Extras).", p + 1);
  else if (f & FB_DESC_SPINNER)
    wsprintfA(text, "Spinner or dial game: try Player %d Device = Mouse / Trackball (Controls > Extras).", p + 1);
  else if ((f & (FB_DESC_WHEEL | FB_DESC_ANALOG)) && !gui.analog_sticks)          /* (nothing to say when Left Stick is Analog is on already) */
    FBN_CPY(text, "Analog controls: turn on Left Stick is Analog (Settings > Input).");
  {
    char old[260];
    GetDlgItemTextA(dlg, IDC_INPUT_NOTE, old, sizeof(old));
    if (lstrcmpA(old, text) != 0) SetDlgItemTextA(dlg, IDC_INPUT_NOTE, text);
  }
}

static void input_update_names(HWND dlg)
{
  input_update_note(dlg);
  {                                                      /* SOCD is a setting of the FinalBurn Neo core: grayed for an Atomiswave game */
    int on = !(emu_running && fb_core_is_flycast());

    if (IsWindowEnabled(GetDlgItem(dlg, IDC_INPUT_SOCD)) != on)
    {
      EnableWindow(GetDlgItem(dlg, IDC_INPUT_SOCD), on);
      EnableWindow(GetDlgItem(dlg, IDC_INPUT_SOCDLABEL), on);
    }
  }
  {
    int lay = input_layout();

    if (lay != inp.layout && inp.picture)                    /* another kind of board: the buttons of the picture change color */
    {
      input_set_picture(inp.pic.right - inp.pic.left, inp.pic.bottom - inp.pic.top, lay);
      input_place_face(dlg);                               /* (the buttons of the frame follow the picture) */
      input_redraw_picture(dlg);
    }
  }
}

/* Each mapping is a button on the controller picture's sides, with its name
   written beside it; the button shows what it is set to. */
static void input_fill_list(HWND dlg)
{
  int i, count = input_list_count();

  for (i = 0; i < count; i++)
  {
    char line[160];
    int key, dev;
    padmask_t button;

    key = inp.map.key[i]; button = inp.map.button[i]; dev = inp.shown_dev;

    if (inp.listen != LISTEN_OFF && i == inp.listen_target)
    {
      {
        int ms = (int)(inp.listen_deadline - GetTickCount());
        wsprintfA(line, "[Waiting %ds]", ms > 0 ? (ms + 999) / 1000 : 0);
      }
    }
    else
      /* Only what the chosen device uses: the key for "Keyboard Only", the pad button for a gamepad. */
      {
        int key2 = inp.map.key2[i];
        padmask_t button2 = inp.map.button2[i];

        FBN_CPY(line, dev < 0 ? input_key_name(key) : input_pad_button_name(dev, button));
        if (dev < 0 ? key2 != 0 : button2 != 0)           /* a second key or button: "W / Up" */
        {
          FBN_CAT(line, " / ");
          FBN_CAT(line, dev < 0 ? input_key_name(key2) : input_pad_button_name(dev, button2));
        }
      }

    /* On an XInput pad the left stick is folded into the D-pad: a direction on the D-pad is both. */
    if (dev >= 0 && dev < GUI_INPUT_XPAD_COUNT && i >= PAD_UP && i <= PAD_RIGHT &&
        !(inp.listen != LISTEN_OFF && i == inp.listen_target) && button == PADBIT(i) && !inp.map.button2[i])
    {
      static const char *const dir[4] = { "Up", "Down", "Left", "Right" };
      wsprintfA(line, "D-Pad %s / LS %s", dir[i], dir[i]);
    }
    SetDlgItemTextA(dlg, IDC_INPUT_LABEL_BASE + i, line);
    if (((0x33F0u >> i) & 1u))
      CheckDlgButton(dlg, IDC_INPUT_TURBO_BASE + i, (inp.map.turbo & (1u << i)) ? BST_CHECKED : BST_UNCHECKED);
  }
  input_update_names(dlg);
}

/* Where each button sits on the picture, in thousandths of its width/height. */
static const short input_hotspot[PAD_KEYS][2] =
{
  { 188, 326 }, { 188, 674 }, { 98, 500 }, { 277, 500 },   /* Up Down Left Right: the middle of the four arrows round the stick (make_padpic.py: arrows 50 px from the stick center at 138,123) */
  { 582, 611 }, { 686, 611 }, { 789, 611 },                 /* B1 B2 B5 */
  { 532, 389 }, { 636, 389 }, { 739, 389 },                 /* B3 B4 B6 */
  { 429, 181 }, { 332, 181 },                               /* Start, Mode (the Coin button) */
  { 893, 611 }, { 843, 389 }                                /* G H (Button 7 and 8) -- from tools/make_padpic.py, on the 560 x 288 picture */
};

/* Which button sits in which of the eight round spots of the picture (the top row from the left, then the bottom row). The Standard picture has B4 B5 B6 B8 over
   B1 B2 B3 B7, the Neo Geo one AB CD ABC BCD over A B C D; the other pictures keep the core's own columns (B3 B4 B6 B8 over B1 B2 B5 B7). The spots of the
   picture, the rings on them and the cells of the Buttons frame all follow this. */
static const int input_face_core[8] = { PAD_X, PAD_Y, PAD_Z, PAD_H, PAD_A, PAD_B, PAD_C, PAD_G };
static const int input_face_std[8]  = { PAD_Y, PAD_C, PAD_Z, PAD_H, PAD_A, PAD_B, PAD_X, PAD_G };
static const int input_face_neo[8]  = { PAD_C, PAD_Z, PAD_G, PAD_H, PAD_A, PAD_B, PAD_X, PAD_Y };
static const int input_face_aw[8]   = { PAD_A, PAD_X, PAD_C, PAD_H, PAD_B, PAD_Y, PAD_Z, PAD_G };   /* Atomiswave: A C E over B D (the spots of the last three are empty) */

static const int *input_face_ids(void)
{
  return inp.layout == 0 ? input_face_std : inp.layout == 4 ? input_face_neo : inp.layout == 8 ? input_face_aw : input_face_core;
}

/* Where a button is on the picture, in thousandths of its width (axis 0) and height (axis 1). */
static int input_hot(int pad, int axis)
{
  static const short slot_x[8] = { 532, 636, 739, 843, 582, 686, 789, 893 };
  const int *ids = input_face_ids();
  int s;

  for (s = 0; s < 8; s++)
    if (ids[s] == pad) return axis ? (s < 4 ? 389 : 611) : (inp.layout == 8 && s >= 4 ? slot_x[s - 4] : slot_x[s]);       /* (the Atomiswave picture has B under A and D under C) */
  return input_hotspot[pad][axis];
}

static RECT input_pic_rc(void)
{
  return inp.pic;
}

static void input_redraw_picture(HWND dlg)
{
  RECT rc = input_pic_rc();
  InflateRect(&rc, IS(14), IS(14));
  OffsetRect(&rc, -gui_scroll_x(dlg), -gui_scroll_y(dlg));      /* (the window may be scrolled: the picture is where the controls are) */
  InvalidateRect(dlg, &rc, FALSE);      /* no erase: the paint fills its own background, which avoids flicker */
}

/* The controller, scaled once to the size it is shown at. It is stored
   compressed and premultiplied (pad_standard.bin), so it blends onto either theme. */
static HBITMAP input_make_picture(int dw, int dh, int layout)      /* layout: 0 the plain one, 4 four buttons (Neo Geo), 6 six buttons (Capcom), 7 six buttons (Sega)*/
{
  HRSRC res = FindResourceA(NULL, MAKEINTRESOURCEA(layout == 4 ? IDR_PADIMG_NEOGEO : layout == 6 ? IDR_PADIMG_CAPCOM : layout == 7 ? IDR_PADIMG_SEGA : layout == 8 ? IDR_PADIMG_ATOMISWAVE : IDR_PADIMG_STANDARD), (LPCSTR)RT_RCDATA);
  const unsigned char *src;
  unsigned char *raw, *dst;
  BITMAPINFO bi;
  HBITMAP bmp = NULL;
  int sw, sh, x, y;
  uLongf rawlen;

  if (!res) return NULL;
  src = (const unsigned char *)LockResource(LoadResource(NULL, res));
  if (!src) return NULL;
  sw = ((const int *)src)[0];
  sh = ((const int *)src)[1];
  rawlen = (uLongf)sw * sh * 4;
  raw = (unsigned char *)malloc(rawlen);
  if (!raw) return NULL;
  if (uncompress(raw, &rawlen, src + 8, SizeofResource(NULL, res) - 8) != Z_OK) { free(raw); return NULL; }

  ZeroMemory(&bi, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = dw;
  bi.bmiHeader.biHeight = -dh;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&dst, NULL, 0);
  if (bmp)
  {
    /* The picture is kept at three times its design size and brought down by the exact area each new pixel covers (a pixel at the edge of
       several old ones takes a share of each): smooth at any size, where a plain box of whole pixels was blurry (small) or stepped (large). */
    double ky = (double)sh / dh, kx = (double)sw / dw;

    for (y = 0; y < dh; y++)
    {
      double y0 = y * ky, y1 = (y + 1) * ky;
      int iy0 = (int)y0, iy1 = (int)y1 + ((double)(int)y1 < y1 ? 1 : 0);
      if (iy1 > sh) iy1 = sh;
      for (x = 0; x < dw; x++)
      {
        double x0 = x * kx, x1 = (x + 1) * kx, c[4] = { 0, 0, 0, 0 }, wsum = 0;
        int ix0 = (int)x0, ix1 = (int)x1 + ((double)(int)x1 < x1 ? 1 : 0), sx, sy, k;
        if (ix1 > sw) ix1 = sw;
        for (sy = iy0; sy < iy1; sy++)
        {
          double wy = (sy + 1 < y1 ? sy + 1 : y1) - (sy > y0 ? sy : y0);
          for (sx = ix0; sx < ix1; sx++)
          {
            double wx = (sx + 1 < x1 ? sx + 1 : x1) - (sx > x0 ? sx : x0), w = wx * wy;
            const unsigned char *p = raw + ((size_t)sy * sw + sx) * 4;
            c[0] += p[0] * w; c[1] += p[1] * w; c[2] += p[2] * w; c[3] += p[3] * w;
            wsum += w;
          }
        }
        for (k = 0; k < 4; k++) dst[((size_t)y * dw + x) * 4 + k] = (unsigned char)(wsum > 0 ? c[k] / wsum + 0.5 : 0);
      }
    }
  }
  free(raw);
  return bmp;
}

/* A soft white glow round the picture, for the dark themes: the picture's own outline (its alpha) widened by a blur, as premultiplied white, dw + 2 m by dh + 2 m. */
static HBITMAP input_make_glow(HBITMAP pic, int dw, int dh, int m)
{
  BITMAP bm;
  BITMAPINFO bi;
  HBITMAP bmp;
  unsigned char *dst;
  float *a, *t;
  int gw = dw + 2 * m, gh = dh + 2 * m, x, y, pass, r = m / 3 < 2 ? 2 : m / 3;
  const unsigned char *src;

  if (!pic || GetObjectA(pic, sizeof(bm), &bm) != sizeof(bm) || !bm.bmBits) return NULL;
  src = (const unsigned char *)bm.bmBits;
  a = (float *)calloc((size_t)gw * gh, sizeof(float));
  t = (float *)calloc((size_t)gw * gh, sizeof(float));
  if (!a || !t) { free(a); free(t); return NULL; }
  for (y = 0; y < dh; y++) for (x = 0; x < dw; x++) a[(size_t)(y + m) * gw + x + m] = src[((size_t)y * dw + x) * 4 + 3] / 255.0f;
  for (pass = 0; pass < 3; pass++)                      /* three box blurs make a soft, round fall-off */
  {
    for (y = 0; y < gh; y++)
    {
      float run = 0;
      for (x = -r; x <= r; x++) if (x >= 0 && x < gw) run += a[(size_t)y * gw + x];
      for (x = 0; x < gw; x++)
      {
        t[(size_t)y * gw + x] = run / (2 * r + 1);
        if (x + r + 1 < gw) run += a[(size_t)y * gw + x + r + 1];
        if (x - r >= 0) run -= a[(size_t)y * gw + x - r];
      }
    }
    for (x = 0; x < gw; x++)
    {
      float run = 0;
      for (y = -r; y <= r; y++) if (y >= 0 && y < gh) run += t[(size_t)y * gw + x];
      for (y = 0; y < gh; y++)
      {
        a[(size_t)y * gw + x] = run / (2 * r + 1);
        if (y + r + 1 < gh) run += t[(size_t)(y + r + 1) * gw + x];
        if (y - r >= 0) run -= t[(size_t)(y - r) * gw + x];
      }
    }
  }
  ZeroMemory(&bi, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = gw;
  bi.bmiHeader.biHeight = -gh;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&dst, NULL, 0);
  if (bmp)
    for (y = 0; y < gh; y++)
      for (x = 0; x < gw; x++)
      {
        float v = a[(size_t)y * gw + x] * 1.6f;          /* (the blur thins the edge: raised so the glow is seen) */
        unsigned char g = (unsigned char)((v > 1.0f ? 1.0f : v) * 150.0f);       /* at most 150 of 255: a glow, not a sheet */
        unsigned char *o = dst + ((size_t)y * gw + x) * 4;
        o[0] = o[1] = o[2] = o[3] = g;                   /* premultiplied white */
      }
  free(a); free(t);
  return bmp;
}

/* Makes the picture of the chosen kind of board and, for the dark themes, its glow. */
/* The cells of the Buttons frame (a name, the button of the key or pad button, the Turbo box) go to the spot of their button, with the names of the picture:
   the Neo Geo one calls the buttons A B C D AB CD ABC BCD, the Capcom one LP MP HP 3P over LK MK HK 3K, the Sega one X Y Z over A B C, the Standard one B1 to B8. */
static RECT pad_frame[3];                  /* the pad tabs' frames */
static struct { int ready, rx, by0, fpitch, fbw, bh, lab[PAD_KEYS]; } facegrid;

static void input_place_face(HWND dlg)
{
  static const char *const neo_name[PAD_KEYS] = { "", "", "", "", "A", "B", "AB", "C", "D", "CD", "", "", "ABC", "BCD" };      /* (by button: B1 B2 B5 B3 B4 B6 ... B7 B8) */
  static const char *const cap_name[PAD_KEYS] = { "", "", "", "", "LK", "MK", "HK", "LP", "MP", "HP", "", "", "3K", "3P" };      /* (the Capcom picture: punches on the top row, kicks under them) */
  static const char *const seg_name[PAD_KEYS] = { "", "", "", "", "A", "B", "C", "X", "Y", "Z", "", "", "L", "R" };
  static const char *const aw_name[PAD_KEYS]  = { "", "", "", "", "A", "B", "E", "C", "D", "", "", "", "", "" };      /* (the Atomiswave board: A B C D E, E being the core's R: B5) */
  const int *ids = input_face_ids();
  int s, sx = dlg ? gui_scroll_x(dlg) : 0, sy = dlg ? gui_scroll_y(dlg) : 0;

  if (!facegrid.ready || !dlg) return;
  for (s = 0; s < 8; s++)
  {
    int id = ids[s], x = facegrid.rx + IS(12) + (s & 3) * facegrid.fpitch, by = facegrid.by0 + (s >> 2) * IS(62);
    int li = facegrid.lab[id];

    if (li >= 0 && li < inp.labels)
    {
      SetRect(&inp.label[li].rc, x + IS(22) - (facegrid.fpitch - IS(24) - facegrid.fbw) - IS(22), by + (facegrid.bh - IS(16)) / 2, x + IS(22), by + (facegrid.bh - IS(16)) / 2 + IS(16));         /* (all the room between the button before and this one) */
      {
        const char *const *names = inp.layout == 4 ? neo_name : inp.layout == 6 ? cap_name : inp.layout == 7 ? seg_name : inp.layout == 8 ? aw_name : NULL;

        const char *nm = names && names[id][0] ? names[id] : input_button_label(id);

        if (inp.layout == 8 && (id == PAD_Z || id == PAD_G || id == PAD_H)) inp.label[li].text[0] = '\0';          /* (no button of the board there: no name either) */
        else gui_snprintf(inp.label[li].text, (int)sizeof(inp.label[li].text), "%s:", nm);          /* (a translation can be longer than the room: it is cut, not run over) */
      }
    }
    if (inp.ports == 0)                    /* (on the Extras tab these controls are hidden whatever the layout is: the tab puts them back as they were) */
    {
      int hide = inp.layout == 8 && (id == PAD_Z || id == PAD_G || id == PAD_H);      /* (the Atomiswave board has no button there) */

      if (hide || IsWindowVisible(dlg))
      {
        ShowWindow(GetDlgItem(dlg, IDC_INPUT_LABEL_BASE + id), hide ? SW_HIDE : SW_SHOWNA);
        ShowWindow(GetDlgItem(dlg, IDC_INPUT_TURBO_BASE + id), hide ? SW_HIDE : SW_SHOWNA);
      }
    }
    SetWindowPos(GetDlgItem(dlg, IDC_INPUT_LABEL_BASE + id), NULL, x + IS(24) - sx, by - sy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);           /* (the window may be scrolled: the controls are where the scroll bars put them) */
    SetWindowPos(GetDlgItem(dlg, IDC_INPUT_TURBO_BASE + id), NULL, x + IS(24) + (facegrid.fbw - IS(66)) / 2 - sx, by + facegrid.bh + IS(4) - sy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  InvalidateRect(dlg, NULL, TRUE);
}

static void input_set_picture(int dw, int dh, int layout)
{
  if (inp.picture) DeleteObject(inp.picture);
  if (inp.glow) DeleteObject(inp.glow);
  inp.picture = input_make_picture(dw, dh, layout);
  inp.glow_m = IS(9);
  inp.glow = input_make_glow(inp.picture, dw, dh, inp.glow_m);
  inp.layout = layout;
}

/* The Combos tab's frames, in the dialog's coordinates (set by cb_build, drawn by input_paint). */
static RECT cb_frame[2];
static const char *const cb_frame_title[2] = { "Combos", "Player Devices" };
static const char *const pad_frame_title[3] = { "Joystick", "System", "Buttons" };
static RECT hint_rc[2];                    /* where the message line sits: [0] on the pad tabs, [1] on the Extras tab */

/* The ring pictures: pac_gif.gif (an animation, shown on the button being assigned) and pac_png.png (a button
   held down), decoded from the program once and scaled to the ring's height; kept until the size changes. */
#define RING_MAXFRAMES 16
static HBITMAP ring_bmp[RING_MAXFRAMES + 1];       /* [0] the dot ring, [1..] the animation's frames */
static int ring_bw[RING_MAXFRAMES + 1], ring_for;
static unsigned char *ring_gif;                    /* all frames of the animation, RGBA */
static int ring_gw, ring_gh, ring_gz, ring_delay[RING_MAXFRAMES];

static const unsigned char *ring_res(int id, int *len)
{
  HRSRC res = FindResourceA(NULL, MAKEINTRESOURCEA(id), (LPCSTR)RT_RCDATA);
  const unsigned char *src;
  if (!res) return NULL;
  src = (const unsigned char *)LockResource(LoadResource(NULL, res));
  *len = (int)SizeofResource(NULL, res);
  return src;
}

static void ring_load_gif(void)
{
  int len, *delays = NULL, ch, i;
  const unsigned char *src;

  if (ring_gif || ring_gz < 0) return;
  ring_gz = -1;                                    /* tried: not again if it fails */
  src = ring_res(IDR_RINGBLINK, &len);
  if (!src) return;
  ring_gif = stbi_load_gif_from_memory(src, len, &delays, &ring_gw, &ring_gh, &ring_gz, &ch, 4);
  if (!ring_gif) { ring_gz = -1; return; }
  if (ring_gz > RING_MAXFRAMES) ring_gz = RING_MAXFRAMES;
  /* The picture's frames cover only part of it; the rest comes out solid black (the left and top bars). Black in every
     frame is not part of the ring, so it is made clear. */
  {
    size_t px, n = (size_t)ring_gw * ring_gh;
    for (px = 0; px < n; px++)
    {
      int f, black = 1;
      for (f = 0; f < ring_gz && black; f++)
      {
        const unsigned char *q = ring_gif + (n * f + px) * 4;
        if (q[0] || q[1] || q[2] || q[3] != 255) black = 0;
      }
      if (black) for (f = 0; f < ring_gz; f++) ring_gif[(n * f + px) * 4 + 3] = 0;
    }
  }
  for (i = 0; i < ring_gz; i++)
    ring_delay[i] = delays && delays[i] >= 20 ? delays[i] : 120;      /* (stb_image already gives milliseconds; a frame with no time set, or less than 0.02 s, lasts 0.12 s: a browser would use 0.1) */
  if (delays) stbi_image_free(delays);
}

/* One picture (img: sw x sh RGBA, straight alpha) scaled with a box filter to dh high, premultiplied BGRA. */
HBITMAP gui_scale_rgba(const unsigned char *img, int sw, int sh, int dh, int *pw)
{
  BITMAPINFO bi;
  HBITMAP bmp;
  unsigned char *dst;
  int dw = (int)(((long long)dh * sw + sh / 2) / sh), x, y;

  if (dw < 1) dw = 1;
  ZeroMemory(&bi, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = dw;
  bi.bmiHeader.biHeight = -dh;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&dst, NULL, 0);
  if (!bmp) return NULL;
  for (y = 0; y < dh; y++)
  {
    int y0 = y * sh / dh, y1 = ((y + 1) * sh + dh - 1) / dh;
    if (y1 <= y0) y1 = y0 + 1;
    if (y1 > sh) y1 = sh;
    for (x = 0; x < dw; x++)
    {
      int x0 = x * sw / dw, x1 = ((x + 1) * sw + dw - 1) / dw;
      int sx, sy, n = 0, c[4] = { 0, 0, 0, 0 };
      unsigned char *o = dst + ((size_t)y * dw + x) * 4;
      if (x1 <= x0) x1 = x0 + 1;
      if (x1 > sw) x1 = sw;
      for (sy = y0; sy < y1; sy++)
        for (sx = x0; sx < x1; sx++)
        {
          const unsigned char *p = img + ((size_t)sy * sw + sx) * 4;
          c[0] += p[2] * p[3]; c[1] += p[1] * p[3]; c[2] += p[0] * p[3]; c[3] += p[3];
          n++;
        }
      o[0] = (unsigned char)(c[0] / (255 * n));
      o[1] = (unsigned char)(c[1] / (255 * n));
      o[2] = (unsigned char)(c[2] / (255 * n));
      o[3] = (unsigned char)(c[3] / n);
    }
  }
  *pw = dw;
  return bmp;
}

/* k: 0 = the plain ring, 1.. = a frame of the animation. */
static void ring_draw(HDC dc, int k, int cx, int cy, int h)
{
  BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
  HDC mem;
  HGDIOBJ old;

  if (ring_for != h)
  {
    int j;
    for (j = 0; j <= RING_MAXFRAMES; j++) { if (ring_bmp[j]) DeleteObject(ring_bmp[j]); ring_bmp[j] = NULL; }
    ring_for = h;
  }
  if (!ring_bmp[k])
  {
    if (k == 0)
    {
      int len, sw, sh, ch;
      const unsigned char *src = ring_res(IDR_RING, &len);
      unsigned char *img = src ? stbi_load_from_memory(src, len, &sw, &sh, &ch, 4) : NULL;
      if (img) { ring_bmp[0] = gui_scale_rgba(img, sw, sh, h, &ring_bw[0]); stbi_image_free(img); }
    }
    else
    {
      ring_load_gif();
      if (ring_gif && k <= ring_gz)
        ring_bmp[k] = gui_scale_rgba(ring_gif + (size_t)(k - 1) * ring_gw * ring_gh * 4, ring_gw, ring_gh, h, &ring_bw[k]);
    }
  }
  if (!ring_bmp[k]) return;
  mem = CreateCompatibleDC(dc);
  old = SelectObject(mem, ring_bmp[k]);
  AlphaBlend(dc, cx - ring_bw[k] / 2, cy - h / 2, ring_bw[k], h, mem, 0, 0, ring_bw[k], h, bf);
  SelectObject(mem, old);
  DeleteDC(mem);
}

/* Which frame of the animation is showing now (1-based), and how long it has left. */
static int ring_frame(DWORD now, int *left)
{
  int i, total = 0;
  DWORD t;
  ring_load_gif();
  if (!ring_gif || ring_gz < 1) { if (left) *left = 500; return 1; }
  for (i = 0; i < ring_gz; i++) total += ring_delay[i];
  t = now % (DWORD)total;
  for (i = 0; i < ring_gz; i++)
  {
    if (t < (DWORD)ring_delay[i]) { if (left) *left = ring_delay[i] - (int)t; return i + 1; }
    t -= (DWORD)ring_delay[i];
  }
  return 1;
}

static void input_paint(HWND dlg)
{
  PAINTSTRUCT ps;
  HDC pdc = BeginPaint(dlg, &ps), dc = pdc;
  RECT rc = input_pic_rc();
  int bw = ps.rcPaint.right - ps.rcPaint.left, bh = ps.rcPaint.bottom - ps.rcPaint.top;
  HDC bdc = NULL;
  HBITMAP bbmp = NULL;
  HGDIOBJ bold = NULL;

  /* Everything is drawn into a bitmap and put on the window in one go, so the animated ring does not flicker. */
  if (bw > 0 && bh > 0 && (bdc = CreateCompatibleDC(pdc)) != NULL)
  {
    bbmp = CreateCompatibleBitmap(pdc, bw, bh);
    if (bbmp)
    {
      HBRUSH br;
      bold = SelectObject(bdc, bbmp);
      SetViewportOrgEx(bdc, -ps.rcPaint.left, -ps.rcPaint.top, NULL);
      br = (HBRUSH)SendMessage(dlg, WM_CTLCOLORDLG, (WPARAM)bdc, (LPARAM)dlg);
      FillRect(bdc, &ps.rcPaint, br ? br : GetSysColorBrush(COLOR_BTNFACE));
      dc = bdc;
    }
    else { DeleteDC(bdc); bdc = NULL; }
  }

  {
    /* The window may be scrolled (a small screen, the Large interface at a high display scale; scrollfit.c moves the controls): what is drawn
       here goes where the controls are, not where they were laid out. */
    int sx = gui_scroll_x(dlg), sy = gui_scroll_y(dlg);

    if (sx || sy) SetViewportOrgEx(dc, (bdc ? -ps.rcPaint.left : 0) - sx, (bdc ? -ps.rcPaint.top : 0) - sy, NULL);
  }

  if (inp.ports)       /* the Extras tab: titled frames, no picture */
  {
    int k;
    for (k = 0; k < 2; k++) settings_draw_frame(dc, dlg, &cb_frame[k], cb_frame_title[k]);
    goto done;
  }
  {
    int k;
    for (k = 0; k < 3; k++) settings_draw_frame(dc, dlg, &pad_frame[k], pad_frame_title[k]);
  }

  if (inp.glow && theme_is_dark())                  /* the dark themes: a white glow round the picture */
  {
    HDC gmem = CreateCompatibleDC(dc);
    HGDIOBJ gold = SelectObject(gmem, inp.glow);
    BLENDFUNCTION gbf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    int gw = rc.right - rc.left + 2 * inp.glow_m, gh = rc.bottom - rc.top + 2 * inp.glow_m;

    AlphaBlend(dc, rc.left - inp.glow_m, rc.top - inp.glow_m, gw, gh, gmem, 0, 0, gw, gh, gbf);
    SelectObject(gmem, gold);
    DeleteDC(gmem);
  }
  if (inp.picture)
  {
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, inp.picture);
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    AlphaBlend(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
               mem, 0, 0, rc.right - rc.left, rc.bottom - rc.top, bf);
    SelectObject(mem, old);
    DeleteDC(mem);
  }

  /* A running game that has fewer buttons than the picture (many arcade games have one, two or three) dims the buttons it does not name. */
  if (inp.picture && emu_running && inp.layout != 8)        /* (the Atomiswave picture has only the buttons of the board) */
  {
    int k, named = 0, used[8], known = 0;

    for (k = 0; k < 8; k++)
    {
      const char *nm = fb_button_name((unsigned)(inp.player < FB_MAX_PLAYERS ? inp.player : 0), input_name_map[k].lib);
      used[k] = (nm && nm[0]) ? 1 : 0;
      named += used[k];
    }
    for (k = 8; k < 10; k++)                        /* Start and Coin: a game that names them is described by the core, even with no fire button at all (Pac-Man) */
    {
      const char *nm = fb_button_name((unsigned)(inp.player < FB_MAX_PLAYERS ? inp.player : 0), input_name_map[k].lib);
      if (nm && nm[0]) known = 1;
    }
    if ((named > 0 || known) && named < 8)         /* (a core that names nothing at all is not dimmed: nothing is known) */
    {
      int pw = rc.right - rc.left, r = pw * 47 / 1000 + 1, d = r * 2;
      HDC mem = CreateCompatibleDC(dc);
      BITMAPINFO bi;
      void *bits = NULL;
      HBITMAP bmp;
      HGDIOBJ old;
      BLENDFUNCTION dim = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
      int x, y;

      ZeroMemory(&bi, sizeof(bi));
      bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bi.bmiHeader.biWidth = d;
      bi.bmiHeader.biHeight = -d;
      bi.bmiHeader.biPlanes = 1;
      bi.bmiHeader.biBitCount = 32;
      bi.bmiHeader.biCompression = BI_RGB;
      bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
      if (bmp && bits)
      {
        unsigned *px = (unsigned *)bits;
        const int a = 165;                                /* the dark body of the pad, over the button: the same on both themes (the picture is dark in both) */

        for (y = 0; y < d; y++)
          for (x = 0; x < d; x++)
          {
            int dx = 2 * x + 1 - d, dy = 2 * y + 1 - d;   /* (twice the distance from the center, in pixels) */
            int dist2 = dx * dx + dy * dy, lim = d * d;
            int al = dist2 <= lim - 4 * d ? a : dist2 <= lim ? a * (lim - dist2) / (4 * d) : 0;       /* soft edge */

            px[y * d + x] = ((unsigned)al << 24) | ((unsigned)(0x1c * al / 255) << 16) | ((unsigned)(0x1e * al / 255) << 8) | (unsigned)(0x24 * al / 255);
          }
        old = SelectObject(mem, bmp);
        for (k = 0; k < 8; k++)
        {
          int pad = input_name_map[k].pad;
          int cx, cy;

          if (used[k]) continue;
          cx = rc.left + pw * input_hot(pad, 0) / 1000;
          cy = rc.top + (rc.bottom - rc.top) * input_hot(pad, 1) / 1000;
          AlphaBlend(dc, cx - r, cy - r, d, d, mem, 0, 0, d, d, dim);
        }
        SelectObject(mem, old);
      }
      if (bmp) DeleteObject(bmp);
      DeleteDC(mem);
    }
  }

  /* A ring marks the button being assigned (an animation), and a ring with a dot lights for every
     mapped button or key that is held down right now. */
  {
    int i;
    for (i = 0; i < PAD_KEYS; i++)
    {
      int cx = rc.left + (rc.right - rc.left) * input_hot(i, 0) / 1000;
      int cy = rc.top  + (rc.bottom - rc.top) * input_hot(i, 1) / 1000;
      int r = IS(11) > (rc.right - rc.left) / 26 ? IS(11) : (rc.right - rc.left) / 26;      /* a ring that grows with the picture */

      if (inp.listen != LISTEN_OFF && i == inp.listen_target)
        ring_draw(dc, ring_frame(GetTickCount(), NULL), cx, cy, r * 2);      /* the animation plays while it waits */
      else if (inp.live & (1u << i))
        ring_draw(dc, 0, cx, cy, r * 2);
    }
  }

  /* The names beside the buttons, drawn straight on the window over the picture's edge. */
  {
    int i;
    HGDIOBJ of = SelectObject(dc, (HFONT)SendMessage(dlg, WM_GETFONT, 0, 0));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, theme_is_dark() ? THEME_DARK_TEXT : GetSysColor(COLOR_WINDOWTEXT));
    for (i = 0; i < inp.labels; i++)
      DrawTextA(dc, inp.label[i].text, -1, &inp.label[i].rc, inp.label[i].fmt | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, of);
  }

done:
  if (bdc)
  {
    SetViewportOrgEx(bdc, 0, 0, NULL);
    BitBlt(pdc, ps.rcPaint.left, ps.rcPaint.top, bw, bh, bdc, 0, 0, SRCCOPY);
    SelectObject(bdc, bold);
    DeleteObject(bbmp);
    DeleteDC(bdc);
  }
  else SetViewportOrgEx(pdc, 0, 0, NULL);
  EndPaint(dlg, &ps);
}

/* Rebuilds the "Press the key or gamepad button..." hint with however many
   seconds are left before listening times out -- called every tick rather
   than once, but only actually touches the control (SetDlgItemTextA) when
   the displayed number changes, so this isn't repainting 60+ times a
   second for no visible difference. */
static void input_update_listen_hint(HWND dlg)
{
  char hint[160];
  int remaining_ms = (int)(inp.listen_deadline - GetTickCount());
  int secs = (remaining_ms > 0) ? (remaining_ms + 999) / 1000 : 0;

  if (secs == inp.listen_shown_secs) return;
  inp.listen_shown_secs = secs;

  wsprintfA(hint, "Press the key or gamepad button for \"%s\".%s Esc or a right click cancels.",
            input_list_entry_name(inp.listen_target),
            inp.auto_advance ? " Then moves to the next button." : "");
  SetDlgItemTextA(dlg, IDC_INPUT_HINT, hint);
  {
    char label[32];
    wsprintfA(label, "[Waiting %ds]", secs);
    SetDlgItemTextA(dlg, IDC_INPUT_LABEL_BASE + inp.listen_target, label);
  }
}

static void input_set_listening(HWND dlg, int on)
{
  static const int controls[] =
  {
    IDC_INPUT_AUTOASSIGN, IDC_INPUT_DEFAULTS, IDC_INPUT_PADHK, IDC_INPUT_REFRESH, IDC_INPUT_DEVICE, IDOK, IDCANCEL
  };
  int i;

  /* Focus moves onto the hint text before anything is disabled: disabling the
     focused control lets Windows pass focus (and a key press still in
     flight) on to whatever is next, which started a second assignment. */
  if (on) SetFocus(GetDlgItem(dlg, IDC_INPUT_HINT));

  for (i = 0; i < (int)(sizeof(controls) / sizeof(controls[0])); i++)
  {
    HWND ctl = GetDlgItem(dlg, controls[i]);
    EnableWindow(ctl, on ? FALSE : TRUE);
    RedrawWindow(ctl, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
  }
  for (i = 0; i < input_list_count(); i++)
  {
    HWND ctl = GetDlgItem(dlg, IDC_INPUT_LABEL_BASE + i);
    HWND tk = GetDlgItem(dlg, IDC_INPUT_TURBO_BASE + i);       /* the Turbo tick, where there is one */
    if (tk) EnableWindow(tk, on ? FALSE : TRUE);
    EnableWindow(ctl, on ? FALSE : TRUE);
    RedrawWindow(ctl, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
  }

  /* The button that waits is drawn in the color of a selected row (see WM_DRAWITEM), then back to a normal button. */
  for (i = 0; i < input_list_count(); i++)
  {
    HWND b = GetDlgItem(dlg, IDC_INPUT_LABEL_BASE + i);
    LONG_PTR st = b ? GetWindowLongPtr(b, GWL_STYLE) : 0;
    int want = on && i == inp.sel;
    if (!b) continue;
    if (want != ((st & BS_TYPEMASK) == BS_OWNERDRAW))
    {
      SetWindowLongPtr(b, GWL_STYLE, (st & ~(LONG_PTR)BS_TYPEMASK) | (want ? BS_OWNERDRAW : (BS_PUSHBUTTON | BS_MULTILINE)));
      SetWindowPos(b, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
      InvalidateRect(b, NULL, TRUE);
    }
  }

  /* The blue default-button border tracks focus history, not enabled state,
     so it is handed back to the dialog's real default. */
  SendMessage(dlg, DM_SETDEFID, (WPARAM)IDOK, 0);

  if (on)
  {
    inp.listen = LISTEN_WAIT_RELEASE;
    inp.listen_target = inp.sel;
    inp.listen_slot = inp.next_slot; inp.next_slot = 0;
    inp.listen_deadline = GetTickCount() + 6000;
    inp.listen_shown_secs = -1;   /* forces input_update_listen_hint() to draw immediately below */

    input_update_listen_hint(dlg);
    SetTimer(dlg, 1, 15, NULL);
  }
  else
  {
    inp.listen = LISTEN_OFF;
    KillTimer(dlg, 1);
    SetDlgItemTextA(dlg, IDC_INPUT_HINT, INPUT_HINT_IDLE);
  }
  input_fill_list(dlg);
  input_redraw_picture(dlg);
}

/* After a successful assignment, either moves on to the next button and
   re-arms listening automatically (Auto Assign), or just stops there
   (a click on one button) -- inp.auto_advance, set by whichever one
   actually started this listen, decides which. Reuses
   input_set_listening(dlg, 1) as-is when advancing, including its
   "wait for the current key/button to be released first" safety --
   without that, whatever's still physically held from the assignment
   just made could get immediately captured again as the next one. */
/* A key or pad button was just given to pad button sel. Takes it off any other button of this player (and of the
   other player, for keys, or a pad on the same device), and writes down what happened. A key that is also a shortcut,
   or a pad button that is also a gamepad hotkey, is only mentioned. */
/* Appends to the notice without ever running past its end (a key can sit on several buttons). */
static void notice_add(char *n, const char *fmt, ...)
{
  char tmp[200];
  va_list ap;

  va_start(ap, fmt);
  wvsprintfA(tmp, fmt, ap);
  va_end(ap);
  lstrcpynA(n + lstrlenA(n), tmp, (int)sizeof(inp.notice) - lstrlenA(n));
}

static void input_resolve_conflicts(int sel, int is_key, padmask_t value)
{
  char *n = inp.notice;
  int j, o;
  const char *other;

  wsprintfA(n, "%s is now %s %s.", is_key ? input_key_name((int)value) : input_pad_button_name(inp.shown_dev, value), inp.listen_slot ? "also on" : "on", input_list_entry_name(sel));

  /* (each button has two places, the first and the second key or pad button; the one just set is not touched) */
  for (j = 0; j < PAD_KEYS; j++)
  {
    int s;

    for (s = 0; s < 2; s++)
    {
      if (j == sel && s == inp.listen_slot) continue;
      if (is_key ? (s ? inp.map.key2[j] : inp.map.key[j]) == value : (s ? inp.map.button2[j] : inp.map.button[j]) == value)
      {
        if (is_key) { if (s) inp.map.key2[j] = 0; else inp.map.key[j] = 0; } else { if (s) inp.map.button2[j] = 0; else inp.map.button[j] = 0; }
        if (j == sel) notice_add(n, " It was also the other key of this button: removed there.");
        else notice_add(n, " It was on %s: removed there.", input_list_entry_name(j));
      }
    }
  }
  for (o = 0; o < GUI_PLAYERS; o++)
  {
    if (o == inp.player) continue;
    for (j = 0; j < PAD_KEYS && (is_key || inp.other[o].map.device == inp.map.device); j++)
    {
      int s;

      for (s = 0; s < 2; s++)
      {
        t_pad_map *om = &inp.other[o].map;
        if (is_key ? (s ? om->key2[j] : om->key[j]) == value : (s ? om->button2[j] : om->button[j]) == value)
        {
          if (is_key) { if (s) om->key2[j] = 0; else om->key[j] = 0; } else { if (s) om->button2[j] = 0; else om->button[j] = 0; }
          notice_add(n, " It was on Player %d %s: removed there.", o + 1, input_list_entry_name(j));
        }
      }
    }
  }
  if (is_key && (other = hotkey_owner_of_key((int)value)) != NULL)
    notice_add(n, " Note: it is also the shortcut \"%s\" (Input > Hotkeys).", other);
  if (!is_key && inp.map.device >= 0 && inp.map.device < GUI_INPUT_XPAD_COUNT && (other = padhk_owner_of_button(value)) != NULL)
    notice_add(n, " Note: it is also the gamepad hotkey \"%s\" (Controls > Gamepad Hotkeys).", other);
}

/* The order Auto Assign goes through the buttons in: Up Down Left Right, Start, Coin, then the buttons of the layout (B7 and B8 are left out). The Standard picture is
   gone through bottom row, then top row (B1 B2 B3, B4 B5 B6); the Sega and Capcom pictures the same way (A B C then X Y Z; LK MK HK then LP MP HP); the Neo
   Geo one stops after D (A B C D: the four macros above them are left out). -1 ends a list. */
static const int input_auto_core[] = { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_START, PAD_MODE, PAD_A, PAD_B, PAD_X, PAD_Y, PAD_C, PAD_Z, -1 };
static const int input_auto_rows[] = { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_START, PAD_MODE, PAD_A, PAD_B, PAD_C, PAD_X, PAD_Y, PAD_Z, -1 };
static const int input_auto_neo[]  = { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_START, PAD_MODE, PAD_A, PAD_B, PAD_X, PAD_Y, -1 };
static const int input_auto_aw[]   = { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_START, PAD_MODE, PAD_A, PAD_B, PAD_X, PAD_Y, PAD_C, -1 };     /* Atomiswave: A B C D E */

static const int *input_auto_order_now(void)
{
  return (inp.layout == 6 || inp.layout == 7) ? input_auto_rows : inp.layout == 4 ? input_auto_neo : inp.layout == 8 ? input_auto_aw : input_auto_core;
}

static int input_auto_next(int sel)
{
  const int *order = input_auto_order_now();
  int k;

  for (k = 0; order[k] >= 0 && order[k + 1] >= 0; k++) if (order[k] == sel) return order[k + 1];
  return -1;
}

static void input_advance_or_stop(HWND dlg, int sel)
{
  int next = inp.auto_advance ? input_auto_next(sel) : -1;
  if (next >= 0)
  {
    inp.sel = next;
    input_set_listening(dlg, 0);
    input_set_listening(dlg, 1);
  }
  else
  {
    input_set_listening(dlg, 0);
    if (inp.notice[0]) SetDlgItemTextA(dlg, IDC_INPUT_HINT, inp.notice);
  }
}

static void input_clear(HWND dlg, int sel)
{
  if (sel < 0 || sel >= input_list_count()) return;
  inp.map.key[sel] = 0; inp.map.button[sel] = 0;
  inp.map.key2[sel] = 0; inp.map.button2[sel] = 0;
  input_fill_list(dlg);
}

static DWORD wait_cancel_tick;       /* when a right click last ended a wait: its menu (on release) is not shown */

static int input_dev_pass;      /* how many looks for a pad that was just plugged in or out have been made (timer 8) */

static void input_capture_tick(HWND dlg)
{
  int sel = inp.listen_target;
  int vk;
  padmask_t button;

  if (sel < 0 || sel >= input_list_count())
  {
    input_set_listening(dlg, 0);
    return;
  }

  /* GetAsyncKeyState below (both directly for Escape, and inside
     input_capture_key()/input_capture_gamepad()) queries key/button
     state system-wide, with no idea which window is focused -- without
     this check, switching away to a different application entirely
     while a button was mid-assignment would still have whatever's
     typed there captured and assigned here, in the background. */
  if (GetForegroundWindow() != dlg) { input_set_listening(dlg, 0); return; }      /* the window lost focus: the wait ends instead of staying stuck */

  input_update_listen_hint(dlg);

  /* No key or gamepad button in 6 seconds -- most likely nothing was ever
     going to arrive (wrong device selected, a controller that isn't
     actually connected), so this backs out to the same ungreyed state Esc
     gives rather than leaving the dialog stuck waiting indefinitely. */
  if ((int)(GetTickCount() - inp.listen_deadline) >= 0)
  {
    if (inp.listen == LISTEN_WAIT_RELEASE && inp.shown_dev >= 0)
    {
      /* A pad that keeps reporting a button as held (a stuck button, or an axis that rests off center): that button is left out from
         now on, so the others can be assigned, and the wait goes on for one more second. */
      padmask_t held = input_capture_gamepad(inp.shown_dev);
      if (held)
      {
        gui_log("Controls: the pad keeps reporting %s as held: it is left out", input_pad_button_name(inp.shown_dev, held));
        gui_input_capture_ignore_held(inp.shown_dev);
        inp.listen_deadline = GetTickCount() + 6000;
        return;
      }
    }
    input_set_listening(dlg, 0);
    return;
  }

  if (inp.listen == LISTEN_WAIT_RELEASE)
  {
    /* Do not capture the very keypress that opened the prompt. */
    if (!input_any_input_down(inp.shown_dev)) inp.listen = LISTEN_ACTIVE;
    return;
  }

  if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) || (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_LBUTTON : VK_RBUTTON) & 0x8000))      /* Esc or a right click */
  {
    wait_cancel_tick = GetTickCount();
    input_set_listening(dlg, 0);
    return;
  }

  vk = inp.shown_dev < 0 ? input_capture_key() : 0;      /* a key for "Keyboard Only", a pad button for a gamepad */
  if (vk)
  {
    if (inp.listen_slot) inp.map.key2[sel] = vk; else inp.map.key[sel] = vk;
    input_resolve_conflicts(sel, 1, vk);
    input_fill_list(dlg);
    input_advance_or_stop(dlg, sel);
    return;
  }

  button = inp.shown_dev >= 0 ? input_capture_gamepad(inp.shown_dev) : 0;
  if (button)
  {
    if (inp.listen_slot) inp.map.button2[sel] = button; else inp.map.button[sel] = button;
    input_resolve_conflicts(sel, 0, button);
    input_fill_list(dlg);
    input_advance_or_stop(dlg, sel);
  }
}

/* Runs continuously while the dialog is open and idle (a separate, slower
   timer than input_capture_tick()'s -- that one only exists to service an
   active "listening" capture). Lets someone tell two same-named XInput pads
   apart -- "Gamepad 1"/"Gamepad 2" carry no identifying information of their
   own, since which physical pad Windows hands which XInput slot depends on
   connection order, not anything this app controls -- without going through
   a full Assign. Whichever pad is currently selected in the device combo
   just needs a button pressed on it; nothing gets recorded anywhere. */
static void input_update_identify_hint(HWND dlg)
{
  /* The resting hint is all the text needs now: whichever pad is selected
     shows its presses live on the picture (input_update_live). */
  if (inp.listen != LISTEN_OFF) return;
  SetDlgItemTextA(dlg, IDC_INPUT_HINT, INPUT_HINT_IDLE);
}

#define COMBO_NONE (-99)

/* The device chosen in the list: -1 keyboard only, an XInput slot, or a DirectInput joystick (COMBO_NONE: none). */
static int input_combo_device(HWND dlg)
{
  HWND c = GetDlgItem(dlg, IDC_INPUT_DEVICE);
  int sel = (int)SendMessage(c, CB_GETCURSEL, 0, 0);
  return sel == CB_ERR ? COMBO_NONE : (int)SendMessage(c, CB_GETITEMDATA, (WPARAM)sel, 0);
}

static void input_add_device(HWND c, const char *name, int device)
{
  int idx = (int)SendMessageA(c, CB_ADDSTRING, 0, (LPARAM)name);
  if (idx >= 0) SendMessage(c, CB_SETITEMDATA, (WPARAM)idx, (LPARAM)device);
}

/* Lights the spot of every mapped button whose key or gamepad button is held
   down: polled on a short timer, and only repainted when something changed. */
static void input_update_live(HWND dlg)
{
  unsigned now = 0;
  int i, dev = input_combo_device(dlg);

  if (dev == COMBO_NONE) dev = -1;

  if (inp.listen == LISTEN_OFF && GetForegroundWindow() == dlg)
  {
    for (i = 0; i < PAD_KEYS; i++)
    {
      if (inp.map.key[i] && (GetAsyncKeyState(inp.map.key[i]) & 0x8000)) now |= 1u << i;
      else if (inp.map.key2[i] && (GetAsyncKeyState(inp.map.key2[i]) & 0x8000)) now |= 1u << i;
      else if (dev >= 0 && inp.map.button[i] && input_pad_button_down(dev, inp.map.button[i])) now |= 1u << i;
      else if (dev >= 0 && inp.map.button2[i] && input_pad_button_down(dev, inp.map.button2[i])) now |= 1u << i;
    }
  }

  if (now != inp.live)
  {
    inp.live = now;
    input_redraw_picture(dlg);
  }

  /* Test mode: what the keyboard and the pad report as pressed, by name, whether or not it is mapped (a button that is stuck, one that is not used, a trigger axis,
     a key that is not on the pad). */
  if (inp.test && inp.listen == LISTEN_OFF)
  {
    static char last[400];
    char held[160] = "", keys[120] = "", text[400];
    int vk, nk = 0, kl = 0;

    if (dev >= 0) gui_input_pad_held_text(dev, held, sizeof(held));
    if (GetForegroundWindow() == dlg)
      for (vk = 8; vk < 255 && nk < 6; vk++)
      {
        const char *nm;

        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) continue;       /* (the left and right ones are listed) */
        if (!(GetAsyncKeyState(vk) & 0x8000)) continue;
        nm = input_key_name(vk);
        if (kl + (int)strlen(nm) + 3 >= (int)sizeof(keys)) break;
        kl += wsprintfA(keys + kl, "%s%s", nk ? ", " : "", nm);
        nk++;
      }
    text[0] = '\0';
    if (keys[0]) wsprintfA(text, "The keyboard reports: %s. ", keys);
    if (held[0]) wsprintfA(text + lstrlenA(text), "The pad reports: %s. ", held);
    if (text[0]) FBN_CAT(text, "(Test mode: keys do nothing else here.)"); else FBN_CPY(text, INPUT_HINT_TEST);
    if (lstrcmpA(text, last))
    {
      lstrcpynA(last, text, sizeof(last));
      SetDlgItemTextA(dlg, IDC_INPUT_HINT, text);
    }
  }
}

static void input_load_controls(HWND dlg)
{
  HWND dev = GetDlgItem(dlg, IDC_INPUT_DEVICE);
  int i, joy_count;

  /* "Keyboard Only", then one entry per XInput slot, then one per attached
     DirectInput joystick -- contiguous with t_pad_map.device's own numbering
     (-1, 0.., GUI_INPUT_XPAD_COUNT..), so the combo's selected index and the
     device value it maps to are always exactly one apart, list position and
     device range alike. */
  SendMessage(dev, CB_RESETCONTENT, 0, 0);
  input_add_device(dev, "Keyboard Only", -1);
  for (i = 0; i < GUI_INPUT_XPAD_COUNT; i++)
  {
    char buf[96];
    const char *nm;
    int j, same = 0;
    /* Only a pad that is plugged in (or the one this player is set to, so a saved choice is not lost). */
    if (!gui_input_xpad_connected(i)) continue;
    nm = gui_input_xpad_name(i);
    if (!nm[0]) wsprintfA(buf, "Gamepad %d", i + 1);
    else
    {
      /* The pad's own name; two pads of one kind are told apart by their slot number. */
      for (j = 0; j < GUI_INPUT_XPAD_COUNT; j++)
        if (j != i && !lstrcmpiA(gui_input_xpad_name(j), nm)) same = 1;
      if (same) wsprintfA(buf, "%s (%d)", nm, i + 1);
      else lstrcpynA(buf, nm, sizeof(buf));
    }
    input_add_device(dev, buf, i);
  }
  joy_count = gui_input_joystick_count();
  for (i = 0; i < joy_count; i++)
  {
    input_add_device(dev, gui_input_joystick_name(i), GUI_INPUT_XPAD_COUNT + i);
  }

  /* A joystick's product name easily runs longer than "Gamepad 4" ever did
     -- widens the dropdown (not the closed combo box itself, which stays
     whatever width the .rc template gives it) so a longer one isn't
     truncated the moment the list opens. */
  if (joy_count) SendMessage(dev, CB_SETDROPPEDWIDTH, 220, 0);
  {
    int k, n2 = (int)SendMessage(dev, CB_GETCOUNT, 0, 0), pick = -1;
    for (k = 0; k < n2; k++)
      if ((int)SendMessage(dev, CB_GETITEMDATA, (WPARAM)k, 0) == inp.map.device) { pick = k; break; }
    /* A saved pad that is not connected is not in the list: Keyboard Only is shown, and the saved device is
       kept until another one is picked. */
    inp.dev_shadow = (pick < 0);
    inp.shown_dev = inp.dev_shadow ? -1 : inp.map.device;
    SendMessage(dev, CB_SETCURSEL, (WPARAM)(pick < 0 ? 0 : pick), 0);
  }


  audio_set_slider(dlg, IDC_INPUT_DEADZONE, IDC_INPUT_DEADZONE_TEXT, 0, 100, inp.deadzone, "%");
}

static void input_read_controls(HWND dlg)
{
  int dev = input_combo_device(dlg);

  /* CB_ERR here doesn't mean the user picked nothing -- the combo always has
     at least "Keyboard Only", so a real choice never comes back this way.
     It means input_load_controls()'s own CB_SETCURSEL(device+1) failed
     because inp.map.device pointed past the currently-populated list (a
     saved DirectInput mapping whose joystick isn't attached right now, so
     it couldn't be resolved to a valid combo item -- see
     gui_input_resolve_device()). Leaving inp.map.device/joy_name untouched
     in that case preserves the saved assignment; overwriting it with -1
     would silently downgrade the player to keyboard-only just because the
     dialog happened to be opened (for an unrelated key rebind, say) while
     their joystick was unplugged. */
  if (dev != COMBO_NONE && !inp.dev_shadow)
  {
    inp.map.device = dev;
    inp.shown_dev = dev;

    /* Remembered so a saved mapping can find the same physical joystick
       again even if it re-enumerates at a different index next time (see
       gui_input_resolve_device()). Meaningless for keyboard/XInput, so
       cleared there instead of left stale from whatever DirectInput device
       used to be picked. */
    if (inp.map.device >= GUI_INPUT_XPAD_COUNT)
      lstrcpynA(inp.map.joy_name, gui_input_joystick_name(inp.map.device - GUI_INPUT_XPAD_COUNT), sizeof(inp.map.joy_name));
    else
      inp.map.joy_name[0] = '\0';
  }

  inp.deadzone = (int)SendMessage(GetDlgItem(dlg, IDC_INPUT_DEADZONE), TBM_GETPOS, 0, 0);
}

/* The text of a name beside a button: "Up:", "A:" ... */
static const char *input_label_text(int i)
{
  static char buf[PAD_KEYS][32];
  wsprintfA(buf[i], "%s:", input_list_entry_name(i));
  return buf[i];
}

static void input_add_label(const char *text, int x, int y, int w, int h, UINT fmt)
{
  if (inp.labels >= 16) return;
  SetRect(&inp.label[inp.labels].rc, x, y, x + w, y + h);
  inp.label[inp.labels].fmt = fmt;
  lstrcpynA(inp.label[inp.labels].text, text, sizeof(inp.label[inp.labels].text));
  inp.labels++;
}

static HWND input_make(HWND dlg, const char *cls, const char *text, DWORD style,
                       int x, int y, int w, int h, int id)
{
  HWND c = CreateWindowExA(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, dlg,
                           (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);
  SendMessage(c, WM_SETFONT, (WPARAM)(inp.font ? inp.font : (HFONT)SendMessage(dlg, WM_GETFONT, 0, 0)), TRUE);
  /* The rows of a drop-down that draws itself are measured when it is made, before it has this window's font: with the bigger fonts
     (the Large interface, a high display scale) the rows came out too low and the words ran into each other. */
  if (!lstrcmpiA(cls, "COMBOBOX") && (style & CBS_OWNERDRAWFIXED)) SendMessage(c, CB_SETITEMHEIGHT, 0, TBS(18));
  return c;
}


/****************************************************************************
 * Controls > Combos tab: one key or pad button presses several game buttons
 *
 * Stored as text in gui.combo_text ("Q = A+B;Pad:LB = B+C"), which input.c reads. Here it is a list of the
 * combos, a bind button (click it, then press the key or pad button to use) and a tick box per game button,
 * so nothing has to be typed. The working copy is written to gui.combo_text when Controls is saved.
 ****************************************************************************/

/* A combo as the window holds it: its trigger and the steps in the order they were clicked -- an action (one of the game buttons,
   perhaps Held for some time) or a pause before the next action. Saved as text: "Pad:Y = Down:H1000+P500+A". */
typedef struct { int pause, idx, hold, ms; } CBSTEP;     /* pause: a pause of ms; else the action idx (index into cb_game), Held (hold) for ms (0: until you let go of it) */
typedef struct { char trig[12]; int n; CBSTEP s[24]; int player; } COMBOITEM;     /* player: 0 Player 1 (saved with no prefix), 1 Player 2 ("P2:Num7") */
static const int cb_holds[]  = { 250, 500, 1000, 1500, 2000, 3000, 5000, 10000 };       /* the Hold menu, after "Off" and "Until I Let Go" */
static const int cb_pauses[] = { 70, 150, 250, 500, 1000, 2000 };                        /* the Pause menu, after "None" */
#define CB_NHOLDS  ((int)(sizeof(cb_holds) / sizeof(cb_holds[0])))
#define CB_NPAUSES ((int)(sizeof(cb_pauses) / sizeof(cb_pauses[0])))
/* The Combos tab's controls outside the 1620-1639 run: Hold, Pause and How It Works (IDs 1649 to 1653). */
#define CB_EXTRA_ID(id) (((id) >= IDC_CB_HOLDTIME && (id) <= IDC_CB_HELP) || (id) == IDC_CB_PLAYER)
static int input_start_page;                 /* which tab Controls opens on: 3 = Combos */
static COMBOITEM cb_items[12];
static int       cb_n;
static int       cb_sel = -1;                /* the combo being made or changed (a row of the list), -1 when none */
static struct { int listen, wait, secs; DWORD deadline; } cbl;       /* secs: the countdown the trigger button shows */

#define CB_ACTIONS 14
#define CB_ACTION_ID(i) ((i) < 12 ? IDC_CB_G0 + (i) : IDC_CB_G12 + (i) - 12)      /* (Button 7 and 8 came later: their ids are elsewhere) */
static const char *const cb_game[CB_ACTIONS] = { "B1", "B2", "B5", "B3", "B4", "B6", "Start", "Coin", "Up", "Down", "Left", "Right", "B7", "B8" };

/* XInput pad buttons a combo can be bound to, with the names input.c reads. */
static const struct { int mask; const char *trig; } cb_pads[] =
{
  { 0x1000, "Pad:A" }, { 0x2000, "Pad:B" }, { 0x4000, "Pad:X" }, { 0x8000, "Pad:Y" },
  { 0x0100, "Pad:LB" }, { 0x0200, "Pad:RB" }, { 0x00010000, "Pad:LT" }, { 0x00020000, "Pad:RT" },
  { 0x0020, "Pad:Back" }, { 0x0010, "Pad:Start" },
  { 0x0001, "Pad:Up" }, { 0x0002, "Pad:Down" }, { 0x0004, "Pad:Left" }, { 0x0008, "Pad:Right" }
};
#define CB_NPADS ((int)(sizeof(cb_pads) / sizeof(cb_pads[0])))

/* The name a key or pad button is saved under; 0 when a combo cannot use that key. */
static int cb_key_trig(int vk, char *out)
{
  if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { out[0] = (char)vk; out[1] = '\0'; return 1; }
  if (vk >= VK_F1 && vk <= VK_F12) { wsprintfA(out, "F%d", vk - VK_F1 + 1); return 1; }
  if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { wsprintfA(out, "Num%d", vk - VK_NUMPAD0); return 1; }
  if (vk == VK_ADD) { lstrcpyA(out, "Num+"); return 1; }
  if (vk == VK_SUBTRACT) { lstrcpyA(out, "Num-"); return 1; }
  if (vk == VK_MULTIPLY) { lstrcpyA(out, "Num*"); return 1; }
  if (vk == VK_DIVIDE) { lstrcpyA(out, "Num/"); return 1; }
  if (vk == VK_DECIMAL) { lstrcpyA(out, "Num."); return 1; }
  if (vk == VK_SPACE) { lstrcpyA(out, "Space"); return 1; }
  if (vk == VK_UP) { lstrcpyA(out, "Up"); return 1; }
  if (vk == VK_DOWN) { lstrcpyA(out, "Down"); return 1; }
  if (vk == VK_LEFT) { lstrcpyA(out, "Left"); return 1; }
  if (vk == VK_RIGHT) { lstrcpyA(out, "Right"); return 1; }
  return 0;
}

static int cb_trig_ok(const char *t)
{
  char tmp[12];
  int i, vk;

  for (i = 0; i < CB_NPADS; i++) if (!lstrcmpiA(cb_pads[i].trig, t)) return 1;
  for (vk = 1; vk < 256; vk++) if (cb_key_trig(vk, tmp) && !lstrcmpiA(tmp, t)) return 1;
  return 0;
}

static void cb_label(const char *trig, char *out)
{
  if (!strncmp(trig, "Pad:", 4)) wsprintfA(out, "Gamepad %s", trig + 4);
  else wsprintfA(out, "Key %s", trig);
}

/* The trigger as the list shows it, with the player in front when it is not Player 1: "P2 Key Num7". */
static void cb_row_label(const COMBOITEM *c, char *out)
{
  char t[32];
  cb_label(c->trig, t);
  if (c->player > 0) wsprintfA(out, "P%d %s", c->player + 1, t);
  else lstrcpyA(out, t);
}

/* "1.0", "0.5", "0.25": a time in ms as seconds. */
static void cb_secs(int ms, char *out)
{
  if (ms % 100 == 0) wsprintfA(out, "%d.%d", ms / 1000, ms % 1000 / 100);
  else wsprintfA(out, "%d.%02d", ms / 1000, ms % 1000 / 10);
}

static int cb_find_action(const COMBOITEM *c, int idx)
{
  int i;
  for (i = 0; i < c->n; i++) if (!c->s[i].pause && c->s[i].idx == idx) return i;
  return -1;
}

static int cb_actions(const COMBOITEM *c)
{
  int i, n = 0;
  for (i = 0; i < c->n; i++) if (!c->s[i].pause) n++;
  return n;
}

/* The steps as text: for the list ("Down(Hold 1.0s)+Pause 0.5s+A") or for saving ("Down:H1000+P500+A"). */
static void cb_steps_text(const COMBOITEM *c, int readable, char *out, int len)
{
  char tmp[640], one[64], t[16];
  int i;

  tmp[0] = '\0';
  for (i = 0; i < c->n; i++)
  {
    const CBSTEP *p = &c->s[i];
    if (i) FBN_CAT(tmp, "+");
    if (p->pause)
    {
      if (readable) { cb_secs(p->ms, t); wsprintfA(one, "Pause %ss", t); }
      else wsprintfA(one, "P%d", p->ms);
    }
    else if (!p->hold) FBN_CPY(one, cb_game[p->idx]);
    else if (readable)
    {
      if (p->ms) { cb_secs(p->ms, t); wsprintfA(one, "%s(Hold %ss)", cb_game[p->idx], t); }
      else wsprintfA(one, "%s(Hold)", cb_game[p->idx]);
    }
    else if (p->ms) wsprintfA(one, "%s:H%d", cb_game[p->idx], p->ms);
    else wsprintfA(one, "%s:Hold", cb_game[p->idx]);
    FBN_CAT(tmp, one);
  }
  lstrcpynA(out, tmp, len);
}

static void cb_parse(const char *text)
{
  char buf[512], *line, *next, *q;
  int k = 0, j;

  lstrcpynA(buf, text, sizeof(buf));
  for (q = buf; *q; q++) if (*q == '\r' || *q == '\n') *q = ';';
  ZeroMemory(cb_items, sizeof(cb_items));
  cb_n = 12;                                                    /* the list always has its 12 rows; the unused ones are empty */
  for (line = buf; line && k < 12; line = next)
  {
    char *eq, *t;
    COMBOITEM c;
    int row = k++;                                              /* an empty part of the text is an empty row, so rows keep their place */

    next = strchr(line, ';');
    if (next) *next++ = '\0';
    eq = strchr(line, '=');
    if (!eq) continue;
    *eq++ = '\0';
    while (*line == ' ') line++;
    { char *e = line + lstrlenA(line); while (e > line && e[-1] == ' ') *--e = '\0'; }
    ZeroMemory(&c, sizeof(c));
    if ((line[0] == 'P' || line[0] == 'p') && line[1] >= '1' && line[1] <= '6' && line[2] == ':')   /* "P2:Num7": Player 2's combo */
    {
      c.player = line[1] - '1';
      line += 3;
    }
    if (!cb_trig_ok(line)) continue;
    for (j = 0; j < row && lstrcmpiA(cb_items[j].trig, line); j++) { }
    if (j < row) continue;                                      /* a trigger another row has already: ignored */
    lstrcpynA(c.trig, line, sizeof(c.trig));
    for (t = strtok(eq, "+ "); t && c.n < 24; t = strtok(NULL, "+ "))
    {
      char *colon;
      int i;

      if ((t[0] == 'P' || t[0] == 'p') && t[1] >= '0' && t[1] <= '9')
      {
        if (c.n && !c.s[c.n - 1].pause) { c.s[c.n].pause = 1; c.s[c.n].ms = atoi(t + 1); c.n++; }
        continue;
      }
      colon = strchr(t, ':');
      if (colon) *colon++ = '\0';
      for (i = 0; i < CB_ACTIONS; i++)
        if ((!lstrcmpiA(t, cb_game[i]) || (i <= 5 && !t[1] && (t[0] == 'A' + i || t[0] == 'a' + i)) || (i >= 3 && i <= 5 && !t[1] && (t[0] == 'X' + (i - 3) || t[0] == 'x' + (i - 3)))) && cb_find_action(&c, i) < 0)   /* (A to F and X Y Z: the names of older settings) */
        {
          CBSTEP *p = &c.s[c.n++];
          p->idx = i;
          if (colon && (colon[0] == 'H' || colon[0] == 'h'))
          {
            p->hold = 1;
            if (colon[1] >= '0' && colon[1] <= '9') p->ms = atoi(colon + 1);
          }
          break;
        }
    }
    cb_items[row] = c;                                          /* (a row with a trigger and no actions yet is kept too) */
  }
}

static int cb_serialize(char *out, int len)
{
  char tmp[1600], m[640];
  int i;

  tmp[0] = '\0';
  for (i = 0; i < cb_n; i++)
  {
    if (i) FBN_CAT(tmp, ";");                                  /* an empty row is an empty part, so rows keep their place */
    if (!cb_items[i].trig[0]) continue;
    cb_steps_text(&cb_items[i], 0, m, sizeof(m));
    if (lstrlenA(tmp) + lstrlenA(m) + 20 >= (int)sizeof(tmp)) return 0;
    if (cb_items[i].player > 0) { char pp[8]; wsprintfA(pp, "P%d:", cb_items[i].player + 1); FBN_CAT(tmp, pp); }
    FBN_CAT(tmp, cb_items[i].trig); FBN_CAT(tmp, " = "); FBN_CAT(tmp, m);
  }
  for (i = lstrlenA(tmp); i > 0 && tmp[i - 1] == ';'; i--) tmp[i - 1] = '\0';
  if ((int)lstrlenA(tmp) >= len) return 0;
  lstrcpynA(out, tmp, len);
  return 1;
}

/* The widths of the list's first two columns: the row number and the trigger (the actions take the rest). */
#define CB_COL_NUM  IS(32)
#define CB_COL_TRIG IS(104)

static int cb_filling;          /* the list is being changed by the code: its selection messages are not the user's */

static void cb_fill_list(HWND dlg, int select)
{
  HWND l = GetDlgItem(dlg, IDC_CB_LIST);
  int i;

  cb_filling = 1;
  if ((int)SendMessage(l, LVM_GETITEMCOUNT, 0, 0) != cb_n)
  {
    SendMessage(l, LVM_DELETEALLITEMS, 0, 0);
    for (i = 0; i < cb_n; i++)
    {
      LVITEMA it;
      char num[8];

      wsprintfA(num, "%d", i + 1);
      ZeroMemory(&it, sizeof(it));
      it.mask = LVIF_TEXT;
      it.iItem = i;
      it.pszText = num;
      SendMessageA(l, LVM_INSERTITEMA, 0, (LPARAM)&it);
    }
  }
  for (i = 0; i < cb_n; i++)
  {
    char lab[40], m[640];

    if (cb_items[i].trig[0]) cb_row_label(&cb_items[i], lab); else lab[0] = '\0';      /* an empty row has only its number */
    cb_steps_text(&cb_items[i], 1, m, sizeof(m));
    ListView_SetItemText(l, i, 1, lab);
    ListView_SetItemText(l, i, 2, m);
  }
  if (select >= 0 && select < cb_n) ListView_SetItemState(l, select, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  cb_filling = 0;
}

/* The combo being made or changed, or -1. */
static int cb_work(void)
{
  return (cb_sel >= 0 && cb_sel < cb_n) ? cb_sel : -1;
}

/* With a row picked the Trigger button works, and with a trigger the action buttons; Hold, Pause and Remove Last need an
   action in the combo; Delete Combo needs a row with something in it. */
static void cb_update_buttons(HWND dlg)
{
  int i, at = cb_work(), acts = (at >= 0) ? cb_actions(&cb_items[at]) : 0;

  EnableWindow(GetDlgItem(dlg, IDC_CB_BIND), at >= 0);
  EnableWindow(GetDlgItem(dlg, IDC_CB_PLAYER), at >= 0);
  SetDlgItemTextA(dlg, IDC_CB_PLAYER, (at >= 0 && cb_items[at].player > 0) ? "Player 2" : "Player 1");
  for (i = 0; i < CB_ACTIONS; i++) EnableWindow(GetDlgItem(dlg, CB_ACTION_ID(i)), at >= 0 && cb_items[at].trig[0] != 0);
  EnableWindow(GetDlgItem(dlg, IDC_CB_HOLDTIME), acts > 0);
  EnableWindow(GetDlgItem(dlg, IDC_CB_PAUSE), acts > 0);
  EnableWindow(GetDlgItem(dlg, IDC_CB_UNDO), acts > 0);
  EnableWindow(GetDlgItem(dlg, IDC_CB_DEL), at >= 0 && (cb_items[at].trig[0] != 0 || acts > 0));          /* a blank row has nothing to delete */
}

static void cb_update_bind(HWND dlg)
{
  char t[48];
  if (cbl.listen) wsprintfA(t, "[Waiting %ds]", cbl.secs);
  else if (cb_work() >= 0 && cb_items[cb_work()].trig[0]) cb_label(cb_items[cb_work()].trig, t);
  else FBN_CPY(t, cb_work() >= 0 ? "Click here, then press a key or pad button" : "Trigger");
  SetDlgItemTextA(dlg, IDC_CB_BIND, t);
  cb_update_buttons(dlg);
}

static void cb_show(HWND dlg, int idx)
{
  if (idx < 0 || idx >= cb_n) return;
  cb_sel = idx;
  cb_fill_list(dlg, idx);                                       /* the row being worked on shows a + at its end */
  cb_update_bind(dlg);
}

static void cb_say(HWND dlg, const char *text);

static void cb_listen(HWND dlg, int on)
{
  if (on == cbl.listen) return;
  cbl.listen = on;
  if (on) { cbl.wait = 1; cbl.secs = 6; cbl.deadline = GetTickCount() + 6000; SetTimer(dlg, 3, 30, NULL); }
  else KillTimer(dlg, 3);
  cb_update_bind(dlg);
}

static int cb_any_down(void)
{
  int s;
  if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) return 1;
  if (input_capture_key()) return 1;
  for (s = 0; s < GUI_INPUT_XPAD_COUNT; s++) if (input_capture_gamepad(s)) return 1;
  return 0;
}

/* Called every 30 ms while the bind button waits for a key or pad button. */
static void cb_tick(HWND dlg)
{
  char trig[12];
  int vk, s, i, found = 0;

  if (!cbl.listen) return;
  if (GetForegroundWindow() != dlg) { cb_listen(dlg, 0); return; }
  if ((int)(GetTickCount() - cbl.deadline) >= 0) { cb_listen(dlg, 0); return; }
  {
    int ms = (int)(cbl.deadline - GetTickCount()), secs = ms > 0 ? (ms + 999) / 1000 : 0;
    if (secs != cbl.secs) { cbl.secs = secs; cb_update_bind(dlg); }
  }
  if (cbl.wait) { if (!cb_any_down()) cbl.wait = 0; return; }       /* not the press that opened the prompt */
  if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) || (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_LBUTTON : VK_RBUTTON) & 0x8000)) { wait_cancel_tick = GetTickCount(); cb_listen(dlg, 0); return; }

  vk = input_capture_key();
  if (vk)
  {
    if (!cb_key_trig(vk, trig))
    {
      SetDlgItemTextA(dlg, IDC_CB_BIND, "That key cannot be used - press another");
      cbl.wait = 1;
      return;
    }
    found = 1;
  }
  for (s = 0; s < GUI_INPUT_XPAD_COUNT && !found; s++)
  {
    padmask_t m = input_capture_gamepad(s);
    if (!m) continue;
    for (i = 0; i < CB_NPADS; i++) if (cb_pads[i].mask == m) { FBN_CPY(trig, cb_pads[i].trig); found = 1; break; }
    if (!found) { SetDlgItemTextA(dlg, IDC_CB_BIND, "That button cannot be used - press another"); cbl.wait = 1; return; }
  }
  if (!found) return;

  cb_listen(dlg, 0);
  if (cb_work() < 0) return;
  for (i = 0; i < cb_n; i++)
    if (i != cb_sel && !lstrcmpiA(cb_items[i].trig, trig))
    {
      char msg[96];
      wsprintfA(msg, "Row %d already uses that trigger. Choose another.", i + 1);
      cb_say(dlg, msg);
      cb_update_bind(dlg);
      return;
    }
  lstrcpynA(cb_items[cb_sel].trig, trig, sizeof(cb_items[0].trig));
  cb_say(dlg, "");
  cb_fill_list(dlg, cb_sel);
  cb_update_bind(dlg);
}

/* Text for the message line under the combos while the window is open. */
static void cb_say(HWND dlg, const char *text)
{
  SetDlgItemTextA(dlg, IDC_INPUT_HINT, text);
}

/* Puts the working combo (the one on the trigger) in the list again and keeps it selected. */
static int cb_changed(HWND dlg, int at)
{
  char test[512];
  if (!cb_serialize(test, sizeof(test)) || (int)lstrlenA(test) >= (int)sizeof(((t_gui_config *)0)->combo_text))
    return 0;
  cb_fill_list(dlg, at);
  cb_update_buttons(dlg);
  return 1;
}

/* A click on an action button: the action goes onto the end of the combo on the trigger (the combo is made on the first one). */
static void cb_add_action(HWND dlg, int idx)
{
  int at = cb_work();
  COMBOITEM keep[12];
  int keep_n = cb_n;

  if (at < 0) { cb_say(dlg, "Click a row in the list first."); return; }
  if (!cb_items[at].trig[0]) { cb_say(dlg, "Click the Trigger button first and press the key or pad button to use."); return; }
  memcpy(keep, cb_items, sizeof(keep));
  if (cb_find_action(&cb_items[at], idx) >= 0) { cb_say(dlg, "That button is already in this combo."); return; }
  if (cb_items[at].n >= 24) { cb_say(dlg, "This combo is full."); return; }
  cb_items[at].s[cb_items[at].n].pause = 0;
  cb_items[at].s[cb_items[at].n].idx = idx;
  cb_items[at].s[cb_items[at].n].hold = 0;
  cb_items[at].s[cb_items[at].n].ms = 0;
  cb_items[at].n++;
  if (!cb_changed(dlg, at))
  {
    memcpy(cb_items, keep, sizeof(keep)); cb_n = keep_n;
    cb_fill_list(dlg, cb_work());
    cb_say(dlg, "The saved combos list is full. Remove an action or a combo to make room.");
    return;
  }
  cb_say(dlg, "");
}

/* The Hold button's menu: how long the action just added stays down. */
static void cb_hold_menu(HWND dlg)
{
  int at = cb_work(), i, last = -1, cmd;
  COMBOITEM keep1;
  HMENU m;
  RECT br;
  char t[24], name[48];

  if (at < 0) return;
  keep1 = cb_items[at];
  for (i = cb_items[at].n - 1; i >= 0; i--) if (!cb_items[at].s[i].pause) { last = i; break; }
  if (last < 0) return;

  m = CreatePopupMenu();
  AppendMenuA(m, MF_STRING, 1, "Off (No Hold)");
  AppendMenuA(m, MF_STRING, 2, "Until I Let Go");
  for (i = 0; i < CB_NHOLDS; i++) { cb_secs(cb_holds[i], t); wsprintfA(name, "%s s", t); AppendMenuA(m, MF_STRING, 10 + i, name); }
  { int cur = !cb_items[at].s[last].hold ? 1 : (cb_items[at].s[last].ms ? 0 : 2);
    for (i = 0; i < CB_NHOLDS; i++) if (cb_items[at].s[last].hold && cb_items[at].s[last].ms == cb_holds[i]) cur = 10 + i;
    if (cur) CheckMenuRadioItem(m, 1, 10 + CB_NHOLDS, (UINT)cur, MF_BYCOMMAND); }
  GetWindowRect(GetDlgItem(dlg, IDC_CB_HOLDTIME), &br);
  cmd = (int)gui_popup(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, br.left, br.bottom);
  DestroyMenu(m);
  if (cmd == 1) { cb_items[at].s[last].hold = 0; cb_items[at].s[last].ms = 0; }
  else if (cmd == 2) { cb_items[at].s[last].hold = 1; cb_items[at].s[last].ms = 0; }
  else if (cmd >= 10 && cmd < 10 + CB_NHOLDS) { cb_items[at].s[last].hold = 1; cb_items[at].s[last].ms = cb_holds[cmd - 10]; }
  else return;
  if (!cb_changed(dlg, at)) { cb_items[at] = keep1; cb_fill_list(dlg, at); cb_say(dlg, "The saved combos list is full. Remove an action or a combo to make room."); }
}

/* The Pause button's menu: a pause after the action just added (before the next one). */
static void cb_pause_menu(HWND dlg)
{
  int at = cb_work(), i, cmd, n, cur = 1;
  COMBOITEM keep1;
  HMENU m;
  RECT br;
  char t[24], name[48];

  if (at < 0 || !cb_actions(&cb_items[at])) return;
  keep1 = cb_items[at];
  n = cb_items[at].n;
  m = CreatePopupMenu();
  AppendMenuA(m, MF_STRING, 1, "None");
  for (i = 0; i < CB_NPAUSES; i++) { cb_secs(cb_pauses[i], t); wsprintfA(name, "%s s", t); AppendMenuA(m, MF_STRING, 10 + i, name); }
  if (cb_items[at].s[n - 1].pause)
    for (i = 0; i < CB_NPAUSES; i++) if (cb_items[at].s[n - 1].ms == cb_pauses[i]) cur = 10 + i;
  CheckMenuRadioItem(m, 1, 10 + CB_NPAUSES, (UINT)cur, MF_BYCOMMAND);
  GetWindowRect(GetDlgItem(dlg, IDC_CB_PAUSE), &br);
  cmd = (int)gui_popup(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, br.left, br.bottom);
  DestroyMenu(m);
  if (cmd == 1) { if (cb_items[at].s[n - 1].pause) cb_items[at].n--; }
  else if (cmd >= 10 && cmd < 10 + CB_NPAUSES)
  {
    if (!cb_items[at].s[n - 1].pause)
    {
      if (n >= 24) { cb_say(dlg, "This combo is full."); return; }
      cb_items[at].s[n].pause = 1;
      cb_items[at].n++;
      n++;
    }
    cb_items[at].s[n - 1].ms = cb_pauses[cmd - 10];
  }
  else return;
  if (!cb_changed(dlg, at)) { cb_items[at] = keep1; cb_fill_list(dlg, at); cb_say(dlg, "The saved combos list is full. Remove an action or a combo to make room."); }
}

static int cb_command(HWND dlg, int id, int code)
{
  switch (id)
  {
    case IDC_CB_HELP:
      if (code == BN_CLICKED)
        MessageBoxA(dlg,
          "1.  Click a row in the list (an empty one for a new combo).\n"
          "2.  Click the Trigger button, then press the key or gamepad button that should set the combo off.\n"
          "3.  Click the game buttons the combo should press, one after the other. Each click adds a button to the row.\n"
          "4.  The Player button beside the Trigger switches the row between Player 1 and Player 2: whose buttons it presses.\n\n"
          "Hold: opens a menu that makes the button you just added Held. It stays down by itself after the trigger is pressed, for the time you choose, or until you press that button yourself.\n"
          "Pause: opens a menu to wait before the next button starts.\n"
          "Remove Last takes the last button off the row. Delete Combo empties the row.\n\n"
          "Example, for a charge move in a fighting game: Trigger = Gamepad Y, then click Left, Hold > 1 s, then click A. The row reads\n"
          "Gamepad Y -> Left(Hold 1.0s)+A\n"
          "Pressing Y holds Left for a second (the charge) and taps A a moment after it.",
          "Combos - How It Works", MB_OK | MB_ICONINFORMATION);
      return 1;
    case IDC_CB_BIND:
      if (code == BN_CLICKED) cb_listen(dlg, !cbl.listen);
      return 1;
    case IDC_CB_PLAYER:                                         /* Player 1 / Player 2: whose buttons the selected combo presses */
      if (code == BN_CLICKED)
      {
        int at = cb_work();
        if (at < 0) return 1;
        cb_items[at].player = cb_items[at].player ? 0 : 1;
        if (!cb_changed(dlg, at)) { cb_items[at].player = cb_items[at].player ? 0 : 1; cb_say(dlg, "The saved combos list is full. Remove an action or a combo to make room."); }
        cb_update_buttons(dlg);
      }
      return 1;
    case IDC_CB_HOLDTIME:
      if (code == BN_CLICKED) cb_hold_menu(dlg);
      return 1;
    case IDC_CB_PAUSE:
      if (code == BN_CLICKED) cb_pause_menu(dlg);
      return 1;
    case IDC_CB_UNDO:                                           /* Remove Last: the last action (and the pause before it) */
      if (code == BN_CLICKED)
      {
        int at = cb_work();
        if (at < 0) return 1;
        while (cb_items[at].n && cb_items[at].s[cb_items[at].n - 1].pause) cb_items[at].n--;
        if (cb_items[at].n) cb_items[at].n--;
        while (cb_items[at].n && cb_items[at].s[cb_items[at].n - 1].pause) cb_items[at].n--;
        cb_changed(dlg, at);                                    /* (an empty row stays: it has its trigger, ready for new actions) */
      }
      return 1;
    case IDC_CB_DEL:
    {
      int at = cb_work(), sel = at;
      if (code == BN_CLICKED)
      {
        if (sel < 0 || sel >= cb_n) return 1;
        ZeroMemory(&cb_items[sel], sizeof(cb_items[sel]));      /* the row stays, empty */
        cb_say(dlg, "");
        cb_fill_list(dlg, sel);
        cb_update_bind(dlg);
      }
      return 1;
    }
    case IDC_CB_G0: case IDC_CB_G0 + 1: case IDC_CB_G0 + 2: case IDC_CB_G0 + 3: case IDC_CB_G0 + 4: case IDC_CB_G0 + 5:
    case IDC_CB_G0 + 6: case IDC_CB_G0 + 7: case IDC_CB_G0 + 8: case IDC_CB_G0 + 9: case IDC_CB_G0 + 10: case IDC_CB_G0 + 11:
      if (code == BN_CLICKED) cb_add_action(dlg, id - IDC_CB_G0);
      return 1;
    case IDC_CB_G12: case IDC_CB_G12 + 1:
      if (code == BN_CLICKED) cb_add_action(dlg, 12 + id - IDC_CB_G12);
      return 1;
  }
  return 0;
}

/* The Extras tab's Combos frame: the trigger and the action buttons on the left, Hold / Pause / Remove Last / Delete in the
   middle, the saved combos (number, trigger, actions) on the right (cy: where the frame starts, cw: the window's width). Hidden
   until that tab is chosen. */
static void cb_build(HWND dlg, int M, int cy, int cw)
{
  /* Where each game button sits in the grid (column, row), in groups: the D-pad, then Start and Mode, then B3 B4 B6, then
     B1 B2 B5. Indexes follow cb_game: B1 B2 B5 B3 B4 B6 Start Coin Up Down Left Right B7 B8. */
  static const int pos[CB_ACTIONS][2] =
  {
    { 0, 3 }, { 1, 3 }, { 2, 3 },            /* A B C */
    { 0, 2 }, { 1, 2 }, { 2, 2 },            /* X Y Z */
    { 0, 1 }, { 1, 1 },                      /* Start, Mode */
    { 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 },  /* Up, Down, Left, Right */
    { 3, 3 }, { 3, 2 }                       /* B7, B8 */
  };
  int fx = M + IS(14), lw = IS(252), midw = IS(100), gap = IS(14), mx, rx, rw, i;
  HWND h;

  mx = fx + lw + gap;
  rx = mx + midw + gap;
  rw = cw - M - IS(14) - rx;

  SetRect(&cb_frame[0], M, cy, cw - M, cy + IS(188));                /* the frame round the combos */
  {
    /* Player Devices, at the top of the tab where it was in the front end this one is made from: the device of Player 1 and Player 2 for the running game. */
    static const char *const dev1[3] = { "Gamepad / Keyboard", "Light Gun (the mouse aims)", "Mouse / Trackball" };
    static const char *const dev2[3] = { "Gamepad / Keyboard", "Light Gun (the right stick aims)", "Mouse / Trackball (the right stick)" };
    int p, k, y0 = cy - IS(92);

    SetRect(&cb_frame[1], M, y0 + IS(8), M + IS(14) + IS(114) + IS(250) + IS(14), y0 + IS(84));
    for (p = 0; p < 2; p++)
    {
      HWND cbx, lab = input_make(dlg, "STATIC", p ? "Player 2 Device:" : "Player 1 Device:", SS_LEFT, M + IS(14), y0 + IS(30) + p * IS(28), IS(98), IS(16), p ? 1625 : 1623);

      cbx = input_make(dlg, "COMBOBOX", "", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, M + IS(114), y0 + IS(26) + p * IS(28), IS(250), IS(120), p ? IDC_PORT_DEV2 : IDC_PORT_DEV1);
      for (k = 0; k < 3; k++) SendMessageA(cbx, CB_ADDSTRING, 0, (LPARAM)(p ? dev2[k] : dev1[k]));
      SendMessage(cbx, CB_SETCURSEL, (WPARAM)(emu_running ? fb_device(p) : 0), 0);
      EnableWindow(cbx, emu_running);
      ShowWindow(cbx, SW_HIDE);
      ShowWindow(lab, SW_HIDE);
    }
  }
  h = input_make(dlg, "BUTTON", "", WS_TABSTOP | BS_PUSHBUTTON, fx, cy + IS(18), lw - IS(78), IS(26), IDC_CB_BIND);
  ShowWindow(h, SW_HIDE);
  h = input_make(dlg, "BUTTON", "Player 1", WS_TABSTOP | BS_PUSHBUTTON, fx + lw - IS(74), cy + IS(18), IS(74), IS(26), IDC_CB_PLAYER);   /* whose buttons the selected combo presses */
  ShowWindow(h, SW_HIDE);
  for (i = 0; i < CB_ACTIONS; i++)
  {
    h = input_make(dlg, "BUTTON", cb_game[i], WS_TABSTOP | BS_PUSHBUTTON,
                   fx + pos[i][0] * IS(62), cy + IS(52) + pos[i][1] * IS(25), IS(58), IS(22), CB_ACTION_ID(i));
    ShowWindow(h, SW_HIDE);
  }
  h = input_make(dlg, "BUTTON", "Hold", WS_TABSTOP | BS_OWNERDRAW, mx, cy + IS(52), midw, IS(22), IDC_CB_HOLDTIME);      /* drawn with an arrow: a menu opens */
  ShowWindow(h, SW_HIDE);
  h = input_make(dlg, "BUTTON", "Pause", WS_TABSTOP | BS_OWNERDRAW, mx, cy + IS(77), midw, IS(22), IDC_CB_PAUSE);
  ShowWindow(h, SW_HIDE);
  h = input_make(dlg, "BUTTON", "Remove Last", WS_TABSTOP | BS_PUSHBUTTON, mx, cy + IS(102), midw, IS(22), IDC_CB_UNDO);
  ShowWindow(h, SW_HIDE);
  h = input_make(dlg, "BUTTON", "Delete Combo", WS_TABSTOP | BS_PUSHBUTTON, mx, cy + IS(127), midw, IS(22), IDC_CB_DEL);
  ShowWindow(h, SW_HIDE);
  h = input_make(dlg, "BUTTON", "How It Works", WS_TABSTOP | BS_PUSHBUTTON, rx + rw - IS(96), cy + IS(9), IS(96), IS(22), IDC_CB_HELP);
  ShowWindow(h, SW_HIDE);
  h = input_make(dlg, "SysListView32", "", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, rx, cy + IS(38), rw, IS(140), IDC_CB_LIST);
  SendMessage(h, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
  {
    static const char *const titles[3] = { "#", "Trigger", "Actions" };
    int widths[3], c;

    widths[0] = CB_COL_NUM; widths[1] = CB_COL_TRIG; widths[2] = rw - CB_COL_NUM - CB_COL_TRIG - GetSystemMetrics(SM_CXVSCROLL) - 4;
    for (c = 0; c < 3; c++)
    {
      LVCOLUMNA col;

      ZeroMemory(&col, sizeof(col));
      col.mask = LVCF_TEXT | LVCF_WIDTH;
      col.pszText = (char *)titles[c];
      col.cx = widths[c];
      SendMessageA(h, LVM_INSERTCOLUMNA, c, (LPARAM)&col);
    }
  }
  gui_list_header_menu(h);
  ShowWindow(h, SW_HIDE);
  cb_update_bind(dlg);
}


/* Shows the Ports tab (on) or brings the pad pages back (off): every other control is hidden and remembered. */
static void input_ports_view(HWND dlg, int page)     /* 0 the pad, 1 Extras (the ports and the combos) */
{
  static HWND saved[160];
  static unsigned char vis[160];
  static int n;
  HWND c;
  int i;

  if (page == inp.ports) return;
  if (cbl.listen) cb_listen(dlg, 0);

  if (inp.ports == 0)
  {
    n = 0;
    for (c = GetWindow(dlg, GW_CHILD); c && n < 160; c = GetWindow(c, GW_HWNDNEXT))
    {
      int id = GetDlgCtrlID(c);
      if (id == IDC_INPUT_TAB || id == IDC_INPUT_HINT || id == IDC_INPUT_DEFAULTS || (id >= IDC_INPUT_PROFILES && id <= IDC_INPUT_PROFNEW) || id == IDOK || id == IDCANCEL ||
          (id >= IDC_INPUT_CB_FIRST && id <= IDC_INPUT_CB_LAST) || CB_EXTRA_ID(id)) continue;
      saved[n] = c;
      vis[n++] = (unsigned char)IsWindowVisible(c);
      ShowWindow(c, SW_HIDE);
    }
  }
  else
  {
    for (i = IDC_INPUT_CB_FIRST; i <= IDC_INPUT_CB_LAST; i++) ShowWindow(GetDlgItem(dlg, i), SW_HIDE);
    for (i = IDC_CB_HOLDTIME; i <= IDC_CB_HELP; i++) ShowWindow(GetDlgItem(dlg, i), SW_HIDE);
    ShowWindow(GetDlgItem(dlg, IDC_CB_PLAYER), SW_HIDE);
  }

  inp.ports = page;
  SetDlgItemTextA(dlg, IDC_INPUT_HINT, page ? "" : INPUT_HINT_IDLE);
  {
    /* the message line: under the Profile row on the pad tabs, beside the OK button on the Extras one */
    const RECT *r = &hint_rc[page ? 1 : 0];
    MoveWindow(GetDlgItem(dlg, IDC_INPUT_HINT), r->left, r->top, r->right - r->left, r->bottom - r->top, TRUE);
  }
  if (page)
  {
    for (i = IDC_INPUT_CB_FIRST; i <= IDC_INPUT_CB_LAST; i++) ShowWindow(GetDlgItem(dlg, i), SW_SHOW);
    for (i = IDC_CB_HOLDTIME; i <= IDC_CB_HELP; i++) ShowWindow(GetDlgItem(dlg, i), SW_SHOW);
    ShowWindow(GetDlgItem(dlg, IDC_CB_PLAYER), SW_SHOW);
    if (cb_n) cb_show(dlg, 0); else cb_fill_list(dlg, -1);
  }
  else
  {
    for (i = 0; i < n; i++) if (vis[i]) ShowWindow(saved[i], SW_SHOWNA);
  }
  InvalidateRect(dlg, NULL, TRUE);
}

/****************************************************************************
 * Controls profiles: every key and button of both players, the turbo rate and the combos, saved under a name in
 * <exe>\profiles\<name>.cfg and loaded back from the Profiles... menu of the Controls window.
 ****************************************************************************/

#define PROF_MAX 40

static void prof_dir(char *out)
{
  lstrcpynA(out, osd_path("Profiles"), GUI_PATH_LEN);
  CreateDirectoryA(out, NULL);
}

static int prof_list(char names[][64], int max)
{
  char dir[GUI_PATH_LEN], pat[GUI_PATH_LEN + 8];
  WIN32_FIND_DATAA fd;
  HANDLE h;
  int n = 0;

  prof_dir(dir);
  FBN_SNPRINTF(pat, "%s\\*.cfg", dir);
  h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  do
  {
    char *dot;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    if (n >= max) break;
    lstrcpynA(names[n], fd.cFileName, 64);
    dot = strrchr(names[n], '.');
    if (dot) *dot = '\0';
    n++;
  } while (FindNextFileA(h, &fd));
  FindClose(h);
  return n;
}

static void prof_path(const char *name, char *out)
{
  char dir[GUI_PATH_LEN];
  prof_dir(dir);
  gui_snprintf(out, GUI_PATH_LEN, "%s\\%s.cfg", dir, name);       /* (every caller has a GUI_PATH_LEN buffer) */
}

#define PROF_TEXT_MAX 8192            /* the room a profile's text is built in (six players with every button set take about 4 KB) */

/* Adds text to the end of a profile's text, only if all of it fits (the text is never run over, and never cut in the middle of a line's value). */
static void prof_put(char *out, int len, const char *s)
{
  int have = lstrlenA(out);

  if (have + lstrlenA(s) < len) lstrcpyA(out + have, s);
}

static void prof_add_pads(char *out, int len, const char *key, const padmask_t *v, int n)
{
  char t[48], w[24];
  int i;
  prof_put(out, len, key); prof_put(out, len, "=");
  for (i = 0; i < n; i++) { pad_mask_to_text(v[i], w); wsprintfA(t, "%s%s", i ? "," : "", w); prof_put(out, len, t); }
  prof_put(out, len, "\n");
}

static void prof_add_ints(char *out, int len, const char *key, const int *v, int n)
{
  char t[24];
  int i;
  prof_put(out, len, key); prof_put(out, len, "=");
  for (i = 0; i < n; i++) { wsprintfA(t, "%s%d", i ? "," : "", v[i]); prof_put(out, len, t); }
  prof_put(out, len, "\n");
}

/* The text of a profile: what the Controls window holds now (also how the window tells that it was changed). */
static void prof_build(HWND dlg, char *out, int len)
{
  char t[96], k[16];
  int p;

  input_read_controls(dlg);
  inp.other[inp.player].map = inp.map;
  inp.other[inp.player].padtype = inp.padtype;
  inp.other[inp.player].deadzone = inp.deadzone;

  out[0] = '\0';
  prof_put(out, len, "# FinalBurn Neo EX controls profile\n");
  wsprintfA(t, "turbo_speed=%d\n", (int)SendDlgItemMessage(dlg, IDC_INPUT_TURBORATE, CB_GETCURSEL, 0, 0));
  prof_put(out, len, t);
  for (p = 0; p < GUI_PLAYERS; p++)
  {
    wsprintfA(t, "p%d.padtype=%d\np%d.deadzone=%d\np%d.turbo=%u\n", p, (int)inp.other[p].padtype, p, inp.other[p].deadzone, p, inp.other[p].map.turbo);
    prof_put(out, len, t);
    wsprintfA(k, "p%d.key", p);    prof_add_ints(out, len, k, inp.other[p].map.key, PAD_KEYS);
    wsprintfA(k, "p%d.button", p); prof_add_pads(out, len, k, inp.other[p].map.button, PAD_KEYS);
    wsprintfA(k, "p%d.key2", p);    prof_add_ints(out, len, k, inp.other[p].map.key2, PAD_KEYS);
    wsprintfA(k, "p%d.button2", p); prof_add_pads(out, len, k, inp.other[p].map.button2, PAD_KEYS);
  }
  { char c[512]; if (!cb_serialize(c, sizeof(c))) c[0] = '\0'; prof_put(out, len, "combos="); prof_put(out, len, c); prof_put(out, len, "\n"); }
}

static unsigned prof_sig(HWND dlg)
{
  char buf[PROF_TEXT_MAX];
  unsigned h = 2166136261u;
  const char *s;
  buf[0] = '\0';
  prof_build(dlg, buf, sizeof(buf));
  for (s = buf; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
  return h;
}

static unsigned prof_clean_sig;       /* what the window held when the profile was loaded or saved */
static char prof_active[64];          /* the profile last loaded or saved, "" = none */

static int prof_exists(const char *name);
static int prof_any;                  /* a profile is saved (kept up to date by prof_refresh) */

/* The name in the Profile box, without the characters a file name cannot hold. */
static void prof_text(HWND dlg, char *out, int len)
{
  char raw[96], *s, *o;
  GetDlgItemTextA(dlg, IDC_INPUT_PROFILES, raw, sizeof(raw));
  for (s = o = raw; *s; s++) if (!strchr("\\/:*?\"<>|", *s)) *o++ = *s;
  *o = '\0';
  while (o > raw && o[-1] == ' ') *--o = '\0';
  for (s = raw; *s == ' '; s++) { }
  lstrcpynA(out, s, len);
  while (out[0] && out[lstrlenA(out) - 1] == '.') out[lstrlenA(out) - 1] = '\0';     /* Windows drops trailing dots */
  {
    /* CON, PRN, AUX, NUL, COM1-9 and LPT1-9 are devices, not files: saving "CON" appeared to work and wrote nothing. */
    static const char *const dev[] = { "CON", "PRN", "AUX", "NUL" };
    int i, bad = 0, n = lstrlenA(out);
    for (i = 0; i < 4; i++) if (!lstrcmpiA(out, dev[i])) bad = 1;
    if (n == 4 && (!_strnicmp(out, "COM", 3) || !_strnicmp(out, "LPT", 3)) && out[3] >= '1' && out[3] <= '9') bad = 1;
    if (bad && n + 1 < len) { out[n] = '_'; out[n + 1] = '\0'; }
  }
}

static void prof_enable(HWND dlg, int id, int on)
{
  HWND c = GetDlgItem(dlg, id);
  if (c && (IsWindowEnabled(c) != 0) != (on != 0)) EnableWindow(c, on ? TRUE : FALSE);
}

/* Load is for a saved profile (or Default), Delete for a saved profile, Save for any name but Default; a profile that is loaded
   and unchanged has nothing to save. `name` is the text to judge (NULL = what the box holds now). */
static void prof_update_buttons(HWND dlg, const char *name)
{
  char t[64];
  int exists, same, dirty = 0, any;

  if (name) lstrcpynA(t, name, sizeof(t)); else prof_text(dlg, t, sizeof(t));
  exists = t[0] && prof_exists(t);
  any = prof_any;       /* with no saved profile there is nothing to load or delete */
  same = prof_active[0] && !lstrcmpiA(t, prof_active);
  if (same) dirty = prof_sig(dlg) != prof_clean_sig;

  prof_enable(dlg, IDC_INPUT_PROFLOAD, any && exists);
  prof_enable(dlg, IDC_INPUT_PROFNEW, t[0] && !exists);                       /* a name nobody has yet */
  prof_enable(dlg, IDC_INPUT_PROFDELETE, exists);
  /* Save: the loaded profile after a change, or the loaded profile under the new name typed in the box (a rename) */
  prof_enable(dlg, IDC_INPUT_PROFSAVE, prof_active[0] && ((same && dirty) || (!same && t[0] && !exists)));
}

static void prof_update_save(HWND dlg) { prof_update_buttons(dlg, NULL); }

static int prof_save(HWND dlg, const char *name)
{
  char path[GUI_PATH_LEN], buf[PROF_TEXT_MAX];
  FILE *fp;

  buf[0] = '\0';
  prof_build(dlg, buf, sizeof(buf));
  prof_path(name, path);
  fp = fopen(path, "w");
  if (!fp) return 0;
  fputs(buf, fp);
  fclose(fp);
  prof_clean_sig = prof_sig(dlg);
  return 1;
}

static void prof_read_pads(const char *s, padmask_t *v, int n)
{
  int i;
  for (i = 0; i < n && *s; i++)
  {
    v[i] = pad_mask_from_text(s, &s);
    if (*s == ',') s++;
  }
}

static void prof_read_ints(const char *s, int *v, int n)
{
  int i;
  for (i = 0; i < n && *s; i++)
  {
    v[i] = (int)strtol(s, (char **)&s, 10);
    if (*s == ',') s++;
  }
}

/* --profile NAME on the command line: the controls profile is put into the settings without the Controls window. 1 when the profile was found. */
int gui_apply_profile(const char *name)
{
  char path[GUI_PATH_LEN], line[600];
  FILE *fp;

  prof_path(name, path);
  fp = fopen(path, "r");
  if (!fp) return 0;
  while (fgets(line, sizeof(line), fp))
  {
    char *v = strchr(line, '='), *e;
    int p;
    if (line[0] == '#' || !v) continue;
    *v++ = '\0';
    for (e = v + lstrlenA(v); e > v && (e[-1] == '\n' || e[-1] == '\r'); ) *--e = '\0';
    if (!lstrcmpA(line, "turbo_speed")) gui.turbo_rate = atoi(v) < 0 || atoi(v) > 4 ? 2 : atoi(v);
    else if (!lstrcmpA(line, "turbo_rate")) gui.turbo_rate = atoi(v) == 3 ? 4 : atoi(v) & 3;
    else if (!lstrcmpA(line, "combos")) lstrcpynA(gui.combo_text, v, sizeof(gui.combo_text));
    else if (line[0] == 'p' && line[1] >= '0' && line[1] < '0' + GUI_PLAYERS && line[2] == '.')
    {
      p = line[1] - '0';
      if (!lstrcmpA(line + 3, "padtype")) config.input[p].padtype = (uint8)atoi(v);
      else if (!lstrcmpA(line + 3, "deadzone")) gui.deadzone[p] = atoi(v) < 0 ? 0 : (atoi(v) > 100 ? 100 : atoi(v));
      else if (!lstrcmpA(line + 3, "turbo")) gui.pad[p].turbo = (unsigned)strtoul(v, NULL, 10);
      else if (!lstrcmpA(line + 3, "key")) prof_read_ints(v, gui.pad[p].key, PAD_KEYS);
      else if (!lstrcmpA(line + 3, "button")) prof_read_pads(v, gui.pad[p].button, PAD_KEYS);
      else if (!lstrcmpA(line + 3, "key2")) prof_read_ints(v, gui.pad[p].key2, PAD_KEYS);
      else if (!lstrcmpA(line + 3, "button2")) prof_read_pads(v, gui.pad[p].button2, PAD_KEYS);
    }
  }
  fclose(fp);
  return 1;
}

/****************************************************************************
 * Controls of one game: Input > Per-Game Controls keeps the controls the game is played with in Profiles\<game name>.cfg (the format of a
 * profile). While such a game runs the settings are those of the file, the program's own are kept aside (and are the ones written to the settings
 * file); when the game is closed, what was changed in the meantime goes back into the file and the program's own come back.
 ****************************************************************************/

typedef struct
{
  t_pad_map pad[GUI_PLAYERS];
  int       deadzone[GUI_PLAYERS];
  int       turbo_rate;
  uint8     padtype[GUI_PLAYERS];
  char      combo[512];
} ctl_set_t;

static ctl_set_t pg_saved;            /* the program's own controls while a game's are in use */
static int       pg_on;
static char      pg_name[96];

static void ctl_get(ctl_set_t *c)
{
  int p;
  for (p = 0; p < GUI_PLAYERS; p++) { c->pad[p] = gui.pad[p]; c->deadzone[p] = gui.deadzone[p]; c->padtype[p] = config.input[p].padtype; }
  c->turbo_rate = gui.turbo_rate;
  lstrcpynA(c->combo, gui.combo_text, sizeof(c->combo));
}

static void ctl_put(const ctl_set_t *c)
{
  int p;
  for (p = 0; p < GUI_PLAYERS; p++) { gui.pad[p] = c->pad[p]; gui.deadzone[p] = c->deadzone[p]; config.input[p].padtype = c->padtype[p]; }
  gui.turbo_rate = c->turbo_rate;
  lstrcpynA(gui.combo_text, c->combo, sizeof(gui.combo_text));
}

/* The controls as they are now, as the text of a profile. */
static void prof_text_now(char *out, int len)
{
  char t[96], k[16];
  int p;

  out[0] = '\0';
  prof_put(out, len, "# FinalBurn Neo EX controls profile\n");
  wsprintfA(t, "turbo_speed=%d\n", gui.turbo_rate);
  prof_put(out, len, t);
  for (p = 0; p < GUI_PLAYERS; p++)
  {
    wsprintfA(t, "p%d.padtype=%d\np%d.deadzone=%d\np%d.turbo=%u\n", p, (int)config.input[p].padtype, p, gui.deadzone[p], p, gui.pad[p].turbo);
    prof_put(out, len, t);
    wsprintfA(k, "p%d.key", p);    prof_add_ints(out, len, k, gui.pad[p].key, PAD_KEYS);
    wsprintfA(k, "p%d.button", p); prof_add_pads(out, len, k, gui.pad[p].button, PAD_KEYS);
    wsprintfA(k, "p%d.key2", p);    prof_add_ints(out, len, k, gui.pad[p].key2, PAD_KEYS);
    wsprintfA(k, "p%d.button2", p); prof_add_pads(out, len, k, gui.pad[p].button2, PAD_KEYS);
  }
  prof_put(out, len, "combos="); prof_put(out, len, gui.combo_text); prof_put(out, len, "\n");
}

/* The name of a game's controls file: the game's full name without its (...) and [...] tags, and without what a file name cannot hold ("Metal Slug - Super
   Vehicle/001" is "Metal Slug - Super Vehicle-001"); the set's own name when the list does not know the game. Short enough to show in the Profile list. The file
   an earlier build made (game-<set>.cfg) is renamed to it. */
static void pg_make_name(const char *set, char *out, int len)
{
  char full[240], hw[8], tmp[240];
  int o = 0, depth = 0, i;
  const char *path = emu_rom_path();

  full[0] = '\0';
  if (path && path[0]) browser_game_name_for_path(path, full, (int)sizeof(full), hw, (int)sizeof(hw));
  for (i = 0; full[i] && o < (int)sizeof(tmp) - 1; i++)
  {
    char c = full[i];
    if (c == '(' || c == '[') { depth++; continue; }
    if ((c == ')' || c == ']') && depth > 0) { depth--; continue; }
    if (depth) continue;
    if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || (unsigned char)c < 32) c = '-';
    if (c == ' ' && (o == 0 || tmp[o - 1] == ' ')) continue;
    tmp[o++] = c;
  }
  while (o > 0 && (tmp[o - 1] == ' ' || tmp[o - 1] == '.' || tmp[o - 1] == '-')) o--;
  tmp[o] = '\0';
  if (!tmp[0]) lstrcpynA(tmp, set, sizeof(tmp));
  if (len > 63) len = 63;                           /* (the Profile list keeps 63 characters of a name) */
  lstrcpynA(out, tmp, len + 1);
  {
    int n = lstrlenA(out);
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '.')) out[--n] = '\0';
  }
  {                                                 /* the file of an earlier build */
    char oldn[96], oldp[GUI_PATH_LEN], newp[GUI_PATH_LEN];

    wsprintfA(oldn, "game-%.80s", set);
    prof_path(oldn, oldp);
    prof_path(out, newp);
    if (GetFileAttributesA(oldp) != INVALID_FILE_ATTRIBUTES && GetFileAttributesA(newp) == INVALID_FILE_ATTRIBUTES) MoveFileA(oldp, newp);
  }
}

static void pg_write(void)
{
  char path[GUI_PATH_LEN], text[PROF_TEXT_MAX];
  FILE *fp;

  prof_path(pg_name, path);
  prof_text_now(text, (int)sizeof(text));
  fp = fopen(path, "w");
  if (fp) { fputs(text, fp); fclose(fp); }
}

int gui_pergame_active(void) { return pg_on; }

/* A game was started: its own controls are used when it has any. */
void gui_pergame_begin(const char *set)
{
  char path[GUI_PATH_LEN];

  pg_on = 0;
  if (!set || !set[0]) return;
  pg_make_name(set, pg_name, (int)sizeof(pg_name));
  prof_path(pg_name, path);
  if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return;
  ctl_get(&pg_saved);
  if (gui_apply_profile(pg_name)) { pg_on = 1; gui_log("Controls: this game has its own (%s)", pg_name); }
  else ctl_put(&pg_saved);
}

/* The game was closed: its controls are kept, the program's own come back. */
void gui_pergame_end(void)
{
  if (!pg_on) return;
  pg_write();
  ctl_put(&pg_saved);
  pg_on = 0;
}

/* Input > Per-Game Controls: on (the controls now are the game's, and the program's are kept aside) or off (the game's file is deleted). */
void gui_pergame_toggle(const char *set)
{
  char path[GUI_PATH_LEN];

  if (pg_on)
  {
    prof_path(pg_name, path);
    DeleteFileA(path);
    ctl_put(&pg_saved);
    pg_on = 0;
    gui_notify("This game uses the program's controls again");
    return;
  }
  if (!set || !set[0]) return;
  pg_make_name(set, pg_name, (int)sizeof(pg_name));
  ctl_get(&pg_saved);
  pg_on = 1;
  pg_write();
  gui_notify("This game has its own controls now (change them in Input > Controls)");
}

/* config_save() writes the program's own controls, not those of the game that is running: swapped before and after. */
void gui_pergame_swap(void)
{
  ctl_set_t now;

  if (!pg_on) return;
  ctl_get(&now);
  ctl_put(&pg_saved);
  pg_saved = now;
}

static int prof_load(HWND dlg, const char *name)
{
  char path[GUI_PATH_LEN], line[600], combos[512];
  FILE *fp;
  int have_combos = 0, p;

  prof_path(name, path);
  fp = fopen(path, "r");
  if (!fp) return 0;
  combos[0] = '\0';
  input_read_controls(dlg);
  inp.other[inp.player].map = inp.map;
  inp.other[inp.player].padtype = inp.padtype;
  inp.other[inp.player].deadzone = inp.deadzone;

  while (fgets(line, sizeof(line), fp))
  {
    char *v = strchr(line, '='), *e;
    if (line[0] == '#' || !v) continue;
    *v++ = '\0';
    for (e = v + lstrlenA(v); e > v && (e[-1] == '\n' || e[-1] == '\r'); ) *--e = '\0';
    if (!lstrcmpA(line, "turbo_speed")) SendDlgItemMessage(dlg, IDC_INPUT_TURBORATE, CB_SETCURSEL, (WPARAM)(atoi(v) < 0 || atoi(v) > 4 ? 2 : atoi(v)), 0);
    else if (!lstrcmpA(line, "turbo_rate")) SendDlgItemMessage(dlg, IDC_INPUT_TURBORATE, CB_SETCURSEL, (WPARAM)(atoi(v) == 3 ? 4 : atoi(v) & 3), 0);      /* (a profile saved with four speeds) */
    else if (!lstrcmpA(line, "combos")) { lstrcpynA(combos, v, sizeof(combos)); have_combos = 1; }
    else if (line[0] == 'p' && line[1] >= '0' && line[1] < '0' + GUI_PLAYERS && line[2] == '.')
    {
      p = line[1] - '0';
      if (!lstrcmpA(line + 3, "padtype")) inp.other[p].padtype = (uint8)atoi(v);
      else if (!lstrcmpA(line + 3, "deadzone")) inp.other[p].deadzone = atoi(v) < 0 ? 0 : (atoi(v) > 100 ? 100 : atoi(v));
      else if (!lstrcmpA(line + 3, "turbo")) inp.other[p].map.turbo = (unsigned)strtoul(v, NULL, 10);
      else if (!lstrcmpA(line + 3, "key")) prof_read_ints(v, inp.other[p].map.key, PAD_KEYS);
      else if (!lstrcmpA(line + 3, "button")) prof_read_pads(v, inp.other[p].map.button, PAD_KEYS);
      else if (!lstrcmpA(line + 3, "key2")) prof_read_ints(v, inp.other[p].map.key2, PAD_KEYS);
      else if (!lstrcmpA(line + 3, "button2")) prof_read_pads(v, inp.other[p].map.button2, PAD_KEYS);
    }
  }
  fclose(fp);

  /* the showing player's working copy follows (its device stays as chosen in the window) */
  {
    int dev = inp.map.device;
    char joy[64];
    lstrcpynA(joy, inp.map.joy_name, sizeof(joy));
    inp.map = inp.other[inp.player].map;
    inp.map.device = dev;
    lstrcpynA(inp.map.joy_name, joy, sizeof(inp.map.joy_name));
    inp.padtype = inp.other[inp.player].padtype;
    inp.deadzone = inp.other[inp.player].deadzone;
    inp.other[inp.player].map = inp.map;
  }
  input_load_controls(dlg);
  input_fill_list(dlg);
  if (have_combos)
  {
    cb_parse(combos);
    cb_sel = -1;
    cb_fill_list(dlg, cb_n ? 0 : -1);
    if (cb_n) cb_show(dlg, 0); else cb_update_bind(dlg);
  }
  prof_clean_sig = prof_sig(dlg);
  return 1;
}

/* No combos (the default). */
/* The default buttons follow the picture: while a player's six fire buttons are still one of the three sets of defaults (the Standard one, the Neo Geo and Capcom one, the
   Sega one) they are put in the set of the picture that is shown (`lay`, as input_layout() gives it). Buttons a player set by hand are never touched. */
static void input_follow_map(t_pad_map *m, int lay)
{
  static const int face[6] = { PAD_A, PAD_B, PAD_C, PAD_X, PAD_Y, PAD_Z };
  padmask_t set[5][PAD_KEYS], *target;
  int v, k, match = -1;

  gui_input_default_buttons(m->device, set[0]);                  /* the Standard layout's */
  memcpy(set[1], set[0], sizeof(set[0])); gui_input_layout_buttons(4, set[1]);     /* Neo Geo (AB and CD with no button) */
  memcpy(set[2], set[0], sizeof(set[0])); gui_input_layout_buttons(7, set[2]);     /* Sega */
  memcpy(set[3], set[0], sizeof(set[0])); gui_input_layout_buttons(6, set[3]);     /* Capcom */
  memcpy(set[4], set[0], sizeof(set[0])); gui_input_layout_buttons(8, set[4]);     /* Atomiswave (A B C D as Neo Geo, E on the Right Bumper) */
  for (v = 0; v < 5 && match < 0; v++)
  {
    for (k = 0; k < 6; k++) if (m->button[face[k]] != set[v][face[k]]) break;
    if (k == 6) match = v;
  }
  if (match >= 0)                                                /* (else set by hand) */
  {
    target = lay == 4 ? set[1] : lay == 8 ? set[4] : lay == 6 ? set[3] : lay == 7 ? set[2] : set[0];
    for (k = 0; k < 6; k++) m->button[face[k]] = target[face[k]];
  }

  /* The keyboard keys of the fire buttons (Player 1's defaults, the numeric keypad) follow the picture the same way. */
  {
    static const int lays[4] = { 0, 4, 6, 8 };                   /* (6 and 7 have the same keys; 8 is the Atomiswave one: Neo Geo's and Numpad 3 for E) */
    int keyset[4][PAD_KEYS], kmatch = -1, tl = lay == 8 ? 3 : lay == 4 ? 1 : (lay == 6 || lay == 7) ? 2 : 0;

    for (v = 0; v < 4; v++) { memcpy(keyset[v], m->key, sizeof(keyset[v])); gui_input_default_keys(lays[v], keyset[v]); }
    for (v = 0; v < 4 && kmatch < 0; v++)
    {
      for (k = PAD_A; k <= PAD_Z; k++) if (m->key[k] != keyset[v][k]) break;
      if (k > PAD_Z && m->key[PAD_G] == keyset[v][PAD_G] && m->key[PAD_H] == keyset[v][PAD_H]) kmatch = v;
    }
    if (kmatch >= 0)
      for (k = PAD_A; k <= PAD_H; k++) m->key[k] = keyset[tl][k];
  }
}

/* The same for every player of the settings (called when a game has started: its picture decides). */
void gui_input_layout_follow(void)
{
  int p, lay = input_layout();

  for (p = 0; p < GUI_PLAYERS; p++) input_follow_map(&gui.pad[p], lay);
}

static void input_restore_combos(HWND dlg)
{
  ZeroMemory(cb_items, sizeof(cb_items));
  cb_n = 12;
  cb_sel = -1;
  cb_show(dlg, 0);              /* the first row is picked again, as when the tab opens (with none picked the buttons would be grayed) */
}

/* Puts the keys, buttons, pad types, deadzones, turbo rate and combos back to their defaults: of both players (and the turbo
   rate and the combos), or of one player only. */
static void input_restore_defaults(HWND dlg, int which)      /* which: -1 both players and the combos, 0 or 1 only that player */
{
  /* set_config_defaults() resets everything: the frontend settings, the emulation settings (config) and the port devices
     (input.system). Only the controls are wanted here, so the rest is put back. */
  t_gui_config saved_gui = gui;
  t_config     saved_cfg = config;
  int p;

  set_config_defaults();
  for (p = 0; p < GUI_PLAYERS; p++)
  {
    int dev = inp.other[p].map.device;
    char joy[64];
    if (which >= 0 && p != which) continue;
    lstrcpynA(joy, inp.other[p].map.joy_name, sizeof(joy));
    inp.other[p].map = gui.pad[p];
    inp.other[p].map.device = dev;                      /* which gamepad each player uses is not part of it */
    lstrcpynA(inp.other[p].map.joy_name, joy, sizeof(inp.other[p].map.joy_name));
    inp.other[p].padtype = config.input[p].padtype;
    inp.other[p].deadzone = gui.deadzone[p];
  }
  if (which < 0 || which == inp.player)         /* the tab that is showing follows */
  {
    int dev = inp.map.device;
    char joy[64];
    lstrcpynA(joy, inp.map.joy_name, sizeof(joy));
    inp.map = inp.other[inp.player].map;
    inp.map.device = dev;
    lstrcpynA(inp.map.joy_name, joy, sizeof(inp.map.joy_name));
    inp.padtype = inp.other[inp.player].padtype;
    inp.deadzone = inp.other[inp.player].deadzone;
  }

  gui = saved_gui;
  config = saved_cfg;
  if (which < 0 || which == inp.player)
  {
    input_load_controls(dlg);
    input_fill_list(dlg);
  }
  SendDlgItemMessage(dlg, IDC_INPUT_TURBORATE, CB_SETCURSEL, 2, 0);   /* Turbo Rate back to Medium (it is on the tab of each player) */
  if (which < 0) input_restore_combos(dlg);
}

/* Fills the Profile drop-down and puts `select` (or nothing) in its box. */
static void prof_refresh(HWND dlg, const char *select)
{
  char names[PROF_MAX][64];
  int n = prof_list(names, PROF_MAX), i;
  HWND c = GetDlgItem(dlg, IDC_INPUT_PROFILES);

  prof_any = n > 0;
  SendMessage(c, CB_RESETCONTENT, 0, 0);
  for (i = 0; i < n; i++) SendMessageA(c, CB_ADDSTRING, 0, (LPARAM)names[i]);      /* only the saved profiles: the list is empty when there are none */
  SetWindowTextA(c, select && select[0] ? select : "");
  lstrcpynA(prof_active, select ? select : "", sizeof(prof_active));
  prof_update_buttons(dlg, NULL);
}

static int prof_exists(const char *name)
{
  char path[GUI_PATH_LEN];
  prof_path(name, path);
  return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static void prof_command(HWND dlg, int id, int code)
{
  char name[64];

  if (id == IDC_INPUT_PROFILES)
  {
    if (code == CBN_EDITCHANGE) prof_update_buttons(dlg, NULL);
    else if (code == CBN_SELCHANGE)
    {
      int sel = (int)SendDlgItemMessage(dlg, IDC_INPUT_PROFILES, CB_GETCURSEL, 0, 0);
      name[0] = '\0';
      if (sel >= 0) SendDlgItemMessageA(dlg, IDC_INPUT_PROFILES, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)name);
      prof_update_buttons(dlg, name);      /* (the box itself still shows the old text at this moment) */
    }
    return;
  }
  if (code != BN_CLICKED) return;
  prof_text(dlg, name, sizeof(name));

  if (id == IDC_INPUT_PROFLOAD)
  {
    if (prof_exists(name) && prof_load(dlg, name))
    {
      char msg[128];
      lstrcpynA(prof_active, name, sizeof(prof_active));
      wsprintfA(msg, "Profile \"%s\" loaded. Press OK to keep it.", name);
      SetDlgItemTextA(dlg, IDC_INPUT_HINT, msg);
      prof_update_buttons(dlg, NULL);
    }
    else SetDlgItemTextA(dlg, IDC_INPUT_HINT, "Could not read that profile.");
  }
  else if (id == IDC_INPUT_PROFNEW && name[0] && !prof_exists(name))
  {
    /* a new profile from what the window holds now, under the name typed in the box */
    SetDlgItemTextA(dlg, IDC_INPUT_HINT, prof_save(dlg, name) ? "New profile saved." : "Could not save the profile.");
    prof_refresh(dlg, name);
  }
  else if (id == IDC_INPUT_PROFSAVE && prof_active[0])
  {
    /* The loaded profile is saved; with another name in the box it is renamed to it (after asking). */
    if (lstrcmpiA(name, prof_active))
    {
      char q[256], from[GUI_PATH_LEN], to[GUI_PATH_LEN];
      if (!name[0] || prof_exists(name)) return;
      wsprintfA(q, "Rename \"%s\" to \"%s\" and save it?", prof_active, name);
      if (MessageBoxA(dlg, q, "Controls Profile", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
      prof_path(prof_active, from);
      prof_path(name, to);
      if (!MoveFileA(from, to)) { SetDlgItemTextA(dlg, IDC_INPUT_HINT, "Could not rename the profile."); return; }
    }
    SetDlgItemTextA(dlg, IDC_INPUT_HINT, prof_save(dlg, name) ? "Profile saved." : "Could not save the profile.");
    prof_refresh(dlg, name);
  }
  else if (id == IDC_INPUT_PROFDELETE && name[0] && prof_exists(name))
  {
    char path[GUI_PATH_LEN];
    if (MessageBoxA(dlg, "Delete this profile?", "Controls Profile", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    prof_path(name, path);
    DeleteFileA(path);
    SetDlgItemTextA(dlg, IDC_INPUT_HINT, "Profile deleted.");
    prof_refresh(dlg, NULL);
  }
}

/* With no saved profile there is nothing to drop down: the arrow and the keys that open the list do nothing. */
static LRESULT CALLBACK prof_combo_proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref)
{
  (void)id; (void)ref;
  if (!prof_any)
  {
    if (m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK)
    {
      RECT rc;
      GetClientRect(h, &rc);
      if ((short)LOWORD(l) > rc.right - IS(26)) return 0;        /* the arrow */
    }
    else if (m == CB_SHOWDROPDOWN && w) return 0;
    else if ((m == WM_KEYDOWN || m == WM_SYSKEYDOWN) && (w == VK_F4 || (w == VK_DOWN && (GetKeyState(VK_MENU) & 0x8000)))) return 0;
  }
  if (m == WM_NCDESTROY) RemoveWindowSubclass(h, prof_combo_proc, 78);
  return DefSubclassProc(h, m, w, l);
}

/* Enter in the Profile box saves (or, when there is nothing to save, loads) instead of pressing OK. */
static LRESULT CALLBACK prof_edit_proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref)
{
  HWND dlg = (HWND)ref;
  (void)id;
  if (m == WM_GETDLGCODE)
  {
    MSG *msg = (MSG *)l;
    if (msg && msg->message == WM_KEYDOWN && msg->wParam == VK_RETURN) return DLGC_WANTMESSAGE | DLGC_WANTALLKEYS;
  }
  else if (m == WM_KEYDOWN && w == VK_RETURN)
  {
    int btn = IsWindowEnabled(GetDlgItem(dlg, IDC_INPUT_PROFSAVE)) ? IDC_INPUT_PROFSAVE : IDC_INPUT_PROFLOAD;
    if (IsWindowEnabled(GetDlgItem(dlg, btn))) PostMessage(dlg, WM_COMMAND, MAKEWPARAM(btn, BN_CLICKED), (LPARAM)GetDlgItem(dlg, btn));
    return 0;
  }
  else if (m == WM_CHAR && w == VK_RETURN) return 0;
  else if (m == WM_NCDESTROY) RemoveWindowSubclass(h, prof_edit_proc, 77);
  return DefSubclassProc(h, m, w, l);
}

/* One mapping: its name (painted) to the left of the button that shows what it is set to. */
static void input_cell(HWND dlg, int id, int x, int y, int lw, int bw, int bh)
{
  input_add_label(input_label_text(id), x - IS(10), y + (bh - IS(16)) / 2, lw - IS(5) + IS(10), IS(16), DT_RIGHT);       /* (room to the left too: "Down:" must not be cut) */
  input_make(dlg, "BUTTON", "", WS_TABSTOP | BS_PUSHBUTTON | BS_MULTILINE, x + lw, y, bw, bh, IDC_INPUT_LABEL_BASE + id);
}

/* The whole window is built here: the controls laid out in titled frames (the D-pad with its deadzone, Start and Coin,
   the six buttons with their Turbo ticks) around the controller picture, and an Extras tab for the combos. */
static void input_build(HWND dlg)
{
  static const char *const player_tabs[] = { "Player 1", "Player 2", "Player 3", "Player 4", "Player 5", "Player 6", "Extras" };
  int M = IS(14), th = settings_tab_height() * (gui.large_ui ? 121 : 100) / 100;
  int LW = IS(264), PW = gui.large_ui ? IS(330) : DPIS(360), RW = gui.large_ui ? IS(470) : IS(436), gap = IS(10), FH = IS(282);
  int fbw = gui.large_ui ? IS(80) : IS(70), fpitch = gui.large_ui ? IS(116) : IS(106);          /* a fire button, and the step from one to the next ("(Unassigned)" has to stay on one line in the bigger text) */
  int cw = M + LW + gap + PW + gap + RW + M;
  int bh = IS(28);
  int y0 = th + M, yT = y0 + IS(42), y, picw, pich, picx, picy, rx;
  RECT rc, wr;
  HWND tab;
  DWORD style = (DWORD)GetWindowLongPtr(dlg, GWL_STYLE), ex = (DWORD)GetWindowLongPtr(dlg, GWL_EXSTYLE);

  if (!inp.font)
  {
    LOGFONTA lf;
    if (GetObjectA((HFONT)SendMessage(dlg, WM_GETFONT, 0, 0), sizeof(lf), &lf))
    {
      /* The Large interface already makes the dialog font bigger; scaling it again looked heavy, so it is used as is. */
      if (!gui.large_ui) lf.lfHeight = lf.lfHeight * 110 / 100;
      lf.lfWeight = FW_NORMAL;
      lf.lfWidth = 0;
      inp.font = CreateFontIndirectA(&lf);
      if (inp.font) SendMessage(dlg, WM_SETFONT, (WPARAM)inp.font, FALSE);
    }
  }
  inp.labels = 0;
  settings_register_classes();
  tab = input_make(dlg, "FBNSettingsTabs", "", WS_TABSTOP, 0, 0, cw, th, IDC_INPUT_TAB);
  settings_set_tabs(tab, player_tabs, GUI_PLAYERS + 1);
  SetWindowLongPtr(tab, GWLP_USERDATA, inp.player);

  /* The Extras tab: the combos (cb_build); shown only on that tab. */
  SetRectEmpty(&cb_frame[1]);
  cb_build(dlg, M, y0 + IS(92), cw);

  input_make(dlg, "STATIC", "Input Devices:", SS_LEFT, M, y0 + IS(4), IS(88), IS(16), IDC_INPUT_DEVICELABEL);
  input_make(dlg, "COMBOBOX", "", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP,
             M + IS(92), y0, IS(230), IS(220), IDC_INPUT_DEVICE);
  {
    /* A refresh arrow instead of a word. */
    static HFONT sym;
    HWND rb = input_make(dlg, "BUTTON", "", WS_TABSTOP | BS_PUSHBUTTON, M + IS(92) + IS(238), y0 - IS(1), IS(32), IS(24), IDC_INPUT_REFRESH);
    if (!sym) sym = CreateFontW(-IS(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI Symbol");
    SetWindowTextW(rb, L"\x21BB");
    if (sym) SendMessage(rb, WM_SETFONT, (WPARAM)sym, TRUE);
    {
      /* level with the Input Devices drop-down, same height */
      RECT cr;
      POINT p0;
      HWND combo = GetDlgItem(dlg, IDC_INPUT_DEVICE);
      if (combo && GetWindowRect(combo, &cr))
      {
        p0.x = cr.left; p0.y = cr.top;
        ScreenToClient(dlg, &p0);
        MoveWindow(rb, M + IS(92) + IS(238), p0.y, IS(32), cr.bottom - cr.top, TRUE);
      }
    }
  }
  /* The right column starts with the Controller Model and the Profile (box and buttons), as wide as the frame under them. */
  rx = M + LW + gap + PW + gap;
  {
    int pbw = (RW - 3 * IS(6)) / 4, pgap = IS(6);
    input_make(dlg, "STATIC", "Profile:", SS_LEFT, rx, y0 + IS(4), IS(52), IS(18), IDC_INPUT_PROFLABEL);
    input_make(dlg, "COMBOBOX", "", CBS_DROPDOWN | CBS_AUTOHSCROLL | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, rx + IS(56), y0, RW - IS(56), IS(220), IDC_INPUT_PROFILES);
    input_make(dlg, "BUTTON", "&Load", WS_TABSTOP | BS_PUSHBUTTON, rx, y0 + IS(30), pbw, IS(24), IDC_INPUT_PROFLOAD);
    input_make(dlg, "BUTTON", "&New", WS_TABSTOP | BS_PUSHBUTTON, rx + pbw + pgap, y0 + IS(30), pbw, IS(24), IDC_INPUT_PROFNEW);
    input_make(dlg, "BUTTON", "&Save", WS_TABSTOP | BS_PUSHBUTTON, rx + 2 * (pbw + pgap), y0 + IS(30), pbw, IS(24), IDC_INPUT_PROFSAVE);
    input_make(dlg, "BUTTON", "&Delete", WS_TABSTOP | BS_PUSHBUTTON, rx + 3 * (pbw + pgap), y0 + IS(30), pbw, IS(24), IDC_INPUT_PROFDELETE);
    prof_refresh(dlg, NULL);
    {
      COMBOBOXINFO cbi;
      cbi.cbSize = sizeof(cbi);
      if (GetComboBoxInfo(GetDlgItem(dlg, IDC_INPUT_PROFILES), &cbi) && cbi.hwndItem) SetWindowSubclass(cbi.hwndItem, prof_edit_proc, 77, (DWORD_PTR)dlg);
      SetWindowSubclass(GetDlgItem(dlg, IDC_INPUT_PROFILES), prof_combo_proc, 78, 0);
    }
  }

  /* Left: the D-pad (a diamond) with the stick's deadzone, and Start and Mode. */
  SetRect(&pad_frame[0], M, yT, M + LW, yT + IS(212));
  SetRect(&pad_frame[1], M, yT + IS(220), M + LW, yT + FH);
  {
    int dlw = IS(34), dbw = IS(86), cwid = dlw + dbw, ty = yT + IS(26);       /* the four buttons are alike; wide enough for "D-Pad Down /" on the first of two lines */
    int dbh = IS(40), dpitch = IS(42);      /* these four are a little taller: "D-Pad Right / LS Right" is two lines */
    int midud = M + (LW - cwid) / 2;        /* Up and Down in the middle, over each other */
    input_cell(dlg, PAD_UP,    midud, ty, dlw, dbw, dbh);
    input_cell(dlg, PAD_LEFT,  M + IS(8), ty + dpitch, dlw, dbw, dbh);
    input_cell(dlg, PAD_RIGHT, M + LW - IS(8) - cwid, ty + dpitch, dlw, dbw, dbh);
    input_cell(dlg, PAD_DOWN,  midud, ty + 2 * dpitch, dlw, dbw, dbh);

    y = ty + 2 * dpitch + dbh + IS(4);
    input_make(dlg, "STATIC", "Deadzone:", SS_LEFT, M + IS(12), y + IS(4), IS(68), IS(16), IDC_INPUT_DEADZONE_LABEL);
    input_make(dlg, "msctls_trackbar32", "", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, M + IS(80), y, IS(122), IS(24), IDC_INPUT_DEADZONE);
    input_make(dlg, "STATIC", "", SS_LEFT, M + IS(206), y + IS(4), IS(42), IS(16), IDC_INPUT_DEADZONE_TEXT);
    {
      /* SOCD: what a game does when two opposite directions are held. FinalBurn Neo has one setting for all the players, so every player tab shows the same. */
      static const char *const socd[7] = { "Off", "Neutral (Both Cancel)", "Last Input (4 Way)", "Last Input (8 Way)", "First Input", "Up Over Down", "Down Over Up" };
      HWND sc;
      int k;

      input_make(dlg, "STATIC", "SOCD:", SS_LEFT, M + IS(12), y + IS(34), IS(44), IS(16), IDC_INPUT_SOCDLABEL);
      sc = input_make(dlg, "COMBOBOX", "", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, M + IS(58), y + IS(30), LW - IS(58) - IS(14), IS(160), IDC_INPUT_SOCD);
      for (k = 0; k < 7; k++) SendMessageA(sc, CB_ADDSTRING, 0, (LPARAM)socd[k]);
      SendMessage(sc, CB_SETCURSEL, (WPARAM)(gui.socd < 0 || gui.socd > 6 ? 3 : gui.socd), 0);
    }

    ty = yT + IS(220) + (yT + FH - (yT + IS(220)) - bh) / 2;          /* the buttons level between the top line of the frame and its bottom line */
    {
      /* Start and Coin as the layout sent shows them: the buttons 60 and 176 units from the frame's left edge, 66 wide, their names hanging to the left of each (the group is level in the frame: 28 units each side). */
      int sbw = IS(74), slw = IS(30);                               /* (wide enough for "(Unassigned)" on one line) */
      input_cell(dlg, PAD_START, M + IS(26),  ty, slw, sbw, bh);
      input_cell(dlg, PAD_MODE,  M + IS(142), ty, slw, sbw, bh);
    }
  }

  /* Right: B3 B4 B6 B8 over B1 B2 B5 B7 (the core's columns), each with its Turbo tick under it, and the turbo rate. */
  SetRect(&pad_frame[2], rx, y0 + IS(76), rx + RW, yT + FH - IS(16));      /* (the whole frame 16 up, as in the picture the author sent) */
  {
    static const int face[2][4] = { { PAD_X, PAD_Y, PAD_Z, PAD_H }, { PAD_A, PAD_B, PAD_C, PAD_G } };      /* the core's own columns: B3 B4 B6 B8 over B1 B2 B5 B7 */
    int r, c;
    for (r = 0; r < 2; r++)
      for (c = 0; c < 4; c++)
      {
        int id = face[r][c], x = rx + IS(12) + c * fpitch, by = y0 + IS(76) + IS(26) + r * IS(62);
        facegrid.lab[id] = inp.labels;
        input_cell(dlg, id, x, by, IS(24), fbw, bh);
        input_make(dlg, "BUTTON", "Turbo", WS_TABSTOP | BS_AUTOCHECKBOX, x + IS(24) + (fbw - IS(66)) / 2, by + bh + IS(4), IS(66), IS(20), IDC_INPUT_TURBO_BASE + id);   /* centered under its button */
      }
    facegrid.rx = rx; facegrid.by0 = y0 + IS(76) + IS(26); facegrid.fpitch = fpitch; facegrid.fbw = fbw; facegrid.bh = bh; facegrid.ready = 1;
    input_place_face(dlg);                        /* (the order of the picture that is shown) */
    y = yT + IS(220) + (FH - IS(220) - IS(24)) / 2 - IS(22);          /* the Turbo Rate row low in the frame, a little above the level of Start and Coin of the System frame (a combo box is IS(24) high) */
    input_make(dlg, "STATIC", "Turbo Rate:", SS_LEFT, rx + IS(12), y + IS(4), IS(72), IS(16), IDC_INPUT_TURBORATE_LABEL);
    input_make(dlg, "COMBOBOX", "", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, rx + IS(88), y, IS(110), IS(160), IDC_INPUT_TURBORATE);
    {
      HWND tr = GetDlgItem(dlg, IDC_INPUT_TURBORATE);
      SendMessageA(tr, CB_ADDSTRING, 0, (LPARAM)"Slower");
      SendMessageA(tr, CB_ADDSTRING, 0, (LPARAM)"Slow");
      SendMessageA(tr, CB_ADDSTRING, 0, (LPARAM)"Medium");
      SendMessageA(tr, CB_ADDSTRING, 0, (LPARAM)"Fast");
      SendMessageA(tr, CB_ADDSTRING, 0, (LPARAM)"Faster");
      SendMessage(tr, CB_SETCURSEL, (WPARAM)(gui.turbo_rate < 0 || gui.turbo_rate > 4 ? 2 : gui.turbo_rate), 0);
    }
  }

  /* The controller picture, between the two columns. */
  picw = PW;
  pich = picw * 206 / 400;
  picx = M + LW + gap;
  picy = yT + (FH - pich) / 2;
  SetRect(&inp.pic, picx, picy, picx + picw, picy + pich);
  input_set_picture(picw, pich, input_layout());
  input_place_face(dlg);                        /* (the Buttons frame in the order of this picture) */
  {
    /* Under the picture: which layout it shows (the colors of its buttons). */
    int ly = picy + pich + IS(10), lw = IS(54);
    HWND lc;

    input_make(dlg, "STATIC", "Layout:", SS_LEFT, picx, ly + IS(4), lw, IS(16), IDC_INPUT_LAYOUTLABEL);
    lc = input_make(dlg, "COMBOBOX", "", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, picx + lw, ly, picw - lw < IS(220) ? picw - lw : IS(220), IS(130), IDC_INPUT_LAYOUT);
    input_make(dlg, "STATIC", "", SS_LEFT, picx, ly + IS(30), picw, IS(32), IDC_INPUT_NOTE);
    SendMessageA(lc, CB_ADDSTRING, 0, (LPARAM)"Automatic (follows the game)");
    SendMessageA(lc, CB_ADDSTRING, 0, (LPARAM)"Standard");
    SendMessageA(lc, CB_ADDSTRING, 0, (LPARAM)"4 Buttons (Neo Geo)");
    SendMessageA(lc, CB_ADDSTRING, 0, (LPARAM)"6 Buttons (Capcom)");
    SendMessageA(lc, CB_ADDSTRING, 0, (LPARAM)"6 Buttons (Sega)");
    SendMessageA(lc, CB_ADDSTRING, 0, (LPARAM)"5 Buttons (Atomiswave)");
    SendMessage(lc, CB_SETCURSEL, (WPARAM)(gui.pad_layout < 0 || gui.pad_layout > 5 ? 0 : gui.pad_layout), 0);
  }

  y = yT + FH + IS(12);

  /* The message line (profile messages, "press a key for ...", test mode): under the Profile row on the pad tabs, in the
     row of the OK button on the Extras tab, where the pad tabs' buttons are not. */
  SetRect(&hint_rc[0], M, y, cw - M, y + IS(18));
  input_make(dlg, "STATIC", INPUT_HINT_IDLE, SS_LEFT | SS_ENDELLIPSIS, M, y, cw - 2 * M, IS(18), IDC_INPUT_HINT);

  y += IS(26);
  SetRect(&hint_rc[1], M + IS(164), y + IS(3), cw - M - IS(190) - IS(132), y + IS(21));
  {
    input_make(dlg, "BUTTON", "Restore Defaults", WS_TABSTOP | BS_OWNERDRAW, M, y, IS(140), IS(24), IDC_INPUT_DEFAULTS);        /* drawn with an arrow: a list opens */
  }
  input_make(dlg, "BUTTON", "A&uto Assign...", WS_TABSTOP | BS_PUSHBUTTON, M + IS(164), y, IS(120), IS(24), IDC_INPUT_AUTOASSIGN);
  input_make(dlg, "BUTTON", "&Test Keys", WS_TABSTOP | BS_AUTOCHECKBOX, M + IS(164) + IS(298), y + IS(2), IS(100), IS(20), IDC_INPUT_TEST);
  input_make(dlg, "BUTTON", "Gamepad &Hotkeys...", WS_TABSTOP | BS_PUSHBUTTON, M + IS(164) + IS(128), y, IS(160), IS(24), IDC_INPUT_PADHK);
  input_make(dlg, "BUTTON", "OK", WS_TABSTOP | BS_DEFPUSHBUTTON, cw - M - IS(168), y, IS(80), IS(24), IDOK);
  input_make(dlg, "BUTTON", "Cancel", WS_TABSTOP | BS_PUSHBUTTON, cw - M - IS(80), y, IS(80), IS(24), IDCANCEL);

  {
    static const char *const how = " Click it, then press the key or gamepad button you want. Shift+click, or right-click and Set Second Key (or Button), gives it a second key or button. Right-click to set or clear it. B1 to B8 have a Turbo tick beside them.";
    static char map_tip[PAD_KEYS][512];
    static const char *const what[PAD_KEYS] =
    {
      "Joystick Up.", "Joystick Down.", "Joystick Left.", "Joystick Right.", "Button 1 (the game's first fire button).", "Button 2 (the second).", "Button 5.",
      "Button 3.", "Button 4.", "Button 6.",
      "The Start button.", "The Select button (the coin).", "Button 7.", "Button 8."
    };
    static const TipDef tips[] =
    {
      { IDC_INPUT_SOCD,     "SOCD:", "What a game does when Left and Right (or Up and Down) are held together, as in FinalBurn Neo: Off passes both, Neutral cancels both, Last Input lets the one pressed last win (4 or 8 way), First Input keeps the first, Up Over Down lets Up win (and Left/Right last input), Down Over Up the reverse. Mostly useful with a keyboard. One setting for all the players; the default is Last Input (8 Way)." },
      { IDC_INPUT_TAB,      NULL, "Switch between the six players and the Extras tab (combos)." },
      { IDC_INPUT_DEVICE,   "Input Devices:", "Which device controls this player: the keyboard only, a gamepad, or a joystick." },
      { IDC_INPUT_DEADZONE, "Deadzone:", "How far a thumbstick has to move off-center before it registers at all." },
      { IDC_INPUT_REFRESH, NULL, "Refresh: look for gamepads and joysticks again. This also happens by itself a moment after a pad is plugged in or out while this window is open." },
      { IDC_INPUT_TURBORATE, "Turbo Rate:", "How fast a Turbo button fires while it is held (tick the Turbo box beside a fire button, B1 to B8). Slower presses it 7.5 times a second, Slow 10, Medium 15 (the default), Fast 22.5 and Faster 20: Faster holds the button for two frames and lets go for one, because a game that wants a button held for two frames sees nothing of a one-frame press." },
      { IDC_INPUT_DEFAULTS, NULL, "This Tab puts the player (or the combos, on the Extras tab) that shows back to its defaults; All Tabs does it for every player and the combos. The Layout goes back to Automatic and SOCD to Last Input (8 Way). OK keeps the change." },
      { IDC_INPUT_AUTOASSIGN, NULL, "Go through the pad buttons one after another, pressing a key or button for each." },
      { IDC_INPUT_TEST, NULL, "Try your keys: while ticked, the keyboard no longer moves around or presses buttons in this window, so you can press Enter, Tab, Esc and the arrows and see the pad spots light." },
      { IDC_INPUT_PADHK, NULL, "Choose which gamepad button runs each shortcut: fast forward, rewind, save and load state, previous and next slot." },
      { IDC_INPUT_LAYOUT, "Layout:", "Which picture of the pad is shown (a running game with fewer buttons dims the ones it does not use): Automatic follows the running game, and is the standard picture when no game runs (four buttons for a Neo Geo game, six for a Capcom board, A B C X Y Z for a Mega Drive, five A B C D E for an Atomiswave game), or choose Standard, 4 Buttons (Neo Geo), 6 Buttons (Capcom), 6 Buttons (Sega) or 5 Buttons (Atomiswave). The colors and the names on the buttons of the picture change." },
      { IDC_INPUT_PROFILES, "Profile:", "A saved set of controls: both players' keys and buttons, deadzones, turbo buttons and rate, and the combos. Pick a saved profile from the list, or type a name for a new one. Restore Defaults puts the program's own controls back." },
      { IDC_INPUT_PROFLOAD, NULL, "Load the profile named in the box into this window (OK keeps it). Grayed when no profile is saved." },
      { IDC_INPUT_PROFNEW, NULL, "Make a new profile from this window's controls, under the name typed in the box." },
      { IDC_INPUT_PROFSAVE, NULL, "Save this window's controls into the loaded profile. If you typed another name in the box, it renames the loaded profile to it (it asks)." },
      { IDC_INPUT_PROFDELETE, NULL, "Delete the profile named in the box (it asks first)." },
      { IDC_CB_HELP,        NULL, "A short explanation of how to make a combo, with an example." },
      { IDC_CB_BIND,        "Trigger:", "The key or gamepad button that sets the combo off. Click here, then press it (Esc or a right click cancels). A letter or digit, F1-F12, Num0-Num9, Num+ Num- Num* Num/ Num., Space, an arrow key or an XInput pad button can be used." },
      { IDC_CB_PLAYER,      "Player:", "Whose buttons the selected combo presses: Player 1 or Player 2. Click to switch. A Player 2 combo shows as P2 in the list." },
      { IDC_CB_HOLDTIME,    "Hold:", "Click it after an action button to make that action Held: it stays down by itself once the trigger has been pressed, for the time you choose in the menu (or until you press that button yourself). Shown as Down(Hold 1.0s)." },
      { IDC_CB_PAUSE,       "Pause:", "Click it between two action buttons to wait before the next action starts, for the time you choose in the menu. Shown as Pause 0.5s. Without one, the action after a Held one starts 70 ms later (Down, then A)." },
      { IDC_CB_UNDO,        NULL, "Take the last action (and the pause before it) off the end of the combo." },
      { IDC_CB_DEL,         NULL, "Delete the combo selected in the list (the row being worked on)." },
      { IDC_CB_LIST,        "Saved Combos:", "The combos set up so far: the row number, the trigger and the actions. Pick one to add to it or to change it." },
      { IDOK,               NULL, "Save the controls of both players." },
      { IDCANCEL,           NULL, "Close without saving." },
    };
    enum { NFIXED = (int)(sizeof(tips) / sizeof(tips[0])) };
    TipDef all[NFIXED + PAD_KEYS + 8 + CB_ACTIONS];
    int k;

    memcpy(all, tips, sizeof(tips));
    for (k = 0; k < PAD_KEYS; k++)
    {
      _snprintf(map_tip[k], sizeof(map_tip[k]) - 1, "%s%s", what[k], how);      /* (bounded: a longer tip once ran over the array) */
      map_tip[k][sizeof(map_tip[k]) - 1] = '\0';
      all[NFIXED + k].id = IDC_INPUT_LABEL_BASE + k;
      all[NFIXED + k].label = input_label_text(k);
      all[NFIXED + k].tip = map_tip[k];
    }
    {
      static const int turbo_btn[8] = { PAD_A, PAD_B, PAD_C, PAD_X, PAD_Y, PAD_Z, PAD_G, PAD_H };
      static char turbo_tip[8][120];
      for (k = 0; k < 8; k++)
      {
        wsprintfA(turbo_tip[k], "Turbo for button %s: while it is held, the button fires on and off repeatedly (Turbo Rate sets how fast).", input_list_entry_name(turbo_btn[k]));
        all[NFIXED + PAD_KEYS + k].id = IDC_INPUT_TURBO_BASE + turbo_btn[k];
        all[NFIXED + PAD_KEYS + k].label = "Turbo:";
        all[NFIXED + PAD_KEYS + k].tip = turbo_tip[k];
      }
    }
    {
      static char act_tip[CB_ACTIONS][200];
      for (k = 0; k < CB_ACTIONS; k++)
      {
        wsprintfA(act_tip[k], "%s: adds it to the combo on the trigger above (the combo is made on the first click). Then Hold and Pause shape how it is pressed.", cb_game[k]);
        all[NFIXED + PAD_KEYS + 8 + k].id = CB_ACTION_ID(k);
        all[NFIXED + PAD_KEYS + 8 + k].label = "Action:";
        all[NFIXED + PAD_KEYS + 8 + k].tip = act_tip[k];
      }
    }
    dlg_add_tips(dlg, all, NFIXED + PAD_KEYS + 8 + CB_ACTIONS);
  }

  /* A language with longer words: the whole layout is stretched sideways by the most any text needs (its painted parts too), so no label
     or button shows only part of its text. */
  if (i18n_on)
  {
    int pct = i18n_text_ratio(dlg), k;
    HDC mdc = GetDC(dlg);
    HGDIOBJ mold = SelectObject(mdc, inp.font ? (HGDIOBJ)inp.font : (HGDIOBJ)SendMessage(dlg, WM_GETFONT, 0, 0));

    for (k = 0; k < inp.labels; k++)                                  /* the names painted beside the buttons */
    {
      SIZE sz;
      const char *t = tr(inp.label[k].text);
      int lw = inp.label[k].rc.right - inp.label[k].rc.left;

      if (lw > 0 && GetTextExtentPoint32A(mdc, t, lstrlenA(t), &sz) && sz.cx * 100 / lw > pct) pct = sz.cx * 100 / lw;
    }
    SelectObject(mdc, mold);
    ReleaseDC(dlg, mdc);
    if (pct > 180) pct = 180;
    if (pct > 100)
    {
      HWND c;
      RECT *rl[] = { &cb_frame[0], &cb_frame[1], &pad_frame[0], &pad_frame[1], &pad_frame[2], &hint_rc[0], &hint_rc[1] };

      for (c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
      {
        RECT r;

        GetWindowRect(c, &r);
        MapWindowPoints(NULL, dlg, (POINT *)&r, 2);
        SetWindowPos(c, NULL, r.left * pct / 100, r.top, (r.right - r.left) * pct / 100, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
      }
      for (k = 0; k < (int)(sizeof(rl) / sizeof(rl[0])); k++) { rl[k]->left = rl[k]->left * pct / 100; rl[k]->right = rl[k]->right * pct / 100; }
      for (k = 0; k < inp.labels; k++) { inp.label[k].rc.left = inp.label[k].rc.left * pct / 100; inp.label[k].rc.right = inp.label[k].rc.right * pct / 100; }
      {
        int pw = inp.pic.right - inp.pic.left, nl = inp.pic.left * pct / 100 + (pw * pct / 100 - pw) / 2;       /* (the picture keeps its size, in the middle of its space) */

        inp.pic.right = nl + pw;
        inp.pic.left = nl;
      }
      cw = cw * pct / 100;
    }
  }

  /* Size the window to that client area and center it on its owner. */
  SetRect(&rc, 0, 0, cw, y + IS(24) + M);
  AdjustWindowRectEx(&rc, style, FALSE, ex);
  {
    HWND owner = GetWindow(dlg, GW_OWNER);
    int w = rc.right - rc.left, h = rc.bottom - rc.top, x, yy;
    if (!owner || !IsWindowVisible(owner)) owner = GetDesktopWindow();
    GetWindowRect(owner, &wr);
    x = wr.left + ((wr.right - wr.left) - w) / 2;
    yy = wr.top + ((wr.bottom - wr.top) - h) / 2;
    if (x < 0) x = 0;
    if (yy < 0) yy = 0;
    SetWindowPos(dlg, NULL, x, yy, w, h, SWP_NOZORDER);
  }
}

/* In test mode every key press is taken before the dialog sees it, so Enter does not Save, Esc
   does not Cancel and Tab does not move the focus. The pad spots light from the keys' real state
   (GetAsyncKeyState), which this does not touch. */
static HHOOK input_hook;

static LRESULT CALLBACK input_key_hook(int code, WPARAM wp, LPARAM lp)
{
  if (code >= 0 && inp.test && inp.dlg && GetActiveWindow() == inp.dlg) return 1;
  return CallNextHookEx(input_hook, code, wp, lp);
}

/* The refresh button, level with and as tall as the Input Devices drop-down beside it (measured once the window is fully built and themed). */
static void input_align_refresh(HWND dlg)
{
  static const int pairs[][2] = { { IDC_INPUT_DEVICELABEL, IDC_INPUT_DEVICE }, { IDC_INPUT_PROFLABEL, IDC_INPUT_PROFILES },
                                  { IDC_INPUT_TURBORATE_LABEL, IDC_INPUT_TURBORATE } };
  HWND combo = GetDlgItem(dlg, IDC_INPUT_DEVICE), rb = GetDlgItem(dlg, IDC_INPUT_REFRESH);
  RECT cr, br;
  POINT p0;
  int h, itemh, k;

  /* Each label is as tall as its drop-down, its text centered in that height (the drop-downs are taller in the Large interface). */
  for (k = 0; k < (int)(sizeof(pairs) / sizeof(pairs[0])); k++)
  {
    HWND lab = GetDlgItem(dlg, pairs[k][0]), box = GetDlgItem(dlg, pairs[k][1]);
    RECT lr;
    POINT lp;

    if (!lab || !box || !GetWindowRect(box, &cr) || !GetWindowRect(lab, &lr)) continue;
    lp.x = lr.left; lp.y = cr.top;
    ScreenToClient(dlg, &lp);
    SetWindowLongPtr(lab, GWL_STYLE, GetWindowLongPtr(lab, GWL_STYLE) | SS_CENTERIMAGE);
    MoveWindow(lab, lp.x, lp.y, lr.right - lr.left, cr.bottom - cr.top, TRUE);
  }

  if (!combo || !rb || !GetWindowRect(combo, &cr) || !GetWindowRect(rb, &br)) return;
  itemh = (int)SendMessage(combo, CB_GETITEMHEIGHT, (WPARAM)-1, 0);
  h = cr.bottom - cr.top;
  if (itemh > 0 && itemh + 2 * GetSystemMetrics(SM_CYEDGE) > h) h = itemh + 2 * GetSystemMetrics(SM_CYEDGE);
  p0.x = br.left; p0.y = cr.top;
  ScreenToClient(dlg, &p0);
  /* A themed push button paints a little inside its window, a drop-down paints right to its edge: the button window is
     grown by 2 px on each side so the two look the same height. */
  MoveWindow(rb, p0.x, p0.y - 2, br.right - br.left, h + 4, TRUE);
}

static INT_PTR CALLBACK input_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_NOTIFY:
    {
      const NMHDR *nh = (const NMHDR *)lp;

      if (nh->idFrom == IDC_CB_LIST && !cb_filling)
      {
        if (nh->code == LVN_ITEMCHANGED && (((const NMLISTVIEW *)lp)->uChanged & LVIF_STATE) &&
            (((const NMLISTVIEW *)lp)->uNewState & LVIS_SELECTED) && !(((const NMLISTVIEW *)lp)->uOldState & LVIS_SELECTED))
          cb_show(dlg, ((const NMLISTVIEW *)lp)->iItem);
        else if (nh->code == NM_CLICK)
        {
          /* A click below the last row would leave nothing chosen while a combo is being worked on. */
          LVHITTESTINFO hit;

          ZeroMemory(&hit, sizeof(hit));
          GetCursorPos(&hit.pt);
          ScreenToClient(nh->hwndFrom, &hit.pt);
          if (ListView_HitTest(nh->hwndFrom, &hit) < 0 && cb_work() >= 0) cb_fill_list(dlg, cb_work());
        }
      }
      return FALSE;
    }

    case WM_DRAWITEM:
    {
      DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
      if (di->CtlType == ODT_BUTTON && (di->CtlID == (UINT)IDC_INPUT_DEFAULTS || di->CtlID == (UINT)IDC_CB_HOLDTIME || di->CtlID == (UINT)IDC_CB_PAUSE)) { theme_draw_dropdown_button(di); return TRUE; }
      if (di->CtlType == ODT_BUTTON && di->CtlID >= (UINT)IDC_INPUT_LABEL_BASE && di->CtlID < (UINT)(IDC_INPUT_LABEL_BASE + PAD_KEYS))
      {
        /* the button that is waiting for a key: the color of a selected row, in both themes */
        int dark = theme_is_dark();
        COLORREF bg = theme_accent_bg();
        COLORREF fg = dark ? RGB(255, 255, 255) : GetSysColor(COLOR_HIGHLIGHTTEXT);
        HBRUSH bb = CreateSolidBrush(bg), eb = CreateSolidBrush(theme_accent_edge());
        RECT r = di->rcItem;
        char text[64];

        FillRect(di->hDC, &r, bb);
        FrameRect(di->hDC, &r, eb);
        GetWindowTextA(di->hwndItem, text, sizeof(text));
        SetBkMode(di->hDC, TRANSPARENT);
        SetTextColor(di->hDC, fg);
        DrawTextA(di->hDC, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        DeleteObject(bb); DeleteObject(eb);
        return TRUE;
      }
      return FALSE;
    }

    case WM_INITDIALOG:
    {
      inp.dlg = dlg;
      input_hook = SetWindowsHookExA(WH_KEYBOARD, input_key_hook, NULL, GetCurrentThreadId());
      SetWindowTextA(dlg, "Controls");
      input_build(dlg);
      input_load_controls(dlg);
      input_fill_list(dlg);
      input_update_identify_hint(dlg);
      if (input_start_page == 3)
      {
        SetWindowLongPtr(GetDlgItem(dlg, IDC_INPUT_TAB), GWLP_USERDATA, GUI_PLAYERS);
        InvalidateRect(GetDlgItem(dlg, IDC_INPUT_TAB), NULL, TRUE);
        input_ports_view(dlg, 1);
      }
      SetTimer(dlg, 2, 30, NULL);   /* keeps the live presses on the picture current while the dialog is open */

      /* Explicit, not left to default tab-order focus: a stray Return still
         on its way from the menu would otherwise press a mapping button and
         start listening. The tab strip takes focus instead. */
      SetFocus(GetDlgItem(dlg, IDC_INPUT_TAB));
      SendMessage(dlg, DM_SETDEFID, (WPARAM)IDOK, 0);

      /* Applied last, after focus is already settled -- SWP_FRAMECHANGED
         inside this can trigger synchronous frame recalculation, which
         risks pumping other pending messages before focus was parked. */
      theme_apply_to_window(dlg);
      input_align_refresh(dlg);
      return FALSE;
    }

    case WM_PAINT:
      input_paint(dlg);
      return TRUE;

    case WM_DESTROY:
      if (input_hook) { UnhookWindowsHookEx(input_hook); input_hook = NULL; }
      inp.test = 0;
      if (inp.picture) { DeleteObject(inp.picture); inp.picture = NULL; }
      if (inp.glow) { DeleteObject(inp.glow); inp.glow = NULL; }
      if (inp.font) { DeleteObject(inp.font); inp.font = NULL; }
      return FALSE;

    case WM_TIMER:
      if (wp == 1)      { if (inp.listen != LISTEN_OFF) input_capture_tick(dlg); }
      else if (wp == 2)
      {
        static int blink_phase;
        int ph = ring_frame(GetTickCount(), NULL);
        if (inp.listen != LISTEN_OFF && ph != blink_phase) { blink_phase = ph; input_redraw_picture(dlg); }
        input_update_live(dlg);
      }
      else if (wp == 3) { cb_tick(dlg); }
      else if (wp == 8)          /* a pad was plugged in or out a moment ago: the list is made again (the Refresh button), once nothing is being assigned */
      {
        if (inp.listen == LISTEN_OFF && !SendDlgItemMessage(dlg, IDC_INPUT_DEVICE, CB_GETDROPPEDSTATE, 0, 0))     /* (not while the device list is open: it would close under the pointer) */
        {
          KillTimer(dlg, 8);
          input_read_controls(dlg);            /* keep what is picked now */
          gui_input_refresh_joysticks();
          gui_input_poll_xpads();              /* (an XInput pad that was just plugged in is asked for now) */
          input_load_controls(dlg);
          input_fill_list(dlg);
          if (++input_dev_pass < 3) SetTimer(dlg, 8, 1500, NULL);      /* a pad announces itself slowly: looked for twice more */
          else input_dev_pass = 0;
        }
      }
      if (wp == 2 && inp.listen == LISTEN_OFF)
      {
        static int tick;
        if (++tick % 10 == 0) prof_update_save(dlg);          /* it looks at the disk: a third of a second is often enough */
      }
      return TRUE;

    case WM_DEVICECHANGE:                          /* DBT_DEVNODES_CHANGED: something was plugged in or out (a pad announces itself in several steps: wait a moment) */
      if (wp == 0x0007) { input_dev_pass = 0; SetTimer(dlg, 8, 800, NULL); }        /* (starts the three looks again) */
      return TRUE;

    case WM_HSCROLL:
    {
      HWND bar = (HWND)lp;

      if (GetDlgCtrlID(bar) == IDC_INPUT_DEADZONE)
      {
        char buf[16];
        inp.deadzone = (int)SendMessage(bar, TBM_GETPOS, 0, 0);
        wsprintfA(buf, "%d%%", inp.deadzone);
        SetDlgItemTextA(dlg, IDC_INPUT_DEADZONE_TEXT, buf);
      }
      return TRUE;
    }

    case WM_LBUTTONDOWN:
    {
      /* A click on a button's spot on the picture starts assigning it. */
      RECT rc = input_pic_rc();
      int mx = (short)LOWORD(lp) + gui_scroll_x(dlg), my = (short)HIWORD(lp) + gui_scroll_y(dlg), i, best = -1, bestd = IS(16) * IS(16);      /* (the click, in the coordinates the window was laid out in) */
      POINT pt;
      pt.x = mx; pt.y = my;
      if (inp.listen != LISTEN_OFF || inp.ports || !PtInRect(&rc, pt)) return FALSE;
      for (i = 0; i < PAD_KEYS; i++)
      {
        int dx = mx - (rc.left + (rc.right - rc.left) * input_hot(i, 0) / 1000);
        int dy = my - (rc.top  + (rc.bottom - rc.top) * input_hot(i, 1) / 1000);
        if (dx * dx + dy * dy < bestd) { bestd = dx * dx + dy * dy; best = i; }
      }
      if (best >= 0)
      {
        input_read_controls(dlg);
        inp.sel = best;
        inp.auto_advance = 0;
        inp.next_slot = (GetKeyState(VK_SHIFT) & 0x8000) ? 1 : 0;      /* Shift+click adds another key or button */
        input_set_listening(dlg, 1);
      }
      return TRUE;
    }

    case WM_CONTEXTMENU:
    {
      int id = GetDlgCtrlID((HWND)wp);
      if (inp.listen != LISTEN_OFF || cbl.listen || GetTickCount() - wait_cancel_tick < 600) return TRUE;
      if (id >= IDC_INPUT_LABEL_BASE && id < IDC_INPUT_LABEL_BASE + input_list_count() && inp.listen == LISTEN_OFF)
      {
        int b = id - IDC_INPUT_LABEL_BASE;
        HMENU m = CreatePopupMenu();
        POINT pt;
        int cmd;
        GetCursorPos(&pt);
        if (lp != (LPARAM)-1) { pt.x = (short)LOWORD(lp); pt.y = (short)HIWORD(lp); }
        AppendMenuA(m, MF_STRING, 1, inp.shown_dev < 0 ? "Set Key" : "Set Button");
        AppendMenuA(m, MF_STRING, 3, inp.shown_dev < 0 ? "Set Second Key" : "Set Second Button");
        AppendMenuA(m, MF_STRING, 2, "Clear");
        cmd = (int)gui_popup(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y);
        DestroyMenu(m);
        if (cmd == 1 || cmd == 3)
        {
          input_read_controls(dlg);
          inp.sel = b;
          inp.auto_advance = 0;
          inp.next_slot = cmd == 3;
          input_set_listening(dlg, 1);
        }
        else if (cmd == 2) input_clear(dlg, b);
      }
      return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_COMMAND:
    {
      int id = LOWORD(wp);

      if ((id == IDC_PORT_DEV1 || id == IDC_PORT_DEV2) && HIWORD(wp) == CBN_SELCHANGE)     /* Player Devices: the device of Player 1 or 2 for the running game */
      {
        int c = (int)SendDlgItemMessage(dlg, id, CB_GETCURSEL, 0, 0);
        if (netplay_active())              /* (a session was agreed with these devices: changing one on this PC only would put the PCs out of step) */
        {
          SendDlgItemMessage(dlg, id, CB_SETCURSEL, (WPARAM)fb_device(id == IDC_PORT_DEV2 ? 1 : 0), 0);
          gui_notify("Not during a netplay session (the PCs would be out of step)");
          return TRUE;
        }
        if (c >= 0 && c <= 2 && emu_running) { fb_set_device(id == IDC_PORT_DEV2 ? 1 : 0, c); gui_update_menu(); input_update_note(dlg); }
        return TRUE;
      }
      if (id == IDC_INPUT_LAYOUT && HIWORD(wp) == CBN_SELCHANGE)              /* the layout of the picture is chosen */
      {
        int c = (int)SendDlgItemMessage(dlg, IDC_INPUT_LAYOUT, CB_GETCURSEL, 0, 0);
        if (c >= 0 && c <= 5)
        {
          int p;

          gui.pad_layout = c;
          config_save();
          input_update_names(dlg);
          input_read_controls(dlg);                                       /* (the buttons that are still defaults follow the picture) */
          inp.other[inp.player].map = inp.map;
          for (p = 0; p < GUI_PLAYERS; p++) input_follow_map(&inp.other[p].map, input_layout());
          inp.map = inp.other[inp.player].map;
          input_load_controls(dlg);
          input_fill_list(dlg);
        }
        return TRUE;
      }
      if (((id >= IDC_INPUT_CB_FIRST && id <= IDC_INPUT_CB_LAST) || CB_EXTRA_ID(id)) && cb_command(dlg, id, HIWORD(wp))) return TRUE;
      if (id >= IDC_INPUT_PROFILES && id <= IDC_INPUT_PROFNEW) { if (inp.listen == LISTEN_OFF && !cbl.listen) prof_command(dlg, id, HIWORD(wp)); return TRUE; }

      if (id >= IDC_INPUT_TURBO_BASE && id < IDC_INPUT_TURBO_BASE + PAD_KEYS)
      {
        if (HIWORD(wp) == BN_CLICKED)
        {
          unsigned bit = 1u << (id - IDC_INPUT_TURBO_BASE);
          if (IsDlgButtonChecked(dlg, id) == BST_CHECKED) inp.map.turbo |= bit; else inp.map.turbo &= ~bit;
        }
        return TRUE;
      }

      if (id >= IDC_INPUT_LABEL_BASE && id < IDC_INPUT_LABEL_BASE + input_list_count())
      {
        if (HIWORD(wp) == BN_CLICKED && inp.listen == LISTEN_OFF)
        {
          input_read_controls(dlg);
          inp.sel = id - IDC_INPUT_LABEL_BASE;
          inp.auto_advance = 0;
          inp.next_slot = (GetKeyState(VK_SHIFT) & 0x8000) ? 1 : 0;      /* Shift+click adds another key or button */
          input_set_listening(dlg, 1);
        }
        return TRUE;
      }

      switch (id)
      {
        case IDC_INPUT_TAB:
          if (HIWORD(wp) == FB_TABS_CHANGED)
          {
            int to = (int)GetWindowLongPtr((HWND)lp, GWLP_USERDATA);
            if (to == GUI_PLAYERS)
            {
              if (!inp.ports)
              {
                if (inp.listen != LISTEN_OFF) input_set_listening(dlg, 0);
                input_read_controls(dlg);
              }
              input_ports_view(dlg, 1);
            }
            else if (inp.ports) input_ports_view(dlg, 0);
            if (to != GUI_PLAYERS && to != inp.player && to >= 0 && to < GUI_PLAYERS)
            {
              if (inp.listen != LISTEN_OFF) input_set_listening(dlg, 0);
              input_read_controls(dlg);
              inp.other[inp.player].map = inp.map;
              inp.other[inp.player].padtype = inp.padtype;
              inp.other[inp.player].deadzone = inp.deadzone;
              inp.player = to;
              inp.map = inp.other[to].map;
              inp.padtype = inp.other[to].padtype;
              inp.deadzone = inp.other[to].deadzone;
              input_load_controls(dlg);
              input_fill_list(dlg);
              input_update_identify_hint(dlg);
            }
          }
          return TRUE;

        case IDC_INPUT_DEVICE:
          /* Otherwise the identify hint only catches up on its next 100ms
             tick -- rare to notice, but free to fix. */
          if (HIWORD(wp) == CBN_SELCHANGE)
          {
            int before = inp.shown_dev;

            inp.dev_shadow = 0;             /* a device was picked: it is now the one */
            gui_input_capture_ignore_clear();
            input_update_identify_hint(dlg);
            input_read_controls(dlg);       /* the buttons show what the new device uses */
            if (inp.shown_dev >= 0 && before != inp.shown_dev)
            {
              /* Buttons that are still the old device's own defaults follow the new device (XInput's masks would put a
                 joystick's D-pad on its face buttons); ones that were set by hand stay. */
              padmask_t was[PAD_KEYS];

              gui_input_default_buttons(before, was);
              if (!memcmp(inp.map.button, was, sizeof(was))) gui_input_default_buttons(inp.shown_dev, inp.map.button);
              if ((before >= GUI_INPUT_XPAD_COUNT) != (inp.shown_dev >= GUI_INPUT_XPAD_COUNT)) memset(inp.map.button2, 0, sizeof(inp.map.button2));      /* (the other kind of pad: its buttons are not these) */
            }
            input_fill_list(dlg);
          }
          return TRUE;

        case IDC_INPUT_TEST:
          if (HIWORD(wp) == BN_CLICKED)
          {
            inp.test = (SendDlgItemMessage(dlg, IDC_INPUT_TEST, BM_GETCHECK, 0, 0) == BST_CHECKED);
            if (inp.listen == LISTEN_OFF) SetDlgItemTextA(dlg, IDC_INPUT_HINT, INPUT_HINT_IDLE);
          }
          return TRUE;

        case IDC_INPUT_REFRESH:
          if (HIWORD(wp) == BN_CLICKED && inp.listen == LISTEN_OFF)
          {
            input_read_controls(dlg);            /* keep what is picked now */
            gui_input_refresh_joysticks();       /* DirectInput joysticks again; XInput slots are asked when the list is built */
            input_load_controls(dlg);
            input_fill_list(dlg);
          }
          return TRUE;

        case IDC_INPUT_PADHK:
          if (HIWORD(wp) == BN_CLICKED && inp.listen == LISTEN_OFF) dlg_pad_hotkeys(dlg, inp.player == 0 ? inp.shown_dev : inp.other[0].map.device);
          return TRUE;

        case IDC_INPUT_DEFAULTS:
          if (HIWORD(wp) == BN_CLICKED)
          {
            /* A drop-down: the tab that shows (a player, or the combos of the Extras tab) goes back to the defaults, or all of them. */
            HMENU m = CreatePopupMenu();
            RECT br;
            int cmd;

            AppendMenuA(m, MF_STRING, 1, "This Tab");
            AppendMenuA(m, MF_STRING, 2, "All Tabs");
            GetWindowRect(GetDlgItem(dlg, IDC_INPUT_DEFAULTS), &br);
            cmd = (int)gui_popup(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, br.left, br.bottom);      /* below the button */
            DestroyMenu(m);
            if (cmd == 1 || cmd == 2)
            {
              char q[220];
              int extras = (cmd == 1 && inp.ports);

              if (extras) FBN_CPY(q, "Put the Extras tab back to its defaults: remove all combos?");
              else if (cmd == 1) wsprintfA(q, "Put the keys, buttons, deadzone, SOCD, turbo ticks, turbo rate and layout of Player %d back to their defaults?", inp.player + 1);
              else FBN_CPY(q, "Put the keys, buttons, deadzone, SOCD, turbo ticks, turbo rate and layout of every player, and the combos, back to their defaults?");
              if (MessageBoxA(dlg, q, "Restore Defaults", MB_YESNO | MB_ICONQUESTION) == IDYES)
              {
                prof_active[0] = '\0';
                if (extras) input_restore_combos(dlg);
                else
                {
                  input_restore_defaults(dlg, cmd == 1 ? inp.player : -1);
                  SendDlgItemMessage(dlg, IDC_INPUT_SOCD, CB_SETCURSEL, 3, 0);           /* SOCD back to Last Input (8 Way), the core's own */
                  gui.pad_layout = 0;                                                    /* the layout back to Automatic (what the combo does at once) */
                  SendDlgItemMessage(dlg, IDC_INPUT_LAYOUT, CB_SETCURSEL, 0, 0);
                  config_save();
                  input_update_names(dlg);
                  {
                    /* The defaults are laid out for the picture that is shown (Standard; Neo Geo and Capcom as they were; Sega). */
                    int lay = input_layout(), p;

                    for (p = 0; p < GUI_PLAYERS; p++)
                      if (cmd == 2 || p == inp.player) input_follow_map(&inp.other[p].map, lay);
                    inp.map = inp.other[inp.player].map;
                    input_load_controls(dlg);
                    input_fill_list(dlg);
                  }
                }
                SetDlgItemTextA(dlg, IDC_INPUT_HINT, extras ? "Combos removed." : "Controls set to their defaults. Press OK to keep them.");
                prof_update_buttons(dlg, NULL);
              }
            }
          }
          return TRUE;

        case IDC_INPUT_AUTOASSIGN:
          input_read_controls(dlg);
          inp.sel = input_auto_order_now()[0];
          inp.auto_advance = 1;
          input_set_listening(dlg, 1);
          return TRUE;

        case IDOK:
        {
          int p;
          input_read_controls(dlg);
          inp.other[inp.player].map = inp.map;
          inp.other[inp.player].padtype = inp.padtype;
          inp.other[inp.player].deadzone = inp.deadzone;
          gui.turbo_rate = (int)SendDlgItemMessage(dlg, IDC_INPUT_TURBORATE, CB_GETCURSEL, 0, 0);
          { int sc = (int)SendDlgItemMessage(dlg, IDC_INPUT_SOCD, CB_GETCURSEL, 0, 0); if (sc >= 0 && sc <= 6) { gui.socd = sc; fb_set_socd(sc); } }
          cb_serialize(gui.combo_text, sizeof(gui.combo_text));
          for (p = 0; p < GUI_PLAYERS; p++)
          {
            gui.pad[p] = inp.other[p].map;
            config.input[p].padtype = inp.other[p].padtype;
            gui.deadzone[p] = inp.other[p].deadzone;
          }
          EndDialog(dlg, IDOK);
          return TRUE;
        }

        case IDCANCEL:
          if (inp.listen != LISTEN_OFF) { input_set_listening(dlg, 0); return TRUE; }
          if (cbl.listen) { cb_listen(dlg, 0); return TRUE; }
          EndDialog(dlg, IDCANCEL);
          return TRUE;
      }
      return FALSE;
    }

    case WM_CLOSE:
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }

  return FALSE;
}

static void input_open(HWND parent, int player, int page);

void dlg_input(HWND parent, int player)
{
  input_open(parent, player, 0);
}

/* Controls, opened on the Combos tab. */
void dlg_input_combos(HWND parent)
{
  input_open(parent, 0, 3);
}


static void input_open(HWND parent, int player, int page)
{
  if (player < 0 || player >= GUI_PLAYERS) return;
  gui_input_capture_ignore_clear();                 /* (buttons left out in an earlier visit are listened for again) */
  input_start_page = page;
  ZeroMemory(&cbl, sizeof(cbl));
  cb_sel = -1;
  cb_parse(gui.combo_text);

  /* Picks up any DirectInput joystick plugged in since the app started (or
     since this dialog was last opened) before the device list below is
     built from it -- and, as part of that same refresh, re-resolves both
     players' device mappings by name against the new list (see
     gui_input_refresh_joysticks()), so inp.map below already has the right
     one without this needing to redo that itself. */
  gui_input_refresh_joysticks();

  ZeroMemory(&inp, sizeof(inp));
  inp.player  = player;
  {
    int p;
    for (p = 0; p < GUI_PLAYERS; p++)
    {
      inp.other[p].map = gui.pad[p];
      gui_input_fit_buttons(&inp.other[p].map);      /* (buttons that are the other kind of pad's defaults follow the device) */
      input_follow_map(&inp.other[p].map, input_layout());      /* (buttons that are still defaults are those of the picture that opens) */
      inp.other[p].padtype = config.input[p].padtype;
      inp.other[p].deadzone = gui.deadzone[p];
    }
  }
  inp.map     = inp.other[player].map;
  inp.padtype = config.input[player].padtype;
  inp.deadzone = gui.deadzone[player];

  if (gui_dialog_box(gui.large_ui ? IDD_INPUT_LARGE : IDD_INPUT, parent, input_proc) == IDOK)
  {
    config_save();
    gui_status("Controls saved");
  }
}

/****************************************************************************
 * Volume and latency
 ****************************************************************************/

static struct
{
  int volume;
  int latency;
} aud;

/* The values the window opened with, put back on Cancel (the sliders act at once, so the sound can be judged while sliding). */
static struct { int volume, latency; } aud_orig;

static void audio_apply_live(void)
{
  gui.volume = aud.volume;
  waveout_set_volume(aud.volume);
  gui.latency = aud.latency;
}

static void audio_revert_live(void)
{
  aud.volume = aud_orig.volume; aud.latency = aud_orig.latency;
  audio_apply_live();
}

/* A readout is written only when its text changes: writing the same text again made a grayed (disabled) readout draw over itself, which looked
   heavier and shadowed every time another slider moved. */
static void audio_set_text(HWND dlg, int id, const char *text)
{
  char cur[32];

  if (GetDlgItemTextA(dlg, id, cur, sizeof(cur)) > 0 && !lstrcmpA(cur, text)) return;
  SetDlgItemTextA(dlg, id, text);
}

static void audio_refresh_labels(HWND dlg)
{
  char buf[32];

  wsprintfA(buf, "%d%%", aud.volume);
  audio_set_text(dlg, IDC_AUDIO_VOLUME_TEXT, buf);
  wsprintfA(buf, "%d", aud.latency);
  audio_set_text(dlg, IDC_AUDIO_LATENCY_TEXT, buf);
}

static void audio_load_controls(HWND dlg)
{
  audio_set_slider(dlg, IDC_AUDIO_VOLUME,  IDC_AUDIO_VOLUME_TEXT,  0, 100, aud.volume,  "%");
  audio_set_slider(dlg, IDC_AUDIO_LATENCY, IDC_AUDIO_LATENCY_TEXT, 2, 8,   aud.latency, "");
}

static int meter_shown_l, meter_shown_r;     /* what the Live Level meter shows now (it falls back slowly) */

/* The frames of this window (Volumes, Audio Filter) are drawn like the frames of Settings and Controls: a thin rounded frame in the same color with the
   title in a gap of it (the system draws a group box's title in black in the dark theme and its frame in another color). Only the frame and the title are
   painted; what is inside belongs to the controls on top. */
static LRESULT CALLBACK audio_groupbox_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
  (void)ref;

  if (msg == WM_ERASEBKGND) return 1;                  /* (the dialog has painted the background) */
  if (msg == WM_PAINT)
  {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc, fr;
    char text[128];
    HWND dlg = GetParent(hwnd);
    HFONT font = (HFONT)SendMessage(dlg, WM_GETFONT, 0, 0);
    HGDIOBJ old = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    SIZE sz;

    GetClientRect(hwnd, &rc);
    GetWindowTextA(hwnd, text, sizeof(text));
    GetTextExtentPoint32A(dc, tr(text), lstrlenA(tr(text)), &sz);
    SelectObject(dc, old);
    fr = rc;
    fr.top = rc.top + sz.cy / 2;                         /* the frame starts at the middle of the title's height */
    fr.right = rc.right - 1;
    fr.bottom = rc.bottom - 1;
    settings_draw_frame(dc, dlg, &fr, text);
    EndPaint(hwnd, &ps);
    return 0;
  }
  if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, audio_groupbox_proc, id);
  return DefSubclassProc(hwnd, msg, wp, lp);
}

static BOOL CALLBACK audio_style_groupbox(HWND child, LPARAM lp)
{
  char cls[16];

  (void)lp;
  if (GetClassNameA(child, cls, sizeof(cls)) && !lstrcmpiA(cls, "Button") && (GetWindowLongPtr(child, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX)
  {
    SetWindowSubclass(child, audio_groupbox_proc, 1, 0);
    InvalidateRect(child, NULL, TRUE);
  }
  return TRUE;
}

static INT_PTR CALLBACK audio_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_INITDIALOG:
    {
      static const TipDef tips[] =
      {
        { IDC_AUDIO_VOLUME,  "Master Volume",   "Overall loudness of the sound." },
        { IDC_AUDIO_LATENCY, "Buffered Frames", "How many frames of sound are buffered. Fewer means less delay, but more chance of crackle on a slow PC." },
        { IDC_AUDIO_DEFAULTS, NULL,             "Put the volume and the buffer back to their defaults." },
        { IDOK,              NULL,              "Save these settings." },
        { IDCANCEL,          NULL,              "Close without saving." },
      };
      theme_apply_to_window(dlg);
      EnumChildWindows(dlg, audio_style_groupbox, 0);
      audio_load_controls(dlg);
      dlg_add_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      SendDlgItemMessage(dlg, IDC_AUDIO_METER_L, PBM_SETRANGE32, 0, 100);
      SendDlgItemMessage(dlg, IDC_AUDIO_METER_R, PBM_SETRANGE32, 0, 100);
      meter_shown_l = meter_shown_r = 0;
      { int l, r; waveout_meter(&l, &r); }          /* what was heard before the window opened is not shown */
      SetTimer(dlg, 61, 50, NULL);
      return TRUE;
    }

    case WM_TIMER:
      if (wp == 61)
      {
        int l, r;
        int shown_l = meter_shown_l, shown_r = meter_shown_r;
        waveout_meter(&l, &r);
        if (!emu_running) l = r = 0;                      /* no game: nothing is playing */
        l = (int)(sqrt((double)l / 32767.0) * 100.0);     /* a ear-friendly scale: quiet sound still shows */
        r = (int)(sqrt((double)r / 32767.0) * 100.0);
        shown_l = l > shown_l ? l : (shown_l > 4 ? shown_l - 4 : 0);   /* falls back slowly */
        shown_r = r > shown_r ? r : (shown_r > 4 ? shown_r - 4 : 0);
        SendDlgItemMessage(dlg, IDC_AUDIO_METER_L, PBM_SETPOS, (WPARAM)shown_l, 0);
        SendDlgItemMessage(dlg, IDC_AUDIO_METER_R, PBM_SETPOS, (WPARAM)shown_r, 0);
        meter_shown_l = shown_l; meter_shown_r = shown_r;
        return TRUE;
      }
      return FALSE;

    case WM_DESTROY:
      KillTimer(dlg, 61);
      return FALSE;

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_HSCROLL:
    {
      HWND bar = (HWND)lp;
      int pos = (int)SendMessage(bar, TBM_GETPOS, 0, 0);
      int id = GetDlgCtrlID(bar);

      switch (id)
      {
        case IDC_AUDIO_VOLUME:  aud.volume  = pos; break;
        case IDC_AUDIO_LATENCY: aud.latency = pos; break;
        default: break;
      }

      audio_refresh_labels(dlg);
      audio_apply_live();            /* heard while sliding; Cancel puts the old values back */
      return TRUE;
    }

    case WM_COMMAND:
      switch (LOWORD(wp))
      {
        case IDC_AUDIO_DEFAULTS:
          aud.volume  = 100;
          aud.latency = 4;
          audio_load_controls(dlg);
          audio_apply_live();
          return TRUE;

        case IDOK:
          EndDialog(dlg, IDOK);
          return TRUE;

        case IDCANCEL:
          audio_revert_live();              /* undo the live preview */
          EndDialog(dlg, IDCANCEL);
          return TRUE;
      }
      return FALSE;

    case WM_CLOSE:
      audio_revert_live();
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }

  return FALSE;
}

/****************************************************************************
 * Picture Adjustments: Brightness, Contrast, Saturation, Gamma and Hue
 *
 * Like the Volume and Latency window: the sliders act while they are dragged, Cancel puts the old values back and OK
 * keeps them (and writes them to the settings file).
 ****************************************************************************/

static const struct { int slider, text, id; } padj_rows[5] =
{
  { IDC_PADJ_BRIGHT,   IDC_PADJ_BRIGHT_TEXT,   IDM_SET_BRIGHT_BASE },
  { IDC_PADJ_CONTRAST, IDC_PADJ_CONTRAST_TEXT, IDM_SET_CONTRAST_BASE },
  { IDC_PADJ_SAT,      IDC_PADJ_SAT_TEXT,      IDM_SET_SATUR_BASE },
  { IDC_PADJ_GAMMA,    IDC_PADJ_GAMMA_TEXT,    IDM_SET_GAMMA_BASE },
  { IDC_PADJ_HUE,      IDC_PADJ_HUE_TEXT,      IDM_SET_HUE_BASE },
};
static int padj_orig[5];                          /* the values when the window opened */

/* A slider's value as its readout shows it: 100%, 1.10 for the gamma, 15 degrees for the hue. */
static void padj_show(HWND dlg, int k)
{
  int v = gui_slider_get(padj_rows[k].id);
  char t[16];

  if (padj_rows[k].id == IDM_SET_GAMMA_BASE) { wsprintfA(t, "%d.%02d", v / 100, v % 100); SetDlgItemTextA(dlg, padj_rows[k].text, t); }
  else if (padj_rows[k].id == IDM_SET_HUE_BASE)
  {
    WCHAR wt[16];
    wsprintfW(wt, L"%d\x00B0", v);
    SetDlgItemTextW(dlg, padj_rows[k].text, wt);
  }
  else if (padj_rows[k].id == IDM_SET_BRIGHT_BASE) { wsprintfA(t, v > 0 ? "+%d%%" : "%d%%", v); SetDlgItemTextA(dlg, padj_rows[k].text, t); }
  else { wsprintfA(t, "%d%%", v); SetDlgItemTextA(dlg, padj_rows[k].text, t); }
}

/* The sliders and readouts from the values the program holds now. */
static void padj_load(HWND dlg)
{
  int k;

  for (k = 0; k < 5; k++)
  {
    HWND bar = GetDlgItem(dlg, padj_rows[k].slider);
    int lo = 0, hi = 100, def = 0, span, step, unit = gui_slider_step(padj_rows[k].id);

    gui_slider_range(padj_rows[k].id, &lo, &hi, &def);
    SendMessage(bar, TBM_SETRANGE, TRUE, MAKELPARAM(lo / unit, hi / unit));        /* one notch is a step (10, 5 for Brightness): the knob jumps from value to value */
    SendMessage(bar, TBM_SETLINESIZE, 0, 1);
    SendMessage(bar, TBM_SETPAGESIZE, 0, 1);
    span = hi / unit - lo / unit; step = span / 8;                                  /* about eight ticks, the last one at the end of the range */
    if (step < 1) step = 1;
    while (step > 1 && span % step) step--;
    SendMessage(bar, TBM_SETTICFREQ, (WPARAM)step, 0);
    SendMessage(bar, TBM_SETPOS, TRUE, (LPARAM)((gui_slider_get(padj_rows[k].id) >= 0 ? gui_slider_get(padj_rows[k].id) + unit / 2 : gui_slider_get(padj_rows[k].id) - unit / 2) / unit));
    padj_show(dlg, k);
  }
}

static INT_PTR CALLBACK padj_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_INITDIALOG:
    {
      static const GuiTip tips[] =
      {
        { IDC_PADJ_BRIGHT,   "Brightness", "Makes the whole picture lighter (to the right) or darker (to the left)." },
        { IDC_PADJ_CONTRAST, "Contrast",   "How strongly light and dark parts of the picture differ." },
        { IDC_PADJ_SAT,      "Saturation", "How vivid the colors are; 0% is black and white." },
        { IDC_PADJ_GAMMA,    "Gamma",      "Lightens (above 1) or darkens (below 1) the mid-tones." },
        { IDC_PADJ_HUE,      "Hue",        "Turns all the colors around the color wheel." },
        { IDC_PADJ_DEFAULTS, NULL,         "Put Brightness, Contrast, Saturation, Gamma and Hue back to normal." },
        { IDOK,              NULL,         "Keep these settings." },
        { IDCANCEL,          NULL,         "Close and put the old values back." },
      };
      int k;

      for (k = 0; k < 5; k++) padj_orig[k] = gui_slider_get(padj_rows[k].id);
      theme_apply_to_window(dlg);
      padj_load(dlg);
      dlg_add_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_HSCROLL:
    {
      int k, id = GetDlgCtrlID((HWND)lp);

      for (k = 0; k < 5; k++)
        if (padj_rows[k].slider == id)
        {
          gui_slider_set(padj_rows[k].id, (int)SendMessage((HWND)lp, TBM_GETPOS, 0, 0) * gui_slider_step(padj_rows[k].id));       /* seen while sliding */
          padj_show(dlg, k);
        }
      return TRUE;
    }

    case WM_COMMAND:
      switch (LOWORD(wp))
      {
        case IDC_PADJ_DEFAULTS:
        {
          int k;

          for (k = 0; k < 5; k++)
          {
            int lo, hi, def;
            if (gui_slider_range(padj_rows[k].id, &lo, &hi, &def)) gui_slider_set(padj_rows[k].id, def);
          }
          padj_load(dlg);
          return TRUE;
        }

        case IDOK:
          gui_slider_commit();
          EndDialog(dlg, IDOK);
          return TRUE;

        case IDCANCEL:
        {
          int k;

          for (k = 0; k < 5; k++) gui_slider_set(padj_rows[k].id, padj_orig[k]);
          EndDialog(dlg, IDCANCEL);
          return TRUE;
        }
      }
      break;

    case WM_CLOSE:
      SendMessage(dlg, WM_COMMAND, IDCANCEL, 0);
      return TRUE;
  }
  return FALSE;
}

void dlg_picture_adjust(HWND parent)
{
  gui_dialog_box(gui.large_ui ? IDD_PICTUREADJ_LARGE : IDD_PICTUREADJ, parent, padj_proc);
}

void dlg_audio(HWND parent)
{
  aud.volume  = gui.volume;
  aud.latency = gui.latency;
  aud_orig.volume = aud.volume; aud_orig.latency = aud.latency;

  if (gui_dialog_box(gui.large_ui ? IDD_AUDIO_LARGE : IDD_AUDIO, parent, audio_proc) == IDOK)
  {
    gui.volume         = aud.volume;
    gui.latency        = aud.latency;

    waveout_set_volume(gui.volume);
    emu_apply_audio_settings();
    config_save();
    gui_update_menu();
    gui_status("Audio settings saved");
  }
}

/****************************************************************************
 * Keyboard shortcuts
 ****************************************************************************/

static INT_PTR CALLBACK shortcuts_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  (void)lp;

  switch (msg)
  {
    case WM_INITDIALOG:
    {
      HWND list = GetDlgItem(dlg, IDC_SHORTCUTS_TEXT);
      static const GuiTip tips[] =
      {
        { IDC_SHORTCUTS_TEXT, NULL, "Every keyboard shortcut. Change them in Input > Hotkeys." },
        { IDOK, NULL, "Close this window." },
      };
      gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      LVCOLUMNA col;
      LVITEMA it;
      RECT rc;
      char keys[4096], *line;
      int row = 0;

      SendMessage(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
      GetClientRect(list, &rc);
      memset(&col, 0, sizeof(col));
      col.mask = LVCF_TEXT | LVCF_WIDTH;
      col.pszText = "Action";
      col.cx = (rc.right - rc.left) * 42 / 100;
      SendMessageA(list, LVM_INSERTCOLUMNA, 0, (LPARAM)&col);
      col.pszText = "Shortcut";
      col.cx = (rc.right - rc.left) * 38 / 100;
      SendMessageA(list, LVM_INSERTCOLUMNA, 1, (LPARAM)&col);
      gui_list_header_menu(list);

      /* hotkeys_describe gives "Action<TAB>Shortcut" lines. */
      hotkeys_describe(keys, sizeof(keys));
      for (line = strtok(keys, "\r\n"); line; line = strtok(NULL, "\r\n"))
      {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        memset(&it, 0, sizeof(it));
        it.mask = LVIF_TEXT;
        it.iItem = row;
        it.pszText = line;
        SendMessageA(list, LVM_INSERTITEMA, 0, (LPARAM)&it);
        it.iSubItem = 1;
        it.pszText = tab + 1;
        SendMessageA(list, LVM_SETITEMTEXTA, (WPARAM)row, (LPARAM)&it);
        row++;
      }

      theme_apply_to_window(dlg);
      {
        HWND header = ListView_GetHeader(list);
        if (header && theme_is_dark()) { SetWindowTheme(header, L"ItemsView", NULL); InvalidateRect(header, NULL, TRUE); }
      }
      SetDlgItemTextA(dlg, IDC_SHORTCUTS_HINT,
        "Change any of these under Input > Hotkeys. Player 1 keyboard defaults: W A S D for the directions, the numeric keypad for the fire buttons (4 5 6 over 1 2 3; the Neo Geo picture uses 1 2 4 5 for A B C D), Enter = Start, Right Shift = Coin (Input > Controls). A connected gamepad works without setup.");
      return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_COMMAND:
      if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
      {
        EndDialog(dlg, LOWORD(wp));
        return TRUE;
      }
      return FALSE;

    case WM_CLOSE:
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }

  return FALSE;
}

void dlg_shortcuts(HWND parent)
{
  gui_dialog_box(gui.large_ui ? IDD_SHORTCUTS_LARGE : IDD_SHORTCUTS, parent, shortcuts_proc);
}

static const char user_guide_text[] =
  "Every menu, the Settings, Controls, Volume and Latency, Game Options, Service Keys, Netplay, Cheat Search, Game Audit and Data Folders windows, and the command line, in one place. Keyboard shortcuts are in brackets (the default keys; Input > Hotkeys changes them). Hover over an option or a button in any window for a short description.\r\n"
  "\r\n"
  "FILE\r\n"
  "  Open Game... (Ctrl+O):\r\n"
  "   Pick a game set to play: the zip FinalBurn Neo uses (goldnaxe.zip), or a 7z or a disc image the core can open. Leave the sets zipped: the core opens the zip itself. A clone set needs its parent's zip in the same folder, and a BIOS set (neogeo.zip and the like) goes in the System folder or beside the game.\r\n"
  "\r\n"
  "  Game Folder... (Ctrl+R):\r\n"
  "   Shows the game list of your game folders. Double-click a game to play it; right-click for more choices (play with a saved state, cover image, edit cheats, clear the recently played list). The Refresh button on the toolbar reads every file again instead of using the saved game list.\r\n"
  "\r\n"
  "  Recent Files:\r\n"
  "   Your last games. If a game's file is gone, the program says so and asks whether to remove it from this list (and from Recently Played).\r\n"
  "\r\n"
  "  Game Information...:\r\n"
  "   The game's name, genre, whether it is a favorite, file size and location, the CRC32 of the file, the frame rate, the sound rate and picture size the core reports, what the game calls Player 1's buttons (A, B, C, X, Y, Z, Start, Select) and how many players it has. Right-click a row to copy its value.\r\n"
  "\r\n"
  "  Open FinalBurn Neo EX Folder:\r\n"
  "   Opens the program folder: the settings file, saves, states, screenshots, recordings, covers, Profiles and the System folder (the BIOS sets, the core's own data in System\\fbneo and the per-game option files in System\\fbneo\\DIPs). Settings > General > Data Folders changes where each one is.\r\n"
  "\r\n"
  "  Exit:\r\n"
  "   Quits.\r\n"
  "\r\n"
  "EMULATION\r\n"
  "  Pause (F2 / Pause), Stop (F3):\r\n"
  "   Freeze the game, or end it.\r\n"
  "\r\n"
  "  Pause Menu (Ctrl+P, or a gamepad button chosen under Controls > Gamepad Hotkeys):\r\n"
  "   While a game runs: pauses it and shows a small menu in the middle of the picture: Resume, Save State, Load State (the current slot), Save Screenshot, Sound Off / On, Fullscreen / Leave Fullscreen, Reset and Quit. Move with the arrow keys or the D-pad up and down, choose with Enter or the pad's A button, and leave with Esc or B (the game goes back to how it was before: paused or running). Not available in netplay. The key can be changed in Input > Hotkeys.\r\n"
  "\r\n"
  "  Reset (F4):\r\n"
  "   Reset is the board's reset. A DIP switch changed in Game Options is usually read when the game starts, so use Reset after changing one.\r\n"
  "  Clean Reset:\r\n"
  "   For Atomiswave games only (grayed for the others and in netplay). Reset keeps the credits of such a game, because the Flycast core keeps what the game saves in a file (Saves\\reicast\\<set>.nvmem) and reads it back when the game restarts. This item asks first, then starts the game again with that file deleted: the credits, the game's own settings and its high scores start again.\r\n"
  "\r\n"
  "  Load State:\r\n"
  "   Load State from Selected Slot (F8) restores the exact moment saved in the selected slot. Load State from Slot (keys 0-9) loads any of the slots 0-9 directly. Load State from File... loads a state file. Load Backup State loads one of the three rolling backups (Settings > Emulation > Backup State). Undo Load State (Ctrl+F8) puts the game back as it was before the last load.\r\n"
  "\r\n"
  "  Save State:\r\n"
  "   Save State to Selected Slot (F5) saves the exact moment into the selected slot. Save State to Slot (Shift+0 - Shift+9) saves into any slot. Save State to File... saves to a file you choose. Undo Save State (Ctrl+F5) puts the slot back as it was.\r\n"
  "\r\n"
  "  Select State Slot:\r\n"
  "   Choose slot 0-9 for F5 / F8 (F6 / F7 = previous / next). Each entry shows when the slot was last saved.\r\n"
  "\r\n"
  "  Manage States...:\r\n"
  "   Thumbnails of all ten slots: left-click loads one, right-click saves to it, saves it to a file or deletes it.\r\n"
  "\r\n"
  "  Fast Forward (Tab), Rewind (Backspace):\r\n"
  "   Fast Forward runs the game faster while the key is held (how fast: Fast Forward Speed in Settings > Emulation, 2x to 16x, 4x by default). Rewind runs it backwards through the last stretch of play (Settings > Emulation > Enable Rewind; it needs memory for a whole state of the game at every frame, so heavy boards need a large Rewind History Size).\r\n"
  "\r\n"
  "  Game Speed:\r\n"
  "   Slower, Normal and Faster change how fast the game runs (not in netplay).\r\n"
  "\r\n"
  "  Run-Ahead (Settings > Emulation > Input Lag):\r\n"
  "   Cuts the delay between pressing a button and seeing the result: the game runs one or two frames ahead with your input and is then put back. It needs a fast PC, is off in a netplay game, and is skipped for a game whose state cannot be saved. Turn it off if a game stutters or the sound crackles.\r\n"
  "\r\n"
  "  Auto Resume:\r\n"
  "   Saves the game when you close it and offers to carry on from there the next time.\r\n"
  "\r\n"
  "  Pause When Inactive:\r\n"
  "   Pauses while another window has focus.\r\n"
  "\r\n"
  "VIEW\r\n"
  "  View Mode, Style, Theme, Toolbars:\r\n"
  "   How the game list and the windows look: list or grid of covers, the Classic or Modern style, the colors, and which bars (toolbar, search bar, filter bar, status bar) are shown.\r\n"
  "\r\n"
  "  Game List:\r\n"
  "   List Spacing, the columns (Favorite, Name, Hardware, Manufacturer, Genre, Region, File Size, File Type, Year), Show Favorites Only, Show Recently Played, Clean Game Names, Show Grid Lines, Group by Hardware and Show Letter Strip.\r\n"
  "   Hide Incomplete Sets leaves out the sets that are missing files. Group Clones Under Parent lists each parent set with its clones right under it.\r\n"
  "   The filter bar narrows the list by hardware, manufacturer, genre and region. Each drop-down lists only what the games in your folders have (a game that is only in the recently played list is not counted). Reset brings back the whole list.\r\n"
  "\r\n"
  "  The game list:\r\n"
  "   The program knows the names FinalBurn Neo gives its sets: the list shows the full title, the hardware (System 16B, CPS1, Neo Geo MVS ...), the manufacturer and the year. A set that is missing files shows as \"[incomplete: N missing]\" (when Clean Game Names is off): every file the set needs (by its CRC-32) must be in its own zip or in the zips of its parent and BIOS sets. A zip the program does not know is listed by its file name as Unknown.\r\n"
  "\r\n"
  "  Always on Top, Reset Window Size:\r\n"
  "   Keep the window above the others, or put it back to the size Video > Window Size asks for.\r\n"
  "\r\n"
  "VIDEO\r\n"
  "  Window Size, Fullscreen (Alt+Enter):\r\n"
  "   1x to 10x the game's own picture, or fullscreen. Settings > Video has Fullscreen Mode (Borderless Window, or Exclusive Fullscreen that switches the screen to the Fullscreen Resolution), Fullscreen Monitor (which monitor the game goes fullscreen on) and Fullscreen Resolution.\r\n"
  "\r\n"
  "  Render Filter, Scaling Filter, Shaders:\r\n"
  "   Pixel-art scalers and CRT looks, how the picture is resized (Nearest to Bicubic), and librashader shader presets (64-bit only). Video > Shaders > Preset Browser lists the presets of the Shaders folder (every folder below it) in one window: type in the Search box to narrow the list (every word has to be in the name), and the preset you pick is used on the running game at once and kept (it is marked \"(in use)\" in the list); OK closes the window, Cancel puts back the preset that was in use when it opened. None switches shaders off, Parameters opens the preset's own settings (a list with a Search box and a slider; OK keeps the changes, Cancel puts the settings back) and Open Folder opens the Shaders folder.\r\n"
  "\r\n"
  "  Visual Effects:\r\n"
  "   Dither Smoothing, Integer Scaling, Flicker Blending, Brighten and Color Correction (the look of an arcade monitor: richer colors and a steeper tone curve).\r\n"
  "\r\n"
  "  Picture Adjustments and Scanlines:\r\n"
  "   Brightness, Contrast, Saturation, Gamma and Hue; dark lines between rows (25% to 100%).\r\n"
  "\r\n"
  "  Aspect Ratio, Rotation:\r\n"
  "   Core Provided is the shape the core asks for (4:3 for most games, 3:4 for vertical ones); also 1:1 (Square Pixels), 4:3 (Standard) and 16:9 (Widescreen). Rotation turns the picture by a quarter, half or three quarters of a turn.\r\n"
  "\r\n"
  "  Frameskip, Renderer, VSync, Variable Refresh Rate, Start Game in Fullscreen:\r\n"
  "   Speed and smoothness: skipping frames on a slow PC, GDI / Direct3D 9 / Direct3D 11 / Direct3D 12, waiting for the screen's refresh.\r\n"
  "\r\n"
  "  Adapter:\r\n"
  "   Which graphics card the Direct3D 9, 11 and 12 renderers use (Settings > Video). Auto lets Windows pick; the other choices are the cards Windows lists, without the software adapter. Changing it makes the renderer again. If the saved card is gone, Auto is used.\r\n"
  "\r\n"
  "  Settings > Video:\r\n"
  "   The same settings and more: Force 60 Hz Refresh Rate (the game runs at 60 Hz whatever its own rate is, which suits a 60 Hz screen but makes a game a little fast or slow) and Use 32-Bit Color Depth When Available (some games need it to look right). Both apply when the game starts.\r\n"
  "\r\n"
  "AUDIO\r\n"
  "  Mute (Ctrl+M):\r\n"
  "   Silences all sound; choose it again to hear it.\r\n"
  "\r\n"
  "  Tone and Effects:\r\n"
  "   LowPass Filter (FinalBurn Neo's own: it takes off the highs), Mono Output, Stereo Width, Bass Boost, Overdrive and Even Out Loudness.\r\n"
  "\r\n"
  "  Settings > Audio:\r\n"
  "   The same settings, plus Sample Rate (the game must be started again for it to apply) and Sample Interpolation and FM Interpolation (how the sound chips are smoothed to the output rate; the higher settings sound better and use more CPU).\r\n"
  "\r\n"
  "  Volume and Latency...:\r\n"
  "   Master volume, how many frames of sound are buffered, and a live level meter (see the Volume and Latency window below). The game's own sound settings are in Tools > Game Options.\r\n"
  "\r\n"
  "INPUT\r\n"
  "  Controls...:\r\n"
  "   Keys and gamepad buttons for up to six players (see the Controls window below). Coin is Select and Start is Start; B1 to B8 are FinalBurn Neo's own fire buttons 1 to 8. The picture in the window shows them as the board has them: Standard has B4 B5 B6 B8 over B1 B2 B3 B7, Neo Geo has AB CD ABC BCD over A B C D, Capcom has LP MP HP 3P over LK MK HK 3K and Sega has X Y Z over A B C (B7 and B8 are L and R). The window shows the names the running game gives the buttons.\r\n"
  "\r\n"
  "  Hotkeys...:\r\n"
  "   Change the keyboard shortcuts: double-click an action (or select it and press F2) and press the key you want, alone or with Ctrl, Shift or Alt; right-click an action for Restore Default, Clear and Clear All. A key can only be on one action (a clash asks first). Restore Defaults brings every original key back; OK keeps the changes and Cancel closes without them. The Disable Hotkeys box above the list switches every keyboard shortcut off (they stay in the list and work again when the box is cleared; the gamepad hotkeys are not affected).\r\n"
  "\r\n"
  "  Player Devices (Controls window, Extras tab): Player 1:\r\n"
  "   Gamepad / Keyboard, Light Gun (the mouse aims and shoots) or Mouse / Trackball (the pointer's movement is the ball). The choice is kept with the game in System\\fbneo\\DIPs\\<set>.cfg. FinalBurn Neo maps the aim of a gun game only when the port is a light gun. Settings > Input > Light Gun for Gun Games (off by default) makes Player 1 a light gun for a game the core describes as a light gun game, for that run only; a device chosen here is always kept.\r\n"
  "\r\n"
  "  Player Devices, Player 2:\r\n"
  "   The same choice for Player 2. There is only one mouse pointer, so the second gun or mouse is steered with the right stick of Player 2's gamepad: as a light gun the stick moves the aim over the picture (it stays where you leave it), B shoots, A and Y are the other buttons, and holding L aims off the picture so that a shot reloads (a crosshair is drawn into the picture in the shape, color and size chosen in Settings > Input); as a mouse / trackball the stick is the ball and B and A are its buttons. Kept with the game in System\\fbneo\\DIPs\\<set>.cfg. Not in netplay (there, the mouse of each PC is its first player's gun or mouse).\r\n"
  "\r\n"
  "  Two Mice (One for Each Player) (Settings > Input > Mouse):\r\n"
  "   Gives Player 1 and Player 2 a mouse each (both set to Light Gun or Mouse / Trackball under Player Devices). Switch it on, then move the mouse for Player 1 and then the one for Player 2: the program takes the first two mice that move, and a third is ignored. A gun's aim is the movement of its own mouse (the pointer is hidden over the picture; each gun has a crosshair drawn in the picture); a shot with the aim pushed to the edge of the picture is a shot off the screen (a reload). A mouse / trackball takes the movement and the buttons as they are. It starts off each time the program starts, and is not used in netplay. Settings > Input > Confine Mouse keeps the pointer in the picture.\r\n"
  "\r\n"
  "  Left Stick is Analog (Settings > Input):\r\n"
  "   The sticks and triggers of a gamepad go to the game as analog values (steering, flight sticks, pedals). The core still turns the left stick into directions for games that only have a joystick. Off: the left stick is a joystick (Stick Directions in Settings applies).\r\n"
  "\r\n"
  "  4-Way Stick (No Diagonals) (Settings > Input):\r\n"
  "   For games made for a 4-way stick (many maze and puzzle games). The joystick and the left stick never give a diagonal: if two directions at right angles are held, the one held first stays until it is let go, and opposite directions cancel. It applies to every player and every game until you switch it off, and the left stick is then a D-pad, not an analog stick.\r\n"
  "\r\n"
  "  Service Keys...:\r\n"
  "   Keys for the service and test buttons some boards ask for (the core puts them on Player 1's R3, L3, L2 and R2); the window names what the running game calls each. The game's own test menu is opened by holding Start of Player 1 for a second (Settings > Input > Test Menu Buttons, or Game Options > Diagnostic Input for one game, changes it).\r\n"
  "\r\n"
  "  Per-Game Controls:\r\n"
  "   Gives the running game controls of its own, kept in Profiles\\<game name>.cfg (the full name of the game, such as Metal Slug - Super Vehicle-001.cfg; the same name is shared by sets that differ only in a tag in brackets). Changes made while it runs go back into the file when the game closes. Switch it off to delete the file and use the program's own controls again.\r\n"
  "\r\n"
  "  Enable Background Input:\r\n"
  "   Keep reading keys and pads while another window has focus.\r\n"
  "\r\n"
  "  Rumble (Settings > Input):\r\n"
  "   When a game rumbles, an Xbox-style gamepad vibrates (XInput pads only). Most games do not rumble.\r\n"
  "\r\n"
  "  SOCD (Controls window):\r\n"
  "   What happens when two opposite directions are held at once: Off passes both, Neutral cancels both, Last Input lets the one pressed last win (4 or 8 way), First Input keeps the first, Up Over Down and Down Over Up let one direction always win. It is FinalBurn Neo's own setting, one for all players; the default is Last Input (8 Way). A netplay game always uses the default.\r\n"
  "\r\n"
  "TOOLS\r\n"
  "  Cheats... (Ctrl+C):\r\n"
  "   The cheats FinalBurn Neo has for the running game, each with its values (Off, On, or several levels). Pick a row and change its value in the box under the list: the core is told at once. The cheats come from the game's cheat file, <set>.ini in System\\fbneo\\cheats in the System folder (take the files from the cheat pack of FinalBurn Neo, github.com/finalburnneo/FBNeo-cheats; right-click > Edit Cheats opens the same window without starting the game); a game without such a file shows an empty list. The core switches them off while a game starts or resets (a cheat can keep a game from booting) and the program puts your choices back a few seconds later. Your choices are kept with the game in System\\fbneo\\DIPs\\<set>.cfg. Not in netplay. FinalBurn Neo has no raw code entry (Game Genie, Action Replay): only its own cheat files. Save Cheats for Next Start (bottom of the Cheats window) keeps the cheats you chose and switches them on again when the game starts; clear it to start every time with all cheats off.\r\n"
  "\r\n"
  "  Cheat Search...:\r\n"
  "   Finds where the running game keeps a value (lives, energy, credits), and freezes or changes it, or saves it as a cheat (see the Cheat Search window below).\r\n"
  "\r\n"
  "  Game Options...:\r\n"
  "   Every option the core offers for the running game: its DIP switches first (difficulty, lives, coinage, region ...), then its other settings. Pick a row and change its value in the box under the list; the core is told at once. The Show drop-down narrows the list to one group of options. Each game keeps its values in System\\fbneo\\DIPs\\<set>.cfg and they come back when it starts. Restore Defaults puts the game's options back to their defaults. OK keeps what you changed; Cancel (also Esc and the X) puts every option back as it was when the window opened.\r\n"
  "\r\n"
  "  Game Audit...:\r\n"
  "   Checks every set of the game list: complete, incomplete (with the files that are missing, by name) or not recognized (see the Game Audit window below).\r\n"
  "\r\n"
  "  Netplay..., Stop Netplay:\r\n"
  "   Play a game with a friend over a network (see the Netplay window below).\r\n"
  "\r\n"
  "  Record:\r\n"
  "   Record Animated GIF, Video + Audio (MP4), Audio Only (WAV), Stop Recording, and Record Input... / Play Input Recording... / Stop Input Recording (the game's start and every frame of the buttons).\r\n"
  "\r\n"
  "  Save Screenshot (F12):\r\n"
  "   Saves the picture as it is on screen, with Settings > Video > Screenshot Output deciding what it contains.\r\n"
  "\r\n"
  "OPTIONS\r\n"
  "  Settings...:\r\n"
  "   The options of the menus, and some more, on six tabs: General, Video, Audio, Input, Emulation and OSD. Hover over an option for a description. Settings > General > Data Folders opens the Data Folders window.\r\n"
  "\r\n"
  "  Language:\r\n"
  "   The language of the menus and windows (Languages folder).\r\n"
  "\r\n"
  "HELP\r\n"
  "  Keyboard Shortcuts (F1), User Guide, About:\r\n"
  "   The list of shortcuts, this guide, and the program's version and credits.\r\n"
  "\r\n"
  "  Check for Core Updates...:\r\n"
  "   Looks on the libretro build server for a newer FinalBurn Neo core than the one in the Plugins folder and for a newer Flycast core (the one of the Atomiswave games; it is offered for download too when the Plugins folder has none yet), and shows both in one dialog (the item is grayed while a game runs: the core is in use then). If a core is newer it asks once, downloads the newer ones, checks that it is a core for this program and puts it in the Plugins folder; the old core is kept as fbneo_libretro-64.dll.bak (-32 in the 32-bit program), so you can put it back by renaming. When it is done it asks whether to restart the program. Nothing is replaced without your Yes, and a core update can change how games behave, so keep the .bak if you want to go back.\r\n";

static const char guide_bios_text[] =
  "BIOS AND SET FILES\r\n"
  "Game sets stay zipped. FinalBurn Neo opens the zip itself and looks for what else it needs by name.\r\n"
  "\r\n"
  "Where:\r\n"
  "- The game's zip:\tin a folder of the game list.\r\n"
  "- A parent set:\tthe zip of a clone's parent, in the same folder as the clone.\r\n"
  "- A BIOS set:\tneogeo.zip, pgm.zip, decocass.zip and the like: in the System folder (File > Open FinalBurn Neo EX Folder, then System) or beside the game. The core's own data (hiscore.dat, cheats, IPS patches, samples, the per-game option files) is in System\\fbneo.\r\n"
  "- High scores, NVRAM:\tthe core writes the NVRAM and EEPROM files in the Saves folder. High scores also need FinalBurn Neo's hiscore.dat in System\\fbneo (Settings > Emulation > Save High Scores).\r\n"
  "\r\n"
  "The list marks a set that is missing files as \"[incomplete: N missing]\" (when Clean Game Names is off; Game Audit always lists them). The check is by each file's CRC-32 against FinalBurn Neo's arcade list, so a set from another version of FinalBurn Neo counts as missing files too. A set that FinalBurn Neo cannot start shows its own error screen with what is wrong.\r\n";

/* One page of text, split at run time into its sections (a header is a line
   with no indent, in capitals; entries are the indented lines under it) so the
   guide can be browsed by section and filtered by a search word. */
#define GUIDE_MAX_SECTIONS 24

static const char guide_extra_text[] =
  "ATOMISWAVE GAMES\r\n"
  "  What They Are:\r\n"
  "   The sets of the Sammy Atomiswave board: Metal Slug 6, The King of Fighters XI and NeoWave, Samurai Shodown VI, NeoGeo Battle Coliseum, The Rumble Fish 1 and 2, Guilty Gear Isuka and the others. FinalBurn Neo does not emulate that board, so the Flycast core runs them. They are in the game list under the hardware Sammy Atomiswave.\r\n"
  "  What You Need:\r\n"
  "   Plugins\\flycast_libretro-64.dll (flycast_libretro-32.dll for the 32-bit program), the BIOS set awbios.zip (zipped) in the System folder, the game's zip named as MAME names it (mslug6.zip), and Direct3D 11 as the renderer (Settings > Video). Flycast draws with the graphics card, so with another renderer the game does not start and a box says so.\r\n"
  "  What Works:\r\n"
  "   Render filters, shaders, scanlines, screenshots, recordings, save states, Rewind, Cheat Search and the cheats. The left stick works as the D-pad. Rewind keeps a state about four times a second, so letting go of it can take a moment while the game runs on to the picture that was shown. Run-Ahead is off. Netplay is allowed but has not been tried: both PCs need the same game, core, program and Game Options; the state of the game (37 MB) is compared between them about every two seconds.\r\n"
  "  Controls:\r\n"
  "   The board has five buttons, A B C D E. The core names four (A, B, X, Y); the fifth, E (the special attack of KOF XI), is the R button of the pad, which it does not name. The Controls window shows its own 5 Buttons (Atomiswave) picture, A C E over B D (E is Numpad 3 and the Right Bumper by default). Free play is on at first (Flycast's own setting), so no coin is needed.\r\n"
  "  Service and Test Menu:\r\n"
  "   It works only when Flycast's own Allow Service Buttons setting is on in Game Options (the service and test buttons are L3 and R3 of the pad). The program does not set it for you.\r\n"
  "  Light Gun Games:\r\n"
  "   Ranger Mission, Extreme Hunting 1 and 2, Sports Shooting USA and Sega Clay Challenge: when one starts, Player 1 is made a light gun and the program's crosshair shows over the picture, for that run only (nothing is saved, the next game starts as before).\r\n"
  "  Cheats:\r\n"
  "   The Flycast core has no cheats of its own: the program applies them. Add Cheat in the Cheat Search window writes the address into the game's cheat file (System\\fbneo\\cheats\\<set>.ini); start the game again and switch the cheat on in Tools > Cheats. A cheat writes its bytes into the main RAM (addresses from 0C000000) after each frame, a few seconds after the game has started.\r\n"
  "  Grayed Settings:\r\n"
  "   The settings that are options of the FinalBurn Neo core and do nothing for these games are grayed while one runs: Run-Ahead, Neo Geo Mode, Memory Card, Allow Patched Romsets, CPU Clock, Analog Speed, Diagnostic Input, the core's crosshair, Core Sample Rate, Sample and FM Interpolation, the low-pass filter, Save High Scores, Force 60 Hz, 32-Bit Color Depth, Frameskip, and SOCD in the Controls window. Your choice is kept for the next FinalBurn Neo game.\r\n"
  "  Game Options:\r\n"
  "   Flycast's own settings (alpha sorting, anisotropic filtering, CPU clock and so on). The settings that belong to the Dreamcast (memory cards, cable, language, network) are left out, and so are the picture size, which is the game's own 640 x 480, and threaded rendering, which is kept off.\r\n"
  "\r\n"
  "CONTROLS WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Input > Controls... or the Controls button on the toolbar. It has a tab for each of the six players and an Extras tab. Players 3 and 4 start with gamepads 3 and 4 and no keyboard keys; Players 5 and 6 (a few games, such as the six-player X-Men, use them) start with no pad and no keys: choose a device and set their keys or buttons. A netplay game has four players.\r\n"
  "  Buttons of the Pad:\r\n"
  "   Click a button, then press the key or gamepad button you want. The same press works for keyboard and pad. Esc or a right click cancels. A pad button can have two keys (or two gamepad buttons): Shift+click it, or right-click it and choose Set Second Key (or Set Second Button), to add a second one, and either presses it (Player 1 starts with W A S D and the arrow keys for the directions). The row then shows both, like W / Up. Clear removes both. A key or button can only be on one place: giving it to another button takes it away from the first.\r\n"
  "   B1 to B8 are FinalBurn Neo's fire buttons 1 to 8 (the Controls window and the Game Information window show the names the game gives them, or the usual ones of its hardware); Start is Start and Coin is Coin.\r\n"
  "  Input Devices:\r\n"
  "   Which gamepad (or the keyboard) the window shows and reads; the arrow next to it looks for pads again. Xbox pads (and others that Windows shows as one) are read as XInput pads; other pads and joysticks are read through DirectInput.\r\n"
  "  Turbo and Turbo Rate:\r\n"
  "   The Turbo box beside each fire button (B1 to B8) makes that button fire again and again while it is held. Turbo Rate sets how fast: Slower, Slow, Medium (the default), Fast or Faster.\r\n"
  "  Deadzone:\r\n"
  "   How far a stick has to move before it counts.\r\n"
  "  Profile:\r\n"
  "   Load, New, Save and Delete keep whole control setups (the keys and buttons of every player, deadzones, turbo rate and combos) in the Profiles folder.\r\n"
  "  Layout (under the picture):\r\n"
  "   Which picture of the pad is shown. Automatic follows the running game (four buttons for a Neo Geo game, six for a Capcom board, X Y Z over A B C for a Mega Drive, A C E over B D for an Atomiswave game) and is the Standard picture when no game runs; or choose Standard, 4 Buttons (Neo Geo), 6 Buttons (Capcom), 6 Buttons (Sega) or 5 Buttons (Atomiswave). The picture, the spots you click, and the names and order of the Buttons frame all follow the layout. A running game with fewer buttons than the picture (many arcade games have one to three) shows the unused buttons dimmed.\r\n"
  "  Auto Assign...:\r\n"
  "   Goes through the buttons in turn so you only press the keys: the directions, Start and Coin, then the fire buttons (bottom row first, then the top row; the Neo Geo layout stops after D). Esc stops it.\r\n"
  "  Gamepad Hotkeys...:\r\n"
  "   Puts shortcuts (fast forward, rewind, states, pause, screenshot and more) on pad buttons; an optional hold button keeps the pad free for the game until it is held.\r\n"
  "  Test Keys:\r\n"
  "   Try your keys: while it is ticked the keyboard no longer moves around or presses buttons in this window, so you can press any key or pad button and see its spot light.\r\n"
  "  Extras Tab (Combos):\r\n"
  "   Combos make one key press the buttons of several: a trigger (a key or pad button) and a list of actions, optionally held or with pauses between them. Click How It Works in the tab for an example. Player Devices, on the same tab, sets the device of Player 1 and Player 2 for the running game.\r\n"
  "  Restore Defaults:\r\n"
  "   This Tab puts the player that shows (or the combos, on the Extras tab) back to its defaults; All Tabs does it for every player. It also puts the Layout back to Automatic and SOCD back to its default. The default keyboard keys of Player 1 are W A S D for the directions and the numeric keypad for the fire buttons, which follow the layout too: Standard, Capcom and Sega have 4 5 6 over 1 2 3 (Neo Geo: 1 2 4 5 for A B C D, the top row none; B7 and B8 have no key). The default gamepad buttons follow the layout: on an Xbox pad the Standard picture has B1 X, B2 A, B3 B, B4 Y, B5 RB and B6 RT, the Sega picture has the same places (A X, B A, C B, X Y, Y RB, Z RT), and Neo Geo and Capcom keep the buttons they always had. Other pads get the same places. Buttons you set yourself are never changed.\r\n"
  "\r\n"
  "GAME OPTIONS WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Tools > Game Options... while a game runs.\r\n"
  "  The List:\r\n"
  "   One row for each option the core offers: the DIP switches of the board first, then the core's other settings (frame skip, hi-scores, diagnostic input and so on); the cheats are in their own window. The Value column is the one in use; the Default column shows the original value of anything you changed. The search box narrows the list (it also looks at the values), the Show drop-down shows one group of options, and Changed only shows just the options you changed; the title says how many are listed. The core's own help text for the picked row shows under the list.\r\n"
  "  Changing a Value:\r\n"
  "   Pick a row, then pick a value in the box under the list, or click its Value (or double-click the row) to choose from a list. Reset This One puts that option back to its default. The core is told at once; a DIP switch is usually read when the game starts, so use Emulation > Reset after changing one.\r\n"
  "  Restore Defaults:\r\n"
  "   Puts every option of this game back to its default (it asks first).\r\n"
  "  Where They Are Kept:\r\n"
  "   In System\\fbneo\\DIPs\\<set>.cfg, only the values that are not the default, together with the Player 1 device (pad, light gun or mouse). They are applied when the game starts. In netplay both PCs must have the same values.\r\n"
  "\r\n"
  "SERVICE KEYS WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Input > Service Keys...\r\n"
  "  The Rows:\r\n"
  "   Four extra buttons of Player 1 (R3, L3, L2, R2) that boards use for service and test switches. While a game runs each row shows what the game calls it (\"Service 1\") or \"Not used by this game\". Click a box and press a key; Backspace or Delete clears it. The pad button next to it does the same for Player 1's gamepad: click it, then press the button (Esc cancels, Shift+click clears). Defaults: F9 for R3 and F11 for L3. Restore Defaults puts the defaults back.\r\n"
  "  The Game's Test Menu:\r\n"
  "   Hold Start of Player 1 for about a second (Settings > Input > Test Menu Buttons, or the core's Diagnostic Input option in Game Options for one game, changes the combination or turns it off).\r\n"
  "\r\n"
  "NETPLAY WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Tools > Netplay...\r\n"
  "  Before You Start:\r\n"
  "   All the PCs need the same game set (the same file), the same program and the same game options. The pads, and the light gun, mouse and analog sticks, are sent. The Player Devices of Player 1 and Player 2 (Controls > Extras) must be the same on all PCs (the connection is refused if not).\r\n"
  "  Host:\r\n"
  "   Pick a port (55455 by default), an input delay (1 to 4 frames), how many PCs play (2 to 4) and, if you like, a session code, then press Host. The game starts when all the PCs have joined (the status bar counts them). The host is Player 1 (and, with two PCs and a second pad, Player 3).\r\n"
  "  Join:\r\n"
  "   Press Find Hosts and choose the host (or type its address), enter the code and press Join. Guests join in turn: the first is Player 2 (and, with two PCs and a second pad, Player 4), the next Player 3, then Player 4.\r\n"
  "  Two, Three or Four PCs:\r\n"
  "   Every guest talks to the host, who puts the inputs of all the PCs together; the host's PC is the one that must stay connected. With two PCs each can have two players: its Player 1 controls (Controls window) are its first player and its Player 2 controls its second (the host's two are Players 1 and 3, the guest's Players 2 and 4). With three or four PCs each has one player, on its Player 1 controls (PC n is Player n). A lost connection is given a minute to come back in a session of two PCs; with more, a player who drops ends the session.\r\n"
  "  Guns, Mice and Sticks:\r\n"
  "   A light gun or mouse works for the host's Player 1 and the first guest's Player 2, each with the PC's own mouse (set that PC's mouse by the device of that player). The sticks and triggers of every player are sent. The other players' guns are drawn as crosshairs in the picture.\r\n"
  "  During a Session:\r\n"
  "   Both games start again from power-on together. The status bar shows the ping. Pause, reset, states, rewind, fast forward, Game Options and device changes are locked, and so are the Settings that change the game itself (Neo Geo Mode, Memory Card, Allow Patched Romsets, CPU Clock).\r\n"
  "  If Something Differs:\r\n"
  "   A setting that differs between the PCs refuses the connection and names it; the games are compared every second. Settings that only affect your own PC (SOCD, interpolation, LowPass, rumble, 32-bit color) are not compared; SOCD and Save High Scores are set the same for everyone.\r\n"
  "  Open the Port on My Router Automatically (UPnP):\r\n"
  "   Lets friends outside your network join with your public address (UPnP). Otherwise forward the port yourself; Windows Firewall may ask to allow TCP 55455 and UDP 55456.\r\n"
  "\r\n"
  "CHEAT SEARCH WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Tools > Cheat Search... while a game runs (not during netplay). The window stays open while you play: the game goes on behind it, even with Pause When Inactive on.\r\n"
  "  The Idea:\r\n"
  "   A game keeps a number such as your lives at some address of its memory. You look at all the memory once, play until the number changes, and keep only the addresses whose value changed the way you expect; after a few rounds one or two addresses are left.\r\n"
  "  First Scan, Next Scan, Undo Scan:\r\n"
  "   First Scan looks at all the memory the core shows and starts a search. Next Scan keeps the addresses whose value now fits the Find setting, compared with the last scan. Undo Scan takes the last Next Scan back (one step). The list shows up to 500 addresses with the area of memory, the value now and the value at the scan before.\r\n"
  "  Size and Find:\r\n"
  "   Size is how many bits the value has: 8, 16 or 32. Find is how Next Scan chooses: Equal to the Value, Not Equal to the Value (type the number in the Value box), Changed, Not Changed, Increased or Decreased.\r\n"
  "  Example:\r\n"
  "   With 3 lives: First Scan. Lose a life. Find: Equal to the Value, Value 2, Next Scan. Repeat with 1 if many addresses are left. Select the address that is left.\r\n"
  "  Freeze / Unfreeze, Unfreeze All, Change Value:\r\n"
  "   The Freeze button, under the table, writes the Value (or the address's own value when the box is empty) into the selected address after every frame, so it never changes; it then reads Unfreeze, and pressing it lets that address go. Unfreeze All lets every frozen address go. To write a number into an address once, double-click its Value in the list: a Change Value window asks for the number. Frozen values end when the game is closed.\r\n"
  "  Add Cheat:\r\n"
  "   Puts the selected address into the game's cheat file (System\\fbneo\\cheats\\<set>.ini, FinalBurn Neo's own format) under the name you type. The core does not say which CPU the memory belongs to nor how it orders the bytes: CPU is 0 (the main CPU) unless you type another number, and Swap Pairs is for boards that keep 16-bit words swapped. If the saved cheat does nothing in the game, change one of them and save it again. Start the game again, then switch the cheat on in Tools > Cheats.\r\n"
  "  When It Does Not Work:\r\n"
  "   A game whose core shows no memory cannot be searched (the window says so).\r\n"
  "\r\n"
  "GAME AUDIT WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Tools > Game Audit... (no game is needed).\r\n"
  "  The List:\r\n"
  "   Every set of the game list with its file, full name, hardware and state: Complete, Incomplete (how many files are missing) or Not recognized (not in FinalBurn Neo's arcade list). Type in the box to search; the Show drop-down above the list shows All, Complete, Incomplete or Not Recognized sets. Click a column title to sort by it (click again to reverse). The line under the list counts them.\r\n"
  "  What Is Missing:\r\n"
  "   Pick a set to see below the list which files it lacks (by name and CRC-32) and which parent or BIOS zips it needs but cannot find: beside it, in the System folder, or in your other Game Folders (the program then links the parent for the core when the game starts).\r\n"
  "  Scan Again, Save Report:\r\n"
  "   Scan Again reads every folder and zip anew. Save Report writes the incomplete and not recognized sets, with their missing files, to a text file.\r\n"
  "  How It Checks:\r\n"
  "   Only the zip directories are read, and each file's CRC-32 is compared with FinalBurn Neo's arcade list, so a set from another version of FinalBurn Neo can count as incomplete.\r\n"
  "\r\n"
  "VOLUME AND LATENCY WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Audio > Volume and Latency...\r\n"
  "  The Sliders:\r\n"
  "   Master Volume is the overall loudness. Buffered Frames is how many frames of sound are kept ready: fewer means less delay, more means less chance of crackle on a slow PC. Live Level shows what is playing. The changes are heard while you move a slider; Cancel puts the old values back and Restore Defaults sets the original ones.\r\n"
  "\r\n"
  "DATA FOLDERS WINDOW\r\n"
  "  Where It Is:\r\n"
  "   Settings > General > Data Folders...\r\n"
  "  The Folders:\r\n"
  "   One box for each folder: System, Images, Languages, Profiles, Recordings, Saves, Screenshots, Shaders and States. Type a path or use the button beside a box to choose a folder; .\\Name (or an empty box) means the folder beside the program. Files in the old place are not moved. System holds the BIOS sets and the core's own data (System\\fbneo). Restore Defaults puts every folder back beside the program. Hover over a box to see what its folder holds.\r\n"
  "\r\n"
  "COMMAND LINE\r\n"
  "  Starting a Game:\r\n"
  "   \"FinalBurn Neo EX.exe\" [options] <game set>. The game set is the first argument that is not an option, so a front end can start a game this way.\r\n"
  "  Options:\r\n"
  "   -f or --fullscreen: start the game in fullscreen. -w or --windowed: start it in a window. -x or --exit-on-close: quit the program when the game is closed. -s N or --state N: load state slot N when the game starts. --state-file FILE: load a state file. -m or --mute: start muted. --no-sound: do not open the sound device. --runahead N: Run-Ahead of 0, 1 or 2 frames. --fast-forward N (or --ff N): Fast Forward speed, 2 to 16 frames per shown frame. -p or --paused: start paused. --scale N: window size. --profile NAME: use a Controls profile. --config FILE: use another settings file. -h or --help: show this list. Options given on the command line apply to that launch only; they are not saved.\r\n";

static struct
{
  char *text;                          /* working copy, lines end in \n */
  int   count;                         /* sections, [0] = introduction */
  const char *name[GUIDE_MAX_SECTIONS];
  char *first[GUIDE_MAX_SECTIONS];     /* first line (the header) of each */
  char *end[GUIDE_MAX_SECTIONS];
} guide;

static int guide_is_header(const char *line)
{
  const char *p = line;
  int letters = 0;

  if (*p == ' ' || *p == '\r' || *p == '\n' || *p == '\0' || *p == '\t') return 0;
  for (; *p && *p != '\r' && *p != '\n'; p++)
  {
    if (*p >= 'a' && *p <= 'z') return 0;
    if (*p >= 'A' && *p <= 'Z') letters++;
  }
  return letters >= 3;
}

/* A title of the guide has a \1 in front of it, an item (the name of a menu item or an option) a \2, put there while the text is still English:
   what a line is does not depend on how it reads in another language (a title in Chinese has no capital letters, a full-width colon is not a
   colon). The translation of a line keeps the mark; the page leaves it out. */
static int guide_item_line(const char *p, int l)
{
  return l > 3 && p[0] == ' ' && p[1] == ' ' && p[2] != ' ' && p[l - 1] == ':';
}

static char *guide_mark(const char *text)
{
  size_t n = strlen(text);
  char *out = (char *)malloc(n * 2 + 16), *o = out;
  const char *p = text;

  if (!out) return NULL;
  while (*p)
  {
    const char *eol = strchr(p, '\n');
    size_t len = eol ? (size_t)(eol - p) + 1 : strlen(p);          /* (with its line end) */
    int l = (int)len;

    while (l > 0 && (p[l - 1] == '\r' || p[l - 1] == '\n')) l--;
    if (p[0] != '\1' && p[0] != '\2')
    {
      if (guide_is_header(p)) *o++ = '\1';
      else if (guide_item_line(p, l)) *o++ = '\2';
    }
    memcpy(o, p, len);
    o += len;
    p += len;
  }
  *o = '\0';
  return out;
}

/* The whole guide: the menus, then the windows (Settings is made from its own table of options, so it cannot fall behind). */
static void guide_parse(void)
{
  char *p;
  int s = 0;
  size_t cs = settings_guide_text(NULL, 0), need = sizeof(user_guide_text) + sizeof(guide_extra_text) + sizeof(guide_bios_text) + cs + 16;

  guide.text = (char *)malloc(need);
  if (!guide.text) return;
  lstrcpyA(guide.text, user_guide_text);
  lstrcatA(guide.text, "\r\n");
  settings_guide_text(guide.text + lstrlenA(guide.text), cs + 1);
  lstrcatA(guide.text, "\r\n");
  lstrcatA(guide.text, guide_extra_text);
  lstrcatA(guide.text, "\r\n");
  lstrcatA(guide.text, guide_bios_text);                       /* the firmware files come last */
  lstrcatA(guide.text, "\r\n");
  {
    char *m = guide_mark(guide.text);                           /* (before it is translated) */

    if (m) { free(guide.text); guide.text = m; }
  }
  if (i18n_on)                                                 /* a language: the guide is translated a line at a time */
  {
    char *t = i18n_block(guide.text);

    if (t) { free(guide.text); guide.text = t; }
  }

  guide.name[0] = tr("Introduction");
  guide.first[0] = guide.text;

  for (p = guide.text; *p; )
  {
    char *eol = strchr(p, '\n');
    if (!eol) eol = p + lstrlenA(p) - 1;

    if (p[0] == '\1' && s + 1 < GUIDE_MAX_SECTIONS)
    {
      guide.end[s] = p;
      s++;
      guide.first[s] = p;
      guide.name[s] = p;               /* trimmed to the line when listed */
    }
    p = eol + 1;
  }
  guide.end[s] = p;
  guide.count = s + 1;
}

/* What each paragraph of the page looks like. */
enum { GD_H1, GD_H2, GD_PARA, GD_ROW, GD_LOGO, GD_CTITLE, GD_CENTER };
typedef struct { int start, len, type, label; } GuidePara;

/* The first page shows the logo in the middle, with the credits under it: the page keeps room for the logo at its top and a picture window
   on the text box covers that room (see guide_logo_place). */
static int guide_logo_on;                       /* the page shown is the first one */
#define GUIDE_LOGO_H TBS(96)                    /* the logo's height, in pixels */
#define GUIDE_LOGO_MARGIN TBS(12)               /* the room above and below it */
static HWND guide_logo_wnd;                     /* a picture window on the text box, over the room kept for the logo */
static int guide_logo_w;

/* The logo's window covers all the room kept for the logo (so nothing of the line under it shows through, and a click on it selects no text). */
#define GUIDE_LOGO_ROOM (GUIDE_LOGO_H + 2 * GUIDE_LOGO_MARGIN)

/* Puts the logo's window where the room for it is now (the text may have scrolled or the box been resized); hides it when it is not in view. */
static void guide_logo_place(HWND rich)
{
  RECT cr;
  POINT pt;
  int y;

  if (!guide_logo_wnd) return;
  if (!guide_logo_on) { ShowWindow(guide_logo_wnd, SW_HIDE); return; }
  GetClientRect(rich, &cr);
  pt.x = pt.y = 0;
  SendMessage(rich, EM_GETSCROLLPOS, 0, (LPARAM)&pt);              /* how far the page is scrolled: the room for the logo is at its very top */
  y = -pt.y;
  if (y + GUIDE_LOGO_ROOM <= 0 || y >= cr.bottom) { ShowWindow(guide_logo_wnd, SW_HIDE); return; }
  {
    RECT cur;
    int x = (cr.right - guide_logo_w) / 2;
    GetWindowRect(guide_logo_wnd, &cur);
    MapWindowPoints(NULL, rich, (POINT *)&cur, 2);
    if (IsWindowVisible(guide_logo_wnd) && cur.left == x && cur.top == y) return;           /* already there */
    SetWindowPos(guide_logo_wnd, HWND_TOP, x, y, guide_logo_w, GUIDE_LOGO_ROOM, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    RedrawWindow(rich, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);      /* (the room may still show the other page: the box and the logo over it are painted at once) */
  }
}

/* The logo: the arrow stays the pointer, and a click on it selects nothing behind it. */
static LRESULT CALLBACK guide_logo_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
  (void)id; (void)ref;
  switch (msg)
  {
    case WM_SETCURSOR:
      SetCursor(LoadCursor(NULL, IDC_ARROW));
      return TRUE;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
      return 0;

    case WM_NCDESTROY:
      RemoveWindowSubclass(h, guide_logo_proc, 1);
      break;
  }
  return DefSubclassProc(h, msg, wp, lp);
}

/* The window with the logo on the color of the page (a picture window cannot blend: the logo is laid over that color pixel by pixel first). */
static void guide_logo_make(HWND rich, COLORREF bg)
{
  HBITMAP logo, img;
  BITMAPINFO bi;
  unsigned char *src, *dst;
  void *dbits = NULL;
  int w = 0, x, y;
  HDC sc;

  logo = gui_logo_bitmap(GUIDE_LOGO_H, &w);
  if (!logo) { gui_log("User Guide: the logo could not be made"); return; }

  ZeroMemory(&bi, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -GUIDE_LOGO_ROOM;                      /* top-down */
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  sc = GetDC(NULL);
  src = (unsigned char *)malloc((size_t)w * GUIDE_LOGO_ROOM * 4);
  img = CreateDIBSection(sc, &bi, DIB_RGB_COLORS, &dbits, NULL, 0);
  dst = (unsigned char *)dbits;
  bi.bmiHeader.biHeight = -GUIDE_LOGO_H;                         /* (the picture itself is read at its own height) */
  if (src && dst && GetDIBits(sc, logo, 0, GUIDE_LOGO_H, src, &bi, DIB_RGB_COLORS) == GUIDE_LOGO_H)
  {
    for (y = 0; y < GUIDE_LOGO_ROOM; y++)
      for (x = 0; x < w; x++)
      {
        int sy = y - GUIDE_LOGO_MARGIN;                              /* the room above and below the picture is the page's color */
        const unsigned char *p = src + ((size_t)(sy < 0 ? 0 : sy >= GUIDE_LOGO_H ? GUIDE_LOGO_H - 1 : sy) * w + x) * 4;      /* premultiplied B G R A */
        unsigned char *q = dst + ((size_t)y * w + x) * 4;
        int inv = (sy < 0 || sy >= GUIDE_LOGO_H) ? 255 : 255 - p[3];
        q[0] = (unsigned char)((inv == 255 ? 0 : p[0]) + GetBValue(bg) * inv / 255);
        q[1] = (unsigned char)((inv == 255 ? 0 : p[1]) + GetGValue(bg) * inv / 255);
        q[2] = (unsigned char)((inv == 255 ? 0 : p[2]) + GetRValue(bg) * inv / 255);
        q[3] = 255;
      }
    if (!guide_logo_wnd)
    {
      /* The text box paints over a window put on it unless it leaves its children alone. */
      SetWindowLong(rich, GWL_STYLE, GetWindowLong(rich, GWL_STYLE) | WS_CLIPCHILDREN);
      guide_logo_wnd = CreateWindowExA(0, "STATIC", "", WS_CHILD | SS_BITMAP | SS_NOTIFY, 0, 0, w, GUIDE_LOGO_ROOM, rich, NULL, g_inst, NULL);
      if (guide_logo_wnd) SetWindowSubclass(guide_logo_wnd, guide_logo_proc, 1, 0);
    }
    if (guide_logo_wnd)
    {
      HBITMAP old = (HBITMAP)SendMessage(guide_logo_wnd, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)img);
      if (old) DeleteObject(old);
      guide_logo_w = w;
      img = NULL;                                                    /* (the window has it now) */
    }
  }
  if (img) DeleteObject(img);
  free(src);
  ReleaseDC(NULL, sc);
  DeleteObject(logo);
}

static void guide_title_case(char *title)
{
  int k, up = 1;

  for (k = 0; title[k]; k++)
  {
    if (title[k] == ' ') up = 1;
    else if (up) up = 0;
    else if (title[k] >= 'A' && title[k] <= 'Z') title[k] = (char)(title[k] + 32);
  }
  if (!strncmp(title, "Bios", 4)) memcpy(title, "BIOS", 4);                 /* an acronym */
  if (!strncmp(title, "Ram ", 4)) memcpy(title, "RAM", 3);                  /* another */
  if (!strncmp(title, "Rom ", 4)) memcpy(title, "ROM", 3);                  /* and another */
  { char *w = strstr(title, " And "); if (w) memcpy(w + 1, "and", 3); }     /* a small word */
}

/* Shows the chosen section (or all of them) in the text pane, as a formatted page: titles, items in bold, the text of each indented
   under it and the lists of options as two columns. */
static void guide_show(HWND dlg)
{
  HWND rich = GetDlgItem(dlg, IDC_USERGUIDE_TEXT);
  int sel = (int)SendDlgItemMessage(dlg, IDC_USERGUIDE_LIST, LB_GETCURSEL, 0, 0);
  int s, n = 0, cap_p = 4096, len = 0, k, dark = theme_is_dark(), big = gui.large_ui;
  size_t cap = (size_t)lstrlenA(guide.text ? guide.text : "") + 800;           /* (the credits of the first page too) */
  int prelude = 0;                                               /* paragraphs the first page has above its text: the logo's room and the credits */
  char *out = (char *)malloc(cap);
  GuidePara *ps = (GuidePara *)malloc(sizeof(GuidePara) * (size_t)cap_p);
  COLORREF fg = dark ? THEME_DARK_TEXT : GetSysColor(COLOR_WINDOWTEXT);
  COLORREF accent = dark ? theme_accent_edge() : theme_accent_bg(), bg = dark ? theme_dk(RGB(0x24, 0x24, 0x24)) : GetSysColor(COLOR_WINDOW);
  const int COL = 3300;                                         /* the width of the first column of a list, in twips */
  CHARFORMAT2A cf;
  PARAFORMAT2 pf;
  CHARRANGE cr;

  if (!out || !ps || !guide.text) { free(out); free(ps); return; }

  guide_logo_on = (sel == 0);
  if (guide_logo_on)
  {
    static const char head[] = "FinalBurn Neo EX v" APP_VERSION " (" APP_BITS ")";
    static const char credits[] = CREDITS_TEXT;
    const char *c = credits;

    guide_logo_make(rich, bg);

    ps[n].start = len; ps[n].len = 1; ps[n].type = GD_LOGO; ps[n].label = 0;                 /* one space: the line the logo's room belongs to */
    out[len++] = ' '; out[len++] = '\r'; n++;
    ps[n].start = len; ps[n].len = (int)sizeof(head) - 1; ps[n].type = GD_CTITLE; ps[n].label = 0;
    memcpy(out + len, head, sizeof(head) - 1); len += (int)sizeof(head) - 1; out[len++] = '\r'; n++;
    while (*c)
    {
      const char *e = strchr(c, '\r');
      int l = e ? (int)(e - c) : lstrlenA(c);
      ps[n].start = len; ps[n].len = l; ps[n].type = GD_CENTER; ps[n].label = 0;
      memcpy(out + len, c, (size_t)l); len += l; out[len++] = '\r'; n++;
      c += l;
      while (*c == '\r' || *c == '\n') c++;
    }
    prelude = n;
  }

  for (s = 0; s < guide.count; s++)
  {
    char *p;

    if (sel != s) continue;              /* row n of the list is section n (row 0 the introduction) */
    for (p = guide.first[s]; p < guide.end[s]; )
    {
      char *eol = strchr(p, '\n'), *q;
      int l, type, label = 0, first_sp;

      if (!eol || eol >= guide.end[s]) eol = guide.end[s] - 1;
      l = (int)(eol - p);
      if (l > 0 && p[l - 1] == '\r') l--;
      if (l <= 0) { p = eol + 1; continue; }
      if (n + 2 >= cap_p || (size_t)len + (size_t)l + 4 >= cap) break;

      for (first_sp = 0; first_sp < l && (p[first_sp] == ' ' || p[first_sp] == '-'); first_sp++) ;
      q = (char *)memchr(p, '\t', (size_t)l);
      if (q && p[0] != '\1' && p[0] != '\2')     /* a line with a tab is a row of a list */
      {
        int a = (p[0] == '-' ? 2 : 0), b = (int)(q - p);
        while (a < b && (p[a] == ' ' || p[a] == '\t')) a++;
        memcpy(out + len, p + a, (size_t)(b - a));
        out[len + (b - a)] = '\t';
        memcpy(out + len + (b - a) + 1, q + 1, (size_t)(l - b - 1));
        label = b - a;
        ps[n].start = len; ps[n].len = (b - a) + 1 + (l - b - 1); ps[n].type = GD_ROW; ps[n].label = label;
      }
      else
      {
        int a = 0, e = l;
        if (p[0] == '\1') type = GD_H1;
        else if (p[0] == '\2') type = GD_H2;                   /* an item: two spaces, then its name and a colon */
        else type = GD_PARA;
        if (type != GD_PARA) a = 1;                           /* (the mark) */
        while (a < e && p[a] == ' ') a++;
        if (type == GD_H2)                                    /* the colon (a translation may end in a full-width one, or have none) */
        {
          if (e - a >= 1 && p[e - 1] == ':') e--;
          else if (e - a >= 3 && !memcmp(p + e - 3, "\xEF\xBC\x9A", 3)) e -= 3;
        }
        memcpy(out + len, p + a, (size_t)(e - a));
        if (type == GD_H1) { out[len + (e - a)] = '\0'; guide_title_case(out + len); }
        ps[n].start = len; ps[n].len = e - a; ps[n].type = type; ps[n].label = 0;
      }
      len += ps[n].len;
      out[len++] = '\r';
      n++;
      p = eol + 1;
    }
  }
  if (len > 0) len--;                                         /* no paragraph mark after the last one */
  out[len] = '\0';

  SendMessage(rich, WM_SETREDRAW, FALSE, 0);
  SendMessage(rich, EM_SETBKGNDCOLOR, 0, (LPARAM)bg);
  SetWindowTextA(rich, out);

  ZeroMemory(&cf, sizeof(cf));
  cf.cbSize = sizeof(cf);
  cf.dwMask = CFM_COLOR | CFM_SIZE | CFM_FACE | CFM_BOLD;
  cf.crTextColor = fg;
  cf.yHeight = big ? 240 : 200;
  FBN_CPY(cf.szFaceName, "Segoe UI");
  SendMessage(rich, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);

  for (k = 0; k < n; k++)
  {
    int top = ps[k].type == GD_H1 && k == 0 ? 0 : 1;

    cr.cpMin = ps[k].start; cr.cpMax = ps[k].start + ps[k].len;
    SendMessage(rich, EM_EXSETSEL, 0, (LPARAM)&cr);

    ZeroMemory(&pf, sizeof(pf));
    pf.cbSize = sizeof(pf);
    pf.dwMask = PFM_STARTINDENT | PFM_OFFSET | PFM_SPACEBEFORE | PFM_SPACEAFTER | PFM_TABSTOPS;
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_BOLD | CFM_COLOR | CFM_SIZE;
    cf.crTextColor = fg;
    cf.yHeight = big ? 240 : 200;
    switch (ps[k].type)
    {
      case GD_H1:
        pf.dySpaceBefore = top ? 520 : 0; pf.dySpaceAfter = 140;
        cf.dwEffects = CFE_BOLD; cf.crTextColor = accent; cf.yHeight = big ? 360 : 300;
        break;
      case GD_H2:
        pf.dySpaceBefore = 240; pf.dySpaceAfter = 20;
        cf.dwEffects = CFE_BOLD; cf.yHeight = big ? 260 : 220;
        break;
      case GD_ROW:
        pf.dxStartIndent = 200; pf.dxOffset = COL; pf.dySpaceBefore = 40; pf.dySpaceAfter = 40;           /* the name at 200, the text (and what it wraps to) at COL + 200 */
        pf.cTabCount = 1; pf.rgxTabs[0] = COL + 200;
        if (ps[k].label > 0 && out[ps[k].start + ps[k].label - 1] == ':' && out[ps[k].start + ps[k].len - 1] == ':')
          pf.dySpaceAfter = 280;                              /* the titles of the columns of a list ("Filename:" "Description:"), with an empty row below */
        break;
      case GD_LOGO:
        pf.dwMask |= PFM_ALIGNMENT; pf.wAlignment = PFA_CENTER;
        pf.dySpaceBefore = (GUIDE_LOGO_H + 2 * GUIDE_LOGO_MARGIN) * 1440 / gui_dpi; pf.dySpaceAfter = 0;      /* the room the logo is drawn in */
        cf.yHeight = 20;
        break;
      case GD_CTITLE:
        pf.dwMask |= PFM_ALIGNMENT; pf.wAlignment = PFA_CENTER;
        pf.dySpaceBefore = 0; pf.dySpaceAfter = 120;
        cf.dwEffects = CFE_BOLD; cf.yHeight = big ? 340 : 280;
        break;
      case GD_CENTER:
        pf.dwMask |= PFM_ALIGNMENT; pf.wAlignment = PFA_CENTER;
        pf.dySpaceBefore = 0; pf.dySpaceAfter = 20;
        break;
      default:
        pf.dxStartIndent = 200; pf.dySpaceAfter = 80;
        if (prelude && k == prelude) pf.dySpaceBefore = 420;            /* the text of the first page, a little below the credits */
        break;
    }
    SendMessage(rich, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    SendMessage(rich, EM_SETPARAFORMAT, 0, (LPARAM)&pf);

    if (ps[k].type == GD_ROW)                                   /* the name at the start of a row of a list is bold */
    {
      cr.cpMax = ps[k].start + ps[k].label;
      if (ps[k].label > 0 && out[ps[k].start + ps[k].label - 1] == ':' && out[ps[k].start + ps[k].len - 1] == ':')
        cr.cpMax = ps[k].start + ps[k].len;                   /* the column titles are all bold */
      SendMessage(rich, EM_EXSETSEL, 0, (LPARAM)&cr);
      ZeroMemory(&cf, sizeof(cf));
      cf.cbSize = sizeof(cf);
      cf.dwMask = CFM_BOLD;
      cf.dwEffects = CFE_BOLD;
      SendMessage(rich, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    }
  }

  cr.cpMin = cr.cpMax = 0;
  SendMessage(rich, EM_EXSETSEL, 0, (LPARAM)&cr);
  SendMessage(rich, EM_HIDESELECTION, TRUE, 0);
  SendMessage(rich, WM_SETREDRAW, TRUE, 0);
  SendMessage(rich, WM_VSCROLL, SB_TOP, 0);
  InvalidateRect(rich, NULL, TRUE);
  guide_logo_place(rich);
  free(out);
  free(ps);
}

/* The User Guide can be resized and maximized: the list stays as wide as it was and the page takes the rest. */
static RECT guide_rl, guide_rt, guide_rb;      /* the list, the page and the Close button, in client coordinates, as the window opened */
static int  guide_cw, guide_ch, guide_minw, guide_minh;

static void guide_place(HWND dlg)
{
  RECT cr;
  int dx, dy;

  GetClientRect(dlg, &cr);
  dx = cr.right - guide_cw; dy = cr.bottom - guide_ch;
  MoveWindow(GetDlgItem(dlg, IDC_USERGUIDE_LIST), guide_rl.left, guide_rl.top, guide_rl.right - guide_rl.left, guide_rl.bottom - guide_rl.top + dy, TRUE);
  MoveWindow(GetDlgItem(dlg, IDC_USERGUIDE_TEXT), guide_rt.left, guide_rt.top, guide_rt.right - guide_rt.left + dx, guide_rt.bottom - guide_rt.top + dy, TRUE);
  MoveWindow(GetDlgItem(dlg, IDOK), guide_rb.left + dx, guide_rb.top + dy, guide_rb.right - guide_rb.left, guide_rb.bottom - guide_rb.top, TRUE);
  RedrawWindow(dlg, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);      /* (the page, and the text on it, drawn again for its new width: bits of the old one stayed) */
}

static void guide_remember(HWND dlg)
{
  RECT cr, wr;
  int ids[3] = { IDC_USERGUIDE_LIST, IDC_USERGUIDE_TEXT, IDOK }, i;
  RECT *dst[3] = { &guide_rl, &guide_rt, &guide_rb };

  GetClientRect(dlg, &cr);
  guide_cw = cr.right; guide_ch = cr.bottom;
  for (i = 0; i < 3; i++)
  {
    GetWindowRect(GetDlgItem(dlg, ids[i]), dst[i]);
    MapWindowPoints(NULL, dlg, (POINT *)dst[i], 2);
  }
  GetWindowRect(dlg, &wr);
  guide_minw = wr.right - wr.left; guide_minh = wr.bottom - wr.top;
}

/* A pop-up menu of a window of the program: drawn the same way everywhere (owner-drawn, in the Large interface or Modern-font look, when the
   main menus are), by the main window, which is the one that draws the owner-drawn items. Returns the command chosen, or 0. */
int gui_popup(HMENU menu, UINT flags, int x, int y)
{
  int cur = gui_cursor_show(), cmd;

  i18n_mirror_menu(menu);
  if (theme_menus_owner()) theme_ownerdraw_menu(menu);
  if (i18n_rtl) flags |= TPM_LAYOUTRTL;
  cmd = (int)TrackPopupMenu(menu, flags | TPM_RETURNCMD, x, y, 0, g_hwnd, NULL);
  theme_unconvert_menu(menu);                       /* (gives back what the owner-drawn items held) */
  gui_cursor_restore(cur);
  return cmd;
}

/* Right click in the text of the User Guide: Copy (the selected text) and Select All. */
static LRESULT CALLBACK guide_text_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
  (void)id; (void)ref;
  if (msg == WM_CONTEXTMENU)
  {
    HMENU menu = CreatePopupMenu();
    CHARRANGE cr;
    POINT mp;
    int cmd, cur = gui_cursor_show();

    SendMessage(h, EM_EXGETSEL, 0, (LPARAM)&cr);
    mp.x = (short)LOWORD(lp); mp.y = (short)HIWORD(lp);
    if (lp == (LPARAM)-1) GetCursorPos(&mp);                    /* (from the keyboard: where the pointer is) */
    AppendMenuA(menu, MF_STRING | (cr.cpMax > cr.cpMin ? 0 : MF_GRAYED), 2101, "&Copy");
    AppendMenuA(menu, MF_STRING, 2102, "Select &All");
    if (theme_menus_owner()) theme_ownerdraw_menu(menu);
    cmd = (int)gui_popup(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, mp.x, mp.y);       /* (the main window draws the owner-drawn items) */
    DestroyMenu(menu);
    gui_cursor_restore(cur);
    if (cmd == 2101) SendMessage(h, WM_COPY, 0, 0);
    else if (cmd == 2102) { cr.cpMin = 0; cr.cpMax = -1; SendMessage(h, EM_EXSETSEL, 0, (LPARAM)&cr); }
    return 0;
  }
  if (msg == WM_VSCROLL || msg == WM_MOUSEWHEEL || msg == WM_SIZE || msg == WM_KEYDOWN || msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP || msg == WM_PAINT)
  {
    LRESULT r = DefSubclassProc(h, msg, wp, lp);        /* (the text has moved: the logo goes with it) */
    if (msg == WM_PAINT || msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP || msg == WM_KEYDOWN)
      SendMessage(h, WM_NCPAINT, 1, 0);                 /* (painting a selection of the text ran over the scroll bar: it is drawn again after the text) */
    guide_logo_place(h);
    if (msg == WM_PAINT && guide_logo_on && guide_logo_wnd && IsWindowVisible(guide_logo_wnd))
      RedrawWindow(guide_logo_wnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);       /* (the text box may have painted its page over the room: the logo is put back at once) */
    return r;
  }
  if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, guide_text_proc, 1);
  return DefSubclassProc(h, msg, wp, lp);
}

static INT_PTR CALLBACK user_guide_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_GETMINMAXINFO:
    {
      MINMAXINFO *mm = (MINMAXINFO *)lp;
      if (guide_minw > 0) { mm->ptMinTrackSize.x = guide_minw; mm->ptMinTrackSize.y = guide_minh; }
      return TRUE;
    }

    case WM_SIZE:
      if (wp != SIZE_MINIMIZED && guide_cw > 0) guide_place(dlg);
      return 0;

    case WM_INITDIALOG:
      theme_apply_to_window(dlg);            /* (the Modern style changes the frame: the sizes are taken after it) */
      guide_remember(dlg);
      {
        static const GuiTip tips[] =
        {
          { IDC_USERGUIDE_LIST, NULL, "Pick a menu or window to read about it." },
          { IDC_USERGUIDE_TEXT, NULL, "What each menu item and each window does." },
          { IDOK, NULL, "Close this window." },
        };
        gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      }
      {
        int s;
        HWND list = GetDlgItem(dlg, IDC_USERGUIDE_LIST);

        SendDlgItemMessage(dlg, IDC_USERGUIDE_TEXT, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(12, 12));
        SetWindowSubclass(GetDlgItem(dlg, IDC_USERGUIDE_TEXT), guide_text_proc, 1, 0);

        guide_parse();
        for (s = 0; s < guide.count; s++)
        {
          char title[64];
          int n = 0;
          const char *src = guide.name[s];

          if (s > 0 && src[0] == '\1') src++;                  /* (the mark) */
          for (; src[n] && src[n] != '\r' && src[n] != '\n' && n < 60; n++) title[n] = src[n];
          title[n] = '\0';
          guide_title_case(title);                       /* "BIOS AND FIRMWARE FILES" -> "BIOS and Firmware Files" */
          SendMessageA(list, LB_ADDSTRING, 0, (LPARAM)title);
        }
        SendMessage(list, LB_SETCURSEL, 0, 0);
        guide_show(dlg);
      }
      return TRUE;

    case WM_DESTROY:
      free(guide.text);
      guide.text = NULL;
      guide.count = 0;
      guide_logo_on = 0;
      if (guide_logo_wnd)
      {
        HBITMAP img = (HBITMAP)SendMessage(guide_logo_wnd, STM_GETIMAGE, IMAGE_BITMAP, 0);
        if (img) DeleteObject(img);                      /* (the window is destroyed with the text box; the picture is ours) */
        guide_logo_wnd = NULL;
      }
      return FALSE;

    case WM_MEASUREITEM:
    {
      MEASUREITEMSTRUCT *mi = (MEASUREITEMSTRUCT *)lp;
      if (mi->CtlID == IDC_USERGUIDE_LIST) { mi->itemHeight = (UINT)IS(17); return TRUE; }
      return FALSE;
    }

    case WM_DRAWITEM:
    {
      /* The list of sections is drawn here so its selection has the theme's colors (the system one turned white in dark mode). */
      DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
      if (di->CtlID == IDC_USERGUIDE_LIST && di->itemID != (UINT)-1)
      {
        int dark = theme_is_dark(), sel = (di->itemState & ODS_SELECTED) != 0;
        COLORREF bg = sel ? theme_accent_bg() : (dark ? theme_dk(RGB(0x2D, 0x2D, 0x2D)) : GetSysColor(COLOR_WINDOW));
        COLORREF fg = sel ? (dark ? RGB(255, 255, 255) : GetSysColor(COLOR_HIGHLIGHTTEXT)) : (dark ? RGB(0xF0, 0xF0, 0xF0) : GetSysColor(COLOR_WINDOWTEXT));
        HBRUSH bb = CreateSolidBrush(bg);
        RECT r = di->rcItem;
        char text[96] = "";

        FillRect(di->hDC, &r, bb);
        DeleteObject(bb);
        if (SendMessageA(di->hwndItem, LB_GETTEXTLEN, di->itemID, 0) < (LRESULT)sizeof(text)) SendMessageA(di->hwndItem, LB_GETTEXT, di->itemID, (LPARAM)text);          /* (a longer text than the room is not drawn, rather than run over it) */
        SetBkMode(di->hDC, TRANSPARENT);
        SetTextColor(di->hDC, fg);
        r.left += IS(4);
        DrawTextA(di->hDC, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_NOCLIP);
        return TRUE;
      }
      return FALSE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
    {
      /* The clickable list of sections is #2D2D2D in dark mode. */
      HBRUSH br = (GetDlgCtrlID((HWND)lp) == IDC_USERGUIDE_LIST)
                ? theme_ctlcolor_custom((HDC)wp, RGB(0x2D, 0x2D, 0x2D), 2)
                : theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_COMMAND:
      if (LOWORD(wp) == IDC_USERGUIDE_LIST && HIWORD(wp) == LBN_SELCHANGE)
      {
        guide_show(dlg);
        return TRUE;
      }
      if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
      {
        EndDialog(dlg, LOWORD(wp));
        return TRUE;
      }
      return FALSE;

    case WM_CLOSE:
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }

  (void)lp;
  return FALSE;
}

void dlg_user_guide(HWND parent)
{
  LoadLibraryA("Msftedit.dll");                  /* the text box of the page is a rich text box */
  gui_dialog_box(gui.large_ui ? IDD_USERGUIDE_LARGE : IDD_USERGUIDE, parent, user_guide_proc);
}

/* Text from the game's header is Shift-JIS (Japanese titles); file names are in the system code page. ROM Information keeps
   everything as UTF-8 so any title shows (and copies) correctly. */
static void to_utf8(UINT codepage, const char *in, char *out, int out_len)
{
  WCHAR w[600];
  int n = MultiByteToWideChar(codepage, 0, in, -1, w, 600);

  if (n <= 0 || !WideCharToMultiByte(CP_UTF8, 0, w, -1, out, out_len, NULL, NULL)) lstrcpynA(out, in, out_len);
}

static void copy_text_to_clipboard(HWND owner, const char *text)    /* text is UTF-8 */
{
  int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
  HGLOBAL h;

  if (n <= 0 || !OpenClipboard(owner)) return;
  EmptyClipboard();
  h = GlobalAlloc(GMEM_MOVEABLE, (size_t)n * sizeof(WCHAR));
  if (h)
  {
    WCHAR *p = (WCHAR *)GlobalLock(h);
    if (p) { MultiByteToWideChar(CP_UTF8, 0, text, -1, p, n); GlobalUnlock(h); SetClipboardData(CF_UNICODETEXT, h); }
    else GlobalFree(h);
  }
  CloseClipboard();
}

/* The full text of every ROM Information row, kept apart from the list: the list view cuts a long
   value (a long file path) short when it is read back, and copying must give the whole text. */
static char **ri_name, **ri_value;
static int    ri_count;

static void rominfo_free(void)
{
  int i;
  for (i = 0; i < ri_count; i++) { free(ri_name[i]); free(ri_value[i]); }
  free(ri_name); free(ri_value);
  ri_name = ri_value = NULL;
  ri_count = 0;
}

static void rominfo_add(const char *name, const char *value)
{
  char **n = (char **)realloc(ri_name, (size_t)(ri_count + 1) * sizeof(char *));
  char **v = (char **)realloc(ri_value, (size_t)(ri_count + 1) * sizeof(char *));
  if (n) ri_name = n;
  if (v) ri_value = v;
  if (!n || !v) return;
  ri_name[ri_count] = _strdup(name);
  ri_value[ri_count] = _strdup(value);
  ri_count++;
}

/* The whole table, one "Field<TAB>Value" line per row (just the field for a section title); the caller frees it. */
static char *rominfo_all_text(void)
{
  size_t need = 16;
  char *all, *p;
  int i;

  for (i = 0; i < ri_count; i++) need += strlen(ri_name[i]) + strlen(ri_value[i]) + 4;
  all = (char *)malloc(need);
  if (!all) return NULL;
  p = all;
  for (i = 0; i < ri_count; i++)
  {
    p += sprintf(p, ri_value[i][0] ? "%s\t%s\r\n" : "%s\r\n", ri_name[i], ri_value[i]);
  }
  *p = '\0';
  return all;
}

/* The width the title of a column needs, with room for the margins and the sort arrow. (LVSCW_AUTOSIZE_USEHEADER is not used for this: on the last
   column it makes the column fill the rest of the list, whatever its title or contents need.) */
int gui_list_header_width(HWND list, int col)
{
  HWND header = ListView_GetHeader(list);
  char text[128] = "";
  HDITEMA hi;
  HDC dc;
  HGDIOBJ old;
  SIZE sz;

  memset(&hi, 0, sizeof(hi));
  hi.mask = HDI_TEXT;
  hi.pszText = text;
  hi.cchTextMax = (int)sizeof(text) - 1;
  if (!header || !SendMessageA(header, HDM_GETITEMA, (WPARAM)col, (LPARAM)&hi)) return 0;
  dc = GetDC(header);
  old = SelectObject(dc, (HFONT)SendMessage(header, WM_GETFONT, 0, 0));
  GetTextExtentPoint32A(dc, text, lstrlenA(text), &sz);
  SelectObject(dc, old);
  ReleaseDC(header, dc);
  return sz.cx + TBS(28);
}

/* Right-clicking the title row of a list offers Size All Columns to Fit: every column gets the width
   its contents (or its title) need. */
static LRESULT CALLBACK header_menu_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
  if (msg == WM_CONTEXTMENU)
  {
    HWND list = (HWND)ref;
    HMENU menu = CreatePopupMenu();
    POINT pt;
    int cmd;

    pt.x = (short)LOWORD(lp); pt.y = (short)HIWORD(lp);
    if (lp == (LPARAM)-1) GetCursorPos(&pt);
    AppendMenuA(menu, MF_STRING, 2100, "Size All Columns to Fit");
    if (theme_menus_owner()) theme_ownerdraw_menu(menu);
    cmd = (int)gui_popup(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y);
    DestroyMenu(menu);
    if (cmd == 2100)
    {
      int k, n = (int)SendMessage(hwnd, HDM_GETITEMCOUNT, 0, 0);

      for (k = 0; k < n; k++)
      {
        int w1, w2;
        ListView_SetColumnWidth(list, k, LVSCW_AUTOSIZE);
        w1 = ListView_GetColumnWidth(list, k);
        w2 = gui_list_header_width(list, k);
        ListView_SetColumnWidth(list, k, (w1 > w2 ? w1 : w2) + 8);
      }
    }
    return 0;
  }
  if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, header_menu_proc, id);
  return DefSubclassProc(hwnd, msg, wp, lp);
}

void gui_list_header_menu(HWND list)
{
  SetWindowSubclass(ListView_GetHeader(list), header_menu_proc, 1, (DWORD_PTR)list);
}

static char ri_idle_path[GUI_PATH_LEN];        /* Game Information of a game that is not running: its file (empty: the running game) */

static INT_PTR CALLBACK rominfo_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_CONTEXTMENU:
    {
      HWND list = GetDlgItem(dlg, IDC_ROMINFO_TEXT);
      int sel = ListView_GetNextItem(list, -1, LVNI_SELECTED);

      if ((HWND)wp == list)
      {
        POINT pt;
        HMENU menu;
        int cmd;

        pt.x = (short)LOWORD(lp);
        pt.y = (short)HIWORD(lp);
        if (pt.x == -1 && pt.y == -1) { RECT r; GetWindowRect(list, &r); pt.x = r.left + 20; pt.y = r.top + 20; }
        else
        {
          LVHITTESTINFO hit;
          POINT cp = pt;
          ScreenToClient(list, &cp);
          memset(&hit, 0, sizeof(hit));
          hit.pt = cp;
          if (ListView_HitTest(list, &hit) >= 0) { sel = hit.iItem; ListView_SetItemState(list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); }
        }
        menu = CreatePopupMenu();
        AppendMenuA(menu, MF_STRING | (sel >= 0 ? 0 : (UINT)MF_GRAYED), 1, "Copy");
        cmd = gui_popup(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y);
        DestroyMenu(menu);
        if (cmd == 1 && sel >= 0)
        {
          /* Just the value, without the field name (a section title copies its own text). */
          if (sel < ri_count) copy_text_to_clipboard(dlg, ri_value[sel][0] ? ri_value[sel] : ri_name[sel]);
        }
        return TRUE;
      }
      return FALSE;
    }

    case WM_TIMER:
      if (wp == 1)
      {
        KillTimer(dlg, 1);
        SetDlgItemTextA(dlg, IDC_ROMINFO_COPY, "Copy");
      }
      return TRUE;

    case WM_INITDIALOG:
      theme_apply_to_window(dlg);
      rominfo_free();
      {
        static const GuiTip tips[] =
        {
          { IDC_ROMINFO_TEXT, NULL, "Details of the game. Right-click a row to copy its value." },
          { IDC_ROMINFO_COPY, NULL, "Copy the whole table to the clipboard." },
          { IDOK, NULL, "Close this window." },
        };
        gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      }
      {
        char text[4096];
        char fname8[GUI_PATH_LEN * 3], path8[GUI_PATH_LEN * 3];
        char facts[1200] = "", sizebuf[40] = "", crctxt[16];
        int gw = 0, gh = 0, srate;
        double gasp = 0.0;
        WIN32_FILE_ATTRIBUTE_DATA fa;
        const char *path = emu_rom_path();

        to_utf8(CP_ACP, emu_rom_filename(), fname8, sizeof(fname8));
        if (ri_idle_path[0]) path = ri_idle_path;
        if (path[0])
        {
          browser_game_facts(path, facts, sizeof(facts));
          if (GetFileAttributesExA(path, GetFileExInfoStandard, &fa))
            wsprintfA(sizebuf, "%lu KB", (unsigned long)((fa.nFileSizeLow + 1023) / 1024));
        }
        if (ri_idle_path[0]) FBN_CPY(crctxt, "");          /* (a game of the list that is not running: its own text replaces this one below, and reading a large file for a checksum nobody sees is left out) */
        else wsprintfA(crctxt, "%08lX", emu_rom_crc32());
        to_utf8(CP_ACP, path, path8, sizeof(path8));
        fb_geometry(&gw, &gh, &gasp);
        srate = fb_sample_rate();

        snprintf(text, sizeof(text),      /* not wsprintf: that stops at 1024 bytes, and a long path would cut the last rows */
          "%s"
          "File:\t%s\r\n"
          "Favorite:\t%s\r\n"
          "File Size:\t%s\r\n"
          "CRC32:\t%s\r\n"
          "Location:\t%s\r\n"
          "\r\n"
          "EMULATION\r\n"
          "Emulator:\tFinalBurn Neo\r\n"
          "Frame Rate:\t%.3f fps\r\n"
          "Sound Rate:\t%d Hz\r\n"
          "Picture:\tup to %d x %d (shape %.3f)\r\n"
          "\r\n"
          "CONTROLS (PLAYER 1, WHAT THE GAME CALLS THEM)\r\n"
          "B1:\t%s\r\n" "B2:\t%s\r\n" "B3:\t%s\r\n" "B4:\t%s\r\n" "B5:\t%s\r\n" "B6:\t%s\r\n" "B7:\t%s\r\n" "B8:\t%s\r\n"
          "Start:\t%s\r\n" "Select (coin):\t%s\r\n"
          "Players:\t%d\r\n",
          facts,
          fname8[0] ? fname8 : "(unknown)",
          path[0] && config_fav_has(path) ? "Yes" : "No",
          sizebuf[0] ? sizebuf : "(unknown)",
          crctxt,
          path8[0] ? path8 : "(unknown)",
          fb_fps(), srate, gw, gh, gasp,
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_B) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_B) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_A) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_A) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_Y) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_Y) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_X) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_X) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_R) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_R) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_L) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_L) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_R2) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_R2) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_L2) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_L2) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_START) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_START) : "-",
          fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_SELECT) ? fb_button_name(0, RETRO_DEVICE_ID_JOYPAD_SELECT) : "-",
          fb_player_count());
        if (ri_idle_path[0]) browser_game_info_text(ri_idle_path, text, (int)sizeof(text));       /* a game of the list that is not running: its list data only */

        {
          /* "Field<TAB>Value" lines into a two-column list, as in the Keyboard Shortcuts window;
             a line with no tab is a section title. */
          HWND list = GetDlgItem(dlg, IDC_ROMINFO_TEXT);
          LVCOLUMNA col;
          RECT rc;
          char *line;
          int row = 0, extra;

          SendMessage(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
          GetClientRect(list, &rc);
          memset(&col, 0, sizeof(col));
          col.mask = LVCF_TEXT | LVCF_WIDTH;
          col.pszText = "Field";
          { RECT x4 = { 0, 0, 16, 0 }; MapDialogRect(dlg, &x4); extra = x4.right; }       /* four characters more for the Field column (the window is as much wider) */
          col.cx = ((rc.right - rc.left) - extra) * 32 / 100 + extra;
          SendMessageA(list, LVM_INSERTCOLUMNA, 0, (LPARAM)&col);
          col.pszText = "Value";
          col.cx = ((rc.right - rc.left) - extra) * 64 / 100;
          SendMessageA(list, LVM_INSERTCOLUMNA, 1, (LPARAM)&col);
          gui_list_header_menu(list);

          for (line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n"))
          {
            char *tab = strchr(line, '\t');
            const char *name = line, *value = "";
            char title[64];

            if (tab) { *tab = '\0'; value = tab + 1; }
            else
            {
              /* A section title: capitals become "Game", "Cartridge Header", "Rom" ... */
              int k, up = 1;
              lstrcpynA(title, line, sizeof(title));
              for (k = 0; title[k]; k++)
              {
                if (title[k] == ' ') up = 1;
                else if (up) up = 0;
                else if (title[k] >= 'A' && title[k] <= 'Z') title[k] = (char)(title[k] + 32);
              }
              if (!lstrcmpA(title, "Rom")) FBN_CPY(title, "ROM");
              name = title;
            }
            {
              LVITEMW wi;
              WCHAR wname[200], wvalue[1600];
              wname[0] = wvalue[0] = 0;
              if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 200)) wname[199] = 0;          /* (cut, and still ended, when longer than the buffer) */
              if (!MultiByteToWideChar(CP_UTF8, 0, value, -1, wvalue, 1600)) wvalue[1599] = 0;
              memset(&wi, 0, sizeof(wi));
              wi.mask = LVIF_TEXT;
              wi.iItem = row;
              wi.pszText = wname;
              SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&wi);
              wi.iSubItem = 1;
              wi.pszText = wvalue;
              SendMessageW(list, LVM_SETITEMTEXTW, (WPARAM)row, (LPARAM)&wi);
            }
            rominfo_add(name, value);
            row++;
          }

          theme_apply_to_window(dlg);
          {
            HWND header = ListView_GetHeader(list);
            if (header && theme_is_dark()) { SetWindowTheme(header, L"ItemsView", NULL); InvalidateRect(header, NULL, TRUE); }
          }
        }
      }
      return TRUE;

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_COMMAND:
      if (LOWORD(wp) == IDC_ROMINFO_COPY)
      {
        HWND list = GetDlgItem(dlg, IDC_ROMINFO_TEXT);
        char *all = rominfo_all_text();

        (void)list;
        if (all)
        {
          copy_text_to_clipboard(dlg, all);
          free(all);
          SetDlgItemTextA(dlg, IDC_ROMINFO_COPY, "Copied");
          SetTimer(dlg, 1, 1500, NULL);
        }
        return TRUE;
      }
      if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
      {
        KillTimer(dlg, 1);
        EndDialog(dlg, LOWORD(wp));
        return TRUE;
      }
      return FALSE;

    case WM_DESTROY:
      rominfo_free();
      return FALSE;

    case WM_CLOSE:
      KillTimer(dlg, 1);
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }

  return FALSE;
}

void dlg_rom_info(HWND parent)
{
  if (!emu_running && !emu_rom_filename()[0]) return;
  ri_idle_path[0] = '\0';
  gui_dialog_box(gui.large_ui ? IDD_ROMINFO_LARGE : IDD_ROMINFO, parent, rominfo_proc);
}

/* Game Information for a game of the list: the running game's own window when it is that game, else the list's data (nothing is started). */
void dlg_rom_info_path(HWND parent, const char *path)
{
  if (emu_running && lstrcmpiA(emu_rom_path(), path) == 0) { dlg_rom_info(parent); return; }
  lstrcpynA(ri_idle_path, path, sizeof(ri_idle_path));
  gui_dialog_box(gui.large_ui ? IDD_ROMINFO_LARGE : IDD_ROMINFO, parent, rominfo_proc);
  ri_idle_path[0] = '\0';
}

/****************************************************************************
 * Game Options: the options the core lists for the game, one row each; a row's value is changed in the box under the list.
 ****************************************************************************/

static int gopt_idx[FB_MAX_OPTS];             /* row of the list -> option number of the core */
static int gopt_n;
static char gopt_catkey[24][40];       /* the groups in the Show drop-down (item 0 is every option) */
static int  gopt_ncat, gopt_catsel;
static int gopt_cheats;               /* 1: the window lists the cheats only (Tools > Cheats), 0: everything else */

static const char *gopt_desc(int i);
static void gopt_utf8(const char *s, WCHAR *w, int n)
{
  if (n > 0) w[0] = 0;
  if (n > 0 && !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) w[n - 1] = 0;          /* (a text longer than the buffer is cut, and still ended) */
}

static void gopt_row_text(HWND list, int row)
{
  int i = gopt_idx[row];
  WCHAR w[200];
  LVITEMW wi;

  memset(&wi, 0, sizeof(wi));
  wi.mask = LVIF_TEXT;
  wi.iItem = row;
  wi.iSubItem = 1;
  wi.pszText = w;
  gopt_utf8(fb_option_label(i, fb_option_cur(i)), w, 190);
  SendMessageW(list, LVM_SETITEMTEXTW, (WPARAM)row, (LPARAM)&wi);
  wi.iSubItem = 2;                                  /* the Default column only says something when the value was changed */
  if (fb_option_cur(i) != fb_option_def(i)) gopt_utf8(fb_option_label(i, fb_option_def(i)), w, 200); else w[0] = 0;
  SendMessageW(list, LVM_SETITEMTEXTW, (WPARAM)row, (LPARAM)&wi);
}

/* The note under the value: the core's own help for the picked option (a version 2 core gives one), else the general advice the window opened with. */
static char gopt_note_general[700];

static void gopt_show_note(HWND dlg, int i)
{
  const char *t = i >= 0 ? fb_option_info(i) : "";
  char cur[700];

  if (!t[0]) t = gopt_note_general;
  GetDlgItemTextA(dlg, IDC_GAMEOPT_NOTE, cur, sizeof(cur));
  if (strcmp(cur, t)) SetDlgItemTextA(dlg, IDC_GAMEOPT_NOTE, t);
}

static void gopt_show(HWND dlg, int row)
{
  HWND combo = GetDlgItem(dlg, IDC_GAMEOPT_VALUE);
  int i, k;

  SendMessage(combo, CB_RESETCONTENT, 0, 0);
  if (row < 0 || row >= gopt_n)
  {
    EnableWindow(combo, FALSE);
    EnableWindow(GetDlgItem(dlg, IDC_GAMEOPT_RESET1), FALSE);
    SetDlgItemTextA(dlg, IDC_GAMEOPT_LABEL, "");
    gopt_show_note(dlg, -1);
    return;
  }
  i = gopt_idx[row];
  SetDlgItemTextA(dlg, IDC_GAMEOPT_LABEL, gopt_desc(i));
  gopt_show_note(dlg, i);
  for (k = 0; k < fb_option_nvals(i); k++)
  {
    WCHAR w[200];
    gopt_utf8(fb_option_label(i, k), w, 200);
    SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)w);
  }
  SendMessage(combo, CB_SETCURSEL, (WPARAM)fb_option_cur(i), 0);
  EnableWindow(combo, TRUE);
  EnableWindow(GetDlgItem(dlg, IDC_GAMEOPT_RESET1), fb_option_cur(i) != fb_option_def(i));
}

static int gopt_contains(const char *hay, const char *needle)       /* case-insensitive substring */
{
  int n = lstrlenA(needle), h = lstrlenA(hay), a, b;

  for (a = 0; a + n <= h; a++)
  {
    for (b = 0; b < n; b++)
    {
      char x = hay[a + b], y = needle[b];
      if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
      if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
      if (x != y) break;
    }
    if (b == n) return 1;
  }
  return 0;
}

/* The option's name as the window shows it: a cheat's "[Cheat][file] " in front is left off. */
static const char *gopt_desc(int i)
{
  const char *d = fb_option_desc(i), *e;

  if (fb_option_is_cheat(i) && !strncmp(d, "[Cheat][", 8) && (e = strstr(d, "] ")) != NULL) return e + 2;
  return d;
}

/* (Re)fills the list: the DIP switches first, then the core's other settings (or the cheats only), narrowed by the search box
   and "Changed only"; the option that was selected stays selected when it is still listed. */
static void gopt_fill(HWND dlg)
{
  HWND list = GetDlgItem(dlg, IDC_GAMEOPT_LIST);
  char find[100], title[80];
  int keep = -1, sel = ListView_GetNextItem(list, -1, LVNI_SELECTED), changed_only, pass, i, row = 0, total = 0;

  if (sel >= 0 && sel < gopt_n) keep = gopt_idx[sel];
  fb_options_refresh_display();                                  /* (the core hides the options that do not apply now) */
  GetDlgItemTextA(dlg, IDC_GAMEOPT_FILTER, find, sizeof(find));
  changed_only = IsDlgButtonChecked(dlg, IDC_GAMEOPT_CHANGED) == BST_CHECKED;
  SendMessage(list, WM_SETREDRAW, FALSE, 0);
  ListView_DeleteAllItems(list);
  gopt_n = 0;
  for (pass = 0; pass < 2; pass++)
    for (i = 0; i < fb_option_count() && gopt_n < FB_MAX_OPTS; i++)
    {
      LVITEMW wi;
      WCHAR w[200];

      if ((fb_option_is_cheat(i) != 0) != (gopt_cheats != 0)) continue;
      if (!gopt_cheats && fb_option_hidden(i)) continue;
      if (gopt_catsel > 0 && gopt_catsel <= gopt_ncat && strcmp(fb_option_cat(i), gopt_catkey[gopt_catsel - 1])) continue;       /* (one group chosen in the Show drop-down) */
      if (!gopt_cheats && (pass == 0) != (fb_option_is_dip(i) != 0)) continue;
      if (gopt_cheats && pass == 1) continue;
      total++;
      if (changed_only && fb_option_cur(i) == fb_option_def(i)) continue;
      if (find[0] && !gopt_contains(gopt_desc(i), find) && !gopt_contains(fb_option_label(i, fb_option_cur(i)), find)) continue;
      gopt_idx[gopt_n] = i;
      gopt_utf8(gopt_desc(i), w, 200);
      memset(&wi, 0, sizeof(wi));
      wi.mask = LVIF_TEXT;
      wi.iItem = row;
      wi.pszText = w;
      SendMessageW(list, LVM_INSERTITEMW, 0, (LPARAM)&wi);
      gopt_n++;
      gopt_row_text(list, row);
      row++;
    }
  SendMessage(list, WM_SETREDRAW, TRUE, 0);
  sel = 0;
  for (row = 0; row < gopt_n; row++) if (gopt_idx[row] == keep) sel = row;
  if (gopt_n) ListView_SetItemState(list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
  if (gopt_n) ListView_EnsureVisible(list, sel, FALSE);
  gopt_show(dlg, gopt_n ? sel : -1);
  EnableWindow(GetDlgItem(dlg, IDC_GAMEOPT_DEFAULTS), total > 0);
  wsprintfA(title, "%s (%d of %d)", gopt_cheats ? "Cheats" : "Game Options", gopt_n, total);
  SetWindowTextA(dlg, title);
  if (total == 0)
    SetDlgItemTextA(dlg, IDC_GAMEOPT_LABEL, gopt_cheats ? "No cheats for this game: put <set>.ini (from github.com/finalburnneo/FBNeo-cheats) in System\\fbneo\\cheats (beside the program)." : "This game has no options.");
  else if (gopt_n == 0)
    SetDlgItemTextA(dlg, IDC_GAMEOPT_LABEL, "Nothing matches the search.");
}

/* A click on the Value of an option that has more than two values opens the list of them, where the cell is (a drop-down in the list). */
static void gopt_pick_menu(HWND dlg, HWND list, int row)
{
  int i = gopt_idx[row], k, n = fb_option_nvals(i), cmd;
  HMENU m = CreatePopupMenu();
  RECT rc;
  POINT pt;
  WCHAR w[200];

  if (!m) return;
  for (k = 0; k < n; k++)
  {
    gopt_utf8(fb_option_label(i, k), w, 200);
    AppendMenuW(m, MF_STRING | (k == fb_option_cur(i) ? MF_CHECKED : 0), (UINT_PTR)(k + 1), w);
  }
  ListView_GetSubItemRect(list, row, 1, LVIR_BOUNDS, &rc);
  pt.x = rc.left;
  pt.y = rc.bottom;
  ClientToScreen(list, &pt);
  gui_list_busy(1);                                          /* (a list of a hundred values scrolls badly while the picture is drawn behind it every frame) */
  cmd = gui_popup(m, TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y);
  gui_list_busy(0);
  DestroyMenu(m);
  if (cmd >= 1 && cmd <= n)
  {
    fb_option_set(i, cmd - 1);
    if (fb_options_refresh_display()) gopt_fill(dlg); else { gopt_row_text(list, row); gopt_show(dlg, row); }
  }
}

static int gopt_held;                 /* the game draws less while one of the drop-down lists is open */

static INT_PTR CALLBACK gameopt_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  HWND list = GetDlgItem(dlg, IDC_GAMEOPT_LIST);

  switch (msg)
  {
    case WM_INITDIALOG:
    {
      LVCOLUMNA col;
      RECT rc;

      theme_apply_to_window(dlg);
      fb_options_snapshot();                                  /* (Cancel puts the options back as they are now) */
      SendMessage(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
      GetClientRect(list, &rc);
      memset(&col, 0, sizeof(col));
      col.mask = LVCF_TEXT | LVCF_WIDTH;
      col.pszText = "Option";
      col.cx = (rc.right - rc.left) * 50 / 100;
      SendMessageA(list, LVM_INSERTCOLUMNA, 0, (LPARAM)&col);
      col.pszText = "Value";
      col.cx = (rc.right - rc.left) * 27 / 100;
      SendMessageA(list, LVM_INSERTCOLUMNA, 1, (LPARAM)&col);
      col.pszText = "Default";
      col.cx = (rc.right - rc.left) * 19 / 100;
      SendMessageA(list, LVM_INSERTCOLUMNA, 2, (LPARAM)&col);
      gui_list_header_menu(list);
      SendDlgItemMessageW(dlg, IDC_GAMEOPT_FILTER, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search the options");
      ShowWindow(GetDlgItem(dlg, IDC_GAMEOPT_SAVECHEATS), gopt_cheats ? SW_SHOW : SW_HIDE);        /* (only the Cheats window has it) */
      CheckDlgButton(dlg, IDC_GAMEOPT_SAVECHEATS, fb_cheats_save_get() ? BST_CHECKED : BST_UNCHECKED);
      {
        static const GuiTip tips[] =
        {
          { IDC_GAMEOPT_FILTER,    "Search:", "Search the list: type part of a name or of a value." },
          { IDC_GAMEOPT_CATEGORY,  "Show:", "All the settings, or only one group the core puts them in (Video, Audio, Input, DIP Switches ...)." },
          { IDC_GAMEOPT_CHANGED,   NULL, "Show only the ones that are not at their default." },
          { IDC_GAMEOPT_LIST,      NULL, "Name, value now and (when it was changed) the default value. Pick a row and change it in the box under the list, or click its Value (or double-click the row) to choose from a list." },
          { IDC_GAMEOPT_VALUE,     NULL, "The value of the row that is picked. The core uses a change at once (a DIP switch is usually read when the game starts: Emulation > Reset)." },
          { IDC_GAMEOPT_RESET1,    NULL, "Put the row that is picked back to its default." },
          { IDC_GAMEOPT_DEFAULTS,  NULL, "Put every option of this game back to its default (the cheats are not touched). In the Cheats window: switch every cheat off." },
          { IDC_GAMEOPT_SAVECHEATS, NULL, "Keep the cheats you switched on for this game and switch them on again the next time it starts. Off: the game always starts with every cheat off (cheats chosen now still work until you close the game)." },
          { IDOK,                  NULL, "Keep the changes and close this window. (The options are used and saved as you change them.)" },
          { IDCANCEL,              NULL, "Close the window and put every option back as it was when the window opened." },
        };
        gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      }
      SetDlgItemTextA(dlg, IDC_GAMEOPT_NOTE, gopt_cheats
        ? "A cheat takes effect at once. Click the Value of a row (or double-click the row) to pick Off, On or a level from a list. Each game keeps its own choices (DIPs folder)."
        : "The core uses a change at once; a DIP switch is usually read when the game starts, so use Emulation > Reset after changing one. Click the Value of a row (or double-click the row) to pick one from a list. Each game keeps its own values (DIPs folder).");
      GetDlgItemTextA(dlg, IDC_GAMEOPT_NOTE, gopt_note_general, sizeof(gopt_note_general));
      {
        /* The Show drop-down: every option, or one of the groups the core puts them in (the groups that have an option here: the cheats have their own window). */
        HWND cc = GetDlgItem(dlg, IDC_GAMEOPT_CATEGORY);
        int k, i, used;

        gopt_ncat = 0; gopt_catsel = 0;
        SendMessage(cc, CB_RESETCONTENT, 0, 0);
        SendMessageA(cc, CB_ADDSTRING, 0, (LPARAM)"All Settings");
        for (k = 0; k < fb_category_count() && gopt_ncat < 24; k++)
        {
          used = 0;
          for (i = 0; i < fb_option_count() && !used; i++)
            if (!fb_option_is_cheat(i) && !fb_option_hidden(i) && !strcmp(fb_option_cat(i), fb_category_key(k))) used = 1;      /* (a group whose options are all left out is not offered) */
          if (!used) continue;
          lstrcpynA(gopt_catkey[gopt_ncat], fb_category_key(k), sizeof(gopt_catkey[0]));
          gopt_ncat++;
          SendMessageA(cc, CB_ADDSTRING, 0, (LPARAM)fb_category_desc(k));
        }
        SendMessage(cc, CB_SETCURSEL, 0, 0);
        if (gopt_cheats || gopt_ncat == 0)
        {
          RECT cr, kr;
          HWND ck = GetDlgItem(dlg, IDC_GAMEOPT_CHANGED);

          ShowWindow(cc, SW_HIDE);
          if (ck && GetWindowRect(cc, &cr) && GetWindowRect(ck, &kr))          /* no drop-down here: Changed only takes its place, beside the search box, instead of leaving a gap */
          {
            POINT p;

            p.x = cr.left; p.y = kr.top;
            ScreenToClient(dlg, &p);
            SetWindowPos(ck, NULL, p.x, p.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
          }
        }
      }
      gopt_fill(dlg);
      theme_apply_to_window(dlg);
      return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);          /* the window's own colors in the dark and colored themes */
      if (br) return (LRESULT)br;
      break;
    }

    case WM_DESTROY:
      if (gopt_held) { gui_list_busy(0); gopt_held = 0; }          /* (the window never leaves the picture drawn less than it should) */
      return FALSE;

    case WM_NOTIFY:
      if (((NMHDR *)lp)->idFrom == IDC_GAMEOPT_LIST)
      {
        if (((NMHDR *)lp)->code == LVN_ITEMCHANGED)
        {
          NMLISTVIEW *nm = (NMLISTVIEW *)lp;
          if ((nm->uChanged & LVIF_STATE) && (nm->uNewState & LVIS_SELECTED)) gopt_show(dlg, nm->iItem);
        }
        else if (((NMHDR *)lp)->code == NM_CLICK)
        {
          const NMITEMACTIVATE *ia = (const NMITEMACTIVATE *)lp;

          if (ia->iItem >= 0 && ia->iItem < gopt_n && ia->iSubItem == 1 && fb_option_nvals(gopt_idx[ia->iItem]) > 1) gopt_pick_menu(dlg, list, ia->iItem);
        }
        else if (((NMHDR *)lp)->code == NM_DBLCLK)                     /* (no stepping to the next value: a double click opens the same list) */
        {
          int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);

          if (row >= 0 && row < gopt_n && fb_option_nvals(gopt_idx[row]) > 1) gopt_pick_menu(dlg, list, row);
        }
      }
      return FALSE;

    case WM_COMMAND:
      if (LOWORD(wp) == IDC_GAMEOPT_CATEGORY && HIWORD(wp) == CBN_SELCHANGE)
      {
        gopt_catsel = (int)SendDlgItemMessage(dlg, IDC_GAMEOPT_CATEGORY, CB_GETCURSEL, 0, 0);
        if (gopt_catsel < 0) gopt_catsel = 0;
        gopt_fill(dlg);
        return TRUE;
      }
      if ((LOWORD(wp) == IDC_GAMEOPT_FILTER && HIWORD(wp) == EN_CHANGE) || (LOWORD(wp) == IDC_GAMEOPT_CHANGED && HIWORD(wp) == BN_CLICKED))
      {
        gopt_fill(dlg);
        return TRUE;
      }
      if ((LOWORD(wp) == IDC_GAMEOPT_VALUE || LOWORD(wp) == IDC_GAMEOPT_CATEGORY) && (HIWORD(wp) == CBN_DROPDOWN || HIWORD(wp) == CBN_CLOSEUP))
      {
        if (HIWORD(wp) == CBN_DROPDOWN && !gopt_held) { gui_list_busy(1); gopt_held = 1; }          /* the picture is drawn less while the list is open */
        else if (HIWORD(wp) == CBN_CLOSEUP && gopt_held) { gui_list_busy(0); gopt_held = 0; }
        return TRUE;
      }
      if (LOWORD(wp) == IDC_GAMEOPT_VALUE && HIWORD(wp) == CBN_SELCHANGE)
      {
        int row = ListView_GetNextItem(list, -1, LVNI_SELECTED), k = (int)SendDlgItemMessage(dlg, IDC_GAMEOPT_VALUE, CB_GETCURSEL, 0, 0);

        if (row >= 0 && row < gopt_n && k >= 0) { fb_option_set(gopt_idx[row], k); if (fb_options_refresh_display()) gopt_fill(dlg); else { gopt_row_text(list, row); gopt_show(dlg, row); } }
        return TRUE;
      }
      if (LOWORD(wp) == IDC_GAMEOPT_SAVECHEATS && HIWORD(wp) == BN_CLICKED)
      {
        fb_cheats_save_set(IsDlgButtonChecked(dlg, IDC_GAMEOPT_SAVECHEATS) == BST_CHECKED);
        return TRUE;
      }
      if (LOWORD(wp) == IDC_GAMEOPT_RESET1)
      {
        int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);

        if (row >= 0 && row < gopt_n) { fb_option_set(gopt_idx[row], fb_option_def(gopt_idx[row])); if (fb_options_refresh_display()) gopt_fill(dlg); else { gopt_row_text(list, row); gopt_show(dlg, row); } }
        return TRUE;
      }
      if (LOWORD(wp) == IDC_GAMEOPT_DEFAULTS)
      {
        if (MessageBoxA(dlg, gopt_cheats ? "Switch every cheat off?" : "Put every option of this game back to its default (the cheats are not touched)?", gopt_cheats ? "Cheats" : "Game Options", MB_YESNO | MB_ICONQUESTION) != IDYES) return TRUE;
        if (gopt_cheats) fb_cheats_off(); else fb_options_defaults_except_cheats();
        gopt_fill(dlg);
        return TRUE;
      }
      if (LOWORD(wp) == IDOK) { if (gopt_held) { gui_list_busy(0); gopt_held = 0; } EndDialog(dlg, IDOK); return TRUE; }
      if (LOWORD(wp) == IDCANCEL) { if (gopt_held) { gui_list_busy(0); gopt_held = 0; } fb_options_restore(); EndDialog(dlg, IDCANCEL); return TRUE; }          /* (Cancel, Esc, the X: everything as it was when the window opened) */
      return FALSE;
  }
  return FALSE;
}

/****************************************************************************
 * Game Audit: every set the game list found, whether it is complete, and (for the one picked) which files are missing. The check is the
 * list's own (FinalBurn Neo's arcade .dat by checksum, see setcheck.c); Scan Again reads every folder and zip anew.
 ****************************************************************************/

static int scan_show;                       /* 0 all, 1 complete, 2 incomplete, 3 not recognized */
static int *scan_idx;                       /* the entries shown, in list order */
static int scan_n;
static const char *const scan_show_text[4] = { "All Sets", "Complete Sets", "Incomplete Sets", "Not Recognized" };

static const char *scan_state_text(int complete, int missing, char *buf)
{
  if (complete == 1) return "Complete";
  if (complete == 0) { wsprintfA(buf, "Incomplete: %d missing", missing); return buf; }
  return "Not recognized";
}

static void scan_row(HWND list, int row, int entry)
{
  char path[GUI_PATH_LEN], name[200], hw[60], st[64];
  const char *base;
  int complete, missing, c;
  WCHAR w[300];
  LVITEMW wi;

  browser_scan_item(entry, path, sizeof(path), name, sizeof(name), hw, sizeof(hw), &complete, &missing);
  base = strrchr(path, '\\');
  base = base ? base + 1 : path;
  for (c = 0; c < 4; c++)
  {
    const char *t = c == 0 ? base : c == 1 ? name : c == 2 ? hw : scan_state_text(complete, missing, st);

    gopt_utf8(t, w, 300);
    memset(&wi, 0, sizeof(wi));
    wi.mask = LVIF_TEXT;
    wi.iItem = row;
    wi.iSubItem = c;
    wi.pszText = w;
    SendMessageW(list, c == 0 ? LVM_INSERTITEMW : LVM_SETITEMW, 0, (LPARAM)&wi);
  }
}

static int scan_sort_col = -1, scan_sort_asc = 1;      /* the column the list is sorted by (a click on its title), -1: the order of the game list */

static int scan_cmp(const void *pa, const void *pb)
{
  char pa_path[GUI_PATH_LEN], pa_name[200], pa_hw[60], pb_path[GUI_PATH_LEN], pb_name[200], pb_hw[60];
  int ca, ma, cb, mb, r = 0;
  const char *ba, *bb;

  browser_scan_item(*(const int *)pa, pa_path, sizeof(pa_path), pa_name, sizeof(pa_name), pa_hw, sizeof(pa_hw), &ca, &ma);
  browser_scan_item(*(const int *)pb, pb_path, sizeof(pb_path), pb_name, sizeof(pb_name), pb_hw, sizeof(pb_hw), &cb, &mb);
  ba = strrchr(pa_path, '\\'); ba = ba ? ba + 1 : pa_path;
  bb = strrchr(pb_path, '\\'); bb = bb ? bb + 1 : pb_path;
  switch (scan_sort_col)
  {
    case 0: r = lstrcmpiA(ba, bb); break;
    case 1: r = lstrcmpiA(pa_name, pb_name); break;
    case 2: r = lstrcmpiA(pa_hw, pb_hw); if (!r) r = lstrcmpiA(pa_name, pb_name); break;
    case 3:                                                  /* Complete, then Incomplete (the fewest files missing first), then Not recognized */
      r = (ca == 1 ? 0 : ca == 0 ? 1 : 2) - (cb == 1 ? 0 : cb == 0 ? 1 : 2);
      if (!r && ca == 0) r = ma - mb;
      if (!r) r = lstrcmpiA(pa_name, pb_name);
      break;
  }
  if (!r) r = *(const int *)pa - *(const int *)pb;           /* (a stable order for equal rows) */
  return scan_sort_asc ? r : -r;
}

static void scan_header_arrow(HWND list)
{
  HWND hdr = (HWND)SendMessage(list, LVM_GETHEADER, 0, 0);
  int c;

  for (c = 0; c < 4; c++)
  {
    HDITEMA hi;

    memset(&hi, 0, sizeof(hi));
    hi.mask = HDI_FORMAT;
    if (!SendMessageA(hdr, HDM_GETITEMA, (WPARAM)c, (LPARAM)&hi)) continue;
    hi.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
    if (c == scan_sort_col) hi.fmt |= scan_sort_asc ? HDF_SORTUP : HDF_SORTDOWN;
    SendMessageA(hdr, HDM_SETITEMA, (WPARAM)c, (LPARAM)&hi);
  }
}

static void scan_fill(HWND dlg)
{
  HWND list = GetDlgItem(dlg, IDC_SCAN_LIST);
  char find[100], line[200], path[GUI_PATH_LEN], name[200], hw[60];
  int total = browser_scan_count(), i, complete, missing, nc = 0, ni = 0, nu = 0;

  GetDlgItemTextA(dlg, IDC_SCAN_SEARCH, find, sizeof(find));
  free(scan_idx);
  scan_idx = (int *)malloc(sizeof(int) * (size_t)(total + 1));
  scan_n = 0;
  SendMessage(list, WM_SETREDRAW, FALSE, 0);
  ListView_DeleteAllItems(list);
  for (i = 0; i < total && scan_idx; i++)
  {
    browser_scan_item(i, path, sizeof(path), name, sizeof(name), hw, sizeof(hw), &complete, &missing);
    if (complete == 1) nc++; else if (complete == 0) ni++; else nu++;
    if ((scan_show == 1 && complete != 1) || (scan_show == 2 && complete != 0) || (scan_show == 3 && complete != -1)) continue;
    if (find[0] && !gopt_contains(path, find) && !gopt_contains(name, find) && !gopt_contains(hw, find)) continue;
    scan_idx[scan_n++] = i;
  }
  if (scan_idx && scan_sort_col >= 0 && scan_n > 1) qsort(scan_idx, (size_t)scan_n, sizeof(int), scan_cmp);
  for (i = 0; i < scan_n; i++) scan_row(list, i, scan_idx[i]);
  scan_header_arrow(list);
  SendMessage(list, WM_SETREDRAW, TRUE, 0);
  SendDlgItemMessage(dlg, IDC_SCAN_SHOW, CB_SETCURSEL, (WPARAM)scan_show, 0);
  wsprintfA(line, "%d sets: %d complete, %d incomplete, %d not recognized. Shown: %d.", total, nc, ni, nu, scan_n);
  SetDlgItemTextA(dlg, IDC_SCAN_SUMMARY, total ? line : "No sets were found: add a game folder first (File > Game Folder).");
  SetDlgItemTextA(dlg, IDC_SCAN_DETAIL, "");
}

static void scan_detail(HWND dlg, int row)
{
  char path[GUI_PATH_LEN], name[200], hw[60], text[4000];
  int complete, missing;

  if (row < 0 || row >= scan_n) { SetDlgItemTextA(dlg, IDC_SCAN_DETAIL, ""); return; }
  browser_scan_item(scan_idx[row], path, sizeof(path), name, sizeof(name), hw, sizeof(hw), &complete, &missing);
  setcheck_audit(path, text, sizeof(text));
  {
    char head[GUI_PATH_LEN + 300];

    wsprintfA(head, "%s\r\n%s\r\n\r\n", name, path);
    {
      char all[GUI_PATH_LEN + 4400];

      FBN_CPY(all, head);          /* (not wsprintf: it stops at 1024 characters and cut the list of the missing files) */
      FBN_CAT(all, text);
      SetDlgItemTextA(dlg, IDC_SCAN_DETAIL, all);
    }
  }
}

static void scan_save(HWND dlg)
{
  char out[GUI_PATH_LEN], path[GUI_PATH_LEN], name[200], hw[60], text[4000];
  int total = browser_scan_count(), i, complete, missing;
  FILE *fp;

  if (!gui_save_file(dlg, "Save Report", "Text File\0*.txt\0All Files\0*.*\0\0", "txt", "rom-audit.txt", out, sizeof(out))) return;
  fp = fopen(out, "w");
  if (!fp) { MessageBoxA(dlg, "The report could not be written.", "Game Audit", MB_OK | MB_ICONWARNING); return; }
  fprintf(fp, "FinalBurn Neo EX: ROM set audit (%d sets)\n\n", total);
  for (i = 0; i < total; i++)
  {
    browser_scan_item(i, path, sizeof(path), name, sizeof(name), hw, sizeof(hw), &complete, &missing);
    if (complete == 1) continue;
    if (complete == -1) { fprintf(fp, "NOT RECOGNIZED  %s\n", path); continue; }
    setcheck_audit(path, text, sizeof(text));
    fprintf(fp, "INCOMPLETE (%d missing)  %s  [%s]\n%s\n", missing, name, path, text);
  }
  fclose(fp);
  gui_notify("Report saved");
}

static INT_PTR CALLBACK scan_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  HWND list = GetDlgItem(dlg, IDC_SCAN_LIST);

  switch (msg)
  {
    case WM_INITDIALOG:
    {
      static const char *const heads[4] = { "Set", "Name", "Hardware", "State" };
      static const int widths[4] = { 15, 36, 16, 33 };
      LVCOLUMNA col;
      RECT rc;
      int c;

      theme_apply_to_window(dlg);
      SendMessage(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
      GetClientRect(list, &rc);
      for (c = 0; c < 4; c++)
      {
        memset(&col, 0, sizeof(col));
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = (char *)heads[c];
        col.cx = (rc.right - rc.left - GetSystemMetrics(SM_CXVSCROLL)) * widths[c] / 100;
        SendMessageA(list, LVM_INSERTCOLUMNA, (WPARAM)c, (LPARAM)&col);
      }
      gui_list_header_menu(list);
      SendDlgItemMessageW(dlg, IDC_SCAN_SEARCH, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search the sets");
      { int k; for (k = 0; k < 4; k++) SendDlgItemMessageA(dlg, IDC_SCAN_SHOW, CB_ADDSTRING, 0, (LPARAM)scan_show_text[k]); }
      scan_show = 0;
      {
        static const GuiTip tips[] =
        {
          { IDC_SCAN_SEARCH, "Search:", "Search the sets by file name, game name or hardware." },
          { IDC_SCAN_SHOW,   "Show:", "Which sets are listed: all, the incomplete ones, the complete ones or the ones that are not recognized." },
          { IDC_SCAN_LIST,   NULL, "Every set of the game list with its state. Click a column title to sort by it (again: the other way round); pick a row to see what it is missing." },
          { IDC_SCAN_DETAIL, NULL, "The files the picked set is missing, by name, and the parent or BIOS sets it needs." },
          { IDC_SCAN_RESCAN, NULL, "Check the game folders again." },
          { IDC_SCAN_SAVE,   NULL, "Save this report as a text file." },
          { IDOK,            NULL, "Close this window." },
        };
        gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      }
      scan_sort_col = -1; scan_sort_asc = 1;
      scan_idx = NULL;
      scan_fill(dlg);
      theme_apply_to_window(dlg);
      return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_NOTIFY:
      if (((NMHDR *)lp)->idFrom == IDC_SCAN_LIST && ((NMHDR *)lp)->code == LVN_COLUMNCLICK)        /* a click on a title: sorted by that column (again: the other way round) */
      {
        int col = ((NMLISTVIEW *)lp)->iSubItem;

        if (col == scan_sort_col) scan_sort_asc = !scan_sort_asc; else { scan_sort_col = col; scan_sort_asc = 1; }
        scan_fill(dlg);
        return FALSE;
      }
      if (((NMHDR *)lp)->idFrom == IDC_SCAN_LIST && ((NMHDR *)lp)->code == LVN_ITEMCHANGED)
      {
        NMLISTVIEW *nm = (NMLISTVIEW *)lp;
        if ((nm->uChanged & LVIF_STATE) && (nm->uNewState & LVIS_SELECTED)) scan_detail(dlg, nm->iItem);
      }
      return FALSE;

    case WM_COMMAND:
      if (LOWORD(wp) == IDC_SCAN_SEARCH && HIWORD(wp) == EN_CHANGE) { scan_fill(dlg); return TRUE; }
      if (LOWORD(wp) == IDC_SCAN_SHOW)
      {
        if (HIWORD(wp) == CBN_SELCHANGE)
        {
          int c = (int)SendDlgItemMessage(dlg, IDC_SCAN_SHOW, CB_GETCURSEL, 0, 0);
          if (c >= 0 && c < 4 && c != scan_show) { scan_show = c; scan_fill(dlg); }
        }
        return TRUE;
      }
      if (LOWORD(wp) == IDC_SCAN_RESCAN)
      {
        HCURSOR old = SetCursor(LoadCursorA(NULL, IDC_WAIT));

        browser_rescan_force();
        scan_fill(dlg);
        SetCursor(old);
        return TRUE;
      }
      if (LOWORD(wp) == IDC_SCAN_SAVE) { scan_save(dlg); return TRUE; }
      if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
      {
        free(scan_idx);
        scan_idx = NULL;
        EndDialog(dlg, IDOK);
        return TRUE;
      }
      return FALSE;
  }
  return FALSE;
}

void dlg_scan_roms(HWND parent)
{
  gui_dialog_box(gui.large_ui ? IDD_SCAN_LARGE : IDD_SCAN, parent, scan_proc);
}

void dlg_game_options(HWND parent, int cheats)
{
  if (!emu_running && !fb_cheats_offline_active()) return;
  gopt_cheats = cheats;
  gui_dialog_box(gui.large_ui ? IDD_GAMEOPT_LARGE : IDD_GAMEOPT, parent, gameopt_proc);
}

/****************************************************************************
 * Service Keys: a key for each of the four extra buttons of Player 1 that FinalBurn Neo uses for a cabinet's service and test switches.
 ****************************************************************************/

static const struct { unsigned id; const char *name; } svc_btn[4] =
{
  { RETRO_DEVICE_ID_JOYPAD_R3, "R3" }, { RETRO_DEVICE_ID_JOYPAD_L3, "L3" }, { RETRO_DEVICE_ID_JOYPAD_L2, "L2" }, { RETRO_DEVICE_ID_JOYPAD_R2, "R2" }
};

static int svc_listen = -1;           /* the row whose pad button is being listened for, -1 none */
static int svc_phase;                 /* 0 waiting for every button to be let go, 1 listening */
static padmask_t svc_work[2][4];      /* the pad buttons as the window holds them */

static int svc_pad_kind(void)
{
  return gui.pad[0].device >= GUI_INPUT_XPAD_COUNT ? 1 : 0;
}

static void svc_fill(HWND dlg)
{
  int k, dev = gui.pad[0].device;

  for (k = 0; k < 4; k++)
  {
    char line[200];
    const char *n = emu_running ? fb_button_name(0, svc_btn[k].id) : NULL;

    wsprintfA(line, "%s  (%s)", n ? n : (emu_running ? "Not used by this game" : "Named by the game while it runs"), svc_btn[k].name);
    SetDlgItemTextA(dlg, IDC_SVC_LABEL0 + k, line);
    SendDlgItemMessage(dlg, IDC_SVC_KEY0 + k, HKM_SETHOTKEY, MAKEWORD(gui.svc_key[k], 0), 0);
    if (k == svc_listen) FBN_CPY(line, svc_phase ? "Press a button on the pad..." : "Let go of every button...");
    else if (dev < 0) FBN_CPY(line, "(Player 1 has no gamepad)");
    else if (svc_work[svc_pad_kind()][k]) lstrcpynA(line, input_pad_button_name(dev, svc_work[svc_pad_kind()][k]), sizeof(line));
    else FBN_CPY(line, "Pad Button: None");
    SetDlgItemTextA(dlg, IDC_SVC_PAD0 + k, line);
  }
}

/* The key boxes are Windows' hotkey controls, which paint themselves in the system's light colors whatever the theme. In the dark themes they are
   painted here, in the colors of the other text boxes; the control keeps doing the rest (taking the key, the focus). */
static LRESULT CALLBACK svc_hk_proc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
  (void)id; (void)ref;
  if (!theme_is_dark()) return DefSubclassProc(h, m, wp, lp);
  if (m == WM_ERASEBKGND) return 1;
  if (m == WM_PAINT)
  {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc;
    HBRUSH bg = CreateSolidBrush(theme_dk(RGB(56, 56, 56)));
    HBRUSH edge = CreateSolidBrush(GetFocus() == h ? theme_accent_edge() : THEME_DARK_LINE);
    HGDIOBJ of = SelectObject(dc, (HFONT)SendMessage(h, WM_GETFONT, 0, 0));
    unsigned key = (unsigned)(SendMessage(h, HKM_GETHOTKEY, 0, 0) & 0xFF);
    char name[64];

    GetClientRect(h, &rc);
    FillRect(dc, &rc, bg);
    FrameRect(dc, &rc, edge);
    if (key)
    {
      LONG scan = (LONG)MapVirtualKeyA(key, MAPVK_VK_TO_VSC) << 16;
      if ((key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT || key == VK_DELETE || key == VK_RCONTROL || key == VK_RMENU) scan |= 1L << 24;      /* (the extended keys) */
      if (!GetKeyNameTextA(scan, name, sizeof(name))) wsprintfA(name, "0x%02X", key);
    }
    else FBN_CPY(name, "None");
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, THEME_DARK_TEXT);
    rc.left += 4;
    DrawTextA(dc, name, -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    SelectObject(dc, of);
    DeleteObject(bg);
    DeleteObject(edge);
    EndPaint(h, &ps);
    return 0;
  }
  if (m == WM_KEYUP || m == WM_SYSKEYUP || m == WM_KEYDOWN || m == WM_SYSKEYDOWN || m == WM_SETFOCUS || m == WM_KILLFOCUS)
  {
    LRESULT r = DefSubclassProc(h, m, wp, lp);
    InvalidateRect(h, NULL, FALSE);                          /* (the key it holds changed, or the focus went: painted again) */
    return r;
  }
  return DefSubclassProc(h, m, wp, lp);
}

static INT_PTR CALLBACK svc_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_INITDIALOG:
    {
      INITCOMMONCONTROLSEX icc;

      icc.dwSize = sizeof(icc);
      icc.dwICC = ICC_HOTKEY_CLASS;
      InitCommonControlsEx(&icc);
      theme_apply_to_window(dlg);
      { int k; for (k = 0; k < 4; k++) SetWindowSubclass(GetDlgItem(dlg, IDC_SVC_KEY0 + k), svc_hk_proc, 91, 0); }
      {
        static const GuiTip tips[] =
        {
          { IDC_SVC_KEY0,     NULL, "The keyboard key for this service button. Click, then press the key (Backspace or Delete clears it). The row says what the game calls the button." },
          { IDC_SVC_KEY0 + 1, NULL, "The keyboard key for this service button. Click, then press the key (Backspace or Delete clears it). The row says what the game calls the button." },
          { IDC_SVC_KEY0 + 2, NULL, "The keyboard key for this service button. Click, then press the key (Backspace or Delete clears it). The row says what the game calls the button." },
          { IDC_SVC_KEY0 + 3, NULL, "The keyboard key for this service button. Click, then press the key (Backspace or Delete clears it). The row says what the game calls the button." },
          { IDC_SVC_PAD0,     NULL, "The button of Player 1's gamepad for this service button. Click, then press the button on the pad (Esc cancels; Shift+click clears it)." },
          { IDC_SVC_PAD0 + 1, NULL, "The button of Player 1's gamepad for this service button. Click, then press the button on the pad (Esc cancels; Shift+click clears it)." },
          { IDC_SVC_PAD0 + 2, NULL, "The button of Player 1's gamepad for this service button. Click, then press the button on the pad (Esc cancels; Shift+click clears it)." },
          { IDC_SVC_PAD0 + 3, NULL, "The button of Player 1's gamepad for this service button. Click, then press the button on the pad (Esc cancels; Shift+click clears it)." },
          { IDC_SVC_DEFAULTS, NULL, "Put the keys back to their defaults (F9 and F11) and clear the pad buttons." },
          { IDOK,             NULL, "Keep these keys and buttons." },
          { IDCANCEL,         NULL, "Close without saving." },
        };
        gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      }
      memcpy(svc_work, gui.svc_pad, sizeof(svc_work));
      svc_listen = -1;
      svc_fill(dlg);
      SetDlgItemTextA(dlg, IDC_SVC_NOTE,
        "To open a game's own test or service menu, hold Start of Player 1 for a second (Settings > Input > Test Menu Buttons changes that combination). "
        "The buttons above are for the ones a game's menu then asks for, such as Service 1 on a Sega System 24 or 32 board.");
      SetTimer(dlg, 71, 40, NULL);
      return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);          /* the window's own colors in the dark and colored themes */
      if (br) return (LRESULT)br;
      break;
    }

    case WM_TIMER:
      if (wp == 71 && svc_listen >= 0)
      {
        int dev = gui.pad[0].device;
        padmask_t m = dev >= 0 ? input_capture_gamepad(dev) : 0;

        if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) { svc_listen = -1; svc_fill(dlg); return TRUE; }
        if (svc_phase == 0) { if (!m) { svc_phase = 1; svc_fill(dlg); } return TRUE; }
        if (m)
        {
          svc_work[svc_pad_kind()][svc_listen] = m & (~m + 1);          /* (one button: the lowest if several are down) */
          svc_listen = -1;
          svc_fill(dlg);
        }
      }
      return TRUE;

    case WM_DESTROY:
      KillTimer(dlg, 71);
      return FALSE;

    case WM_COMMAND:
      if (LOWORD(wp) >= IDC_SVC_PAD0 && LOWORD(wp) < IDC_SVC_PAD0 + 4 && HIWORD(wp) == BN_CLICKED)
      {
        int k = LOWORD(wp) - IDC_SVC_PAD0;

        if (gui.pad[0].device < 0) return TRUE;
        if (svc_listen == k) svc_listen = -1;                                     /* a click again: stops listening */
        else if (svc_work[svc_pad_kind()][k] && svc_listen < 0 && (GetKeyState(VK_SHIFT) & 0x8000)) svc_work[svc_pad_kind()][k] = 0;   /* Shift: clears it */
        else { svc_listen = k; svc_phase = 0; }
        svc_fill(dlg);
        return TRUE;
      }
      if (LOWORD(wp) == IDC_SVC_DEFAULTS)
      {
        gui.svc_key[0] = VK_F9; gui.svc_key[1] = VK_F11; gui.svc_key[2] = gui.svc_key[3] = 0;
        memset(svc_work, 0, sizeof(svc_work));
        svc_listen = -1;
        svc_fill(dlg);
        return TRUE;
      }
      if (LOWORD(wp) == IDOK)
      {
        int k;

        for (k = 0; k < 4; k++) gui.svc_key[k] = (int)(SendDlgItemMessage(dlg, IDC_SVC_KEY0 + k, HKM_GETHOTKEY, 0, 0) & 0xFF);
        memcpy(gui.svc_pad, svc_work, sizeof(svc_work));
        EndDialog(dlg, IDOK);
        return TRUE;
      }
      if (LOWORD(wp) == IDCANCEL)
      {
        if (svc_listen >= 0) { svc_listen = -1; svc_fill(dlg); return TRUE; }          /* (Esc while a pad button is waited for stops the waiting, as the tip says: it does not close the window) */
        EndDialog(dlg, IDCANCEL);
        return TRUE;
      }
      return FALSE;
  }
  return FALSE;
}

void dlg_service_keys(HWND parent)
{
  int keep[4], k;

  for (k = 0; k < 4; k++) keep[k] = gui.svc_key[k];
  if (gui_dialog_box(gui.large_ui ? IDD_SVCKEYS_LARGE : IDD_SVCKEYS, parent, svc_proc) == IDOK) config_save();
  else for (k = 0; k < 4; k++) gui.svc_key[k] = keep[k];
}

/****************************************************************************
 * About
 ****************************************************************************/

/* STM_SETICON hands the control a handle without taking ownership of it
   (it just returns whatever icon was there before) -- kept here so
   WM_DESTROY below can DestroyIcon() it, since this LoadImageA() call
   (explicit size, no LR_SHARED) returns a private handle this dialog is
   responsible for freeing itself. */
static HICON about_big_icon;

/* The About text is a SysLink, which cuts off the first pixel of a line (the "s" at the start of a wrapped line lost its left side). The lines are broken
   here instead, each with a space in front of it, and the control is moved left by the width of that space: the text stays where it was and no letter
   touches the edge. Returns the width of the space (0 when nothing could be measured). */
static int about_pad;

static void about_wrap(HWND st, char *text, int cap)
{
  HDC dc = GetDC(st);
  HFONT of = (HFONT)SelectObject(dc, (HFONT)SendMessage(st, WM_GETFONT, 0, 0));
  RECT cr;
  SIZE sp, sz;
  char out[2400], line[400];
  char *p = text;
  int maxw, o = 0;

  about_pad = 0;
  GetClientRect(st, &cr);
  maxw = cr.right;
  if (!GetTextExtentPoint32A(dc, " ", 1, &sp) || sp.cx <= 0 || maxw <= 4 * sp.cx) { SelectObject(dc, of); ReleaseDC(st, dc); return; }
  out[0] = '\0';
  for (;;)
  {
    char *nl = strchr(p, '\n');
    size_t plen = nl ? (size_t)(nl - p) : strlen(p);
    char para[900];
    size_t k = 0;

    if (plen >= sizeof(para)) plen = sizeof(para) - 1;
    memcpy(para, p, plen); para[plen] = '\0';
    if (!plen) { if (o + 2 < (int)sizeof(out)) out[o++] = '\n'; }
    else
    {
      int ll = 0;
      line[0] = '\0';
      while (k < plen)
      {
        size_t e = k;
        char word[300], cand[420];
        int wl;

        while (e < plen && para[e] != ' ') e++;
        wl = (int)(e - k); if (wl >= (int)sizeof(word)) wl = (int)sizeof(word) - 1;
        memcpy(word, para + k, (size_t)wl); word[wl] = '\0';
        _snprintf(cand, sizeof(cand) - 1, " %s%s%s", line, ll ? " " : "", word);
        cand[sizeof(cand) - 1] = '\0';
        GetTextExtentPoint32A(dc, cand, (int)strlen(cand), &sz);
        if (ll && sz.cx > maxw)                     /* (this word does not fit: the line so far is complete) */
        {
          if (o + (int)strlen(line) + 4 < (int)sizeof(out)) { out[o++] = ' '; memcpy(out + o, line, strlen(line)); o += (int)strlen(line); out[o++] = '\n'; }
          line[0] = '\0'; ll = 0;
        }
        { size_t n = strlen(line); if (n + (ll ? 1 : 0) + (size_t)wl + 1 < sizeof(line)) { if (ll) line[n++] = ' '; memcpy(line + n, word, (size_t)wl); line[n + (size_t)wl] = '\0'; ll = 1; } }
        k = e; while (k < plen && para[k] == ' ') k++;
      }
      if (o + (int)strlen(line) + 4 < (int)sizeof(out)) { out[o++] = ' '; memcpy(out + o, line, strlen(line)); o += (int)strlen(line); out[o++] = '\n'; }
    }
    if (!nl) break;
    p = nl + 1;
  }
  while (o > 0 && out[o - 1] == '\n') o--;                 /* (no line end after the last line) */
  out[o] = '\0';
  SelectObject(dc, of);
  ReleaseDC(st, dc);
  if (o < cap) { memcpy(text, out, (size_t)o + 1); about_pad = sp.cx; }
}

static INT_PTR CALLBACK about_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  (void)lp;

  switch (msg)
  {
    case WM_INITDIALOG:
      theme_apply_to_window(dlg);
      {
        static const GuiTip tips[] = { { IDOK, NULL, "Close this window." } };
        gui_dialog_tips(dlg, tips, 1);
      }
      if (gui.large_ui)
      {
        about_big_icon = (HICON)LoadImageA(g_inst, MAKEINTRESOURCEA(IDI_APPICON),
                                            IMAGE_ICON, 64, 64, 0);
        if (about_big_icon) SendDlgItemMessage(dlg, IDC_ABOUT_ICON, STM_SETICON, (WPARAM)about_big_icon, 0);
      }
      {                                         /* a link control: "Genesis Plus EX" in the credits is a link to its page */
        char about[1400];
        char *at;

        FBN_CPY(about,
          "FinalBurn Neo EX v" APP_VERSION " (" APP_BITS ")\n"
          "\n"
          "@CORE@"
          "\n"
          "A Windows front end for FinalBurn Neo, the arcade emulator: a game list with covers, save states, rewind, cheats, netplay and more.\n"
          "\n"
          "Front end by Hazem Abdelghani (2026), based on Genesis Plus EX.\n"
          "Emulation by FinalBurn Neo (the FBNeo team), which continues FinalBurn Alpha by Dave, FinalBurn by Dave and many others.\n"
          "\n"
          "FinalBurn Neo has a non-commercial license: this program and the core may not be sold or used commercially. The Atomiswave games are run by Flycast (flyinghead and the Flycast contributors), under the GNU GPL 2 or later.");
        at = strstr(about, "@CORE@");
        if (at)                                 /* the core's own version, read from the library in the Plugins folder */
        {
          char core[200], line[260], tail[1400];

          int have_fb = fb_core_info(core, sizeof(core)), have_fc;
          char fc[200];

          line[0] = '\0';
          have_fc = fb_core_info_flycast(fc, sizeof(fc));
          if (!have_fb && !have_fc) _snprintf(line, sizeof(line) - 1, "%s\n", tr("No core found in the Plugins folder."));
          else
          {
            _snprintf(line, sizeof(line) - 1, "%s\n", tr("Cores:"));
            if (have_fb && strlen(line) + strlen(core) + 2 < sizeof(line)) { strcat(line, core); strcat(line, "\n"); }
            if (have_fc && strlen(line) + strlen(fc) + 2 < sizeof(line)) { strcat(line, fc); strcat(line, "\n"); }
          }
          line[sizeof(line) - 1] = '\0';
          FBN_CPY(tail, at + 6);
          lstrcpyA(at, line);
          FBN_CAT(about, tail);
        }
        while ((at = strstr(about, "\r\n")) != NULL) memmove(at, at + 1, strlen(at));       /* (the link control breaks lines at \n) */
        about_wrap(GetDlgItem(dlg, IDC_ABOUT_TEXT), about, (int)sizeof(about));
        at = strstr(about, "Genesis Plus EX");
        if (at)
        {
          char tail[1400];

          FBN_CPY(tail, at + lstrlenA("Genesis Plus EX"));
          lstrcpyA(at, "<a href=\"https://github.com/hazem-abdelghani/Genesis-Plus-EX\">Genesis Plus EX</a>");
          FBN_CAT(about, tail);
        }
        SendDlgItemMessage(dlg, IDC_ABOUT_TEXT, WM_SETTEXT, 0, (LPARAM)about);
      }

      SendDlgItemMessage(dlg, IDC_ABOUT_LINK1, WM_SETTEXT, 0,
        (LPARAM)"<a href=\"https://github.com/hazem-abdelghani/finalburn-neo-ex\">FinalBurn Neo EX</a>");

      /* Laid out from the text itself: the link sits two empty lines under the last paragraph, the Close button
         a little below it, and the window is only as tall as that. */
      {
        HWND st = GetDlgItem(dlg, IDC_ABOUT_TEXT), lk = GetDlgItem(dlg, IDC_ABOUT_LINK1), ok = GetDlgItem(dlg, IDOK);
        RECT tr, lr, br, calc, cr, wr;
        HDC dc = GetDC(st);
        HFONT of = (HFONT)SelectObject(dc, (HFONT)SendMessage(st, WM_GETFONT, 0, 0));
        TEXTMETRICA tm;
        char text[1024];
        int lh, th, link_y, btn_y, margin;

        GetWindowRect(st, &tr); MapWindowPoints(NULL, dlg, (POINT *)&tr, 2);
        tr.left -= about_pad;                         /* (the lines start with a space: the text stays where it was) */
        GetWindowRect(lk, &lr); MapWindowPoints(NULL, dlg, (POINT *)&lr, 2);
        GetWindowRect(ok, &br); MapWindowPoints(NULL, dlg, (POINT *)&br, 2);
        GetClientRect(dlg, &cr);
        GetTextMetricsA(dc, &tm);
        lh = tm.tmHeight;
        GetWindowTextA(st, text, sizeof(text));
        {                                           /* (what is measured is the text without its link tags) */
          char *a, *e;

          while ((a = strchr(text, '<')) != NULL && (e = strchr(a, '>')) != NULL) memmove(a, e + 1, strlen(e));
        }
        calc.left = 0; calc.top = 0; calc.right = tr.right - tr.left; calc.bottom = 0;
        DrawTextA(dc, text, -1, &calc, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, of);
        ReleaseDC(st, dc);

        th = calc.bottom + 2;
        link_y = tr.top + th + 2 * lh;
        btn_y = link_y + (lr.bottom - lr.top) + 2 * lh;
        margin = cr.bottom - br.bottom;               /* the room under the button, as in the template */
        SetWindowPos(st, NULL, tr.left, tr.top, tr.right - tr.left, th, SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(lk, NULL, lr.left, link_y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowPos(ok, NULL, br.left, btn_y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        GetWindowRect(dlg, &wr);
        cr.bottom = btn_y + (br.bottom - br.top) + margin;
        AdjustWindowRectEx(&cr, (DWORD)GetWindowLongPtr(dlg, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtr(dlg, GWL_EXSTYLE));
        SetWindowPos(dlg, NULL, 0, 0, wr.right - wr.left, cr.bottom - cr.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      SetFocus(GetDlgItem(dlg, IDOK));          /* not the first link, which would show as selected */
      return FALSE;

    case WM_NOTIFY:
    {
      NMHDR *hdr = (NMHDR *)lp;
      if ((hdr->code == NM_CLICK || hdr->code == NM_RETURN) &&
          (hdr->idFrom == IDC_ABOUT_LINK1 || hdr->idFrom == IDC_ABOUT_TEXT))
      {
        NMLINK *link = (NMLINK *)lp;
        char url[256];

        WideCharToMultiByte(CP_ACP, 0, link->item.szUrl, -1, url, sizeof(url), NULL, NULL);
        ShellExecuteA(dlg, "open", url, NULL, NULL, SW_SHOWNORMAL);
        return TRUE;
      }
      break;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_COMMAND:
      if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
      {
        EndDialog(dlg, LOWORD(wp));
        return TRUE;
      }
      return FALSE;

    case WM_CLOSE:
      EndDialog(dlg, IDCANCEL);
      return TRUE;

    case WM_DESTROY:
      if (about_big_icon) { DestroyIcon(about_big_icon); about_big_icon = NULL; }
      return TRUE;
  }

  return FALSE;
}

void dlg_about(HWND parent)
{
  gui_dialog_box(gui.large_ui ? IDD_ABOUT_LARGE : IDD_ABOUT, parent, about_proc);
}

/****************************************************************************
 * Mouse cursor while a dialog is open
 ****************************************************************************/

/* Makes sure the cursor is visible. Returns how many ShowCursor(TRUE) calls
   it took (always at least one), so gui_cursor_restore() can undo exactly
   that and leave the counter where fullscreen had put it. */
int gui_cursor_depth;                        /* windows that have asked for the pointer (the idle hiding waits while there are any) */

int gui_cursor_show(void)
{
  int calls = 1;

  gui_cursor_depth++;
  while (ShowCursor(TRUE) < 0 && calls < 64) calls++;
  return calls;
}

void gui_cursor_restore(int hidden_count)
{
  if (gui_cursor_depth > 0) gui_cursor_depth--;
  while (hidden_count-- > 0) ShowCursor(FALSE);
}

/* Windows opened by the program appear in the middle of the screen (the one the main window is on). */
void gui_center_window(HWND w)
{
  RECT r;
  MONITORINFO mi;
  HMONITOR mon = MonitorFromWindow(g_hwnd ? g_hwnd : w, MONITOR_DEFAULTTONEAREST);

  gui_fit_window(w);
  mi.cbSize = sizeof(mi);
  if (!GetWindowRect(w, &r) || !GetMonitorInfo(mon, &mi)) return;
  SetWindowPos(w, NULL, (mi.rcWork.left + mi.rcWork.right - (r.right - r.left)) / 2,
               (mi.rcWork.top + mi.rcWork.bottom - (r.bottom - r.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Question and message boxes (Yes / No, OK ...) open in the middle of the program's window, not of the screen. */
static HHOOK msgbox_hook;
static HWND msgbox_owner;                /* the window the box was opened from: it is centered over that (the Controls or Cheats window, say), not over the main window */

static LRESULT CALLBACK msgbox_center_proc(int code, WPARAM wp, LPARAM lp)
{
  HHOOK h = msgbox_hook;

  if (code == HCBT_ACTIVATE)
  {
    HWND box = (HWND)wp, ref = g_hwnd;
    HWND own = msgbox_owner ? GetAncestor(msgbox_owner, GA_ROOT) : NULL;
    RECT br, rr;
    char cls[16];

    GetClassNameA(box, cls, sizeof(cls));
    if (!lstrcmpA(cls, "#32770") && msgbox_hook)
    {
      if (own && own != g_hwnd && IsWindow(own) && IsWindowVisible(own) && !IsIconic(own)) ref = own;
      if (ref && IsWindowVisible(ref) && !IsIconic(ref) && GetWindowRect(box, &br) && GetWindowRect(ref, &rr))
      {
        int x = rr.left + ((rr.right - rr.left) - (br.right - br.left)) / 2;
        int y = rr.top + ((rr.bottom - rr.top) - (br.bottom - br.top)) / 2;
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfo(MonitorFromWindow(ref, MONITOR_DEFAULTTONEAREST), &mi))      /* kept on the screen */
        {
          if (x + (br.right - br.left) > mi.rcWork.right) x = mi.rcWork.right - (br.right - br.left);
          if (y + (br.bottom - br.top) > mi.rcWork.bottom) y = mi.rcWork.bottom - (br.bottom - br.top);
          if (x < mi.rcWork.left) x = mi.rcWork.left;
          if (y < mi.rcWork.top) y = mi.rcWork.top;
        }
        SetWindowPos(box, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      else gui_center_window(box);
      UnhookWindowsHookEx(msgbox_hook);
      msgbox_hook = NULL;
    }
  }
  return CallNextHookEx(h, code, wp, lp);
}

/* The window a question or a new window should open over: the one given, unless it is the main window while one of the program's
   own windows (Settings, Cheats ...) is open on top of it -- those open windows and questions on the main window's behalf, but the
   person is looking at the open window. */
static HWND gui_visible_top(HWND w)
{
  if (w && w == g_hwnd)
  {
    HWND lap = GetLastActivePopup(w);
    if (lap && lap != w && IsWindowVisible(lap) && !IsIconic(lap)) return lap;
  }
  return w;
}

#undef MessageBoxA
int gui_msgbox(HWND owner, const char *text, const char *caption, UINT flags)
{
  int r;
  HHOOK saved = msgbox_hook;
  HWND saved_owner = msgbox_owner;

  if (gui.log_on)                                           /* for the log: what the message said (on one line) and what was answered */
  {
    char flat[420];
    int i, n = 0;

    for (i = 0; text && text[i] && n < (int)sizeof(flat) - 1; i++) flat[n++] = (text[i] == '\n' || text[i] == '\r') ? ' ' : text[i];
    flat[n] = '\0';
    gui_log("Message box \"%s\": %s", caption ? caption : "", flat);
  }
  msgbox_owner = gui_visible_top(owner);
  msgbox_hook = SetWindowsHookExA(WH_CBT, msgbox_center_proc, NULL, GetCurrentThreadId());
  {
    /* Owned by the window that is on top of the program (Settings, Controls ... when one is open), so it always opens in front of
       it, never behind; and brought to the front of everything. */
    HWND top = owner, lap;
    if (top == g_hwnd) while ((lap = GetLastActivePopup(top)) != NULL && lap != top && IsWindowVisible(lap) && !IsIconic(lap)) top = lap;
    r = MessageBoxA(top, tr(text), tr(caption), flags | MB_SETFOREGROUND);
  }
  msgbox_owner = saved_owner;
  if (msgbox_hook) { UnhookWindowsHookEx(msgbox_hook); msgbox_hook = NULL; }
  msgbox_hook = saved;
  if (gui.log_on) gui_log("Message box answered: %d", r);
  return r;
}

#define MessageBoxA gui_msgbox

/* The program's icon in the title bar of a window (Settings, Controls, Cheats ...); small dialogs (a name to type, a question) have none. */
void gui_window_icon(HWND w)
{
  static HICON small_icon, big_icon;
  LONG_PTR ex = GetWindowLongPtr(w, GWL_EXSTYLE);

  if (!small_icon) small_icon = (HICON)LoadImageA(g_inst, MAKEINTRESOURCEA(IDI_APPICON), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
  if (!big_icon) big_icon = LoadIconA(g_inst, MAKEINTRESOURCEA(IDI_APPICON));
  if (ex & WS_EX_DLGMODALFRAME)       /* a modal-frame window shows no icon, whatever it is given */
  {
    SetWindowLongPtr(w, GWL_EXSTYLE, ex & ~(LONG_PTR)WS_EX_DLGMODALFRAME);
    SetWindowPos(w, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  }
  SendMessage(w, WM_SETICON, ICON_SMALL, (LPARAM)small_icon);
  SendMessage(w, WM_SETICON, ICON_BIG, (LPARAM)big_icon);
}

static int center_icon;               /* set by gui_dialog_box: the window about to open is one of the program's windows, not a small dialog */
static int center_icon_now;           /* the same, for the window gui_modal is opening right now */
static HHOOK center_hook;
static HWND center_parent;           /* the window a modal window was opened from, when that is not the main window */

static LRESULT CALLBACK center_proc(int code, WPARAM wp, LPARAM lp)
{
  HHOOK h = center_hook;

  if (code == HCBT_ACTIVATE)
  {
    char cls[16];
    GetClassNameA((HWND)wp, cls, sizeof(cls));
    if (!lstrcmpA(cls, "#32770") && center_hook)
    {
      HWND win = (HWND)wp, par = center_parent;
      RECT pr, wr;
      gui_fit_window(win);                         /* (a window bigger than the screen is made smaller, and scrolls) */
      if (par && par != g_hwnd && IsWindow(par) && IsWindowVisible(par) && !IsIconic(par) && GetWindowRect(par, &pr) && GetWindowRect(win, &wr))
      {
        /* opened from another window (Controls, Cheats ...): in the middle of that one, kept on the screen */
        MONITORINFO mi;
        int x = pr.left + ((pr.right - pr.left) - (wr.right - wr.left)) / 2;
        int y = pr.top + ((pr.bottom - pr.top) - (wr.bottom - wr.top)) / 2;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfo(MonitorFromWindow(par, MONITOR_DEFAULTTONEAREST), &mi))
        {
          if (x + (wr.right - wr.left) > mi.rcWork.right) x = mi.rcWork.right - (wr.right - wr.left);
          if (y + (wr.bottom - wr.top) > mi.rcWork.bottom) y = mi.rcWork.bottom - (wr.bottom - wr.top);
          if (x < mi.rcWork.left) x = mi.rcWork.left;
          if (y < mi.rcWork.top) y = mi.rcWork.top;
        }
        SetWindowPos(win, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      else gui_center_window(win);
      if (center_icon_now) gui_window_icon(win);
      UnhookWindowsHookEx(center_hook);
      center_hook = NULL;
    }
  }
  return CallNextHookEx(h, code, wp, lp);
}

static int combo_anim_depth, combo_anim_was;

/* For the crash handler: the drop-down animation is a Windows-wide setting that this program turns off while a window is open. */
void gui_restore_combo_animation(void)
{
  if (combo_anim_was) SystemParametersInfoA(SPI_SETCOMBOBOXANIMATION, 0, (PVOID)TRUE, 0);
  combo_anim_was = 0;
}

/* A drop-down list slides open with an animation; in this program's windows it opens at once instead. The Windows setting is turned off while a window is
   open and put back when the last one closes (windows opened from a window share one change). */
void gui_combo_animation_off(void)
{
  if (combo_anim_depth++ == 0)
  {
    BOOL on = FALSE;
    combo_anim_was = (SystemParametersInfoA(SPI_GETCOMBOBOXANIMATION, 0, &on, 0) && on);
    if (combo_anim_was) SystemParametersInfoA(SPI_SETCOMBOBOXANIMATION, 0, (PVOID)FALSE, 0);
  }
}

void gui_combo_animation_on(void)
{
  if (combo_anim_depth > 0 && --combo_anim_depth == 0 && combo_anim_was)
  {
    SystemParametersInfoA(SPI_SETCOMBOBOXANIMATION, 0, (PVOID)TRUE, 0);
    combo_anim_was = 0;
  }
}

/* A modal window, centered; the game goes on behind it. */
INT_PTR gui_modal(int template_id, HWND parent, DLGPROC proc, LPARAM lp)
{
  int paced = 0;
  INT_PTR r;

  center_parent = gui_visible_top(parent);
  center_icon_now = center_icon;
  center_icon = 0;
  center_hook = SetWindowsHookExA(WH_CBT, center_proc, NULL, GetCurrentThreadId());
  if (emu_running) { gui_pace(1); paced = 1; }

  gui_combo_animation_off();
  r = DialogBoxParamA(g_inst, MAKEINTRESOURCEA(template_id), parent, proc, lp);
  gui_combo_animation_on();
  if (paced) gui_pace(0);
  if (center_hook) { UnhookWindowsHookEx(center_hook); center_hook = NULL; }
  return r;
}

static const char *dialog_log_name(int id)
{
#define DLGN(x) case x: case x##_LARGE: return #x + 4
  switch (id)
  {
    DLGN(IDD_SETTINGS); DLGN(IDD_INPUT); DLGN(IDD_AUDIO); DLGN(IDD_HOTKEYS); DLGN(IDD_PADHK); DLGN(IDD_SHORTCUTS);
    DLGN(IDD_USERGUIDE); DLGN(IDD_ROMFOLDERS); DLGN(IDD_DIRECTORIES); DLGN(IDD_PICTUREADJ); DLGN(IDD_SHADERPARAMS); DLGN(IDD_SHADERBROWSER); DLGN(IDD_GAMEOPT); DLGN(IDD_SCAN); DLGN(IDD_SVCKEYS);
  }
#undef DLGN
  return "";
}

INT_PTR gui_dialog_box(int template_id, HWND parent, DLGPROC proc)
{
  INT_PTR r;
  int c = gui_cursor_show();
  DWORD t0 = GetTickCount();

  gui_log("Window opened: %s (%d)", dialog_log_name(template_id), template_id);
  center_icon = 1;
  r = gui_modal(template_id, parent, proc, 0);
  gui_cursor_restore(c);
  gui_log("Window closed: %s (%d) after %lu ms, result %d", dialog_log_name(template_id), template_id, (unsigned long)(GetTickCount() - t0), (int)r);
  gui_log_window_size();                                 /* (was the main window changed while it was open?) */
  return r;
}

/****************************************************************************
 * Open-file picker
 *
 * Uses the Vista+ "common item" dialog instead of GetOpenFileName. The old
 * API lets Windows restore its own remembered state -- last folder, window
 * size / maximized, even a previous search -- and only treats the start
 * folder as a hint. Here the start folder is forced (SetFolder) and the
 * remembered state is cleared every time, per picker (each has its own
 * GUID so they can't affect one another).
 *
 * `filter` uses the same "Name\0pattern\0Name\0pattern\0\0" layout as
 * OPENFILENAME. Returns 1 and fills `out` with the chosen path, else 0.
 ****************************************************************************/

static const GUID pick_guids[GUI_PICK_COUNT] =
{
  { 0x6f1a5c10, 0x3b7e, 0x4c1a, { 0x9a, 0x21, 0x5d, 0x0e, 0x7b, 0x11, 0xa0, 0x01 } },  /* Open ROM     */
  { 0x6f1a5c10, 0x3b7e, 0x4c1a, { 0x9a, 0x21, 0x5d, 0x0e, 0x7b, 0x11, 0xa0, 0x02 } },  /* Cheat file   */
  { 0x6f1a5c10, 0x3b7e, 0x4c1a, { 0x9a, 0x21, 0x5d, 0x0e, 0x7b, 0x11, 0xa0, 0x03 } },  /* Cover        */
  { 0x6f1a5c10, 0x3b7e, 0x4c1a, { 0x9a, 0x21, 0x5d, 0x0e, 0x7b, 0x11, 0xa0, 0x04 } },  /* Shader preset */
  { 0x6f1a5c10, 0x3b7e, 0x4c1a, { 0x9a, 0x21, 0x5d, 0x0e, 0x7b, 0x11, 0xa0, 0x05 } }   /* State file   */
};

int gui_pick_filter_start = 1;   /* the file type the next gui_pick_file() dialog opens on (1, 2 ...); back to 1 after it */
int gui_pick_filter;     /* the file type that was selected (1, 2, ...) when the last Open dialog of gui_pick_file() was closed with a file */

static int pick_file_legacy(HWND owner, const char *title, const char *filter,
                            const char *start_dir, char *out, int out_len)
{
  OPENFILENAMEA ofn;
  char flt[1024];

  out[0] = '\0';
  ZeroMemory(&ofn, sizeof(ofn));
  ofn.lStructSize     = sizeof(ofn);
  ofn.hwndOwner       = owner;
  ofn.lpstrFile       = out;
  ofn.nMaxFile        = (DWORD)out_len;
  ofn.lpstrTitle      = tr(title);
  i18n_filter(filter, flt, sizeof(flt));
  ofn.lpstrFilter     = filter ? flt : NULL;
  ofn.nFilterIndex    = (DWORD)(gui_pick_filter_start > 0 ? gui_pick_filter_start : 1);
  gui_pick_filter_start = 1;
  ofn.lpstrInitialDir = (start_dir && start_dir[0]) ? start_dir : NULL;
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY |
              OFN_EXPLORER | OFN_NOCHANGEDIR;

  if (!GetOpenFileNameA(&ofn)) return 0;
  gui_pick_filter = (int)ofn.nFilterIndex;
  return 1;
}

static int pick_file_impl(HWND owner, int which, const char *title, const char *filter,
                          const char *start_dir, char *out, int out_len)
{
  static wchar_t names[8][128], pats[8][256];
  COMDLG_FILTERSPEC specs[8];
  wchar_t wtitle[128], wpath[GUI_PATH_LEN];
  char tfilter[1024];
  IFileOpenDialog *dlg = NULL;
  HRESULT hr, hr_init;
  const char *p;
  FILEOPENDIALOGOPTIONS opts = 0;
  int n = 0, ok = 0;

  if (!out || out_len <= 0) return 0;
  out[0] = '\0';
  if (which < 0 || which >= GUI_PICK_COUNT) which = 0;

  hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
  hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                        &IID_IFileOpenDialog, (void **)&dlg);
  if (FAILED(hr) || !dlg)
  {
    if (SUCCEEDED(hr_init)) CoUninitialize();
    return pick_file_legacy(owner, title, filter, start_dir, out, out_len);
  }

  IFileOpenDialog_SetClientGuid(dlg, &pick_guids[which]);
  IFileOpenDialog_ClearClientData(dlg);

  MultiByteToWideChar(CP_ACP, 0, tr(title), -1, wtitle, 128);
  IFileOpenDialog_SetTitle(dlg, wtitle);

  i18n_filter(filter, tfilter, sizeof(tfilter));
  for (p = tfilter; *p && n < 8; n++)
  {
    MultiByteToWideChar(CP_ACP, 0, p, -1, names[n], 128);
    p += lstrlenA(p) + 1;
    MultiByteToWideChar(CP_ACP, 0, p, -1, pats[n], 256);
    p += lstrlenA(p) + 1;
    specs[n].pszName = names[n];
    specs[n].pszSpec = pats[n];
  }
  if (n > 0)
  {
    IFileOpenDialog_SetFileTypes(dlg, (UINT)n, specs);
    IFileOpenDialog_SetFileTypeIndex(dlg, (UINT)((gui_pick_filter_start > 0 && gui_pick_filter_start <= n) ? gui_pick_filter_start : 1));
  }

  gui_pick_filter_start = 1;
  IFileOpenDialog_GetOptions(dlg, &opts);
  IFileOpenDialog_SetOptions(dlg, opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                                  FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);

  if (start_dir && start_dir[0])
  {
    IShellItem *folder = NULL;

    MultiByteToWideChar(CP_ACP, 0, start_dir, -1, wpath, GUI_PATH_LEN);
    if (SUCCEEDED(SHCreateItemFromParsingName(wpath, NULL, &IID_IShellItem, (void **)&folder)) && folder)
    {
      IFileOpenDialog_SetFolder(dlg, folder);
      IShellItem_Release(folder);
    }
  }

  hr = IFileOpenDialog_Show(dlg, owner);
  if (SUCCEEDED(hr))
  {
    IShellItem *item = NULL;
    UINT chosen = 0;

    if (SUCCEEDED(IFileOpenDialog_GetFileTypeIndex(dlg, &chosen))) gui_pick_filter = (int)chosen;

    if (SUCCEEDED(IFileOpenDialog_GetResult(dlg, &item)) && item)
    {
      PWSTR w = NULL;

      if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &w)) && w)
      {
        ok = WideCharToMultiByte(CP_ACP, 0, w, -1, out, out_len, NULL, NULL) > 0;
        CoTaskMemFree(w);
      }
      IShellItem_Release(item);
    }
  }

  IFileOpenDialog_Release(dlg);
  if (SUCCEEDED(hr_init)) CoUninitialize();

  if (!ok) out[0] = '\0';
  return ok;
}

/* A "Save as" window (the classic one: it only has to hand back a path). */
int gui_save_file(HWND owner, const char *title, const char *filter, const char *defext,
                  const char *suggest, char *out, int out_len)
{
  OPENFILENAMEA ofn;
  char flt[1024];
  int c = gui_cursor_show(), ok;

  lstrcpynA(out, suggest ? suggest : "", out_len);
  ZeroMemory(&ofn, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner;
  ofn.lpstrFile = out;
  ofn.nMaxFile = (DWORD)out_len;
  ofn.lpstrTitle = tr(title);
  i18n_filter(filter, flt, sizeof(flt));
  ofn.lpstrFilter = filter ? flt : NULL;
  ofn.lpstrDefExt = defext;
  ofn.nFilterIndex = 1;
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR;
  ok = GetSaveFileNameA(&ofn) ? 1 : 0;
  gui_cursor_restore(c);
  if (!ok) out[0] = '\0';
  return ok;
}

int gui_pick_file(HWND owner, int which, const char *title, const char *filter,
                  const char *start_dir, char *out, int out_len)
{
  int c = gui_cursor_show();
  int r = pick_file_impl(owner, which, title, filter, start_dir, out, out_len);

  gui_cursor_restore(c);
  return r;
}

/****************************************************************************
 * Netplay (LAN)
 ****************************************************************************/

static np_found np_hosts[8];
static int      np_host_count;

static void np_dlg_status(HWND dlg, const char *text)
{
  SetDlgItemTextA(dlg, IDC_NP_STATUS, text);
}

/* In dark mode the system draws a group box's title in black whatever color
   the dialog asks for, which vanishes against the dark background. So the
   group boxes of this dialog paint themselves: a thin gray frame and a light
   title. (Only the frame and title are drawn; everything inside is left to the
   controls on top.) */
static LRESULT CALLBACK np_groupbox_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                         UINT_PTR id, DWORD_PTR ref)
{
  (void)ref;

  if (msg == WM_ERASEBKGND) return 1;   /* the dialog has already painted the background */

  if (msg == WM_PAINT)
  {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    char text[128];
    HFONT font = (HFONT)SendMessage(hwnd, WM_GETFONT, 0, 0);
    HGDIOBJ old_font = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
    SIZE sz;
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(100, 100, 100));
    HGDIOBJ old_pen = SelectObject(dc, pen);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    HBRUSH bg = CreateSolidBrush(THEME_DARK_BG);
    RECT patch;

    GetClientRect(hwnd, &rc);
    GetWindowTextA(hwnd, text, sizeof(text));
    GetTextExtentPoint32A(dc, text, lstrlenA(text), &sz);

    Rectangle(dc, rc.left, rc.top + sz.cy / 2, rc.right, rc.bottom);

    /* Clear the stretch of frame behind the title, then write the title. */
    patch.left = rc.left + 7; patch.right = rc.left + 13 + sz.cx;
    patch.top = rc.top;       patch.bottom = rc.top + sz.cy;
    FillRect(dc, &patch, bg);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, THEME_DARK_TEXT);
    TextOutA(dc, rc.left + 10, rc.top, text, lstrlenA(text));

    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_font);
    DeleteObject(pen);
    DeleteObject(bg);
    EndPaint(hwnd, &ps);
    return 0;
  }

  if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, np_groupbox_proc, id);

  return DefSubclassProc(hwnd, msg, wp, lp);
}

static BOOL CALLBACK np_untheme_groupbox(HWND child, LPARAM lp)
{
  char cls[16];

  (void)lp;
  if (GetClassNameA(child, cls, sizeof(cls)) && !lstrcmpiA(cls, "Button") &&
      (GetWindowLongPtr(child, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX)
  {
    SetWindowSubclass(child, np_groupbox_proc, 1, 0);
    InvalidateRect(child, NULL, TRUE);
  }
  return TRUE;
}

#define NP_JOIN_TIMER 77
static int  np_joining;              /* a Join is connecting in the background */
static char np_join_addr[64];

/* While a Join connects, the other buttons that start something are off. */
static void np_join_busy(HWND dlg, int on)
{
  static const int ids[] = { IDC_NP_JOIN, IDC_NP_HOST, IDC_NP_FIND };
  int i;
  np_joining = on;
  for (i = 0; i < 3; i++) EnableWindow(GetDlgItem(dlg, ids[i]), !on);
}

/* The list of hosts is a list view of one column; its colors are exactly the Address box's (the dialog is asked for it the way the system asks). */
#define NP_WM_COLORS (WM_APP + 7)
static COLORREF np_field_color(HWND dlg)
{
  HWND ed = GetDlgItem(dlg, IDC_NP_ADDR);
  HDC dc = CreateCompatibleDC(NULL);
  COLORREF c = GetSysColor(COLOR_WINDOW);

  if (dc && ed)
  {
    SetBkColor(dc, c);
    SendMessage(dlg, WM_CTLCOLOREDIT, (WPARAM)dc, (LPARAM)ed);
    c = GetBkColor(dc);
  }
  if (dc) DeleteDC(dc);
  return c;
}

/* What Windows draws around the list (its border, the stripe where a scroll bar would be) is painted over in the list's color unless a bar is really there. */
static LRESULT CALLBACK np_list_frame_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
  (void)ref;
  if (msg == WM_NCDESTROY) RemoveWindowSubclass(hwnd, np_list_frame_proc, id);
  if (msg == WM_NCPAINT)
  {
    LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
    if (!(GetWindowLong(hwnd, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL)))
    {
      HDC dc = GetWindowDC(hwnd);
      if (dc)
      {
        RECT wr, cr;
        POINT o;
        HBRUSH br = CreateSolidBrush(np_field_color(GetParent(hwnd)));

        GetWindowRect(hwnd, &wr);
        GetClientRect(hwnd, &cr);
        o.x = 0; o.y = 0;
        ClientToScreen(hwnd, &o);
        OffsetRect(&cr, o.x - wr.left, o.y - wr.top);
        OffsetRect(&wr, -wr.left, -wr.top);
        ExcludeClipRect(dc, cr.left, cr.top, cr.right, cr.bottom);
        FillRect(dc, &wr, br);
        DeleteObject(br);
        ReleaseDC(hwnd, dc);
      }
    }
    return res;
  }
  return DefSubclassProc(hwnd, msg, wp, lp);
}

static void np_list_colors(HWND dlg)
{
  HWND list = GetDlgItem(dlg, IDC_NP_LIST);
  COLORREF c = np_field_color(dlg);

  SetWindowPos(list, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);        /* (above the frame of the group box and everything else) */
  ListView_SetExtendedListViewStyleEx(list, LVS_EX_GRIDLINES, 0);
  SetWindowPos(list, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  ListView_SetBkColor(list, c);
  ListView_SetTextBkColor(list, c);
  ListView_SetTextColor(list, theme_is_dark() ? THEME_DARK_TEXT : GetSysColor(COLOR_WINDOWTEXT));
  gui_log("Netplay: the list of hosts uses color %06X", (unsigned)c);
  InvalidateRect(list, NULL, TRUE);
}

static INT_PTR CALLBACK netplay_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_INITDIALOG:
    {
      char buf[160];
      HWND combo = GetDlgItem(dlg, IDC_NP_DELAY);
      int i;

      np_joining = 0;
      theme_apply_to_window(dlg);
      if (theme_is_dark()) EnumChildWindows(dlg, np_untheme_groupbox, 0);

      wsprintfA(buf, "%d", gui.np_port);
      SetDlgItemTextA(dlg, IDC_NP_HOST_PORT, buf);
      SetDlgItemTextA(dlg, IDC_NP_PORT, buf);
      SetDlgItemTextA(dlg, IDC_NP_ADDR, gui.np_addr);

      for (i = 1; i <= 4; i++)
      {
        wsprintfA(buf, "%d frame%s", i, i == 1 ? "" : "s");
        SendMessageA(combo, CB_ADDSTRING, 0, (LPARAM)buf);
      }
      SendMessage(combo, CB_SETCURSEL, (WPARAM)(gui.np_delay - 1), 0);
      for (i = 2; i <= 4; i++)
      {
        wsprintfA(buf, "%d PCs", i);
        SendDlgItemMessageA(dlg, IDC_NP_NODES, CB_ADDSTRING, 0, (LPARAM)buf);
      }
      SendDlgItemMessage(dlg, IDC_NP_NODES, CB_SETCURSEL, (WPARAM)(gui.np_nodes - 2), 0);

      CheckDlgButton(dlg, IDC_NP_UPNP, gui.np_upnp ? BST_CHECKED : BST_UNCHECKED);
      wsprintfA(buf, "Your address on this network: %s", netplay_local_addresses()[0] ? netplay_local_addresses() : "(unknown)");
      SetDlgItemTextA(dlg, IDC_NP_MYADDR, buf);
      np_dlg_status(dlg, "Both players must load the same ROM and use the same FinalBurn Neo EX.exe.");
      {
        static const GuiTip tips[] =
        {
          { IDC_NP_HOST_PORT, NULL, "The port this game listens on. The other player joins this port." },
          { IDC_NP_DELAY, "Input Delay:", "Frames of input delay: more is smoother on a slow network, fewer feels more immediate." },
          { IDC_NP_NODES, "PCs:", "How many PCs play: two (two players on each) to four (one player on each). The game starts when they have all joined." },
          { IDC_NP_HOST_CODE, "Session Code (Optional):", "A code the other player has to type to join. Leave it empty to let anyone join." },
          { IDC_NP_UPNP, NULL, "Ask your router (UPnP) to forward the port while you host, so friends outside your home network can join. The port is closed again when you stop. Needs UPnP switched on in the router; if it is not, forward the port by hand." },
          { IDC_NP_HOST, NULL, "Wait for another player to join this game." },
          { IDC_NP_LIST, NULL, "Hosts found on your network. Pick one to fill in its address." },
          { IDC_NP_FIND, NULL, "Look for hosts on your local network." },
          { IDC_NP_ADDR, "Address:", "The address of the host to join." },
          { IDC_NP_PORT, NULL, "The port the host is listening on." },
          { IDC_NP_JOIN_CODE, "Code:", "The session code, if the host set one." },
          { IDC_NP_JOIN, NULL, "Join the host at this address." },
          { IDCANCEL, NULL, "Close this window." },
        };
        gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      }
      {
        HWND list = GetDlgItem(dlg, IDC_NP_LIST);
        LVCOLUMNA col;
        RECT rc;

        GetClientRect(list, &rc);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT);
        SetWindowSubclass(list, np_list_frame_proc, 2, 0);
        memset(&col, 0, sizeof(col));
        col.mask = LVCF_WIDTH; col.cx = rc.right > GetSystemMetrics(SM_CXVSCROLL) ? rc.right - GetSystemMetrics(SM_CXVSCROLL) : 100;      /* (room for the scroll bar: no sideways bar) */
        SendMessageA(list, LVM_INSERTCOLUMNA, 0, (LPARAM)&col);
        np_list_colors(dlg);
        PostMessage(dlg, NP_WM_COLORS, 0, 0);           /* (again once the window's theme is applied: it sets list colors of its own) */
      }
      return TRUE;
    }

    case NP_WM_COLORS:
      np_list_colors(dlg);
      return TRUE;

    case WM_ERASEBKGND:      /* the place of the host list is painted in its color too, so the list shows whatever is drawn (or not drawn) on top of it */
    {
      HDC edc = (HDC)wp;
      RECT cr, lr;
      HBRUSH dbr = (HBRUSH)SendMessage(dlg, WM_CTLCOLORDLG, (WPARAM)edc, (LPARAM)dlg), fbr;
      HWND hl = GetDlgItem(dlg, IDC_NP_LIST);

      GetClientRect(dlg, &cr);
      FillRect(edc, &cr, dbr ? dbr : GetSysColorBrush(COLOR_BTNFACE));
      if (hl && GetWindowRect(hl, &lr))
      {
        MapWindowPoints(NULL, dlg, (POINT *)&lr, 2);
        fbr = CreateSolidBrush(np_field_color(dlg));
        FillRect(edc, &lr, fbr);
        DeleteObject(fbr);
      }
      SetWindowLongPtr(dlg, DWLP_MSGRESULT, 1);
      return TRUE;
    }

    case WM_NOTIFY:
    {
      const NMLISTVIEW *nm = (const NMLISTVIEW *)lp;

      if (nm->hdr.idFrom == IDC_NP_LIST && nm->hdr.code == LVN_ITEMCHANGED && (nm->uChanged & LVIF_STATE) && (nm->uNewState & LVIS_SELECTED) &&
          nm->iItem >= 0 && nm->iItem < np_host_count)
      {
        char b[32];
        SetDlgItemTextA(dlg, IDC_NP_ADDR, np_hosts[nm->iItem].addr);
        wsprintfA(b, "%u", (unsigned)np_hosts[nm->iItem].port);
        SetDlgItemTextA(dlg, IDC_NP_PORT, b);
      }
      return FALSE;                     /* (not TRUE: the result left in the dialog by WM_ERASEBKGND would be taken as the answer to a custom-draw or other notice) */
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br;

      /* The list of hosts: #383838 in dark mode, the shade of the entry boxes beside it (it was #2D2D2D, too near the dialog's own to see where the list is). */
      if (GetDlgCtrlID((HWND)lp) == IDC_NP_LIST)
        br = theme_ctlcolor_ctl((HDC)wp, GetDlgItem(dlg, IDC_NP_ADDR));
      else                                  /* (the entry boxes stand out from the dialog, as in Cheats: theme_ctlcolor_ctl knows which control it is) */
        br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_COMMAND:
    {
      char err[300], code[64], addr[64], buf[32];
      int port, delay, nodes;

      switch (LOWORD(wp))
      {
        case IDC_NP_FIND:
        {
          int i;
          HWND list = GetDlgItem(dlg, IDC_NP_LIST);
          HCURSOR old = SetCursor(LoadCursorA(NULL, IDC_WAIT));

          np_dlg_status(dlg, "Looking for hosts on your network...");
          np_host_count = netplay_discover(np_hosts, 8);
          SetCursor(old);

          ListView_DeleteAllItems(list);
          for (i = 0; i < np_host_count; i++)
          {
            char line[160];
            wsprintfA(line, "%s  -  %s  (%s)%s", np_hosts[i].name, np_hosts[i].game[0] ? np_hosts[i].game : "no game",
                      np_hosts[i].addr, np_hosts[i].needs_code ? "  [code needed]" : "");
            LVITEMA it;
            memset(&it, 0, sizeof(it));
            it.mask = LVIF_TEXT; it.iItem = i; it.pszText = line;
            SendMessageA(list, LVM_INSERTITEMA, 0, (LPARAM)&it);
          }
          {
            /* The column is as wide as the longest line (or the list, when that is narrower): a longer line scrolls sideways, more hosts than rows scroll
               up and down. The bars are the list's own, which the theme code colors (and, in the colored themes, covers with its own). */
            RECT cr;
            int w;

            SendMessage(list, LVM_SETCOLUMNWIDTH, 0, LVSCW_AUTOSIZE);
            w = (int)SendMessage(list, LVM_GETCOLUMNWIDTH, 0, 0);
            GetClientRect(list, &cr);
            if (w < cr.right)
            {
              RECT c2;

              SendMessage(list, LVM_SETCOLUMNWIDTH, 0, cr.right);
              GetClientRect(list, &c2);
              if (c2.right < cr.right) SendMessage(list, LVM_SETCOLUMNWIDTH, 0, c2.right);       /* (a bar up and down took some of the width: no bar sideways for that) */
            }
            SetWindowPos(list, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
          }
          if (np_host_count)
          {
            ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            SetDlgItemTextA(dlg, IDC_NP_ADDR, np_hosts[0].addr);
            wsprintfA(buf, "%u", (unsigned)np_hosts[0].port);
            SetDlgItemTextA(dlg, IDC_NP_PORT, buf);
            np_dlg_status(dlg, np_hosts[0].needs_code ? "Found a host. Enter its session code, then Join." : "Found a host. Press Join.");
          }
          else
          {
            np_dlg_status(dlg, "No hosts found. Type the host's address below, or ask them to Host first.");
          }
          return TRUE;
        }

        case IDC_NP_HOST:
          GetDlgItemTextA(dlg, IDC_NP_HOST_PORT, buf, sizeof(buf));
          port = atoi(buf);
          GetDlgItemTextA(dlg, IDC_NP_HOST_CODE, code, sizeof(code));
          delay = (int)SendDlgItemMessage(dlg, IDC_NP_DELAY, CB_GETCURSEL, 0, 0) + 1;
          if (delay < 1) delay = 2;
          gui.np_upnp = IsDlgButtonChecked(dlg, IDC_NP_UPNP) == BST_CHECKED;
          netplay_set_upnp(gui.np_upnp);

          nodes = (int)SendDlgItemMessage(dlg, IDC_NP_NODES, CB_GETCURSEL, 0, 0) + 2;
          if (nodes < 2) nodes = 2;
          if (!netplay_host(port, code, delay, nodes, err, sizeof(err)))
          {
            np_dlg_status(dlg, err);
            return TRUE;
          }
          gui.np_port = port;
          gui.np_delay = delay;
          gui.np_nodes = nodes;
          config_save();
          gui_notify("Hosting: waiting for %d more PC%s (%s, port %d)", nodes - 1, nodes == 2 ? "" : "s", netplay_local_addresses()[0] ? netplay_local_addresses() : "this PC", port);
          EndDialog(dlg, IDOK);
          return TRUE;

        case IDC_NP_JOIN:
        {
          GetDlgItemTextA(dlg, IDC_NP_ADDR, addr, sizeof(addr));
          GetDlgItemTextA(dlg, IDC_NP_PORT, buf, sizeof(buf));
          port = atoi(buf);
          GetDlgItemTextA(dlg, IDC_NP_JOIN_CODE, code, sizeof(code));

          if (!netplay_join_start(addr, port, code, err, sizeof(err)))
          {
            np_dlg_status(dlg, err);
            return TRUE;
          }
          lstrcpynA(np_join_addr, addr, sizeof(np_join_addr));
          np_dlg_status(dlg, "Connecting... (Cancel stops it)");
          np_join_busy(dlg, 1);
          SetTimer(dlg, NP_JOIN_TIMER, 100, NULL);       /* the window stays alive while it connects */
          return TRUE;
        }

        case IDCANCEL:
          if (np_joining) { netplay_join_cancel(); KillTimer(dlg, NP_JOIN_TIMER); np_join_busy(dlg, 0); }
          EndDialog(dlg, IDCANCEL);
          return TRUE;
      }
      return FALSE;
    }

    case WM_TIMER:
      if (wp == NP_JOIN_TIMER && np_joining)
      {
        char err[300];
        int r = netplay_join_poll(err, sizeof(err));

        if (r == 0) return TRUE;
        KillTimer(dlg, NP_JOIN_TIMER);
        np_join_busy(dlg, 0);
        if (r < 0) { np_dlg_status(dlg, err); return TRUE; }
        lstrcpynA(gui.np_addr, np_join_addr, sizeof(gui.np_addr));
        config_save();
        EndDialog(dlg, IDOK);
      }
      return TRUE;

    case WM_CLOSE:
      if (np_joining) { netplay_join_cancel(); KillTimer(dlg, NP_JOIN_TIMER); np_join_busy(dlg, 0); }
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }

  return FALSE;
}

void dlg_netplay(HWND parent)
{
  gui_dialog_box(gui.large_ui ? IDD_NETPLAY_LARGE : IDD_NETPLAY, parent, netplay_proc);
}

/****************************************************************************
 * Manage Save States
 ****************************************************************************/

#define STATEMGR_SLOTS 10

static HBITMAP statemgr_bitmaps[STATEMGR_SLOTS];

static void statemgr_refresh_slot(HWND dlg, int slot)
{
  char state_p[GUI_PATH_LEN], thumb_p[GUI_PATH_LEN], label[96], stamp[32];
  HWND btn = GetDlgItem(dlg, IDC_STATEMGR_SLOT_BASE + slot);
  HWND lbl = GetDlgItem(dlg, IDC_STATEMGR_LABEL_BASE + slot);
  int exists;

  state_path(slot, state_p, sizeof(state_p));
  exists = GetFileAttributesA(state_p) != INVALID_FILE_ATTRIBUTES;

  if (statemgr_bitmaps[slot])
  {
    SendMessage(btn, BM_SETIMAGE, IMAGE_BITMAP, (LPARAM)NULL);
    DeleteObject(statemgr_bitmaps[slot]);
    statemgr_bitmaps[slot] = NULL;
  }

  if (exists)
  {
    thumb_path(slot, thumb_p, sizeof(thumb_p));
    statemgr_bitmaps[slot] = video_load_thumbnail(thumb_p);

    /* The saved picture is 128 x 96: stretch it to fill the (bigger) slot button. */
    if (statemgr_bitmaps[slot])
    {
      RECT br;
      GetClientRect(btn, &br);
      br.right -= 8; br.bottom -= 8;   /* the button's own border */
      if (br.right > 32 && br.bottom > 24)
      {
        HDC sdc = CreateCompatibleDC(NULL), ddc = CreateCompatibleDC(NULL), scr = GetDC(NULL);
        HBITMAP big = CreateCompatibleBitmap(scr, br.right, br.bottom);
        BITMAP bm;
        HGDIOBJ so = SelectObject(sdc, statemgr_bitmaps[slot]), dobj = SelectObject(ddc, big);

        GetObject(statemgr_bitmaps[slot], sizeof(bm), &bm);
        SetStretchBltMode(ddc, HALFTONE);
        SetBrushOrgEx(ddc, 0, 0, NULL);
        StretchBlt(ddc, 0, 0, br.right, br.bottom, sdc, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SelectObject(sdc, so);
        SelectObject(ddc, dobj);
        DeleteDC(sdc); DeleteDC(ddc); ReleaseDC(NULL, scr);
        DeleteObject(statemgr_bitmaps[slot]);
        statemgr_bitmaps[slot] = big;
      }
    }

    /* Three short lines -- "Slot N", time, date -- because the full
       "hh:mm:ss  DD/MM/YYYY" stamp is wider than a thumbnail column. */
    if (state_file_time(state_p, stamp, sizeof(stamp)) && lstrlenA(stamp) >= 20)
    {
      stamp[8] = '\0';
      wsprintfA(label, "Slot %d\n%s\n%s", slot, stamp, stamp + 10);
    }
    else
    {
      wsprintfA(label, "Slot %d", slot);
    }
  }
  else
  {
    wsprintfA(label, "Slot %d\nEmpty", slot);
  }

  /* Always enabled, so an empty slot can be right-clicked or double-clicked to save to it. A state without a thumbnail (an older
     save from before this dialog existed has no .bmp) still loads, just without a preview image. */
  SendMessage(btn, BM_SETIMAGE, IMAGE_BITMAP, (LPARAM)statemgr_bitmaps[slot]);
  SetWindowTextA(lbl, label);
}

static INT_PTR CALLBACK statemgr_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_INITDIALOG:
    {
      int i;
      static GuiTip tips[STATEMGR_SLOTS + 1];
      theme_apply_to_window(dlg);
      for (i = 0; i < STATEMGR_SLOTS; i++)
      {
        statemgr_refresh_slot(dlg, i);
        tips[i].id = IDC_STATEMGR_SLOT_BASE + i;
        tips[i].label = NULL;
        tips[i].tip = "Left-click loads this slot (double-click an empty one to save to it); right-click saves to it, saves it to a file, or deletes it.";
      }
      tips[STATEMGR_SLOTS].id = IDCANCEL;
      tips[STATEMGR_SLOTS].label = NULL;
      tips[STATEMGR_SLOTS].tip = "Close this window.";
      gui_dialog_tips(dlg, tips, STATEMGR_SLOTS + 1);
      return TRUE;
    }

    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
      HBRUSH br = theme_ctlcolor_ctl((HDC)wp, (HWND)lp);
      if (br) return (LRESULT)br;
      break;
    }

    case WM_CONTEXTMENU:
    {
      HWND target = (HWND)wp;
      int id = GetDlgCtrlID(target);

      if (id >= IDC_STATEMGR_SLOT_BASE && id < IDC_STATEMGR_SLOT_BASE + STATEMGR_SLOTS)
      {
        int slot = id - IDC_STATEMGR_SLOT_BASE;
        char state_p[GUI_PATH_LEN];
        int exists;
        HMENU menu;
        int cmd;

        state_path(slot, state_p, sizeof(state_p));
        exists = GetFileAttributesA(state_p) != INVALID_FILE_ATTRIBUTES;

        menu = CreatePopupMenu();
        AppendMenuA(menu, MF_STRING, 1, "Save to This Slot");
        AppendMenuA(menu, MF_STRING | (exists ? 0 : MF_GRAYED), 3, "Save This Slot As...");
        AppendMenuA(menu, MF_STRING | (exists ? 0 : MF_GRAYED), 2, "Delete");

        /* Documented Windows workaround (MSDN, TrackPopupMenu remarks):
           without this, the popup can fail to dismiss correctly if this
           window isn't confirmed as the foreground one. */
        {
          /* lp is a signed screen position (negative on a monitor left of or
             above the main one), or -1 when opened from the keyboard: then
             open it at the middle of the slot's button. */
          int px = (int)(short)LOWORD(lp), py = (int)(short)HIWORD(lp);

          if (lp == (LPARAM)-1 || (px == -1 && py == -1))
          {
            RECT br;
            GetWindowRect(target, &br);
            px = (br.left + br.right) / 2;
            py = (br.top + br.bottom) / 2;
          }

          SetForegroundWindow(dlg);
          cmd = gui_popup(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, px, py);
        }
        PostMessage(dlg, WM_NULL, 0, 0);
        DestroyMenu(menu);

        if (cmd == 1)
        {
          emu_save_state(slot);
          statemgr_refresh_slot(dlg, slot);
        }
        else if (cmd == 3 && exists)                            /* the slot's state copied to a file of your choice (as Save State to File does for the game now) */
        {
          char dest[GUI_PATH_LEN], suggest[GUI_PATH_LEN], base[GUI_PATH_LEN];
          lstrcpynA(base, emu_rom_base(), sizeof(base));
          wsprintfA(suggest, "%s slot %d.fbstate", base, slot);
          if (gui_save_file(dlg, "Save This Slot As", "FinalBurn Neo EX State\0*.fbstate\0All Files\0*.*\0\0", "fbstate", suggest, dest, sizeof(dest)))
            gui_notify(CopyFileA(state_p, dest, FALSE) ? "Slot %d saved to the file" : "Could not write the state file", slot);
        }
        else if (cmd == 2 && exists)
        {
          state_delete(slot);
          statemgr_refresh_slot(dlg, slot);
        }
        return TRUE;
      }
      return FALSE;
    }

    case WM_COMMAND:
    {
      int id = LOWORD(wp);

      if (id >= IDC_STATEMGR_SLOT_BASE && id < IDC_STATEMGR_SLOT_BASE + STATEMGR_SLOTS &&
          (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED))
      {
        int slot = id - IDC_STATEMGR_SLOT_BASE;
        char state_p[GUI_PATH_LEN];

        state_path(slot, state_p, sizeof(state_p));
        if (GetFileAttributesA(state_p) != INVALID_FILE_ATTRIBUTES)
        {
          if (HIWORD(wp) == BN_CLICKED)
          {
            emu_load_state(slot);
            EndDialog(dlg, IDOK);
          }
        }
        else if (HIWORD(wp) == BN_DOUBLECLICKED)           /* a double-click on an empty slot saves to it */
        {
          emu_save_state(slot);
          statemgr_refresh_slot(dlg, slot);
        }
        return TRUE;
      }

      if (id == IDCANCEL)
      {
        EndDialog(dlg, IDCANCEL);
        return TRUE;
      }
      return FALSE;
    }

    case WM_DESTROY:
    {
      int i;
      for (i = 0; i < STATEMGR_SLOTS; i++)
      {
        if (statemgr_bitmaps[i])
        {
          DeleteObject(statemgr_bitmaps[i]);
          statemgr_bitmaps[i] = NULL;
        }
      }
      return FALSE;
    }

    case WM_CLOSE:
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }

  return FALSE;
}

void dlg_state_manager(HWND parent)
{
  if (!emu_running) return;
  gui_dialog_box(gui.large_ui ? IDD_STATEMGR_LARGE : IDD_STATEMGR, parent, statemgr_proc);
}
