/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  netplay.c -- two-player LAN netplay (lockstep). See netplay.h.
 *
 *  Wire format (TCP): [u16 length][u8 type][payload], little-endian, length
 *  counting the type byte and payload. Nothing here trusts the peer: lengths
 *  are bounded, unknown or out-of-order packets end the session.
 *
 *  Handshake (guest connects to host):
 *    G -> H  HELLO      protocol version, guest nonce
 *    H -> G  CHALLENGE  host nonce, HMAC(code, "H" | guest nonce | host nonce)
 *    G -> H  AUTH       HMAC(code, "G" | host nonce | guest nonce)
 *    H -> G  INFO       game / build / settings, and the input delay
 *    G -> H  INFO
 *    H -> G  START      both sides hard-reset and begin at frame 0
 *  The session code is only a guard against joining the wrong machine by
 *  accident: input packets are not encrypted or individually authenticated.
 *
 *  Lockstep: on frame F, each side sends its local input for frame F+delay,
 *  then runs frame F using its own input from frame F-delay and the peer's
 *  input for frame F. Frames 0..delay-1 use zero input on both sides.
 ****************************************************************************/

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "netplay.h"
#include "upnp.h"
#include "safecopy.h"

extern void gui_utf8_trim(char *s);        /* (main.c) takes off a last character (UTF-8) that a cut left half there */

#define NP_PROTO          4     /* 4: up to four PCs (the host relays the inputs); 3: the extras of the controls; 2: two players on a PC */
#define NP_DISC_PORT      55456
#define NP_RING           64
#define NP_MAX_PKT        512
#define NP_TX_MAX         (64 * 1024)
#define NP_HS_TIMEOUT_MS  15000
#define NP_RUN_TIMEOUT_MS 120000    /* no input from the peer for this long. Long enough
                                       for the other player to have a menu or a dialog
                                       open (emulation is stopped meanwhile). */
#define NP_HASH_INTERVAL  60        /* frames between state-hash comparisons */
#define NP_HASH_SLOTS     4

enum
{
  PKT_HELLO = 1, PKT_CHALLENGE, PKT_AUTH, PKT_INFO, PKT_START,
  PKT_INPUT, PKT_HASH, PKT_REJECT, PKT_BYE, PKT_PING, PKT_PONG,
  PKT_RESUME, PKT_FRAME
};

#define NP_START_HASH     0xFFFFFFFFu   /* the "frame" of the hash both sides compare right after the start reset */
#define NP_RECONNECT_MS   60000         /* how long a lost connection is given to come back */

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef unsigned long long u64;

/****************************************************************************
 * SHA-256 / HMAC-SHA-256
 ****************************************************************************/

typedef struct { u32 h[8]; u64 len; u8 buf[64]; u32 n; } sha_ctx;

static const u32 K256[64] =
{
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
  0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(sha_ctx *c, const u8 *p)
{
  u32 w[64], a, b, cc, d, e, f, g, h, t1, t2;
  int i;

  for (i = 0; i < 16; i++)
    w[i] = ((u32)p[i*4] << 24) | ((u32)p[i*4+1] << 16) | ((u32)p[i*4+2] << 8) | p[i*4+3];
  for (i = 16; i < 64; i++)
  {
    u32 s0 = ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3);
    u32 s1 = ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10);
    w[i] = w[i-16] + s0 + w[i-7] + s1;
  }

  a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3];
  e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];

  for (i = 0; i < 64; i++)
  {
    t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
    t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
    h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
  }

  c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
  c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha_init(sha_ctx *c)
{
  static const u32 iv[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                             0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
  memcpy(c->h, iv, sizeof(iv));
  c->len = 0;
  c->n = 0;
}

static void sha_update(sha_ctx *c, const void *data, size_t len)
{
  const u8 *p = (const u8 *)data;

  c->len += len;
  while (len)
  {
    u32 take = 64 - c->n;
    if (take > len) take = (u32)len;
    memcpy(c->buf + c->n, p, take);
    c->n += take; p += take; len -= take;
    if (c->n == 64) { sha_block(c, c->buf); c->n = 0; }
  }
}

static void sha_final(sha_ctx *c, u8 out[32])
{
  u64 bits = c->len * 8;
  u8 pad = 0x80, zero = 0, lenbuf[8];
  int i;

  sha_update(c, &pad, 1);
  while (c->n != 56) sha_update(c, &zero, 1);
  for (i = 0; i < 8; i++) lenbuf[i] = (u8)(bits >> (56 - 8 * i));
  sha_update(c, lenbuf, 8);
  for (i = 0; i < 8; i++)
  {
    out[i*4]   = (u8)(c->h[i] >> 24);
    out[i*4+1] = (u8)(c->h[i] >> 16);
    out[i*4+2] = (u8)(c->h[i] >> 8);
    out[i*4+3] = (u8)(c->h[i]);
  }
}

void np_sha256(const void *data, size_t len, u8 out[32])
{
  sha_ctx c;
  sha_init(&c);
  sha_update(&c, data, len);
  sha_final(&c, out);
}

static void hmac_sha256(const u8 *key, size_t klen, const u8 *msg, size_t mlen, u8 out[32])
{
  u8 k[64], ipad[64], opad[64], inner[32];
  sha_ctx c;
  int i;

  memset(k, 0, sizeof(k));
  if (klen > 64) np_sha256(key, klen, k);
  else if (klen) memcpy(k, key, klen);

  for (i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }

  sha_init(&c); sha_update(&c, ipad, 64); sha_update(&c, msg, mlen); sha_final(&c, inner);
  sha_init(&c); sha_update(&c, opad, 64); sha_update(&c, inner, 32); sha_final(&c, out);
}

static int const_time_equal(const u8 *a, const u8 *b, int n)
{
  u8 d = 0;
  int i;
  for (i = 0; i < n; i++) d |= (u8)(a[i] ^ b[i]);
  return d == 0;
}

/****************************************************************************
 * State
 ****************************************************************************/

#define NP_MAX_NODES   4                 /* PCs in a session: the host and up to three guests */

typedef struct { u32 pads; u8 x[NP_XTRA]; } np_slot;       /* what one PC sends for one frame: its two players' pads and the extras */
typedef struct { np_slot s[NP_MAX_NODES]; } np_agg;        /* the host's answer for one frame: every PC's slot */

/* One connection. The host has one for each guest (node 1..3), a guest has one, to the host. Most of the code below works on
   "the current peer", P, which the loops of netplay_poll() set. */
typedef struct
{
  SOCKET   sock;
  u8       rx[NP_MAX_PKT * 2];
  int      rx_len;
  u8      *tx;
  int      tx_len;

  int      used;                /* host: a guest has this slot (connecting, or done with the handshake) */
  int      ready;               /* host: this guest finished the handshake and waits for the others */
  int      hs_stage;
  DWORD    hs_start;
  u8       nonce_g[16], nonce_h[16];

  np_slot  R[NP_RING];          /* host: the inputs this guest sent */
  u32      rnext;               /* host: the next input frame expected from this guest */

  DWORD    last_ping;
  int      ping_ms;             /* the round trip, smoothed; 0 = not measured yet */

  SOCKET   rc_sock;             /* (two PCs only) the guest's connection attempt under way */
  DWORD    rc_next, rc_started;
  int      rc_stage;

  u32      p_frame[NP_HASH_SLOTS];     /* host: the hashes this guest reported */
  u64      p_hash[NP_HASH_SLOTS];
  int      p_have[NP_HASH_SLOTS];
  u64      start_hash;
  int      start_have;
} peer_t;

static struct
{
  const np_host_t *host;
  int      wsa_ready;

  int      state;               /* NP_IDLE .. NP_ACTIVE */
  int      role;
  int      port;
  int      delay;
  char     code[64];
  int      nodes;               /* how many PCs the session is for (2..4) */
  int      me;                  /* this PC: 0 the host, 1..3 the guests */

  SOCKET   listen_sock, disc_sock;
  WSAEVENT ev;
  peer_t   peer[NP_MAX_NODES - 1];

  u8       exe_sha[32];
  int      exe_sha_ready;

  /* lockstep */
  u32      frame;
  int      in_frame, input_done;
  np_slot  L[NP_RING];          /* this PC's own inputs (frame F+delay is written at frame F) */
  np_agg   A[NP_RING];          /* the inputs of every PC for each frame: made by the host, received by the guests */
  u32      a_next;              /* the next frame of A that is not there yet */
  u32      sent_next;           /* the next frame of this PC's own input that has not been made yet */
  DWORD    wait_since;
  int      waiting;

  /* desync detection (the host compares what the guests report with its own) */
  u32      my_frame[NP_HASH_SLOTS];
  u64      my_hash[NP_HASH_SLOTS];
  int      my_have[NP_HASH_SLOTS];
  u64      my_start_hash;
  int      my_start_have;

  /* getting back a lost connection (a session of two PCs) */
  int      link_down;
  DWORD    link_since;
  char     join_addr[64];
  int      upnp;                /* host: ask the router to open the port */
  int      upnp_seen;           /* the last router result that was announced */

  char     status[160];
  char     local_addrs[128];
} np;

static peer_t *P;               /* the connection the code is working on */

/****************************************************************************
 * Small helpers
 ****************************************************************************/

static void put_u32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static void put_u16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static u32  get_u32(const u8 *p) { return p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static u16  get_u16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }

extern void gui_log(const char *fmt, ...);

static void say(const char *text, int level)
{
  gui_log("Netplay: %s", text);
  if (np.host && np.host->message) np.host->message(text, level);
}

static void set_err(char *err, int len, const char *msg)
{
  if (err && len > 0) lstrcpynA(err, msg, len);
}

static int wsa_start(void)
{
  WSADATA d;

  if (np.wsa_ready) return 1;
  if (WSAStartup(MAKEWORD(2, 2), &d) != 0) return 0;
  np.wsa_ready = 1;
  return 1;
}

/* Fills `out` with cryptographically secure random bytes from Windows.
   Returns 0 if Windows could not provide them. There is deliberately no
   weaker fallback: the handshake's nonces are what stop a recorded handshake
   from being replayed, so guessable ones would defeat them. */
static int fill_random(u8 *out, int n)
{
  typedef BOOLEAN (WINAPI *PF_RtlGenRandom)(PVOID, ULONG);
  HMODULE adv = LoadLibraryExA("advapi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  PF_RtlGenRandom gen = adv ? (PF_RtlGenRandom)GetProcAddress(adv, "SystemFunction036") : NULL;
  int ok = (gen && gen(out, (ULONG)n)) ? 1 : 0;

  if (adv) FreeLibrary(adv);
  if (!ok) memset(out, 0, (size_t)n);   /* never leave anything guessable behind */
  return ok;
}

#define NP_NO_RANDOM_MSG "Windows could not provide secure random numbers, so netplay cannot start."

static void close_sock(SOCKET *s)
{
  if (*s != INVALID_SOCKET) { closesocket(*s); *s = INVALID_SOCKET; }
}

static void refresh_local_addresses(void)
{
  char name[128];
  struct hostent *he;
  int i;

  np.local_addrs[0] = '\0';
  if (gethostname(name, sizeof(name)) != 0) return;
  he = gethostbyname(name);
  if (!he || he->h_addrtype != AF_INET) return;

  for (i = 0; he->h_addr_list[i]; i++)
  {
    struct in_addr a;
    memcpy(&a, he->h_addr_list[i], sizeof(a));
    if (a.S_un.S_un_b.s_b1 == 127) continue;
    if (np.local_addrs[0]) FBN_CAT(np.local_addrs, ", ");
    if (lstrlenA(np.local_addrs) + 20 < (int)sizeof(np.local_addrs)) FBN_CAT(np.local_addrs, inet_ntoa(a));
  }
}

const char *netplay_local_addresses(void)
{
  static DWORD last;                       /* asking the resolver can stall on a broken DNS setup: not more than every 30 s */

  if (wsa_start() && (!last || GetTickCount() - last > 30000))
  {
    refresh_local_addresses();
    last = GetTickCount() | 1;
  }
  return np.local_addrs;
}

/****************************************************************************
 * Sending / receiving
 ****************************************************************************/

static void fail(const char *reason, int is_error);

static int npeers(void)             /* how many connections this PC has */
{
  return np.role == NP_ROLE_HOST ? np.nodes - 1 : 1;
}

static void peer_reset(peer_t *q)
{
  if (q->sock != INVALID_SOCKET) closesocket(q->sock);
  if (q->rc_sock != INVALID_SOCKET) closesocket(q->rc_sock);
  q->sock = q->rc_sock = INVALID_SOCKET;
  q->rx_len = q->tx_len = 0;
  q->used = q->ready = 0;
  q->hs_stage = q->rc_stage = 0;
  q->rnext = 0;
  q->last_ping = 0;
  q->ping_ms = 0;
  q->start_have = 0;
  memset(q->p_have, 0, sizeof(q->p_have));
}

static int tx_flush(void)
{
  while (P->tx_len > 0 && P->sock != INVALID_SOCKET)
  {
    int n = send(P->sock, (const char *)P->tx, P->tx_len, 0);

    if (n > 0)
    {
      memmove(P->tx, P->tx + n, (size_t)(P->tx_len - n));
      P->tx_len -= n;
    }
    else if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
    {
      return 1;   /* try again on the next poll */
    }
    else
    {
      return 0;
    }
  }
  return 1;
}

static int send_pkt(int type, const void *payload, int plen)
{
  u8 head[3];
  int len = 1 + plen;

  if (P->sock == INVALID_SOCKET || plen < 0 || len > NP_MAX_PKT) return 0;
  if (P->tx_len + 2 + len > NP_TX_MAX) return 0;

  put_u16(head, (u32)len);
  head[2] = (u8)type;
  memcpy(P->tx + P->tx_len, head, 3);
  P->tx_len += 3;
  if (plen) { memcpy(P->tx + P->tx_len, payload, (size_t)plen); P->tx_len += plen; }

  return tx_flush();
}

static int send_to(peer_t *q, int type, const void *payload, int plen)
{
  peer_t *keep = P;
  int r;

  P = q;
  r = send_pkt(type, payload, plen);
  P = keep;
  return r;
}

/* Sends a final message, then closes. */
static void reject_peer(const char *reason)
{
  send_pkt(PKT_REJECT, reason, lstrlenA(reason) > 200 ? 200 : lstrlenA(reason));
  tx_flush();
}

static void reject_all(const char *reason)
{
  peer_t *keep = P;
  int i;

  for (i = 0; i < npeers(); i++)
    if (np.peer[i].sock != INVALID_SOCKET) { P = &np.peer[i]; reject_peer(reason); }
  P = keep;
}

/****************************************************************************
 * Session start / end
 ****************************************************************************/

static void reset_lockstep(int delay)
{
  int i;

  memset(np.L, 0, sizeof(np.L));
  memset(np.A, 0, sizeof(np.A));
  np.delay = delay;
  np.frame = 0;
  np.a_next = (u32)delay;
  np.sent_next = (u32)delay;
  np.in_frame = np.input_done = 0;
  np.waiting = 0;
  np.my_start_have = 0;
  np.link_down = 0;
  memset(np.my_have, 0, sizeof(np.my_have));
  memset(np.my_frame, 0, sizeof(np.my_frame));
  for (i = 0; i < NP_MAX_NODES - 1; i++)
  {
    peer_t *q = &np.peer[i];

    memset(q->R, 0, sizeof(q->R));
    q->rnext = (u32)delay;
    q->ping_ms = 0;
    q->last_ping = 0;
    q->start_have = 0;
    memset(q->p_have, 0, sizeof(q->p_have));
    memset(q->p_frame, 0, sizeof(q->p_frame));
  }
}

/* The games compare the state they were just reset to, before a single frame runs (the host compares each guest's with its own). A start
   that is not the same would only show up later as a desync, so it is caught here. */
static void check_start_hash(peer_t *q)
{
  if (np.role == NP_ROLE_HOST && np.my_start_have && q->start_have)
  {
    q->start_have = 0;
    if (np.my_start_hash != q->start_hash)
    {
      fail("The games did not start out in the same state, so the session was ended.\n\n"
           "Close the program on all PCs, start it again, load the same game and try again.\n\n"
           "If it keeps happening: switch on Settings > Emulation > Enable Log on all, try again, and keep the finalburn-neo-ex.log files.", 1);
    }
  }
}

static void send_start_hash(void)
{
  u8 pkt[12];
  u64 h;
  int i;

  if (!np.host || !np.host->state_hash) return;
  h = np.host->state_hash();
  np.my_start_hash = h;
  np.my_start_have = 1;
  if (np.role == NP_ROLE_GUEST)
  {
    put_u32(pkt, NP_START_HASH);
    put_u32(pkt + 4, (u32)h);
    put_u32(pkt + 8, (u32)(h >> 32));
    send_to(&np.peer[0], PKT_HASH, pkt, 12);
    return;
  }
  for (i = 0; i < npeers() && np.state == NP_ACTIVE; i++) check_start_hash(&np.peer[i]);
}

/* "Player 1" / "Players 1 and 3": the players of this PC (two PCs: two each, more PCs: one each). */
static void player_label(char *out)
{
  if (np.nodes == 2) wsprintfA(out, "Player %d on your Player 1 controls (Player %d on your Player 2 controls)", np.me + 1, np.me + 3);
  else wsprintfA(out, "Player %d", np.me + 1);
}

static void begin_session(int delay)
{
  char msg[160], who[80];

  close_sock(&np.listen_sock);
  close_sock(&np.disc_sock);

  reset_lockstep(delay);
  np.state = NP_ACTIVE;
  np.wait_since = GetTickCount();

  if (np.host && np.host->begin) np.host->begin();

  player_label(who);
  wsprintfA(msg, "Netplay started: you are %s (%d PCs, input delay %d frame%s)", who, np.nodes, delay, delay == 1 ? "" : "s");
  say(msg, 0);
  send_start_hash();
}

static void teardown(void)
{
  int i;

  for (i = 0; i < NP_MAX_NODES - 1; i++) peer_reset(&np.peer[i]);
  np.link_down = 0;
  close_sock(&np.listen_sock);
  close_sock(&np.disc_sock);
  if (np.ev) { WSACloseEvent(np.ev); np.ev = NULL; }
  np.in_frame = np.input_done = 0;
  np.waiting = 0;
  memset(np.code, 0, sizeof(np.code));
}

void netplay_disconnect(const char *reason)
{
  int was_active, i;

  if (np.state == NP_IDLE) return;

  was_active = (np.state == NP_ACTIVE);
  for (i = 0; i < npeers(); i++)
  {
    peer_t *keep = P;
    char sink[256];
    DWORD t0 = GetTickCount();

    if (np.peer[i].sock == INVALID_SOCKET) continue;
    P = &np.peer[i];
    send_pkt(PKT_BYE, NULL, 0);
    tx_flush();

    /* Half-close, then discard what the peer still has in flight (up to
       ~100 ms). Closing with unread data pending makes Windows send a reset,
       which the other side would report as a lost connection instead of a
       normal disconnect. */
    shutdown(P->sock, SD_SEND);
    while (GetTickCount() - t0 < 100)
    {
      int n = recv(P->sock, sink, sizeof(sink), 0);
      if (n == 0) break;
      if (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK) break;
      if (n < 0) Sleep(5);
    }
    P = keep;
  }

  teardown();
  np.state = NP_IDLE;
  np.role = NP_ROLE_NONE;
  np.nodes = np.me = 0;
  np.status[0] = '\0';
  upnp_close();

  if (was_active && np.host && np.host->end) np.host->end();
  if (reason && reason[0]) say(reason, 0);
}

/* A problem the user needs to read about. */
static void fail(const char *reason, int is_error)
{
  char text[700];

  lstrcpynA(text, reason, sizeof(text));
  if (np.state == NP_IDLE) return;

  /* A host that is still gathering players: a guest that went wrong (wrong code, a port scan, a dropped connection) is let go and the
     host goes on waiting. It is reported as a status line, not a dialog, so a stray connection cannot keep interrupting the game. */
  if (np.role == NP_ROLE_HOST && np.state != NP_ACTIVE)
  {
    if (P) peer_reset(P);
    say(text, is_error ? 1 : 0);
    return;
  }

  if (np.role == NP_ROLE_HOST && is_error) reject_all(text);       /* the guests are told why */
  netplay_disconnect(NULL);
  say(text, is_error ? 1 : 0);
}

/****************************************************************************
 * Compatibility info
 ****************************************************************************/

static void ensure_exe_sha(void)
{
  wchar_t path[MAX_PATH * 2];    /* wide, so a folder with non-ANSI characters works */
  FILE *f;
  unsigned char *buf;
  long size;

  if (np.exe_sha_ready) return;

  memset(np.exe_sha, 0, sizeof(np.exe_sha));
  if (GetModuleFileNameW(NULL, path, MAX_PATH * 2) && (f = _wfopen(path, L"rb")) != NULL)
  {
    fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
    buf = (size > 0) ? (unsigned char *)malloc((size_t)size) : NULL;
    if (buf && fread(buf, 1, (size_t)size, f) == (size_t)size) np_sha256(buf, (size_t)size, np.exe_sha);
    free(buf);
    fclose(f);
  }
  np.exe_sha_ready = 1;
}

/* payload: rom[32] exe[32] n[1] values[4*n] delay[1] */
static int build_info(u8 *out, int delay)
{
  np_info info;
  int i, n = 0;

  memset(&info, 0, sizeof(info));
  if (np.host && np.host->collect) np.host->collect(&info);
  ensure_exe_sha();

  memcpy(out + n, info.rom_sha, 32); n += 32;
  memcpy(out + n, np.exe_sha, 32);   n += 32;
  out[n++] = (u8)info.n_settings;
  for (i = 0; i < info.n_settings; i++) { put_u32(out + n, info.value[i]); n += 4; }
  out[n++] = (u8)delay;
  return n;
}

/* Returns 1 if the peer's info matches ours; otherwise fills `reason`. */
static int check_info(const u8 *p, int plen, int *peer_delay, char *reason, int rlen)
{
  np_info mine;
  int n, i, bad = 0;
  char list[200];

  memset(&mine, 0, sizeof(mine));
  if (np.host && np.host->collect) np.host->collect(&mine);
  ensure_exe_sha();

  if (plen < 32 + 32 + 1) { lstrcpynA(reason, "Bad handshake data from the other player.", rlen); return 0; }
  n = p[64];
  if (plen != 65 + 4 * n + 1) { lstrcpynA(reason, "Bad handshake data from the other player.", rlen); return 0; }
  *peer_delay = p[65 + 4 * n];

  if (!const_time_equal(p + 32, np.exe_sha, 32))
  {
    lstrcpynA(reason, "The other player is running a different build of the program.\n"
                      "Both players must use exactly the same FinalBurn Neo EX.exe (copy it from one PC to the other).", rlen);
    return 0;
  }
  if (!const_time_equal(p, mine.rom_sha, 32))
  {
    lstrcpynA(reason, "The two players have different game files loaded.\n"
                      "Both must load the same ROM.", rlen);
    return 0;
  }
  if (n != mine.n_settings)
  {
    lstrcpynA(reason, "The emulation settings differ.", rlen);
    return 0;
  }

  list[0] = '\0';
  for (i = 0; i < n; i++)
  {
    if (get_u32(p + 65 + 4 * i) != mine.value[i])
    {
      if (list[0] && lstrlenA(list) < (int)sizeof(list) - 40) FBN_CAT(list, ", ");
      if (lstrlenA(list) < (int)sizeof(list) - 40) FBN_CAT(list, mine.name[i]);
      bad++;
    }
  }
  if (bad)
  {
    wsprintfA(reason, "These settings differ between the two players: %s.\n"
                      "Set them the same on both PCs and connect again.", list);
    return 0;
  }
  return 1;
}

/****************************************************************************
 * Handshake
 ****************************************************************************/

static void make_proof(char who, const u8 *n1, const u8 *n2, u8 out[32])
{
  u8 msg[33];
  msg[0] = (u8)who;
  memcpy(msg + 1, n1, 16);
  memcpy(msg + 17, n2, 16);
  hmac_sha256((const u8 *)np.code, (size_t)lstrlenA(np.code), msg, sizeof(msg), out);
}

static int preflight_or_reject(void)
{
  char err[200];

  if (np.host && np.host->preflight && !np.host->preflight(err, sizeof(err)))
  {
    reject_peer(err);
    fail(err, 1);
    return 0;
  }
  return 1;
}

/* The host: when every guest is through the handshake, the session starts for all PCs at once. */
static void try_start(void)
{
  int i, n = np.nodes - 1;

  for (i = 0; i < n; i++) if (!np.peer[i].ready) return;
  for (i = 0; i < n; i++)
  {
    u8 b[3];

    b[0] = (u8)np.delay;
    b[1] = (u8)np.nodes;
    b[2] = (u8)(i + 1);
    send_to(&np.peer[i], PKT_START, b, 3);
    { peer_t *keep = P; P = &np.peer[i]; tx_flush(); P = keep; }
  }
  np.me = 0;
  begin_session(np.delay);
}

static void handle_handshake(int type, const u8 *p, int plen)
{
  char reason[300];
  u8 proof[32], expect[32], info[NP_MAX_SETTINGS * 4 + 80];
  int peer_delay;

  if (type == PKT_REJECT)
  {
    char tmp[220], msg[300];
    int n = (plen < 200) ? plen : 200;

    memcpy(tmp, p, (size_t)n);
    tmp[n] = '\0';
    wsprintfA(msg, "The other player refused the connection:\n\n%s", tmp);
    fail(msg, 1);
    return;
  }
  if (type == PKT_BYE) { fail("The other player disconnected.", 0); return; }

  if (np.role == NP_ROLE_HOST)
  {
    if (P->hs_stage == 0 && type == PKT_HELLO && plen == 17 && p[0] == NP_PROTO)
    {
      memcpy(P->nonce_g, p + 1, 16);
      if (!fill_random(P->nonce_h, 16))
      {
        reject_peer(NP_NO_RANDOM_MSG);
        fail(NP_NO_RANDOM_MSG, 1);
        return;
      }
      make_proof('H', P->nonce_g, P->nonce_h, proof);
      memcpy(info, P->nonce_h, 16);
      memcpy(info + 16, proof, 32);
      send_pkt(PKT_CHALLENGE, info, 48);
      P->hs_stage = 1;
    }
    else if (P->hs_stage == 0 && type == PKT_HELLO)
    {
      reject_peer("The other player has an incompatible version of the program.");
      fail("The other player has an incompatible version of the program.", 1);
    }
    else if (P->hs_stage == 1 && type == PKT_AUTH && plen == 32)
    {
      make_proof('G', P->nonce_h, P->nonce_g, expect);
      if (!const_time_equal(p, expect, 32))
      {
        reject_peer("Wrong session code.");
        fail("A player tried to join with the wrong session code.", 1);
        return;
      }
      if (!preflight_or_reject()) return;
      send_pkt(PKT_INFO, info, build_info(info, np.delay));
      P->hs_stage = 2;
    }
    else if (P->hs_stage == 2 && type == PKT_INFO)
    {
      if (!check_info(p, plen, &peer_delay, reason, sizeof(reason)))
      {
        reject_peer(reason);
        fail(reason, 1);
        return;
      }
      P->hs_stage = 3;
      P->ready = 1;
      { char msg[120]; int i, n = 0; for (i = 0; i < np.nodes - 1; i++) n += np.peer[i].ready; wsprintfA(msg, "A player joined (%d of %d)", n + 1, np.nodes); say(msg, 0); }
      try_start();
    }
    else
    {
      fail("Unexpected data during connection setup.", 1);
    }
  }
  else /* guest */
  {
    if (P->hs_stage == 0 && type == PKT_CHALLENGE && plen == 48)
    {
      memcpy(P->nonce_h, p, 16);
      make_proof('H', P->nonce_g, P->nonce_h, expect);
      if (!const_time_equal(p + 16, expect, 32))
      {
        reject_peer("Wrong session code.");
        fail("Wrong session code (the host's answer didn't match).", 1);
        return;
      }
      make_proof('G', P->nonce_h, P->nonce_g, proof);
      send_pkt(PKT_AUTH, proof, 32);
      P->hs_stage = 1;
    }
    else if (P->hs_stage == 1 && type == PKT_INFO)
    {
      if (!preflight_or_reject()) return;
      if (!check_info(p, plen, &peer_delay, reason, sizeof(reason)))
      {
        reject_peer(reason);
        fail(reason, 1);
        return;
      }
      if (peer_delay < 0 || peer_delay > 8) { fail("Bad input delay from the host.", 1); return; }
      np.delay = peer_delay;
      send_pkt(PKT_INFO, info, build_info(info, peer_delay));
      P->hs_stage = 2;                               /* (now it waits for the host, who waits for the other guests) */
      say("Connected. Waiting for the other players...", 0);
    }
    else if (P->hs_stage == 2 && type == PKT_START && plen == 3)
    {
      if (p[0] > 8 || p[1] < 2 || p[1] > NP_MAX_NODES || p[2] < 1 || p[2] >= p[1]) { fail("Bad start data from the host.", 1); return; }
      np.nodes = p[1];
      np.me = p[2];
      begin_session(p[0]);
    }
    else
    {
      fail("Unexpected data during connection setup.", 1);
    }
  }
}

/****************************************************************************
 * A lost connection: the session waits and tries to get it back (a session of two PCs only)
 ****************************************************************************/

static void start_reconnect(void);

/* The link broke without the other player saying goodbye. During a session of two PCs that starts the reconnect; with more
   PCs (or before the session) it is a plain failure. */
static void conn_lost(const char *msg, int is_error)
{
  if (np.state == NP_ACTIVE && np.nodes == 2) start_reconnect();
  else fail(msg, is_error);
}

static void drop_resume_socket(void)
{
  close_sock(&P->sock);
  P->rx_len = P->tx_len = 0;
  P->rc_stage = 0;
  P->rc_next = GetTickCount() + 1000;
}

static void start_reconnect(void)
{
  P = &np.peer[0];
  close_sock(&P->sock);
  close_sock(&P->rc_sock);
  P->rx_len = P->tx_len = 0;
  P->rc_stage = 0;
  P->rc_next = 0;

  if (!np.link_down)
  {
    np.link_down = 1;
    np.link_since = GetTickCount();
    say("The connection was lost. Trying to get it back...", 0);
  }

  if (np.role == NP_ROLE_HOST && np.listen_sock == INVALID_SOCKET)
  {
    struct sockaddr_in a;
    BOOL yes = TRUE;
    u_long nb = 1;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    if (s != INVALID_SOCKET)
    {
      setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
      memset(&a, 0, sizeof(a));
      a.sin_family = AF_INET;
      a.sin_addr.s_addr = htonl(INADDR_ANY);
      a.sin_port = htons((u_short)np.port);
      if (bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(s, 1) == 0)
      {
        ioctlsocket(s, FIONBIO, &nb);
        np.listen_sock = s;
      }
      else closesocket(s);
    }
    if (np.listen_sock == INVALID_SOCKET) fail("The connection was lost and could not be restored.", 1);
  }
}

static void adopt_resume_socket(SOCKET s)
{
  BOOL nodelay = TRUE;

  close_sock(&P->sock);
  P->sock = s;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
  if (!np.ev) np.ev = WSACreateEvent();
  WSAEventSelect(s, np.ev, FD_READ | FD_CLOSE);
  P->rx_len = P->tx_len = 0;
  P->rc_stage = 0;
  P->rc_started = GetTickCount();
}

/* Each side says what it needs next: the host the next input of the guest, the guest the next frame of the host's answers. */
static void send_resume(void)
{
  u8 p[8];
  put_u32(p, np.frame);
  put_u32(p + 4, np.role == NP_ROLE_HOST ? P->rnext : np.a_next);
  send_pkt(PKT_RESUME, p, 8);
}

static int send_frame_pkt(peer_t *q, u32 f);

/* Both sides know where the other stands: what the other has not got yet is sent again (the host sends its answers, the guest its own input). */
static void finish_resume(const u8 *p)
{
  u32 peer_next = get_u32(p + 4), f;

  if (np.role == NP_ROLE_HOST)
  {
    if (peer_next > np.a_next || np.a_next - peer_next > (u32)NP_RING - 8)
    {
      fail("The connection came back, but the two games could not be matched up again, so the session was ended.", 1);
      return;
    }
    for (f = peer_next; f < np.a_next; f++)
      if (!send_frame_pkt(P, f)) { start_reconnect(); return; }
  }
  else
  {
    if (peer_next > np.sent_next || np.sent_next - peer_next > (u32)NP_RING - 8)
    {
      fail("The connection came back, but the two games could not be matched up again, so the session was ended.", 1);
      return;
    }
    for (f = peer_next; f < np.sent_next; f++)
    {
      u8 pkt[8 + NP_XTRA];
      put_u32(pkt, f);
      put_u32(pkt + 4, np.L[f % NP_RING].pads);
      memcpy(pkt + 8, np.L[f % NP_RING].x, NP_XTRA);
      if (!send_pkt(PKT_INPUT, pkt, 8 + NP_XTRA)) { start_reconnect(); return; }
    }
  }
  np.link_down = 0;
  np.waiting = 0;
  np.wait_since = GetTickCount();
  close_sock(&np.listen_sock);
  say("The connection is back. Carrying on.", 0);
}

static void handle_resume(int type, const u8 *p, int plen)
{
  u8 info[48], proof[32], expect[32];

  if (type == PKT_BYE) { fail("The other player disconnected.", 0); return; }
  if (type == PKT_REJECT) { fail("The other player ended the session.", 0); return; }

  if (np.role == NP_ROLE_HOST)
  {
    if (P->rc_stage == 0 && type == PKT_HELLO && plen == 17 && p[0] == NP_PROTO)
    {
      memcpy(P->nonce_g, p + 1, 16);
      if (!fill_random(P->nonce_h, 16)) { fail(NP_NO_RANDOM_MSG, 1); return; }
      make_proof('H', P->nonce_g, P->nonce_h, proof);
      memcpy(info, P->nonce_h, 16);
      memcpy(info + 16, proof, 32);
      send_pkt(PKT_CHALLENGE, info, 48);
      P->rc_stage = 1;
    }
    else if (P->rc_stage == 1 && type == PKT_AUTH && plen == 32)
    {
      make_proof('G', P->nonce_h, P->nonce_g, expect);
      if (!const_time_equal(p, expect, 32)) { reject_peer("Wrong session code."); drop_resume_socket(); return; }
      send_resume();
      P->rc_stage = 2;
    }
    else if (P->rc_stage == 2 && type == PKT_RESUME && plen == 8) finish_resume(p);
    else drop_resume_socket();
  }
  else
  {
    if (P->rc_stage == 0 && type == PKT_CHALLENGE && plen == 48)
    {
      memcpy(P->nonce_h, p, 16);
      make_proof('H', P->nonce_g, P->nonce_h, expect);
      if (!const_time_equal(p + 16, expect, 32)) { drop_resume_socket(); return; }
      make_proof('G', P->nonce_h, P->nonce_g, proof);
      send_pkt(PKT_AUTH, proof, 32);
      P->rc_stage = 1;
    }
    else if (P->rc_stage == 1 && type == PKT_RESUME && plen == 8)
    {
      send_resume();
      finish_resume(p);
    }
    else drop_resume_socket();
  }
}

/* Guest: starts a connection attempt to the host that does not hold anything up. */
static void begin_guest_connect(DWORD now)
{
  struct addrinfo hints, *res = NULL;
  char ps[16];
  SOCKET s;
  u_long nb = 1;
  int r;

  P->rc_next = now + 1500;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  wsprintfA(ps, "%d", np.port);
  if (getaddrinfo(np.join_addr, ps, &hints, &res) != 0 || !res) return;
  s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) { freeaddrinfo(res); return; }
  ioctlsocket(s, FIONBIO, &nb);
  r = connect(s, res->ai_addr, (int)res->ai_addrlen);
  freeaddrinfo(res);
  if (r == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) { closesocket(s); return; }
  P->rc_sock = s;
  P->rc_started = now;
}

static void service_reconnect(DWORD now)
{
  P = &np.peer[0];
  if (now - np.link_since > NP_RECONNECT_MS)
  {
    fail("The connection could not be restored, so the session was ended.", 1);
    return;
  }

  if (np.role == NP_ROLE_HOST)
  {
    if (P->sock == INVALID_SOCKET && np.listen_sock != INVALID_SOCKET)
    {
      SOCKET s = accept(np.listen_sock, NULL, NULL);
      if (s != INVALID_SOCKET) adopt_resume_socket(s);
    }
    else if (P->sock != INVALID_SOCKET && now - P->rc_started > 8000)
      drop_resume_socket();                     /* a connection that never finished its handshake */
    return;
  }

  /* guest */
  if (P->sock != INVALID_SOCKET)
  {
    if (now - P->rc_started > 8000) drop_resume_socket();
    return;
  }
  if (P->rc_sock == INVALID_SOCKET)
  {
    if (now >= P->rc_next) begin_guest_connect(now);
    return;
  }
  {
    fd_set wf, ef;
    struct timeval tv;
    int so = 0, sl = sizeof(so);

    FD_ZERO(&wf); FD_ZERO(&ef);
    FD_SET(P->rc_sock, &wf); FD_SET(P->rc_sock, &ef);
    tv.tv_sec = 0; tv.tv_usec = 0;
    if (select(0, NULL, &wf, &ef, &tv) > 0)
    {
      getsockopt(P->rc_sock, SOL_SOCKET, SO_ERROR, (char *)&so, &sl);
      if (so == 0 && FD_ISSET(P->rc_sock, &wf) && !FD_ISSET(P->rc_sock, &ef))
      {
        u8 hello[17];
        SOCKET s = P->rc_sock;
        P->rc_sock = INVALID_SOCKET;
        adopt_resume_socket(s);
        if (!fill_random(P->nonce_g, 16)) { drop_resume_socket(); return; }
        hello[0] = NP_PROTO;
        memcpy(hello + 1, P->nonce_g, 16);
        send_pkt(PKT_HELLO, hello, 17);
      }
      else
      {
        close_sock(&P->rc_sock);
        P->rc_next = now + 1500;
      }
    }
    else if (now - P->rc_started > 3000)
    {
      close_sock(&P->rc_sock);
      P->rc_next = now + 1000;
    }
  }
}

/****************************************************************************
 * Active session packets
 ****************************************************************************/

/* The host: compares what a guest reported for one slot with its own hash. */
static void compare_hash_slot(peer_t *q, int slot)
{
  if (np.my_have[slot] && q->p_have[slot] && np.my_frame[slot] == q->p_frame[slot])
  {
    q->p_have[slot] = 0;
    if (np.my_hash[slot] != q->p_hash[slot])
    {
      char msg[240];
      wsprintfA(msg, "The games went out of sync (around frame %u, Player %d's PC), so the session was ended.\n\n"
                     "This can happen if something differs between the PCs that the program can't see. "
                     "Everybody should close the game, open it again and connect again.", np.my_frame[slot], (int)(q - np.peer) + 2);
      fail(msg, 1);
    }
  }
}

/* One frame of the host's answer: every PC's inputs for frame f. */
static int send_frame_pkt(peer_t *q, u32 f)
{
  u8 pkt[4 + NP_MAX_NODES * (4 + NP_XTRA)];
  const np_agg *a = &np.A[f % NP_RING];
  int i, n = 0;

  put_u32(pkt, f); n = 4;
  for (i = 0; i < np.nodes; i++)
  {
    put_u32(pkt + n, a->s[i].pads); n += 4;
    memcpy(pkt + n, a->s[i].x, NP_XTRA); n += NP_XTRA;
  }
  return send_to(q, PKT_FRAME, pkt, n);
}

/* The host: every frame that all the PCs' inputs are in for is put together and sent to the guests. */
static void host_aggregate(void)
{
  if (np.role != NP_ROLE_HOST || np.state != NP_ACTIVE) return;

  while (!np.link_down)
  {
    u32 f = np.a_next;
    int i;
    np_agg *a;

    if (f >= np.sent_next) return;                           /* (this PC's own input for it is not made yet) */
    for (i = 0; i < np.nodes - 1; i++) if (f >= np.peer[i].rnext) return;

    a = &np.A[f % NP_RING];
    a->s[0] = np.L[f % NP_RING];
    for (i = 0; i < np.nodes - 1; i++) a->s[i + 1] = np.peer[i].R[f % NP_RING];
    np.a_next = f + 1;
    for (i = 0; i < np.nodes - 1; i++)
      if (!send_frame_pkt(&np.peer[i], f))
      {
        P = &np.peer[i];
        if (!np.link_down) conn_lost("Lost the connection to a player.", 1);
        if (np.state != NP_ACTIVE) return;
      }
  }
}

static void handle_active(int type, const u8 *p, int plen)
{
  switch (type)
  {
    case PKT_INPUT:                      /* host: the input of a guest */
      if (np.role == NP_ROLE_HOST && plen == 8 + NP_XTRA)
      {
        u32 f = get_u32(p);
        if (f != P->rnext || f >= np.frame + (u32)np.delay * 2 + 8)
        {
          fail("Lost sync with a player (unexpected input frame).", 1);
          return;
        }
        P->R[f % NP_RING].pads = get_u32(p + 4);
        memcpy(P->R[f % NP_RING].x, p + 8, NP_XTRA);
        P->rnext = f + 1;
        host_aggregate();
      }
      else fail("Bad data from the other player.", 1);
      break;

    case PKT_FRAME:                      /* guest: the inputs of every PC for a frame */
      if (np.role == NP_ROLE_GUEST && plen == 4 + np.nodes * (4 + NP_XTRA))
      {
        u32 f = get_u32(p);
        np_agg *a = &np.A[f % NP_RING];
        int i, n = 4;

        if (f != np.a_next) { fail("Lost sync with the host (unexpected frame).", 1); return; }
        for (i = 0; i < np.nodes; i++)
        {
          a->s[i].pads = get_u32(p + n); n += 4;
          memcpy(a->s[i].x, p + n, NP_XTRA); n += NP_XTRA;
        }
        np.a_next = f + 1;
        np.waiting = 0;
      }
      else fail("Bad data from the host.", 1);
      break;

    case PKT_HASH:                       /* host: a guest's hash */
      if (np.role == NP_ROLE_HOST && plen == 12 && get_u32(p) == NP_START_HASH)
      {
        P->start_hash = (u64)get_u32(p + 4) | ((u64)get_u32(p + 8) << 32);
        P->start_have = 1;
        check_start_hash(P);
      }
      else if (np.role == NP_ROLE_HOST && plen == 12)
      {
        u32 f = get_u32(p);
        int slot = (int)((f / NP_HASH_INTERVAL) % NP_HASH_SLOTS);
        P->p_frame[slot] = f;
        P->p_hash[slot] = (u64)get_u32(p + 4) | ((u64)get_u32(p + 8) << 32);
        P->p_have[slot] = 1;
        compare_hash_slot(P, slot);
      }
      else fail("Bad data from the other player.", 1);
      break;

    case PKT_BYE:
      fail(np.role == NP_ROLE_HOST ? "A player disconnected." : "The host disconnected.", 0);
      break;

    case PKT_REJECT:
    {
      char tmp[220], msg[300];
      int n = (plen < 200) ? plen : 200;

      memcpy(tmp, p, (size_t)n);
      tmp[n] = '\0';
      if (n > 0) wsprintfA(msg, "The session was ended:\n\n%s", tmp);
      else FBN_CPY(msg, "The other player ended the session.");
      fail(msg, n > 0 ? 1 : 0);
      break;
    }

    case PKT_RESUME:      /* a stray answer after the link already came back */
      break;

    case PKT_PING:
      if (plen == 4) send_pkt(PKT_PONG, p, 4);
      break;

    case PKT_PONG:
      if (plen == 4)
      {
        int rtt = (int)(GetTickCount() - get_u32(p));
        if (rtt < 0 || rtt > 10000) rtt = 0;
        P->ping_ms = P->ping_ms ? (P->ping_ms * 3 + rtt) / 4 : (rtt ? rtt : 1);
      }
      break;

    default:
      fail("Unexpected data from the other player.", 1);
      break;
  }
}

/****************************************************************************
 * Socket pump
 ****************************************************************************/

static void parse_rx(void)
{
  while (np.state != NP_IDLE && P->rx_len >= 2)
  {
    int len = get_u16(P->rx);
    int type, plen;
    u8 payload[NP_MAX_PKT];

    if (len < 1 || len > NP_MAX_PKT) { fail("Bad data from the other player.", 1); return; }
    if (P->rx_len < 2 + len) break;

    type = P->rx[2];
    plen = len - 1;
    memcpy(payload, P->rx + 3, (size_t)plen);
    memmove(P->rx, P->rx + 2 + len, (size_t)(P->rx_len - 2 - len));
    P->rx_len -= 2 + len;

    if (np.state != NP_ACTIVE) handle_handshake(type, payload, plen);
    else if (np.link_down) handle_resume(type, payload, plen);
    else handle_active(type, payload, plen);
  }
}

/* Reads what has come in on P's socket. (The event that wakes the emulation is reset once, by netplay_poll(), before all the sockets are read.) */
static void pump_socket(void)
{
  while (np.state != NP_IDLE && P->sock != INVALID_SOCKET)
  {
    int n = recv(P->sock, (char *)P->rx + P->rx_len, (int)sizeof(P->rx) - P->rx_len, 0);

    if (n > 0)
    {
      P->rx_len += n;
      parse_rx();
      if (np.state != NP_IDLE && P->sock != INVALID_SOCKET && P->rx_len >= (int)sizeof(P->rx)) { fail("Bad data from the other player.", 1); return; }
    }
    else if (n == 0)
    {
      conn_lost(np.state == NP_ACTIVE ? "A player disconnected." : "The other player closed the connection.", 0);
      return;
    }
    else
    {
      int e = WSAGetLastError();
      if (e == WSAEWOULDBLOCK) break;
      if (e == WSAECONNRESET || e == WSAECONNABORTED)
        conn_lost(np.state == NP_ACTIVE ? "A player disconnected." : "The other player closed the connection.", 0);
      else
        conn_lost("Lost the connection to the other player.", 1);
      return;
    }
  }

  if (np.state != NP_IDLE && P->sock != INVALID_SOCKET && !tx_flush()) conn_lost("Lost the connection to the other player.", 1);
}

/* P takes over a connected socket. */
static void adopt_socket(SOCKET s)
{
  BOOL nodelay = TRUE;

  P->sock = s;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
  if (!np.ev) np.ev = WSACreateEvent();
  WSAEventSelect(s, np.ev, FD_READ | FD_CLOSE);
  P->rx_len = P->tx_len = 0;
  P->hs_stage = 0;
  P->hs_start = GetTickCount();
  P->used = 1;
  P->ready = 0;
  if (np.role == NP_ROLE_GUEST) np.state = NP_HANDSHAKE;
}

static void answer_discovery(void)
{
  u8 buf[128];
  struct sockaddr_in from;
  int fromlen;

  for (;;)
  {
    int n;
    fromlen = sizeof(from);
    n = recvfrom(np.disc_sock, (char *)buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
    if (n <= 0) break;

    if (n >= 6 && !memcmp(buf, "FBNP?", 5) && buf[5] == NP_PROTO)
    {
      u8 reply[96];
      char name[32] = "", game[48] = "";
      DWORD nl = sizeof(name);
      const char *title = (np.host && np.host->game_title) ? np.host->game_title() : "";
      int k = 0;

      GetComputerNameA(name, &nl);
      lstrcpynA(game, title ? title : "", sizeof(game));
      gui_utf8_trim(game);

      memcpy(reply, "FBNP!", 5); k = 5;
      reply[k++] = NP_PROTO;
      put_u16(reply + k, (u32)np.port); k += 2;
      reply[k++] = np.code[0] ? 1 : 0;
      memcpy(reply + k, name, 32); k += 32;
      memcpy(reply + k, game, 48); k += 48;
      sendto(np.disc_sock, (const char *)reply, k, 0, (struct sockaddr *)&from, fromlen);
    }
  }
}

void netplay_poll(void)
{
  DWORD now;
  int i;

  if (np.state == NP_IDLE) return;
  now = GetTickCount();

  /* The event is manual-reset: without this it stays signalled after the first packet and every later wait returns at once (a busy
     loop). It is cleared before all the sockets are drained below, so data arriving meanwhile signals it again. */
  if (np.ev) WSAResetEvent(np.ev);

  if (np.role == NP_ROLE_HOST && np.upnp)
  {
    int st = upnp_state();
    if (st != np.upnp_seen)
    {
      np.upnp_seen = st;
      if (st == UPNP_OPEN || st == UPNP_FAILED) say(upnp_message(), 0);
    }
  }

  if (np.role == NP_ROLE_HOST && np.state == NP_LISTEN)
  {
    SOCKET s;

    if (np.disc_sock != INVALID_SOCKET) answer_discovery();

    /* A new guest takes a free place; with none free the connection is turned away. */
    while ((s = accept(np.listen_sock, NULL, NULL)) != INVALID_SOCKET)
    {
      for (i = 0; i < np.nodes - 1 && np.peer[i].used; i++) ;
      if (i < np.nodes - 1) { P = &np.peer[i]; adopt_socket(s); }
      else closesocket(s);
    }
  }

  if (np.state == NP_ACTIVE && np.link_down) service_reconnect(now);
  if (np.state == NP_IDLE) return;

  for (i = 0; i < npeers() && np.state != NP_IDLE; i++)
  {
    P = &np.peer[i];
    if (P->sock != INVALID_SOCKET) pump_socket();
  }
  if (np.state == NP_IDLE) return;

  if (np.state == NP_ACTIVE && !np.link_down)
  {
    host_aggregate();
    if (np.state == NP_IDLE) return;
    for (i = 0; i < npeers(); i++)
    {
      P = &np.peer[i];
      if (P->sock != INVALID_SOCKET && now - P->last_ping >= 1000)
      {
        u8 t[4];
        P->last_ping = now;
        put_u32(t, now);
        send_pkt(PKT_PING, t, 4);
      }
    }
  }

  /* A connection that does not get through its handshake is dropped. (A guest that is through waits for the host and the others as long as it takes.) */
  for (i = 0; i < npeers() && np.state != NP_ACTIVE && np.state != NP_IDLE; i++)
  {
    P = &np.peer[i];
    if (P->sock != INVALID_SOCKET && P->hs_stage < 2 && (int)(now - P->hs_start) > NP_HS_TIMEOUT_MS) fail("The connection attempt timed out.", 0);
  }
}

/****************************************************************************
 * Host / join
 ****************************************************************************/

void netplay_init(const np_host_t *host)
{
  int i;

  memset(&np, 0, sizeof(np));
  np.host = host;
  np.listen_sock = np.disc_sock = INVALID_SOCKET;
  for (i = 0; i < NP_MAX_NODES - 1; i++)
  {
    np.peer[i].sock = np.peer[i].rc_sock = INVALID_SOCKET;
    np.peer[i].tx = (u8 *)malloc(NP_TX_MAX);
  }
  P = &np.peer[0];
}

void netplay_shutdown(void)
{
  int i;

  if (np.state != NP_IDLE) netplay_disconnect(NULL);
  upnp_close();
  for (i = 0; i < NP_MAX_NODES - 1; i++) { free(np.peer[i].tx); np.peer[i].tx = NULL; }
  if (np.wsa_ready) { WSACleanup(); np.wsa_ready = 0; }
}

static int preflight_local(char *err, int err_len)
{
  char msg[200];

  if (np.state != NP_IDLE)
  {
    set_err(err, err_len, "Netplay is already running. Stop it first.");
    return 0;
  }
  if (np.host && np.host->preflight && !np.host->preflight(msg, sizeof(msg)))
  {
    set_err(err, err_len, msg);
    return 0;
  }
  if (!wsa_start())
  {
    set_err(err, err_len, "Windows networking could not be started.");
    return 0;
  }
  return 1;
}

int netplay_host(int port, const char *code, int delay, int nodes, char *err, int err_len)
{
  struct sockaddr_in a;
  BOOL yes = TRUE;
  u_long nb = 1;

  u8 probe[16];

  if (!preflight_local(err, err_len)) return 0;
  if (!fill_random(probe, sizeof(probe))) { set_err(err, err_len, NP_NO_RANDOM_MSG); return 0; }
  if (port < 1024 || port > 65535) { set_err(err, err_len, "Choose a port between 1024 and 65535."); return 0; }
  if (delay < 1) delay = 1;
  if (delay > 8) delay = 8;
  if (nodes < 2) nodes = 2;
  if (nodes > NP_MAX_NODES) nodes = NP_MAX_NODES;

  np.listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (np.listen_sock == INVALID_SOCKET) { set_err(err, err_len, "Could not create a network socket."); return 0; }

  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons((u_short)port);

  if (bind(np.listen_sock, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(np.listen_sock, 4) != 0)
  {
    close_sock(&np.listen_sock);
    set_err(err, err_len, "Could not listen on that port (is another program, or another copy of this one, using it?).");
    return 0;
  }
  ioctlsocket(np.listen_sock, FIONBIO, &nb);

  /* LAN discovery. Failing to bind this isn't fatal: guests can still type the address. */
  np.disc_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (np.disc_sock != INVALID_SOCKET)
  {
    setsockopt(np.disc_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    a.sin_port = htons(NP_DISC_PORT);
    if (bind(np.disc_sock, (struct sockaddr *)&a, sizeof(a)) != 0) close_sock(&np.disc_sock);
    else ioctlsocket(np.disc_sock, FIONBIO, &nb);
  }

  lstrcpynA(np.code, code ? code : "", sizeof(np.code));
  np.port = port;
  np.delay = delay;
  np.nodes = nodes;
  np.me = 0;
  np.role = NP_ROLE_HOST;
  np.state = NP_LISTEN;
  np.upnp_seen = UPNP_OFF;
  if (np.upnp) upnp_open(port);
  return 1;
}

/* Joining is done in two steps so the window never freezes: netplay_join_start() begins looking the host up and
   connecting on a thread of its own, netplay_join_poll() (from a timer of the Netplay window) says when that is over,
   and only then does the UI thread take the socket over -- everything in `np` is still touched by one thread only. */
static struct
{
  volatile LONG state;        /* 0 idle, 1 connecting, 2 finished */
  volatile LONG cancel;
  char     address[256];
  char     code[32];
  int      port;
  SOCKET   sock;              /* connected, when ok */
  int      ok;
  char     err[200];
} joinjob;

static DWORD WINAPI join_thread(LPVOID arg)
{
  struct addrinfo hints, *res = NULL;
  char portstr[16];
  SOCKET s;
  u_long nb = 1;
  fd_set wfds, efds;
  struct timeval tv;
  int r, so_err = 0, so_len = sizeof(so_err), waited;
  (void)arg;

  joinjob.ok = 0;
  joinjob.sock = INVALID_SOCKET;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  wsprintfA(portstr, "%d", joinjob.port);
  if (getaddrinfo(joinjob.address, portstr, &hints, &res) != 0 || !res)
  {
    lstrcpynA(joinjob.err, "Could not find that address.", sizeof(joinjob.err));
    goto done;
  }

  s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) { freeaddrinfo(res); lstrcpynA(joinjob.err, "Could not create a network socket.", sizeof(joinjob.err)); goto done; }

  ioctlsocket(s, FIONBIO, &nb);
  r = connect(s, res->ai_addr, (int)res->ai_addrlen);
  freeaddrinfo(res);

  if (r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
  {
    r = 0;
    for (waited = 0; waited < 5000 && r == 0 && !joinjob.cancel; waited += 100)       /* up to 5 s, in slices so Cancel is quick */
    {
      FD_ZERO(&wfds); FD_ZERO(&efds);
      FD_SET(s, &wfds); FD_SET(s, &efds);
      tv.tv_sec = 0; tv.tv_usec = 100000;
      r = select(0, NULL, &wfds, &efds, &tv);
    }
    getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &so_len);
    if (joinjob.cancel || r <= 0 || so_err != 0 || FD_ISSET(s, &efds))
    {
      closesocket(s);
      lstrcpynA(joinjob.err, "Could not connect. Check the address and that the host is waiting for a player "
                        "(and that the host's firewall allows this program).", sizeof(joinjob.err));
      goto done;
    }
  }
  else if (r == SOCKET_ERROR)
  {
    closesocket(s);
    lstrcpynA(joinjob.err, "Could not connect to that address.", sizeof(joinjob.err));
    goto done;
  }

  if (joinjob.cancel) closesocket(s);
  else { joinjob.sock = s; joinjob.ok = 1; }

done:
  InterlockedExchange(&joinjob.state, 2);
  return 0;
}

/* Starts joining. Returns 1 when it is under way (then poll), 0 with `err` filled in when it cannot start. */
int netplay_join_start(const char *address, int port, const char *code, char *err, int err_len)
{
  u8 probe[16];
  HANDLE h;

  if (joinjob.state == 1) { set_err(err, err_len, "A connection attempt is already going on. Try again in a moment."); return 0; }
  if (joinjob.state == 2)                                   /* an attempt nobody collected (it was canceled as it finished) */
  {
    if (joinjob.ok) closesocket(joinjob.sock);
    joinjob.ok = 0;
    InterlockedExchange(&joinjob.state, 0);
  }
  if (!preflight_local(err, err_len)) return 0;
  if (!fill_random(probe, sizeof(probe))) { set_err(err, err_len, NP_NO_RANDOM_MSG); return 0; }   /* before connecting */
  if (!address || !address[0]) { set_err(err, err_len, "Enter the host's address."); return 0; }
  if (port < 1 || port > 65535) { set_err(err, err_len, "Enter a valid port."); return 0; }

  lstrcpynA(joinjob.address, address, sizeof(joinjob.address));
  lstrcpynA(joinjob.code, code ? code : "", sizeof(joinjob.code));
  joinjob.port = port;
  joinjob.cancel = 0;
  joinjob.err[0] = '\0';
  InterlockedExchange(&joinjob.state, 1);
  h = CreateThread(NULL, 0, join_thread, NULL, 0, NULL);
  if (!h) { InterlockedExchange(&joinjob.state, 0); set_err(err, err_len, "Could not start the connection."); return 0; }
  CloseHandle(h);
  return 1;
}

/* 0 still connecting, 1 connected and joined (the handshake goes on in the background), -1 failed (`err` says why). */
int netplay_join_poll(char *err, int err_len)
{
  u8 hello[17];

  if (joinjob.state == 1) return 0;
  if (joinjob.state == 0) { set_err(err, err_len, "Not connecting."); return -1; }

  InterlockedExchange(&joinjob.state, 0);
  if (!joinjob.ok || joinjob.sock == INVALID_SOCKET)
  {
    set_err(err, err_len, joinjob.err[0] ? joinjob.err : "Could not connect.");
    return -1;
  }

  lstrcpynA(np.code, joinjob.code, sizeof(np.code));
  lstrcpynA(np.join_addr, joinjob.address, sizeof(np.join_addr));
  np.role = NP_ROLE_GUEST;
  np.port = joinjob.port;
  np.nodes = 0;
  np.me = 0;
  P = &np.peer[0];
  adopt_socket(joinjob.sock);
  joinjob.sock = INVALID_SOCKET;
  joinjob.ok = 0;

  if (!fill_random(P->nonce_g, 16))
  {
    /* Nothing has been sent yet: undo the connection and say why. */
    teardown();
    np.state = NP_IDLE;
    np.role = NP_ROLE_NONE;
    set_err(err, err_len, NP_NO_RANDOM_MSG);
    return -1;
  }
  hello[0] = NP_PROTO;
  memcpy(hello + 1, P->nonce_g, 16);
  send_pkt(PKT_HELLO, hello, 17);
  return 1;
}

/* Gives up a connection attempt that is still going (the thread ends it and closes its socket). */
void netplay_join_cancel(void)
{
  joinjob.cancel = 1;
}

/****************************************************************************
 * LAN discovery (guest side)
 ****************************************************************************/

static void discovery_send(SOCKET s, const char *ip)
{
  struct sockaddr_in to;
  u8 q[6];

  memcpy(q, "FBNP?", 5);
  q[5] = NP_PROTO;
  memset(&to, 0, sizeof(to));
  to.sin_family = AF_INET;
  to.sin_port = htons(NP_DISC_PORT);
  to.sin_addr.s_addr = inet_addr(ip);
  sendto(s, (const char *)q, 6, 0, (struct sockaddr *)&to, sizeof(to));
}

int netplay_discover(np_found *out, int max)
{
  SOCKET s;
  BOOL yes = TRUE;
  u_long nb = 1;
  DWORD start;
  int count = 0;
  char name[128];
  struct hostent *he;

  if (!wsa_start() || max <= 0) return 0;

  s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return 0;
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&yes, sizeof(yes));
  ioctlsocket(s, FIONBIO, &nb);

  discovery_send(s, "255.255.255.255");
  discovery_send(s, "127.0.0.1");

  /* Directed broadcasts for each local /24, since the global one only leaves by one adapter. */
  if (gethostname(name, sizeof(name)) == 0 && (he = gethostbyname(name)) != NULL && he->h_addrtype == AF_INET)
  {
    int i;
    for (i = 0; he->h_addr_list[i]; i++)
    {
      struct in_addr a;
      char ip[24];
      memcpy(&a, he->h_addr_list[i], sizeof(a));
      wsprintfA(ip, "%d.%d.%d.255", a.S_un.S_un_b.s_b1, a.S_un.S_un_b.s_b2, a.S_un.S_un_b.s_b3);
      discovery_send(s, ip);
    }
  }

  start = GetTickCount();
  while (GetTickCount() - start < 700 && count < max)
  {
    fd_set rf;
    struct timeval tv;
    u8 buf[128];
    struct sockaddr_in from;
    int fromlen = sizeof(from), n;

    FD_ZERO(&rf); FD_SET(s, &rf);
    tv.tv_sec = 0; tv.tv_usec = 50000;
    if (select(0, &rf, NULL, NULL, &tv) <= 0) continue;

    n = recvfrom(s, (char *)buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
    if (n >= 5 + 1 + 2 + 1 + 32 + 48 && !memcmp(buf, "FBNP!", 5) && buf[5] == NP_PROTO)
    {
      np_found f;
      int i, dup = 0;

      memset(&f, 0, sizeof(f));
      lstrcpynA(f.addr, inet_ntoa(from.sin_addr), sizeof(f.addr));
      f.port = get_u16(buf + 6);
      f.needs_code = buf[8];
      memcpy(f.name, buf + 9, 31);
      memcpy(f.game, buf + 41, 47);

      for (i = 0; i < count; i++)
        if (out[i].port == f.port &&
            (!lstrcmpA(out[i].addr, f.addr) ||
             (!lstrcmpA(out[i].name, f.name) && !lstrcmpA(out[i].game, f.game)))) dup = 1;
      if (!dup) out[count++] = f;
    }
  }

  closesocket(s);
  return count;
}

/****************************************************************************
 * Lockstep
 ****************************************************************************/

int netplay_state(void)   { return np.state; }
int netplay_active(void)  { return np.state == NP_ACTIVE; }

static int cur_ping(void)         /* the slowest round trip of this PC's connections */
{
  int i, m = 0;

  for (i = 0; i < npeers(); i++) if (np.peer[i].ping_ms > m) m = np.peer[i].ping_ms;
  return m;
}

/* The delay (in frames) that covers the one-way trip plus a little jitter at 60 frames a second, 1 to 4. */
int netplay_suggested_delay(void)
{
  int d = (cur_ping() / 2 + 5 + 16) / 17;
  return d < 1 ? 1 : (d > 4 ? 4 : d);
}

HANDLE netplay_wait_handle(void)
{
  return (np.state != NP_IDLE) ? (HANDLE)np.ev : NULL;
}

int netplay_frame_ready(void)
{
  DWORD now;

  if (np.state != NP_ACTIVE || np.link_down) return 0;

  host_aggregate();
  if (np.state != NP_ACTIVE || np.link_down) return 0;

  if (np.frame < np.a_next)
  {
    np.waiting = 0;
    return 1;
  }

  now = GetTickCount();
  if (!np.waiting) { np.waiting = 1; np.wait_since = now; }
  else if (now - np.wait_since > NP_RUN_TIMEOUT_MS)
  {
    fail("A player stopped responding, so the session was ended.", 1);
  }
  return 0;
}

void netplay_frame_begin(void)
{
  np.in_frame = 1;
  np.input_done = 0;
}

void netplay_set_upnp(int on)
{
  np.upnp = on ? 1 : 0;
}

int netplay_node_count(void)
{
  return np.state == NP_ACTIVE ? np.nodes : 0;
}

int netplay_node(void)
{
  return np.state == NP_ACTIVE ? np.me : 0;
}

void netplay_apply_input(unsigned short pad[4], const unsigned char *x_local, unsigned char x_out[4][NP_XTRA])
{
  const np_agg *a;
  int n;

  if (np.state != NP_ACTIVE || !np.in_frame) return;

  if (!np.input_done)
  {
    u8 pkt[8 + NP_XTRA];
    u32 f = np.frame;
    u32 local = (u32)pad[0] | ((u32)pad[1] << 16);       /* this PC's own Player 1 and Player 2 controls */
    np_slot *mine = &np.L[(f + (u32)np.delay) % NP_RING];

    mine->pads = local;
    memcpy(mine->x, x_local, NP_XTRA);
    np.sent_next = f + (u32)np.delay + 1;
    if (np.role == NP_ROLE_GUEST)
    {
      put_u32(pkt, f + (u32)np.delay);
      put_u32(pkt + 4, local);
      memcpy(pkt + 8, x_local, NP_XTRA);
      /* A send that fails starts the reconnect, but this frame still gets its input: the host is sent the missing input again once
         the connection is back. */
      if (!send_to(&np.peer[0], PKT_INPUT, pkt, 8 + NP_XTRA) && !np.link_down) { P = &np.peer[0]; conn_lost("Lost the connection to the host.", 1); }
    }
    else host_aggregate();
    np.input_done = 1;
  }

  /* Two PCs: two players on each (the host's are Players 1 and 3, the guest's 2 and 4). More PCs: one player each (Player n+1). */
  a = &np.A[np.frame % NP_RING];
  memset(pad, 0, 4 * sizeof(pad[0]));
  memset(x_out, 0, 4 * NP_XTRA);
  for (n = 0; n < np.nodes; n++)
  {
    pad[n] = (unsigned short)(a->s[n].pads & 0xFFFF);
    if (np.nodes == 2) pad[n + 2] = (unsigned short)(a->s[n].pads >> 16);
    memcpy(x_out[n], a->s[n].x, NP_XTRA);
  }
}

void netplay_frame_end(void)
{
  if (np.state != NP_ACTIVE) return;

  np.in_frame = 0;

  if ((np.frame % NP_HASH_INTERVAL) == NP_HASH_INTERVAL - 1 && np.host && np.host->state_hash)
  {
    u64 h = np.host->state_hash();
    int slot = (int)((np.frame / NP_HASH_INTERVAL) % NP_HASH_SLOTS);
    u8 pkt[12];

    np.my_frame[slot] = np.frame;
    np.my_hash[slot] = h;
    np.my_have[slot] = 1;

    put_u32(pkt, np.frame);
    put_u32(pkt + 4, (u32)h);
    put_u32(pkt + 8, (u32)(h >> 32));
    if (np.role == NP_ROLE_GUEST) send_to(&np.peer[0], PKT_HASH, pkt, 12);
    else
    {
      int i;
      for (i = 0; i < np.nodes - 1 && np.state == NP_ACTIVE; i++) compare_hash_slot(&np.peer[i], slot);
    }
    if (np.state != NP_ACTIVE) return;
  }

  np.frame++;
}

const char *netplay_status_text(void)
{
  switch (np.state)
  {
    case NP_LISTEN:
    {
      int i, n = 0;

      for (i = 0; i < np.nodes - 1; i++) n += np.peer[i].ready;
      wsprintfA(np.status, "Netplay: waiting for players (%d of %d here) on port %d%s", n + 1, np.nodes, np.port,
                np.upnp ? (upnp_state() == UPNP_OPEN ? " (router port open)" : (upnp_state() == UPNP_WORKING ? " (opening the router port...)" :
                           (upnp_state() == UPNP_FAILED ? " (router port not opened)" : ""))) : "");
      break;
    }
    case NP_HANDSHAKE:
      FBN_CPY(np.status, P && P->hs_stage >= 2 ? "Netplay: connected, waiting for the other players..." : "Netplay: connecting...");
      break;
    case NP_ACTIVE:
    {
      char who[80];
      int ping = cur_ping();

      player_label(who);
      if (np.link_down)
        wsprintfA(np.status, "Netplay: connection lost, trying to get it back (%d s)...", (int)((GetTickCount() - np.link_since) / 1000));
      else if (ping)
        wsprintfA(np.status, "Netplay: %s, delay %d, ping %d ms%s%s", who, np.delay, ping,
                  netplay_suggested_delay() != np.delay ? (netplay_suggested_delay() > np.delay ? " (a higher delay is suggested)" : " (a lower delay would do)") : "",
                  np.waiting ? " (waiting for the other players)" : "");
      else
        wsprintfA(np.status, "Netplay: %s, delay %d%s", who, np.delay, np.waiting ? " (waiting for the other players)" : "");
      break;
    }
    default:
      np.status[0] = '\0';
      break;
  }
  return np.status;
}

#ifdef NP_TEST
/* Test only (tools/nettest builds with -DNP_TEST): cuts the connection like a cable pulled out, on this side. */
void netplay_test_drop(void)
{
  if (np.state != NP_ACTIVE || np.nodes != 2) return;
  P = &np.peer[0];
  start_reconnect();
}
#endif
