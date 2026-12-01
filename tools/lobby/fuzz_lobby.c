// libFuzzer harness for nbalobby's packet handling: random sequences of packets from a few
// addresses, with time passing between them, against the real handle() and expire().
//
//   clang -g -O1 -fsanitize=fuzzer,address,undefined -o fuzz_lobby tools/lobby/fuzz_lobby.c
//   ./fuzz_lobby -max_total_time=600 corpus/
//
// Nothing goes on the network: sendto is replaced by a function that keeps the last packet.
// Input: records of [u8 who][u8 time step][u8 length][payload]. "who" picks one of four
// addresses; a LOOKUP whose code is "?????" gets the code of the first open room (a fuzzer can't
// guess a random code), a RELAY to 0.0.0.0:0 goes to one of the room's members, and a LIST is
// zero-padded to the 512 bytes the lobby requires.
#define _DEFAULT_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

static uint8_t g_last[1600];
static size_t g_last_n;
static ssize_t fuzz_sendto(int s, const void* b, size_t n, int f, const struct sockaddr* a, unsigned l) {
  (void)s, (void)f, (void)a, (void)l;
  if (n > sizeof g_last) __builtin_trap(); /* the lobby must never build a bigger packet */
  __builtin_memcpy(g_last, b, n);
  g_last_n = n;
  return (ssize_t)n;
}
#define sendto fuzz_sendto
#define main nbalobby_main
#include "nbalobby.c"
#undef main
#undef sendto

static const Addr k_who[4] = {{0x0100007Fu, 1000}, {0x0200007Fu, 2000}, {0x0300007Fu, 3000}, {0x0100007Fu, 1001}};

int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n) {
  memset(g_room, 0, sizeof g_room);
  memset(g_limit, 0, sizeof g_limit);
  g_nrooms = 0;
  g_sock = -1;
  double now = 1000.0;
  uint8_t pkt[1600];
  size_t i = 0;
  while (i + 3 <= n) {
    const Addr from = k_who[d[i] & 3];
    now += d[i + 1] * 0.25;
    size_t len = d[i + 2];
    i += 3;
    if (len > n - i) len = n - i;
    memcpy(pkt, d + i, len);
    i += len;
    if (len >= 10 && pkt[4] == L_LOOKUP && !memcmp(pkt + 6, "?????", 5))
      for (int r = 0; r < MAX_ROOMS; ++r)
        if (g_room[r].used) { memcpy(pkt + 6, g_room[r].code, CODE_LEN); break; }
    if (len >= 15 && pkt[4] == L_RELAY && !memcmp(pkt + 9, "\0\0\0\0\0\0", 6)) {
      const Addr to = k_who[pkt[8] & 3];
      memcpy(pkt + 9, &to.ip, 4);
      pkt[13] = (uint8_t)to.port, pkt[14] = (uint8_t)(to.port >> 8);
    }
    if (len >= 5 && pkt[4] == L_LIST && len < LIST_MIN) { /* records are at most 255 bytes: pad LIST */
      memset(pkt + len, 0, LIST_MIN - len);
      len = LIST_MIN;
    }
    handle(from, pkt, (int)len, now);
    expire(now);
  }
  /* rooms counted and rooms in use must agree */
  int used = 0;
  for (int r = 0; r < MAX_ROOMS; ++r) used += g_room[r].used;
  if (used != g_nrooms) __builtin_trap();
  return 0;
}
