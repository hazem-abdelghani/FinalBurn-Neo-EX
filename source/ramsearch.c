/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  ramsearch.c -- Tools > Cheat Search: finds where a game keeps a value (lives, energy, credits) by searching the memory the core shows, again and
 *  again, for what changed; an address found can be frozen (written back after every frame) or set once. The window stays open while the game
 *  runs. Values are read as the core stores them in memory (8, 16 or 32 bits; the byte order of the memory area). Nothing is written to the
 *  core's own files: the frozen values are only written into its memory while this program runs the game.
 ****************************************************************************/

#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shared.h"
#include "gui.h"
#include "fbcore.h"
#include "resource.h"
#include "theme.h"
#include "netplay.h"
#include "safecopy.h"

#define RS_LIST_MAX 500                          /* the rows shown (the search itself is not limited) */
#define RS_FREEZE_MAX 32
#define RS_TOTAL_MAX (96u * 1024 * 1024)         /* the most memory a search keeps (two copies of each area: the candidates and the last look) */

HWND ramsearch_hwnd;                             /* the window while it is open (the main loop gives it its keys) */

typedef struct { unsigned char *cand; unsigned char *prev; unsigned char *ucand; unsigned char *uprev; size_t len; int region; } rs_area;      /* ucand, uprev: the state before the last Next Scan (Undo Scan) */      /* region: the number of the area in the core's list */

static rs_area area[48];
static int area_n, area_gen = -1;                /* the areas of the search, and the core's generation they were made for */
static int rs_size = 1;                          /* 1, 2 or 4 bytes */
static int rs_mode;                              /* 0 equal to the value, 1 not equal, 2 changed, 3 unchanged, 4 increased, 5 decreased */
static int rs_have;                              /* a search was started */
static int rs_undo;                              /* a Next Scan can be taken back */
static unsigned long long rs_undo_count;
static unsigned long long rs_count;              /* the candidates left */

static int list_area[RS_LIST_MAX];
static size_t list_off[RS_LIST_MAX];
static unsigned list_prev[RS_LIST_MAX];
static int list_n;
static int rs_swap;                              /* Save as Cheat: swap the two bytes of each pair of addresses (boards that keep 16-bit words byte-swapped in memory) */

static struct { int area, size, gen; size_t off; unsigned value; } frozen[RS_FREEZE_MAX];
static int frozen_n;

static const char *const size_text[3] = { "8 bits", "16 bits", "32 bits" };
static const char *const mode_text[6] =
{
  "Equal to the Value", "Not Equal to the Value", "Changed", "Not Changed", "Increased", "Decreased"
};

static unsigned rd(const unsigned char *p, int size, int big)
{
  unsigned v = 0;
  int i;

  for (i = 0; i < size; i++) v |= (unsigned)p[big ? size - 1 - i : i] << (8 * i);
  return v;
}

static void wr(unsigned char *p, int size, int big, unsigned v)
{
  int i;

  for (i = 0; i < size; i++) p[big ? size - 1 - i : i] = (unsigned char)(v >> (8 * i));
}

static void areas_free(void)
{
  int i;

  for (i = 0; i < area_n; i++) { free(area[i].cand); free(area[i].prev); free(area[i].ucand); free(area[i].uprev); }
  memset(area, 0, sizeof(area));
  area_n = 0;
  rs_have = 0;
  rs_undo = 0;
  rs_count = 0;
  list_n = 0;
}

/* The core's memory changed (another game): what was found is not valid any more. */
static int check_generation(void)
{
  if (area_gen != fb_ram_generation())
  {
    areas_free();
    frozen_n = 0;
    area_gen = fb_ram_generation();
    return 0;
  }
  return 1;
}

static void new_search(void)
{
  size_t total = 0;
  int i, n = fb_ram_count();

  areas_free();
  area_gen = fb_ram_generation();
  for (i = 0; i < n && area_n < 48; i++)
  {
    size_t len, off;
    unsigned char *p = fb_ram_region(i, &len, NULL, NULL, NULL, 0);
    rs_area *a = &area[area_n];

    if (!p || len < (size_t)rs_size) continue;
    if (total + len * 2 > RS_TOTAL_MAX) break;
    a->cand = (unsigned char *)malloc(len);
    a->prev = (unsigned char *)malloc(len);
    if (!a->cand || !a->prev) { free(a->cand); free(a->prev); a->cand = a->prev = NULL; break; }
    memset(a->cand, 0, len);
    for (off = 0; off + (size_t)rs_size <= len; off += (size_t)rs_size) { a->cand[off] = 1; rs_count++; }
    memcpy(a->prev, p, len);
    a->len = len;
    a->region = i;
    total += len * 2;
    area_n++;
  }
  rs_have = area_n > 0;
}

/* Before a Next Scan: what is left of the candidates and the last look at the memory are kept, so Undo Scan can take the scan back. */
static void undo_save(void)
{
  int i;

  rs_undo = 0;
  for (i = 0; i < area_n; i++)
  {
    rs_area *a = &area[i];

    free(a->ucand); free(a->uprev);
    a->ucand = (unsigned char *)malloc(a->len);
    a->uprev = (unsigned char *)malloc(a->len);
    if (!a->ucand || !a->uprev) { free(a->ucand); free(a->uprev); a->ucand = a->uprev = NULL; return; }
    memcpy(a->ucand, a->cand, a->len);
    memcpy(a->uprev, a->prev, a->len);
  }
  rs_undo = area_n > 0;
  rs_undo_count = rs_count;
}

/* Undo Scan: the state before the last Next Scan comes back (one step). */
static void undo_restore(void)
{
  int i;

  if (!rs_undo) return;
  for (i = 0; i < area_n; i++)
  {
    rs_area *a = &area[i];

    free(a->cand); free(a->prev);
    a->cand = a->ucand;
    a->prev = a->uprev;
    a->ucand = a->uprev = NULL;
  }
  rs_count = rs_undo_count;
  rs_undo = 0;
}

/* One search step: what is left of the candidates is kept when it fits the way of finding chosen; then this look becomes the one the next step is compared with. */
static void search_step(unsigned value)
{
  int i;

  undo_save();                              /* (before the count starts again from nothing) */
  list_n = 0;
  rs_count = 0;
  for (i = 0; i < area_n; i++)
  {
    size_t len, off;
    int big = 0;
    unsigned char *p = fb_ram_region(area[i].region, &len, NULL, &big, NULL, 0);
    rs_area *a = &area[i];

    if (!p || len != a->len) continue;
    for (off = 0; off + (size_t)rs_size <= len; off += (size_t)rs_size)
    {
      unsigned cur, old;
      int keep;

      if (!a->cand[off]) continue;
      cur = rd(p + off, rs_size, big);
      old = rd(a->prev + off, rs_size, big);
      switch (rs_mode)
      {
        case 0:  keep = cur == value; break;
        case 1:  keep = cur != value; break;
        case 2:  keep = cur != old; break;
        case 3:  keep = cur == old; break;
        case 4:  keep = cur > old; break;
        default: keep = cur < old; break;
      }
      if (!keep) { a->cand[off] = 0; continue; }
      rs_count++;
      if (list_n < RS_LIST_MAX) { list_area[list_n] = a->region; list_off[list_n] = off; list_prev[list_n] = old; list_n++; }
    }
    memcpy(a->prev, p, len);
  }
}

/* The sets of the first search (before any step) are listed from the candidates too. */
static void list_first(void)
{
  int i;

  list_n = 0;
  for (i = 0; i < area_n && list_n < RS_LIST_MAX; i++)
  {
    size_t off;
    int big = 0;
    unsigned char *p = fb_ram_region(area[i].region, NULL, NULL, &big, NULL, 0);

    if (!p) continue;
    for (off = 0; off + (size_t)rs_size <= area[i].len && list_n < RS_LIST_MAX; off += (size_t)rs_size)
      if (area[i].cand[off]) { list_area[list_n] = area[i].region; list_off[list_n] = off; list_prev[list_n] = rd(area[i].prev + off, rs_size, big); list_n++; }
  }
}

static int is_frozen(int a, size_t off)
{
  int i;

  for (i = 0; i < frozen_n; i++) if (frozen[i].area == a && frozen[i].off == off && frozen[i].size == rs_size) return i;
  return -1;
}

/* Called after every emulated frame: the frozen values are written back into the core's memory. */
void ramsearch_frame(void)
{
  int i;

  if (!frozen_n) return;
  if (frozen[0].gen != fb_ram_generation()) { frozen_n = 0; return; }       /* (another game) */
  for (i = 0; i < frozen_n; i++)
  {
    size_t len;
    int big = 0;
    unsigned char *p = fb_ram_region(frozen[i].area, &len, NULL, &big, NULL, 0);

    if (p && frozen[i].off + (size_t)frozen[i].size <= len) wr(p + frozen[i].off, frozen[i].size, big, frozen[i].value);
  }
}

void ramsearch_reset(void)
{
  areas_free();
  frozen_n = 0;
  area_gen = -1;
}

/* ---- the window ---- */

static void addr_text(int a, size_t off, char *out)
{
  unsigned long long start = 0;

  fb_ram_region(a, NULL, &start, NULL, NULL, 0);
  wsprintfA(out, "%08lX", (unsigned long)(start + off));
}

static void row_values(HWND list, int row)
{
  char t[48];
  size_t len;
  int big = 0, a = list_area[row], f;
  unsigned char *p = fb_ram_region(a, &len, NULL, &big, NULL, 0);
  LVITEMA li;

  if (!p) return;
  memset(&li, 0, sizeof(li));
  li.mask = LVIF_TEXT;
  li.iItem = row;
  li.pszText = t;
  wsprintfA(t, "%u (%X)", rd(p + list_off[row], rs_size, big), rd(p + list_off[row], rs_size, big));
  li.iSubItem = 2;
  SendMessageA(list, LVM_SETITEMTEXTA, (WPARAM)row, (LPARAM)&li);
  wsprintfA(t, "%u", list_prev[row]);
  li.iSubItem = 3;
  SendMessageA(list, LVM_SETITEMTEXTA, (WPARAM)row, (LPARAM)&li);
  f = is_frozen(a, list_off[row]);
  if (f >= 0) wsprintfA(t, "Frozen at %u", frozen[f].value); else t[0] = '\0';
  li.iSubItem = 4;
  SendMessageA(list, LVM_SETITEMTEXTA, (WPARAM)row, (LPARAM)&li);
}

static void fill_list(HWND dlg)
{
  HWND list = GetDlgItem(dlg, IDC_RAM_LIST);
  char t[200], nm[32];
  int i;

  SendMessage(list, WM_SETREDRAW, FALSE, 0);
  ListView_DeleteAllItems(list);
  for (i = 0; i < list_n; i++)
  {
    LVITEMA li;

    memset(&li, 0, sizeof(li));
    li.mask = LVIF_TEXT;
    li.iItem = i;
    li.pszText = t;
    addr_text(list_area[i], list_off[i], t);
    SendMessageA(list, LVM_INSERTITEMA, 0, (LPARAM)&li);
    fb_ram_region(list_area[i], NULL, NULL, NULL, nm, sizeof(nm));
    li.iSubItem = 1;
    lstrcpynA(t, nm, sizeof(t));
    SendMessageA(list, LVM_SETITEMTEXTA, (WPARAM)i, (LPARAM)&li);
    row_values(list, i);
  }
  SendMessage(list, WM_SETREDRAW, TRUE, 0);
  if (!rs_have) FBN_CPY(t, "No scan yet: press First Scan.");
  else if (rs_count > (unsigned long long)list_n) wsprintfA(t, "%lu addresses are left (the first %d are listed): scan again to narrow them down.", (unsigned long)rs_count, list_n);
  else wsprintfA(t, "%lu address%s left.", (unsigned long)rs_count, rs_count == 1 ? "" : "es");
  SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, t);
}

/* The Freeze button says what a press does to the selected address: Freeze, or Unfreeze when that address is frozen already. */
static void update_freeze_button(HWND dlg)
{
  HWND list = GetDlgItem(dlg, IDC_RAM_LIST);
  int sel = ListView_GetNextItem(list, -1, LVNI_SELECTED);
  const char *want = (sel >= 0 && sel < list_n && is_frozen(list_area[sel], list_off[sel]) >= 0) ? "Unfreeze" : "Freeze";
  char now[16];

  GetDlgItemTextA(dlg, IDC_RAM_FREEZE, now, sizeof(now));
  if (lstrcmpA(now, want) != 0) SetDlgItemTextA(dlg, IDC_RAM_FREEZE, want);
}

static int rs_cell_pending = -1;                 /* the row whose Change Value window opens when the timer fires (after the button-up of the double-click) */

static int parse_text(const char *t, unsigned *out)
{
  char *end;
  unsigned long v;

  while (*t == ' ') t++;
  if (!t[0]) return 0;
  v = strtoul(t, &end, (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) ? 16 : 10);
  while (*end == ' ') end++;
  if (*end) return 0;
  *out = (unsigned)v;
  return 1;
}

/* Change Value: a small window asks for the new number of an address. */
static char rv_text[40];
static unsigned rv_value;

static INT_PTR CALLBACK rv_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  switch (msg)
  {
    case WM_INITDIALOG:
      theme_apply_to_window(dlg);                            /* (no program icon in this small window's title bar) */
      SetDlgItemTextA(dlg, IDC_RAMV_EDIT, rv_text);
      SendDlgItemMessage(dlg, IDC_RAMV_EDIT, EM_SETSEL, 0, -1);
      SetFocus(GetDlgItem(dlg, IDC_RAMV_EDIT));
      return FALSE;                                          /* (the focus is set here) */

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
      if (LOWORD(wp) == IDOK)
      {
        char t[40];

        GetDlgItemTextA(dlg, IDC_RAMV_EDIT, t, sizeof(t));
        if (!parse_text(t, &rv_value)) { SetDlgItemTextA(dlg, IDC_RAMV_LABEL, "Type a number (decimal, or 0x and hexadecimal)."); return TRUE; }
        ShowWindow(dlg, SW_HIDE);                            /* (gone at once; the loop is woken to see the end) */
        EndDialog(dlg, IDOK);
        PostMessage(dlg, WM_NULL, 0, 0);
        return TRUE;
      }
      if (LOWORD(wp) == IDCANCEL) { ShowWindow(dlg, SW_HIDE); EndDialog(dlg, IDCANCEL); PostMessage(dlg, WM_NULL, 0, 0); return TRUE; }
      return FALSE;

    case WM_CLOSE:
      EndDialog(dlg, IDCANCEL);
      return TRUE;
  }
  return FALSE;
}

static void change_value(HWND dlg, HWND list, int row)
{
  size_t len;
  int big = 0;
  unsigned char *p;

  if (row < 0 || row >= list_n) return;
  p = fb_ram_region(list_area[row], &len, NULL, &big, NULL, 0);
  if (!p || list_off[row] + (size_t)rs_size > len) return;
  wsprintfA(rv_text, "%u", rd(p + list_off[row], rs_size, big));
  {
    INT_PTR res = gui_modal(gui.large_ui ? IDD_RAMVALUE_LARGE : IDD_RAMVALUE, dlg, rv_proc, 0);

    /* The small window was hidden before it ended (so it goes at once): Windows then gave the focus to some other window and the Cheat Search went behind
       the others. The Cheat Search is brought back to the front, whichever button was pressed. */
    SetForegroundWindow(dlg);
    BringWindowToTop(dlg);
    SetActiveWindow(dlg);
    if (res != IDOK) return;
  }
  if (!emu_running) return;
  check_generation();
  p = fb_ram_region(list_area[row], &len, NULL, &big, NULL, 0);
  if (!p || row >= list_n || list_off[row] + (size_t)rs_size > len) return;
  wr(p + list_off[row], rs_size, big, rv_value);
  row_values(list, row);
}

static int parse_value(HWND dlg, unsigned *out)
{
  char t[40], *end;
  unsigned long v;

  GetDlgItemTextA(dlg, IDC_RAM_VALUE, t, sizeof(t));
  if (!t[0]) return 0;
  v = strtoul(t, &end, (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) ? 16 : 10);
  if (*end) return 0;
  *out = (unsigned)v;
  return 1;
}

static void sync_buttons(HWND dlg)
{
  SendDlgItemMessage(dlg, IDC_RAM_SIZE, CB_SETCURSEL, (WPARAM)(rs_size == 1 ? 0 : rs_size == 2 ? 1 : 2), 0);
  SendDlgItemMessage(dlg, IDC_RAM_MODE, CB_SETCURSEL, (WPARAM)rs_mode, 0);
  EnableWindow(GetDlgItem(dlg, IDC_RAM_UNDO), rs_undo);
}

/* Save as Cheat: the selected address becomes a cheat in FinalBurn Neo's own cheat file format, in Cheats\<set>.ini:
     cheat "Name" / default 0 / 0 "Disabled" / 1 "Enabled", <cpu>, <address>, <value byte> [, <cpu>, <address>, <value byte> ...]
   The address is the one the core's memory map gives for it (the CPU's own address); a value of 16 or 32 bits is written as one entry for each byte, in the order
   the memory keeps them. Which CPU the memory belongs to and whether the pairs are swapped is not told by the core: both can be set in the window. */
static int save_cheat(HWND dlg, int row, unsigned v, char *msg)
{
  char set[80], path[GUI_PATH_LEN], name[120], line[900], cpu_t[16], *dot;
  const char *base = strrchr(emu_rom_path(), '\\');
  unsigned char tmp[4] = { 0, 0, 0, 0 };
  unsigned long long start = 0;
  int big = 0, k, cpu = 0, n;
  FILE *fp;
  long fsize;

  base = base ? base + 1 : emu_rom_path();
  lstrcpynA(set, base, sizeof(set));
  dot = strrchr(set, '.');
  if (dot) *dot = '\0';
  for (k = 0; set[k]; k++) if (set[k] >= 'A' && set[k] <= 'Z') set[k] = (char)(set[k] + 32);
  if (!set[0]) { lstrcpyA(msg, "The game has no name to save the cheat under."); return 0; }

  GetDlgItemTextA(dlg, IDC_RAM_CPU, cpu_t, sizeof(cpu_t));
  if (cpu_t[0]) cpu = atoi(cpu_t);
  if (cpu < 0 || cpu > 7) cpu = 0;
  GetDlgItemTextA(dlg, IDC_RAM_NAME, name, sizeof(name));
  for (k = 0; name[k]; k++) if (name[k] == '"' || name[k] == '\r' || name[k] == '\n') name[k] = ' ';
  fb_ram_region(list_area[row], NULL, &start, &big, NULL, 0);
  if (!name[0]) wsprintfA(name, "RAM %08lX = %u", (unsigned long)(start + list_off[row]), v);

  wr(tmp, rs_size, big, v);                                      /* the bytes as the memory keeps them: tmp[0] at the address, tmp[1] after it ... */
  wsprintfA(line, "1 \"Enabled\"");
  for (k = 0; k < rs_size; k++)
  {
    unsigned long long a = start + list_off[row] + (unsigned long long)k;

    if (rs_swap) a ^= 1;
    n = lstrlenA(line);
    wsprintfA(line + n, ", %d, 0x%lX, 0x%02X", cpu, (unsigned long)a, tmp[k]);
  }

  fb_cheats_dir(path, sizeof(path));
  gui_make_dirs(path);
  if (lstrlenA(path) + lstrlenA(set) + 8 >= (int)sizeof(path)) { lstrcpyA(msg, "The cheats folder's path is too long."); return 0; }
  wsprintfA(path + lstrlenA(path), "\\%s.ini", set);
  fp = fopen(path, "ab+");
  if (!fp) { gui_snprintf(msg, 400, "Could not write %s.", path); return 0; }          /* (msg holds 400: a long path is cut, not run over) */
  fseek(fp, 0, SEEK_END);
  fsize = ftell(fp);
  if (fsize > 0)                                                           /* (the file ends with a line, then an empty one) */
  {
    unsigned char last = 0;

    fseek(fp, -1, SEEK_END);
    if (fread(&last, 1, 1, fp) != 1) last = 0;
    fseek(fp, 0, SEEK_END);
    fputs(last == '\n' ? "\r\n" : "\r\n\r\n", fp);
  }
  fprintf(fp, "cheat \"%s\"\r\ndefault 0\r\n0 \"Disabled\"\r\n%s\r\n", name, line);
  fclose(fp);
  gui_snprintf(msg, 400, "Saved as \"%s\" in the cheat file of %s (CPU %d). Start the game again, then switch it on in Tools > Cheats.", name, set, cpu);
  return 1;
}

static INT_PTR CALLBACK ram_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
  HWND list = GetDlgItem(dlg, IDC_RAM_LIST);

  switch (msg)
  {
    case WM_INITDIALOG:
    {
      static const char *const heads[5] = { "Address", "Area", "Value", "Before", "Frozen" };
      static const int widths[5] = { 17, 20, 25, 17, 21 };
      LVCOLUMNA col;
      RECT rc;
      int c;

      gui_window_icon(dlg);                                  /* the program's icon in the title bar, as in the other windows */
      gui_combo_animation_off();                             /* its drop-downs open at once, as in the other windows (put back when it closes) */
      for (c = 0; c < 3; c++) SendDlgItemMessageA(dlg, IDC_RAM_SIZE, CB_ADDSTRING, 0, (LPARAM)size_text[c]);
      for (c = 0; c < 6; c++) SendDlgItemMessageA(dlg, IDC_RAM_MODE, CB_ADDSTRING, 0, (LPARAM)mode_text[c]);
      theme_apply_to_window(dlg);
      SendMessage(list, LVM_SETEXTENDEDLISTVIEWSTYLE, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
      GetClientRect(list, &rc);
      for (c = 0; c < 5; c++)
      {
        memset(&col, 0, sizeof(col));
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = (char *)heads[c];
        col.cx = (rc.right - rc.left - GetSystemMetrics(SM_CXVSCROLL)) * widths[c] / 100;
        SendMessageA(list, LVM_INSERTCOLUMNA, (WPARAM)c, (LPARAM)&col);
      }
      gui_list_header_menu(list);
      SendDlgItemMessageW(dlg, IDC_RAM_NAME, EM_SETCUEBANNER, TRUE, (LPARAM)L"Name for the cheat");
      SendDlgItemMessageW(dlg, IDC_RAM_CPU, EM_SETCUEBANNER, TRUE, (LPARAM)L"CPU");
      CheckDlgButton(dlg, IDC_RAM_SWAP, rs_swap ? BST_CHECKED : BST_UNCHECKED);
      SetDlgItemTextA(dlg, IDC_RAM_NOTE,
        "Find a value (lives, energy): press First Scan, play until it changes, set Find (Equal to the Value with the new number, or Changed) and press Next Scan; "
        "repeat until a few addresses are left (Undo Scan takes the last one back). Select one and press Freeze, or double-click the address's Value, type a number and press OK to write it once. "
        "Add Cheat writes it into this game's cheat file (CPU 0 unless you type another; try Swap Pairs if it does nothing).");
      {
        static const GuiTip tips[] =
        {
          { IDC_RAM_SIZE,     "Size:", "How many bits the value has: 8 (0 to 255), 16 or 32. A change of size starts the search again." },
          { IDC_RAM_MODE,     "Find:", "How Next Scan picks the addresses that are left: the value equals the number typed, differs from it, changed since the last scan, did not change, went up or went down." },
          { IDC_RAM_VALUE,    "Value:", "The number to look for (Equal / Not Equal), to freeze or set, or to save in a cheat. A decimal number, or 0x and hexadecimal. Left empty, an address keeps the value it has." },
          { IDC_RAM_NEW,      NULL, "First Scan: look at all of the game's memory and start a new search. Do it when the value you look for is on screen (3 lives)." },
          { IDC_RAM_SEARCH,   NULL, "Next Scan: keep only the addresses whose value now fits the Find setting, compared with the last scan." },
          { IDC_RAM_UNDO,     NULL, "Undo Scan: take the last Next Scan back (one step)." },
          { IDC_RAM_FREEZE,   NULL, "Freeze: write the value into the selected address after every frame so it never changes. The button then says Unfreeze: press it to let that address go." },
          { IDC_RAM_LIST,     NULL, "The addresses left: address, area of memory, the value now, the value at the scan before, and whether it is frozen. Double-click the Value of a row to type a new number for that address in a small window; OK writes it once." },
          { IDC_RAM_NAME,     NULL, "The name the cheat gets in the cheat file (Add Cheat). Empty: the address and value." },
          { IDC_RAM_CPU,      "CPU:", "Which CPU of the game the memory belongs to (0 is the main CPU). If the saved cheat does nothing in the game, try another number." },
          { IDC_RAM_SWAP,     NULL, "Swap Pairs (tick it): for boards that keep 16-bit words with their two bytes swapped. If the saved cheat does nothing, try the other setting." },
          { IDC_RAM_UNFREEZE, NULL, "Unfreeze All: let every frozen address go." },
          { IDC_RAM_SAVECHEAT, NULL, "Add Cheat: put the selected address into this game's cheat file (System\\fbneo\\cheats). Start the game again, then switch it on in Tools > Cheats." },
          { IDCANCEL,         NULL, "Close this window (frozen values stay frozen)." },
        };
        gui_dialog_tips(dlg, tips, (int)(sizeof(tips) / sizeof(tips[0])));
      }
      check_generation();
      sync_buttons(dlg);
      if (rs_have) { fill_list(dlg); update_freeze_button(dlg); } else SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "No scan yet: press First Scan.");
      SetTimer(dlg, 1, 500, NULL);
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

    case WM_TIMER:                                           /* the values shown follow the game */
    {
      int i;

      if (wp == 2)                                           /* (the box over a Value opens) */
      {
        KillTimer(dlg, 2);
        { int row = rs_cell_pending; rs_cell_pending = -1; if (row >= 0) PostMessage(dlg, WM_APP + 22, (WPARAM)row, 0); }       /* (the window opens from an ordinary message, not from inside the timer) */
        return TRUE;
      }

      if (!emu_running || !check_generation())
      {
        if (list_n || ListView_GetItemCount(list))
        {
          list_n = 0;
          ListView_DeleteAllItems(list);
          SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "The game was closed or changed: start a game and a new search.");
        }
        return TRUE;
      }
      for (i = 0; i < list_n; i++) row_values(list, i);
      return TRUE;
    }

    case WM_APP + 22:
      change_value(dlg, list, (int)wp);
      return TRUE;

    case WM_NOTIFY:
    {
      const NMITEMACTIVATE *ia = (const NMITEMACTIVATE *)lp;

      if (ia->hdr.idFrom == IDC_RAM_LIST && ia->hdr.code == LVN_ITEMCHANGED && (((const NMLISTVIEW *)lp)->uChanged & LVIF_STATE))
      {
        update_freeze_button(dlg);
        return FALSE;
      }
      if (ia->hdr.idFrom == IDC_RAM_LIST && ia->hdr.code == NM_DBLCLK)
      {
        LVHITTESTINFO ht;

        memset(&ht, 0, sizeof(ht));
        ht.pt = ia->ptAction;
        if (ListView_SubItemHitTest(list, &ht) >= 0 && ht.iItem >= 0 && ht.iSubItem == 2)      /* the Value column */
        {
          ListView_SetItemState(list, ht.iItem, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
          if (!emu_running || netplay_active() || fb_ram_count() == 0) SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Start a game first (not during netplay).");
          else { rs_cell_pending = ht.iItem; SetTimer(dlg, 2, 150, NULL); }       /* (opened after the list has finished with the click, the button-up included: it takes the focus back then) */
        }
        SetWindowLongPtr(dlg, DWLP_MSGRESULT, 0);
        return TRUE;
      }
      return FALSE;
    }

    case WM_COMMAND:
    {
      int id = LOWORD(wp), sel;
      unsigned v = 0;

      if (id == IDC_RAM_SIZE && HIWORD(wp) == CBN_SELCHANGE)
      {
        int c = (int)SendDlgItemMessage(dlg, IDC_RAM_SIZE, CB_GETCURSEL, 0, 0), ns = c == 0 ? 1 : c == 1 ? 2 : 4;

        if (c >= 0 && ns != rs_size)
        {
          rs_size = ns;
          areas_free();
          ListView_DeleteAllItems(list);
          sync_buttons(dlg);
          SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "The size changed: press First Scan.");
        }
        return TRUE;
      }
      if (id == IDC_RAM_MODE && HIWORD(wp) == CBN_SELCHANGE)
      {
        int c = (int)SendDlgItemMessage(dlg, IDC_RAM_MODE, CB_GETCURSEL, 0, 0);

        if (c >= 0 && c < 6) rs_mode = c;
        return TRUE;
      }
      if (HIWORD(wp) != BN_CLICKED && id != IDCANCEL) return FALSE;
      if (id == IDC_RAM_UNDO)
      {
        if (rs_undo) { undo_restore(); list_first(); fill_list(dlg); update_freeze_button(dlg); sync_buttons(dlg); }
        return TRUE;
      }
      if (id == IDC_RAM_NEW || id == IDC_RAM_SEARCH || id == IDC_RAM_FREEZE)
      {
        if (!emu_running || fb_ram_count() == 0)
        {
          SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, emu_running ? "This game does not show its memory to the program: it cannot be searched." : "Start a game first.");
          return TRUE;
        }
        if (netplay_active()) { SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Not during a netplay session (it would put the PCs out of step)."); return TRUE; }
        check_generation();
      }
      if (id == IDC_RAM_NEW)
      {
        new_search();
        list_first();
        fill_list(dlg);
        update_freeze_button(dlg);
        sync_buttons(dlg);
        return TRUE;
      }
      if (id == IDC_RAM_SEARCH)
      {
        if (!rs_have) { SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Press First Scan first."); return TRUE; }
        if (rs_mode <= 1 && !parse_value(dlg, &v)) { SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Type the value to look for (a number, or 0x for hexadecimal)."); return TRUE; }
        search_step(v);
        fill_list(dlg);
        update_freeze_button(dlg);
        sync_buttons(dlg);
        return TRUE;
      }
      sel = ListView_GetNextItem(list, -1, LVNI_SELECTED);
      if (id == IDC_RAM_FREEZE)
      {
        size_t len;
        int big = 0, f;
        unsigned char *p;

        if (sel < 0 || sel >= list_n) { SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Select an address in the list first."); return TRUE; }
        p = fb_ram_region(list_area[sel], &len, NULL, &big, NULL, 0);
        if (!p || list_off[sel] + (size_t)rs_size > len) return TRUE;
        f = is_frozen(list_area[sel], list_off[sel]);
        if (id == IDC_RAM_FREEZE && f >= 0)                  /* a second press lets it go */
        {
          frozen[f] = frozen[--frozen_n];
        }
        else
        {
          if (!parse_value(dlg, &v))
          {
            v = rd(p + list_off[sel], rs_size, big);       /* (no value typed: the one it has now) */
          }
          if (f < 0 && frozen_n < RS_FREEZE_MAX)
          {
            frozen[frozen_n].area = list_area[sel]; frozen[frozen_n].off = list_off[sel]; frozen[frozen_n].size = rs_size;
            frozen[frozen_n].gen = fb_ram_generation(); frozen[frozen_n].value = v; frozen_n++;
            wr(p + list_off[sel], rs_size, big, v);
          }
          else if (f < 0) { SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Too many frozen values (32): let some go first."); return TRUE; }
        }
        row_values(list, sel);
        update_freeze_button(dlg);
        return TRUE;
      }
      if (id == IDC_RAM_SWAP) { rs_swap = IsDlgButtonChecked(dlg, IDC_RAM_SWAP) == BST_CHECKED; return TRUE; }
      if (id == IDC_RAM_SAVECHEAT)
      {
        char m[400];
        size_t len;
        int big = 0;
        unsigned char *p;

        if (!emu_running) { SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Start a game first."); return TRUE; }
        if (sel < 0 || sel >= list_n) { SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, "Select an address in the list first."); return TRUE; }
        p = fb_ram_region(list_area[sel], &len, NULL, &big, NULL, 0);
        if (!p || list_off[sel] + (size_t)rs_size > len) return TRUE;
        if (!parse_value(dlg, &v)) v = rd(p + list_off[sel], rs_size, big);       /* (no value typed: the one it has now) */
        save_cheat(dlg, sel, v, m);
        SetDlgItemTextA(dlg, IDC_RAM_SUMMARY, m);
        return TRUE;
      }
      if (id == IDC_RAM_UNFREEZE) { int i; frozen_n = 0; for (i = 0; i < list_n; i++) row_values(list, i); update_freeze_button(dlg); return TRUE; }
      if (id == IDOK) { SendMessage(dlg, WM_COMMAND, MAKEWPARAM(IDC_RAM_SEARCH, BN_CLICKED), 0); return TRUE; }      /* Enter in the value box searches (it must not close the window) */
      if (id == IDCANCEL) { DestroyWindow(dlg); return TRUE; }
      return FALSE;
    }

    case WM_CLOSE:
      DestroyWindow(dlg);
      return TRUE;

    case WM_DESTROY:
      rs_cell_pending = -1;
      KillTimer(dlg, 1);
      KillTimer(dlg, 2);
      gui_combo_animation_on();
      ramsearch_hwnd = NULL;
      return FALSE;
  }
  return FALSE;
}

void dlg_ram_search(HWND parent)
{
  if (ramsearch_hwnd && IsWindow(ramsearch_hwnd)) { ShowWindow(ramsearch_hwnd, SW_SHOW); SetForegroundWindow(ramsearch_hwnd); return; }
  ramsearch_hwnd = CreateDialogParamA(g_inst, MAKEINTRESOURCEA(gui.large_ui ? IDD_RAMSEARCH_LARGE : IDD_RAMSEARCH), parent, ram_proc, 0);
  if (ramsearch_hwnd)
  {
    RECT pr, wr2;
    MONITORINFO mi;
    int w, x, y;

    gui_fit_window(ramsearch_hwnd);                             /* (a screen too small for it: it is made smaller and scrolls, as every other window of the program does) */
    GetWindowRect(parent, &pr);
    GetWindowRect(ramsearch_hwnd, &wr2);
    w = wr2.right - wr2.left;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfo(MonitorFromWindow(parent, MONITOR_DEFAULTTONEAREST), &mi)) { mi.rcWork.left = 0; mi.rcWork.right = 1920; }
    x = pr.right + 8;                                           /* beside the game's window when the screen has room, else over its right part */
    if (x + w > mi.rcWork.right) x = pr.left - w - 8;
    if (x < mi.rcWork.left) x = pr.right - w - 20 > mi.rcWork.left ? pr.right - w - 20 : mi.rcWork.left;
    y = pr.top + 40;
    SetWindowPos(ramsearch_hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(ramsearch_hwnd, SW_SHOW);
  }
}
