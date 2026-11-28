/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  setcheck.c -- see setcheck.h. Only the central directory at the end of a zip is read.
 ****************************************************************************/

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "shared.h"
#include "gui.h"
#include "setcheck.h"
#include "resource.h"
#include "safecopy.h"

/* ---- the table (crcs.bin) ---- */

typedef struct { const char *name, *cloneof, *romof; const unsigned char *crc; const char *fnames; int n; } set_row;

static unsigned char *tab_data;
static set_row       *tab_rows;
static int            tab_n;
static int            tab_tried;

static unsigned rd32(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24); }

static void tab_load(void)
{
  HRSRC res;
  const unsigned char *src;
  uLongf len;
  unsigned char *p, *end;
  int i, count;

  if (tab_tried) return;
  tab_tried = 1;
  res = FindResourceA(NULL, MAKEINTRESOURCEA(IDR_CRCDB), (LPCSTR)RT_RCDATA);
  if (!res) return;
  src = (const unsigned char *)LockResource(LoadResource(NULL, res));
  if (!src) return;
  len = (uLongf)rd32(src);
  tab_data = (unsigned char *)malloc((size_t)len + 8);
  if (!tab_data) return;
  if (uncompress(tab_data, &len, src + 4, SizeofResource(NULL, res) - 4) != Z_OK) { free(tab_data); tab_data = NULL; return; }
  end = tab_data + len;
  count = (int)rd32(tab_data);
  tab_rows = (set_row *)calloc((size_t)count + 1, sizeof(set_row));
  if (!tab_rows) { free(tab_data); tab_data = NULL; return; }
  p = tab_data + 4;
  for (i = 0; i < count && p < end; i++)
  {
    set_row *r = &tab_rows[i];

    r->name = (const char *)p;    p += strlen((const char *)p) + 1;
    r->cloneof = (const char *)p; p += strlen((const char *)p) + 1;
    r->romof = (const char *)p;   p += strlen((const char *)p) + 1;
    if (p + 2 > end) break;
    r->n = (int)(p[0] | (p[1] << 8));
    p += 2;
    r->crc = p;
    p += (size_t)r->n * 4;
    if (p > end) break;
    r->fnames = (const char *)p;                    /* the file name of each checksum, one after the other */
    {
      int k2;

      for (k2 = 0; k2 < r->n && p < end; k2++) p += strlen((const char *)p) + 1;
    }
    if (p > end) break;
    tab_n = i + 1;
  }
}

static int row_cmp(const void *a, const void *b)
{
  return strcmp((const char *)a, ((const set_row *)b)->name);
}

static const set_row *row_find(const char *name)
{
  tab_load();
  if (!tab_rows || !tab_n) return NULL;
  return (const set_row *)bsearch(name, tab_rows, (size_t)tab_n, sizeof(set_row), row_cmp);
}

/* ---- the CRC-32 list of a zip, kept for the scan ---- */

typedef struct zcache { char path[GUI_PATH_LEN]; unsigned *crc; int n; struct zcache *next; } zcache;

#define ZHASH 8192
static zcache *zhash[ZHASH];

static unsigned hash_path(const char *s)
{
  unsigned h = 2166136261u;
  for (; *s; s++) { h ^= (unsigned char)((*s >= 'A' && *s <= 'Z') ? *s + 32 : *s); h *= 16777619u; }
  return h;
}

static void zf_free(void);

void setcheck_reset(void)
{
  int i;

  zf_free();                                   /* (the folders are read again) */

  for (i = 0; i < ZHASH; i++)
  {
    zcache *z = zhash[i];
    while (z) { zcache *nx = z->next; free(z->crc); free(z); z = nx; }
    zhash[i] = NULL;
  }
}

static int crc_cmp(const void *a, const void *b)
{
  unsigned x = *(const unsigned *)a, y = *(const unsigned *)b;
  return x < y ? -1 : x > y;
}

static int read_at(HANDLE f, unsigned long long off, void *buf, DWORD len)
{
  LARGE_INTEGER li;
  DWORD got = 0;

  li.QuadPart = (LONGLONG)off;
  if (!SetFilePointerEx(f, li, NULL, FILE_BEGIN)) return 0;
  return ReadFile(f, buf, len, &got, NULL) && got == len;
}

/* The CRC-32 of every file in the zip's central directory (sorted), or NULL when it is not a readable zip. */
static unsigned *zip_read(const char *path, int *count)
{
  HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  LARGE_INTEGER sz;
  unsigned char tail[65536 + 64], *cd = NULL;
  DWORD tl;
  unsigned long long cd_off, cd_size, entries;
  unsigned *out = NULL;
  int i, n = 0, found = -1;

  *count = 0;
  if (f == INVALID_HANDLE_VALUE) return NULL;
  if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 22) { CloseHandle(f); return NULL; }
  tl = sz.QuadPart < (LONGLONG)sizeof(tail) ? (DWORD)sz.QuadPart : (DWORD)sizeof(tail);
  if (!read_at(f, (unsigned long long)sz.QuadPart - tl, tail, tl)) { CloseHandle(f); return NULL; }
  for (i = (int)tl - 22; i >= 0; i--)
    if (tail[i] == 'P' && tail[i + 1] == 'K' && tail[i + 2] == 5 && tail[i + 3] == 6) { found = i; break; }
  if (found < 0) { CloseHandle(f); return NULL; }
  entries = (unsigned)(tail[found + 10] | (tail[found + 11] << 8));
  cd_size = rd32(tail + found + 12);
  cd_off = rd32(tail + found + 16);
  if ((cd_off == 0xFFFFFFFFu || entries == 0xFFFFu || cd_size == 0xFFFFFFFFu) && found >= 20 &&
      tail[found - 20] == 'P' && tail[found - 19] == 'K' && tail[found - 18] == 6 && tail[found - 17] == 7)
  {
    unsigned char z[56];
    unsigned long long z64 = (unsigned long long)rd32(tail + found - 12) | ((unsigned long long)rd32(tail + found - 8) << 32);

    if (!read_at(f, z64, z, sizeof(z)) || z[0] != 'P' || z[1] != 'K' || z[2] != 6 || z[3] != 6) { CloseHandle(f); return NULL; }
    entries = (unsigned long long)rd32(z + 32) | ((unsigned long long)rd32(z + 36) << 32);
    cd_size = (unsigned long long)rd32(z + 40) | ((unsigned long long)rd32(z + 44) << 32);
    cd_off  = (unsigned long long)rd32(z + 48) | ((unsigned long long)rd32(z + 52) << 32);
  }
  if (cd_size > 32u * 1024 * 1024 || cd_off > (unsigned long long)sz.QuadPart || cd_size > (unsigned long long)sz.QuadPart - cd_off) { CloseHandle(f); return NULL; }     /* (written so that a huge offset in a damaged Zip64 record cannot wrap around) */
  if (entries > cd_size / 46) entries = cd_size / 46;          /* (an entry takes at least 46 bytes: a larger count in the file is a lie, and would ask for a huge list) */
  cd = (unsigned char *)malloc((size_t)cd_size + 4);
  if (!cd || !read_at(f, cd_off, cd, (DWORD)cd_size)) { free(cd); CloseHandle(f); return NULL; }
  CloseHandle(f);

  out = (unsigned *)malloc(sizeof(unsigned) * (size_t)(entries ? entries : 1));
  if (out)
  {
    size_t pos = 0;
    while (pos + 46 <= cd_size && n < (int)entries && rd32(cd + pos) == 0x02014b50u)
    {
      unsigned crc = rd32(cd + pos + 16);
      size_t adv = 46 + (size_t)(cd[pos + 28] | (cd[pos + 29] << 8)) + (size_t)(cd[pos + 30] | (cd[pos + 31] << 8)) + (size_t)(cd[pos + 32] | (cd[pos + 33] << 8));

      if (crc) out[n++] = crc;           /* (folders and empty files have none) */
      pos += adv;
    }
    qsort(out, (size_t)n, sizeof(unsigned), crc_cmp);
  }
  free(cd);
  *count = n;
  return out;
}

static const zcache *zip_crcs(const char *path)
{
  unsigned h = hash_path(path) % ZHASH;
  zcache *z;

  for (z = zhash[h]; z; z = z->next)
    if (!lstrcmpiA(z->path, path)) return z;
  z = (zcache *)calloc(1, sizeof(zcache));
  if (!z) return NULL;
  lstrcpynA(z->path, path, sizeof(z->path));
  z->crc = zip_read(path, &z->n);           /* (a missing or unreadable zip is kept as an empty list) */
  z->next = zhash[h];
  zhash[h] = z;
  return z;
}


/* ---- the zips of the library's folders: a parent or BIOS set kept in another game folder ---- */

typedef struct { char name[48]; char *path; } zfile;
static zfile *zf;
static int zf_n, zf_cap, zf_built;

static void zf_free(void)
{
  int i;

  for (i = 0; i < zf_n; i++) free(zf[i].path);
  free(zf);
  zf = NULL;
  zf_n = zf_cap = zf_built = 0;
}

static int zf_cmp(const void *a, const void *b) { return strcmp(((const zfile *)a)->name, ((const zfile *)b)->name); }

static void zf_add_dir(const char *dir)
{
  char pat[GUI_PATH_LEN];
  WIN32_FIND_DATAA fd;
  HANDLE h;
  size_t dl = strlen(dir);

  if (!dl || dl + 8 >= sizeof(pat)) return;
  FBN_SNPRINTF(pat, "%s%s*.zip", dir, dir[dl - 1] == '\\' ? "" : "\\");
  h = FindFirstFileA(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do
  {
    size_t nl = strlen(fd.cFileName);
    zfile *z;
    char full[GUI_PATH_LEN];
    int i;

    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || nl < 5 || nl - 4 >= sizeof(zf[0].name)) continue;
    if (zf_n == zf_cap)
    {
      zfile *nz = (zfile *)realloc(zf, sizeof(zfile) * (size_t)(zf_cap ? zf_cap * 2 : 1024));

      if (!nz) break;
      zf = nz;
      zf_cap = zf_cap ? zf_cap * 2 : 1024;
    }
    z = &zf[zf_n];
    for (i = 0; (size_t)i < nl - 4; i++) z->name[i] = (char)((fd.cFileName[i] >= 'A' && fd.cFileName[i] <= 'Z') ? fd.cFileName[i] + 32 : fd.cFileName[i]);
    z->name[nl - 4] = '\0';
    FBN_SNPRINTF(full, "%s%s%s", dir, dir[dl - 1] == '\\' ? "" : "\\", fd.cFileName);
    z->path = _strdup(full);
    if (z->path) zf_n++;
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

static void zf_build(void)
{
  char root[GUI_PATH_LEN];
  int r;

  zf_built = 1;
  for (r = -1; r < gui.rom_extra_n; r++)
  {
    const char *d = r < 0 ? gui.rom_dir : gui.rom_extra[r];
    char pat[GUI_PATH_LEN];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    if (!d[0]) continue;
    lstrcpynA(root, d, sizeof(root));
    zf_add_dir(root);
    FBN_SNPRINTF(pat, "%s\\*", root);                                   /* (and the folders directly inside it) */
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
      do
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.' && strlen(root) + strlen(fd.cFileName) + 2 < sizeof(pat))
        {
          char sub[GUI_PATH_LEN];

          FBN_SNPRINTF(sub, "%s\\%s", root, fd.cFileName);
          zf_add_dir(sub);
        }
      while (FindNextFileA(h, &fd));
      FindClose(h);
    }
  }
  if (zf_n > 1) qsort(zf, (size_t)zf_n, sizeof(zfile), zf_cmp);
}

/* The path of the zip of a set in one of the library's folders (or the folders directly inside them), NULL when there is none. */
static const char *zf_find(const char *name)
{
  zfile key, *f;

  if (!zf_built) zf_build();
  if (!zf_n || strlen(name) >= sizeof(key.name)) return NULL;
  lstrcpynA(key.name, name, sizeof(key.name));
  f = (zfile *)bsearch(&key, zf, (size_t)zf_n, sizeof(zfile), zf_cmp);
  return f ? f->path : NULL;
}

/* ---- the check ---- */

#define MAX_ZIPS 12

static void add_zip(const zcache **list, int *n, const zcache *z)
{
  int i;

  if (!z || !z->crc) return;
  for (i = 0; i < *n; i++) if (list[i] == z) return;
  if (*n < MAX_ZIPS) list[(*n)++] = z;
}

/* Adds the zips of a set name (in the folder of the set, or in the System folder) and, one level at a time, those of its parent and BIOS sets. */
static void add_chain(const zcache **list, int *n, const char *dir, const char *name, int depth)
{
  const set_row *r = row_find(name);
  char file[GUI_PATH_LEN];
  const zcache *z;

  if (depth > 4 || !r) return;
  if (strlen(dir) + strlen(name) + 5 < sizeof(file))
  {
    FBN_SNPRINTF(file, "%s%s.zip", dir, name);
    add_zip(list, n, zip_crcs(file));
  }
  if (depth > 0)                          /* (BIOS sets may be in the System folder) */
  {
    const char *bios = osd_path("System");

    if (strlen(bios) + strlen(name) + 6 < sizeof(file))
    {
      FBN_SNPRINTF(file, "%s\\%s.zip", bios, name);
      z = zip_crcs(file);
      add_zip(list, n, z);
    }
  }
  if (depth > 0)                          /* (a parent or BIOS set kept in another game folder) */
  {
    const char *other = zf_find(name);

    if (other) add_zip(list, n, zip_crcs(other));
  }
  if (r->cloneof[0]) add_chain(list, n, dir, r->cloneof, depth + 1);
  if (r->romof[0] && lstrcmpA(r->romof, r->cloneof)) add_chain(list, n, dir, r->romof, depth + 1);
}

int setcheck_zip(const char *path, int *missing)
{
  char dir[GUI_PATH_LEN], name[64];
  const char *slash = strrchr(path, '\\'), *dot, *base;
  const set_row *r;
  const zcache *list[MAX_ZIPS];
  int n = 0, i, k, miss = 0, len;

  if (missing) *missing = 0;
  base = slash ? slash + 1 : path;
  dot = strrchr(base, '.');
  if (!dot || lstrcmpiA(dot, ".zip")) return -1;
  len = (int)(dot - base);
  if (len < 1 || len >= (int)sizeof(name)) return -1;
  for (i = 0; i < len; i++) name[i] = (char)((base[i] >= 'A' && base[i] <= 'Z') ? base[i] + 32 : base[i]);
  name[len] = '\0';
  r = row_find(name);
  if (!r) return -1;

  lstrcpynA(dir, path, sizeof(dir));
  if (slash) dir[slash - path + 1] = '\0'; else dir[0] = '\0';

  add_zip(list, &n, zip_crcs(path));
  if (n == 0) return -1;                      /* (not a readable zip) */
  add_chain(list, &n, dir, name, 0);

  for (i = 0; i < r->n; i++)
  {
    unsigned want = rd32(r->crc + (size_t)i * 4);
    int ok = 0;

    for (k = 0; k < n && !ok; k++)
      if (bsearch(&want, list[k]->crc, (size_t)list[k]->n, sizeof(unsigned), crc_cmp)) ok = 1;
    if (!ok) miss++;
  }
  if (missing) *missing = miss;
  return miss == 0 ? 1 : 0;
}

/* The audit of one set as text: its state, the name and CRC-32 of every missing file, and the parent and BIOS sets it needs that were not found. */
void setcheck_audit(const char *path, char *out, int out_len)
{
  char dir[GUI_PATH_LEN], name[64], line[200];
  const char *slash = strrchr(path, '\\'), *dot, *base;
  const set_row *r;
  const zcache *list[MAX_ZIPS];
  int n = 0, i, k, len, miss = 0, shown = 0;

  out[0] = '\0';
  base = slash ? slash + 1 : path;
  dot = strrchr(base, '.');
  if (!dot || lstrcmpiA(dot, ".zip")) { lstrcpynA(out, "Not a zip file: it is not checked.", out_len); return; }
  len = (int)(dot - base);
  if (len < 1 || len >= (int)sizeof(name)) { lstrcpynA(out, "Not checked.", out_len); return; }
  for (i = 0; i < len; i++) name[i] = (char)((base[i] >= 'A' && base[i] <= 'Z') ? base[i] + 32 : base[i]);
  name[len] = '\0';
  r = row_find(name);
  if (!r) { lstrcpynA(out, "This set is not in FinalBurn Neo's arcade list, so it cannot be checked.", out_len); return; }
  lstrcpynA(dir, path, sizeof(dir));
  if (slash) dir[slash - path + 1] = '\0'; else dir[0] = '\0';
  add_zip(list, &n, zip_crcs(path));
  if (n == 0) { lstrcpynA(out, "The zip cannot be read (damaged, or not a zip).", out_len); return; }
  add_chain(list, &n, dir, name, 0);

  /* the parent and BIOS sets the set needs, and whether their zips are there */
  {
    const char *need[8];
    int nn = 0, d;
    const set_row *c = r;

    for (d = 0; d < 4 && c; d++)
    {
      const char *a1 = c->cloneof[0] ? c->cloneof : NULL, *a2 = c->romof[0] && lstrcmpA(c->romof, c->cloneof) ? c->romof : NULL;
      int w;

      for (w = 0; w < 2; w++)
      {
        const char *x = w ? a2 : a1;
        int dup = 0;

        for (k = 0; k < nn; k++) if (!lstrcmpA(need[k], x ? x : "")) dup = 1;
        if (x && !dup && nn < 8) need[nn++] = x;
      }
      c = a1 ? row_find(a1) : (a2 ? row_find(a2) : NULL);
    }
    for (k = 0; k < nn; k++)
    {
      char f1[GUI_PATH_LEN], f2[GUI_PATH_LEN];

      FBN_SNPRINTF(f1, "%s%s.zip", dir, need[k]);
      FBN_SNPRINTF(f2, "%s\\%s.zip", osd_path("System"), need[k]);
      if (GetFileAttributesA(f1) == INVALID_FILE_ATTRIBUTES && GetFileAttributesA(f2) == INVALID_FILE_ATTRIBUTES && !zf_find(need[k]))
      {
        wsprintfA(line, "Needs %s.zip (parent or BIOS set): not found beside this set, in the System folder or in your other game folders.\r\n", need[k]);
        if ((int)strlen(out) + (int)strlen(line) < out_len) lstrcatA(out, line);
      }
    }
  }
  {
    static char crcs[3000];

    const char *fn = r->fnames;

    crcs[0] = '\0';
    for (i = 0; i < r->n; i++, fn += strlen(fn) + 1)
    {
      unsigned want = rd32(r->crc + (size_t)i * 4);
      int ok = 0;

      for (k = 0; k < n && !ok; k++)
        if (bsearch(&want, list[k]->crc, (size_t)list[k]->n, sizeof(unsigned), crc_cmp)) ok = 1;
      if (!ok)
      {
        miss++;
        if (shown < 40)
        {
          wsprintfA(line, "Missing: %s  (CRC-32 %08X)\r\n", fn, want);
          if ((int)strlen(crcs) + (int)strlen(line) < (int)sizeof(crcs)) { FBN_CAT(crcs, line); shown++; }
        }
      }
    }
    if (!miss) wsprintfA(line, "Complete: all %d files of the set are there.", r->n);
    else wsprintfA(line, "%d of %d files are missing (looked for by checksum in this zip and in the zips of the parent and BIOS sets).\r\n", miss, r->n);
    if ((int)strlen(out) + (int)strlen(line) < out_len) lstrcatA(out, line);
    if ((int)strlen(out) + (int)strlen(crcs) < out_len) lstrcatA(out, crcs);
    if (miss > shown) { wsprintfA(line, "... and %d more\r\n", miss - shown); if ((int)strlen(out) + (int)strlen(line) < out_len) lstrcatA(out, line); }
  }
}

/* Before a game starts: the core looks for the parent and BIOS sets of a clone beside it, in the System folder and in System\fbneo. A parent kept in another game
   folder is made known to it by a link (a copy when the disk cannot link) in System\fbneo. Nothing is touched when the set is found where the core looks. */
void setcheck_link_dependencies(const char *path)
{
  char name[64], dir[GUI_PATH_LEN], dest[GUI_PATH_LEN], f1[GUI_PATH_LEN], f2[GUI_PATH_LEN];
  const char *slash = strrchr(path, '\\'), *dot, *base;
  const set_row *r, *c;
  const char *need[8];
  int nn = 0, d, k, len, i;

  base = slash ? slash + 1 : path;
  dot = strrchr(base, '.');
  if (!dot || lstrcmpiA(dot, ".zip")) return;
  len = (int)(dot - base);
  if (len < 1 || len >= (int)sizeof(name)) return;
  for (i = 0; i < len; i++) name[i] = (char)((base[i] >= 'A' && base[i] <= 'Z') ? base[i] + 32 : base[i]);
  name[len] = '\0';
  r = row_find(name);
  if (!r) return;
  lstrcpynA(dir, path, sizeof(dir));
  if (slash) dir[slash - path + 1] = '\0'; else dir[0] = '\0';

  for (c = r, d = 0; d < 4 && c; d++)
  {
    const char *a1 = c->cloneof[0] ? c->cloneof : NULL, *a2 = c->romof[0] && lstrcmpA(c->romof, c->cloneof) ? c->romof : NULL;
    int w;

    for (w = 0; w < 2; w++)
    {
      const char *x = w ? a2 : a1;
      int dup = 0;

      for (k = 0; x && k < nn; k++) if (!lstrcmpA(need[k], x)) dup = 1;
      if (x && !dup && nn < 8) need[nn++] = x;
    }
    c = a1 ? row_find(a1) : (a2 ? row_find(a2) : NULL);
  }
  for (k = 0; k < nn; k++)
  {
    const char *src;

    FBN_SNPRINTF(f1, "%s%s.zip", dir, need[k]);
    FBN_SNPRINTF(f2, "%s\\%s.zip", osd_path("System"), need[k]);
    FBN_SNPRINTF(dest, "%s\\fbneo\\%s.zip", osd_path("System"), need[k]);
    if (GetFileAttributesA(f1) != INVALID_FILE_ATTRIBUTES || GetFileAttributesA(f2) != INVALID_FILE_ATTRIBUTES || GetFileAttributesA(dest) != INVALID_FILE_ATTRIBUTES) continue;
    src = zf_find(need[k]);
    if (!src) continue;
    FBN_SNPRINTF(f1, "%s\\fbneo", osd_path("System"));
    gui_make_dirs(f1);
    if (CreateHardLinkA(dest, src, NULL)) gui_log("Parent set %s.zip is in another game folder (%s): linked for FinalBurn Neo in System\\fbneo", need[k], src);
    else
    {
      WIN32_FILE_ATTRIBUTE_DATA a;

      if (GetFileAttributesExA(src, GetFileExInfoStandard, &a) && a.nFileSizeHigh == 0 && a.nFileSizeLow <= 1024u * 1024 * 1024 && CopyFileA(src, dest, TRUE))
        gui_log("Parent set %s.zip is in another game folder (%s): copied for FinalBurn Neo to System\\fbneo", need[k], src);
      else gui_log("Parent set %s.zip is in another game folder (%s): it could not be linked or copied (put it beside the clone)", need[k], src);
    }
  }
}
