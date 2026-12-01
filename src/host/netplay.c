// Online play: delay-based lockstep over UDP.
//
// Star topology: guests talk only to the host. Every vblank N, each machine puts its controls
// for vblank N + D in a buffer and sends everything the host hasn't acknowledged yet (packets
// repeat unacknowledged frames, so a lost packet costs nothing once the next arrives). The host
// merges all players' inputs for a vblank as soon as it has them and sends merged frames back
// the same way. A machine runs vblank N once it has merged frame N.
//
// Packets (little endian): u32 magic "NBAN", u8 type, then the type's fields (see the senders).
// Every 120 vblanks each machine hashes main RAM; guests send theirs to the host and the host
// sends its own to the guests. A mismatch means the machines no longer agree (a desync).
//
// Lobby (optional, tools/lobby/nbalobby.c): the host registers and gets a room code; a guest looks
// the code up and learns the host's addresses (as the lobby sees it, and on its own network),
// and the host learns the guest's. Both then send PUNCH packets to each other, which opens their
// routers' NAT mappings; the first answer gives the guest the host's address and the usual HELLO
// follows. If no punch gets through, the guest talks to the host through the lobby's relay: the
// same packets, wrapped (xmit). The lockstep protocol doesn't know the difference.
//
// Testing: NBA_NET_DROP=percent drops sent packets, NBA_NET_LAG=ms delays them,
// NBA_NET_NO_PUNCH=1 makes a guest ignore punch answers (so it falls back to the relay),
// NBA_NET_START_AFTER=seconds starts a waiting room (--wait-start) that long after someone joins.
#include "netplay.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL3/SDL.h>

#include "../../runtime/src/statehash.h"
#include "net_udp.h"
#include "recomp.h"

#define MAGIC 0x4E41424Eu /* "NBAN" */
#define RING 512u
#define MAX_GUESTS 3
#define MAX_BATCH 40      /* frames per packet */
#define HASH_EVERY 120
#define TIMEOUT_NS 8000000000ull
#define FRAME_MS (1000.0 / 57.0)

enum { P_HELLO = 1, P_WELCOME, P_REJECT, P_SESSION, P_SESSION_ACK, P_INPUT, P_FRAMES, P_PING, P_PONG, P_HASH, P_PAUSE, P_BYE, P_ROSTER };

typedef struct {
  int used, alive;
  NetAddr addr;
  char name[16];
  float aspect;
  int nslots;
  int slot[4];           /* cabinet slots (0-3) this machine plays, in controller order */
  uint64_t heard_ns;     /* last packet from it */
  uint64_t sent_ns;
  uint64_t ping_ns;
  double rtt;            /* ms, smoothed */
  int rtt_n;
  int paused;
  int session_acked;
  int nrec;
  uint8_t rec[4][76];
  /* host side, per guest */
  uint32_t have_input;   /* its inputs for frames [0, have_input) are known */
  uint16_t input[RING][4];
  uint32_t acked;        /* it has merged frames [0, acked) */
} Peer;

static struct {
  int started, active, hosting, sock;
  NetConfig cfg;
  NetSession s;
  Peer peer[MAX_GUESTS]; /* host: the guests; guest: peer[0] is the host */
  int npeers;
  int delay;
  int nslots, slot[4];   /* this machine's slots, in controller order */
  uint16_t local[RING][4];
  uint32_t local_have;
  uint16_t merged[RING][4];
  uint32_t merged_have;
  uint32_t acked_by_host; /* guest: the host has our inputs for [0, acked_by_host) */
  uint64_t my_hash[16], their_hash[16];
  uint32_t my_hash_f[16], their_hash_f[16];
  int desync;
  char paused_by[16];     /* guest: who has the game paused, from the host */
  int paused_here;
  NetPumpFn pump;
  NetStatusFn status;
  char summary[128];
  /* time spent waiting for the others' inputs (logged now and then, and at the end) */
  uint64_t wait_ns, wait_worst_ns, wait_ns_all;
  uint32_t stalls, stalls_all, stat_from;
  uint64_t wait_untaken;
  /* the waiting room (netplay_start) */
  int connecting, start_requested, starting;
  char status_text[160];
  char wait_addr[64];     /* host: an address to give out; guest: what we join */
  int roster_known, roster_n, roster_you;
  struct { char name[16]; uint8_t slots; int ping_ms; } roster[4];
  /* test impairment */
  int drop_pct, lag_ms;
  uint32_t rng;
} N;

/* ---- byte packing ---- */
typedef struct { uint8_t b[1400]; int n; } Pkt;
static void w8(Pkt* p, uint32_t v) { p->b[p->n++] = (uint8_t)v; }
static void w16(Pkt* p, uint32_t v) { w8(p, v & 0xFF), w8(p, v >> 8 & 0xFF); }
static void w32(Pkt* p, uint32_t v) { w16(p, v & 0xFFFF), w16(p, v >> 16); }
static void w64(Pkt* p, uint64_t v) { w32(p, (uint32_t)v), w32(p, (uint32_t)(v >> 32)); }
static void wf(Pkt* p, float f) { uint32_t v; memcpy(&v, &f, 4); w32(p, v); }
static void wstr(Pkt* p, const char* s, int n) { for (int i = 0; i < n; ++i) w8(p, (uint8_t)(s && i < (int)strlen(s) ? s[i] : 0)); }
static void begin(Pkt* p, int type) { p->n = 0; w32(p, MAGIC); w8(p, (uint32_t)type); }

typedef struct { const uint8_t* b; int n, i, bad; } Rd;
static uint32_t r8(Rd* r) { if (r->i + 1 > r->n) { r->bad = 1; return 0; } return r->b[r->i++]; }
static uint32_t r16(Rd* r) { const uint32_t a = r8(r); return a | r8(r) << 8; }
static uint32_t r32(Rd* r) { const uint32_t a = r16(r); return a | r16(r) << 16; }
static uint64_t r64(Rd* r) { const uint64_t a = r32(r); return a | (uint64_t)r32(r) << 32; }
static float rf(Rd* r) { const uint32_t v = r32(r); float f; memcpy(&f, &v, 4); return f; }
static void rstr(Rd* r, char* out, int n) { for (int i = 0; i < n; ++i) out[i] = (char)r8(r); out[n - 1] = 0; }

/* ---- lobby: room codes, hole punching and the relay ---- */
#define LOBBY_MAGIC 0x4C41424Eu /* "NBAL" */
#define LOBBY_VERSION 1
#define MAX_RELAYED 8
#define MAX_PUNCH 8
#define PUNCH_NS 3000000000ull /* guest: no answer to punches for this long -> use the relay */
enum { L_REGISTER = 1, L_ROOM, L_LOOKUP, L_PEER, L_GUEST, L_ERROR, L_RELAY, L_RELAYED, L_CLOSE, L_PUNCH, L_PUNCH_ACK, L_LIST, L_ROOMS };

static struct {
  int on;                 /* a lobby is configured and its address known */
  NetAddr addr;
  NetAddr local;          /* our own address on our network, and our port */
  char code[NETPLAY_CODE_LEN + 1]; /* host: our room code ("" until the lobby answers) */
  uint32_t token, room;
  uint64_t reg_ns;
  int open_sent;          /* host: the "open" flag last registered */
  int machines_sent;      /* host: the machine count last registered */
  char error[80];         /* the lobby's last error */
  int failed;             /* guest: the lobby said no */
  int warned;
  /* guest */
  int have_peer;
  NetAddr cand[2];        /* the host as the lobby sees it, and on its own network */
  int ncand;
  int punched;
  NetAddr punched_addr;
  int no_punch;
  /* host: guests to punch towards */
  struct { NetAddr a[2]; int n; uint64_t until, last; } punch[MAX_PUNCH];
  int npunch;
  /* machines we reach through the relay */
  NetAddr relayed[MAX_RELAYED];
  int nrelayed;
} L;

static void waddr(Pkt* p, const NetAddr* a) {
  const uint8_t* b = (const uint8_t*)&a->ip;
  for (int i = 0; i < 4; ++i) w8(p, b[i]);
  w16(p, a->port);
}
static NetAddr raddr(Rd* r) {
  NetAddr a;
  uint8_t* b = (uint8_t*)&a.ip;
  for (int i = 0; i < 4; ++i) b[i] = (uint8_t)r8(r);
  a.port = (uint16_t)r16(r);
  return a;
}
static void lbegin(Pkt* p, int type) { p->n = 0; w32(p, LOBBY_MAGIC); w8(p, (uint32_t)type); }
/* REGISTER and LOOKUP are padded to at least the size of any answer, so the lobby can't be used
   to amplify traffic towards a forged source address */
#define LOBBY_REQUEST_MIN 72
static void lpad(Pkt* p) { while (p->n < LOBBY_REQUEST_MIN) w8(p, 0); }

static int is_relayed(const NetAddr* a) {
  for (int i = 0; i < L.nrelayed; ++i)
    if (net_addr_equal(&L.relayed[i], a)) return 1;
  return 0;
}

static void relay_add(const NetAddr* a) {
  if (is_relayed(a) || L.nrelayed >= MAX_RELAYED) return;
  L.relayed[L.nrelayed++] = *a;
  char s[64];
  net_addr_str(a, s, sizeof s);
  fprintf(stderr, "netplay: talking to %s through the lobby's relay\n", s);
}

/* every game packet goes out here: straight to the machine, or wrapped for the lobby's relay */
static void xmit(const NetAddr* to, const uint8_t* b, int n) {
  if (L.on && is_relayed(to) && n <= 1400 - 15) {
    Pkt k;
    lbegin(&k, L_RELAY);
    w32(&k, L.room);
    waddr(&k, to);
    memcpy(k.b + k.n, b, (size_t)n);
    k.n += n;
    net_send(N.sock, &L.addr, k.b, k.n);
    return;
  }
  net_send(N.sock, to, b, n);
}

/* ---- sending, with optional simulated loss and lag ---- */
typedef struct { uint64_t at; NetAddr to; int n; uint8_t b[1400]; } Delayed;
static Delayed g_delayed[256];
static int g_ndelayed;

static uint32_t rnd(void) { N.rng = N.rng * 1664525u + 1013904223u; return N.rng >> 8; }

static void send_raw(const NetAddr* to, const Pkt* p) {
  if (N.drop_pct && (int)(rnd() % 100) < N.drop_pct) return;
  if (N.lag_ms && g_ndelayed < 256) {
    Delayed* d = &g_delayed[g_ndelayed++];
    d->at = SDL_GetTicksNS() + (uint64_t)N.lag_ms * 1000000ull;
    d->to = *to, d->n = p->n;
    memcpy(d->b, p->b, (size_t)p->n);
    return;
  }
  xmit(to, p->b, p->n);
}

static void flush_delayed(void) {
  const uint64_t now = SDL_GetTicksNS();
  int k = 0;
  for (int i = 0; i < g_ndelayed; ++i) {
    if (g_delayed[i].at <= now) xmit(&g_delayed[i].to, g_delayed[i].b, g_delayed[i].n);
    else g_delayed[k++] = g_delayed[i];
  }
  g_ndelayed = k;
}

static void send_to(Peer* p, const Pkt* k) { send_raw(&p->addr, k); p->sent_ns = SDL_GetTicksNS(); }

static void send_simple(Peer* p, int type) { Pkt k; begin(&k, type); send_to(p, &k); }

static void send_ping(Peer* p) {
  Pkt k;
  begin(&k, P_PING);
  w64(&k, SDL_GetTicksNS());
  send_to(p, &k);
  p->ping_ns = SDL_GetTicksNS();
}

static void send_reject(const NetAddr* to, const char* why) {
  Pkt k;
  begin(&k, P_REJECT);
  wstr(&k, why, 64);
  send_raw(to, &k);
}

static void send_session(Peer* p) {
  Pkt k;
  begin(&k, P_SESSION);
  w64(&k, (uint64_t)N.s.clock);
  w16(&k, N.s.dip);
  wf(&k, N.s.aspect);
  w8(&k, (uint32_t)N.s.delay);
  w8(&k, N.s.human_slots);
  uint8_t mine = 0;
  for (int i = 0; i < p->nslots; ++i) mine |= (uint8_t)(1u << p->slot[i]);
  w8(&k, mine);
  for (int i = 0; i < 4; ++i) wstr(&k, N.s.names[i], 16);
  w8(&k, (uint32_t)N.s.have_adj);
  if (N.s.have_adj)
    for (int i = 0; i < 404; ++i) w8(&k, N.s.adj[i]);
  w8(&k, (uint32_t)N.s.nrec);
  for (int r = 0; r < N.s.nrec; ++r) {
    w8(&k, N.s.rec_slot[r]);
    for (int i = 0; i < 76; ++i) w8(&k, N.s.rec[r][i]);
  }
  send_to(p, &k);
}

/* guest -> host: our unacknowledged inputs */
static void send_inputs(void) {
  Peer* h = &N.peer[0];
  Pkt k;
  begin(&k, P_INPUT);
  w32(&k, N.merged_have);
  const uint32_t first = N.acked_by_host;
  uint32_t n = N.local_have - first;
  if (n > MAX_BATCH) n = MAX_BATCH;
  w32(&k, first);
  w8(&k, n);
  w8(&k, (uint32_t)N.nslots);
  for (uint32_t f = first; f < first + n; ++f)
    for (int s = 0; s < N.nslots; ++s) w16(&k, N.local[f % RING][s]);
  send_to(h, &k);
}

/* host -> guest: merged frames it hasn't acknowledged, and our ack of its inputs */
static void send_frames(Peer* p) {
  Pkt k;
  begin(&k, P_FRAMES);
  w32(&k, p->have_input);
  const uint32_t first = p->acked;
  uint32_t n = N.merged_have - first;
  if (n > MAX_BATCH) n = MAX_BATCH;
  w32(&k, first);
  w8(&k, n);
  for (uint32_t f = first; f < first + n; ++f)
    for (int s = 0; s < 4; ++s) w16(&k, N.merged[f % RING][s]);
  /* who has the game paused (empty: nobody) */
  const char* who = N.paused_here ? N.cfg.name : "";
  for (int i = 0; i < N.npeers; ++i)
    if (N.peer[i].alive && N.peer[i].paused) who = N.peer[i].name;
  wstr(&k, who, 16);
  send_to(p, &k);
}

static void send_hash(Peer* p, uint32_t frame, uint64_t h) {
  Pkt k;
  begin(&k, P_HASH);
  w32(&k, frame);
  w64(&k, h);
  send_to(p, &k);
}

/* ---- state ---- */
static void set_status(const char* fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  snprintf(N.status_text, sizeof N.status_text, "%s", buf);
  if (N.status) N.status(buf);
}

static void check_hash(uint32_t frame) {
  const int i = (int)(frame / HASH_EVERY % 16);
  if (N.my_hash_f[i] != frame || N.their_hash_f[i] != frame || N.desync) return;
  if (N.my_hash[i] != N.their_hash[i]) {
    N.desync = 1;
    fprintf(stderr, "netplay: DESYNC at vblank %u: the machines no longer agree (RAM hash %016llx here, %016llx there)\n",
            frame, (unsigned long long)N.my_hash[i], (unsigned long long)N.their_hash[i]);
  }
}

static void rtt_sample(Peer* p, uint64_t sent) {
  const double ms = (SDL_GetTicksNS() - sent) / 1e6;
  p->rtt = p->rtt_n ? p->rtt * 0.8 + ms * 0.2 : ms;
  p->rtt_n++;
}

static Peer* peer_by_addr(const NetAddr* a) {
  for (int i = 0; i < N.npeers; ++i)
    if (N.peer[i].used && net_addr_equal(&N.peer[i].addr, a)) return &N.peer[i];
  return NULL;
}

static void drop_peer(Peer* p, const char* why) {
  if (!p->alive) return;
  p->alive = 0;
  fprintf(stderr, "netplay: %s %s\n", p->name[0] ? p->name : "a player", why);
  if (!N.hosting) {
    if (N.connecting) { set_status("The host %s", !strcmp(why, "left the game") ? "closed the room" : why); return; }
    fprintf(stderr, "netplay: lost the host; carrying on offline\n");
    N.active = 0;
    set_status("");
    return;
  }
  int any = 0;
  for (int i = 0; i < N.npeers; ++i) any |= N.peer[i].alive;
  if (!any && !N.connecting) {
    fprintf(stderr, "netplay: everyone left; carrying on offline\n");
    N.active = 0;
    set_status("");
  }
}

/* host: assign slots to a new guest */
static int take_slots(Peer* p, int want, int count) {
  uint8_t used = 0;
  for (int i = 0; i < N.nslots; ++i) used |= (uint8_t)(1u << N.slot[i]);
  for (int i = 0; i < N.npeers; ++i)
    if (N.peer[i].used && &N.peer[i] != p)
      for (int k = 0; k < N.peer[i].nslots; ++k) used |= (uint8_t)(1u << N.peer[i].slot[k]);
  p->nslots = 0;
  if (want >= 1 && want <= 4 && !(used & (1u << (want - 1)))) {
    p->slot[p->nslots++] = want - 1;
    used |= (uint8_t)(1u << (want - 1));
  }
  for (int s = 0; s < 4 && p->nslots < count; ++s)
    if (!(used & (1u << s))) { p->slot[p->nslots++] = s; used |= (uint8_t)(1u << s); }
  return p->nslots;
}

static void handle_packet(const NetAddr* from, const uint8_t* b, int n) {
  Rd r = {b, n, 0, 0};
  if (r32(&r) != MAGIC) return;
  const int type = (int)r8(&r);
  Peer* p = peer_by_addr(from);
  if (p) p->heard_ns = SDL_GetTicksNS();
  switch (type) {
    case P_HELLO: {
      if (!N.hosting) return;
      const uint32_t proto = r8(&r), locals = r8(&r), want = r8(&r);
      const uint64_t build = r64(&r);
      const float aspect = rf(&r);
      char name[16];
      rstr(&r, name, 16);
      uint8_t recs[4][76];
      const uint32_t nrec = r8(&r);
      for (uint32_t k = 0; k < nrec && k < 4; ++k)
        for (int i = 0; i < 76; ++i) recs[k][i] = (uint8_t)r8(&r);
      if (r.bad) return;
      if (proto != NETPLAY_PROTOCOL) { send_reject(from, "different netplay version: update the game"); return; }
      if (build != N.cfg.build) { send_reject(from, "different game build: both players need the same version"); return; }
      if (!p) {
        if (N.active || N.npeers >= N.cfg.guests) { send_reject(from, "the game is full or already started"); return; }
        p = &N.peer[N.npeers];
        memset(p, 0, sizeof *p);
        p->used = p->alive = 1;
        p->addr = *from;
        p->heard_ns = SDL_GetTicksNS();
        snprintf(p->name, sizeof p->name, "%s", name[0] ? name : "Player");
        p->aspect = aspect;
        p->nrec = nrec > 4 ? 4 : (int)nrec;
        memcpy(p->rec, recs, sizeof recs);
        if (take_slots(p, (int)want, locals ? (int)locals : 1) == 0) { p->used = 0; send_reject(from, "no free player slot"); return; }
        N.npeers++;
        char a[64];
        net_addr_str(from, a, sizeof a);
        fprintf(stderr, "netplay: %s joined from %s\n", p->name, a);
      }
      Pkt k;
      begin(&k, P_WELCOME);
      uint8_t mask = 0;
      for (int i = 0; i < p->nslots; ++i) mask |= (uint8_t)(1u << p->slot[i]);
      w8(&k, mask);
      send_to(p, &k);
      return;
    }
    case P_WELCOME:
      if (!N.hosting && p) { p->session_acked = 1; /* reused as "welcomed" before the session */ }
      return;
    case P_REJECT: {
      char why[64];
      rstr(&r, why, 64);
      if (!N.hosting && p) {
        fprintf(stderr, "netplay: the host refused: %s\n", why);
        set_status("The host refused: %s", why);
        p->alive = 0;
      }
      return;
    }
    case P_SESSION: {
      if (N.hosting || !p) return;
      if (!N.active) {
        N.s.clock = (int64_t)r64(&r);
        N.s.dip = (uint16_t)r16(&r);
        N.s.aspect = rf(&r);
        N.s.delay = (int)r8(&r);
        N.s.human_slots = (uint8_t)r8(&r);
        N.s.my_slots = (uint8_t)r8(&r);
        for (int i = 0; i < 4; ++i) rstr(&r, N.s.names[i], 16);
        N.s.have_adj = (int)r8(&r);
        if (N.s.have_adj)
          for (int i = 0; i < 404; ++i) N.s.adj[i] = (uint8_t)r8(&r);
        N.s.nrec = (int)r8(&r);
        if (N.s.nrec > 4) return;
        for (int k = 0; k < N.s.nrec; ++k) {
          N.s.rec_slot[k] = (uint8_t)r8(&r);
          for (int i = 0; i < 76; ++i) N.s.rec[k][i] = (uint8_t)r8(&r);
        }
        if (r.bad) return;
        N.active = 1; /* netplay_start sees this and returns */
      }
      send_simple(p, P_SESSION_ACK);
      return;
    }
    case P_SESSION_ACK:
      if (N.hosting && p) p->session_acked = 1;
      return;
    case P_INPUT: {
      if (!N.hosting || !p || !p->alive) return;
      const uint32_t ack = r32(&r), first = r32(&r), cnt = r8(&r), ns = r8(&r);
      if (r.bad || (int)ns != p->nslots) return;
      if (ack > p->acked && ack <= N.merged_have) p->acked = ack;
      for (uint32_t f = first; f < first + cnt; ++f) {
        uint16_t v[4] = {0};
        for (uint32_t s = 0; s < ns; ++s) v[s] = (uint16_t)r16(&r);
        if (r.bad) return;
        if (f == p->have_input && f - N.merged_have < RING / 2) {
          memcpy(p->input[f % RING], v, sizeof v);
          p->have_input++;
        }
      }
      return;
    }
    case P_FRAMES: {
      if (N.hosting || !p) return;
      const uint32_t ack = r32(&r), first = r32(&r), cnt = r8(&r);
      if (r.bad) return;
      if (ack > N.acked_by_host && ack <= N.local_have) N.acked_by_host = ack;
      for (uint32_t f = first; f < first + cnt; ++f) {
        uint16_t v[4];
        for (int s = 0; s < 4; ++s) v[s] = (uint16_t)r16(&r);
        if (r.bad) return;
        if (f == N.merged_have) { memcpy(N.merged[f % RING], v, sizeof v); N.merged_have++; }
      }
      rstr(&r, N.paused_by, 16);
      return;
    }
    case P_PING: {
      const uint64_t t = r64(&r);
      if (r.bad) return;
      Pkt k;
      begin(&k, P_PONG);
      w64(&k, t);
      send_raw(from, &k);
      return;
    }
    case P_PONG: {
      const uint64_t t = r64(&r);
      if (!r.bad && p) rtt_sample(p, t);
      return;
    }
    case P_HASH: {
      const uint32_t f = r32(&r);
      const uint64_t h = r64(&r);
      if (r.bad || !p) return;
      const int i = (int)(f / HASH_EVERY % 16);
      N.their_hash[i] = h, N.their_hash_f[i] = f;
      check_hash(f);
      return;
    }
    case P_PAUSE:
      if (p) p->paused = (int)r8(&r);
      return;
    case P_BYE:
      if (p) drop_peer(p, "left the game");
      return;
    case P_ROSTER: { /* guest, in the waiting room: who is in it */
      if (N.hosting || !p || N.active) return;
      const int you = (int)r8(&r), cnt = (int)r8(&r);
      if (cnt > 4) return;
      struct { char name[16]; uint8_t slots; int ping_ms; } ro[4];
      for (int i = 0; i < cnt; ++i) {
        rstr(&r, ro[i].name, 16);
        ro[i].slots = (uint8_t)r8(&r);
        const uint32_t ping = r16(&r);
        ro[i].ping_ms = ping == 0xFFFF ? -1 : (int)ping;
      }
      if (r.bad) return;
      memcpy(N.roster, ro, sizeof ro);
      N.roster_n = cnt, N.roster_you = you, N.roster_known = 1;
      return;
    }
    default: return;
  }
}

/* lobby packets, and punches from other machines */
static void lobby_packet(const NetAddr* from, const uint8_t* b, int n) {
  Rd r = {b, n, 0, 0};
  r32(&r);
  const int type = (int)r8(&r);
  const int from_lobby = L.on && net_addr_equal(from, &L.addr);
  if (type == L_PUNCH || type == L_PUNCH_ACK) {
    if (from_lobby) return;
    if (type == L_PUNCH) { /* answer straight back, never through the relay */
      Pkt k;
      lbegin(&k, L_PUNCH_ACK);
      net_send(N.sock, from, k.b, k.n);
    }
    if (!N.hosting && L.have_peer && !L.punched && !L.no_punch) L.punched = 1, L.punched_addr = *from;
    return;
  }
  if (!from_lobby) return;
  switch (type) {
    case L_ROOM: {
      const uint32_t token = r32(&r), room = r32(&r);
      char code[NETPLAY_CODE_LEN + 1] = {0};
      for (int i = 0; i < NETPLAY_CODE_LEN; ++i) code[i] = (char)r8(&r);
      if (r.bad || !N.hosting) return;
      L.token = token, L.room = room;
      L.error[0] = 0; /* it answers after all */
      if (strcmp(code, L.code)) {
        snprintf(L.code, sizeof L.code, "%s", code);
        fprintf(stderr, "netplay: room code %s: the others join with it\n", L.code);
      }
      return;
    }
    case L_PEER: {
      const uint32_t room = r32(&r);
      const NetAddr pub = raddr(&r), loc = raddr(&r);
      if (r.bad || N.hosting || L.have_peer) return;
      L.room = room;
      L.cand[0] = pub;
      L.ncand = 1;
      if (loc.ip && loc.port && !net_addr_equal(&loc, &pub)) L.cand[L.ncand++] = loc;
      L.have_peer = 1;
      return;
    }
    case L_GUEST: { /* a guest looked our code up: punch towards it for a while */
      const NetAddr pub = raddr(&r), loc = raddr(&r);
      if (r.bad || !N.hosting) return;
      int i = 0;
      while (i < L.npunch && !net_addr_equal(&L.punch[i].a[0], &pub)) ++i;
      if (i == L.npunch) {
        if (L.npunch == MAX_PUNCH) i = 0; /* reuse the oldest */
        else L.npunch++;
      }
      L.punch[i].a[0] = pub;
      L.punch[i].n = 1;
      if (loc.ip && loc.port && !net_addr_equal(&loc, &pub)) L.punch[i].a[L.punch[i].n++] = loc;
      L.punch[i].until = SDL_GetTicksNS() + 5000000000ull;
      L.punch[i].last = 0;
      return;
    }
    case L_ERROR: {
      r8(&r);
      char text[64];
      rstr(&r, text, 64);
      if (r.bad) text[0] = 0;
      snprintf(L.error, sizeof L.error, "%s", text[0] ? text : "it refused");
      if (!N.hosting) L.failed = 1;
      else if (!L.warned) { fprintf(stderr, "netplay: the lobby says: %s (direct joins still work)\n", L.error); L.warned = 1; }
      return;
    }
    case L_RELAYED: { /* a game packet from a machine that talks to us through the relay */
      const NetAddr src = raddr(&r);
      if (r.bad) return;
      relay_add(&src);
      handle_packet(&src, b + r.i, n - r.i);
      return;
    }
    default: return;
  }
}

static void poll_net(void) {
  uint8_t buf[1500];
  NetAddr from;
  int n;
  flush_delayed();
  while ((n = net_recv(N.sock, &from, buf, sizeof buf)) > 0) {
    if (n >= 5 && (buf[0] | buf[1] << 8 | buf[2] << 16 | (uint32_t)buf[3] << 24) == LOBBY_MAGIC) lobby_packet(&from, buf, n);
    else handle_packet(&from, buf, n);
  }
}

/* host: machines in the room, ours included (shown in the room browser) */
static int lobby_machines(void) {
  int n = 1;
  for (int i = 0; i < N.npeers; ++i) n += N.peer[i].alive;
  return n;
}

/* host: keep the room registered (often until the lobby answers), and punch towards new guests */
static void lobby_register(int open) {
  const int machines = lobby_machines();
  Pkt k;
  lbegin(&k, L_REGISTER);
  w8(&k, LOBBY_VERSION);
  w64(&k, N.cfg.build);
  w32(&k, L.token);
  w8(&k, (uint32_t)open);
  waddr(&k, &L.local);
  w8(&k, (uint32_t)(N.cfg.listed != 0));
  w8(&k, (uint32_t)machines);
  wstr(&k, N.cfg.listed ? N.cfg.name : "", 16); /* the lobby gets a name only for a public room */
  lpad(&k);
  net_send(N.sock, &L.addr, k.b, k.n);
  L.reg_ns = SDL_GetTicksNS();
  L.open_sent = open;
  L.machines_sent = machines;
}

static void lobby_tick(int open) {
  if (!L.on || !N.hosting) return;
  const uint64_t now = SDL_GetTicksNS();
  if (open != L.open_sent || (N.cfg.listed && lobby_machines() != L.machines_sent) ||
      now - L.reg_ns > (L.code[0] ? 5000000000ull : 500000000ull))
    lobby_register(open);
  for (int i = 0; i < L.npunch; ++i) {
    if (now > L.punch[i].until || now - L.punch[i].last < 100000000ull) continue;
    Pkt k;
    lbegin(&k, L_PUNCH);
    for (int j = 0; j < L.punch[i].n; ++j) net_send(N.sock, &L.punch[i].a[j], k.b, k.n);
    L.punch[i].last = now;
  }
}

static int lobby_open(void) {
  if (!N.cfg.lobby || !N.cfg.lobby[0]) return 0;
  if (net_resolve(N.cfg.lobby, NETPLAY_LOBBY_PORT, &L.addr) != 0) {
    fprintf(stderr, "netplay: cannot find the lobby server %s\n", N.cfg.lobby);
    return -1;
  }
  uint32_t ip = 0;
  if (net_local_ip(&L.addr, &ip) == 0) L.local.ip = ip;
  const int port = net_local_port(N.sock);
  L.local.port = port > 0 ? (uint16_t)port : 0;
  L.no_punch = getenv("NBA_NET_NO_PUNCH") && atoi(getenv("NBA_NET_NO_PUNCH"));
  L.on = 1;
  return 0;
}

/* guest: find the host by its room code, then reach it directly or through the relay */
static int lobby_join(Peer* h, const char* code) {
  char where[64];
  net_addr_str(&L.addr, where, sizeof where);
  fprintf(stderr, "netplay: looking up room %s at the lobby %s\n", code, where);
  const uint64_t t0 = SDL_GetTicksNS();
  uint64_t last = 0, last_pump = 0, punch_t0 = 0;
  for (;;) {
    poll_net();
    const uint64_t now = SDL_GetTicksNS();
    if (L.failed) {
      fprintf(stderr, "netplay: the lobby says: %s\n", L.error);
      set_status("Lobby: %s", L.error);
      return -1;
    }
    if (!L.have_peer) {
      if (now - last > 500000000ull) {
        Pkt k;
        lbegin(&k, L_LOOKUP);
        w8(&k, LOBBY_VERSION);
        wstr(&k, code, NETPLAY_CODE_LEN);
        w64(&k, N.cfg.build);
        waddr(&k, &L.local);
        lpad(&k);
        net_send(N.sock, &L.addr, k.b, k.n);
        last = now;
      }
      if (now - t0 > 10000000000ull) {
        fprintf(stderr, "netplay: no answer from the lobby %s\n", where);
        set_status("Lobby: no answer from %s", where);
        return -1;
      }
      set_status("Looking up room %s", code);
    } else {
      if (!punch_t0) punch_t0 = now;
      char a[64];
      if (L.punched) {
        h->addr = L.punched_addr;
        net_addr_str(&h->addr, a, sizeof a);
        fprintf(stderr, "netplay: reached the host directly at %s\n", a);
        return 0;
      }
      if (now - punch_t0 > PUNCH_NS) {
        h->addr = L.cand[0];
        fprintf(stderr, "netplay: no direct route to the host\n");
        relay_add(&h->addr);
        return 0;
      }
      if (now - last > 100000000ull) {
        Pkt k;
        lbegin(&k, L_PUNCH);
        for (int i = 0; i < L.ncand; ++i) net_send(N.sock, &L.cand[i], k.b, k.n);
        last = now;
      }
      set_status("Connecting to room %s", code);
    }
    if (now - last_pump > 10000000ull) { if (N.pump) N.pump(); last_pump = now; }
    SDL_Delay(1);
  }
}

int netplay_room_code(const char* s, char* out) {
  static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ"; /* as tools/lobby/nbalobby.c */
  if (!s || strlen(s) != NETPLAY_CODE_LEN) return 0;
  for (int i = 0; i < NETPLAY_CODE_LEN; ++i) {
    const char c = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 32) : s[i];
    if (!strchr(alphabet, c) || !c) return 0;
    out[i] = c;
  }
  out[NETPLAY_CODE_LEN] = 0;
  return 1;
}

/* host: merge every vblank for which all inputs are in */
static int host_merge(void) { /* returns 1 if it merged anything */
  const uint32_t had = N.merged_have;
  for (;;) {
    const uint32_t f = N.merged_have;
    if (f >= N.local_have) return N.merged_have != had;
    for (int i = 0; i < N.npeers; ++i)
      if (N.peer[i].alive && N.peer[i].have_input <= f) return N.merged_have != had;
    uint16_t* m = N.merged[f % RING];
    for (int s = 0; s < 4; ++s) m[s] = INPUT_PLAYER_NEUTRAL;
    for (int k = 0; k < N.nslots; ++k) m[N.slot[k]] = N.local[f % RING][k];
    for (int i = 0; i < N.npeers; ++i)
      if (N.peer[i].alive)
        for (int k = 0; k < N.peer[i].nslots; ++k) m[N.peer[i].slot[k]] = N.peer[i].input[f % RING][k];
    N.merged_have++;
  }
}

static void service(int force_send) {
  poll_net();
  if (!N.active) return;
  const uint64_t now = SDL_GetTicksNS();
  /* the host passes a vblank's inputs on as soon as everyone's are in: every ms counts */
  if (N.hosting && host_merge()) force_send = 1;
  for (int i = 0; i < N.npeers; ++i) {
    Peer* p = &N.peer[i];
    if (!p->alive) continue;
    if (now - p->heard_ns > TIMEOUT_NS && !p->paused) { drop_peer(p, "stopped answering"); if (!N.active) return; continue; }
    if (force_send || now - p->sent_ns > 8000000ull) {
      if (N.hosting) send_frames(p);
      else send_inputs();
      if (N.paused_here) { Pkt k; begin(&k, P_PAUSE); w8(&k, 1); send_to(p, &k); }
    }
    if (now - p->ping_ns > 500000000ull) send_ping(p);
  }
  lobby_tick(0);
}

/* host, in the waiting room: forget machines that left, so their slots and places free up */
static void forget_gone(void) {
  int k = 0;
  for (int i = 0; i < N.npeers; ++i)
    if (N.peer[i].alive) {
      if (k != i) N.peer[k] = N.peer[i];
      ++k;
    }
  for (int i = k; i < N.npeers; ++i) memset(&N.peer[i], 0, sizeof N.peer[i]);
  N.npeers = k;
}

static uint8_t slot_mask(const int* slot, int n) {
  uint8_t m = 0;
  for (int i = 0; i < n; ++i) m |= (uint8_t)(1u << slot[i]);
  return m;
}

/* host: tell each guest who is in the room (the host first) */
static void send_roster(void) {
  for (int to = 0; to < N.npeers; ++to) {
    if (!N.peer[to].alive) continue;
    Pkt k;
    begin(&k, P_ROSTER);
    w8(&k, (uint32_t)(to + 1));
    w8(&k, (uint32_t)(N.npeers + 1));
    wstr(&k, N.cfg.name, 16);
    w8(&k, slot_mask(N.slot, N.nslots));
    w16(&k, 0);
    for (int i = 0; i < N.npeers; ++i) {
      const Peer* p = &N.peer[i];
      wstr(&k, p->name, 16);
      w8(&k, slot_mask(p->slot, p->nslots));
      w16(&k, p->rtt_n ? (uint32_t)(p->rtt < 65000 ? p->rtt + 0.5 : 65000) : 0xFFFFu);
    }
    send_to(&N.peer[to], &k);
  }
}

static int auto_delay(void) {
  double worst = 0;
  for (int i = 0; i < N.npeers; ++i)
    if (N.peer[i].alive && N.peer[i].rtt > worst) worst = N.peer[i].rtt;
  int d = (int)ceil((worst + 6.0) / FRAME_MS);
  return d < 1 ? 1 : d > 15 ? 15 : d;
}

static void begin_lockstep(void) {
  N.delay = N.s.delay;
  /* the first `delay` vblanks have no inputs from anyone: neutral */
  for (uint32_t f = 0; f < (uint32_t)N.delay; ++f)
    for (int s = 0; s < 4; ++s) N.local[f % RING][s] = INPUT_PLAYER_NEUTRAL;
  N.local_have = (uint32_t)N.delay;
  for (int i = 0; i < N.npeers; ++i) {
    Peer* p = &N.peer[i];
    for (uint32_t f = 0; f < (uint32_t)N.delay; ++f)
      for (int s = 0; s < 4; ++s) p->input[f % RING][s] = INPUT_PLAYER_NEUTRAL;
    p->have_input = (uint32_t)N.delay;
    p->acked = 0;
  }
  N.merged_have = 0;
  N.acked_by_host = 0;
  memset(N.my_hash_f, 0xFF, sizeof N.my_hash_f);
  memset(N.their_hash_f, 0xFF, sizeof N.their_hash_f);
}

static void make_summary(void) {
  double rtt = 0;
  for (int i = 0; i < N.npeers; ++i)
    if (N.peer[i].alive && N.peer[i].rtt > rtt) rtt = N.peer[i].rtt;
  char slots[16] = "";
  for (int k = 0; k < N.nslots; ++k) snprintf(slots + strlen(slots), sizeof slots - strlen(slots), "%sP%d", k ? "+" : "", N.slot[k] + 1);
  snprintf(N.summary, sizeof N.summary, "Online: %s, %.0f ms, delay %d%s", slots, rtt, N.delay, N.desync ? ", DESYNC" : "");
}

int netplay_start(const NetConfig* cfg, NetSession* out, NetPumpFn pump, NetStatusFn status) {
  memset(&N, 0, sizeof N);
  memset(&L, 0, sizeof L);
  N.cfg = *cfg;
  N.pump = pump;
  N.status = status;
  N.hosting = cfg->hosting;
  N.rng = (uint32_t)SDL_GetTicksNS() | 1;
  if (getenv("NBA_NET_DROP")) N.drop_pct = atoi(getenv("NBA_NET_DROP"));
  if (getenv("NBA_NET_LAG")) N.lag_ms = atoi(getenv("NBA_NET_LAG"));
  if (N.cfg.wait_start) N.cfg.guests = MAX_GUESTS;
  if (N.cfg.guests < 1) N.cfg.guests = 1;
  if (N.cfg.guests > MAX_GUESTS) N.cfg.guests = MAX_GUESTS;
  if (N.cfg.local_players < 1) N.cfg.local_players = 1;
  if (net_init() != 0) { fprintf(stderr, "netplay: no network\n"); return -1; }
  N.sock = net_open(N.hosting ? cfg->port : 0);
  if (N.sock < 0) { fprintf(stderr, "netplay: cannot open UDP port %u (in use?)\n", N.hosting ? cfg->port : 0); return -1; }
  N.started = 1;
  N.connecting = 1;
  char code[NETPLAY_CODE_LEN + 1] = "";
  const int by_code = !N.hosting && netplay_room_code(cfg->join, code);
  if (by_code && !(cfg->lobby && cfg->lobby[0])) {
    fprintf(stderr, "netplay: %s looks like a room code, but no lobby server is set (--lobby HOST[:PORT])\n", cfg->join);
    set_status("Lobby: none set for room codes");
    return -1;
  }
  if (lobby_open() != 0 && by_code) { set_status("Lobby: cannot find %s", cfg->lobby); return -1; }

  if (N.hosting) {
    /* our own slots */
    Peer me;
    memset(&me, 0, sizeof me);
    N.nslots = 0;
    take_slots(&me, cfg->slot ? cfg->slot : 1, N.cfg.local_players);
    N.nslots = me.nslots;
    memcpy(N.slot, me.slot, sizeof N.slot);
    if (N.cfg.wait_start) fprintf(stderr, "netplay: hosting on UDP port %u: a room for up to %d more machines\n", cfg->port, MAX_GUESTS);
    else fprintf(stderr, "netplay: hosting on UDP port %u, waiting for %d player%s\n", cfg->port, N.cfg.guests, N.cfg.guests > 1 ? "s" : "");
    {
      /* the address the others can use: ours on this network (connecting a UDP socket sends nothing) */
      NetAddr out = {0x08080808u, 53};
      uint32_t ip = 0;
      if (net_local_ip(&out, &ip) == 0 && ip) {
        NetAddr me = {ip, cfg->port};
        net_addr_str(&me, N.wait_addr, sizeof N.wait_addr);
      } else snprintf(N.wait_addr, sizeof N.wait_addr, "port %u", cfg->port);
    }
    uint64_t last_pump = 0, session_last = 0, roster_last = 0, join_t0 = 0;
    const uint64_t host_t0 = SDL_GetTicksNS();
    /* tests: NBA_NET_START_AFTER=seconds presses Start that long after the first machine joins */
    const double start_after = N.cfg.wait_start && getenv("NBA_NET_START_AFTER") ? atof(getenv("NBA_NET_START_AFTER")) : 0;
    int sent_session = 0;
    uint64_t session_t0 = 0;
    for (;;) {
      poll_net();
      const uint64_t now = SDL_GetTicksNS();
      int joined = 0, measured = 1, acked = 1;
      lobby_tick(!sent_session);
      if (!sent_session) forget_gone();
      for (int i = 0; i < N.npeers; ++i) {
        Peer* p = &N.peer[i];
        if (!p->alive) continue;
        if (now - p->heard_ns > TIMEOUT_NS) { fprintf(stderr, "netplay: %s stopped answering\n", p->name); p->alive = 0; continue; }
        joined++;
        if (now - p->ping_ns > 100000000ull) send_ping(p);
        measured &= p->rtt_n >= 5;
        acked &= p->session_acked;
      }
      if (!sent_session && now - roster_last > 300000000ull) { send_roster(); roster_last = now; }
      if (L.on && !L.code[0] && !L.error[0] && now - host_t0 > 8000000000ull) { /* keeps asking meanwhile */
        snprintf(L.error, sizeof L.error, "the lobby server isn't answering");
        fprintf(stderr, "netplay: no answer from the lobby %s: others can still join by address\n", N.cfg.lobby);
      }
      if (!joined) N.start_requested = 0, join_t0 = 0; /* everyone left: a new arrival doesn't start it at once */
      else if (!join_t0) join_t0 = now;
      if (start_after && join_t0 && now - join_t0 > (uint64_t)(start_after * 1e9)) N.start_requested = 1; /* tests */
      const int go = N.cfg.wait_start ? N.start_requested && joined > 0 : joined == N.cfg.guests;
      if (!sent_session) {
        if (go && measured) {
          N.s.clock = (int64_t)time(NULL);
          N.s.dip = cfg->dip;
          N.s.aspect = cfg->aspect;
          N.s.delay = cfg->delay > 0 ? cfg->delay : auto_delay();
          N.s.have_adj = cfg->have_adj;
          memcpy(N.s.adj, cfg->adj, sizeof N.s.adj);
          /* records: the host's, then each guest's, each with its player's slot */
          for (int k = 0; k < cfg->nrec && k < N.nslots; ++k) {
            memcpy(N.s.rec[N.s.nrec], cfg->rec[k], 76);
            N.s.rec_slot[N.s.nrec++] = (uint8_t)N.slot[k];
          }
          for (int i = 0; i < N.npeers; ++i)
            for (int k = 0; N.peer[i].alive && k < N.peer[i].nrec && k < N.peer[i].nslots && N.s.nrec < 4; ++k) {
              memcpy(N.s.rec[N.s.nrec], N.peer[i].rec[k], 76);
              N.s.rec_slot[N.s.nrec++] = (uint8_t)N.peer[i].slot[k];
            }
          for (int k = 0; k < N.nslots; ++k) {
            N.s.human_slots |= (uint8_t)(1u << N.slot[k]);
            N.s.my_slots |= (uint8_t)(1u << N.slot[k]);
            snprintf(N.s.names[N.slot[k]], 16, "%s", cfg->name);
          }
          for (int i = 0; i < N.npeers; ++i) {
            Peer* p = &N.peer[i];
            if (!p->alive) continue;
            if (p->aspect > N.s.aspect) N.s.aspect = p->aspect;
            for (int k = 0; k < p->nslots; ++k) {
              N.s.human_slots |= (uint8_t)(1u << p->slot[k]);
              snprintf(N.s.names[p->slot[k]], 16, "%s", p->name);
            }
          }
          sent_session = 1;
          N.starting = 1;
          session_t0 = now;
        } else if (N.cfg.wait_start) {
          if (go) set_status("Measuring the connection");
          else if (L.on && !L.code[0] && !L.error[0]) set_status("Getting a room code");
          else if (!joined && L.on && !L.code[0]) set_status("No room code: waiting for players on this network");
          else if (!joined) set_status("Waiting for players to join");
          else {
            int players = 0;
            for (int i = 0; i < N.npeers; ++i) players += N.peer[i].alive ? N.peer[i].nslots : 0;
            if (joined == MAX_GUESTS) set_status("The room is full: start the game");
            else set_status("%d player%s joined: start when everyone is in", players, players == 1 ? "" : "s");
          }
        } else if (joined == N.cfg.guests)
          set_status(L.code[0] ? "Room code: %s\nMeasuring the connection" : "Measuring the connection", L.code);
        else if (L.code[0])
          set_status("Room code: %s\nWaiting for %d more player%s", L.code, N.cfg.guests - joined, N.cfg.guests - joined == 1 ? "" : "s");
        else
          set_status("Hosting on port %u: waiting for %d more player%s", cfg->port, N.cfg.guests - joined,
                     N.cfg.guests - joined == 1 ? "" : "s");
      }
      if (sent_session) {
        if (acked) break;
        if (now - session_last > 100000000ull) {
          for (int i = 0; i < N.npeers; ++i)
            if (N.peer[i].alive && !N.peer[i].session_acked) send_session(&N.peer[i]);
          session_last = now;
        }
        if (now - session_t0 > 10000000000ull) { fprintf(stderr, "netplay: a player did not confirm the game\n"); return -1; }
        set_status("Starting the game");
      }
      if (now - last_pump > 10000000ull) { if (N.pump) N.pump(); last_pump = now; }
      SDL_Delay(1);
    }
  } else {
    Peer* h = &N.peer[0];
    memset(h, 0, sizeof *h);
    h->used = h->alive = 1;
    snprintf(h->name, sizeof h->name, "the host");
    char a[64];
    if (by_code) {
      if (lobby_join(h, code) != 0) return -1;
      snprintf(a, sizeof a, "room %s", code);
    } else {
      if (net_resolve(cfg->join, NETPLAY_DEFAULT_PORT, &h->addr) != 0) { fprintf(stderr, "netplay: cannot find %s\n", cfg->join); return -1; }
      net_addr_str(&h->addr, a, sizeof a);
      snprintf(N.wait_addr, sizeof N.wait_addr, "%s", cfg->join);
    }
    N.npeers = 1;
    fprintf(stderr, "netplay: joining %s\n", a);
    const uint64_t t0 = SDL_GetTicksNS();
    uint64_t last_pump = 0, last_hello = 0;
    h->heard_ns = 0;
    while (!N.active) {
      poll_net();
      const uint64_t now = SDL_GetTicksNS();
      if (!h->alive) return -1; /* refused */
      if (!h->session_acked && now - last_hello > 300000000ull) {
        Pkt k;
        begin(&k, P_HELLO);
        w8(&k, NETPLAY_PROTOCOL);
        w8(&k, (uint32_t)N.cfg.local_players);
        w8(&k, (uint32_t)cfg->slot);
        w64(&k, cfg->build);
        wf(&k, cfg->aspect);
        wstr(&k, cfg->name, 16);
        w8(&k, (uint32_t)cfg->nrec);
        for (int r = 0; r < cfg->nrec; ++r)
          for (int i = 0; i < 76; ++i) w8(&k, cfg->rec[r][i]);
        send_to(h, &k);
        last_hello = now;
      }
      if (h->heard_ns && now - h->ping_ns > 100000000ull) send_ping(h);
      const uint64_t silent = now - (h->heard_ns ? h->heard_ns : t0);
      if (silent > 20000000000ull) {
        fprintf(stderr, "netplay: no answer from %s\n", a);
        set_status("No answer from %s", a);
        return -1;
      }
      set_status(h->session_acked ? "In the room: waiting for the host to start" : "Joining %s", a);
      if (now - last_pump > 10000000ull) { if (N.pump) N.pump(); last_pump = now; }
      SDL_Delay(1);
    }
    h->session_acked = 0;
    N.nslots = 0;
    for (int s = 0; s < 4; ++s)
      if (N.s.my_slots & (1u << s)) N.slot[N.nslots++] = s;
    /* the host's slots (what's left of the human ones) */
    h->nslots = 0;
    for (int s = 0; s < 4; ++s)
      if ((N.s.human_slots & ~N.s.my_slots) & (1u << s)) h->slot[h->nslots++] = s;
  }
  N.active = 1;
  N.connecting = 0;
  begin_lockstep();
  make_summary();
  fprintf(stderr, "netplay: game on: you play %s; input delay %d vblank%s (%.0f ms); culling aspect %.2f\n",
          N.summary + 8, N.delay, N.delay == 1 ? "" : "s", N.delay * FRAME_MS, N.s.aspect);
  set_status("");
  *out = N.s;
  return 0;
}

int netplay_active(void) { return N.active; }

int netplay_wait_view(NetWaitView* v) {
  memset(v, 0, sizeof *v);
  if (!N.connecting) return 0;
  v->hosting = N.hosting;
  v->wait_start = N.cfg.wait_start;
  snprintf(v->code, sizeof v->code, "%s", L.code);
  snprintf(v->address, sizeof v->address, "%s", N.wait_addr);
  snprintf(v->status, sizeof v->status, "%s", N.status_text);
  v->starting = N.starting;
  v->lobby_on = L.on;
  if (N.hosting && !L.code[0]) snprintf(v->lobby_error, sizeof v->lobby_error, "%s", L.error);
  if (N.hosting) {
    v->known = 1;
    snprintf(v->player[0].name, 16, "%s", N.cfg.name);
    v->player[0].slots = slot_mask(N.slot, N.nslots);
    v->player[0].you = v->player[0].host = 1;
    v->nplayers = 1;
    for (int i = 0; i < N.npeers && v->nplayers < 4; ++i) {
      const Peer* p = &N.peer[i];
      if (!p->alive) continue;
      snprintf(v->player[v->nplayers].name, 16, "%s", p->name);
      v->player[v->nplayers].slots = slot_mask(p->slot, p->nslots);
      v->player[v->nplayers].ping_ms = p->rtt_n ? (int)(p->rtt + 0.5) : -1;
      v->nplayers++;
    }
    v->can_start = N.cfg.wait_start && !N.starting && v->nplayers > 1;
  } else if (N.roster_known) {
    v->known = 1;
    v->nplayers = N.roster_n;
    for (int i = 0; i < N.roster_n; ++i) {
      snprintf(v->player[i].name, 16, "%s", N.roster[i].name);
      v->player[i].slots = N.roster[i].slots;
      v->player[i].ping_ms = N.roster[i].ping_ms;
      v->player[i].host = i == 0;
      v->player[i].you = i == N.roster_you;
    }
    /* our own ping to the host is the one that matters to us */
    if (N.roster_you > 0 && N.roster_you < 4) v->player[0].ping_ms = N.peer[0].rtt_n ? (int)(N.peer[0].rtt + 0.5) : -1;
  }
  if (!N.hosting) {
    /* the code being joined, if it is one */
    char c[NETPLAY_CODE_LEN + 1];
    if (N.cfg.join && netplay_room_code(N.cfg.join, c)) snprintf(v->code, sizeof v->code, "%s", c);
  }
  return 1;
}

void netplay_request_start(void) {
  if (N.connecting && N.hosting && N.cfg.wait_start) N.start_requested = 1;
}

void netplay_frame(uint64_t vblank, InputFrame* io) {
  if (!N.active) return;
  const uint32_t f = (uint32_t)vblank;
  /* this vblank's controls are for vblank f + delay */
  const uint32_t target = f + (uint32_t)N.delay;
  uint16_t mine[4];
  for (int k = 0; k < N.nslots; ++k) mine[k] = input_player_get(io, k);
  while (N.local_have <= target) {
    memcpy(N.local[N.local_have % RING], mine, sizeof mine);
    N.local_have++;
  }
  if (f % HASH_EVERY == 0) {
    const int i = (int)(f / HASH_EVERY % 16);
    N.my_hash[i] = state_hash(recomp_rdram, RECOMP_RAM_SIZE, 0);
    N.my_hash_f[i] = f;
    for (int p = 0; p < N.npeers; ++p)
      if (N.peer[p].alive) send_hash(&N.peer[p], f, N.my_hash[i]);
    check_hash(f);
  }
  service(1);
  const uint64_t t0 = SDL_GetTicksNS();
  uint64_t last_pump = t0;
  int shown = 0;
  while (N.active && N.merged_have <= f) {
    net_wait(N.sock, 1000); /* wakes as soon as a packet arrives */
    service(0);
    const uint64_t now = SDL_GetTicksNS();
    if (now - last_pump > 10000000ull) { if (N.pump) N.pump(); last_pump = now; }
    if (now - t0 > 250000000ull) {
      const char* who = N.paused_by;
      for (int i = 0; i < N.npeers && N.hosting; ++i)
        if (N.peer[i].alive && N.peer[i].paused) who = N.peer[i].name;
      if (who[0]) set_status("Paused by %s", who);
      else set_status("Waiting for the other player%s", N.npeers > 1 ? "s" : "");
      shown = 1;
    }
  }
  if (shown) set_status("");
  const uint64_t waited = SDL_GetTicksNS() - t0;
  N.wait_ns += waited, N.wait_ns_all += waited, N.wait_untaken += waited;
  if (waited > 2000000ull) N.stalls++, N.stalls_all++;
  if (waited > N.wait_worst_ns) N.wait_worst_ns = waited;
  if (f - N.stat_from >= 570) { /* every 10 s: how much the others held us up */
    if (N.stalls)
      fprintf(stderr, "netplay: last 10 s: waited %.0f ms for the others (%u stalls over 2 ms, worst %.0f ms)\n", N.wait_ns / 1e6,
              N.stalls, N.wait_worst_ns / 1e6);
    N.wait_ns = N.wait_worst_ns = 0, N.stalls = 0, N.stat_from = f;
  }
  if (!N.active) return; /* gone offline: keep the local controls */
  InputFrame m;
  memset(&m, 0, sizeof m);
  for (int s = 0; s < 4; ++s) input_player_set(&m, s, N.merged[f % RING][s]);
  *io = m;
  if (f % 57 == 0) make_summary();
}

uint64_t netplay_take_wait(void) {
  const uint64_t w = N.wait_untaken;
  N.wait_untaken = 0;
  return w;
}

void netplay_sleep_until(uint64_t deadline) {
  for (;;) {
    const uint64_t now = SDL_GetTicksNS();
    if (now >= deadline) return;
    const uint64_t left = deadline - now;
    if (!N.active || left < 1500000ull) { SDL_DelayPrecise(left); return; }
    /* leave the last ms to SDL_DelayPrecise; wake at least every 4 ms for resends and tests' lag */
    const uint64_t us = (left - 1000000ull) / 1000;
    net_wait(N.sock, (int64_t)(us < 4000 ? us : 4000));
    service(0);
  }
}

void netplay_idle(int paused) {
  if (!N.active) return;
  if (paused != N.paused_here) {
    N.paused_here = paused;
    for (int i = 0; i < N.npeers; ++i)
      if (N.peer[i].alive) { Pkt k; begin(&k, P_PAUSE); w8(&k, (uint32_t)paused); send_to(&N.peer[i], &k); }
  }
  /* answer pings and keep acknowledging; the peers' timeouts don't run while we're paused */
  poll_net();
  const uint64_t now = SDL_GetTicksNS();
  for (int i = 0; i < N.npeers; ++i) {
    Peer* p = &N.peer[i];
    if (!p->alive) continue;
    if (now - p->sent_ns > 100000000ull) {
      if (N.hosting) send_frames(p);
      else send_inputs();
      Pkt k;
      begin(&k, P_PAUSE);
      w8(&k, (uint32_t)paused);
      send_to(p, &k);
    }
    if (now - p->heard_ns > TIMEOUT_NS && !p->paused && !paused) drop_peer(p, "stopped answering");
  }
  lobby_tick(0);
}

void netplay_stop(void) {
  if (!N.started) return;
  N.started = 0;
  if (N.merged_have)
    fprintf(stderr, "netplay: %u vblanks online; waited %.1f s in all for the others (%u stalls over 2 ms)\n", N.merged_have,
            N.wait_ns_all / 1e9, N.stalls_all);
  for (int r = 0; r < 3; ++r)
    for (int i = 0; i < N.npeers; ++i)
      if (N.peer[i].alive) { Pkt k; begin(&k, P_BYE); xmit(&N.peer[i].addr, k.b, k.n); }
  if (L.on && N.hosting && L.token) /* the room goes now, not when the lobby stops hearing from us */
    for (int r = 0; r < 2; ++r) { Pkt k; lbegin(&k, L_CLOSE); w32(&k, L.token); net_send(N.sock, &L.addr, k.b, k.n); }
  net_close(N.sock);
  N.sock = -1;
  N.active = 0;
}

const char* netplay_summary(void) {
  if (!N.active) return "";
  return N.summary;
}

/* ---- the room browser: the lobby's public rooms ---- */
#define LOBBY_LIST_MIN 512 /* LIST is padded to this: the lobby's ROOMS answer is never bigger */
#define BROWSE_EVERY_NS 3000000000ull
#define BROWSE_GIVE_UP_NS 5000000000ull

/* Looking the lobby's name up can take a while (DNS): a thread does it, so the menu keeps
   drawing. A job the browser stops waiting for is freed by its thread. */
typedef struct {
  char host[64];
  NetAddr addr;
  int ok;
  SDL_AtomicInt state; /* 0 = resolving, 1 = done, 2 = nobody is waiting */
} Resolve;

static int resolve_thread(void* data) {
  Resolve* j = data;
  j->ok = net_resolve(j->host, NETPLAY_LOBBY_PORT, &j->addr) == 0;
  if (!SDL_CompareAndSwapAtomicInt(&j->state, 0, 1)) SDL_free(j);
  return 0;
}

static struct {
  int on, sock;
  char lobby[64];
  uint64_t build;
  Resolve* job;
  NetAddr addr;
  int have_addr;
  uint64_t asked_ns, heard_ns, started_ns;
  int asked_any;
  NetBrowse view;
} B = {.sock = -1};

static void browse_ask(uint16_t first) {
  Pkt k;
  lbegin(&k, L_LIST);
  w8(&k, LOBBY_VERSION);
  w64(&k, B.build);
  w16(&k, first);
  while (k.n < LOBBY_LIST_MIN) w8(&k, 0);
  net_send(B.sock, &B.addr, k.b, k.n);
}

static void browse_packet(const uint8_t* b, int n) {
  Rd r = {b, n, 0, 0};
  if (r32(&r) != LOBBY_MAGIC || r8(&r) != L_ROOMS) return;
  const int total = (int)r16(&r), first = (int)r16(&r), count = (int)r8(&r);
  if (r.bad) return;
  if (first == 0) B.view.total = total;
  for (int i = 0; i < count; ++i) {
    char code[NETPLAY_CODE_LEN], name[16];
    for (int c = 0; c < NETPLAY_CODE_LEN; ++c) code[c] = (char)r8(&r);
    const int machines = (int)r8(&r);
    for (int c = 0; c < 16; ++c) {
      const uint32_t ch = r8(&r);
      name[c] = ch >= 0x20 && ch < 0x7F ? (char)ch : 0;
    }
    name[15] = 0;
    if (r.bad) return;
    const int at = first + i;
    if (at >= NETPLAY_BROWSE_MAX) break;
    memcpy(B.view.room[at].code, code, NETPLAY_CODE_LEN);
    B.view.room[at].code[NETPLAY_CODE_LEN] = 0;
    snprintf(B.view.room[at].name, sizeof B.view.room[at].name, "%s", name[0] ? name : "Player");
    B.view.room[at].machines = machines < 1 ? 1 : machines > 4 ? 4 : machines;
  }
  B.view.nrooms = B.view.total < NETPLAY_BROWSE_MAX ? B.view.total : NETPLAY_BROWSE_MAX;
  /* the rest of the list, a page at a time */
  const int next = first + count;
  if (count > 0 && next < B.view.total && next < NETPLAY_BROWSE_MAX) browse_ask((uint16_t)next);
  B.heard_ns = SDL_GetTicksNS();
  B.view.state = NET_BROWSE_READY;
}

void netplay_browse_stop(void) {
  if (B.job && !SDL_CompareAndSwapAtomicInt(&B.job->state, 0, 2)) SDL_free(B.job); /* else its thread frees it */
  B.job = NULL;
  if (B.sock >= 0) net_close(B.sock);
  memset(&B, 0, sizeof B);
  B.sock = -1;
}

void netplay_browse_refresh(void) { B.asked_ns = 0; }

void netplay_browse(const char* lobby, uint64_t build, NetBrowse* out) {
  if (!lobby) lobby = "";
  if (B.on && (strcmp(B.lobby, lobby) || B.build != build)) netplay_browse_stop();
  if (!B.on) {
    B.on = 1;
    snprintf(B.lobby, sizeof B.lobby, "%s", lobby);
    B.build = build;
    B.started_ns = SDL_GetTicksNS();
    B.view.state = NET_BROWSE_FINDING;
    if (!lobby[0] || net_init() != 0 || (B.sock = net_open(0)) < 0) B.view.state = NET_BROWSE_NO_LOBBY;
    else if ((B.job = SDL_calloc(1, sizeof *B.job))) {
      snprintf(B.job->host, sizeof B.job->host, "%s", lobby);
      SDL_Thread* t = SDL_CreateThread(resolve_thread, "lobby resolve", B.job);
      if (t) SDL_DetachThread(t);
      else { SDL_free(B.job); B.job = NULL; B.view.state = NET_BROWSE_NO_LOBBY; }
    } else B.view.state = NET_BROWSE_NO_LOBBY;
  }
  if (B.job && SDL_GetAtomicInt(&B.job->state) == 1) {
    B.have_addr = B.job->ok;
    B.addr = B.job->addr;
    SDL_free(B.job);
    B.job = NULL;
    if (!B.have_addr) {
      fprintf(stderr, "netplay: cannot find the lobby server %s\n", B.lobby);
      B.view.state = NET_BROWSE_NO_LOBBY;
    } else B.view.state = NET_BROWSE_ASKING;
  }
  if (B.have_addr) {
    uint8_t buf[1500];
    NetAddr from;
    int n;
    while ((n = net_recv(B.sock, &from, buf, sizeof buf)) > 0)
      if (net_addr_equal(&from, &B.addr)) browse_packet(buf, n);
    const uint64_t now = SDL_GetTicksNS();
    if (!B.asked_ns || now - B.asked_ns > BROWSE_EVERY_NS) {
      browse_ask(0);
      B.asked_ns = now;
      if (!B.asked_any) B.asked_any = 1, B.started_ns = now;
    }
    /* an older lobby without a room list, or none at that address, never answers */
    if (!B.heard_ns && now - B.started_ns > BROWSE_GIVE_UP_NS) B.view.state = NET_BROWSE_NO_ANSWER;
    else if (B.heard_ns && now - B.heard_ns > BROWSE_EVERY_NS + BROWSE_GIVE_UP_NS) B.view.state = NET_BROWSE_NO_ANSWER;
  }
  if (out) *out = B.view;
}
