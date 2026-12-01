// Online play: delay-based lockstep over UDP (see netplay.c and docs/netplay.md).
//
// One machine hosts, the others join it. Every machine runs the whole game; only the cabinet
// inputs travel. Each machine's controls drive the cabinet player slots it was given, with D
// vblanks of input delay. Every machine runs vblank N only once the host has sent it everyone's
// inputs for N, so all of them stay in the same state.
#ifndef NBA_NETPLAY_H
#define NBA_NETPLAY_H

#include <stdint.h>

#include "input.h"

#define NETPLAY_DEFAULT_PORT 7650
#define NETPLAY_PROTOCOL 1
#define NETPLAY_LOBBY_PORT 7660
#define NETPLAY_CODE_LEN 5

typedef struct {
  int hosting;            /* 1 = host, 0 = join */
  uint16_t port;          /* host: UDP port to listen on */
  const char* join;       /* join: "host[:port]", or a room code (see netplay_room_code) */
  const char* lobby;      /* lobby server "host[:port]" (NULL or "" = none): room codes, hole
                             punching and the relay (tools/lobby/nbalobby.c) */
  int guests;             /* host: machines to wait for (1-3) */
  int listed;             /* host: a public room, shown in the lobby's room browser with `name` */
  int wait_start;         /* host: a waiting room: up to 3 machines join, and the game starts
                             when netplay_request_start is called (guests is then ignored) */
  int slot;               /* first cabinet slot wanted (1-4), 0 = any */
  int local_players;      /* controllers on this machine that play (1-4) */
  int delay;              /* input delay in vblanks, 0 = from the ping */
  float aspect;           /* this machine's view aspect ratio */
  uint16_t dip;           /* host: DIP switches for the session */
  uint64_t build;         /* identifies the game build: peers must match */
  char name[16];
  /* player records this machine brings (76 bytes each, PIN already replaced), one per local
     player in controller order; the host also brings its operator adjustments */
  int nrec;
  uint8_t rec[4][76];
  int have_adj;
  uint8_t adj[404];
} NetConfig;

typedef struct {
  int64_t clock;          /* game clock at the start */
  uint16_t dip;
  float aspect;           /* culling aspect ratio: the widest view of all players */
  int delay;
  uint8_t my_slots;       /* bit n = cabinet slot n + 1 is played on this machine */
  uint8_t human_slots;    /* slots played by anyone */
  char names[4][16];
  int have_adj;           /* the host's operator adjustments */
  uint8_t adj[404];
  int nrec;               /* everyone's records, each with the cabinet slot of its player */
  uint8_t rec[4][76];
  uint8_t rec_slot[4];
} NetSession;

typedef void (*NetPumpFn)(void);                /* keep the window alive while waiting */
typedef void (*NetStatusFn)(const char* text);  /* show what netplay is waiting for ("" = nothing) */

/* Connect and agree on a session; blocks. Returns 0 when the game can start. */
int netplay_start(const NetConfig* cfg, NetSession* out, NetPumpFn pump, NetStatusFn status);
int netplay_active(void);
/* At every vblank: `io` holds the local controls (cabinet players 1.. = this machine's
   controllers) and comes back as every player's inputs for this vblank. Blocks until known. */
void netplay_frame(uint64_t vblank, InputFrame* io);
void netplay_idle(int paused);  /* call while the game is paused here (the menu) */
/* sleep until SDL_GetTicksNS() reaches `deadline`, handling the other machines' packets as they
   arrive (the host passes inputs on at once rather than at its next vblank) */
void netplay_sleep_until(uint64_t deadline);
/* ns spent waiting for the others since the last call: the caller's frame clock should give
   that time up rather than catch up on it (racing ahead again would only mean waiting again) */
uint64_t netplay_take_wait(void);
void netplay_stop(void);        /* tell the others and close */
const char* netplay_summary(void); /* "Online: P1 · 34 ms · delay 2" */
/* The waiting room, while netplay_start is connecting (its pump callback can draw it). */
typedef struct NetWaitView {
  int hosting;
  int wait_start;         /* host: waiting for netplay_request_start */
  char code[NETPLAY_CODE_LEN + 1]; /* the room code ("" = none, or not yet from the lobby) */
  char address[64];       /* no room code: the address to give out (host) or being joined */
  char status[160];       /* what is happening now */
  int nplayers;           /* machines in the room, the host first */
  struct {
    char name[16];
    uint8_t slots;        /* bit n = cabinet slot n + 1 */
    int ping_ms;          /* -1 = not measured yet; the host's own row is 0 */
    int you, host;
  } player[4];
  int known;              /* guest: the host has sent the room (until then, nplayers is 0) */
  int lobby_on;           /* a lobby server is in use */
  char lobby_error[80];   /* host: why there is no room code ("" = none, or still asking) */
  int can_start;          /* host: netplay_request_start would start now (someone has joined) */
  int starting;
} NetWaitView;
int netplay_wait_view(NetWaitView* v); /* fills v; 0 when not connecting */
void netplay_request_start(void);      /* host with wait_start: start with whoever has joined */

/* `s` is a room code (5 letters, no I or O; any case) rather than an address: writes it in
   capitals to out (6 bytes) and returns 1 */
int netplay_room_code(const char* s, char* out);

/* The room browser: the lobby's public rooms for this game build. Call netplay_browse every
   frame while it is shown (the first call starts asking; it asks again every few seconds), and
   netplay_browse_stop when it closes. Uses its own socket: not while online. */
#define NETPLAY_BROWSE_MAX 40
enum { NET_BROWSE_FINDING, NET_BROWSE_ASKING, NET_BROWSE_READY, NET_BROWSE_NO_ANSWER, NET_BROWSE_NO_LOBBY };
typedef struct {
  int state;              /* NET_BROWSE_* */
  int nrooms;             /* listed below (READY; also kept while asking again) */
  int total;              /* public rooms at the lobby (can be more than NETPLAY_BROWSE_MAX) */
  struct {
    char code[NETPLAY_CODE_LEN + 1];
    char name[16];        /* the host's player name */
    int machines;         /* machines in the room (1-4), the host's included */
  } room[NETPLAY_BROWSE_MAX];
} NetBrowse;
void netplay_browse(const char* lobby, uint64_t build, NetBrowse* out);
void netplay_browse_refresh(void); /* ask again now */
void netplay_browse_stop(void);

#endif
