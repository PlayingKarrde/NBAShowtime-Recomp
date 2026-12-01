// nbalobby: the room-code lobby for NBA Showtime Recomp's online play (see docs/netplay.md).
//
// One UDP port. A host registers and gets a short room code; a guest looks the code up. The
// lobby tells each side the other's address as it sees it (and the address the machine reported
// for itself on its own network), so both can send packets straight to each other and open their
// routers' NAT mappings ("hole punching"). When that fails, the lobby relays the game's packets
// between the room's machines.
//
// Privacy: the lobby holds a room's code, the machines' addresses and the game build hash, and
// forgets them when the room goes (the host closes it, or 30 s without hearing from the host). A
// public room (listed in the game's room browser) also gives the host's player name and how many
// machines are in it, which anyone with the same game build can see; other player names never
// reach the lobby. It logs counts and room codes, never addresses or names.
//
// Build: cc -O2 -o nbalobby tools/lobby/nbalobby.c   (Linux, macOS, BSD)
// Run:   nbalobby [--port 7660] [--verbose]
//
// Packets (little endian; addresses as 4 raw bytes in network order + u16 port):
//   u32 magic "NBAL", u8 type, then:
//   REGISTER  host->lobby  u8 version, u64 build, u32 token (0 = new room), u8 open, addr local,
//                          u8 public, u8 machines (1-4), char name[16] (public rooms only)
//                          (older games send zeros there: a private room)
//   ROOM      lobby->host  u32 token, u32 room id, char code[5]
//   LOOKUP    guest->lobby u8 version, char code[5], u64 build, addr local
//   PEER      lobby->guest u32 room id, addr host public, addr host local
//   GUEST     lobby->host  addr guest public, addr guest local
//   ERROR     lobby->any   u8 code, char text[64]
//   RELAY     any->lobby   u32 room id, addr to, payload
//   RELAYED   lobby->any   addr from, payload
//   CLOSE     host->lobby  u32 token
//   LIST      any->lobby   u8 version, u64 build, u16 first: the public rooms open to join
//   ROOMS     lobby->any   u16 total, u16 first, u8 count, count x {char code[5], u8 machines,
//                          char name[16]}: rooms [first, first + count) of the build's `total`
//   REGISTER and LOOKUP are zero-padded to at least 72 bytes (the biggest answer to them is 70),
//   LIST to 512 (ROOMS is at most 450).
//   PUNCH / PUNCH_ACK: machine to machine (the lobby ignores them)
// Keep in sync with the lobby client in src/host/netplay.c.
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAGIC 0x4C41424Eu /* "NBAL" */
#define VERSION 1
#define CODE_LEN 5
#define MAX_ROOMS 4096
#define MAX_MEMBERS 6          /* guests per room (3 play; spare for retries from new ports) */
#define ROOM_TIMEOUT_S 30      /* the host refreshes every 5 s */
#define MEMBER_TIMEOUT_S 60
#define RELAY_RATE 300000.0    /* bytes/s per room: 3 guests at ~25 KB/s each way fit easily */
#define RELAY_BURST 600000.0
#define LOOKUP_RATE 1.0        /* failed lookups per second per IP address (guessing codes) */
#define LOOKUP_BURST 10.0
#define REQUEST_MIN 72         /* REGISTER and LOOKUP are padded to this: no answer is bigger, so a
                                  forged source address gets no more traffic than was sent */

#define LIST_MIN 512          /* LIST is padded to this: ROOMS is never bigger */
#define LIST_PAGE 20           /* rooms per ROOMS answer: 10 + 20 * 22 = 450 bytes */
#define NAME_LEN 16

enum { L_REGISTER = 1, L_ROOM, L_LOOKUP, L_PEER, L_GUEST, L_ERROR, L_RELAY, L_RELAYED, L_CLOSE, L_PUNCH, L_PUNCH_ACK, L_LIST, L_ROOMS };
enum { E_NO_ROOM = 1, E_CLOSED, E_BUILD, E_SLOW, E_SERVER_FULL, E_VERSION };

/* no I, O, 0 or 1: easy to read out */
static const char k_alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ";

typedef struct { uint32_t ip; uint16_t port; } Addr; /* ip in network order */

typedef struct {
  Addr pub, local;
  double seen;
} Member;

typedef struct {
  int used;
  uint16_t gen;
  char code[CODE_LEN];
  uint32_t token;
  uint64_t build;
  int open;
  int listed;                /* public: shown by LIST */
  int machines;              /* in the room, the host's included (as the host says) */
  char name[NAME_LEN];       /* public rooms: the host's player name */
  Member host;
  Member guest[MAX_MEMBERS];
  double relay_tokens, relay_t;
} Room;

static Room g_room[MAX_ROOMS];
static int g_nrooms, g_verbose, g_sock;
static FILE* g_urandom;
static struct { uint32_t ip; double tokens, t; } g_limit[1024];
static uint64_t g_relayed_pkts, g_relayed_bytes, g_rooms_made;

static double now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void logf_(const char* fmt, ...) {
  char t[32];
  const time_t tt = time(NULL);
  strftime(t, sizeof t, "%Y-%m-%d %H:%M:%S", gmtime(&tt));
  fprintf(stderr, "%s ", t);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}

static uint32_t random32(void) {
  uint32_t v = 0;
  if (!g_urandom || fread(&v, sizeof v, 1, g_urandom) != 1) v = (uint32_t)rand() ^ (uint32_t)rand() << 16;
  return v;
}

/* ---- packets ---- */
typedef struct { uint8_t b[1500]; int n; } Pkt;
static void w8(Pkt* p, uint32_t v) { if (p->n < (int)sizeof p->b) p->b[p->n++] = (uint8_t)v; }
static void w16(Pkt* p, uint32_t v) { w8(p, v & 0xFF), w8(p, v >> 8 & 0xFF); }
static void w32(Pkt* p, uint32_t v) { w16(p, v & 0xFFFF), w16(p, v >> 16); }
static void waddr(Pkt* p, Addr a) { const uint8_t* b = (const uint8_t*)&a.ip; for (int i = 0; i < 4; ++i) w8(p, b[i]); w16(p, a.port); }
static void wbytes(Pkt* p, const void* d, int n) { for (int i = 0; i < n; ++i) w8(p, ((const uint8_t*)d)[i]); }
static void begin(Pkt* p, int type) { p->n = 0; w32(p, MAGIC); w8(p, (uint32_t)type); }

typedef struct { const uint8_t* b; int n, i, bad; } Rd;
static uint32_t r8(Rd* r) { if (r->i + 1 > r->n) { r->bad = 1; return 0; } return r->b[r->i++]; }
static uint32_t r16(Rd* r) { const uint32_t a = r8(r); return a | r8(r) << 8; }
static uint32_t r32(Rd* r) { const uint32_t a = r16(r); return a | r16(r) << 16; }
static uint64_t r64(Rd* r) { const uint64_t a = r32(r); return a | (uint64_t)r32(r) << 32; }
static Addr raddr(Rd* r) { Addr a; uint8_t* b = (uint8_t*)&a.ip; for (int i = 0; i < 4; ++i) b[i] = (uint8_t)r8(r); a.port = (uint16_t)r16(r); return a; }

static void send_to(Addr to, const Pkt* p) {
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = to.ip;
  a.sin_port = htons(to.port);
  sendto(g_sock, p->b, (size_t)p->n, 0, (struct sockaddr*)&a, sizeof a);
}

static void send_error(Addr to, int code, const char* text) {
  Pkt p;
  begin(&p, L_ERROR);
  w8(&p, (uint32_t)code);
  char t[64] = {0};
  snprintf(t, sizeof t, "%s", text);
  wbytes(&p, t, 64);
  send_to(to, &p);
}

static int addr_eq(Addr a, Addr b) { return a.ip == b.ip && a.port == b.port; }

/* ---- rooms ---- */
static uint32_t room_id(const Room* r) { return (uint32_t)(r - g_room) | (uint32_t)r->gen << 16; }

static Room* room_by_id(uint32_t id) {
  const uint32_t i = id & 0xFFFF;
  if (i >= MAX_ROOMS || !g_room[i].used || g_room[i].gen != id >> 16) return NULL;
  return &g_room[i];
}

static Room* room_by_code(const char* code) {
  for (int i = 0; i < MAX_ROOMS; ++i)
    if (g_room[i].used && !memcmp(g_room[i].code, code, CODE_LEN)) return &g_room[i];
  return NULL;
}

static Room* room_by_host(Addr host, uint32_t token) {
  for (int i = 0; i < MAX_ROOMS; ++i)
    if (g_room[i].used && g_room[i].token == token && addr_eq(g_room[i].host.pub, host)) return &g_room[i];
  return NULL;
}

static void room_free(Room* r, const char* why) {
  if (g_verbose) logf_("room %.5s closed (%s)", r->code, why);
  memset(r->guest, 0, sizeof r->guest);
  memset(&r->host, 0, sizeof r->host);
  r->used = 0;
  r->token = 0;
  r->build = 0;
  g_nrooms--;
}

static Room* room_new(void) {
  if (g_nrooms >= MAX_ROOMS) return NULL;
  Room* r = NULL;
  for (int i = 0; i < MAX_ROOMS && !r; ++i)
    if (!g_room[i].used) r = &g_room[i];
  char code[CODE_LEN];
  for (int tries = 0;; ++tries) {
    for (int k = 0; k < CODE_LEN; ++k) code[k] = k_alphabet[random32() % (sizeof k_alphabet - 1)];
    if (!room_by_code(code)) break;
    if (tries > 100) return NULL;
  }
  const uint16_t gen = (uint16_t)(r->gen + 1);
  memset(r, 0, sizeof *r);
  r->used = 1;
  r->gen = gen;
  memcpy(r->code, code, CODE_LEN);
  do r->token = random32(); while (!r->token);
  r->relay_tokens = RELAY_BURST;
  g_nrooms++;
  g_rooms_made++;
  return r;
}

/* the room's member at this address: the host (returns &host) or a guest */
static Member* member_of(Room* r, Addr a) {
  if (addr_eq(r->host.pub, a)) return &r->host;
  for (int i = 0; i < MAX_MEMBERS; ++i)
    if (r->guest[i].seen > 0 && addr_eq(r->guest[i].pub, a)) return &r->guest[i];
  return NULL;
}

static int lookup_allowed(uint32_t ip, double now) {
  const uint32_t h = (ip * 2654435761u) >> 22; /* 1024 buckets */
  if (g_limit[h].ip != ip) { g_limit[h].ip = ip; g_limit[h].tokens = LOOKUP_BURST; g_limit[h].t = now; }
  g_limit[h].tokens += (now - g_limit[h].t) * LOOKUP_RATE;
  if (g_limit[h].tokens > LOOKUP_BURST) g_limit[h].tokens = LOOKUP_BURST;
  g_limit[h].t = now;
  return g_limit[h].tokens >= 1.0;
}

static void lookup_failed(uint32_t ip) {
  const uint32_t h = (ip * 2654435761u) >> 22;
  if (g_limit[h].ip == ip) g_limit[h].tokens -= 1.0;
}

static void expire(double now) {
  for (int i = 0; i < MAX_ROOMS; ++i) {
    Room* r = &g_room[i];
    if (!r->used) continue;
    if (now - r->host.seen > ROOM_TIMEOUT_S) { room_free(r, "host gone"); continue; }
    for (int k = 0; k < MAX_MEMBERS; ++k)
      if (r->guest[k].seen > 0 && now - r->guest[k].seen > MEMBER_TIMEOUT_S) memset(&r->guest[k], 0, sizeof r->guest[k]);
  }
}

/* ---- handling ---- */
static void handle(Addr from, const uint8_t* b, int n, double now) {
  Rd r = {b, n, 0, 0};
  if (r32(&r) != MAGIC) return;
  const int type = (int)r8(&r);
  switch (type) {
    case L_REGISTER: {
      const uint32_t ver = r8(&r);
      const uint64_t build = r64(&r);
      const uint32_t token = r32(&r);
      const int open = (int)r8(&r);
      const Addr local = raddr(&r);
      const int listed = r8(&r) != 0;
      const int machines = (int)r8(&r);
      char name[NAME_LEN];
      for (int i = 0; i < NAME_LEN; ++i) {
        const uint32_t c = r8(&r);
        name[i] = c >= 0x20 && c < 0x7F ? (char)c : 0; /* printable ASCII only */
      }
      name[NAME_LEN - 1] = 0;
      if (r.bad || n < REQUEST_MIN) return;
      if (ver != VERSION) { send_error(from, E_VERSION, "different lobby version: update the game"); return; }
      Room* room = token ? room_by_host(from, token) : NULL;
      if (!room) {
        /* new rooms share the per-address limit with failed lookups: nobody fills the lobby */
        if (!lookup_allowed(from.ip, now)) { send_error(from, E_SLOW, "too many tries: wait a little"); return; }
        lookup_failed(from.ip);
        room = room_new();
        if (!room) { send_error(from, E_SERVER_FULL, "the lobby is full: try again later"); return; }
        room->host.pub = from;
        if (g_verbose) logf_("room %.5s opened (%d open)", room->code, g_nrooms);
      }
      room->build = build;
      room->open = open;
      room->listed = listed && name[0];
      room->machines = machines < 1 ? 1 : machines > 4 ? 4 : machines;
      if (room->listed) memcpy(room->name, name, NAME_LEN);
      else memset(room->name, 0, NAME_LEN);
      room->host.local = local;
      room->host.seen = now;
      Pkt p;
      begin(&p, L_ROOM);
      w32(&p, room->token);
      w32(&p, room_id(room));
      wbytes(&p, room->code, CODE_LEN);
      send_to(from, &p);
      return;
    }
    case L_LOOKUP: {
      const uint32_t ver = r8(&r);
      char code[CODE_LEN];
      for (int i = 0; i < CODE_LEN; ++i) {
        code[i] = (char)r8(&r);
        if (code[i] >= 'a' && code[i] <= 'z') code[i] = (char)(code[i] - 32);
      }
      const uint64_t build = r64(&r);
      const Addr local = raddr(&r);
      if (r.bad || n < REQUEST_MIN) return;
      if (ver != VERSION) { send_error(from, E_VERSION, "different lobby version: update the game"); return; }
      if (!lookup_allowed(from.ip, now)) { send_error(from, E_SLOW, "too many tries: wait a little"); return; }
      Room* room = room_by_code(code);
      if (!room) { lookup_failed(from.ip); send_error(from, E_NO_ROOM, "no game with that room code"); return; }
      if (room->build != build) { send_error(from, E_BUILD, "different game build: both players need the same version"); return; }
      Member* m = member_of(room, from);
      if (m == &room->host) return; /* the host looking itself up: nothing to do */
      if (!m) {
        if (!room->open) { send_error(from, E_CLOSED, "that game has already started"); return; }
        for (int i = 0; i < MAX_MEMBERS && !m; ++i)
          if (room->guest[i].seen <= 0) m = &room->guest[i];
        if (!m) { send_error(from, E_CLOSED, "that game is full"); return; }
        m->pub = from;
      }
      m->local = local;
      m->seen = now;
      Pkt p;
      begin(&p, L_PEER);
      w32(&p, room_id(room));
      waddr(&p, room->host.pub);
      waddr(&p, room->host.local);
      send_to(from, &p);
      begin(&p, L_GUEST);
      waddr(&p, m->pub);
      waddr(&p, m->local);
      send_to(room->host.pub, &p);
      return;
    }
    case L_RELAY: {
      Room* room = room_by_id(r32(&r));
      const Addr to = raddr(&r);
      if (r.bad || !room) return;
      Member *src = member_of(room, from), *dst = member_of(room, to);
      if (!src || !dst || src == dst) return;
      const int len = n - r.i;
      if (len <= 0 || len > 1400) return;
      room->relay_tokens += (now - room->relay_t) * RELAY_RATE;
      if (room->relay_tokens > RELAY_BURST) room->relay_tokens = RELAY_BURST;
      room->relay_t = now;
      if (room->relay_tokens < len) return; /* over the room's share: drop (the game resends) */
      room->relay_tokens -= len;
      src->seen = now;
      Pkt p;
      begin(&p, L_RELAYED);
      waddr(&p, from);
      wbytes(&p, b + r.i, len);
      send_to(to, &p);
      g_relayed_pkts++;
      g_relayed_bytes += (uint64_t)len;
      return;
    }
    case L_LIST: {
      const uint32_t ver = r8(&r);
      const uint64_t build = r64(&r);
      const int first = (int)r16(&r);
      if (r.bad || n < LIST_MIN || ver != VERSION) return;
      int total = 0, count = 0;
      Pkt p;
      begin(&p, L_ROOMS);
      w16(&p, 0); /* total and count are filled in below */
      w16(&p, (uint32_t)first);
      w8(&p, 0);
      for (int i = 0; i < MAX_ROOMS; ++i) {
        const Room* room = &g_room[i];
        if (!room->used || !room->listed || !room->open || room->build != build) continue;
        if (total >= first && count < LIST_PAGE) {
          wbytes(&p, room->code, CODE_LEN);
          w8(&p, (uint32_t)room->machines);
          wbytes(&p, room->name, NAME_LEN);
          count++;
        }
        total++;
      }
      p.b[5] = (uint8_t)(total & 0xFF), p.b[6] = (uint8_t)(total >> 8);
      p.b[9] = (uint8_t)count;
      send_to(from, &p);
      return;
    }
    case L_CLOSE: {
      Room* room = room_by_host(from, r32(&r));
      if (!r.bad && room) room_free(room, "closed by the host");
      return;
    }
    default: return;
  }
}

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }

int main(int argc, char** argv) {
  int port = 7660;
  for (int i = 1; i < argc; ++i) {
    if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--verbose") || !strcmp(argv[i], "-v")) g_verbose = 1;
    else {
      fprintf(stderr, "usage: %s [--port N] [--verbose]\n", argv[0]);
      return 2;
    }
  }
  g_urandom = fopen("/dev/urandom", "rb");
  srand((unsigned)time(NULL) ^ (unsigned)getpid());
  g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons((uint16_t)port);
  if (g_sock < 0 || bind(g_sock, (struct sockaddr*)&a, sizeof a) != 0) {
    fprintf(stderr, "nbalobby: cannot open UDP port %d: %s\n", port, strerror(errno));
    return 1;
  }
  struct timeval tv = {1, 0}; /* wake up at least once a second to expire rooms */
  setsockopt(g_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  logf_("nbalobby listening on UDP port %d", port);
  double last_expire = now_s(), last_report = last_expire;
  uint8_t buf[1600];
  while (!g_stop) {
    struct sockaddr_in f;
    socklen_t fl = sizeof f;
    const ssize_t n = recvfrom(g_sock, buf, sizeof buf, 0, (struct sockaddr*)&f, &fl);
    const double now = now_s();
    if (n > 0 && f.sin_family == AF_INET) handle((Addr){f.sin_addr.s_addr, ntohs(f.sin_port)}, buf, (int)n, now);
    if (now - last_expire >= 1.0) { expire(now); last_expire = now; }
    if (now - last_report >= 3600.0) {
      logf_("%d rooms open, %llu made, %llu packets / %llu KB relayed", g_nrooms, (unsigned long long)g_rooms_made,
            (unsigned long long)g_relayed_pkts, (unsigned long long)(g_relayed_bytes / 1024));
      last_report = now;
    }
  }
  logf_("nbalobby stopping: %llu rooms made, %llu packets / %llu KB relayed", (unsigned long long)g_rooms_made,
        (unsigned long long)g_relayed_pkts, (unsigned long long)(g_relayed_bytes / 1024));
  return 0;
}
