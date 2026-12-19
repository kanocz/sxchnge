// UDP node: listens on 127.0.0.1:3457, prints cfg_set and samples from ctl
// and answers each cfg_set with cfg_ack. Uses the generated variant of the UDP
// mode with its own socket loop. Usage: udp-node <AES key in hex>
#define _DEFAULT_SOURCE // POSIX socket functions under -std=c11 on glibc
#include "../../sxudp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

// ids 1 and 2 go from ctl to node, 32769 from node to ctl. No padding in the
// structs: they are sent as they are in memory.
#pragma GCC diagnostic push
#pragma GCC diagnostic warning "-Wpadded"
struct cfg_set {
  uint64_t id;
  double value;
};
struct sample {
  uint32_t seq;
  uint16_t port;
  uint16_t flags;
};
struct cfg_ack {
  uint64_t id;
};
#pragma GCC diagnostic pop

// what the handlers need to answer
struct ctx {
  struct sx_udp *u;
  int sock;
  uint32_t now;
  const struct sockaddr_in *from;
};

static void sx_on_cfg_set(const struct cfg_set *m, void *ctx);
static void sx_on_samples(const struct sample *m, size_t count, void *ctx);

#define SX_UDP_TYPES(RX, TX, RXA, TXA, RX0, TX0)                               \
  RX(1, cfg_set, struct cfg_set)                                               \
  RXA(2, samples, struct sample, 100)                                          \
  TX(32769, cfg_ack, struct cfg_ack)
#include "../../sxudp_gen.h"

static void sx_on_cfg_set(const struct cfg_set *m, void *ctx) {
  struct ctx *c = ctx;
  printf("cfg_set received: id %llu, value %f\n", (unsigned long long)m->id,
         m->value);
  struct cfg_ack ack = {.id = m->id};
  _Alignas(8) uint8_t out[SX_UDP_OVERHEAD + sizeof(ack)];
  int n = sx_udp_pack_cfg_ack(c->u, c->now, &ack, out);
  if (n < 0)
    printf("answer failed: %d\n", n);
  else if (sendto(c->sock, out, (size_t)n, 0, (const struct sockaddr *)c->from,
                  sizeof(*c->from)) < 0)
    printf("answer failed: %s\n", strerror(errno));
}

static void sx_on_samples(const struct sample *m, size_t count, void *ctx) {
  (void)ctx;
  printf("samples received: %zu, last seq %u\n", count,
         count ? m[count - 1].seq : 0);
}

int main(int argc, char **argv) {
  // line by line also into a pipe or a file: a log is read while we run
  setvbuf(stdout, NULL, _IOLBF, 0);
  if (argc != 2) {
    puts("usage: udp-node <AES key in hex>");
    return -1;
  }

  struct sx_udp u;
  int rc = sx_udp_init(&u, argv[1], 3, sx_udp_types, SX_UDP_NTYPES);
  if (rc) {
    printf("sx_udp_init returned %d\n", rc);
    return -1;
  }

  int sock = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(3457)};
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    perror("bind");
    return -1;
  }

  // one byte more than the largest packet: a longer datagram arrives cut to
  // the buffer and sx_udp_parse refuses it with -6 before decryption
  _Alignas(8) uint8_t buf[SX_UDP_LARGEST_PACKET + 1];
  puts("All done, waiting for Ctrl-C");
  for (;;) {
    struct sockaddr_in from;
    socklen_t flen = sizeof(from);
    ssize_t len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from,
                           &flen);
    if (len < 0)
      continue;
    uint32_t now = (uint32_t)time(NULL);
    struct ctx c = {&u, sock, now, &from};
    rc = sx_udp_parse(&u, now, buf, (size_t)len, &c);
    if (rc)
      printf("dropped packet: %d\n", rc);
  }
}
