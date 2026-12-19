// Tests of the UDP core in sxudp.h and of the socket variant in sxchnge.h.
// Built and run by "make -B ENCRYPTION=1 test"; the packets are checked
// against the shared test vector of the Go tests.
#define _DEFAULT_SOURCE

#include "sxchnge.h"
#include "sxudp.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int failures;
#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      failures++;                                                              \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
    }                                                                          \
  } while (0)

#define KEY128 "00112233445566778899AABBCCDDEEFF"
#define VTIME 1800000000u
#define VECTOR1                                                                \
  "72d0cda400d2496b08070605040302015cc4e0f5836ac64ac07b518abfcd2632e72d72d4f1" \
  "bca368ac109de7308df6b620ec"
#define VECTOR2                                                                \
  "72d0cda400d2496b09070605040302014e8ec9ae8815404166137eca8995a37cb358"

static const struct sx_udp_type vtable[] = {
    {1, 16, 1, 1}, {2, 8, 100, 0}, {3, 1, 1200, 0}, {32768, 0, 0, 1}};
#define NV (sizeof(vtable) / sizeof(vtable[0]))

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

// decodes hex into out, returns the number of bytes
static size_t unhex(const char *hex, uint8_t *out) {
  size_t n = strlen(hex) / 2;
  for (size_t i = 0; i < n; i++) {
    unsigned int b;
    sscanf(hex + 2 * i, "%2x", &b);
    out[i] = (uint8_t)b;
  }
  return n;
}

// the endpoint of the vector, with the counter of vector 1
static void vectorInit(struct sx_udp *u, uint32_t window) {
  CHECK(0 == sx_udp_init(u, KEY128, window, vtable, NV));
  u->counter = 0x0102030405060708u;
}

static void testVector(void) {
  struct sx_udp u;
  vectorInit(&u, 3);
  static const uint8_t tag[4] = {0x72, 0xd0, 0xcd, 0xa4};
  CHECK(0 == memcmp(u.tag, tag, 4));

  uint8_t data[16], want[100], pkt[100];
  for (int i = 0; i < 16; i++)
    data[i] = (uint8_t)i;
  size_t wlen = unhex(VECTOR1, want);
  CHECK(50 == sx_udp_seal(&u, VTIME, 1, data, 16, pkt));
  CHECK(50 == wlen && 0 == memcmp(pkt, want, wlen));

  // the data built in place at out + 16
  u.counter = 0x0102030405060708u;
  memcpy(pkt + 16, data, 16);
  CHECK(50 == sx_udp_seal(&u, VTIME, 1, pkt + 16, 16, pkt));
  CHECK(0 == memcmp(pkt, want, wlen));

  uint16_t type = 0;
  size_t n = 99;
  CHECK(0 == sx_udp_open(&u, VTIME, pkt, 50, &type, &n));
  CHECK(1 == type && 16 == n && 0 == memcmp(pkt + 16, data, 16));

  wlen = unhex(VECTOR2, want);
  CHECK(34 == sx_udp_seal(&u, VTIME, 32768, NULL, 0, pkt));
  CHECK(34 == wlen && 0 == memcmp(pkt, want, wlen));
  CHECK(0 == sx_udp_open(&u, VTIME, pkt, 34, &type, &n));
  CHECK(32768 == type && 0 == n);

  // no datagram is longer: refused before out is touched
  CHECK(SX_UDP_ESIZE == sx_udp_seal(&u, VTIME, 3, data, 65474, NULL));
  sx_udp_free(&u);
}

static void testOpenDrops(void) {
  struct sx_udp u;
  vectorInit(&u, 3);
  uint8_t good[50], pkt[50];
  uint16_t type;
  size_t n;
  unhex(VECTOR1, good);
#define TRY(len, now)                                                          \
  (memcpy(pkt, good, sizeof(good)), sx_udp_open(&u, now, pkt, len, &type, &n))

  CHECK(SX_UDP_ESHORT == TRY(33, VTIME));
  good[0] ^= 1;
  CHECK(SX_UDP_ETABLE == TRY(50, VTIME));
  good[0] ^= 1;
  CHECK(SX_UDP_ETIME == TRY(50, VTIME + 4));
  CHECK(SX_UDP_ETIME == TRY(50, VTIME - 4));
  CHECK(0 == TRY(50, VTIME + 3));
  CHECK(0 == TRY(50, VTIME - 3));
  for (size_t i = 4; i < sizeof(good); i++) {
    good[i] ^= 1;
    // the high bytes of the time leave the window
    int want = i >= 5 && i < 8 ? SX_UDP_ETIME : SX_UDP_EAUTH;
    int got = TRY(50, VTIME);
    if (got != want)
      printf("byte %zu: %d, want %d\n", i, got, want);
    CHECK(got == want);
    good[i] ^= 1;
  }

  // a rejected packet leaves no unauthenticated plaintext behind
  static const uint8_t zeros[18];
  good[49] ^= 1;
  CHECK(SX_UDP_EAUTH == TRY(50, VTIME));
  CHECK(0 == memcmp(pkt + 16, zeros, 18));
  good[49] ^= 1;
#undef TRY

  // longer than any UDP datagram: refused without reading past the header
  static uint8_t big[SX_UDP_MAX_PACKET + 1];
  memcpy(big, good, 16);
  CHECK(SX_UDP_ESIZE == sx_udp_open(&u, VTIME, big, sizeof(big), &type, &n));
  sx_udp_free(&u);
}

static void testTimeWrap(void) {
  struct sx_udp u;
  vectorInit(&u, 10);
  uint8_t pkt[34];
  uint16_t type;
  size_t n;
  CHECK(34 == sx_udp_seal(&u, 0xFFFFFFFEu, 32768, NULL, 0, pkt));
  CHECK(0 == sx_udp_open(&u, 5, pkt, 34, &type, &n));
  CHECK(34 == sx_udp_seal(&u, 0xFFFFFFF0u, 32768, NULL, 0, pkt));
  CHECK(SX_UDP_ETIME == sx_udp_open(&u, 5, pkt, 34, &type, &n));
  sx_udp_free(&u);
}

static void testTypeRules(void) {
  // the four rows of the spec
  struct sx_udp_type one = {1, 24, 1, 1}, some = {2, 16, 100, 0},
                     bytes = {3, 1, 1200, 0}, none = {4, 0, 0, 1};
  CHECK(sx_udp_fits(&one, 24));
  CHECK(!sx_udp_fits(&one, 0) && !sx_udp_fits(&one, 48));
  CHECK(sx_udp_fits(&some, 0) && sx_udp_fits(&some, 16));
  CHECK(sx_udp_fits(&some, 1600));
  CHECK(!sx_udp_fits(&some, 15) && !sx_udp_fits(&some, 1616));
  CHECK(sx_udp_fits(&bytes, 0) && sx_udp_fits(&bytes, 1200));
  CHECK(!sx_udp_fits(&bytes, 1201));
  CHECK(sx_udp_fits(&none, 0) && !sx_udp_fits(&none, 1));

  struct sx_udp u;
  struct sx_udp_type overflow = {1, 1u << 31, 2, 0}, empty = {1, 0, 5, 0},
                     largest = {1, 65473, 1, 1}, larger = {1, 65474, 1, 1},
                     dup[2] = {{7, 1, 1, 0}, {7, 1, 1, 0}};
  CHECK(SX_UDP_ECONFIG == sx_udp_init(&u, KEY128, 3, &overflow, 1));
  sx_udp_free(&u); // safe after a failed init
  CHECK(SX_UDP_ECONFIG == sx_udp_init(&u, KEY128, 3, &empty, 1));
  CHECK(SX_UDP_ECONFIG == sx_udp_init(&u, KEY128, 3, &larger, 1));
  CHECK(SX_UDP_ECONFIG == sx_udp_init(&u, KEY128, 3, dup, 2));
  CHECK(SX_UDP_ECONFIG == sx_udp_init(&u, KEY128, 0, vtable, NV));
  CHECK(SX_UDP_ECONFIG == sx_udp_init(&u, KEY128, 0x80000000u, vtable, NV));
  CHECK(0 == sx_udp_init(&u, KEY128, 3, &largest, 1));
  sx_udp_free(&u);
}

static void testInitKey(void) {
  struct sx_udp u, v;
  const char *bad[] = {"", "xyz", "00112233445566778899AABBCCDDEE",
                       "00112233445566778899AABBCCDDEEFG"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    CHECK(SX_UDP_EKEY == sx_udp_init(&u, bad[i], 3, vtable, NV));
  const char *good[] = {KEY128, KEY128 "0011223344556677", KEY128 KEY128};
  for (size_t i = 0; i < 3; i++) {
    CHECK(0 == sx_udp_init(&u, good[i], 3, vtable, NV));
    sx_udp_free(&u);
  }
  CHECK(0 == sx_udp_init(&u, KEY128, 3, vtable, NV));
  CHECK(0 == sx_udp_init(&v, KEY128, 3, vtable, NV));
  CHECK(u.counter != v.counter);
  sx_udp_free(&u);
  sx_udp_free(&v);
}

static void testOrder(void) {
  struct sx_udp_type rev[NV];
  for (size_t i = 0; i < NV; i++)
    rev[i] = vtable[NV - 1 - i];
  struct sx_udp u;
  CHECK(0 == sx_udp_init(&u, KEY128, 3, rev, NV));
  u.counter = 0x0102030405060708u;
  uint8_t data[16], want[50], pkt[50];
  for (int i = 0; i < 16; i++)
    data[i] = (uint8_t)i;
  unhex(VECTOR1, want);
  CHECK(50 == sx_udp_seal(&u, VTIME, 1, data, 16, pkt));
  CHECK(0 == memcmp(pkt, want, sizeof(want))); // the tag and the key
  sx_udp_free(&u);
}

static void testNoAllocs(void) {
  struct sx_udp u;
  vectorInit(&u, 3);
  uint8_t data[16] = {0}, pkt[50];
  uint16_t type;
  size_t n;
  unsigned long valid = 0, rejected = 0;
  for (int i = 0; i < 100000; i++) {
    int bad = i % 4 == 3;
    unsigned long before = allocs;
    CHECK(50 == sx_udp_seal(&u, VTIME, 1, data, 16, pkt));
    if (bad)
      pkt[49] ^= 1;
    CHECK((bad ? SX_UDP_EAUTH : 0) == sx_udp_open(&u, VTIME, pkt, 50, &type, &n));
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

// The socket variant: the vector table with a callback for every type.
static struct {
  int count;
  uint16_t type;
  size_t size;
  uint8_t data[1200];
  struct SXUDP *u;
} seen;

static void record(uint16_t type, void *data, size_t size, struct SXUDP *u) {
  seen.count++;
  seen.type = type;
  seen.size = size;
  seen.u = u;
  CHECK(size <= sizeof(seen.data));
  if (size > 0 && size <= sizeof(seen.data))
    memcpy(seen.data, data, size);
}
static void on1(void *d, size_t n, struct SXUDP *u) { record(1, d, n, u); }
static void on2(void *d, size_t n, struct SXUDP *u) { record(2, d, n, u); }
static void on3(void *d, size_t n, struct SXUDP *u) { record(3, d, n, u); }
static void on32768(void *d, size_t n, struct SXUDP *u) {
  record(32768, d, n, u);
}

static const struct SXUDPType stable[] = {{1, 16, 1, 1, on1},
                                          {2, 8, 100, 0, on2},
                                          {3, 1, 1200, 0, on3},
                                          {32768, 0, 0, 1, on32768}};
#define LARGEST (1200 + SX_UDP_OVERHEAD) // packet of the vector table

static uint8_t msg[1200];

// Two free UDP ports on 127.0.0.1, found by binding to port 0.
static void freePorts(uint16_t *a, uint16_t *b) {
  int s[2];
  uint16_t *p[2] = {a, b};
  for (int i = 0; i < 2; i++) {
    struct sockaddr_in addr = {.sin_family = AF_INET,
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof(addr);
    s[i] = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(0 == bind(s[i], (struct sockaddr *)&addr, len));
    CHECK(0 == getsockname(s[i], (struct sockaddr *)&addr, &len));
    *p[i] = ntohs(addr.sin_port);
  }
  close(s[0]);
  close(s[1]);
}

static struct SXUDP mkUDP(const struct SXUDPType *types) {
  return (struct SXUDP){.socket = 99,
                        .Types = types,
                        .NTypes = NV,
                        .AESKey = KEY128,
                        .Window = 3,
                        .ReadTimeout = {1, 0}};
}

// a and b on 127.0.0.1, each connected to the other
static void openPair(struct SXUDP *a, struct SXUDP *b) {
  uint16_t pa, pb;
  freePorts(&pa, &pb);
  *a = mkUDP(stable);
  *b = mkUDP(stable);
  CHECK(0 == SXUDPOpen("127.0.0.1", pa, "127.0.0.1", pb, a));
  CHECK(0 == SXUDPOpen("127.0.0.1", pb, "127.0.0.1", pa, b));
}

// u, and a plain socket on the port u is connected to; returns the socket
static int openRaw(struct SXUDP *u, const struct SXUDPType *types) {
  uint16_t pu, pr;
  freePorts(&pu, &pr);
  *u = mkUDP(types);
  CHECK(0 == SXUDPOpen("127.0.0.1", pu, "127.0.0.1", pr, u));
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in addr = {.sin_family = AF_INET,
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                             .sin_port = htons(pr)};
  CHECK(0 == bind(s, (struct sockaddr *)&addr, sizeof(addr)));
  addr.sin_port = htons(pu);
  CHECK(0 == connect(s, (struct sockaddr *)&addr, sizeof(addr)));
  return s;
}

// from sends one message to to, which runs its callback
static void sendOne(struct SXUDP *from, struct SXUDP *to, uint16_t type,
                    uint32_t len) {
  seen.count = 0;
  CHECK(0 == SXUDPWriteMsg(from, type, msg, len));
  CHECK(0 == SXUDPProcessMsg(to));
  CHECK(1 == seen.count && type == seen.type && len == seen.size);
  CHECK(to == seen.u && 0 == memcmp(seen.data, msg, len));
}

static void testSocketRoundTrip(void) {
  struct SXUDP a, b;
  openPair(&a, &b);
  static const struct {
    uint16_t type;
    uint32_t len;
  } cases[] = {{1, 16}, {2, 0}, {2, 24}, {2, 800}, {3, 1200}, {32768, 0}};
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    sendOne(&a, &b, cases[i].type, cases[i].len);
    sendOne(&b, &a, cases[i].type, cases[i].len);
  }
  CHECK(0 == SXUDPClose(&a) && -1 == a.socket);
  CHECK(0 == SXUDPClose(&b) && -1 == b.socket);
}

static void testSocketDrops(void) {
  // type 32768 has no handler on this side
  struct SXUDPType types[NV];
  memcpy(types, stable, sizeof(types));
  types[3].Callback = NULL;
  struct SXUDP u;
  int raw = openRaw(&u, types);

  struct sx_udp core;
  CHECK(0 == sx_udp_init(&core, KEY128, 3, vtable, NV));
  uint32_t now = (uint32_t)time(NULL);
  uint8_t pkt[100];
  seen.count = 0;
#define DROP(want, len)                                                        \
  do {                                                                         \
    CHECK((ssize_t)(len) == send(raw, pkt, len, 0));                           \
    CHECK(want == SXUDPProcessMsg(&u));                                        \
  } while (0)

  CHECK(50 == sx_udp_seal(&core, now, 1, msg, 16, pkt));
  DROP(-1, 33);
  pkt[0] ^= 1;
  DROP(-2, 50);
  CHECK(50 == sx_udp_seal(&core, now + 10, 1, msg, 16, pkt));
  DROP(-3, 50);
  CHECK(50 == sx_udp_seal(&core, now, 1, msg, 16, pkt));
  pkt[49] ^= 1;
  DROP(-4, 50);
  CHECK(34 == sx_udp_seal(&core, now, 4, NULL, 0, pkt));
  DROP(-5, 34);
  CHECK(49 == sx_udp_seal(&core, now, 1, msg, 15, pkt));
  DROP(-6, 49);
  CHECK(34 == sx_udp_seal(&core, now, 32768, NULL, 0, pkt));
  DROP(-7, 34);
  CHECK(0 == seen.count);
  CHECK(50 == sx_udp_seal(&core, now, 1, msg, 16, pkt));
  DROP(0, 50);
  CHECK(1 == seen.count && 1 == seen.type && 0 == memcmp(seen.data, msg, 16));
#undef DROP

  sx_udp_free(&core);
  close(raw);
  SXUDPClose(&u);
}

static void testSocketOversized(void) {
  struct SXUDP u;
  int raw = openRaw(&u, stable);
  struct sx_udp core;
  CHECK(0 == sx_udp_init(&core, KEY128, 3, vtable, NV));
  uint32_t now = (uint32_t)time(NULL);
  static uint8_t pkt[LARGEST + 1];

  // 1201 bytes of type 3, a valid header and a wrong GCM tag: -4 if it were
  // decrypted
  memcpy(pkt + 16, msg, sizeof(msg));
  CHECK(LARGEST + 1 == sx_udp_seal(&core, now, 3, pkt + 16, 1201, pkt));
  pkt[LARGEST] ^= 1;
  CHECK(LARGEST + 1 == send(raw, pkt, LARGEST + 1, 0));
  CHECK(-6 == SXUDPProcessMsg(&u));

  seen.count = 0;
  CHECK(LARGEST == sx_udp_seal(&core, now, 3, msg, 1200, pkt));
  CHECK(LARGEST == send(raw, pkt, LARGEST, 0));
  CHECK(0 == SXUDPProcessMsg(&u));
  CHECK(1 == seen.count && 1200 == seen.size);

  sx_udp_free(&core);
  close(raw);
  SXUDPClose(&u);
}

static double seconds(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void testSocketTimeout(void) {
  struct SXUDP a, b;
  openPair(&a, &b);
  b.ReadTimeout = (struct timeval){0, 50000};
  double start = seconds();
  CHECK(-11 == SXUDPProcessMsg(&b));
  double took = seconds() - start;
  CHECK(took >= 0.040 && took <= 0.500);
  sendOne(&a, &b, 1, 16);
  SXUDPClose(&a);
  SXUDPClose(&b);
}

static void testSocketWrite(void) {
  struct SXUDP a, b;
  openPair(&a, &b);
  CHECK(-1 == SXUDPWriteMsg(&a, 4, msg, 0));
  CHECK(-2 == SXUDPWriteMsg(&a, 1, msg, 15));
  CHECK(-2 == SXUDPWriteMsg(&a, 2, msg, 7));
  CHECK(-2 == SXUDPWriteMsg(&a, 2, msg, 808));
  CHECK(-2 == SXUDPWriteMsg(&a, 32768, msg, 1));
  sendOne(&a, &b, 1, 16); // nothing else arrived
  SXUDPClose(&a);
  SXUDPClose(&b);
}

static void testSocketOpen(void) {
  struct SXUDP u = mkUDP(stable);
  u.AESKey = "xyz";
  CHECK(-8 == SXUDPOpen(NULL, 0, "127.0.0.1", 9, &u) && -1 == u.socket);
  u = mkUDP(stable);
  u.AESKey = NULL;
  CHECK(-8 == SXUDPOpen(NULL, 0, "127.0.0.1", 9, &u) && -1 == u.socket);
  u = mkUDP(stable);
  u.Window = 0;
  CHECK(-9 == SXUDPOpen(NULL, 0, "127.0.0.1", 9, &u) && -1 == u.socket);
  u = mkUDP(stable);
  CHECK(-2 == SXUDPOpen(NULL, 0, "no.such.host.invalid", 9, &u) &&
        -1 == u.socket);
  CHECK(0 == SXUDPClose(&u)); // safe after a failed open
}

static void testSocketNoAllocs(void) {
  struct SXUDP a, b;
  openPair(&a, &b);
  unsigned long before = allocs;
  for (int i = 0; i < 10000; i++) {
    CHECK(0 == SXUDPWriteMsg(&a, 1, msg, 16));
    CHECK(0 == SXUDPProcessMsg(&b));
    CHECK(0 == SXUDPWriteMsg(&b, 2, msg, 800));
    CHECK(0 == SXUDPProcessMsg(&a));
  }
  CHECK(0 == allocs - before);
  SXUDPClose(&a);
  SXUDPClose(&b);
}

int main(void) {
  if (CRYPTO_set_mem_functions(cmalloc, crealloc, cfree) != 1) {
    puts("CRYPTO_set_mem_functions failed");
    return 1;
  }
  testVector();
  testOpenDrops();
  testTimeWrap();
  testTypeRules();
  testInitKey();
  testOrder();
  testNoAllocs();

  for (size_t i = 0; i < sizeof(msg); i++)
    msg[i] = (uint8_t)(i * 7 + 1);
  testSocketRoundTrip();
  testSocketDrops();
  testSocketOversized();
  testSocketTimeout();
  testSocketWrite();
  testSocketOpen();
  testSocketNoAllocs();

  if (failures > 0) {
    printf("%d checks FAILED\n", failures);
    return 1;
  }
  puts("C UDP tests OK");
  return 0;
}
