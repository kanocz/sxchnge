#define _DEFAULT_SOURCE // usleep under -std=c11 on glibc
// UDP ctl: binds 127.0.0.1:3458, sends cfg_set and samples to the node at
// 127.0.0.1:3457 and prints the cfg_ack. Uses the socket variant of the UDP
// mode. Usage: udp-ctl <AES key in hex>
#include "../../sxchnge.h"

#include <stdio.h>
#include <unistd.h>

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

static void cfgAckHandler(void *data, size_t size, struct SXUDP *u) {
  (void)size, (void)u;
  const struct cfg_ack *m = data;
  printf("cfg_ack received: id %llu\n", (unsigned long long)m->id);
}

static const struct SXUDPType types[] = {
    {1, sizeof(struct cfg_set), 1, 1, NULL},    // send-only cfg_set
    {2, sizeof(struct sample), 100, 0, NULL},   // send-only samples
    {32769, sizeof(struct cfg_ack), 1, 1, cfgAckHandler},
};

int main(int argc, char **argv) {
  // line by line also into a pipe or a file: a log is read while we run
  setvbuf(stdout, NULL, _IOLBF, 0);
  if (argc != 2) {
    puts("usage: udp-ctl <AES key in hex>");
    return -1;
  }

  struct SXUDP u = {.Types = types,
                    .NTypes = sizeof(types) / sizeof(types[0]),
                    .AESKey = argv[1],
                    .Window = 3,
                    .ReadTimeout = {.tv_sec = 1}};
  int rc = SXUDPOpen("127.0.0.1", 3458, "127.0.0.1", 3457, &u);
  if (0 != rc) {
    printf("SXUDPOpen returned %d\n", rc);
    return -1;
  }

  usleep(500000);
  struct cfg_set cfg = {.id = 333, .value = 12.345678};
  rc = SXUDPWriteMsg(&u, 1, &cfg, sizeof(cfg));
  if (rc)
    printf("SXUDPWriteMsg returned %d\n", rc);
  struct sample samples[3] = {{1, 80, 0}, {2, 443, 0}, {3, 53, 0}};
  rc = SXUDPWriteMsg(&u, 2, samples, sizeof(samples));
  if (rc)
    printf("SXUDPWriteMsg returned %d\n", rc);

  puts("All done, waiting for Ctrl-C");
  for (;;) {
    rc = SXUDPProcessMsg(&u);
    // -11 is a read timeout; any other negative code is a dropped packet or a
    // socket error, and the socket stays usable
    if (rc && rc != -11)
      printf("dropped packet: %d\n", rc);
  }
}
