/* The DNS proxy (docs/network.md, "DNS"): the /dev/socket/dnsproxyd endpoint that bionic's getaddrinfo and the
 * resolver's resnsend use, served while the network is on (sock.c gates it on net_on()). Names are answered with fake
 * addresses from 198.18.0.0/15; dnsproxy_name_for says which name a fake address stands for (inet.c). */
#ifndef XIAOJI_DNSPROXY_H
#define XIAOJI_DNSPROXY_H

#include <stdint.h>

#include "sock.h"

#define DNSPROXY_PATH "/dev/socket/dnsproxyd"

/* The endpoint's operations (sock.c: sock_endpoint_ops). */
const sock_ops *dnsproxy_ops(void);

/* The name a fake address (host order, 198.18.0.0/15) stands for, or NULL when no live name has it. The string is
 * owned by the name table: it stays valid until the slot is reused, so a caller uses it at once. */
const char *dnsproxy_name_for(uint32_t ipv4_host_order);
/* 1 when the address is in the fake range (198.18.0.0/15), whether or not a live name has it. */
int dnsproxy_fake(uint32_t ipv4_host_order);

#endif
