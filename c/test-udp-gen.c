// Tests of the generator sxudp_gen.h. Built and run by "make -B ENCRYPTION=1
// test". One list per translation unit: types 1 to 4 are received, 32769 to
// 32771 are sent with the same layouts, and the packets for the received
// types are built with sx_udp_seal.
#include "sxudp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      failures++;                                                              \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
    }                                                                          \
  } while (0)

#define KEY128 "00112233445566778899AABBCCDDEEFF"
#define NOW 1800000000u

struct cfg_set {
  uint64_t id;
  double value;
};
struct sample {
  uint32_t seq;
  uint16_t port;
  uint16_t flags;
};

// what the handlers saw
static int calls;
static void *seen_ctx;
static struct cfg_set seen_cfg;
static struct sample seen_samples[100];
static size_t seen_count;

static void sx_on_cfg_set(const struct cfg_set *m, void *ctx) {
  calls++, seen_ctx = ctx, seen_cfg = *m;
}
static void sx_on_samples(const struct sample *m, size_t count, void *ctx) {
  calls++, seen_ctx = ctx, seen_count = count;
  memcpy(seen_samples, m, count * sizeof(*m));
}
static void sx_on_ping(void *ctx) { calls++, seen_ctx = ctx; }
static void sx_on_few(const struct sample *m, size_t count, void *ctx) {
  calls++, seen_ctx = ctx, seen_count = count;
  (void)m;
}

#define SX_UDP_TYPES(RX, TX, RXA, TXA, RX0, TX0)                               \
  RX(1, cfg_set, struct cfg_set)                                               \
  RXA(2, samples, struct sample, 100)                                          \
  RX0(3, ping)                                                                 \
  TX(32769, cfg_set_tx, struct cfg_set)                                        \
  TXA(32770, samples_tx, struct sample, 100)                                   \
  TX0(32771, ping_tx)                                                          \
  RXA(4, few, struct sample, 2)
#include "sxudp_gen.h"

// allocations inside OpenSSL, counted by the hooks main installs
static unsigned long allocs;

static void *cmalloc(size_t n, const char *f, int l) {
  (void)f, (void)l;
  allocs++;
  return malloc(n);
}
static void *crealloc(void *p, size_t n, const char *f, int l) {
  (void)f, (void)l;
  allocs++;
  return realloc(p, n);
}
static void cfree(void *p, const char *f, int l) {
  (void)f, (void)l;
  free(p);
}

static const struct cfg_set cfg = {7, 2.5};
static const struct sample three[3] = {{1, 80, 0}, {2, 443, 1}, {3, 53, 2}};
static const struct sample many[101];

static void testTable(void) {
  static const struct sx_udp_type want[] = {
      {1, 16, 1, 1},     {2, 8, 100, 0},     {3, 0, 0, 1},
      {32769, 16, 1, 1}, {32770, 8, 100, 0}, {32771, 0, 0, 1},
      {4, 8, 2, 0}};
  CHECK(7 == SX_UDP_NTYPES);
  CHECK(834 == SX_UDP_LARGEST_PACKET);
  for (size_t i = 0; i < 7; i++)
    CHECK(want[i].id == sx_udp_types[i].id &&
          want[i].size == sx_udp_types[i].size &&
          want[i].max == sx_udp_types[i].max &&
          want[i].fixed == sx_udp_types[i].fixed);
}

static void testPack(void) {
  struct sx_udp u;
  CHECK(0 == sx_udp_init(&u, KEY128, 3, sx_udp_types, SX_UDP_NTYPES));
  _Alignas(8) uint8_t pkt[1000];
  uint16_t type;
  size_t n;

  CHECK(50 == sx_udp_pack_cfg_set_tx(&u, NOW, &cfg, pkt));
  CHECK(0 == sx_udp_open(&u, NOW, pkt, 50, &type, &n));
  CHECK(32769 == type && 16 == n && 0 == memcmp(pkt + 16, &cfg, 16));

  // the message built in place at out + 16
  struct cfg_set *in_place = (struct cfg_set *)(pkt + 16);
  *in_place = cfg;
  CHECK(50 == sx_udp_pack_cfg_set_tx(&u, NOW, in_place, pkt));
  CHECK(0 == sx_udp_open(&u, NOW, pkt, 50, &type, &n));
  CHECK(32769 == type && 16 == n && 0 == memcmp(pkt + 16, &cfg, 16));

  CHECK(58 == sx_udp_pack_samples_tx(&u, NOW, three, 3, pkt));
  CHECK(0 == sx_udp_open(&u, NOW, pkt, 58, &type, &n));
  CHECK(32770 == type && 24 == n && 0 == memcmp(pkt + 16, three, 24));
  CHECK(34 == sx_udp_pack_samples_tx(&u, NOW, NULL, 0, pkt));
  CHECK(0 == sx_udp_open(&u, NOW, pkt, 34, &type, &n));
  CHECK(32770 == type && 0 == n);
  CHECK(834 == sx_udp_pack_samples_tx(&u, NOW, many, 100, pkt));
  CHECK(SX_UDP_ESIZE == sx_udp_pack_samples_tx(&u, NOW, many, 101, pkt));

  CHECK(34 == sx_udp_pack_ping_tx(&u, NOW, pkt));
  CHECK(0 == sx_udp_open(&u, NOW, pkt, 34, &type, &n));
  CHECK(32771 == type && 0 == n);
  sx_udp_free(&u);
}

static void testParse(void) {
  struct sx_udp u;
  CHECK(0 == sx_udp_init(&u, KEY128, 3, sx_udp_types, SX_UDP_NTYPES));
  _Alignas(8) uint8_t pkt[1000];
  int ctx;

  calls = 0;
  int len = sx_udp_seal(&u, NOW, 1, &cfg, 16, pkt);
  CHECK(0 == sx_udp_parse(&u, NOW, pkt, (size_t)len, &ctx));
  CHECK(1 == calls && &ctx == seen_ctx && 7 == seen_cfg.id &&
        2.5 == seen_cfg.value);

  len = sx_udp_seal(&u, NOW, 2, three, 24, pkt);
  CHECK(0 == sx_udp_parse(&u, NOW, pkt, (size_t)len, &ctx));
  CHECK(2 == calls && &ctx == seen_ctx && 3 == seen_count &&
        0 == memcmp(seen_samples, three, 24));

  len = sx_udp_seal(&u, NOW, 2, NULL, 0, pkt);
  CHECK(0 == sx_udp_parse(&u, NOW, pkt, (size_t)len, NULL));
  CHECK(3 == calls && NULL == seen_ctx && 0 == seen_count);

  len = sx_udp_seal(&u, NOW, 2, many, 800, pkt);
  CHECK(0 == sx_udp_parse(&u, NOW, pkt, (size_t)len, NULL));
  CHECK(4 == calls && 100 == seen_count);

  len = sx_udp_seal(&u, NOW, 3, NULL, 0, pkt);
  CHECK(0 == sx_udp_parse(&u, NOW, pkt, (size_t)len, &ctx));
  CHECK(5 == calls && &ctx == seen_ctx);
  sx_udp_free(&u);
}

static void testParseDrops(void) {
  struct sx_udp u;
  CHECK(0 == sx_udp_init(&u, KEY128, 3, sx_udp_types, SX_UDP_NTYPES));
  _Alignas(8) uint8_t pkt[1000];
  static const uint8_t zeros[24];
#define TRY(type, n)                                                           \
  (sx_udp_seal(&u, NOW, type, zeros, n, pkt),                                  \
   sx_udp_parse(&u, NOW, pkt, 34 + (n), NULL))

  calls = 0;
  CHECK(SX_UDP_ENOHANDLER == TRY(32769, 16));
  CHECK(SX_UDP_ENOHANDLER == TRY(32771, 0));
  CHECK(SX_UDP_ETYPE == TRY(9, 0));
  CHECK(SX_UDP_ESIZE == TRY(1, 8));
  CHECK(SX_UDP_ESIZE == TRY(2, 12));
  // 101 elements: 842 bytes is over SX_UDP_LARGEST_PACKET (834), so the early
  // length check refuses it, not the count check
  sx_udp_seal(&u, NOW, 2, many, 808, pkt);
  CHECK(SX_UDP_ESIZE == sx_udp_parse(&u, NOW, pkt, 842, NULL));
  // count against max of an array type: 2 of 2 pass, 3 of 2 are refused
  int before_few = calls;
  CHECK(0 == TRY(4, 16));
  CHECK(before_few + 1 == calls && 2 == seen_count);
  CHECK(SX_UDP_ESIZE == TRY(4, 24));
  CHECK(before_few + 1 == calls);
  CHECK(SX_UDP_ESIZE == TRY(3, 1));
  CHECK(SX_UDP_ESIZE == TRY(32769, 8)); // the length before the handler
  CHECK(SX_UDP_ESHORT == sx_udp_parse(&u, NOW, pkt, 33, NULL));

  // longer than the largest packet: refused before the AES-GCM pass, which
  // allocates for a rejected packet with OpenSSL 4
  sx_udp_seal(&u, NOW, 2, many, 800, pkt);
  unsigned long before = allocs;
  CHECK(SX_UDP_ESIZE ==
        sx_udp_parse(&u, NOW, pkt, SX_UDP_LARGEST_PACKET + 1, NULL));
  CHECK(before == allocs);
  CHECK(1 == calls); // only the 2 elements of type 4
#undef TRY
  sx_udp_free(&u);
}

static void testNoAllocs(void) {
  struct sx_udp u;
  CHECK(0 == sx_udp_init(&u, KEY128, 3, sx_udp_types, SX_UDP_NTYPES));
  _Alignas(8) uint8_t pkt[100];
  unsigned long valid = 0, rejected = 0;
  for (int i = 0; i < 100000; i++) {
    int bad = i % 4 == 3;
    unsigned long before = allocs;
    CHECK(50 == sx_udp_pack_cfg_set_tx(&u, NOW, &cfg, pkt));
    CHECK(50 == sx_udp_seal(&u, NOW, 1, &cfg, 16, pkt));
    if (bad)
      pkt[49] ^= 1;
    CHECK((bad ? SX_UDP_EAUTH : 0) == sx_udp_parse(&u, NOW, pkt, 50, NULL));
    *(bad ? &rejected : &valid) += allocs - before;
  }
  CHECK(0 == valid);
#if OPENSSL_VERSION_MAJOR < 4
  CHECK(0 == rejected);
#else
  // OpenSSL 4 records "bad decrypt" in its error queue, which allocates
  printf("%s: %lu allocations in 25000 rejected packets\n",
         OpenSSL_version(OPENSSL_VERSION), rejected);
#endif
  sx_udp_free(&u);
}

int main(void) {
  if (CRYPTO_set_mem_functions(cmalloc, crealloc, cfree) != 1) {
    puts("CRYPTO_set_mem_functions failed");
    return 1;
  }
  testTable();
  testPack();
  testParse();
  testParseDrops();
  testNoAllocs();

  if (failures > 0) {
    printf("%d checks FAILED\n", failures);
    return 1;
  }
  puts("C UDP generator tests OK");
  return 0;
}
