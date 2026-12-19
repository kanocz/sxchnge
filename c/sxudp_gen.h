/* Generator of the UDP mode: from one list of types it makes the type table, a
pack function per sent type and sx_udp_parse, which calls the handlers of
the program directly. One list per translation unit:

  // handlers are defined or declared before the include
  #define SX_UDP_TYPES(RX, TX, RXA, TXA, RX0, TX0) \
    RX(1, cfg_set, struct cfg_set)                 \
    RXA(2, samples, struct sample, 100)            \
    RX0(3, ping)                                   \
    TX(32769, cfg_ack, struct cfg_ack)
  #include "sxudp_gen.h"

RX and TX are one T, RXA and TXA up to max elements of T, RX0 and TX0 no
data. For a received type the program writes
  void sx_on_<name>(const T *m, void *ctx);                // RX
  void sx_on_<name>(const T *m, size_t count, void *ctx);  // RXA
  void sx_on_<name>(void *ctx);                            // RX0
and for a sent type this header makes
  int sx_udp_pack_<name>(struct sx_udp *u, uint32_t now, const T *m,
                         uint8_t *out);                    // TX
  int sx_udp_pack_<name>(struct sx_udp *u, uint32_t now, const T *m,
                         size_t count, uint8_t *out);      // TXA
  int sx_udp_pack_<name>(struct sx_udp *u, uint32_t now,
                         uint8_t *out);                    // TX0
They return what sx_udp_seal returns, and SX_UDP_ESIZE for a count above
max. A T built by the caller at out + 16 is not copied.

T has no padding (see "Rules for UDP programs" in README.md), which C cannot
check here. Compile with -fno-strict-aliasing: the handlers read T through a
pointer into the byte buffer of the packet.
*/
#include "sxudp.h"

#include <assert.h>

#define SX_UDP_G_CHECK(T, max)                                                 \
  _Static_assert((uint64_t)sizeof(T) * (max) + SX_UDP_OVERHEAD <=              \
                     SX_UDP_MAX_PACKET,                                        \
                 #T " is too large for one packet");                           \
  _Static_assert(_Alignof(T) <= 8, #T " is aligned to more than 8");

// the checks of T and the pack functions
#define SX_UDP_G_RX(id, name, T) SX_UDP_G_CHECK(T, 1)
#define SX_UDP_G_RXA(id, name, T, max) SX_UDP_G_CHECK(T, max)
#define SX_UDP_G_RX0(id, name)
#define SX_UDP_G_TX(id, name, T)                                               \
  SX_UDP_G_CHECK(T, 1)                                                         \
  static inline int sx_udp_pack_##name(struct sx_udp *u, uint32_t now,        \
                                       const T *m, uint8_t *out) {             \
    return sx_udp_seal(u, now, id, m, sizeof(T), out);                         \
  }
#define SX_UDP_G_TXA(id, name, T, max)                                         \
  SX_UDP_G_CHECK(T, max)                                                       \
  static inline int sx_udp_pack_##name(struct sx_udp *u, uint32_t now,        \
                                       const T *m, size_t count,               \
                                       uint8_t *out) {                         \
    if (count > (size_t)(max))                                                 \
      return SX_UDP_ESIZE;                                                     \
    return sx_udp_seal(u, now, id, m, count * sizeof(T), out);                 \
  }
#define SX_UDP_G_TX0(id, name)                                                 \
  static inline int sx_udp_pack_##name(struct sx_udp *u, uint32_t now,        \
                                       uint8_t *out) {                         \
    return sx_udp_seal(u, now, id, NULL, 0, out);                              \
  }
SX_UDP_TYPES(SX_UDP_G_RX, SX_UDP_G_TX, SX_UDP_G_RXA, SX_UDP_G_TXA,
             SX_UDP_G_RX0, SX_UDP_G_TX0)

// the entry of each kind, in the table and in the length check of
// sx_udp_parse
#define SX_UDP_G_E_ONE(id, T) {id, sizeof(T), 1, 1}
#define SX_UDP_G_E_ARRAY(id, T, max) {id, sizeof(T), max, 0}
#define SX_UDP_G_E_NONE(id) {id, 0, 0, 1}

// the table, every entry of the list
#define SX_UDP_G_ONE(id, name, T) SX_UDP_G_E_ONE(id, T),
#define SX_UDP_G_ARRAY(id, name, T, max) SX_UDP_G_E_ARRAY(id, T, max),
#define SX_UDP_G_NONE(id, name) SX_UDP_G_E_NONE(id),
static const struct sx_udp_type sx_udp_types[] = {
    SX_UDP_TYPES(SX_UDP_G_ONE, SX_UDP_G_ONE, SX_UDP_G_ARRAY, SX_UDP_G_ARRAY,
                 SX_UDP_G_NONE, SX_UDP_G_NONE)};
#define SX_UDP_NTYPES (sizeof(sx_udp_types) / sizeof(sx_udp_types[0]))

// the largest packet of the list. Each type has a member one byte longer than
// its message, as C has no array of length 0. A name may be used once per
// direction, so the members are r_<name> and t_<name>.
#define SX_UDP_G_L_RX(id, name, T) char r_##name[sizeof(T) + 1];
#define SX_UDP_G_L_TX(id, name, T) char t_##name[sizeof(T) + 1];
#define SX_UDP_G_L_RXA(id, name, T, max) char r_##name[sizeof(T) * (max) + 1];
#define SX_UDP_G_L_TXA(id, name, T, max) char t_##name[sizeof(T) * (max) + 1];
#define SX_UDP_G_L_RX0(id, name) char r_##name[1];
#define SX_UDP_G_L_TX0(id, name) char t_##name[1];
union sx_udp_g_largest {
  SX_UDP_TYPES(SX_UDP_G_L_RX, SX_UDP_G_L_TX, SX_UDP_G_L_RXA, SX_UDP_G_L_TXA,
               SX_UDP_G_L_RX0, SX_UDP_G_L_TX0)
};
#define SX_UDP_LARGEST_PACKET                                                  \
  (SX_UDP_OVERHEAD + sizeof(union sx_udp_g_largest) - 1)

// the cases of sx_udp_parse: the length, then the handler; a sent type has
// none. The entries are constants, so sx_udp_fits folds to comparisons.
#define SX_UDP_G_CASE_RX(id, name, T)                                          \
  case id:                                                                     \
    if (!sx_udp_fits(&(const struct sx_udp_type)SX_UDP_G_E_ONE(id, T), n))     \
      return SX_UDP_ESIZE;                                                     \
    sx_on_##name((const T *)(pkt + 16), ctx);                                  \
    return 0;
#define SX_UDP_G_CASE_RXA(id, name, T, max)                                    \
  case id:                                                                     \
    if (!sx_udp_fits(&(const struct sx_udp_type)SX_UDP_G_E_ARRAY(id, T, max),  \
                     n))                                                       \
      return SX_UDP_ESIZE;                                                     \
    sx_on_##name((const T *)(pkt + 16), n / sizeof(T), ctx);                   \
    return 0;
#define SX_UDP_G_CASE_RX0(id, name)                                            \
  case id:                                                                     \
    if (!sx_udp_fits(&(const struct sx_udp_type)SX_UDP_G_E_NONE(id), n))       \
      return SX_UDP_ESIZE;                                                     \
    sx_on_##name(ctx);                                                         \
    return 0;
#define SX_UDP_G_CASE_TX(id, name, T)                                          \
  case id:                                                                     \
    return sx_udp_fits(&(const struct sx_udp_type)SX_UDP_G_E_ONE(id, T), n)    \
               ? SX_UDP_ENOHANDLER                                             \
               : SX_UDP_ESIZE;
#define SX_UDP_G_CASE_TXA(id, name, T, max)                                    \
  case id:                                                                     \
    return sx_udp_fits(&(const struct sx_udp_type)SX_UDP_G_E_ARRAY(id, T, max),\
                       n)                                                      \
               ? SX_UDP_ENOHANDLER                                             \
               : SX_UDP_ESIZE;
#define SX_UDP_G_CASE_TX0(id, name)                                            \
  case id:                                                                     \
    return sx_udp_fits(&(const struct sx_udp_type)SX_UDP_G_E_NONE(id), n)      \
               ? SX_UDP_ENOHANDLER                                             \
               : SX_UDP_ESIZE;

// Opens the datagram of len bytes at pkt, aligned to 8, and calls the handler
// of its type with ctx. Returns 0 after a handler ran, else a negative code
// in the order of the receiver steps of the spec. A datagram longer than
// SX_UDP_LARGEST_PACKET gets SX_UDP_ESIZE before step 1, without decryption.
// Receive into SX_UDP_LARGEST_PACKET + 1 bytes: a longer datagram then
// arrives cut to the buffer, one byte too long, and is refused the same way.
static inline int sx_udp_parse(struct sx_udp *u, uint32_t now, uint8_t *pkt,
                               size_t len, void *ctx) {
  assert((uintptr_t)pkt % 8 == 0);
  (void)ctx; // a list without received types does not use it
  if (len > SX_UDP_LARGEST_PACKET)
    return SX_UDP_ESIZE;
  uint16_t type;
  size_t n;
  int rc = sx_udp_open(u, now, pkt, len, &type, &n);
  if (rc)
    return rc;
  switch (type) {
    SX_UDP_TYPES(SX_UDP_G_CASE_RX, SX_UDP_G_CASE_TX, SX_UDP_G_CASE_RXA,
                 SX_UDP_G_CASE_TXA, SX_UDP_G_CASE_RX0, SX_UDP_G_CASE_TX0)
  default:
    return SX_UDP_ETYPE;
  }
}

#undef SX_UDP_G_CHECK
#undef SX_UDP_G_RX
#undef SX_UDP_G_RXA
#undef SX_UDP_G_RX0
#undef SX_UDP_G_TX
#undef SX_UDP_G_TXA
#undef SX_UDP_G_TX0
#undef SX_UDP_G_E_ONE
#undef SX_UDP_G_E_ARRAY
#undef SX_UDP_G_E_NONE
#undef SX_UDP_G_ONE
#undef SX_UDP_G_ARRAY
#undef SX_UDP_G_NONE
#undef SX_UDP_G_L_RX
#undef SX_UDP_G_L_TX
#undef SX_UDP_G_L_RXA
#undef SX_UDP_G_L_TXA
#undef SX_UDP_G_L_RX0
#undef SX_UDP_G_L_TX0
#undef SX_UDP_G_CASE_RX
#undef SX_UDP_G_CASE_RXA
#undef SX_UDP_G_CASE_RX0
#undef SX_UDP_G_CASE_TX
#undef SX_UDP_G_CASE_TXA
#undef SX_UDP_G_CASE_TX0
