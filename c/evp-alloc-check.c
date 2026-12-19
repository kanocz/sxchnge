#define _DEFAULT_SOURCE
// Counts the allocations OpenSSL makes per packet with AES-256-GCM and reused
// EVP contexts: "valid" for packets that verify, "rejected" for packets with a
// flipped tag bit. Exit status 0: both counts are 0. 1: valid is not 0.
// 2: only rejected is not 0.
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define ROUNDS 2000000
#define LEN 66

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

int main(void) {
  if (CRYPTO_set_mem_functions(cmalloc, crealloc, cfree) != 1) {
    fprintf(stderr, "CRYPTO_set_mem_functions failed\n");
    return 1;
  }
  uint8_t key[32] = {1}, nonce[12] = {0}, tag[16], buf[LEN], plain[LEN];
  EVP_CIPHER_CTX *enc = EVP_CIPHER_CTX_new(), *dec = EVP_CIPHER_CTX_new();
  if (!enc || !dec ||
      EVP_CipherInit_ex(enc, EVP_aes_256_gcm(), NULL, key, NULL, 1) != 1 ||
      EVP_CipherInit_ex(dec, EVP_aes_256_gcm(), NULL, key, NULL, 0) != 1) {
    fprintf(stderr, "cipher setup failed\n");
    return 1;
  }
  memset(plain, 0x5a, sizeof(plain));

  // setup is not per packet: count only the rounds
  unsigned long valid = 0, rejected = 0;
  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (long i = 0; i < ROUNDS; i++) {
    int out, bad = (i % 4 == 3);
    unsigned long before = allocs;
    for (int b = 0; b < 8; b++)
      nonce[b] = (uint8_t)((uint64_t)i >> (8 * b));
    memcpy(buf, plain, LEN);
    if (EVP_CipherInit_ex(enc, NULL, NULL, NULL, nonce, -1) != 1 ||
        EVP_CipherUpdate(enc, buf, &out, buf, LEN) != 1 ||
        EVP_CipherFinal_ex(enc, tag, &out) != 1 ||
        EVP_CIPHER_CTX_ctrl(enc, EVP_CTRL_GCM_GET_TAG, 16, tag) != 1) {
      fprintf(stderr, "encrypt failed\n");
      return 1;
    }
    if (bad)
      tag[0] ^= 1;
    if (EVP_CipherInit_ex(dec, NULL, NULL, NULL, nonce, -1) != 1 ||
        EVP_CIPHER_CTX_ctrl(dec, EVP_CTRL_GCM_SET_TAG, 16, tag) != 1 ||
        EVP_CipherUpdate(dec, buf, &out, buf, LEN) != 1) {
      fprintf(stderr, "decrypt setup failed\n");
      return 1;
    }
    int ok = EVP_CipherFinal_ex(dec, tag, &out) == 1;
    if (ok == bad || (ok && memcmp(buf, plain, LEN) != 0)) {
      fprintf(stderr, "round %ld: wrong verification result\n", i);
      return 1;
    }
    *(bad ? &rejected : &valid) += allocs - before;
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double ns = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) /
              ROUNDS;
  printf("%s\nvalid packets:    %lu allocations in %d rounds\n"
         "rejected packets: %lu allocations in %d rounds\n%.0f ns per round\n",
         OpenSSL_version(OPENSSL_VERSION), valid, ROUNDS / 4 * 3, rejected,
         ROUNDS / 4, ns);
  EVP_CIPHER_CTX_free(enc);
  EVP_CIPHER_CTX_free(dec);
  return valid ? 1 : rejected ? 2 : 0;
}
