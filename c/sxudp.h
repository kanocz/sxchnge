// UDP mode of sxchnge: one typed, encrypted message per datagram. This header
// has no sockets: it turns (time, counter, type id, data) into a packet and
// back with AES-256-GCM. Including it needs OpenSSL libcrypto and nothing of
// libsxchnge.a. The wire format is described in PROTOCOL.md (section UDP),
// the rules for the message structs in README.md.
//
// Only sx_udp_init allocates. sx_udp_seal and sx_udp_open make no allocation
// of their own (OpenSSL 4.1 allocates inside for a rejected packet, see
// README.md), no system call and read no clock: the caller passes the unix
// time in seconds.
// A struct sx_udp is used by one thread at a time.
#ifndef SXUDP_H
#define SXUDP_H

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Integers are copied to and from the wire as they are in memory.
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "sxudp.h needs a little-endian host"
#endif

#define SX_UDP_OVERHEAD 34 // table tag, time, counter, type id, GCM tag
#define SX_UDP_MAX_PACKET 65507 // largest UDP payload over IPv4

enum {
  SX_UDP_ESHORT = -1,     // shorter than 34 bytes
  SX_UDP_ETABLE = -2,     // table tag of another table
  SX_UDP_ETIME = -3,      // outside the window
  SX_UDP_EAUTH = -4,      // tag does not verify
  SX_UDP_ETYPE = -5,      // type id not in the table
  SX_UDP_ESIZE = -6,      // length does not fit the type
  SX_UDP_ENOHANDLER = -7, // type without a handler on this side
  SX_UDP_EKEY = -8,       // not 32, 48 or 64 hex digits
  SX_UDP_ECONFIG = -9,    // window 0, invalid or duplicate table entry
  SX_UDP_ECRYPTO = -10    // OpenSSL failed, out of memory included
};

// One message type: size bytes per element, up to max elements, exactly max
// with fixed.
struct sx_udp_type {
  uint16_t id;
  uint32_t size, max;
  uint8_t fixed;
};

struct sx_udp {
  EVP_CIPHER_CTX *enc, *dec;
  uint64_t counter; // of the next packet sent
  uint32_t window;  // seconds
  uint8_t tag[4];   // the first 4 bytes of the table hash
};

// 1 when n bytes of data are a valid message of the type, else 0.
static inline int sx_udp_fits(const struct sx_udp_type *t, size_t n) {
  if (t->fixed)
    return (uint64_t)n == (uint64_t)t->size * t->max;
  return t->size >= 1 && n % t->size == 0 && n / t->size <= t->max;
}

static inline int sx_udp_hexdigit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static inline void sx_udp_free(struct sx_udp *u) {
  EVP_CIPHER_CTX_free(u->enc);
  EVP_CIPHER_CTX_free(u->dec);
  memset(u, 0, sizeof(*u));
}

// Call it once per sender: a copy of an initialized struct sx_udp, or both
// processes after fork(), send the same counter values and can repeat GCM
// nonces.
// Sets up u for the shared key in hex and the type table, in any order.
// window is in whole seconds, from 1 to 2^31-1. Returns 0 or a negative code;
// sx_udp_free is safe after a failure.
static inline int sx_udp_init(struct sx_udp *u, const char *hexkey,
                              uint32_t window, const struct sx_udp_type *types,
                              size_t ntypes) {
  memset(u, 0, sizeof(*u));
  // zeroed for gcc -Wmaybe-uninitialized: psk and hash are written on every
  // path that reads them, but only rc shows it
  uint8_t psk[32] = {0}, hash[32] = {0}, key[32];
  size_t klen = strlen(hexkey);
  if (klen != 32 && klen != 48 && klen != 64)
    return SX_UDP_EKEY;
  for (size_t i = 0; i < klen; i += 2) {
    int hi = sx_udp_hexdigit(hexkey[i]), lo = sx_udp_hexdigit(hexkey[i + 1]);
    if (hi < 0 || lo < 0) {
      OPENSSL_cleanse(psk, sizeof(psk));
      return SX_UDP_EKEY;
    }
    psk[i / 2] = (uint8_t)(hi << 4 | lo);
  }
  int rc = window >= 1 && window <= 0x7FFFFFFF ? 0 : SX_UDP_ECONFIG;

  // table hash: the label, then the entries in ascending id order
  // ponytail: O(n^2) selection of the next id, slow only for tens of
  // thousands of types; sort a copy if a table gets that large.
  EVP_MD_CTX *md = rc ? NULL : EVP_MD_CTX_new();
  if (!rc && (NULL == md || EVP_DigestInit_ex(md, EVP_sha256(), NULL) != 1 ||
              EVP_DigestUpdate(md, "sxchnge udp 1", 13) != 1))
    rc = SX_UDP_ECRYPTO;
  int32_t last = -1;
  for (size_t k = 0; k < ntypes && !rc; k++) {
    const struct sx_udp_type *t = NULL;
    for (size_t i = 0; i < ntypes; i++)
      if (types[i].id > last && (NULL == t || types[i].id < t->id))
        t = &types[i];
    // no next id: two entries share one
    if (NULL == t || (0 == t->size && !t->fixed) ||
        (uint64_t)t->size * t->max > SX_UDP_MAX_PACKET - SX_UDP_OVERHEAD) {
      rc = SX_UDP_ECONFIG;
      break;
    }
    uint8_t e[11];
    memcpy(e, &t->id, 2);
    memcpy(e + 2, &t->size, 4);
    memcpy(e + 6, &t->max, 4);
    e[10] = t->fixed ? 1 : 0;
    if (EVP_DigestUpdate(md, e, sizeof(e)) != 1)
      rc = SX_UDP_ECRYPTO;
    last = t->id;
  }
  if (!rc && EVP_DigestFinal_ex(md, hash, NULL) != 1)
    rc = SX_UDP_ECRYPTO;
  EVP_MD_CTX_free(md);

  if (!rc) {
    u->enc = EVP_CIPHER_CTX_new();
    u->dec = EVP_CIPHER_CTX_new();
    if (NULL == HMAC(EVP_sha256(), psk, (int)(klen / 2), hash, sizeof(hash),
                     key, NULL) ||
        NULL == u->enc || NULL == u->dec ||
        EVP_CipherInit_ex(u->enc, EVP_aes_256_gcm(), NULL, key, NULL, 1) != 1 ||
        EVP_CipherInit_ex(u->dec, EVP_aes_256_gcm(), NULL, key, NULL, 0) != 1 ||
        RAND_bytes((uint8_t *)&u->counter, sizeof(u->counter)) != 1)
      rc = SX_UDP_ECRYPTO;
  }
  OPENSSL_cleanse(psk, sizeof(psk));
  OPENSSL_cleanse(key, sizeof(key));
  if (rc) {
    sx_udp_free(u);
    return rc;
  }
  memcpy(u->tag, hash, 4);
  u->window = window;
  return 0;
}

// Writes the packet of n bytes of data, 34 + n bytes, to out, which may be
// unaligned. Returns the length, SX_UDP_ESIZE for n above 65473 or
// SX_UDP_ECRYPTO. The type table is not checked here. data may be out + 16,
// the message built in place, and is then not copied; it overlaps out in no
// other way.
static inline int sx_udp_seal(struct sx_udp *u, uint32_t now, uint16_t type,
                              const void *data, size_t n, uint8_t *out) {
  if (n > SX_UDP_MAX_PACKET - SX_UDP_OVERHEAD)
    return SX_UDP_ESIZE;
  uint64_t counter = u->counter++;
  memcpy(out, u->tag, 4);
  memcpy(out + 4, &now, 4);
  memcpy(out + 8, &counter, 8);
  if (n > 0 && data != out + 16)
    memcpy(out + 16, data, n);
  memcpy(out + 16 + n, &type, 2);
  int len;
  // the nonce is bytes 4 to 15: time and counter
  if (EVP_CipherInit_ex(u->enc, NULL, NULL, NULL, out + 4, -1) != 1 ||
      EVP_CipherUpdate(u->enc, out + 16, &len, out + 16, (int)n + 2) != 1 ||
      EVP_CipherFinal_ex(u->enc, out + 18 + n, &len) != 1 ||
      EVP_CIPHER_CTX_ctrl(u->enc, EVP_CTRL_GCM_GET_TAG, 16, out + 18 + n) != 1)
    return SX_UDP_ECRYPTO;
  return (int)n + SX_UDP_OVERHEAD;
}

// Steps 1 to 4 of the receiver on a datagram of len bytes. Decrypts in place:
// on 0 the data is at pkt + 16, *n bytes, and *type is set. Otherwise returns
// a code from SX_UDP_ESHORT to SX_UDP_EAUTH, or SX_UDP_ESIZE for len above
// 65507; after SX_UDP_EAUTH the len - 32 bytes from pkt + 16 are zero. The
// type table is not checked here. OpenSSL versions that record an error for
// a failed tag (4.1 does) leave it in the error queue of the thread; a
// program that reads that queue clears it itself.
static inline int sx_udp_open(struct sx_udp *u, uint32_t now, uint8_t *pkt,
                              size_t len, uint16_t *type, size_t *n) {
  if (len < SX_UDP_OVERHEAD)
    return SX_UDP_ESHORT;
  if (0 != memcmp(pkt, u->tag, 4))
    return SX_UDP_ETABLE;
  uint32_t sent;
  memcpy(&sent, pkt + 4, 4);
  if ((uint32_t)(now - sent + u->window) > 2 * u->window)
    return SX_UDP_ETIME;
  if (len > SX_UDP_MAX_PACKET)
    return SX_UDP_ESIZE; // the lengths of EVP are int
  int out;
  uint8_t none[16];
  if (EVP_CipherInit_ex(u->dec, NULL, NULL, NULL, pkt + 4, -1) != 1 ||
      EVP_CIPHER_CTX_ctrl(u->dec, EVP_CTRL_GCM_SET_TAG, 16, pkt + len - 16) !=
          1 ||
      EVP_CipherUpdate(u->dec, pkt + 16, &out, pkt + 16, (int)len - 32) != 1 ||
      EVP_CipherFinal_ex(u->dec, none, &out) != 1) {
    memset(pkt + 16, 0, len - 32); // the unauthenticated plaintext
    return SX_UDP_EAUTH;
  }
  *n = len - SX_UDP_OVERHEAD;
  memcpy(type, pkt + 16 + *n, 2);
  return 0;
}

#endif
