/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *
 *  rewind.c -- holding Backspace steps back through recent gameplay,
 *  picture and sound both playing in reverse.
 *
 *  HISTORY OF THIS FILE'S APPROACH
 *  --------------------------------
 *  The first version stored only a save-state per slot, restoring the
 *  picture by state_load()-ing it and running one "corrective" forward
 *  frame to regenerate the framebuffer. That proved unreliable (confirmed
 *  directly with a hand-built test ROM: the video state was verifiably
 *  correct right after state_load(), yet the corrective frame's own
 *  rendered output stayed black regardless) and the root cause was never
 *  conclusively found, so it was replaced with storing the actual
 *  rendered frame (and its audio) directly per slot -- nothing needed
 *  regenerating, correctly or otherwise.
 *
 *  That fixed correctness but was expensive: a save-state (~1 MB) plus a
 *  full framebuffer (~810 KB) plus audio, uncompressed, per slot, capped
 *  history at a few hundred frames before memory became unreasonable.
 *
 *  This version keeps the same direct-restore approach -- still no
 *  corrective forward frame, still no risk of reviving that bug -- but
 *  compresses what's actually stored. The core's own state and a
 *  rendered frame both change very little from one frame to the next
 *  (most of a save-state is ROM-mirror/unused-region padding that never
 *  changes at all; most of a picture is background that hasn't moved
 *  since last frame). RetroArch's rewind takes advantage of exactly this
 *  with a reverse delta: a run-length style patch that records only the
 *  words that actually changed between two snapshots, recorded backward
 *  so applying it to the newer one reconstructs the older one. The
 *  algorithm here (find_change/find_same/raw_compress/raw_decompress and
 *  the ring buffer around them) is a close port of RetroArch's
 *  state_manager.c, which is GPL-licensed the same as this project.
 *
 *  The state, the frame, the viewport, and the audio for a given instant
 *  are concatenated into one combined blob and compressed as a single
 *  unit -- simpler than juggling separate compression contexts for each,
 *  and it keeps all four permanently in sync: they're evicted from the
 *  ring together, as one record, never independently.
 ****************************************************************************/

#include <windows.h>
#include <string.h>
#include <stdint.h>

#include "shared.h"
#include "gui.h"
#include "netplay.h"
#include "fbcore.h"

/* ==========================================================================
 * Combined per-frame blob layout
 * ========================================================================== */

#define REWIND_PIXEL_SIZE   (FRAME_MAX_W * FRAME_MAX_H * FRAME_BPP)

/* One video frame's worth of audio is roughly 735 stereo pairs at
   44100Hz/60fps (NTSC) or 882 at 50fps (PAL) -- 1024 covers either with
   margin. audio_update() is trusted to never hand back more than this in
   a single frame; captured audio beyond it is simply not stored rather
   than overflowing anything. */
#define REWIND_AUDIO_FRAMES 1024

/* Mirrors t_bitmap's anonymous viewport struct field-for-field. Needed
   because get_source_size() reads these to know the source dimensions
   to scale from, and they're not part of what state_save()/state_load()
   restores -- interlaced/im2_flag/odd_frame, the other fields that used
   to need this same treatment, are recomputed from reg[12] instead
   (reg[12] *is* part of the state), which is one less thing to carry
   in the blob. */
typedef struct { int x, y, w, h, ow, oh, changed; } saved_viewport_t;

#define BLOB_STATE_OFF     (0)
#define BLOB_PIXEL_OFF     (BLOB_STATE_OFF + rw_state_cap)
#define BLOB_VIEWPORT_OFF  (BLOB_PIXEL_OFF + REWIND_PIXEL_SIZE)
#define BLOB_AUDCOUNT_OFF  (BLOB_VIEWPORT_OFF + sizeof(saved_viewport_t))
#define BLOB_AUDIO_OFF     (BLOB_AUDCOUNT_OFF + sizeof(int))
#define BLOB_STATELEN_OFF  (BLOB_AUDIO_OFF + REWIND_AUDIO_FRAMES * 2 * sizeof(int16))     /* how long the core's state is */
#define BLOB_SIZE          (BLOB_STATELEN_OFF + sizeof(int))

/* Total ring capacity -- the actual number of frames this holds depends
   entirely on how well a given game's state+picture compress from frame
   to frame, since records are variable-length, but this is sized to be
   comfortably in the same range as RetroArch achieves for comparable
   systems (tens of MB per minute of history, not hundreds). Two working
   blocks of BLOB_SIZE each (a few MB total) come on top of this for the
   compressor's own use. */
#define REWIND_RING_DEFAULT  (256u * 1024u * 1024u)
static size_t ring_capacity = REWIND_RING_DEFAULT;   /* the History Size setting changes it */

/* Tail padding past each working block's logical end, in bytes. The
   scalar compare loops below read a full size_t/uint32_t at a time and
   don't stop until they hit a byte that differs, so the last word of a
   real comparison can start right at the logical end and still read a
   few bytes past it -- this pad, plus the sentinel word written just
   past the logical end (below), guarantees that read lands in memory
   this file actually owns and is guaranteed to eventually differ. */
#define BLOCK_SCAN_PAD 16

/* ==========================================================================
 * Delta compression -- ported from RetroArch's state_manager.c (GPL,
 * same license as this project). Scalar-only here (no SSE2/AVX2 scan
 * variants): a straight word-at-a-time compare over blobs this size, at
 * 60 times a second, is cheap enough on any x86 this port targets, and
 * skipping the SIMD paths keeps the port simple and avoids adding a CPU-
 * feature-detection dependency for what's a modest speed gain here.
 * ========================================================================== */

static size_t find_change(const uint16_t *a, const uint16_t *b)
{
  const uint16_t *a_org = a;
  const size_t *a_big = (const size_t *)a;
  const size_t *b_big = (const size_t *)b;

  while (*a_big == *b_big)
  {
    a_big++;
    b_big++;
  }
  a = (const uint16_t *)a_big;
  b = (const uint16_t *)b_big;

  while (*a == *b)
  {
    a++;
    b++;
  }
  return a - a_org;
}

static size_t find_same(const uint16_t *a, const uint16_t *b)
{
  const uint16_t *a_org = a;
  const uint32_t *a_big = (const uint32_t *)a;
  const uint32_t *b_big = (const uint32_t *)b;

  while (*a_big != *b_big)
  {
    a_big++;
    b_big++;
  }
  a = (const uint16_t *)a_big;
  b = (const uint16_t *)b_big;

  if (a != a_org && a[-1] == b[-1])
  {
    a--;
    b--;
  }
  return a - a_org;
}

/* Maximum possible compressed size of a blob of 'uncomp' bytes -- very
   likely to compress to far less, but the working patch buffer has to
   be sized for the worst case (a blob that's entirely different from
   the one it's being compared against). */
static size_t raw_maxsize(size_t uncomp)
{
  const size_t maxcblkcover = 65535u * sizeof(uint16_t);
  size_t uncomp16 = (uncomp + sizeof(uint16_t) - 1) & ~(size_t)(sizeof(uint16_t) - 1);
  size_t maxcblks = (uncomp + maxcblkcover - 1) / maxcblkcover;

  return uncomp16 + maxcblks * sizeof(uint16_t) * 2 + sizeof(uint16_t) * 3;
}

/* A reverse delta. Takes two blobs, 'src' the older and 'dst' the newer,
   and writes a patch that, applied to a copy of 'dst', restores 'src':
   the patch stores the old words of every run that differs, so a
   rewind step applies it to the current blob to get the previous one.
   Returns the number of bytes actually written to 'patch', which must
   be at least raw_maxsize(len). */
static size_t raw_compress(const void *src, const void *dst, size_t len, void *patch)
{
  const uint16_t *old16 = (const uint16_t *)src;
  const uint16_t *new16 = (const uint16_t *)dst;
  uint16_t *out = (uint16_t *)patch;
  size_t num16s = (len + sizeof(uint16_t) - 1) / sizeof(uint16_t);

  while (num16s)
  {
    size_t i, changed;
    size_t skip = find_change(old16, new16);

    if (skip >= num16s) break;

    old16 += skip;
    new16 += skip;
    num16s -= skip;

    if (skip > 65535u)
    {
      if (skip > 0xffffffffu) skip = 0xffffffffu;
      *out++ = 0;
      *out++ = (uint16_t)skip;
      *out++ = (uint16_t)(skip >> 16);
      continue;
    }

    changed = find_same(old16, new16);
    if (changed > 65535u) changed = 65535u;
    /* find_same() can run on into the padding after the blob when the very
       last words differ; never count more than is really left. */
    if (changed > num16s) changed = num16s;

    *out++ = (uint16_t)changed;
    *out++ = (uint16_t)skip;

    for (i = 0; i < changed; i++)
      out[i] = old16[i];

    old16 += changed;
    new16 += changed;
    num16s -= changed;
    out += changed;
  }

  out[0] = 0;
  out[1] = 0;
  out[2] = 0;

  return (uint8 *)(out + 3) - (uint8 *)patch;
}

/* Applies a patch from raw_compress() to 'data' (the 'dst' from that
   call), yielding 'src' from that call, in place. Two passes: the first
   walks every record checking it stays inside both the patch and the
   block; the second actually writes. A patch that fails the first pass
   changes nothing and returns false, rather than writing a corrupted
   ring past where it's supposed to stop. */
static int raw_decompress(const void *patch, size_t patch_len, void *data, size_t len)
{
  const uint16_t *patch16 = (const uint16_t *)patch;
  const uint16_t *p = patch16;
  size_t patch_words = patch_len / sizeof(uint16_t);
  size_t words = len / sizeof(uint16_t);
  size_t at = 0;
  uint16_t *out = (uint16_t *)data;

  for (;;)
  {
    uint16_t numchanged;
    if ((size_t)(p - patch16) >= patch_words) return 0;
    numchanged = *p++;
    if (numchanged)
    {
      uint16_t skip;
      if ((size_t)(p - patch16) + 1 + numchanged > patch_words) return 0;
      skip = *p++;
      if (skip > words - at) return 0;
      at += skip;
      if (numchanged > words - at) return 0;
      at += numchanged;
      p += numchanged;
    }
    else
    {
      uint32_t numunchanged;
      if ((size_t)(p - patch16) + 2 > patch_words) return 0;
      numunchanged = p[0] | ((uint32_t)p[1] << 16);
      if (!numunchanged) break;
      p += 2;
      if (numunchanged > words - at) return 0;
      at += numunchanged;
    }
  }

  for (p = patch16;;)
  {
    uint16_t numchanged = *p++;

    if (numchanged)
    {
      uint16_t i;
      out += *p++;
      for (i = 0; i < numchanged; i++) out[i] = p[i];
      p += numchanged;
      out += numchanged;
    }
    else
    {
      uint32_t numunchanged = p[0] | ((uint32_t)p[1] << 16);
      if (!numunchanged) break;
      p += 2;
      out += numunchanged;
    }
  }
  return 1;
}

/* ==========================================================================
 * Ring buffer around the compressor -- also a close port of
 * state_manager.c's approach: a byte ring holding variable-length
 * compressed records, oldest evicted first when a new one won't fit.
 * One ring_t is one such history; the game's own history is one of them
 * (the blobs of a state, a picture and the sound of each frame), and a
 * game whose state is very large (Atomiswave, 37 MB) has two: one with
 * the picture and the sound of every frame, one with a state every few
 * frames (see the part about it below).
 * ========================================================================== */

typedef struct
{
  uint8 *data;           /* capacity bytes */
  uint8 *head;           /* next record gets written here */
  uint8 *tail;           /* oldest record still held starts here */
  size_t capacity;
  size_t blob_size;      /* the full blob this history holds */
  size_t maxcomp;        /* raw_maxsize(blob_size) + 2*sizeof(size_t) */
  unsigned entries;
  uint8 *block_alloc;    /* single allocation backing both blocks below */
  uint8 *thisblock;      /* the newest full blob pushed/popped so far */
  uint8 *nextblock;      /* scratch: the blob being built for the next push */
  int    thisblock_valid;
} ring_t;

static ring_t R;         /* the game's own history */

static int    ring_ok;

static int    suppress_next_capture;

#define REWIND_AUDIO_MAX 4096          /* the most sound frames of one run of a core that is stored for a step (Flycast hands over 2048 or more at a time) */
static int16  reversed_audio[REWIND_AUDIO_MAX * 2];
static int    reversed_audio_frames;

static void write_size_t(void *ptr, size_t val) { memcpy(ptr, &val, sizeof(val)); }
static size_t read_size_t(const void *ptr)
{
  size_t v;
  memcpy(&v, ptr, sizeof(v));
  return v;
}

static int ring_make(ring_t *r, size_t capacity, size_t blob_size)
{
  size_t single_block;

  memset(r, 0, sizeof(*r));
  r->capacity = capacity;
  r->blob_size = blob_size;
  r->maxcomp = raw_maxsize(blob_size) + sizeof(size_t) * 2;

  /* ring_push_do()'s eviction loop assumes capacity can always
     eventually hold at least one full record once enough is evicted --
     true with room to spare at any realistic capacity, but checked
     explicitly rather than left as an unstated assumption a future
     change to the blob size or the capacity could silently break
     into an infinite loop. */
  if (r->capacity < r->maxcomp * 4) return 0;

  r->data = (uint8 *)malloc(r->capacity);
  if (!r->data) return 0;

  /* Each block: the blob size rounded to uint16_t alignment, a sentinel
     uint16_t just past that (compare loops terminate here if nothing
     real ever differs first -- thisblock's sentinel is 0, nextblock's
     is 1, so they can never compare equal to each other), then scan
     pad so the scalar readahead never leaves memory this file owns. */
  single_block = ((r->blob_size + 1) & ~(size_t)1) + sizeof(uint16_t) + BLOCK_SCAN_PAD;
  r->block_alloc = (uint8 *)calloc(single_block * 2, 1);
  if (!r->block_alloc)
  {
    free(r->data);
    r->data = NULL;
    return 0;
  }

  r->thisblock = r->block_alloc;
  r->nextblock = r->block_alloc + single_block;
  *(uint16_t *)(r->thisblock + (single_block - BLOCK_SCAN_PAD - sizeof(uint16_t))) = 0;
  *(uint16_t *)(r->nextblock + (single_block - BLOCK_SCAN_PAD - sizeof(uint16_t))) = 1;

  r->head = r->data + sizeof(size_t);
  r->tail = r->data + sizeof(size_t);
  r->entries = 0;
  r->thisblock_valid = 0;
  return 1;
}

static void ring_release(ring_t *r)
{
  free(r->data);        r->data = NULL;
  free(r->block_alloc); r->block_alloc = NULL;
  r->thisblock = r->nextblock = NULL;
  r->head = r->tail = NULL;
  r->entries = 0;
  r->thisblock_valid = 0;
}

static void ring_empty(ring_t *r)
{
  r->head = r->data + sizeof(size_t);
  r->tail = r->data + sizeof(size_t);
  r->entries = 0;
  r->thisblock_valid = 0;
}

/* Returns the oldest still-held blob, decompressing it into thisblock in
   place. Mirrors state_manager_pop(): the very first pop after a push
   just hands back the full blob that push already had on hand (no
   decompression needed yet), same as RetroArch's thisblock_valid path. */
static int ring_pop(ring_t *r, uint8 **out)
{
  size_t start;
  const uint8 *compressed;

  *out = r->thisblock;

  if (r->thisblock_valid)
  {
    r->thisblock_valid = 0;
    r->entries--;
    return 1;
  }

  if (r->head == r->tail) return 0;

  start = read_size_t(r->head - sizeof(size_t));
  if (start + sizeof(size_t) > r->capacity) return 0;
  compressed = r->data + start + sizeof(size_t);

  if (!raw_decompress(compressed,
        (size_t)(r->head - sizeof(size_t) - compressed), r->thisblock, r->blob_size))
    return 0;

  r->head = r->data + start;
  r->entries--;
  return 1;
}

/* Returns the scratch buffer the caller should build the next blob into. */
static uint8 *ring_push_where(ring_t *r)
{
  if (!r->thisblock_valid)
  {
    uint8 *ignored;
    if (ring_pop(r, &ignored))
    {
      r->thisblock_valid = 1;
      r->entries++;
    }
  }
  return r->nextblock;
}

/* Commits the blob ring_push_where()'s caller just built into nextblock:
   compresses it against thisblock (the previous full blob) and appends
   the patch to the ring, evicting the oldest record(s) if needed to fit,
   then swaps thisblock/nextblock so the just-pushed blob becomes the
   reference point for the next push. */
static void ring_push_do(ring_t *r)
{
  uint8 *swap;

  if (r->thisblock_valid)
  {
    uint8 *compressed;
    size_t headpos, tailpos, remaining;

    for (;;)
    {
      headpos = r->head - r->data;
      tailpos = r->tail - r->data;
      remaining = (tailpos + r->capacity - sizeof(size_t) - headpos - 1)
                  % r->capacity + 1;

      if (remaining > r->maxcomp) break;

      r->tail = r->data + read_size_t(r->tail);
      r->entries--;
    }

    compressed = r->head + sizeof(size_t);
    compressed += raw_compress(r->thisblock, r->nextblock, r->blob_size, compressed);

    if ((size_t)(compressed - r->data) + r->maxcomp > r->capacity)
    {
      compressed = r->data;
      if (r->tail == r->data + sizeof(size_t))
      {
        r->tail = r->data + read_size_t(r->tail);
        r->entries--;
      }
    }

    write_size_t(compressed, r->head - r->data);
    compressed += sizeof(size_t);
    write_size_t(r->head, compressed - r->data);
    r->head = compressed;
  }
  else
    r->thisblock_valid = 1;

  swap = r->thisblock;
  r->thisblock = r->nextblock;
  r->nextblock = swap;

  r->entries++;
}

/* The room for the state in each block: FinalBurn Neo's state differs from board to board, so it is asked of the core. */
static size_t rw_state_cap = 0x400000;

static size_t rw_wanted_cap(void)
{
  size_t n = fb_state_max();
  return n ? n : (size_t)0x400000;
}

static int ring_init(void)
{
  rw_state_cap = rw_wanted_cap();
  return ring_make(&R, ring_capacity, BLOB_SIZE);
}

/* ==========================================================================
 * A game with a very large state (the Atomiswave sets, run by Flycast: 37 MB)
 *
 * A copy of such a state at every frame costs more than a frame takes, so
 * the history is in two parts:
 *   - RF, for every run of the core: the picture and the sound (and the
 *     number of the run). They are small, and they are what the rewind
 *     shows and plays backwards, run after run.
 *   - RK, every FLY_KEY_EVERY runs: the core's state.
 * While the rewind key is held only RF is used: the pictures go back one
 * after the other and the sound plays backwards, and the game itself is not
 * touched. When the key is let go (the next frame about to run) the newest
 * state that is not later than the picture on show is loaded, and the core
 * runs on from there to the run that was shown (a few runs, with the pad as
 * it is now), so the game goes on from what the player saw.
 * ========================================================================== */

#define FLY_KEY_EVERY   8                 /* a state every 8 runs of the core (about every quarter of a second) */
#define KF_MAX          8192

#define FB_FN_OFF        (0)
#define FB_VP_OFF        (FB_FN_OFF + sizeof(unsigned))
#define FB_AUDCOUNT_OFF  (FB_VP_OFF + sizeof(saved_viewport_t))
#define FB_PIXEL_OFF     (FB_AUDCOUNT_OFF + sizeof(int))
#define FB_AUDIO_OFF     (FB_PIXEL_OFF + REWIND_PIXEL_SIZE)
#define FB_SIZE          (FB_AUDIO_OFF + REWIND_AUDIO_MAX * 2 * sizeof(int16))

#define KS_FN_OFF        (0)
#define KS_LEN_OFF       (KS_FN_OFF + sizeof(unsigned))
#define KS_STATE_OFF     (KS_LEN_OFF + sizeof(int))

static ring_t   RF, RK;
static int      fly_mode;                 /* the history in use is the two-part one */
static unsigned fly_fn;                   /* the number of the newest run of the core that was captured */
static unsigned fly_cur;                  /* the run whose picture is on show while rewinding */
static int      fly_pending;              /* rewound: the game has not been put back to the picture on show yet */
static unsigned kf_fn[KF_MAX];            /* the run each state of RK is from, oldest first */
static int      kf_n;
static int      fly_last_audio;           /* the sound frames of the last run (how long a run is) */
static int16    fly_scratch[REWIND_AUDIO_MAX * 2];
static int      rw_internal;              /* the rewind itself is loading a state */

static int fly_init(void)
{
  size_t cap = rw_wanted_cap(), kb, krcap, frcap;

  rw_state_cap = cap;
  kb = KS_STATE_OFF + cap;
  krcap = ring_capacity;
  if (krcap < (raw_maxsize(kb) + 64) * 5) krcap = (raw_maxsize(kb) + 64) * 5;
  frcap = ring_capacity / 2;
  if (frcap < 48u * 1024u * 1024u) frcap = 48u * 1024u * 1024u;
  if (!ring_make(&RK, krcap, kb)) return 0;
  if (!ring_make(&RF, frcap, FB_SIZE)) { ring_release(&RK); return 0; }
  fly_fn = fly_cur = 0;
  fly_pending = 0;
  kf_n = 0;
  fly_last_audio = 0;
  return 1;
}

static void fly_release(void)
{
  ring_release(&RF);
  ring_release(&RK);
  fly_pending = 0;
  kf_n = 0;
}

static void fly_empty(void)
{
  ring_empty(&RF);
  ring_empty(&RK);
  fly_fn = fly_cur = 0;
  fly_pending = 0;
  kf_n = 0;
}

static void fly_capture(const int16 *audio_samples, int audio_frames)
{
  uint8 *b;
  int count = audio_frames;

  if (count > REWIND_AUDIO_MAX) count = REWIND_AUDIO_MAX;
  if (count < 0) count = 0;
  fly_last_audio = count;
  fly_fn++;

  b = ring_push_where(&RF);
  memcpy(b + FB_FN_OFF, &fly_fn, sizeof(unsigned));
  memcpy(b + FB_VP_OFF, &bitmap.viewport, sizeof(saved_viewport_t));
  memcpy(b + FB_AUDCOUNT_OFF, &count, sizeof(int));
  memcpy(b + FB_PIXEL_OFF, bitmap.data, REWIND_PIXEL_SIZE);
  if (count > 0 && audio_samples) memcpy(b + FB_AUDIO_OFF, audio_samples, (size_t)count * 2 * sizeof(int16));
  ring_push_do(&RF);

  if (fly_fn % FLY_KEY_EVERY == 0)
  {
    int n;

    b = ring_push_where(&RK);
    fb_state_quiet(1);
    n = fb_state_save(b + KS_STATE_OFF, rw_state_cap);
    fb_state_quiet(0);
    if (n > 0)
    {
      memcpy(b + KS_FN_OFF, &fly_fn, sizeof(unsigned));
      memcpy(b + KS_LEN_OFF, &n, sizeof(int));
      ring_push_do(&RK);
      if (kf_n < KF_MAX) kf_fn[kf_n++] = fly_fn;
      while (kf_n > (int)RK.entries && kf_n > 0)            /* (the oldest states were pushed out of the ring) */
      {
        memmove(kf_fn, kf_fn + 1, (size_t)(kf_n - 1) * sizeof(unsigned));
        kf_n--;
      }
    }
  }
}

static int fly_step(void)
{
  uint8 *b;
  unsigned cur, fn;
  int count, i;
  const int16 *src;

  cur = fly_pending ? fly_cur : fly_fn;
  if (kf_n <= 0 || cur < kf_fn[0] + 3) return 0;              /* (back as far as the oldest state: the game could not be put back further) */
  if (!ring_pop(&RF, &b)) return 0;
  memcpy(&fn, b + FB_FN_OFF, sizeof(unsigned));
  if (fn < kf_fn[0]) return 0;

  memcpy(&bitmap.viewport, b + FB_VP_OFF, sizeof(saved_viewport_t));
  memcpy(bitmap.data, b + FB_PIXEL_OFF, REWIND_PIXEL_SIZE);
  memcpy(&count, b + FB_AUDCOUNT_OFF, sizeof(int));
  if (count > REWIND_AUDIO_MAX) count = REWIND_AUDIO_MAX;
  if (count < 0) count = 0;
  src = (const int16 *)(b + FB_AUDIO_OFF);
  for (i = 0; i < count; i++)
  {
    reversed_audio[i * 2]     = src[(count - 1 - i) * 2];
    reversed_audio[i * 2 + 1] = src[(count - 1 - i) * 2 + 1];
  }
  reversed_audio_frames = count;
  waveout_flush();

  fly_cur = fn;
  fly_pending = 1;
  return 1;
}

/* The rewind key was let go and the next frame is about to run: the game is put back to the picture that was on show. */
static void fly_resume(void)
{
  uint8 *b = NULL;
  unsigned t = fly_cur, k0 = 0;
  int found = 0, n = 0;

  fly_pending = 0;
  while (kf_n > 0)
  {
    unsigned fn;

    if (!ring_pop(&RK, &b)) break;
    memcpy(&fn, b + KS_FN_OFF, sizeof(unsigned));
    if (fn <= t) { found = 1; k0 = fn; break; }
    kf_n--;
  }
  if (!found)
  {
    gui_log("Rewind: no saved state at or before run %u: the game goes on from where it was", t);
    fly_empty();
    return;
  }
  memcpy(&n, b + KS_LEN_OFF, sizeof(int));
  rw_internal = 1;
  fb_state_quiet(1);
  n = n > 0 && fb_state_load(b + KS_STATE_OFF, (size_t)n);
  fb_state_quiet(0);
  rw_internal = 0;
  if (!n)
  {
    gui_log("Rewind: the saved state at run %u was not accepted", k0);
    fly_empty();
    return;
  }
  /* The state used goes back into its history (it was taken out by the pop), then the core runs on to the run that was on show. */
  memcpy(RK.nextblock, RK.thisblock, RK.blob_size);
  ring_push_where(&RK);
  ring_push_do(&RK);
  for (; k0 < t; k0++) fb_run_frame(fly_scratch, REWIND_AUDIO_MAX);
  fly_fn = t;
}

/* ==========================================================================
 * Public API -- unchanged from the previous version, so main.c needs no
 * changes at all (but the two calls it makes for the two-part history).
 * ========================================================================== */

static int rw_enabled;            /* the player has Rewind on */

/* The history is only allocated while rewind is switched on: it is about
   200 MB and every frame costs a state save plus a delta pass. */
static void ring_free_all(void)
{
  ring_release(&R);
  fly_release();
  fly_mode = 0;
}

void rewind_init(void)
{
  ring_ok = 0;   /* main.c turns it on with rewind_enable() */
}

/* How much memory the history may use, in MB. While rewind is on the history is rebuilt (it starts empty).
   Returns 0 when that much memory is not available. */
int rewind_set_memory(int mb)
{
  int was_on = ring_ok;

  ring_capacity = (size_t)(mb > 0 ? mb : 256) * 1024u * 1024u;
  if (was_on)
  {
    ring_ok = 0;
    ring_free_all();
    fly_mode = fb_core_is_flycast();
    ring_ok = fly_mode ? fly_init() : ring_init();
    suppress_next_capture = 0;
    return ring_ok;
  }
  return 1;
}

void rewind_enable(int on)
{
  rw_enabled = on ? 1 : 0;
  if (on && !ring_ok)
  {
    fly_mode = fb_core_is_flycast();
    ring_ok = fly_mode ? fly_init() : ring_init();
    suppress_next_capture = 0;
  }
  else if (!on && ring_ok)
  {
    ring_ok = 0;
    ring_free_all();
  }
}

int rewind_ready(void)
{
  return ring_ok;
}

void rewind_reset(void)
{
  int want_fly = fb_core_is_flycast();

  if (!rw_enabled) return;
  if (ring_ok && (want_fly != fly_mode || (want_fly ? 0 : rw_wanted_cap() != rw_state_cap)))   /* another kind of history, or a game that needs another room for its state: made again */
  {
    ring_ok = 0;
    ring_free_all();
  }
  if (!ring_ok)
  {
    fly_mode = want_fly;
    ring_ok = fly_mode ? fly_init() : ring_init();
    if (!ring_ok) { fly_mode = 0; gui_notify("Rewind needs more memory for this game (Settings > Emulation > Rewind History Size)"); }
    suppress_next_capture = 0;
    return;
  }
  if (fly_mode) { fly_empty(); suppress_next_capture = 0; return; }

  ring_empty(&R);
  suppress_next_capture = 0;
}

/* How much history is left: entries are one per frame (for a game with the two-part history, one per run of the core: counted in frames). */
int rewind_status(void)
{
  if (fly_mode)
  {
    int per = (int)(fly_last_audio * fb_fps() / (double)(fb_sample_rate() > 0 ? fb_sample_rate() : 44100) + 0.5);

    return (int)RF.entries * (per < 1 ? 1 : per);
  }
  return (int)R.entries;
}

/* The seconds the step that was just made covers (a run of Flycast is two or three frames long): the rewind pace follows it. 0: one frame, as usual. */
double rewind_step_seconds(void)
{
  if (!fly_mode || reversed_audio_frames <= 0 || fb_sample_rate() <= 0) return 0.0;
  return (double)reversed_audio_frames / (double)fb_sample_rate();
}

/* Called before a frame runs: a game that was rewound is put back to the picture that was shown. */
void rewind_resume(void)
{
  if (ring_ok && fly_mode && fly_pending) fly_resume();
}

/* A state was loaded by something other than the rewind (a save slot, the resume point): what was on show is not what the game is at any more. */
void rewind_external_load(void)
{
  if (!rw_internal) fly_pending = 0;
}

/* Called once per emulated frame that actually ran forward, whether or not
   it was displayed -- capture cadence tracks game-time, not real time or
   frames-shown, so fast-forwarding through a stretch doesn't leave a gap.
   audio_samples/audio_frames are exactly what this frame's audio_update()
   call just produced, stereo-interleaved, audio_frames stereo pairs. */
void rewind_capture_tick(const int16 *audio_samples, int audio_frames)
{
  uint8 *blob;
  int count;

  if (!ring_ok || !emu_running) return;
  if (netplay_active()) return;      /* rewind is not available during netplay */

  if (fly_mode)
  {
    if (!fly_pending) fly_capture(audio_samples, audio_frames);
    return;
  }

  if (suppress_next_capture)
  {
    suppress_next_capture = 0;
    return;
  }

  blob = ring_push_where(&R);

  {
    int n;
    fb_state_quiet(1);
    n = fb_state_save(blob + BLOB_STATE_OFF, rw_state_cap);
    fb_state_quiet(0);
    memcpy(blob + BLOB_STATELEN_OFF, &n, sizeof(int));       /* the length of this one */
  }
  memcpy(blob + BLOB_PIXEL_OFF, bitmap.data, REWIND_PIXEL_SIZE);
  memcpy(blob + BLOB_VIEWPORT_OFF, &bitmap.viewport, sizeof(saved_viewport_t));

  count = audio_frames;
  if (count > REWIND_AUDIO_FRAMES) count = REWIND_AUDIO_FRAMES;
  if (count < 0) count = 0;
  memcpy(blob + BLOB_AUDCOUNT_OFF, &count, sizeof(int));
  if (count > 0 && audio_samples)
    memcpy(blob + BLOB_AUDIO_OFF, audio_samples, (size_t)count * 2 * sizeof(int16));

  ring_push_do(&R);
}

/* Pops and loads the most recent snapshot. Returns 0 with nothing changed
   once the buffer runs dry, so the caller can tell the person they've hit
   the end of what's kept rather than silently freezing on the same frame.
   On success, the restored picture is already in bitmap.data (the caller
   just needs to present it) and the reversed audio for this step is
   available via rewind_get_audio(). */
int rewind_step(void)
{
  uint8 *blob;
  int count, i;
  const int16 *src;

  if (!ring_ok) return 0;
  if (fly_mode) return fly_step();
  if (R.entries == 0) return 0;

  if (!ring_pop(&R, &blob)) return 0;

  {
    int ok, n;
    memcpy(&n, blob + BLOB_STATELEN_OFF, sizeof(int));
    fb_state_quiet(1);
    ok = n > 0 && fb_state_load(blob + BLOB_STATE_OFF, (size_t)n);
    fb_state_quiet(0);
    if (!ok) return 0;
  }

  memcpy(&bitmap.viewport, blob + BLOB_VIEWPORT_OFF, sizeof(saved_viewport_t));

  /* Directly restores the picture that was actually on screen at this
     instant -- see the file header for why this is still a direct copy
     rather than a corrective forward frame. */
  memcpy(bitmap.data, blob + BLOB_PIXEL_OFF, REWIND_PIXEL_SIZE);

  memcpy(&count, blob + BLOB_AUDCOUNT_OFF, sizeof(int));
  if (count > REWIND_AUDIO_FRAMES) count = REWIND_AUDIO_FRAMES;
  if (count < 0) count = 0;
  src = (const int16 *)(blob + BLOB_AUDIO_OFF);
  for (i = 0; i < count; i++)
  {
    reversed_audio[i * 2]     = src[(count - 1 - i) * 2];
    reversed_audio[i * 2 + 1] = src[(count - 1 - i) * 2 + 1];
  }
  reversed_audio_frames = count;

  waveout_flush();

  /* The caller still calls video_frame() right after this returns, to
     actually present the picture that was just restored directly above
     -- that presentation must not be captured as a new snapshot. */
  suppress_next_capture = 1;

  return 1;
}

/* Valid only immediately after a rewind_step() that returned 1 -- the
   reversed audio for that specific step, ready to hand straight to
   waveout_submit(). */
const int16 *rewind_get_audio(int *out_frames)
{
  *out_frames = reversed_audio_frames;
  return reversed_audio;
}
