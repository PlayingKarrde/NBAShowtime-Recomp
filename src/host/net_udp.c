// Non-blocking UDP sockets (see net_udp.h).
#include "net_udp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mmsystem.h>
typedef int socklen_t;
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

int net_init(void) {
#ifdef _WIN32
  WSADATA w;
  /* waits (select, Sleep) are otherwise rounded up to the 15.6 ms system tick: lockstep waits
     for packets many times a second, so ask for 1 ms for as long as the program runs */
  timeBeginPeriod(1);
  return WSAStartup(MAKEWORD(2, 2), &w) == 0 ? 0 : -1;
#else
  return 0;
#endif
}

int net_open(uint16_t port) {
  const int s = (int)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s < 0) return -1;
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons(port);
  if (bind(s, (struct sockaddr*)&a, sizeof a) != 0) { net_close(s); return -1; }
#ifdef _WIN32
  u_long nb = 1;
  ioctlsocket((SOCKET)s, FIONBIO, &nb);
#else
  fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
  return s;
}

void net_close(int sock) {
  if (sock < 0) return;
#ifdef _WIN32
  closesocket((SOCKET)sock);
#else
  close(sock);
#endif
}

int net_resolve(const char* host_port, uint16_t default_port, NetAddr* out) {
  char host[256];
  snprintf(host, sizeof host, "%s", host_port);
  uint16_t port = default_port;
  char* colon = strrchr(host, ':');
  if (colon) { port = (uint16_t)atoi(colon + 1); *colon = 0; }
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return -1;
  out->ip = ((struct sockaddr_in*)res->ai_addr)->sin_addr.s_addr;
  out->port = port;
  freeaddrinfo(res);
  return 0;
}

int net_send(int sock, const NetAddr* to, const void* data, int len) {
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = to->ip;
  a.sin_port = htons(to->port);
  return (int)sendto(sock, (const char*)data, len, 0, (struct sockaddr*)&a, sizeof a);
}

int net_recv(int sock, NetAddr* from, void* buf, int cap) {
  struct sockaddr_in a;
  socklen_t al = sizeof a;
  const int n = (int)recvfrom(sock, (char*)buf, cap, 0, (struct sockaddr*)&a, &al);
  if (n < 0) {
#ifdef _WIN32
    const int e = WSAGetLastError();
    return (e == WSAEWOULDBLOCK || e == WSAECONNRESET) ? 0 : -1; /* ICMP port unreachable shows as a reset */
#else
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED || errno == EINTR) ? 0 : -1;
#endif
  }
  from->ip = a.sin_addr.s_addr;
  from->port = ntohs(a.sin_port);
  return n;
}

int net_wait(int sock, int64_t us) {
  if (us < 0) us = 0;
  fd_set r;
  FD_ZERO(&r);
  FD_SET(sock, &r);
  struct timeval tv = {(long)(us / 1000000), (long)(us % 1000000)};
  return select(sock + 1, &r, NULL, NULL, &tv) > 0;
}

int net_addr_equal(const NetAddr* a, const NetAddr* b) { return a->ip == b->ip && a->port == b->port; }

void net_addr_str(const NetAddr* a, char* out, int cap) {
  const uint8_t* b = (const uint8_t*)&a->ip;
  snprintf(out, (size_t)cap, "%u.%u.%u.%u:%u", b[0], b[1], b[2], b[3], a->port);
}

int net_local_ip(const NetAddr* toward, uint32_t* ip) {
  /* connecting a UDP socket sends nothing: it only picks the route and so the source address */
  const int s = (int)socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s < 0) return -1;
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = toward->ip;
  a.sin_port = htons(toward->port ? toward->port : 9);
  socklen_t al = sizeof a;
  int ok = connect(s, (struct sockaddr*)&a, sizeof a) == 0 && getsockname(s, (struct sockaddr*)&a, &al) == 0;
  net_close(s);
  if (!ok) return -1;
  *ip = a.sin_addr.s_addr;
  return 0;
}

int net_local_port(int sock) {
  struct sockaddr_in a;
  socklen_t al = sizeof a;
  if (getsockname(sock, (struct sockaddr*)&a, &al) != 0) return -1;
  return ntohs(a.sin_port);
}
