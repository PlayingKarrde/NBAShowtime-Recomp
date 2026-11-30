// A small non-blocking UDP socket wrapper (BSD sockets / Winsock), IPv4.
#ifndef NBA_NET_UDP_H
#define NBA_NET_UDP_H

#include <stdint.h>

typedef struct {
  uint32_t ip;   /* network byte order */
  uint16_t port; /* host byte order */
} NetAddr;

int net_init(void);                      /* 0 on success */
int net_open(uint16_t port);             /* bind to port (0 = any); returns a socket or -1 */
void net_close(int sock);
int net_resolve(const char* host_port, uint16_t default_port, NetAddr* out); /* "host[:port]" */
int net_send(int sock, const NetAddr* to, const void* data, int len);
int net_recv(int sock, NetAddr* from, void* buf, int cap); /* bytes, 0 = nothing waiting, -1 = error */
/* wait until a packet is waiting or `us` microseconds pass: 1 = packet, 0 = time up */
int net_wait(int sock, int64_t us);
int net_addr_equal(const NetAddr* a, const NetAddr* b);
void net_addr_str(const NetAddr* a, char* out, int cap);
/* this machine's own address on the way to `toward` (its LAN address behind a router), and the
   port a socket is bound to; 0 / -1 if unknown */
int net_local_ip(const NetAddr* toward, uint32_t* ip);
int net_local_port(int sock);

#endif
