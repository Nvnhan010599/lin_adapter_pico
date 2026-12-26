/* sha256.c - see sha256.h */
#include "sha256.h"
#include <string.h>

static uint32_t rot(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void block(sha256_t *s)
{
    static const uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    uint32_t w[64], v[8];
    for (unsigned i = 0u; i < 16u; i++) {
        const uint8_t *b = &s->block[4u * i];
        w[i] = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    }
    for (unsigned i = 16u; i < 64u; i++) {
        uint32_t a = w[i - 15u], b = w[i - 2u];
        w[i] = w[i - 16u] + (rot(a, 7) ^ rot(a, 18) ^ (a >> 3)) + w[i - 7u] + (rot(b, 17) ^ rot(b, 19) ^ (b >> 10));
    }
    memcpy(v, s->h, sizeof(v));
    for (unsigned i = 0u; i < 64u; i++) {
        uint32_t t1 = v[7] + (rot(v[4], 6) ^ rot(v[4], 11) ^ rot(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
        uint32_t t2 = (rot(v[0], 2) ^ rot(v[0], 13) ^ rot(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(&v[1], &v[0], 7u * sizeof(v[0]));
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (unsigned i = 0u; i < 8u; i++) {
        s->h[i] += v[i];
    }
}

void sha256_start(sha256_t *s)
{
    static const uint32_t H[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
    memcpy(s->h, H, sizeof(H));
    s->bytes = 0u;
}

void sha256_add(sha256_t *s, const void *data, size_t n)
{
    const uint8_t *d = data;
    for (size_t i = 0u; i < n; i++) {
        s->block[s->bytes++ % 64u] = d[i];
        if ((s->bytes % 64u) == 0u) {
            block(s);
        }
    }
}

void sha256_end(sha256_t *s, uint8_t out[SHA256_SIZE])
{
    uint64_t bits = s->bytes * 8u;
    uint8_t  len[8];
    for (unsigned i = 0u; i < 8u; i++) {
        len[i] = (uint8_t)(bits >> (56u - 8u * i));
    }
    sha256_add(s, "\x80", 1u);
    while ((s->bytes % 64u) != 56u) {
        sha256_add(s, "", 1u);
    }
    sha256_add(s, len, sizeof(len));
    for (unsigned i = 0u; i < SHA256_SIZE; i++) {
        out[i] = (uint8_t)(s->h[i / 4u] >> (24u - 8u * (i % 4u)));
    }
}

void hmac_sha256(const uint8_t *key, size_t key_len, const void *data, size_t n, uint8_t out[SHA256_SIZE])
{
    uint8_t  pad[64];
    sha256_t s;
    for (unsigned i = 0u; i < 64u; i++) {
        pad[i] = (uint8_t)(((i < key_len) ? key[i] : 0u) ^ 0x36u);
    }
    sha256_start(&s);
    sha256_add(&s, pad, 64u);
    sha256_add(&s, data, n);
    sha256_end(&s, out);
    for (unsigned i = 0u; i < 64u; i++) {
        pad[i] ^= 0x36u ^ 0x5Cu;
    }
    sha256_start(&s);
    sha256_add(&s, pad, 64u);
    sha256_add(&s, out, SHA256_SIZE);
    sha256_end(&s, out);
}
