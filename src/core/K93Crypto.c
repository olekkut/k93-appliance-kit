#ifndef __APPLE__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "core/K93Crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
#include <pthread.h>
#include "mbedtls/aes.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/md5.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"
#endif

/* =========================================================================
 * Internal Utilities
 * ========================================================================= */

static void k93_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
}

#if !(defined(HAVE_MBEDTLS) && HAVE_MBEDTLS)
static uint32_t k93_load_be32(const uint8_t p[4]) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           ((uint32_t)p[3]);
}

static void k93_store_be32(uint8_t p[4], uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static uint32_t k93_load_le32(const uint8_t p[4]) {
    return ((uint32_t)p[0])       |
           ((uint32_t)p[1] << 8)  |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void k93_store_le32(uint8_t p[4], uint32_t v) {
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void k93_store_be64(uint8_t p[8], uint64_t v) {
    k93_store_be32(p, (uint32_t)(v >> 32));
    k93_store_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

static void k93_store_le64(uint8_t p[8], uint64_t v) {
    k93_store_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    k93_store_le32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t k93_rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

static uint32_t k93_rotl32(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32u - n));
}
#endif

/* =========================================================================
 * Constant-Time Comparison
 * ========================================================================= */

int k93_ct_memcmp(const void *a, const void *b, size_t len) {
    if (len == 0) {
        return 0;
    }
    if (!a || !b) {
        return -1;
    }
    const volatile uint8_t *pa = (const volatile uint8_t *)a;
    const volatile uint8_t *pb = (const volatile uint8_t *)b;
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff = (uint8_t)(diff | (uint8_t)(pa[i] ^ pb[i]));
    }
    return (int)diff;
}

/* =========================================================================
 * Standalone Pure-C99 Fallback Primitives (when HAVE_MBEDTLS is not set)
 * ========================================================================= */

#if !(defined(HAVE_MBEDTLS) && HAVE_MBEDTLS)

/* --- SHA-256 (FIPS 180-4) --- */

static const uint32_t k93_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static void k93_sha256_transform(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = k93_load_be32(block + (size_t)i * 4u);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = k93_rotr32(w[i - 15], 7) ^ k93_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = k93_rotr32(w[i - 2], 17) ^ k93_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

    for (int i = 0; i < 64; i++) {
        uint32_t S1 = k93_rotr32(e, 6) ^ k93_rotr32(e, 11) ^ k93_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + k93_sha256_k[i] + w[i];
        uint32_t S0 = k93_rotr32(a, 2) ^ k93_rotr32(a, 13) ^ k93_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    k93_secure_zero(w, sizeof(w));
}

static void k93_sha256_fallback(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t state[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint64_t bit_len = (uint64_t)len * 8u;

    size_t pos = 0;
    while (len - pos >= 64u) {
        k93_sha256_transform(state, data + pos);
        pos += 64u;
    }

    uint8_t tail[64];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - pos;
    if (rem > 0) {
        memcpy(tail, data + pos, rem);
    }
    tail[rem] = 0x80u;
    if (rem >= 56u) {
        k93_sha256_transform(state, tail);
        memset(tail, 0, sizeof(tail));
    }
    k93_store_be64(tail + 56u, bit_len);
    k93_sha256_transform(state, tail);

    for (int i = 0; i < 8; i++) {
        k93_store_be32(out + (size_t)i * 4u, state[i]);
    }
    k93_secure_zero(state, sizeof(state));
    k93_secure_zero(tail, sizeof(tail));
}

/* --- SHA-1 (FIPS 180-4) --- */

static void k93_sha1_transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = k93_load_be32(block + (size_t)i * 4u);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = k93_rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f = 0, k = 0;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t temp = k93_rotl32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = k93_rotl32(b, 30); b = a; a = temp;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
    k93_secure_zero(w, sizeof(w));
}

static void k93_sha1_fallback(const uint8_t *data, size_t len, uint8_t out[20]) {
    uint32_t state[5] = {
        0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u
    };
    uint64_t bit_len = (uint64_t)len * 8u;

    size_t pos = 0;
    while (len - pos >= 64u) {
        k93_sha1_transform(state, data + pos);
        pos += 64u;
    }

    uint8_t tail[64];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - pos;
    if (rem > 0) {
        memcpy(tail, data + pos, rem);
    }
    tail[rem] = 0x80u;
    if (rem >= 56u) {
        k93_sha1_transform(state, tail);
        memset(tail, 0, sizeof(tail));
    }
    k93_store_be64(tail + 56u, bit_len);
    k93_sha1_transform(state, tail);

    for (int i = 0; i < 5; i++) {
        k93_store_be32(out + (size_t)i * 4u, state[i]);
    }
    k93_secure_zero(state, sizeof(state));
    k93_secure_zero(tail, sizeof(tail));
}

/* --- MD5 (RFC 1321) --- */

static const uint32_t k93_md5_k[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
    0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
    0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
    0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
    0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
    0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
    0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
    0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
};

static const unsigned k93_md5_s[64] = {
    7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,
    5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,
    4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,
    6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21
};

static void k93_md5_transform(uint32_t state[4], const uint8_t block[64]) {
    uint32_t m[16];
    for (int i = 0; i < 16; i++) {
        m[i] = k93_load_le32(block + (size_t)i * 4u);
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f = 0;
        int g = 0;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | (~d));
            g = (7 * i) & 15;
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + k93_rotl32(a + f + k93_md5_k[i] + m[g], k93_md5_s[i]);
        a = tmp;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    k93_secure_zero(m, sizeof(m));
}

static void k93_md5_fallback(const uint8_t *data, size_t len, uint8_t out[16]) {
    uint32_t state[4] = {
        0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u
    };
    uint64_t bit_len = (uint64_t)len * 8u;

    size_t pos = 0;
    while (len - pos >= 64u) {
        k93_md5_transform(state, data + pos);
        pos += 64u;
    }

    uint8_t tail[64];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - pos;
    if (rem > 0) {
        memcpy(tail, data + pos, rem);
    }
    tail[rem] = 0x80u;
    if (rem >= 56u) {
        k93_md5_transform(state, tail);
        memset(tail, 0, sizeof(tail));
    }
    k93_store_le64(tail + 56u, bit_len);
    k93_md5_transform(state, tail);

    for (int i = 0; i < 4; i++) {
        k93_store_le32(out + (size_t)i * 4u, state[i]);
    }
    k93_secure_zero(state, sizeof(state));
    k93_secure_zero(tail, sizeof(tail));
}

/* --- AES-256 (FIPS 197) --- */

static const uint8_t k93_aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t k93_aes_inv_sbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static uint8_t k93_gf_mul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1u) {
            p ^= a;
        }
        uint8_t hi = (uint8_t)(a & 0x80u);
        a = (uint8_t)(a << 1);
        if (hi) {
            a ^= 0x1bu;
        }
        b >>= 1;
    }
    return p;
}

typedef struct K93AES256Key {
    uint8_t rk[240]; /* 15 round keys * 16 bytes */
} K93AES256Key;

static void k93_aes256_expand_key(K93AES256Key *ks, const uint8_t key[32]) {
    static const uint8_t rcon[7] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40 };
    memcpy(ks->rk, key, 32u);
    size_t i = 32u;
    int rcon_i = 0;
    while (i < 240u) {
        uint8_t t[4];
        memcpy(t, ks->rk + i - 4u, 4u);
        if ((i % 32u) == 0u) {
            uint8_t tmp = t[0];
            t[0] = (uint8_t)(k93_aes_sbox[t[1]] ^ rcon[rcon_i++]);
            t[1] = k93_aes_sbox[t[2]];
            t[2] = k93_aes_sbox[t[3]];
            t[3] = k93_aes_sbox[tmp];
        } else if ((i % 32u) == 16u) {
            t[0] = k93_aes_sbox[t[0]];
            t[1] = k93_aes_sbox[t[1]];
            t[2] = k93_aes_sbox[t[2]];
            t[3] = k93_aes_sbox[t[3]];
        }
        for (size_t j = 0; j < 4u; j++) {
            ks->rk[i + j] = (uint8_t)(ks->rk[i - 32u + j] ^ t[j]);
        }
        i += 4u;
    }
}

static void k93_aes_add_round_key(uint8_t s[16], const uint8_t rk[16]) {
    for (int i = 0; i < 16; i++) {
        s[i] ^= rk[i];
    }
}

static void k93_aes256_encrypt_block(const K93AES256Key *ks, const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16u);
    k93_aes_add_round_key(s, ks->rk);

    for (int r = 1; r <= 14; r++) {
        for (int i = 0; i < 16; i++) {
            s[i] = k93_aes_sbox[s[i]];
        }
        /* ShiftRows (column-major layout: row = idx%4, col = idx/4) */
        uint8_t t;
        t = s[1]; s[1] = s[5]; s[5] = s[9];  s[9]  = s[13]; s[13] = t;
        t = s[2]; s[2] = s[10]; s[10] = t;
        t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;

        if (r < 14) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = s + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = (uint8_t)(k93_gf_mul(a0, 2) ^ k93_gf_mul(a1, 3) ^ a2 ^ a3);
                col[1] = (uint8_t)(a0 ^ k93_gf_mul(a1, 2) ^ k93_gf_mul(a2, 3) ^ a3);
                col[2] = (uint8_t)(a0 ^ a1 ^ k93_gf_mul(a2, 2) ^ k93_gf_mul(a3, 3));
                col[3] = (uint8_t)(k93_gf_mul(a0, 3) ^ a1 ^ a2 ^ k93_gf_mul(a3, 2));
            }
        }
        k93_aes_add_round_key(s, ks->rk + (size_t)r * 16u);
    }

    memcpy(out, s, 16u);
    k93_secure_zero(s, sizeof(s));
}

static void k93_aes256_decrypt_block(const K93AES256Key *ks, const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16u);
    k93_aes_add_round_key(s, ks->rk + 14u * 16u);

    for (int r = 13; r >= 0; r--) {
        /* InvShiftRows */
        uint8_t t;
        t = s[13]; s[13] = s[9];  s[9]  = s[5];  s[5]  = s[1]; s[1] = t;
        t = s[2];  s[2]  = s[10]; s[10] = t;
        t = s[6];  s[6]  = s[14]; s[14] = t;
        t = s[3];  s[3]  = s[7];  s[7]  = s[11]; s[11] = s[15]; s[15] = t;

        for (int i = 0; i < 16; i++) {
            s[i] = k93_aes_inv_sbox[s[i]];
        }
        k93_aes_add_round_key(s, ks->rk + (size_t)r * 16u);

        if (r > 0) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = s + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = (uint8_t)(k93_gf_mul(a0, 0x0e) ^ k93_gf_mul(a1, 0x0b) ^ k93_gf_mul(a2, 0x0d) ^ k93_gf_mul(a3, 0x09));
                col[1] = (uint8_t)(k93_gf_mul(a0, 0x09) ^ k93_gf_mul(a1, 0x0e) ^ k93_gf_mul(a2, 0x0b) ^ k93_gf_mul(a3, 0x0d));
                col[2] = (uint8_t)(k93_gf_mul(a0, 0x0d) ^ k93_gf_mul(a1, 0x09) ^ k93_gf_mul(a2, 0x0e) ^ k93_gf_mul(a3, 0x0b));
                col[3] = (uint8_t)(k93_gf_mul(a0, 0x0b) ^ k93_gf_mul(a1, 0x0d) ^ k93_gf_mul(a2, 0x09) ^ k93_gf_mul(a3, 0x0e));
            }
        }
    }

    memcpy(out, s, 16u);
    k93_secure_zero(s, sizeof(s));
}

/* --- GCM (NIST SP 800-38D) --- */

static void k93_gcm_mul_block(uint8_t x[16], const uint8_t h[16]) {
    uint8_t z[16];
    uint8_t v[16];
    memset(z, 0, sizeof(z));
    memcpy(v, h, sizeof(v));

    for (int i = 0; i < 128; i++) {
        uint8_t bit = (uint8_t)((x[i / 8] >> (7 - (i % 8))) & 1u);
        if (bit) {
            for (int j = 0; j < 16; j++) {
                z[j] ^= v[j];
            }
        }
        uint8_t lsb = (uint8_t)(v[15] & 1u);
        for (int j = 15; j > 0; j--) {
            v[j] = (uint8_t)((v[j] >> 1) | ((v[j - 1] & 1u) << 7));
        }
        v[0] >>= 1;
        if (lsb) {
            v[0] ^= 0xe1u;
        }
    }
    memcpy(x, z, 16u);
    k93_secure_zero(z, sizeof(z));
    k93_secure_zero(v, sizeof(v));
}

static void k93_ghash_update(uint8_t y[16], const uint8_t h[16], const uint8_t *data, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        size_t chunk = len - pos;
        if (chunk > 16u) {
            chunk = 16u;
        }
        for (size_t i = 0; i < chunk; i++) {
            y[i] ^= data[pos + i];
        }
        k93_gcm_mul_block(y, h);
        pos += chunk;
    }
}

static void k93_gcm_inc32(uint8_t cb[16]) {
    uint32_t c = k93_load_be32(cb + 12u);
    c++;
    k93_store_be32(cb + 12u, c);
}

static void k93_gcm_gctr(const K93AES256Key *ks,
                         const uint8_t icb[16],
                         const uint8_t *in,
                         uint8_t *out,
                         size_t len) {
    if (len == 0) {
        return;
    }
    uint8_t cb[16];
    uint8_t stream[16];
    memcpy(cb, icb, 16u);

    size_t pos = 0;
    while (pos < len) {
        k93_aes256_encrypt_block(ks, cb, stream);
        size_t chunk = len - pos;
        if (chunk > 16u) {
            chunk = 16u;
        }
        for (size_t i = 0; i < chunk; i++) {
            out[pos + i] = (uint8_t)(in[pos + i] ^ stream[i]);
        }
        pos += chunk;
        if (pos < len) {
            k93_gcm_inc32(cb);
        }
    }
    k93_secure_zero(cb, sizeof(cb));
    k93_secure_zero(stream, sizeof(stream));
}

static void k93_gcm_compute_j0(const uint8_t h[16], const uint8_t *iv, size_t iv_len, uint8_t j0[16]) {
    memset(j0, 0, 16u);
    if (iv_len == 12u) {
        memcpy(j0, iv, 12u);
        j0[15] = 1u;
    } else {
        k93_ghash_update(j0, h, iv, iv_len);
        uint8_t len_block[16];
        memset(len_block, 0, sizeof(len_block));
        k93_store_be64(len_block + 8u, (uint64_t)iv_len * 8u);
        k93_ghash_update(j0, h, len_block, 16u);
    }
}

static void k93_gcm_compute_tag(const K93AES256Key *ks,
                                const uint8_t h[16],
                                const uint8_t j0[16],
                                const uint8_t *aad,
                                size_t aad_len,
                                const uint8_t *ct,
                                size_t ct_len,
                                uint8_t tag[16]) {
    uint8_t s[16];
    memset(s, 0, sizeof(s));
    if (aad_len > 0) {
        k93_ghash_update(s, h, aad, aad_len);
    }
    if (ct_len > 0) {
        k93_ghash_update(s, h, ct, ct_len);
    }
    uint8_t len_block[16];
    k93_store_be64(len_block, (uint64_t)aad_len * 8u);
    k93_store_be64(len_block + 8u, (uint64_t)ct_len * 8u);
    k93_ghash_update(s, h, len_block, 16u);

    uint8_t ej0[16];
    k93_aes256_encrypt_block(ks, j0, ej0);
    for (int i = 0; i < 16; i++) {
        tag[i] = (uint8_t)(s[i] ^ ej0[i]);
    }
    k93_secure_zero(s, sizeof(s));
    k93_secure_zero(ej0, sizeof(ej0));
}

#endif /* !HAVE_MBEDTLS */

/* =========================================================================
 * Public Hash & HMAC Functions
 * ========================================================================= */

void k93_sha256(const void *data, size_t len, uint8_t out[K93_SHA256_DIGEST_LEN]) {
    if (!out) {
        return;
    }
    const uint8_t *in = (const uint8_t *)(data ? data : "");
    if (!data) {
        len = 0;
    }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (mbedtls_sha256(in, len, out, 0) != 0) {
        memset(out, 0, K93_SHA256_DIGEST_LEN);
    }
#else
    k93_sha256_fallback(in, len, out);
#endif
}

void k93_sha1(const void *data, size_t len, uint8_t out[K93_SHA1_DIGEST_LEN]) {
    if (!out) {
        return;
    }
    const uint8_t *in = (const uint8_t *)(data ? data : "");
    if (!data) {
        len = 0;
    }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (mbedtls_sha1(in, len, out) != 0) {
        memset(out, 0, K93_SHA1_DIGEST_LEN);
    }
#else
    k93_sha1_fallback(in, len, out);
#endif
}

void k93_md5(const void *data, size_t len, uint8_t out[K93_MD5_DIGEST_LEN]) {
    if (!out) {
        return;
    }
    const uint8_t *in = (const uint8_t *)(data ? data : "");
    if (!data) {
        len = 0;
    }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (mbedtls_md5(in, len, out) != 0) {
        memset(out, 0, K93_MD5_DIGEST_LEN);
    }
#else
    k93_md5_fallback(in, len, out);
#endif
}

void k93_hmac_sha256(const void *key,
                     size_t key_len,
                     const void *data,
                     size_t data_len,
                     uint8_t out[K93_SHA256_DIGEST_LEN]) {
    if (!out) {
        return;
    }
    const uint8_t *k = (const uint8_t *)(key ? key : "");
    const uint8_t *d = (const uint8_t *)(data ? data : "");
    if (!key) {
        key_len = 0;
    }
    if (!data) {
        data_len = 0;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (info && mbedtls_md_hmac(info, k, key_len, d, data_len, out) == 0) {
        return;
    }
#endif

    /* RFC 2104 HMAC-SHA256 */
    uint8_t k_block[64];
    memset(k_block, 0, sizeof(k_block));
    if (key_len > 64u) {
        k93_sha256(k, key_len, k_block);
    } else if (key_len > 0) {
        memcpy(k_block, k, key_len);
    }

    uint8_t ipad[64];
    uint8_t opad[64];
    for (size_t i = 0; i < 64u; i++) {
        ipad[i] = (uint8_t)(k_block[i] ^ 0x36u);
        opad[i] = (uint8_t)(k_block[i] ^ 0x5cu);
    }

    uint8_t inner_hash[32];
    if (data_len <= SIZE_MAX - 64u) {
        size_t inner_len = 64u + data_len;
        uint8_t stack_buf[320];
        uint8_t *buf = (inner_len <= sizeof(stack_buf)) ? stack_buf : (uint8_t *)malloc(inner_len);
        if (buf) {
            memcpy(buf, ipad, 64u);
            if (data_len > 0) {
                memcpy(buf + 64u, d, data_len);
            }
            k93_sha256(buf, inner_len, inner_hash);
            k93_secure_zero(buf, inner_len);
            if (buf != stack_buf) {
                free(buf);
            }
        } else {
            memset(out, 0, K93_SHA256_DIGEST_LEN);
            k93_secure_zero(k_block, sizeof(k_block));
            k93_secure_zero(ipad, sizeof(ipad));
            k93_secure_zero(opad, sizeof(opad));
            return;
        }
    } else {
        memset(out, 0, K93_SHA256_DIGEST_LEN);
        k93_secure_zero(k_block, sizeof(k_block));
        k93_secure_zero(ipad, sizeof(ipad));
        k93_secure_zero(opad, sizeof(opad));
        return;
    }

    uint8_t outer_buf[64 + 32];
    memcpy(outer_buf, opad, 64u);
    memcpy(outer_buf + 64u, inner_hash, 32u);
    k93_sha256(outer_buf, sizeof(outer_buf), out);

    k93_secure_zero(k_block, sizeof(k_block));
    k93_secure_zero(ipad, sizeof(ipad));
    k93_secure_zero(opad, sizeof(opad));
    k93_secure_zero(inner_hash, sizeof(inner_hash));
    k93_secure_zero(outer_buf, sizeof(outer_buf));
}

/* =========================================================================
 * Hex Encoding & Decoding
 * ========================================================================= */

int k93_hex_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    static const char hex_chars[17] = "0123456789abcdef";
    if (!out || out_cap == 0) {
        return -1;
    }
    if (in_len > 0 && !in) {
        return -1;
    }
    if (in_len > (SIZE_MAX - 1u) / 2u) {
        return -1;
    }
    size_t needed = in_len * 2u + 1u;
    if (out_cap < needed) {
        return -1;
    }
    for (size_t i = 0; i < in_len; i++) {
        out[i * 2u]      = hex_chars[(in[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = hex_chars[in[i] & 0x0Fu];
    }
    out[in_len * 2u] = '\0';
    return 0;
}

static int k93_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int k93_hex_decode(const char *hex,
                   size_t hex_len,
                   uint8_t *out,
                   size_t out_cap,
                   size_t *out_len) {
    if (out_len) {
        *out_len = 0;
    }
    if ((hex_len & 1u) != 0u) {
        return -1;
    }
    size_t nbytes = hex_len / 2u;
    if (nbytes > out_cap) {
        return -1;
    }
    if (nbytes > 0 && (!hex || !out)) {
        return -1;
    }
    for (size_t i = 0; i < nbytes; i++) {
        int hi = k93_hex_nibble(hex[i * 2u]);
        int lo = k93_hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    if (out_len) {
        *out_len = nbytes;
    }
    return 0;
}

/* =========================================================================
 * Base64 & Base64URL Encoding / Decoding
 * ========================================================================= */

static int k93_b64_encode_impl(const uint8_t *in,
                               size_t in_len,
                               char *out,
                               size_t out_cap,
                               size_t *out_len,
                               const char *alpha,
                               int pad) {
    if (out_len) {
        *out_len = 0;
    }
    if (!out || out_cap == 0) {
        return -1;
    }
    if (in_len > 0 && !in) {
        return -1;
    }
    if (in_len == 0) {
        out[0] = '\0';
        return 0;
    }

    size_t full_groups = in_len / 3u;
    size_t rem = in_len % 3u;
    if (full_groups > (SIZE_MAX - 5u) / 4u) {
        return -1;
    }
    size_t enc_len = full_groups * 4u;
    if (rem == 1u) {
        enc_len += pad ? 4u : 2u;
    } else if (rem == 2u) {
        enc_len += pad ? 4u : 3u;
    }
    if (enc_len + 1u > out_cap) {
        return -1;
    }

    size_t oi = 0;
    size_t ii = 0;
    for (size_t g = 0; g < full_groups; g++) {
        uint32_t v = ((uint32_t)in[ii] << 16) | ((uint32_t)in[ii + 1u] << 8) | (uint32_t)in[ii + 2u];
        ii += 3u;
        out[oi++] = alpha[(v >> 18) & 0x3Fu];
        out[oi++] = alpha[(v >> 12) & 0x3Fu];
        out[oi++] = alpha[(v >> 6)  & 0x3Fu];
        out[oi++] = alpha[v & 0x3Fu];
    }

    if (rem == 1u) {
        uint32_t v = (uint32_t)in[ii] << 16;
        out[oi++] = alpha[(v >> 18) & 0x3Fu];
        out[oi++] = alpha[(v >> 12) & 0x3Fu];
        if (pad) {
            out[oi++] = '=';
            out[oi++] = '=';
        }
    } else if (rem == 2u) {
        uint32_t v = ((uint32_t)in[ii] << 16) | ((uint32_t)in[ii + 1u] << 8);
        out[oi++] = alpha[(v >> 18) & 0x3Fu];
        out[oi++] = alpha[(v >> 12) & 0x3Fu];
        out[oi++] = alpha[(v >> 6)  & 0x3Fu];
        if (pad) {
            out[oi++] = '=';
        }
    }

    out[oi] = '\0';
    if (out_len) {
        *out_len = oi;
    }
    return 0;
}

static int k93_b64_val(unsigned char c, int url_safe) {
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
    if (!url_safe) {
        if (c == '+') return 62;
        if (c == '/') return 63;
    } else {
        if (c == '-') return 62;
        if (c == '_') return 63;
    }
    return -1;
}

static int k93_b64_decode_impl(const char *in,
                               size_t in_len,
                               uint8_t *out,
                               size_t out_cap,
                               size_t *out_len,
                               int url_safe) {
    if (out_len) {
        *out_len = 0;
    }
    if (in_len == 0) {
        return 0;
    }
    if (!in) {
        return -1;
    }

    size_t eff_len = in_len;
    size_t pad = 0;
    if (eff_len > 0 && in[eff_len - 1u] == '=') {
        pad++;
        eff_len--;
        if (eff_len > 0 && in[eff_len - 1u] == '=') {
            pad++;
            eff_len--;
        }
    }

    if (!url_safe && pad > 0 && (in_len % 4u) != 0u) {
        return -1;
    }
    if ((eff_len % 4u) == 1u) {
        return -1;
    }
    if (pad == 1u && (eff_len % 4u) != 3u) {
        return -1;
    }
    if (pad == 2u && (eff_len % 4u) != 2u) {
        return -1;
    }

    size_t full_groups = eff_len / 4u;
    size_t rem = eff_len % 4u;
    size_t decoded_len = full_groups * 3u + (rem == 2u ? 1u : (rem == 3u ? 2u : 0u));
    if (decoded_len > out_cap) {
        return -1;
    }
    if (decoded_len > 0 && !out) {
        return -1;
    }

    size_t oi = 0;
    size_t ii = 0;
    for (size_t g = 0; g < full_groups; g++) {
        int v0 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v1 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v2 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v3 = k93_b64_val((unsigned char)in[ii++], url_safe);
        if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) {
            return -1;
        }
        uint32_t triple = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) | ((uint32_t)v2 << 6) | (uint32_t)v3;
        out[oi++] = (uint8_t)((triple >> 16) & 0xFFu);
        out[oi++] = (uint8_t)((triple >> 8)  & 0xFFu);
        out[oi++] = (uint8_t)(triple & 0xFFu);
    }

    if (rem == 2u) {
        int v0 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v1 = k93_b64_val((unsigned char)in[ii++], url_safe);
        if (v0 < 0 || v1 < 0) {
            return -1;
        }
        uint32_t triple = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12);
        out[oi++] = (uint8_t)((triple >> 16) & 0xFFu);
    } else if (rem == 3u) {
        int v0 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v1 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v2 = k93_b64_val((unsigned char)in[ii++], url_safe);
        if (v0 < 0 || v1 < 0 || v2 < 0) {
            return -1;
        }
        uint32_t triple = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) | ((uint32_t)v2 << 6);
        out[oi++] = (uint8_t)((triple >> 16) & 0xFFu);
        out[oi++] = (uint8_t)((triple >> 8)  & 0xFFu);
    }

    if (out_len) {
        *out_len = oi;
    }
    return 0;
}

int k93_base64_encode(const uint8_t *in,
                      size_t in_len,
                      char *out,
                      size_t out_cap,
                      size_t *out_len) {
    static const char std_alpha[65] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    return k93_b64_encode_impl(in, in_len, out, out_cap, out_len, std_alpha, 1);
}

int k93_base64_decode(const char *b64,
                      size_t b64_len,
                      uint8_t *out,
                      size_t out_cap,
                      size_t *out_len) {
    return k93_b64_decode_impl(b64, b64_len, out, out_cap, out_len, 0);
}

int k93_base64url_encode(const uint8_t *in,
                         size_t in_len,
                         char *out,
                         size_t out_cap,
                         size_t *out_len) {
    static const char url_alpha[65] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    return k93_b64_encode_impl(in, in_len, out, out_cap, out_len, url_alpha, 0);
}

int k93_base64url_decode(const char *b64u,
                         size_t b64u_len,
                         uint8_t *out,
                         size_t out_cap,
                         size_t *out_len) {
    return k93_b64_decode_impl(b64u, b64u_len, out, out_cap, out_len, 1);
}

/* =========================================================================
 * KeeneticOS Challenge Hash
 * ========================================================================= */

int k93_keenetic_challenge_hash(const char *login,
                                const char *realm,
                                const char *password,
                                const char *challenge,
                                char out_hex[K93_KEENETIC_HASH_HEX_LEN + 1]) {
    if (!login || !realm || !password || !challenge || !out_hex) {
        return -1;
    }

    size_t l_len = strlen(login);
    size_t r_len = strlen(realm);
    size_t p_len = strlen(password);
    size_t c_len = strlen(challenge);

    if (l_len > SIZE_MAX - 2u ||
        r_len > SIZE_MAX - 2u - l_len ||
        p_len > SIZE_MAX - 2u - l_len - r_len ||
        c_len > SIZE_MAX - 32u) {
        return -1;
    }

    size_t cred_len = l_len + 1u + r_len + 1u + p_len;
    uint8_t cred_stack[256];
    uint8_t *cred_buf = (cred_len <= sizeof(cred_stack)) ? cred_stack : (uint8_t *)malloc(cred_len);
    if (!cred_buf) {
        return -1;
    }

    size_t off = 0;
    memcpy(cred_buf + off, login, l_len); off += l_len;
    cred_buf[off++] = ':';
    memcpy(cred_buf + off, realm, r_len); off += r_len;
    cred_buf[off++] = ':';
    memcpy(cred_buf + off, password, p_len);

    uint8_t md5_digest[16];
    k93_md5(cred_buf, cred_len, md5_digest);
    k93_secure_zero(cred_buf, cred_len);
    if (cred_buf != cred_stack) {
        free(cred_buf);
    }

    char md5_hex[33];
    if (k93_hex_encode(md5_digest, sizeof(md5_digest), md5_hex, sizeof(md5_hex)) != 0) {
        k93_secure_zero(md5_digest, sizeof(md5_digest));
        return -1;
    }
    k93_secure_zero(md5_digest, sizeof(md5_digest));

    size_t sha_in_len = c_len + 32u;
    uint8_t sha_stack[256];
    uint8_t *sha_buf = (sha_in_len <= sizeof(sha_stack)) ? sha_stack : (uint8_t *)malloc(sha_in_len);
    if (!sha_buf) {
        k93_secure_zero(md5_hex, sizeof(md5_hex));
        return -1;
    }
    memcpy(sha_buf, challenge, c_len);
    memcpy(sha_buf + c_len, md5_hex, 32u);
    k93_secure_zero(md5_hex, sizeof(md5_hex));

    uint8_t sha_digest[32];
    k93_sha256(sha_buf, sha_in_len, sha_digest);
    k93_secure_zero(sha_buf, sha_in_len);
    if (sha_buf != sha_stack) {
        free(sha_buf);
    }

    int rc = k93_hex_encode(sha_digest, sizeof(sha_digest), out_hex, K93_KEENETIC_HASH_HEX_LEN + 1u);
    k93_secure_zero(sha_digest, sizeof(sha_digest));
    return rc;
}

/* =========================================================================
 * MTProto 2.0 AES-256-IGE
 * ========================================================================= */

int k93_aes256_ige_encrypt(const uint8_t key[K93_AES256_KEY_LEN],
                           const uint8_t iv[K93_AES_IGE_IV_LEN],
                           const uint8_t *in,
                           uint8_t *out,
                           size_t len) {
    if (!key || !iv || (len % K93_AES_BLOCK_LEN) != 0u) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    if (!in || !out) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_enc(&aes, key, 256u) != 0) {
        mbedtls_aes_free(&aes);
        return -1;
    }
#else
    K93AES256Key ks;
    k93_aes256_expand_key(&ks, key);
#endif

    uint8_t iv1[16];
    uint8_t iv2[16];
    uint8_t m_cur[16];
    uint8_t x_blk[16];
    uint8_t c_cur[16];
    memcpy(iv1, iv, 16u);
    memcpy(iv2, iv + 16u, 16u);

    int rc = 0;
    for (size_t pos = 0; pos < len; pos += 16u) {
        memcpy(m_cur, in + pos, 16u);
        for (int i = 0; i < 16; i++) {
            x_blk[i] = (uint8_t)(m_cur[i] ^ iv1[i]);
        }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
        if (mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, x_blk, c_cur) != 0) {
            rc = -1;
            break;
        }
#else
        k93_aes256_encrypt_block(&ks, x_blk, c_cur);
#endif
        for (int i = 0; i < 16; i++) {
            c_cur[i] = (uint8_t)(c_cur[i] ^ iv2[i]);
        }
        memcpy(out + pos, c_cur, 16u);
        memcpy(iv1, c_cur, 16u);
        memcpy(iv2, m_cur, 16u);
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_aes_free(&aes);
#else
    k93_secure_zero(&ks, sizeof(ks));
#endif
    k93_secure_zero(iv1, sizeof(iv1));
    k93_secure_zero(iv2, sizeof(iv2));
    k93_secure_zero(m_cur, sizeof(m_cur));
    k93_secure_zero(x_blk, sizeof(x_blk));
    k93_secure_zero(c_cur, sizeof(c_cur));
    return rc;
}

int k93_aes256_ige_decrypt(const uint8_t key[K93_AES256_KEY_LEN],
                           const uint8_t iv[K93_AES_IGE_IV_LEN],
                           const uint8_t *in,
                           uint8_t *out,
                           size_t len) {
    if (!key || !iv || (len % K93_AES_BLOCK_LEN) != 0u) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    if (!in || !out) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_dec(&aes, key, 256u) != 0) {
        mbedtls_aes_free(&aes);
        return -1;
    }
#else
    K93AES256Key ks;
    k93_aes256_expand_key(&ks, key);
#endif

    uint8_t iv1[16];
    uint8_t iv2[16];
    uint8_t c_cur[16];
    uint8_t y_blk[16];
    uint8_t m_cur[16];
    memcpy(iv1, iv, 16u);
    memcpy(iv2, iv + 16u, 16u);

    int rc = 0;
    for (size_t pos = 0; pos < len; pos += 16u) {
        memcpy(c_cur, in + pos, 16u);
        for (int i = 0; i < 16; i++) {
            y_blk[i] = (uint8_t)(c_cur[i] ^ iv2[i]);
        }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
        if (mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, y_blk, m_cur) != 0) {
            rc = -1;
            break;
        }
#else
        k93_aes256_decrypt_block(&ks, y_blk, m_cur);
#endif
        for (int i = 0; i < 16; i++) {
            m_cur[i] = (uint8_t)(m_cur[i] ^ iv1[i]);
        }
        memcpy(out + pos, m_cur, 16u);
        memcpy(iv1, c_cur, 16u);
        memcpy(iv2, m_cur, 16u);
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_aes_free(&aes);
#else
    k93_secure_zero(&ks, sizeof(ks));
#endif
    k93_secure_zero(iv1, sizeof(iv1));
    k93_secure_zero(iv2, sizeof(iv2));
    k93_secure_zero(c_cur, sizeof(c_cur));
    k93_secure_zero(y_blk, sizeof(y_blk));
    k93_secure_zero(m_cur, sizeof(m_cur));
    return rc;
}

/* =========================================================================
 * AES-256-GCM
 * ========================================================================= */

int k93_aes256_gcm_encrypt(const uint8_t key[K93_AES256_KEY_LEN],
                           const uint8_t *iv,
                           size_t iv_len,
                           const uint8_t *aad,
                           size_t aad_len,
                           const uint8_t *plaintext,
                           size_t pt_len,
                           uint8_t *ciphertext,
                           uint8_t tag[K93_AES_GCM_TAG_LEN]) {
    if (!key || !iv || iv_len == 0 || !tag) {
        return -1;
    }
    if (aad_len > 0 && !aad) {
        return -1;
    }
    if (pt_len > 0 && (!plaintext || !ciphertext)) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256u);
    if (rc == 0) {
        rc = mbedtls_gcm_crypt_and_tag(&gcm,
                                       MBEDTLS_GCM_ENCRYPT,
                                       pt_len,
                                       iv,
                                       iv_len,
                                       aad,
                                       aad_len,
                                       plaintext,
                                       ciphertext,
                                       K93_AES_GCM_TAG_LEN,
                                       tag);
    }
    mbedtls_gcm_free(&gcm);
    return (rc == 0) ? 0 : -1;
#else
    K93AES256Key ks;
    k93_aes256_expand_key(&ks, key);

    uint8_t zero_blk[16];
    uint8_t h[16];
    uint8_t j0[16];
    uint8_t icb[16];
    memset(zero_blk, 0, sizeof(zero_blk));
    k93_aes256_encrypt_block(&ks, zero_blk, h);
    k93_gcm_compute_j0(h, iv, iv_len, j0);

    memcpy(icb, j0, 16u);
    k93_gcm_inc32(icb);
    k93_gcm_gctr(&ks, icb, plaintext, ciphertext, pt_len);
    k93_gcm_compute_tag(&ks, h, j0, aad, aad_len, ciphertext, pt_len, tag);

    k93_secure_zero(&ks, sizeof(ks));
    k93_secure_zero(h, sizeof(h));
    k93_secure_zero(j0, sizeof(j0));
    k93_secure_zero(icb, sizeof(icb));
    return 0;
#endif
}

int k93_aes256_gcm_decrypt(const uint8_t key[K93_AES256_KEY_LEN],
                           const uint8_t *iv,
                           size_t iv_len,
                           const uint8_t *aad,
                           size_t aad_len,
                           const uint8_t *ciphertext,
                           size_t ct_len,
                           const uint8_t tag[K93_AES_GCM_TAG_LEN],
                           uint8_t *plaintext) {
    if (!key || !iv || iv_len == 0 || !tag) {
        return -1;
    }
    if (aad_len > 0 && !aad) {
        return -1;
    }
    if (ct_len > 0 && (!ciphertext || !plaintext)) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256u);
    if (rc == 0) {
        rc = mbedtls_gcm_auth_decrypt(&gcm,
                                      ct_len,
                                      iv,
                                      iv_len,
                                      aad,
                                      aad_len,
                                      tag,
                                      K93_AES_GCM_TAG_LEN,
                                      ciphertext,
                                      plaintext);
    }
    mbedtls_gcm_free(&gcm);
    if (rc != 0) {
        if (ct_len > 0 && plaintext) {
            k93_secure_zero(plaintext, ct_len);
        }
        return -1;
    }
    return 0;
#else
    K93AES256Key ks;
    k93_aes256_expand_key(&ks, key);

    uint8_t zero_blk[16];
    uint8_t h[16];
    uint8_t j0[16];
    uint8_t expected_tag[16];
    memset(zero_blk, 0, sizeof(zero_blk));
    k93_aes256_encrypt_block(&ks, zero_blk, h);
    k93_gcm_compute_j0(h, iv, iv_len, j0);

    k93_gcm_compute_tag(&ks, h, j0, aad, aad_len, ciphertext, ct_len, expected_tag);
    int ok = (k93_ct_memcmp(expected_tag, tag, K93_AES_GCM_TAG_LEN) == 0);

    if (ok) {
        uint8_t icb[16];
        memcpy(icb, j0, 16u);
        k93_gcm_inc32(icb);
        k93_gcm_gctr(&ks, icb, ciphertext, plaintext, ct_len);
        k93_secure_zero(icb, sizeof(icb));
    } else if (ct_len > 0 && plaintext) {
        k93_secure_zero(plaintext, ct_len);
    }

    k93_secure_zero(&ks, sizeof(ks));
    k93_secure_zero(h, sizeof(h));
    k93_secure_zero(j0, sizeof(j0));
    k93_secure_zero(expected_tag, sizeof(expected_tag));
    return ok ? 0 : -1;
#endif
}

/* =========================================================================
 * CSPRNG (k93_random_bytes)
 * ========================================================================= */

static int k93_read_dev_urandom(uint8_t *out, size_t len) {
    if (len == 0) {
        return 0;
    }
    int open_flags = O_RDONLY;
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int fd = open("/dev/urandom", open_flags);
    if (fd < 0) {
        k93_secure_zero(out, len);
        return -1;
    }
    size_t got = 0;
    while (got < len) {
        size_t chunk = len - got;
        if (chunk > (1u << 20)) {
            chunk = (1u << 20);
        }
        ssize_t n = read(fd, out + got, chunk);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            k93_secure_zero(out, len);
            return -1;
        }
        if (n == 0) {
            (void)close(fd);
            k93_secure_zero(out, len);
            return -1;
        }
        got += (size_t)n;
    }
    (void)close(fd);
    return 0;
}

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
static pthread_mutex_t          k93_rng_mutex = PTHREAD_MUTEX_INITIALIZER;
static int                      k93_rng_ready = 0;
static mbedtls_entropy_context  k93_rng_entropy;
static mbedtls_ctr_drbg_context k93_rng_drbg;
#endif

int k93_random_bytes(uint8_t *out, size_t len) {
    if (len == 0) {
        return 0;
    }
    if (!out) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    pthread_mutex_lock(&k93_rng_mutex);
    if (!k93_rng_ready) {
        uint8_t seed_buf[32];
        if (k93_read_dev_urandom(seed_buf, sizeof(seed_buf)) != 0) {
            pthread_mutex_unlock(&k93_rng_mutex);
            k93_secure_zero(out, len);
            return -1;
        }
        mbedtls_entropy_init(&k93_rng_entropy);
        mbedtls_ctr_drbg_init(&k93_rng_drbg);
        int rc = mbedtls_ctr_drbg_seed(&k93_rng_drbg,
                                       mbedtls_entropy_func,
                                       &k93_rng_entropy,
                                       seed_buf,
                                       sizeof(seed_buf));
        k93_secure_zero(seed_buf, sizeof(seed_buf));
        if (rc != 0) {
            mbedtls_ctr_drbg_free(&k93_rng_drbg);
            mbedtls_entropy_free(&k93_rng_entropy);
            pthread_mutex_unlock(&k93_rng_mutex);
            return k93_read_dev_urandom(out, len);
        }
        k93_rng_ready = 1;
    }

    size_t pos = 0;
    int ok = 1;
    while (pos < len) {
        size_t chunk = len - pos;
        if (chunk > MBEDTLS_CTR_DRBG_MAX_REQUEST) {
            chunk = MBEDTLS_CTR_DRBG_MAX_REQUEST;
        }
        if (mbedtls_ctr_drbg_random(&k93_rng_drbg, out + pos, chunk) != 0) {
            ok = 0;
            break;
        }
        pos += chunk;
    }
    pthread_mutex_unlock(&k93_rng_mutex);
    if (ok) {
        return 0;
    }
    return k93_read_dev_urandom(out, len);
#else
    return k93_read_dev_urandom(out, len);
#endif
}
