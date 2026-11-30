/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  coreupdate.c -- Help > Check for Core Updates.
 *
 *  Asks the libretro build server for the date of the newest FinalBurn Neo
 *  core (fbneo_libretro.dll.zip for this program's size), compares it with the
 *  core in the Plugins folder and, when the player agrees, downloads it,
 *  checks it and puts it in the Plugins folder. The old core is kept as
 *  <name>.bak. Nothing is done without asking, and never while a game runs
 *  (the core is then in use). FinalBurn Neo is (c) its authors, non-commercial.
 *  The Flycast core of the Atomiswave games (flycast_libretro.dll.zip) is
 *  checked the same way, after it, also when it is not in the Plugins folder yet
 *  (Flycast is (c) its authors, GNU GPL 2 or later).
 ****************************************************************************/

#include <windows.h>
#include <wininet.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "shared.h"
#include "gui.h"
#include "i18n.h"
#include "fbcore.h"
#include "theme.h"
#include "safecopy.h"
extern int gui_dpi;

/* The cores that can be updated: FinalBurn Neo always, Flycast when its library is in the Plugins folder. */
typedef struct { const char *url, *file, *name; } cu_core;

#ifdef _WIN64
static const cu_core cu_cores[2] =
{
  { "https://buildbot.libretro.com/nightly/windows/x86_64/latest/fbneo_libretro.dll.zip",   "fbneo_libretro-64.dll",   "FinalBurn Neo" },
  { "https://buildbot.libretro.com/nightly/windows/x86_64/latest/flycast_libretro.dll.zip", "flycast_libretro-64.dll", "Flycast" }
};
#define CU_MACHINE 0x8664
#else
static const cu_core cu_cores[2] =
{
  { "https://buildbot.libretro.com/nightly/windows/x86/latest/fbneo_libretro.dll.zip",      "fbneo_libretro-32.dll",   "FinalBurn Neo" },
  { "https://buildbot.libretro.com/nightly/windows/x86/latest/flycast_libretro.dll.zip",    "flycast_libretro-32.dll", "Flycast" }
};
#define CU_MACHINE 0x014c
#endif

#define CU_MAX_ZIP (96u * 1024u * 1024u)
#define CU_MAX_DLL (400u * 1024u * 1024u)

static unsigned short rd16(const unsigned char *p) { return (unsigned short)(p[0] | (p[1] << 8)); }
static unsigned long  rd32(const unsigned char *p) { return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24); }

/* Opens the URL; the date the server gives the file goes to *lm (when it is given). Returns the open handle, or NULL. */
static HINTERNET cu_open(HINTERNET net, const char *address, FILETIME *lm, int *have_lm)
{
  HINTERNET url;
  DWORD code = 0, len = sizeof(code);
  SYSTEMTIME st;

  *have_lm = 0;
  url = InternetOpenUrlA(net, address, "Accept: */*\r\n", (DWORD)-1, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_UI | INTERNET_FLAG_KEEP_CONNECTION, 0);
  if (!url) return NULL;
  if (!HttpQueryInfoA(url, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &code, &len, NULL) || code != 200) { InternetCloseHandle(url); return NULL; }
  len = sizeof(st);
  if (HttpQueryInfoA(url, HTTP_QUERY_LAST_MODIFIED | HTTP_QUERY_FLAG_SYSTEMTIME, &st, &len, NULL) && SystemTimeToFileTime(&st, lm)) *have_lm = 1;
  return url;
}

static unsigned __int64 ft64(const FILETIME *f) { return ((unsigned __int64)f->dwHighDateTime << 32) | f->dwLowDateTime; }

static void ft_text(const FILETIME *f, char *out, int n)
{
  SYSTEMTIME st;
  if (FileTimeToSystemTime(f, &st)) _snprintf(out, n - 1, "%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay); else lstrcpynA(out, "?", n);
  out[n - 1] = '\0';
}

/* The first .dll of a zip, unpacked (stored or deflated). Returns a malloc'ed buffer, or NULL. */
static unsigned char *cu_unzip_dll(const unsigned char *z, size_t zn, size_t *out_n)
{
  size_t i, scan = zn > 65600 ? zn - 65600 : 0;
  size_t eocd = 0, cd, cdn, k;

  if (zn < 22) return NULL;
  for (i = zn >= 22 ? zn - 22 : 0; ; i--)
  {
    if (z[i] == 0x50 && rd32(z + i) == 0x06054b50UL) { eocd = i; break; }
    if (i <= scan) return NULL;
  }
  cdn = rd16(z + eocd + 10);
  cd = (size_t)rd32(z + eocd + 16);
  for (k = 0; k < cdn; k++)
  {
    unsigned long csize, usize, loff;
    int method, nl, el, cl;
    const unsigned char *e;

    if (cd + 46 > zn) return NULL;
    e = z + cd;
    if (rd32(e) != 0x02014b50UL) return NULL;
    method = rd16(e + 10); csize = rd32(e + 20); usize = rd32(e + 24);
    nl = rd16(e + 28); el = rd16(e + 30); cl = rd16(e + 32); loff = rd32(e + 42);
    if (cd + 46 + (size_t)nl > zn) return NULL;
    if (nl > 4 && !_strnicmp((const char *)e + 46 + nl - 4, ".dll", 4) && usize > 0 && usize <= CU_MAX_DLL)
    {
      const unsigned char *l;
      size_t data;
      unsigned char *out;

      if ((size_t)loff + 30 > zn) return NULL;
      l = z + loff;
      if (rd32(l) != 0x04034b50UL) return NULL;
      data = (size_t)loff + 30 + rd16(l + 26) + rd16(l + 28);
      if (data > zn || csize > zn - data) return NULL;
      out = (unsigned char *)malloc(usize);
      if (!out) return NULL;
      if (method == 0 && csize == usize) memcpy(out, z + data, usize);
      else if (method == 8)
      {
        z_stream s;
        int r;
        memset(&s, 0, sizeof(s));
        if (inflateInit2(&s, -15) != Z_OK) { free(out); return NULL; }
        s.next_in = (Bytef *)(z + data); s.avail_in = csize; s.next_out = out; s.avail_out = usize;
        r = inflate(&s, Z_FINISH);
        inflateEnd(&s);
        if (r != Z_STREAM_END || s.total_out != usize) { free(out); return NULL; }
      }
      else { free(out); return NULL; }
      *out_n = usize;
      return out;
    }
    cd += 46 + (size_t)nl + el + cl;
  }
  return NULL;
}

/* Is this a DLL of the right kind (MZ, PE, this program's size) that has the libretro functions? Loaded only to look at it (no code runs). */
static int cu_valid(const char *path, const unsigned char *d, size_t n)
{
  unsigned long pe;
  HMODULE m;
  int ok;

  if (n < 0x100 || d[0] != 'M' || d[1] != 'Z') return 0;
  pe = rd32(d + 0x3c);
  if (pe > n - 6 || rd32(d + pe) != 0x00004550UL || rd16(d + pe + 4) != CU_MACHINE) return 0;
  m = LoadLibraryExA(path, NULL, DONT_RESOLVE_DLL_REFERENCES);
  if (!m) return 0;
  ok = GetProcAddress(m, "retro_run") && GetProcAddress(m, "retro_load_game") && GetProcAddress(m, "retro_get_system_info");
  FreeLibrary(m);
  return ok;
}


/* ---- the work runs on a thread, the person sees a small window with a progress bar (and Cancel) instead of a busy pointer ---- */
typedef struct
{
  int mode;                              /* 0: ask the server for the date, 1: download the zip */
  const char *address;                   /* the zip of the core on the server */
  HINTERNET net;
  FILETIME lm;
  int have_lm;
  unsigned char *zip;
  size_t zn;
  volatile LONG got, total, done, ok, cancel;
  HINTERNET volatile url;                 /* the open request: Cancel closes it from the window's side, which ends a read that is waiting on a dead connection */
} cu_job;

static DWORD WINAPI cu_thread(LPVOID arg)
{
  cu_job *j = (cu_job *)arg;
  HINTERNET url = cu_open(j->net, j->address, &j->lm, &j->have_lm);

  j->url = url;
  if (j->cancel && url) { HINTERNET u = (HINTERNET)InterlockedExchangePointer((PVOID volatile *)&j->url, NULL); if (u) InternetCloseHandle(u); url = NULL; }

  if (url && j->mode == 1)
  {
    DWORD cl = 0, len = sizeof(cl), got;
    size_t cap = 0;
    int good = 1;

    if (HttpQueryInfoA(url, HTTP_QUERY_CONTENT_LENGTH | HTTP_QUERY_FLAG_NUMBER, &cl, &len, NULL)) j->total = (LONG)cl;
    for (;;)
    {
      unsigned char chunk[16384];

      if (j->cancel) { good = 0; break; }
      if (!InternetReadFile(url, chunk, sizeof(chunk), &got)) { good = 0; break; }
      if (!got) { if (j->total > 0 && (LONG)j->zn != j->total) good = 0; break; }          /* (a download cut short) */
      if (j->zn + got > CU_MAX_ZIP) { good = 0; break; }
      if (j->zn + got > cap)
      {
        unsigned char *nz;
        cap = cap ? cap * 2 : 1u << 22;
        if (cap < j->zn + got) cap = j->zn + got;
        nz = (unsigned char *)realloc(j->zip, cap);
        if (!nz) { good = 0; break; }
        j->zip = nz;
      }
      memcpy(j->zip + j->zn, chunk, got);
      j->zn += got;
      j->got = (LONG)j->zn;
    }
    if (!good) { free(j->zip); j->zip = NULL; j->zn = 0; }
    j->ok = good;
  }
  else j->ok = url != NULL;
  if (url)
  {
    HINTERNET u = (HINTERNET)InterlockedExchangePointer((PVOID volatile *)&j->url, NULL);       /* (whoever takes it closes it: not twice) */
    if (u) InternetCloseHandle(u);
  }
  j->done = 1;
  return 0;
}

static LRESULT CALLBACK cu_wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
  cu_job *j = (cu_job *)GetWindowLongPtr(w, GWLP_USERDATA);

  switch (m)
  {
    case WM_COMMAND:
      if (LOWORD(wp) == IDCANCEL && j) j->cancel = 1;
      return 0;
    case WM_CLOSE:
      if (j) j->cancel = 1;
      return 0;
    case WM_ERASEBKGND:
    {
      RECT r;
      HBRUSH b = CreateSolidBrush(theme_is_dark() ? THEME_DARK_BG : GetSysColor(COLOR_BTNFACE));
      GetClientRect(w, &r);
      FillRect((HDC)wp, &r, b);
      DeleteObject(b);
      return 1;
    }
    case WM_CTLCOLORSTATIC:
      if (theme_is_dark()) { SetTextColor((HDC)wp, THEME_DARK_TEXT); SetBkColor((HDC)wp, THEME_DARK_BG); static HBRUSH bb; if (bb) DeleteObject(bb); bb = CreateSolidBrush(THEME_DARK_BG); return (LRESULT)bb; }
      SetBkColor((HDC)wp, GetSysColor(COLOR_BTNFACE));
      return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
  }
  return DefWindowProcA(w, m, wp, lp);
}

/* Runs the job with the window; returns when the thread is done (or cancelled). The window shows only if it takes more than a moment. */
static void cu_run(HWND owner, cu_job *j, const char *text, const char *title)
{
  static int reg;
  HWND w, st, bar, cancel;
  HANDLE th;
  HFONT font;
  NONCLIENTMETRICSA ncm;
  DWORD t0 = GetTickCount();
  int shown = 0, s = gui_dpi > 0 ? gui_dpi : 96, W = 360 * s / 96, H = 118 * s / 96, m = 16 * s / 96;
  RECT r;
  MSG msg;

  if (!reg)
  {
    WNDCLASSA wc;
    INITCOMMONCONTROLSEX ic;
    ic.dwSize = sizeof(ic); ic.dwICC = ICC_PROGRESS_CLASS; InitCommonControlsEx(&ic);
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = cu_wndproc; wc.hInstance = GetModuleHandle(NULL); wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.lpszClassName = "FbnexCoreUpdate";
    RegisterClassA(&wc);
    reg = 1;
  }
  w = CreateWindowExA(WS_EX_DLGMODALFRAME, "FbnexCoreUpdate", title, WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 0, W, H, owner, NULL, GetModuleHandle(NULL), NULL);
  if (!w) { j->ok = 0; j->done = 1; return; }
  SetWindowLongPtr(w, GWLP_USERDATA, (LONG_PTR)j);
  GetClientRect(w, &r);
  {                                              /* (the client area is what the layout is made for) */
    RECT wr; GetWindowRect(w, &wr);
    SetWindowPos(w, NULL, 0, 0, W + (wr.right - wr.left) - r.right, H + (wr.bottom - wr.top) - r.bottom, SWP_NOMOVE | SWP_NOZORDER);
  }
  st = CreateWindowExA(0, "STATIC", text, WS_CHILD | WS_VISIBLE, m, m, W - 2 * m, 20 * s / 96, w, NULL, GetModuleHandle(NULL), NULL);
  bar = CreateWindowExA(0, PROGRESS_CLASSA, "", WS_CHILD | WS_VISIBLE | PBS_SMOOTH, m, m + 28 * s / 96, W - 2 * m, 16 * s / 96, w, NULL, GetModuleHandle(NULL), NULL);
  cancel = CreateWindowExA(0, "BUTTON", tr("Cancel"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, W - m - 80 * s / 96, H - m - 24 * s / 96, 80 * s / 96, 24 * s / 96, w, (HMENU)(INT_PTR)IDCANCEL, GetModuleHandle(NULL), NULL);
  memset(&ncm, 0, sizeof(ncm)); ncm.cbSize = sizeof(ncm);
  font = SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0) ? CreateFontIndirectA(&ncm.lfMessageFont) : NULL;
  if (font) { SendMessage(st, WM_SETFONT, (WPARAM)font, TRUE); SendMessage(cancel, WM_SETFONT, (WPARAM)font, TRUE); }
  SendMessage(bar, PBM_SETRANGE32, 0, 100);
  theme_apply_to_window(w);
  {                                              /* in the middle of the program's window (the screen's middle when that is hidden) */
    RECT orc, wr2;
    if (owner && IsWindowVisible(owner) && !IsIconic(owner) && GetWindowRect(owner, &orc) && GetWindowRect(w, &wr2))
      SetWindowPos(w, NULL, orc.left + ((orc.right - orc.left) - (wr2.right - wr2.left)) / 2, orc.top + ((orc.bottom - orc.top) - (wr2.bottom - wr2.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    else gui_center_window(w);
  }
  EnableWindow(owner, FALSE);

  th = CreateThread(NULL, 0, cu_thread, j, 0, NULL);
  if (!th) { j->ok = 0; j->done = 1; }                 /* (no thread: nothing will ever set done, and the loop below would never end) */
  while (!j->done)
  {
    if (j->cancel)                                    /* Cancel: a read waiting on the network is ended at once */
    {
      HINTERNET u = (HINTERNET)InterlockedExchangePointer((PVOID volatile *)&j->url, NULL);
      if (u) InternetCloseHandle(u);
    }
    if (!shown && GetTickCount() - t0 > 300) { ShowWindow(w, SW_SHOW); shown = 1; }
    if (shown)
    {
      if (j->total > 0)
      {
        LONG pct = (LONG)((long long)j->got * 100 / j->total);
        if (GetWindowLong(bar, GWL_STYLE) & PBS_MARQUEE) { SetWindowLong(bar, GWL_STYLE, GetWindowLong(bar, GWL_STYLE) & ~PBS_MARQUEE); SendMessage(bar, PBM_SETMARQUEE, FALSE, 0); }
        SendMessage(bar, PBM_SETPOS, pct > 100 ? 100 : pct, 0);
      }
      else if (!(GetWindowLong(bar, GWL_STYLE) & PBS_MARQUEE))
      {
        SetWindowLong(bar, GWL_STYLE, GetWindowLong(bar, GWL_STYLE) | PBS_MARQUEE);
        SendMessage(bar, PBM_SETMARQUEE, TRUE, 40);
      }
    }
    if (th) MsgWaitForMultipleObjects(1, &th, FALSE, 50, QS_ALLINPUT); else Sleep(10);
    while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE))
    {
      if (!IsDialogMessage(w, &msg)) { TranslateMessage(&msg); DispatchMessage(&msg); }
    }
  }
  if (th) { WaitForSingleObject(th, 5000); CloseHandle(th); }
  EnableWindow(owner, TRUE);
  DestroyWindow(w);
  SetForegroundWindow(owner);
  if (font) DeleteObject(font);
}

/* What the check learned about one core. */
typedef struct
{
  const cu_core *core;
  char dll[MAX_PATH + 16], tmp[MAX_PATH + 16], bak[MAX_PATH + 16], d1[16], d2[16];
  FILETIME lm, local;
  int have_lm, have_local, ok, newer;
} cu_state;

static HINTERNET cu_net_open(void)
{
  HINTERNET net = InternetOpenA("FinalBurn Neo EX", INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);

  if (net)
  {
    DWORD tmo = 12000;                              /* (a dead link gives up after 12 seconds, whatever Cancel does) */

    InternetSetOptionA(net, INTERNET_OPTION_CONNECT_TIMEOUT, &tmo, sizeof(tmo));
    InternetSetOptionA(net, INTERNET_OPTION_SEND_TIMEOUT, &tmo, sizeof(tmo));
    InternetSetOptionA(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &tmo, sizeof(tmo));
  }
  return net;
}

/* The core in the Plugins folder and the one on the server: their dates, and whether the server's is newer. */
static void cu_query(HWND owner, const cu_core *core, cu_state *st)
{
  char exe[MAX_PATH], dir[MAX_PATH + 16];
  char *slash;
  HINTERNET net;
  HANDLE h;
  cu_job job;

  memset(st, 0, sizeof(*st));
  st->core = core;
  GetModuleFileNameA(NULL, exe, sizeof(exe));
  slash = strrchr(exe, '\\');
  if (slash) slash[1] = '\0'; else exe[0] = '\0';
  _snprintf(dir, sizeof(dir) - 1, "%sPlugins\\", exe);
  _snprintf(st->dll, sizeof(st->dll) - 1, "%s%s", dir, core->file);
  _snprintf(st->tmp, sizeof(st->tmp) - 1, "%s%s.new", dir, core->file);
  _snprintf(st->bak, sizeof(st->bak) - 1, "%s%s.bak", dir, core->file);
  dir[sizeof(dir) - 1] = st->dll[sizeof(st->dll) - 1] = st->tmp[sizeof(st->tmp) - 1] = st->bak[sizeof(st->bak) - 1] = '\0';

  h = CreateFileA(st->dll, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
  if (h != INVALID_HANDLE_VALUE) { st->have_local = GetFileTime(h, NULL, NULL, &st->local); CloseHandle(h); }

  net = cu_net_open();
  if (!net) return;
  memset(&job, 0, sizeof(job));
  job.mode = 0; job.net = net; job.address = core->url;
  cu_run(owner, &job, tr("Checking for a newer core..."), tr("Check for Core Updates"));
  st->lm = job.lm; st->have_lm = job.have_lm;
  st->ok = job.ok;
  InternetCloseHandle(net);
  if (!st->ok) return;
  st->newer = !(st->have_lm && st->have_local && ft64(&st->lm) <= ft64(&st->local) + 12ull * 3600ull * 10000000ull);
  if (st->have_lm) ft_text(&st->lm, st->d2, sizeof(st->d2)); else FBN_CPY(st->d2, "?");
  if (st->have_local) ft_text(&st->local, st->d1, sizeof(st->d1)); else FBN_CPY(st->d1, tr("none"));
}

/* Downloads the core and puts it in the Plugins folder (the old one is kept as .bak): 1 when it was replaced. */
static int cu_install(HWND owner, const cu_state *st)
{
  HINTERNET net;
  HANDLE h;
  unsigned char *zip = NULL, *dllbuf = NULL;
  size_t zn = 0, dn = 0;
  DWORD got;
  cu_job job;
  const char *title = tr("Check for Core Updates");

  net = cu_net_open();
  if (!net)
  {
    MessageBoxA(owner, tr("The download failed or the file is not a core zip. Nothing was changed."), title, MB_OK | MB_ICONWARNING);
    return 0;
  }
  memset(&job, 0, sizeof(job));
  job.mode = 1; job.net = net; job.address = st->core->url;
  cu_run(owner, &job, tr("Downloading the core..."), title);
  InternetCloseHandle(net);
  zip = job.ok ? job.zip : NULL; zn = job.zn;
  if (!job.ok) free(job.zip);
  if (job.cancel) { free(zip); return 0; }
  if (zip && zn > 22) dllbuf = cu_unzip_dll(zip, zn, &dn);
  free(zip);
  if (!dllbuf)
  {
    MessageBoxA(owner, tr("The download failed or the file is not a core zip. Nothing was changed."), title, MB_OK | MB_ICONWARNING);
    return 0;
  }

  h = CreateFileA(st->tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE || !WriteFile(h, dllbuf, (DWORD)dn, &got, NULL) || got != (DWORD)dn)
  {
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    DeleteFileA(st->tmp);
    free(dllbuf);
    MessageBoxA(owner, tr("The new core could not be written to the Plugins folder. Nothing was changed."), title, MB_OK | MB_ICONWARNING);
    return 0;
  }
  if (st->have_lm) SetFileTime(h, NULL, NULL, &st->lm);       /* (so the next check sees the same date as the server's) */
  CloseHandle(h);
  if (!cu_valid(st->tmp, dllbuf, dn))
  {
    DeleteFileA(st->tmp);
    free(dllbuf);
    MessageBoxA(owner, tr("The downloaded file is not a usable core for this program. Nothing was changed."), title, MB_OK | MB_ICONWARNING);
    return 0;
  }
  free(dllbuf);

  if (GetFileAttributesA(st->dll) != INVALID_FILE_ATTRIBUTES && !MoveFileExA(st->dll, st->bak, MOVEFILE_REPLACE_EXISTING))
  {
    DeleteFileA(st->tmp);
    MessageBoxA(owner, tr("The old core could not be put aside. Nothing was changed."), title, MB_OK | MB_ICONWARNING);
    return 0;
  }
  if (!MoveFileExA(st->tmp, st->dll, MOVEFILE_REPLACE_EXISTING))
  {
    MoveFileExA(st->bak, st->dll, MOVEFILE_REPLACE_EXISTING);       /* (put the old one back) */
    DeleteFileA(st->tmp);
    MessageBoxA(owner, tr("The new core could not be put in place. The old one was kept."), title, MB_OK | MB_ICONWARNING);
    return 0;
  }
  return 1;
}


/* Help > Check for Core Updates: both cores in one dialog (the FinalBurn Neo core and the Flycast core), one question for the newer ones. 1 when a core was updated. */
int gui_check_core_update(HWND owner)
{
  cu_state st[2];
  char msg[900], line[200];
  const char *title = tr("Check for Core Updates");
  int i, newer = 0, updated = 0;

  if (fb_active()) return 0;                      /* (the menu item is grayed while a game runs: this is only a guard) */
  for (i = 0; i < 2; i++)
  {
    cu_query(owner, &cu_cores[i], &st[i]);
    if (!st[i].ok)
    {
      MessageBoxA(owner, tr("The libretro build server could not be reached. Check your internet connection and try again."), title, MB_OK | MB_ICONWARNING);
      return 0;
    }
    newer += st[i].newer;
  }
  msg[0] = '\0';
  for (i = 0; i < 2; i++)
  {
    if (st[i].newer) _snprintf(line, sizeof(line) - 1, tr("%s core: new version %s (current: %s)"), st[i].core->name, st[i].d2, st[i].d1);
    else _snprintf(line, sizeof(line) - 1, tr("%s core: up to date (%s)"), st[i].core->name, st[i].d1);
    line[sizeof(line) - 1] = '\0';
    if (strlen(msg) + strlen(line) + 4 < sizeof(msg)) { strcat(msg, line); strcat(msg, "\n"); }
  }
  if (!newer)
  {
    MessageBoxA(owner, msg, title, MB_OK | MB_ICONINFORMATION);
    return 0;
  }
  {
    const char *ask = tr("\nDownload the new core(s) from the libretro build\nserver and put them in the Plugins folder? The old\ncore is kept as .bak.\n\nNote: save states made with the old core may\nnot work with the new version.");

    if (strlen(msg) + strlen(ask) + 1 < sizeof(msg)) strcat(msg, ask);
  }
  if (MessageBoxA(owner, msg, title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return 0;
  for (i = 0; i < 2; i++)
    if (st[i].newer && cu_install(owner, &st[i])) updated = 1;
  return updated;
}
