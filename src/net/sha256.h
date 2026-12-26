/* sha256.h - SHA-256 (FIPS 180-4) and HMAC (RFC 2104) */
#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_SIZE 32u

typedef struct {
    uint32_t h[8];
    uint64_t bytes;
    uint8_t  block[64];
} sha256_t;

void sha256_start(sha256_t *s);
void sha256_add(sha256_t *s, const void *data, size_t n);
void sha256_end(sha256_t *s, uint8_t out[SHA256_SIZE]);

/* key: up to 64 bytes */
void hmac_sha256(const uint8_t *key, size_t key_len, const void *data, size_t n, uint8_t out[SHA256_SIZE]);

#endif
