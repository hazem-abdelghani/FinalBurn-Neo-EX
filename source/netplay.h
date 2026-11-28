/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  netplay.h -- LAN netplay for two to four PCs (lockstep).
 *
 *  Both machines run the same game frame by frame. Every frame each side
 *  applies its own controller input from `delay` frames ago together with
 *  the other side's input for the same frame, so the emulators see identical
 *  inputs and stay identical. There is no rollback: if the other side's input
 *  for a frame hasn't arrived yet, that frame simply waits. On a LAN, with a
 *  delay of 1-2 frames, that's imperceptible.
 *
 *  Two to four PCs: the host and up to three guests. Every guest talks to the
 *  host only; the host puts together every PC's input for each frame and sends
 *  it to the guests, so all PCs apply the same inputs.
 *
 *  Two PCs: two players on each (the host plays Players 1 and 3, the guest 2
 *  and 4; the local "Player 1" controls are a PC's first player and the local
 *  "Player 2" controls its second). Three or four PCs: one player on each
 *  (PC n is Player n+1; its local "Player 1" controls).
 *
 *  Transport is TCP over the local network; there is no relay, NAT
 *  traversal or internet matchmaking. Hosts announce themselves to
 *  broadcast queries on the LAN so a guest can pick them from a list.
 *
 *  This file knows nothing about the emulator core: everything it needs comes
 *  through the np_host_t callbacks below.
 ****************************************************************************/

#ifndef _NETPLAY_H_
#define _NETPLAY_H_

#include <windows.h>

#define NP_DEFAULT_PORT   55455
#define NP_MAX_SETTINGS   32

enum { NP_IDLE = 0, NP_LISTEN, NP_HANDSHAKE, NP_ACTIVE };
enum { NP_ROLE_NONE = 0, NP_ROLE_HOST = 1, NP_ROLE_GUEST = 2 };

/* What has to be identical on both machines for the games to stay in step. */
typedef struct
{
  unsigned char rom_sha[32];        /* SHA-256 of the game data */
  int           n_settings;
  const char   *name[NP_MAX_SETTINGS];
  unsigned int  value[NP_MAX_SETTINGS];
} np_info;

typedef struct
{
  /* 1 = ok. Otherwise fills `err` with a reason the user can act on. */
  int  (*preflight)(char *err, int err_len);
  /* Fills the ROM hash and the emulation-affecting settings. */
  void (*collect)(np_info *info);
  /* Hard-resets the game so both sides start from the same state. */
  void (*begin)(void);
  /* The session is over (the game keeps running on its own). */
  void (*end)(void);
  /* Hash of the whole machine state, for out-of-sync detection. */
  unsigned long long (*state_hash)(void);
  /* Name of the loaded game, shown to guests browsing for hosts. */
  const char *(*game_title)(void);
  /* level 0: status message. level 1: error the user has to read. */
  void (*message)(const char *text, int level);
} np_host_t;

typedef struct
{
  char           addr[48];
  unsigned short port;
  char           name[32];          /* computer name */
  char           game[48];
  int            needs_code;
} np_found;

extern void netplay_init(const np_host_t *host);
extern void netplay_shutdown(void);

/* Both return 1 on success; on failure 0 with a reason in `err`. */
extern int  netplay_host(int port, const char *code, int delay, int nodes, char *err, int err_len);   /* nodes: PCs in the session, 2 to 4 */
extern int  netplay_join_start(const char *address, int port, const char *code, char *err, int err_len);   /* 1: connecting (then poll) */
extern int  netplay_join_poll(char *err, int err_len);     /* 0 still connecting, 1 joined, -1 failed */
extern void netplay_join_cancel(void);
extern void netplay_disconnect(const char *reason);

/* Asks the LAN who is hosting. Blocks for about 0.7 s. Returns the count. */
extern int  netplay_discover(np_found *out, int max);
extern int  netplay_suggested_delay(void);    /* the delay (1-4 frames) that would suit that ping */

/* Every emulation tick, before anything else. Accepts connections, reads
   the socket and runs the handshake. */
extern void netplay_poll(void);

/* Host: ask the router (UPnP) to open the port when a game is hosted. Set before netplay_host(). */
extern void netplay_set_upnp(int on);

extern int  netplay_state(void);       /* NP_IDLE .. NP_ACTIVE */
extern int  netplay_active(void);      /* a lockstep session is running */

/* Lockstep: call frame_ready() first; only run a frame when it returns 1,
   bracketing the frame with begin() and end(). While waiting, sleep on
   netplay_wait_handle() (signalled when data arrives). */
extern int  netplay_frame_ready(void);
extern void netplay_frame_begin(void);
extern void netplay_frame_end(void);
extern HANDLE netplay_wait_handle(void);

/* Called from the emulator's per-frame input update: replaces both pads with
   the agreed inputs for this frame. */
/* The extras of a player's controls (light gun, mouse, analog sticks) travel with the pads as NP_XTRA opaque bytes that input.c packs. */
#define NP_XTRA 36
extern void netplay_apply_input(unsigned short pad[4], const unsigned char *x_local, unsigned char x_out[4][NP_XTRA]);
                                /* in: this PC's local Player 1 and 2 controls (pad[0], pad[1]) and extras; out: all four players' pads and the
                                   extras of each PC (x_out[node]) for this frame. Two PCs: two players on each (the host's are Players 1 and 3,
                                   the guest's 2 and 4); three or four PCs: one player on each (PC n is Player n+1). */
extern int  netplay_node_count(void); /* PCs in the running session (0 when idle) */
extern int  netplay_node(void);       /* this PC in it: 0 the host, 1..3 the guests */

/* One-line description for the status bar; "" when idle. */
extern const char *netplay_status_text(void);
extern const char *netplay_local_addresses(void);

/* Exposed for the host side (ROM hashing) and for tests. */
extern void np_sha256(const void *data, size_t len, unsigned char out[32]);

#endif
