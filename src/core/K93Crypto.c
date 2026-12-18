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
#include "mbedtls/chachapoly.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/md5.h"
#include "mbedtls/pkcs5.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"
#include "mbedtls/sha512.h"
#endif

/* =========================================================================
 * Internal Utilities & Secure Memory Helpers
 * ========================================================================= */

void k93_secure_zero(void *ptr, size_t len) {
    if (!ptr || len == 0) {
        return;
    }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_platform_zeroize(ptr, len);
#else
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
#endif
}

static void k93_store_be32(uint8_t p[4], uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static void k93_store_be64(uint8_t p[8], uint64_t v) {
    k93_store_be32(p, (uint32_t)(v >> 32));
    k93_store_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

#if !(defined(HAVE_MBEDTLS) && HAVE_MBEDTLS)
static uint32_t k93_load_be32(const uint8_t p[4]) {
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           ((uint32_t)p[3]);
}

static uint64_t k93_load_be64(const uint8_t p[8]) {
    return ((uint64_t)k93_load_be32(p) << 32) | (uint64_t)k93_load_be32(p + 4);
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

static uint64_t k93_rotr64(uint64_t x, unsigned n) {
    return (x >> n) | (x << (64u - n));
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

int k93_ct_equal(const void *a, const void *b, size_t len) {
    if (len == 0) {
        return 1;
    }
    if (!a || !b) {
        return 0;
    }
    return (k93_ct_memcmp(a, b, len) == 0) ? 1 : 0;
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

typedef struct K93SHA256FallbackCtx {
    uint32_t state[8];
    uint8_t  buf[64];
    size_t   buf_len;
    uint64_t total_bytes;
} K93SHA256FallbackCtx;

static void k93_sha256_fb_init(K93SHA256FallbackCtx *ctx) {
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->buf_len = 0u;
    ctx->total_bytes = 0u;
}

static void k93_sha256_fb_update(K93SHA256FallbackCtx *ctx, const uint8_t *data, size_t len) {
    if (!data || len == 0u) return;
    ctx->total_bytes += (uint64_t)len;
    size_t pos = 0u;
    if (ctx->buf_len > 0u) {
        size_t need = 64u - ctx->buf_len;
        if (len < need) {
            memcpy(ctx->buf + ctx->buf_len, data, len);
            ctx->buf_len += len;
            return;
        }
        memcpy(ctx->buf + ctx->buf_len, data, need);
        k93_sha256_transform(ctx->state, ctx->buf);
        ctx->buf_len = 0u;
        pos += need;
    }
    while (len - pos >= 64u) {
        k93_sha256_transform(ctx->state, data + pos);
        pos += 64u;
    }
    if (pos < len) {
        ctx->buf_len = len - pos;
        memcpy(ctx->buf, data + pos, ctx->buf_len);
    }
}

static void k93_sha256_fb_finish(K93SHA256FallbackCtx *ctx, uint8_t out[32]) {
    uint64_t bit_len = ctx->total_bytes * 8u;
    ctx->buf[ctx->buf_len++] = 0x80u;
    if (ctx->buf_len > 56u) {
        if (ctx->buf_len < 64u) {
            memset(ctx->buf + ctx->buf_len, 0, 64u - ctx->buf_len);
        }
        k93_sha256_transform(ctx->state, ctx->buf);
        ctx->buf_len = 0u;
    }
    if (ctx->buf_len < 56u) {
        memset(ctx->buf + ctx->buf_len, 0, 56u - ctx->buf_len);
    }
    k93_store_be64(ctx->buf + 56u, bit_len);
    k93_sha256_transform(ctx->state, ctx->buf);
    for (int i = 0; i < 8; i++) {
        k93_store_be32(out + (size_t)i * 4u, ctx->state[i]);
    }
    k93_secure_zero(ctx, sizeof(*ctx));
}

static void k93_sha256_fallback(const uint8_t *data, size_t len, uint8_t out[32]) {
    K93SHA256FallbackCtx ctx;
    k93_sha256_fb_init(&ctx);
    k93_sha256_fb_update(&ctx, data, len);
    k93_sha256_fb_finish(&ctx, out);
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

typedef struct K93SHA1FallbackCtx {
    uint32_t state[5];
    uint8_t  buf[64];
    size_t   buf_len;
    uint64_t total_bytes;
} K93SHA1FallbackCtx;

static void k93_sha1_fb_init(K93SHA1FallbackCtx *ctx) {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xEFCDAB89u;
    ctx->state[2] = 0x98BADCFEu;
    ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xC3D2E1F0u;
    ctx->buf_len = 0u;
    ctx->total_bytes = 0u;
}

static void k93_sha1_fb_update(K93SHA1FallbackCtx *ctx, const uint8_t *data, size_t len) {
    if (!data || len == 0u) return;
    ctx->total_bytes += (uint64_t)len;
    size_t pos = 0u;
    if (ctx->buf_len > 0u) {
        size_t need = 64u - ctx->buf_len;
        if (len < need) {
            memcpy(ctx->buf + ctx->buf_len, data, len);
            ctx->buf_len += len;
            return;
        }
        memcpy(ctx->buf + ctx->buf_len, data, need);
        k93_sha1_transform(ctx->state, ctx->buf);
        ctx->buf_len = 0u;
        pos += need;
    }
    while (len - pos >= 64u) {
        k93_sha1_transform(ctx->state, data + pos);
        pos += 64u;
    }
    if (pos < len) {
        ctx->buf_len = len - pos;
        memcpy(ctx->buf, data + pos, ctx->buf_len);
    }
}

static void k93_sha1_fb_finish(K93SHA1FallbackCtx *ctx, uint8_t out[20]) {
    uint64_t bit_len = ctx->total_bytes * 8u;
    ctx->buf[ctx->buf_len++] = 0x80u;
    if (ctx->buf_len > 56u) {
        if (ctx->buf_len < 64u) {
            memset(ctx->buf + ctx->buf_len, 0, 64u - ctx->buf_len);
        }
        k93_sha1_transform(ctx->state, ctx->buf);
        ctx->buf_len = 0u;
    }
    if (ctx->buf_len < 56u) {
        memset(ctx->buf + ctx->buf_len, 0, 56u - ctx->buf_len);
    }
    k93_store_be64(ctx->buf + 56u, bit_len);
    k93_sha1_transform(ctx->state, ctx->buf);
    for (int i = 0; i < 5; i++) {
        k93_store_be32(out + (size_t)i * 4u, ctx->state[i]);
    }
    k93_secure_zero(ctx, sizeof(*ctx));
}

static void k93_sha1_fallback(const uint8_t *data, size_t len, uint8_t out[20]) {
    K93SHA1FallbackCtx ctx;
    k93_sha1_fb_init(&ctx);
    k93_sha1_fb_update(&ctx, data, len);
    k93_sha1_fb_finish(&ctx, out);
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
        uint8_t b_mask = (uint8_t)(0u - (uint8_t)(b & 1u));
        p ^= (uint8_t)(a & b_mask);
        uint8_t hi_mask = (uint8_t)(0u - (uint8_t)(a >> 7));
        a = (uint8_t)((uint8_t)(a << 1) ^ (uint8_t)(0x1bu & hi_mask));
        b >>= 1;
    }
    return p;
}

typedef struct K93AES256Key {
    uint8_t rk[240]; /* 15 round keys * 16 bytes */
} K93AES256Key;

static void k93_aes256_expand_key(K93AES256Key *ks, const uint8_t key[32]) {
    static const uint8_t rcon[7] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40 };
    uint8_t t[4];
    memcpy(ks->rk, key, 32u);
    size_t i = 32u;
    int rcon_i = 0;
    while (i < 240u) {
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
    k93_secure_zero(t, sizeof(t));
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
        uint8_t bit_mask = (uint8_t)(0u - bit);
        for (int j = 0; j < 16; j++) {
            z[j] ^= (uint8_t)(v[j] & bit_mask);
        }
        uint8_t lsb = (uint8_t)(v[15] & 1u);
        uint8_t lsb_mask = (uint8_t)(0u - lsb);
        for (int j = 15; j > 0; j--) {
            v[j] = (uint8_t)((v[j] >> 1) | ((v[j - 1] & 1u) << 7));
        }
        v[0] = (uint8_t)((v[0] >> 1) ^ (uint8_t)(0xe1u & lsb_mask));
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

static void k93_hmac_sha256_streaming_kblock(const uint8_t k_block[64],
                                             const uint8_t *d,
                                             size_t data_len,
                                             uint8_t out[K93_SHA256_DIGEST_LEN]) {
    uint8_t ipad[64];
    uint8_t opad[64];
    for (size_t i = 0; i < 64u; i++) {
        ipad[i] = (uint8_t)(k_block[i] ^ 0x36u);
        opad[i] = (uint8_t)(k_block[i] ^ 0x5cu);
    }

    uint8_t inner_hash[32];
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_sha256_context sctx;
    mbedtls_sha256_init(&sctx);
    int ok = (mbedtls_sha256_starts(&sctx, 0) == 0 &&
              mbedtls_sha256_update(&sctx, ipad, sizeof(ipad)) == 0 &&
              (data_len == 0u || mbedtls_sha256_update(&sctx, d, data_len) == 0) &&
              mbedtls_sha256_finish(&sctx, inner_hash) == 0);
    mbedtls_sha256_free(&sctx);
    if (ok) {
        mbedtls_sha256_init(&sctx);
        ok = (mbedtls_sha256_starts(&sctx, 0) == 0 &&
              mbedtls_sha256_update(&sctx, opad, sizeof(opad)) == 0 &&
              mbedtls_sha256_update(&sctx, inner_hash, sizeof(inner_hash)) == 0 &&
              mbedtls_sha256_finish(&sctx, out) == 0);
        mbedtls_sha256_free(&sctx);
    }
    if (!ok) {
        memset(out, 0, K93_SHA256_DIGEST_LEN);
    }
#else
    K93SHA256FallbackCtx sctx;
    k93_sha256_fb_init(&sctx);
    k93_sha256_fb_update(&sctx, ipad, sizeof(ipad));
    k93_sha256_fb_update(&sctx, d, data_len);
    k93_sha256_fb_finish(&sctx, inner_hash);

    k93_sha256_fb_init(&sctx);
    k93_sha256_fb_update(&sctx, opad, sizeof(opad));
    k93_sha256_fb_update(&sctx, inner_hash, sizeof(inner_hash));
    k93_sha256_fb_finish(&sctx, out);
#endif

    k93_secure_zero(ipad, sizeof(ipad));
    k93_secure_zero(opad, sizeof(opad));
    k93_secure_zero(inner_hash, sizeof(inner_hash));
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

    /* RFC 2104 streaming HMAC-SHA256 (O(1) stack, zero heap allocations) */
    uint8_t k_block[64];
    memset(k_block, 0, sizeof(k_block));
    if (key_len > 64u) {
        k93_sha256(k, key_len, k_block);
    } else if (key_len > 0) {
        memcpy(k_block, k, key_len);
    }
    k93_hmac_sha256_streaming_kblock(k_block, d, data_len, out);
    k93_secure_zero(k_block, sizeof(k_block));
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

    if (!url_safe && (in_len % 4u) != 0u) {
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
        if (v0 < 0 || v1 < 0 || ((unsigned int)v1 & 0x0Fu) != 0u) {
            return -1;
        }
        uint32_t triple = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12);
        out[oi++] = (uint8_t)((triple >> 16) & 0xFFu);
    } else if (rem == 3u) {
        int v0 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v1 = k93_b64_val((unsigned char)in[ii++], url_safe);
        int v2 = k93_b64_val((unsigned char)in[ii++], url_safe);
        if (v0 < 0 || v1 < 0 || v2 < 0 || ((unsigned int)v2 & 0x03u) != 0u) {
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
    /* NIST SP 800-38D length bounds (prevent 32-bit GCM counter wrap onto J0) */
    if ((uint64_t)pt_len > 68719476704ULL ||
        (uint64_t)iv_len >= (1ULL << 61) ||
        (uint64_t)aad_len >= (1ULL << 61)) {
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
    /* NIST SP 800-38D length bounds */
    if ((uint64_t)ct_len > 68719476704ULL ||
        (uint64_t)iv_len >= (1ULL << 61) ||
        (uint64_t)aad_len >= (1ULL << 61)) {
        if (ct_len > 0 && plaintext) {
            k93_secure_zero(plaintext, ct_len);
        }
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
static pthread_once_t           k93_rng_atfork_once = PTHREAD_ONCE_INIT;
static int                      k93_rng_ready = 0;
static pid_t                    k93_rng_pid = 0;
static mbedtls_entropy_context  k93_rng_entropy;
static mbedtls_ctr_drbg_context k93_rng_drbg;

static void k93_rng_atfork_prepare(void) {
    pthread_mutex_lock(&k93_rng_mutex);
}

static void k93_rng_atfork_parent(void) {
    pthread_mutex_unlock(&k93_rng_mutex);
}

static void k93_rng_atfork_child(void) {
    /* Reinitialize mutex & drop inherited DRBG state so forked children never reuse nonces */
    (void)pthread_mutex_init(&k93_rng_mutex, NULL);
    k93_rng_ready = 0;
    k93_rng_pid = 0;
}

static void k93_rng_register_atfork(void) {
    (void)pthread_atfork(k93_rng_atfork_prepare, k93_rng_atfork_parent, k93_rng_atfork_child);
}
#endif

int k93_random_bytes(uint8_t *out, size_t len) {
    if (len == 0) {
        return 0;
    }
    if (!out) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    pthread_once(&k93_rng_atfork_once, k93_rng_register_atfork);
    pid_t cur_pid = getpid();
    pthread_mutex_lock(&k93_rng_mutex);
    if (!k93_rng_ready || k93_rng_pid != cur_pid) {
        if (k93_rng_ready && k93_rng_pid != 0) {
            mbedtls_ctr_drbg_free(&k93_rng_drbg);
            mbedtls_entropy_free(&k93_rng_entropy);
            k93_rng_ready = 0;
        }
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
        k93_rng_pid = cur_pid;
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

/* =========================================================================
 * SHA-512 (FIPS 180-4) & Streaming Context (Used by Public SHA-512 & Ed25519)
 * ========================================================================= */

typedef struct K93SHA512Ctx {
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_sha512_context mb;
    int                    ok;
#else
    uint64_t               state[8];
    uint8_t                buf[128];
    size_t                 buf_len;
    uint64_t               total_lo;
    uint64_t               total_hi;
#endif
} K93SHA512Ctx;

#if !(defined(HAVE_MBEDTLS) && HAVE_MBEDTLS)
static const uint64_t k93_sha512_k[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

static void k93_sha512_transform(uint64_t state[8], const uint8_t block[128]) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = k93_load_be64(block + (size_t)i * 8u);
    }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = k93_rotr64(w[i - 15], 1) ^ k93_rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = k93_rotr64(w[i - 2], 19) ^ k93_rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint64_t e = state[4], f = state[5], g = state[6], h = state[7];

    for (int i = 0; i < 80; i++) {
        uint64_t S1 = k93_rotr64(e, 14) ^ k93_rotr64(e, 18) ^ k93_rotr64(e, 41);
        uint64_t ch = (e & f) ^ ((~e) & g);
        uint64_t temp1 = h + S1 + ch + k93_sha512_k[i] + w[i];
        uint64_t S0 = k93_rotr64(a, 28) ^ k93_rotr64(a, 34) ^ k93_rotr64(a, 39);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t temp2 = S0 + maj;

        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    k93_secure_zero(w, sizeof(w));
}
#endif

static void k93_sha512_ctx_init(K93SHA512Ctx *ctx) {
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_sha512_init(&ctx->mb);
    ctx->ok = (mbedtls_sha512_starts(&ctx->mb, 0) == 0);
#else
    ctx->state[0] = 0x6a09e667f3bcc908ULL;
    ctx->state[1] = 0xbb67ae8584caa73bULL;
    ctx->state[2] = 0x3c6ef372fe94f82bULL;
    ctx->state[3] = 0xa54ff53a5f1d36f1ULL;
    ctx->state[4] = 0x510e527fade682d1ULL;
    ctx->state[5] = 0x9b05688c2b3e6c1fULL;
    ctx->state[6] = 0x1f83d9abfb41bd6bULL;
    ctx->state[7] = 0x5be0cd19137e2179ULL;
    ctx->buf_len = 0;
    ctx->total_lo = 0;
    ctx->total_hi = 0;
#endif
}

static void k93_sha512_ctx_update(K93SHA512Ctx *ctx, const uint8_t *data, size_t len) {
    if (!data || len == 0) {
        return;
    }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (ctx->ok && mbedtls_sha512_update(&ctx->mb, data, len) != 0) {
        ctx->ok = 0;
    }
#else
    uint64_t add_lo = (uint64_t)len;
    ctx->total_lo += add_lo;
    if (ctx->total_lo < add_lo) {
        ctx->total_hi++;
    }

    size_t pos = 0;
    if (ctx->buf_len > 0) {
        size_t need = 128u - ctx->buf_len;
        if (len < need) {
            memcpy(ctx->buf + ctx->buf_len, data, len);
            ctx->buf_len += len;
            return;
        }
        memcpy(ctx->buf + ctx->buf_len, data, need);
        k93_sha512_transform(ctx->state, ctx->buf);
        ctx->buf_len = 0;
        pos += need;
    }
    while (len - pos >= 128u) {
        k93_sha512_transform(ctx->state, data + pos);
        pos += 128u;
    }
    if (pos < len) {
        ctx->buf_len = len - pos;
        memcpy(ctx->buf, data + pos, ctx->buf_len);
    }
#endif
}

static int k93_sha512_ctx_finish(K93SHA512Ctx *ctx, uint8_t out[K93_SHA512_DIGEST_LEN]) {
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    int ok = (ctx->ok && mbedtls_sha512_finish(&ctx->mb, out) == 0);
    if (!ok) {
        memset(out, 0, K93_SHA512_DIGEST_LEN);
    }
    mbedtls_sha512_free(&ctx->mb);
    ctx->ok = 0;
    return ok ? 0 : -1;
#else
    uint64_t bit_hi = (ctx->total_hi << 3) | (ctx->total_lo >> 61);
    uint64_t bit_lo = ctx->total_lo << 3;

    ctx->buf[ctx->buf_len++] = 0x80u;
    if (ctx->buf_len > 112u) {
        if (ctx->buf_len < 128u) {
            memset(ctx->buf + ctx->buf_len, 0, 128u - ctx->buf_len);
        }
        k93_sha512_transform(ctx->state, ctx->buf);
        ctx->buf_len = 0;
    }
    if (ctx->buf_len < 112u) {
        memset(ctx->buf + ctx->buf_len, 0, 112u - ctx->buf_len);
    }
    k93_store_be64(ctx->buf + 112u, bit_hi);
    k93_store_be64(ctx->buf + 120u, bit_lo);
    k93_sha512_transform(ctx->state, ctx->buf);

    for (int i = 0; i < 8; i++) {
        k93_store_be64(out + (size_t)i * 8u, ctx->state[i]);
    }
    k93_secure_zero(ctx, sizeof(*ctx));
    return 0;
#endif
}

void k93_sha512(const void *data, size_t len, uint8_t out[K93_SHA512_DIGEST_LEN]) {
    if (!out) {
        return;
    }
    const uint8_t *in = (const uint8_t *)(data ? data : "");
    if (!data) {
        len = 0;
    }
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    if (mbedtls_sha512(in, len, out, 0) != 0) {
        memset(out, 0, K93_SHA512_DIGEST_LEN);
    }
#else
    K93SHA512Ctx ctx;
    k93_sha512_ctx_init(&ctx);
    k93_sha512_ctx_update(&ctx, in, len);
    k93_sha512_ctx_finish(&ctx, out);
#endif
}

/* =========================================================================
 * HMAC-SHA1 & HMAC-SHA512 (RFC 2104)
 * ========================================================================= */

void k93_hmac_sha1(const void *key,
                   size_t key_len,
                   const void *data,
                   size_t data_len,
                   uint8_t out[K93_SHA1_DIGEST_LEN]) {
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
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (info && mbedtls_md_hmac(info, k, key_len, d, data_len, out) == 0) {
        return;
    }
#endif

    uint8_t k_block[64];
    memset(k_block, 0, sizeof(k_block));
    if (key_len > 64u) {
        k93_sha1(k, key_len, k_block);
    } else if (key_len > 0) {
        memcpy(k_block, k, key_len);
    }

    uint8_t ipad[64];
    uint8_t opad[64];
    for (size_t i = 0; i < 64u; i++) {
        ipad[i] = (uint8_t)(k_block[i] ^ 0x36u);
        opad[i] = (uint8_t)(k_block[i] ^ 0x5cu);
    }

    uint8_t inner_hash[K93_SHA1_DIGEST_LEN];
#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_sha1_context sctx;
    mbedtls_sha1_init(&sctx);
    int ok = (mbedtls_sha1_starts(&sctx) == 0 &&
              mbedtls_sha1_update(&sctx, ipad, sizeof(ipad)) == 0 &&
              (data_len == 0u || mbedtls_sha1_update(&sctx, d, data_len) == 0) &&
              mbedtls_sha1_finish(&sctx, inner_hash) == 0);
    mbedtls_sha1_free(&sctx);
    if (ok) {
        mbedtls_sha1_init(&sctx);
        ok = (mbedtls_sha1_starts(&sctx) == 0 &&
              mbedtls_sha1_update(&sctx, opad, sizeof(opad)) == 0 &&
              mbedtls_sha1_update(&sctx, inner_hash, sizeof(inner_hash)) == 0 &&
              mbedtls_sha1_finish(&sctx, out) == 0);
        mbedtls_sha1_free(&sctx);
    }
    if (!ok) {
        memset(out, 0, K93_SHA1_DIGEST_LEN);
    }
#else
    K93SHA1FallbackCtx sctx;
    k93_sha1_fb_init(&sctx);
    k93_sha1_fb_update(&sctx, ipad, sizeof(ipad));
    k93_sha1_fb_update(&sctx, d, data_len);
    k93_sha1_fb_finish(&sctx, inner_hash);

    k93_sha1_fb_init(&sctx);
    k93_sha1_fb_update(&sctx, opad, sizeof(opad));
    k93_sha1_fb_update(&sctx, inner_hash, sizeof(inner_hash));
    k93_sha1_fb_finish(&sctx, out);
#endif

    k93_secure_zero(k_block, sizeof(k_block));
    k93_secure_zero(ipad, sizeof(ipad));
    k93_secure_zero(opad, sizeof(opad));
    k93_secure_zero(inner_hash, sizeof(inner_hash));
}

void k93_hmac_sha512(const void *key,
                     size_t key_len,
                     const void *data,
                     size_t data_len,
                     uint8_t out[K93_SHA512_DIGEST_LEN]) {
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
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA512);
    if (info && mbedtls_md_hmac(info, k, key_len, d, data_len, out) == 0) {
        return;
    }
#endif

    uint8_t k_block[128];
    memset(k_block, 0, sizeof(k_block));
    if (key_len > 128u) {
        k93_sha512(k, key_len, k_block);
    } else if (key_len > 0) {
        memcpy(k_block, k, key_len);
    }

    uint8_t ipad[128];
    uint8_t opad[128];
    for (size_t i = 0; i < 128u; i++) {
        ipad[i] = (uint8_t)(k_block[i] ^ 0x36u);
        opad[i] = (uint8_t)(k_block[i] ^ 0x5cu);
    }

    uint8_t inner_hash[K93_SHA512_DIGEST_LEN];
    K93SHA512Ctx ctx;
    k93_sha512_ctx_init(&ctx);
    k93_sha512_ctx_update(&ctx, ipad, sizeof(ipad));
    k93_sha512_ctx_update(&ctx, d, data_len);
    k93_sha512_ctx_finish(&ctx, inner_hash);

    k93_sha512_ctx_init(&ctx);
    k93_sha512_ctx_update(&ctx, opad, sizeof(opad));
    k93_sha512_ctx_update(&ctx, inner_hash, sizeof(inner_hash));
    k93_sha512_ctx_finish(&ctx, out);

    k93_secure_zero(k_block, sizeof(k_block));
    k93_secure_zero(ipad, sizeof(ipad));
    k93_secure_zero(opad, sizeof(opad));
    k93_secure_zero(inner_hash, sizeof(inner_hash));
}

/* =========================================================================
 * PBKDF2-HMAC-SHA256 (RFC 2898 / RFC 6070)
 * ========================================================================= */

int k93_pbkdf2_hmac_sha256(const void *password,
                           size_t password_len,
                           const uint8_t *salt,
                           size_t salt_len,
                           uint32_t iterations,
                           uint8_t *out_key,
                           size_t out_len) {
    if (!out_key || out_len == 0 || iterations == 0) {
        return -1;
    }
    if (password_len > 0 && !password) {
        return -1;
    }
    if (salt_len > 0 && !salt) {
        return -1;
    }
    if (out_len > (size_t)UINT32_MAX || salt_len > SIZE_MAX - 4u) {
        return -1;
    }

    const uint8_t *pw = (const uint8_t *)(password ? password : "");
    const uint8_t *sl = salt ? salt : (const uint8_t *)"";

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    int rc = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
                                           pw,
                                           password_len,
                                           sl,
                                           salt_len,
                                           (unsigned int)iterations,
                                           (uint32_t)out_len,
                                           out_key);
    if (rc != 0) {
        k93_secure_zero(out_key, out_len);
        return -1;
    }
    return 0;
#else
    uint8_t salt_stack[256];
    size_t sb_len = salt_len + 4u;
    uint8_t *salt_blk = (sb_len <= sizeof(salt_stack)) ? salt_stack : (uint8_t *)malloc(sb_len);
    if (!salt_blk) {
        k93_secure_zero(out_key, out_len);
        return -1;
    }
    if (salt_len > 0) {
        memcpy(salt_blk, sl, salt_len);
    }

    uint8_t pw_kblock[64];
    memset(pw_kblock, 0, sizeof(pw_kblock));
    if (password_len > 64u) {
        k93_sha256(pw, password_len, pw_kblock);
    } else if (password_len > 0u) {
        memcpy(pw_kblock, pw, password_len);
    }

    uint8_t u[K93_SHA256_DIGEST_LEN];
    uint8_t t[K93_SHA256_DIGEST_LEN];
    size_t pos = 0;
    uint32_t block_idx = 1u;

    while (pos < out_len) {
        k93_store_be32(salt_blk + salt_len, block_idx);
        k93_hmac_sha256_streaming_kblock(pw_kblock, salt_blk, sb_len, u);
        memcpy(t, u, sizeof(t));

        for (uint32_t iter = 1u; iter < iterations; iter++) {
            k93_hmac_sha256_streaming_kblock(pw_kblock, u, sizeof(u), u);
            for (size_t j = 0; j < sizeof(t); j++) {
                t[j] = (uint8_t)(t[j] ^ u[j]);
            }
        }

        size_t take = out_len - pos;
        if (take > K93_SHA256_DIGEST_LEN) {
            take = K93_SHA256_DIGEST_LEN;
        }
        memcpy(out_key + pos, t, take);
        pos += take;
        block_idx++;
    }

    k93_secure_zero(pw_kblock, sizeof(pw_kblock));
    k93_secure_zero(u, sizeof(u));
    k93_secure_zero(t, sizeof(t));
    k93_secure_zero(salt_blk, sb_len);
    if (salt_blk != salt_stack) {
        free(salt_blk);
    }
    return 0;
#endif
}

/* =========================================================================
 * HKDF-SHA256 (RFC 5869)
 * ========================================================================= */

int k93_hkdf_sha256_extract(const uint8_t *salt,
                            size_t salt_len,
                            const uint8_t *ikm,
                            size_t ikm_len,
                            uint8_t out_prk[K93_SHA256_DIGEST_LEN]) {
    if (!out_prk) {
        return -1;
    }
    if (salt_len > 0 && !salt) {
        return -1;
    }
    if (ikm_len > 0 && !ikm) {
        return -1;
    }

    uint8_t zero_salt[K93_SHA256_DIGEST_LEN];
    memset(zero_salt, 0, sizeof(zero_salt));
    const uint8_t *eff_salt = (salt && salt_len > 0) ? salt : zero_salt;
    size_t eff_salt_len = (salt && salt_len > 0) ? salt_len : sizeof(zero_salt);
    const uint8_t *eff_ikm = ikm ? ikm : (const uint8_t *)"";

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) {
        return -1;
    }
    int rc = mbedtls_hkdf_extract(info, eff_salt, eff_salt_len, eff_ikm, ikm_len, out_prk);
    if (rc != 0) {
        k93_secure_zero(out_prk, K93_SHA256_DIGEST_LEN);
        return -1;
    }
    return 0;
#else
    k93_hmac_sha256(eff_salt, eff_salt_len, eff_ikm, ikm_len, out_prk);
    return 0;
#endif
}

int k93_hkdf_sha256_expand(const uint8_t *prk,
                           size_t prk_len,
                           const uint8_t *info,
                           size_t info_len,
                           uint8_t *out_okm,
                           size_t okm_len) {
    if (!prk || prk_len < K93_SHA256_DIGEST_LEN || okm_len > K93_HKDF_SHA256_MAX_LEN) {
        return -1;
    }
    if (info_len > 0 && !info) {
        return -1;
    }
    if (okm_len == 0) {
        return 0;
    }
    if (!out_okm) {
        return -1;
    }

    const uint8_t *eff_info = info ? info : (const uint8_t *)"";

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) {
        return -1;
    }
    int rc = mbedtls_hkdf_expand(md, prk, prk_len, eff_info, info_len, out_okm, okm_len);
    if (rc != 0) {
        k93_secure_zero(out_okm, okm_len);
        return -1;
    }
    return 0;
#else
    if (info_len > SIZE_MAX - K93_SHA256_DIGEST_LEN - 1u) {
        return -1;
    }
    size_t max_msg_len = K93_SHA256_DIGEST_LEN + info_len + 1u;
    uint8_t stack_buf[256];
    uint8_t *msg_buf = (max_msg_len <= sizeof(stack_buf)) ? stack_buf : (uint8_t *)malloc(max_msg_len);
    if (!msg_buf) {
        k93_secure_zero(out_okm, okm_len);
        return -1;
    }

    uint8_t prk_kblock[64];
    memset(prk_kblock, 0, sizeof(prk_kblock));
    if (prk_len > 64u) {
        k93_sha256(prk, prk_len, prk_kblock);
    } else if (prk_len > 0u) {
        memcpy(prk_kblock, prk, prk_len);
    }

    uint8_t t[K93_SHA256_DIGEST_LEN];
    size_t t_len = 0;
    size_t pos = 0;
    uint8_t counter = 1u;

    while (pos < okm_len) {
        size_t off = 0;
        if (t_len > 0) {
            memcpy(msg_buf, t, t_len);
            off = t_len;
        }
        if (info_len > 0) {
            memcpy(msg_buf + off, eff_info, info_len);
            off += info_len;
        }
        msg_buf[off++] = counter;

        k93_hmac_sha256_streaming_kblock(prk_kblock, msg_buf, off, t);
        t_len = K93_SHA256_DIGEST_LEN;

        size_t take = okm_len - pos;
        if (take > K93_SHA256_DIGEST_LEN) {
            take = K93_SHA256_DIGEST_LEN;
        }
        memcpy(out_okm + pos, t, take);
        pos += take;
        counter++;
    }

    k93_secure_zero(prk_kblock, sizeof(prk_kblock));
    k93_secure_zero(t, sizeof(t));
    k93_secure_zero(msg_buf, max_msg_len);
    if (msg_buf != stack_buf) {
        free(msg_buf);
    }
    return 0;
#endif
}

int k93_hkdf_sha256(const uint8_t *salt,
                    size_t salt_len,
                    const uint8_t *ikm,
                    size_t ikm_len,
                    const uint8_t *info,
                    size_t info_len,
                    uint8_t *out_okm,
                    size_t okm_len) {
    uint8_t prk[K93_SHA256_DIGEST_LEN];
    if (k93_hkdf_sha256_extract(salt, salt_len, ikm, ikm_len, prk) != 0) {
        return -1;
    }
    int rc = k93_hkdf_sha256_expand(prk, sizeof(prk), info, info_len, out_okm, okm_len);
    k93_secure_zero(prk, sizeof(prk));
    return rc;
}

/* =========================================================================
 * ChaCha20-Poly1305 AEAD (RFC 8439)
 * ========================================================================= */

#if !(defined(HAVE_MBEDTLS) && HAVE_MBEDTLS)
static void k93_chacha20_quarter_round(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    *a += *b; *d ^= *a; *d = k93_rotl32(*d, 16);
    *c += *d; *b ^= *c; *b = k93_rotl32(*b, 12);
    *a += *b; *d ^= *a; *d = k93_rotl32(*d, 8);
    *c += *d; *b ^= *c; *b = k93_rotl32(*b, 7);
}

static void k93_chacha20_block(const uint8_t key[32],
                               uint32_t counter,
                               const uint8_t nonce[12],
                               uint8_t out[64]) {
    uint32_t init[16];
    init[0]  = 0x61707865u;
    init[1]  = 0x3320646eu;
    init[2]  = 0x79622d32u;
    init[3]  = 0x6b206574u;
    for (int i = 0; i < 8; i++) {
        init[4 + i] = k93_load_le32(key + (size_t)i * 4u);
    }
    init[12] = counter;
    init[13] = k93_load_le32(nonce + 0u);
    init[14] = k93_load_le32(nonce + 4u);
    init[15] = k93_load_le32(nonce + 8u);

    uint32_t s[16];
    memcpy(s, init, sizeof(s));

    for (int r = 0; r < 10; r++) {
        k93_chacha20_quarter_round(&s[0], &s[4], &s[8],  &s[12]);
        k93_chacha20_quarter_round(&s[1], &s[5], &s[9],  &s[13]);
        k93_chacha20_quarter_round(&s[2], &s[6], &s[10], &s[14]);
        k93_chacha20_quarter_round(&s[3], &s[7], &s[11], &s[15]);
        k93_chacha20_quarter_round(&s[0], &s[5], &s[10], &s[15]);
        k93_chacha20_quarter_round(&s[1], &s[6], &s[11], &s[12]);
        k93_chacha20_quarter_round(&s[2], &s[7], &s[8],  &s[13]);
        k93_chacha20_quarter_round(&s[3], &s[4], &s[9],  &s[14]);
    }

    for (int i = 0; i < 16; i++) {
        k93_store_le32(out + (size_t)i * 4u, s[i] + init[i]);
    }
    k93_secure_zero(init, sizeof(init));
    k93_secure_zero(s, sizeof(s));
}

static void k93_chacha20_xor(const uint8_t key[32],
                             uint32_t start_counter,
                             const uint8_t nonce[12],
                             const uint8_t *in,
                             uint8_t *out,
                             size_t len) {
    uint8_t block[64];
    size_t pos = 0;
    uint32_t ctr = start_counter;
    while (pos < len) {
        k93_chacha20_block(key, ctr++, nonce, block);
        size_t chunk = len - pos;
        if (chunk > 64u) {
            chunk = 64u;
        }
        for (size_t i = 0; i < chunk; i++) {
            out[pos + i] = (uint8_t)(in[pos + i] ^ block[i]);
        }
        pos += chunk;
    }
    k93_secure_zero(block, sizeof(block));
}

typedef struct K93Poly1305Ctx {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t  buf[16];
    size_t   buf_len;
} K93Poly1305Ctx;

static void k93_poly1305_init(K93Poly1305Ctx *ctx, const uint8_t key[32]) {
    uint8_t rk[16];
    memcpy(rk, key, 16u);
    rk[3]  &= 15u;  rk[7]  &= 15u;  rk[11] &= 15u; rk[15] &= 15u;
    rk[4]  &= 252u; rk[8]  &= 252u; rk[12] &= 252u;

    ctx->r[0] = (k93_load_le32(rk +  0u)      ) & 0x03ffffffu;
    ctx->r[1] = (k93_load_le32(rk +  3u) >>  2) & 0x03ffffffu;
    ctx->r[2] = (k93_load_le32(rk +  6u) >>  4) & 0x03ffffffu;
    ctx->r[3] = (k93_load_le32(rk +  9u) >>  6) & 0x03ffffffu;
    ctx->r[4] = (k93_load_le32(rk + 12u) >>  8) & 0x03ffffffu;
    k93_secure_zero(rk, sizeof(rk));

    ctx->h[0] = 0; ctx->h[1] = 0; ctx->h[2] = 0; ctx->h[3] = 0; ctx->h[4] = 0;
    ctx->pad[0] = k93_load_le32(key + 16u);
    ctx->pad[1] = k93_load_le32(key + 20u);
    ctx->pad[2] = k93_load_le32(key + 24u);
    ctx->pad[3] = k93_load_le32(key + 28u);
    ctx->buf_len = 0;
}

static void k93_poly1305_block(K93Poly1305Ctx *ctx, const uint8_t blk[16], int is_final_partial) {
    uint32_t hib = is_final_partial ? 0u : (1u << 24);
    uint32_t r0 = ctx->r[0], r1 = ctx->r[1], r2 = ctx->r[2], r3 = ctx->r[3], r4 = ctx->r[4];
    uint32_t s1 = r1 * 5u,   s2 = r2 * 5u,   s3 = r3 * 5u,   s4 = r4 * 5u;

    uint32_t h0 = ctx->h[0] + ((k93_load_le32(blk +  0u)      ) & 0x03ffffffu);
    uint32_t h1 = ctx->h[1] + ((k93_load_le32(blk +  3u) >>  2) & 0x03ffffffu);
    uint32_t h2 = ctx->h[2] + ((k93_load_le32(blk +  6u) >>  4) & 0x03ffffffu);
    uint32_t h3 = ctx->h[3] + ((k93_load_le32(blk +  9u) >>  6) & 0x03ffffffu);
    uint32_t h4 = ctx->h[4] + ((k93_load_le32(blk + 12u) >>  8) | hib);

    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

    uint32_t c;
    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x03ffffffu;
    d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x03ffffffu;
    d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x03ffffffu;
    d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x03ffffffu;
    d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x03ffffffu;
    h0 += c * 5u; c = h0 >> 26; h0 &= 0x03ffffffu;
    h1 += c;

    ctx->h[0] = h0; ctx->h[1] = h1; ctx->h[2] = h2; ctx->h[3] = h3; ctx->h[4] = h4;
}

static void k93_poly1305_update(K93Poly1305Ctx *ctx, const uint8_t *data, size_t len) {
    if (!data || len == 0) {
        return;
    }
    size_t pos = 0;
    if (ctx->buf_len > 0) {
        size_t need = 16u - ctx->buf_len;
        if (len < need) {
            memcpy(ctx->buf + ctx->buf_len, data, len);
            ctx->buf_len += len;
            return;
        }
        memcpy(ctx->buf + ctx->buf_len, data, need);
        k93_poly1305_block(ctx, ctx->buf, 0);
        ctx->buf_len = 0;
        pos += need;
    }
    while (len - pos >= 16u) {
        k93_poly1305_block(ctx, data + pos, 0);
        pos += 16u;
    }
    if (pos < len) {
        ctx->buf_len = len - pos;
        memcpy(ctx->buf, data + pos, ctx->buf_len);
    }
}

static void k93_poly1305_finish(K93Poly1305Ctx *ctx, uint8_t mac[16]) {
    if (ctx->buf_len > 0) {
        ctx->buf[ctx->buf_len++] = 0x01u;
        while (ctx->buf_len < 16u) {
            ctx->buf[ctx->buf_len++] = 0x00u;
        }
        k93_poly1305_block(ctx, ctx->buf, 1);
    }

    uint32_t h0 = ctx->h[0], h1 = ctx->h[1], h2 = ctx->h[2], h3 = ctx->h[3], h4 = ctx->h[4];
    uint32_t c;
    c = h1 >> 26; h1 &= 0x03ffffffu;
    h2 += c; c = h2 >> 26; h2 &= 0x03ffffffu;
    h3 += c; c = h3 >> 26; h3 &= 0x03ffffffu;
    h4 += c; c = h4 >> 26; h4 &= 0x03ffffffu;
    h0 += c * 5u; c = h0 >> 26; h0 &= 0x03ffffffu;
    h1 += c;

    uint32_t g0 = h0 + 5u; c = g0 >> 26; g0 &= 0x03ffffffu;
    uint32_t g1 = h1 + c;  c = g1 >> 26; g1 &= 0x03ffffffu;
    uint32_t g2 = h2 + c;  c = g2 >> 26; g2 &= 0x03ffffffu;
    uint32_t g3 = h3 + c;  c = g3 >> 26; g3 &= 0x03ffffffu;
    uint32_t g4 = h4 + c - (1u << 26);

    uint32_t mask = (g4 >> 31) - 1u;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4;

    h0 = ((h0      ) | (h1 << 26)) & 0xffffffffu;
    h1 = ((h1 >>  6) | (h2 << 20)) & 0xffffffffu;
    h2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffu;
    h3 = ((h3 >> 18) | (h4 <<  8)) & 0xffffffffu;

    uint64_t f;
    f = (uint64_t)h0 + ctx->pad[0];                h0 = (uint32_t)f;
    f = (uint64_t)h1 + ctx->pad[1] + (f >> 32);    h1 = (uint32_t)f;
    f = (uint64_t)h2 + ctx->pad[2] + (f >> 32);    h2 = (uint32_t)f;
    f = (uint64_t)h3 + ctx->pad[3] + (f >> 32);    h3 = (uint32_t)f;

    k93_store_le32(mac +  0u, h0);
    k93_store_le32(mac +  4u, h1);
    k93_store_le32(mac +  8u, h2);
    k93_store_le32(mac + 12u, h3);
    k93_secure_zero(ctx, sizeof(*ctx));
}

static void k93_chacha20_poly1305_mac(const uint8_t key[32],
                                      const uint8_t nonce[12],
                                      const uint8_t *aad,
                                      size_t aad_len,
                                      const uint8_t *ct,
                                      size_t ct_len,
                                      uint8_t tag[16]) {
    uint8_t otk_block[64];
    static const uint8_t zeros[16] = { 0 };
    k93_chacha20_block(key, 0u, nonce, otk_block);

    K93Poly1305Ctx poly;
    k93_poly1305_init(&poly, otk_block);
    k93_secure_zero(otk_block, sizeof(otk_block));

    if (aad_len > 0) {
        k93_poly1305_update(&poly, aad, aad_len);
        size_t pad = (16u - (aad_len & 15u)) & 15u;
        if (pad > 0) {
            k93_poly1305_update(&poly, zeros, pad);
        }
    }
    if (ct_len > 0) {
        k93_poly1305_update(&poly, ct, ct_len);
        size_t pad = (16u - (ct_len & 15u)) & 15u;
        if (pad > 0) {
            k93_poly1305_update(&poly, zeros, pad);
        }
    }

    uint8_t lens[16];
    k93_store_le64(lens, (uint64_t)aad_len);
    k93_store_le64(lens + 8u, (uint64_t)ct_len);
    k93_poly1305_update(&poly, lens, sizeof(lens));
    k93_poly1305_finish(&poly, tag);
}
#endif /* !HAVE_MBEDTLS */

int k93_chacha20_poly1305_encrypt(const uint8_t key[K93_CHACHA20_KEY_LEN],
                                  const uint8_t nonce[K93_CHACHA20_NONCE_LEN],
                                  const uint8_t *aad,
                                  size_t aad_len,
                                  const uint8_t *plaintext,
                                  size_t pt_len,
                                  uint8_t *ciphertext,
                                  uint8_t tag[K93_POLY1305_TAG_LEN]) {
    if (!key || !nonce || !tag) {
        return -1;
    }
    if (aad_len > 0 && !aad) {
        return -1;
    }
    if (pt_len > 0 && (!plaintext || !ciphertext)) {
        return -1;
    }
    if ((uint64_t)pt_len > 274877906816ULL) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    int rc = mbedtls_chachapoly_setkey(&ctx, key);
    if (rc == 0) {
        rc = mbedtls_chachapoly_encrypt_and_tag(&ctx,
                                                pt_len,
                                                nonce,
                                                aad,
                                                aad_len,
                                                plaintext,
                                                ciphertext,
                                                tag);
    }
    mbedtls_chachapoly_free(&ctx);
    return (rc == 0) ? 0 : -1;
#else
    if (pt_len > 0) {
        k93_chacha20_xor(key, 1u, nonce, plaintext, ciphertext, pt_len);
    }
    k93_chacha20_poly1305_mac(key, nonce, aad, aad_len, ciphertext, pt_len, tag);
    return 0;
#endif
}

int k93_chacha20_poly1305_decrypt(const uint8_t key[K93_CHACHA20_KEY_LEN],
                                  const uint8_t nonce[K93_CHACHA20_NONCE_LEN],
                                  const uint8_t *aad,
                                  size_t aad_len,
                                  const uint8_t *ciphertext,
                                  size_t ct_len,
                                  const uint8_t tag[K93_POLY1305_TAG_LEN],
                                  uint8_t *plaintext) {
    if (!key || !nonce || !tag) {
        return -1;
    }
    if (aad_len > 0 && !aad) {
        return -1;
    }
    if (ct_len > 0 && (!ciphertext || !plaintext)) {
        return -1;
    }
    if ((uint64_t)ct_len > 274877906816ULL) {
        return -1;
    }

#if defined(HAVE_MBEDTLS) && HAVE_MBEDTLS
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    int rc = mbedtls_chachapoly_setkey(&ctx, key);
    if (rc == 0) {
        rc = mbedtls_chachapoly_auth_decrypt(&ctx,
                                             ct_len,
                                             nonce,
                                             aad,
                                             aad_len,
                                             tag,
                                             ciphertext,
                                             plaintext);
    }
    mbedtls_chachapoly_free(&ctx);
    if (rc != 0) {
        if (ct_len > 0 && plaintext) {
            k93_secure_zero(plaintext, ct_len);
        }
        return -1;
    }
    return 0;
#else
    uint8_t expected[K93_POLY1305_TAG_LEN];
    k93_chacha20_poly1305_mac(key, nonce, aad, aad_len, ciphertext, ct_len, expected);
    int ok = k93_ct_equal(expected, tag, K93_POLY1305_TAG_LEN);
    k93_secure_zero(expected, sizeof(expected));

    if (!ok) {
        if (ct_len > 0 && plaintext) {
            k93_secure_zero(plaintext, ct_len);
        }
        return -1;
    }
    if (ct_len > 0) {
        k93_chacha20_xor(key, 1u, nonce, ciphertext, plaintext, ct_len);
    }
    return 0;
#endif
}

/* =========================================================================
 * GF(2^255 - 19) Constant-Time Arithmetic (Shared by X25519 & Ed25519)
 * 16 x 16-bit radix limbs in int64_t: pure C99, zero __int128, zero shift UB.
 * ========================================================================= */

typedef int64_t k93_gf[16];

static int64_t k93_asr(int64_t x, unsigned shift) {
    uint64_t ux = (uint64_t)x;
    uint64_t sign = 0ULL - (ux >> 63);
    return (int64_t)((ux >> shift) | (sign << (64u - shift)));
}

static void k93_gf_zero(k93_gf o) {
    for (int i = 0; i < 16; i++) {
        o[i] = 0;
    }
}

static void k93_gf_one(k93_gf o) {
    k93_gf_zero(o);
    o[0] = 1;
}

static void k93_gf_copy(k93_gf o, const k93_gf a) {
    for (int i = 0; i < 16; i++) {
        o[i] = a[i];
    }
}

static void k93_gf_add(k93_gf o, const k93_gf a, const k93_gf b) {
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] + b[i];
    }
}

static void k93_gf_sub(k93_gf o, const k93_gf a, const k93_gf b) {
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] - b[i];
    }
}

static void k93_gf_carry(k93_gf o) {
    for (int i = 0; i < 16; i++) {
        int64_t c = k93_asr(o[i], 16u);
        o[i] -= c * 65536LL;
        if (i < 15) {
            o[i + 1] += c;
        } else {
            o[0] += c * 38LL;
        }
    }
}

static void k93_gf_cswap(k93_gf p, k93_gf q, int64_t b) {
    uint64_t mask = 0ULL - (uint64_t)(b & 1LL);
    for (int i = 0; i < 16; i++) {
        uint64_t t = mask & ((uint64_t)p[i] ^ (uint64_t)q[i]);
        p[i] = (int64_t)((uint64_t)p[i] ^ t);
        q[i] = (int64_t)((uint64_t)q[i] ^ t);
    }
}

static void k93_gf_sel(k93_gf dst, const k93_gf src, int64_t b) {
    uint64_t mask = 0ULL - (uint64_t)(b & 1LL);
    for (int i = 0; i < 16; i++) {
        uint64_t t = mask & ((uint64_t)dst[i] ^ (uint64_t)src[i]);
        dst[i] = (int64_t)((uint64_t)dst[i] ^ t);
    }
}

static void k93_fe_mul(k93_gf o, const k93_gf a, const k93_gf b) {
    int64_t t[31];
    memset(t, 0, sizeof(t));
    for (int i = 0; i < 16; i++) {
        for (int j = 0; j < 16; j++) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; i++) {
        t[i] += 38LL * t[i + 16];
    }
    for (int i = 0; i < 16; i++) {
        o[i] = t[i];
    }
    k93_secure_zero(t, sizeof(t));
    k93_gf_carry(o);
    k93_gf_carry(o);
}

static void k93_gf_sq(k93_gf o, const k93_gf a) {
    k93_fe_mul(o, a, a);
}

static void k93_gf_unpack(k93_gf o, const uint8_t n[32]) {
    for (int i = 0; i < 16; i++) {
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7fff;
}

static void k93_gf_pack(uint8_t o[32], const k93_gf n) {
    k93_gf t;
    k93_gf m;
    k93_gf_copy(t, n);
    k93_gf_carry(t);
    k93_gf_carry(t);
    k93_gf_carry(t);

    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            int64_t borrow = (int64_t)(((uint64_t)m[i - 1] >> 16) & 1ULL);
            m[i] = t[i] - 0xffff - borrow;
            m[i - 1] = (int64_t)((uint64_t)m[i - 1] & 0xffffULL);
        }
        int64_t borrow14 = (int64_t)(((uint64_t)m[14] >> 16) & 1ULL);
        m[15] = t[15] - 0x7fff - borrow14;
        int64_t b = (int64_t)(((uint64_t)m[15] >> 16) & 1ULL);
        m[14] = (int64_t)((uint64_t)m[14] & 0xffffULL);
        k93_gf_sel(t, m, 1 - b);
    }

    for (int i = 0; i < 16; i++) {
        o[2 * i]     = (uint8_t)((uint64_t)t[i] & 0xffULL);
        o[2 * i + 1] = (uint8_t)(((uint64_t)t[i] >> 8) & 0xffULL);
    }
    k93_secure_zero(t, sizeof(t));
    k93_secure_zero(m, sizeof(m));
}

static void k93_gf_inv(k93_gf o, const k93_gf i) {
    k93_gf c;
    k93_gf_copy(c, i);
    for (int a = 253; a >= 0; a--) {
        k93_gf_sq(c, c);
        if (a != 2 && a != 4) {
            k93_fe_mul(c, c, i);
        }
    }
    k93_gf_copy(o, c);
    k93_secure_zero(c, sizeof(c));
}

static void k93_gf_pow2523(k93_gf o, const k93_gf i) {
    k93_gf c;
    k93_gf_copy(c, i);
    for (int a = 250; a >= 0; a--) {
        k93_gf_sq(c, c);
        if (a != 1) {
            k93_fe_mul(c, c, i);
        }
    }
    k93_gf_copy(o, c);
    k93_secure_zero(c, sizeof(c));
}

static uint8_t k93_gf_parity(const k93_gf a) {
    uint8_t d[32];
    k93_gf_pack(d, a);
    uint8_t p = (uint8_t)(d[0] & 1u);
    k93_secure_zero(d, sizeof(d));
    return p;
}

static int k93_gf_is_zero(const k93_gf a) {
    uint8_t d[32];
    k93_gf_pack(d, a);
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++) {
        acc = (uint8_t)(acc | d[i]);
    }
    k93_secure_zero(d, sizeof(d));
    return (acc == 0u) ? 1 : 0;
}

/* =========================================================================
 * X25519 (RFC 7748)
 * ========================================================================= */

static void k93_x25519_scalarmult(uint8_t out[32],
                                  const uint8_t scalar[32],
                                  const uint8_t point[32]) {
    static const k93_gf a24 = { 0xdb41, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t k[32];
    memcpy(k, scalar, 32u);
    k[0]  &= 248u;
    k[31] &= 127u;
    k[31] |= 64u;

    k93_gf x1, x2, z2, x3, z3;
    k93_gf a, aa, b, bb, e, c, d, da, cb, t0, t1;

    k93_gf_unpack(x1, point);
    k93_gf_one(x2);
    k93_gf_zero(z2);
    k93_gf_copy(x3, x1);
    k93_gf_one(z3);

    int64_t swap = 0;
    for (int pos = 254; pos >= 0; pos--) {
        int64_t bit = (int64_t)((k[pos >> 3] >> (pos & 7)) & 1u);
        swap ^= bit;
        k93_gf_cswap(x2, x3, swap);
        k93_gf_cswap(z2, z3, swap);
        swap = bit;

        k93_gf_add(a, x2, z2);
        k93_gf_sq(aa, a);
        k93_gf_sub(b, x2, z2);
        k93_gf_sq(bb, b);
        k93_gf_sub(e, aa, bb);
        k93_gf_add(c, x3, z3);
        k93_gf_sub(d, x3, z3);
        k93_fe_mul(da, d, a);
        k93_fe_mul(cb, c, b);
        k93_gf_add(t0, da, cb);
        k93_gf_sq(x3, t0);
        k93_gf_sub(t1, da, cb);
        k93_gf_sq(t0, t1);
        k93_fe_mul(z3, x1, t0);
        k93_fe_mul(x2, aa, bb);
        k93_fe_mul(t0, a24, e);
        k93_gf_add(t1, aa, t0);
        k93_fe_mul(z2, e, t1);
    }

    k93_gf_cswap(x2, x3, swap);
    k93_gf_cswap(z2, z3, swap);

    k93_gf_inv(z2, z2);
    k93_fe_mul(x2, x2, z2);
    k93_gf_pack(out, x2);

    k93_secure_zero(k, sizeof(k));
    k93_secure_zero(x1, sizeof(x1));
    k93_secure_zero(x2, sizeof(x2));
    k93_secure_zero(z2, sizeof(z2));
    k93_secure_zero(x3, sizeof(x3));
    k93_secure_zero(z3, sizeof(z3));
    k93_secure_zero(a, sizeof(a));
    k93_secure_zero(aa, sizeof(aa));
    k93_secure_zero(b, sizeof(b));
    k93_secure_zero(bb, sizeof(bb));
    k93_secure_zero(e, sizeof(e));
    k93_secure_zero(c, sizeof(c));
    k93_secure_zero(d, sizeof(d));
    k93_secure_zero(da, sizeof(da));
    k93_secure_zero(cb, sizeof(cb));
    k93_secure_zero(t0, sizeof(t0));
    k93_secure_zero(t1, sizeof(t1));
}

int k93_x25519_public_key(const uint8_t secret_key[K93_X25519_KEY_LEN],
                          uint8_t out_public_key[K93_X25519_KEY_LEN]) {
    if (!secret_key || !out_public_key) {
        return -1;
    }
    static const uint8_t basepoint[32] = { 9 };
    k93_x25519_scalarmult(out_public_key, secret_key, basepoint);
    return 0;
}

int k93_x25519_keypair(uint8_t out_public_key[K93_X25519_KEY_LEN],
                       uint8_t out_secret_key[K93_X25519_KEY_LEN]) {
    if (!out_public_key || !out_secret_key) {
        return -1;
    }
    if (k93_random_bytes(out_secret_key, K93_X25519_KEY_LEN) != 0) {
        return -1;
    }
    out_secret_key[0]  &= 248u;
    out_secret_key[31] &= 127u;
    out_secret_key[31] |= 64u;
    return k93_x25519_public_key(out_secret_key, out_public_key);
}

int k93_x25519_shared_secret(const uint8_t secret_key[K93_X25519_KEY_LEN],
                             const uint8_t peer_public_key[K93_X25519_KEY_LEN],
                             uint8_t out_shared[K93_X25519_KEY_LEN]) {
    if (!secret_key || !peer_public_key || !out_shared) {
        return -1;
    }
    k93_x25519_scalarmult(out_shared, secret_key, peer_public_key);

    /* Reject all-zero low-order shared secret in constant time (RFC 7748 Section 6.1). */
    volatile uint8_t acc = 0;
    for (size_t i = 0; i < K93_X25519_KEY_LEN; i++) {
        acc = (uint8_t)(acc | out_shared[i]);
    }
    if (acc == 0u) {
        k93_secure_zero(out_shared, K93_X25519_KEY_LEN);
        return -1;
    }
    return 0;
}

/* =========================================================================
 * Ed25519 PureEdDSA (RFC 8032)
 * ========================================================================= */

typedef struct K93EdPoint {
    k93_gf x;
    k93_gf y;
    k93_gf z;
    k93_gf t;
} K93EdPoint;

static const k93_gf k93_ed_d = {
    0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
    0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203
};

static const k93_gf k93_ed_d2 = {
    0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
    0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406
};

static const k93_gf k93_ed_bx = {
    0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
    0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169
};

static const k93_gf k93_ed_by = {
    0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666
};

static const k93_gf k93_ed_sqrtm1 = {
    0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
    0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83
};

static const uint8_t k93_ed_L[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
};

static void k93_ed_point_zero(K93EdPoint *p) {
    k93_gf_zero(p->x);
    k93_gf_one(p->y);
    k93_gf_one(p->z);
    k93_gf_zero(p->t);
}

static void k93_ed_point_base(K93EdPoint *p) {
    k93_gf_copy(p->x, k93_ed_bx);
    k93_gf_copy(p->y, k93_ed_by);
    k93_gf_one(p->z);
    k93_fe_mul(p->t, p->x, p->y);
}

static void k93_ed_point_cswap(K93EdPoint *p, K93EdPoint *q, int64_t b) {
    k93_gf_cswap(p->x, q->x, b);
    k93_gf_cswap(p->y, q->y, b);
    k93_gf_cswap(p->z, q->z, b);
    k93_gf_cswap(p->t, q->t, b);
}

static void k93_ed_point_add(K93EdPoint *p, const K93EdPoint *q) {
    k93_gf a, b, c, d, e, f, g, h, t;

    k93_gf_sub(a, p->y, p->x);
    k93_gf_sub(t, q->y, q->x);
    k93_fe_mul(a, a, t);

    k93_gf_add(b, p->y, p->x);
    k93_gf_add(t, q->y, q->x);
    k93_fe_mul(b, b, t);

    k93_fe_mul(c, p->t, q->t);
    k93_fe_mul(c, c, k93_ed_d2);

    k93_fe_mul(d, p->z, q->z);
    k93_gf_add(d, d, d);

    k93_gf_sub(e, b, a);
    k93_gf_sub(f, d, c);
    k93_gf_add(g, d, c);
    k93_gf_add(h, b, a);

    k93_fe_mul(p->x, e, f);
    k93_fe_mul(p->y, g, h);
    k93_fe_mul(p->t, e, h);
    k93_fe_mul(p->z, f, g);

    k93_secure_zero(a, sizeof(a));
    k93_secure_zero(b, sizeof(b));
    k93_secure_zero(c, sizeof(c));
    k93_secure_zero(d, sizeof(d));
    k93_secure_zero(e, sizeof(e));
    k93_secure_zero(f, sizeof(f));
    k93_secure_zero(g, sizeof(g));
    k93_secure_zero(h, sizeof(h));
    k93_secure_zero(t, sizeof(t));
}

static void k93_ed_scalarmult(K93EdPoint *out, const K93EdPoint *base, const uint8_t s[32]) {
    K93EdPoint p;
    K93EdPoint q = *base;
    k93_ed_point_zero(&p);

    for (int i = 255; i >= 0; i--) {
        int64_t bit = (int64_t)((s[i >> 3] >> (i & 7)) & 1u);
        k93_ed_point_cswap(&p, &q, bit);
        k93_ed_point_add(&q, &p);
        k93_ed_point_add(&p, &p);
        k93_ed_point_cswap(&p, &q, bit);
    }
    *out = p;
    k93_secure_zero(&p, sizeof(p));
    k93_secure_zero(&q, sizeof(q));
}

static void k93_ed_pack(uint8_t out[32], const K93EdPoint *p) {
    k93_gf zi, tx, ty;
    k93_gf_inv(zi, p->z);
    k93_fe_mul(tx, p->x, zi);
    k93_fe_mul(ty, p->y, zi);
    k93_gf_pack(out, ty);
    out[31] = (uint8_t)(out[31] ^ (uint8_t)(k93_gf_parity(tx) << 7));
    k93_secure_zero(zi, sizeof(zi));
    k93_secure_zero(tx, sizeof(tx));
    k93_secure_zero(ty, sizeof(ty));
}

static int k93_ed_unpack(K93EdPoint *out, const uint8_t in[32]) {
    uint8_t sign = (uint8_t)((in[31] >> 7) & 1u);

    /* Reject non-canonical y >= 2^255 - 19 per RFC 8032 Section 5.1.3. */
    uint8_t ybytes[32];
    memcpy(ybytes, in, 32u);
    ybytes[31] &= 0x7fu;
    if (ybytes[31] == 0x7fu) {
        int all_ff = 1;
        for (int i = 1; i < 31; i++) {
            if (ybytes[i] != 0xffu) {
                all_ff = 0;
                break;
            }
        }
        if (all_ff && ybytes[0] >= 0xedu) {
            return -1;
        }
    }

    k93_gf y, y2, u, v, v3, v7, uv7, x, chk, diff, zero;
    k93_gf_zero(zero);
    k93_gf_unpack(y, ybytes);
    k93_gf_sq(y2, y);

    /* u = y^2 - 1, v = d*y^2 + 1 */
    k93_gf one;
    k93_gf_one(one);
    k93_gf_sub(u, y2, one);
    k93_fe_mul(v, y2, k93_ed_d);
    k93_gf_add(v, v, one);

    /* x = u * v^3 * (u * v^7)^((p-5)/8) */
    k93_gf_sq(v3, v);
    k93_fe_mul(v3, v3, v);      /* v^3 */
    k93_gf_sq(v7, v3);          /* v^6 */
    k93_fe_mul(v7, v7, v);      /* v^7 */
    k93_fe_mul(uv7, u, v7);     /* u * v^7 */
    k93_gf_pow2523(x, uv7);     /* (u * v^7)^((p-5)/8) */
    k93_fe_mul(x, x, u);
    k93_fe_mul(x, x, v3);

    /* Verify v * x^2 == u; if not, try x * sqrt(-1) */
    k93_gf_sq(chk, x);
    k93_fe_mul(chk, chk, v);
    k93_gf_sub(diff, chk, u);
    if (!k93_gf_is_zero(diff)) {
        k93_fe_mul(x, x, k93_ed_sqrtm1);
        k93_gf_sq(chk, x);
        k93_fe_mul(chk, chk, v);
        k93_gf_sub(diff, chk, u);
        if (!k93_gf_is_zero(diff)) {
            return -1;
        }
    }

    /* Reject x == 0 with sign bit == 1 per RFC 8032 Section 5.1.3. */
    if (k93_gf_is_zero(x) && sign == 1u) {
        return -1;
    }

    if (k93_gf_parity(x) != sign) {
        k93_gf_sub(x, zero, x);
    }

    k93_gf_copy(out->x, x);
    k93_gf_copy(out->y, y);
    k93_gf_one(out->z);
    k93_fe_mul(out->t, x, y);
    return 0;
}

static void k93_ed_modL(uint8_t r[32], int64_t x[64]) {
    int64_t carry;
    for (int i = 63; i >= 32; --i) {
        carry = 0;
        int j;
        for (j = i - 32; j < i - 12; ++j) {
            x[j] += carry - 16LL * x[i] * (int64_t)k93_ed_L[j - (i - 32)];
            carry = k93_asr(x[j] + 128LL, 8u);
            x[j] -= carry * 256LL;
        }
        x[j] += carry;
        x[i] = 0;
    }

    for (int pass = 0; pass < 2; pass++) {
        carry = 0;
        int64_t q = k93_asr(x[31], 4u);
        for (int j = 0; j < 32; ++j) {
            x[j] += carry - q * (int64_t)k93_ed_L[j];
            if (j < 31) {
                carry = k93_asr(x[j], 8u);
                x[j] -= carry * 256LL;
            }
        }
    }

    /* Constant-time canonicalization into [0, L). */
    int64_t neg = (int64_t)((uint64_t)x[31] >> 63);
    carry = 0;
    for (int j = 0; j < 32; ++j) {
        x[j] += carry + neg * (int64_t)k93_ed_L[j];
        if (j < 31) {
            carry = k93_asr(x[j], 8u);
            x[j] -= carry * 256LL;
        }
    }

    /* Conditional subtract L if x >= L. */
    int64_t m[32];
    int64_t borrow = 0;
    for (int j = 0; j < 32; ++j) {
        int64_t diff = x[j] - (int64_t)k93_ed_L[j] - borrow;
        borrow = (int64_t)(((uint64_t)diff >> 8) & 1ULL);
        m[j] = (int64_t)((uint64_t)diff & 0xffULL);
    }
    uint64_t use_m = 0ULL - (uint64_t)(1LL - borrow);
    for (int j = 0; j < 32; ++j) {
        uint64_t sel = ((uint64_t)x[j] & ~use_m) | ((uint64_t)m[j] & use_m);
        r[j] = (uint8_t)(sel & 0xffULL);
    }
    k93_secure_zero(m, sizeof(m));
}

static void k93_ed_sc_reduce(uint8_t out[32], const uint8_t in64[64]) {
    int64_t x[64];
    for (int i = 0; i < 64; i++) {
        x[i] = (int64_t)in64[i];
    }
    k93_ed_modL(out, x);
    k93_secure_zero(x, sizeof(x));
}

static void k93_ed_sc_muladd(uint8_t out[32],
                             const uint8_t a[32],
                             const uint8_t b[32],
                             const uint8_t c[32]) {
    int64_t x[64];
    for (int i = 0; i < 32; i++) {
        x[i] = (int64_t)c[i];
    }
    for (int i = 32; i < 64; i++) {
        x[i] = 0;
    }
    for (int i = 0; i < 32; i++) {
        for (int j = 0; j < 32; j++) {
            x[i + j] += (int64_t)a[i] * (int64_t)b[j];
        }
    }
    k93_ed_modL(out, x);
    k93_secure_zero(x, sizeof(x));
}

static int k93_ed_sc_is_canonical(const uint8_t s[32]) {
    for (int i = 31; i >= 0; i--) {
        if (s[i] < k93_ed_L[i]) {
            return 1;
        }
        if (s[i] > k93_ed_L[i]) {
            return 0;
        }
    }
    return 0; /* s == L is non-canonical */
}

int k93_ed25519_public_key(const uint8_t seed[K93_ED25519_SEED_LEN],
                           uint8_t out_public_key[K93_ED25519_PUBKEY_LEN]) {
    if (!seed || !out_public_key) {
        return -1;
    }
    uint8_t az[64];
    k93_sha512(seed, K93_ED25519_SEED_LEN, az);
    az[0]  &= 248u;
    az[31] &= 127u;
    az[31] |= 64u;

    K93EdPoint base, pub;
    k93_ed_point_base(&base);
    k93_ed_scalarmult(&pub, &base, az);
    k93_ed_pack(out_public_key, &pub);

    k93_secure_zero(az, sizeof(az));
    k93_secure_zero(&pub, sizeof(pub));
    return 0;
}

int k93_ed25519_keypair(uint8_t out_public_key[K93_ED25519_PUBKEY_LEN],
                        uint8_t out_seed[K93_ED25519_SEED_LEN]) {
    if (!out_public_key || !out_seed) {
        return -1;
    }
    if (k93_random_bytes(out_seed, K93_ED25519_SEED_LEN) != 0) {
        return -1;
    }
    return k93_ed25519_public_key(out_seed, out_public_key);
}

int k93_ed25519_sign(const uint8_t seed[K93_ED25519_SEED_LEN],
                     const uint8_t *message,
                     size_t message_len,
                     uint8_t out_signature[K93_ED25519_SIG_LEN]) {
    if (!seed || !out_signature) {
        return -1;
    }
    if (message_len > 0 && !message) {
        return -1;
    }

    uint8_t az[64];
    K93SHA512Ctx hctx;
    k93_sha512_ctx_init(&hctx);
    k93_sha512_ctx_update(&hctx, seed, K93_ED25519_SEED_LEN);
    if (k93_sha512_ctx_finish(&hctx, az) != 0) {
        k93_secure_zero(az, sizeof(az));
        k93_secure_zero(out_signature, K93_ED25519_SIG_LEN);
        return -1;
    }
    az[0]  &= 248u;
    az[31] &= 127u;
    az[31] |= 64u;

    K93EdPoint base, pub_pt, r_pt;
    uint8_t pub_key[32];
    k93_ed_point_base(&base);
    k93_ed_scalarmult(&pub_pt, &base, az);
    k93_ed_pack(pub_key, &pub_pt);

    /* r = SHA512(prefix || message) mod L */
    uint8_t r_hash[64];
    uint8_t r_scalar[32];
    k93_sha512_ctx_init(&hctx);
    k93_sha512_ctx_update(&hctx, az + 32u, 32u);
    k93_sha512_ctx_update(&hctx, message, message_len);
    if (k93_sha512_ctx_finish(&hctx, r_hash) != 0) {
        k93_secure_zero(az, sizeof(az));
        k93_secure_zero(r_hash, sizeof(r_hash));
        k93_secure_zero(&pub_pt, sizeof(pub_pt));
        k93_secure_zero(out_signature, K93_ED25519_SIG_LEN);
        return -1;
    }
    k93_ed_sc_reduce(r_scalar, r_hash);

    /* R = [r]B (staged in r_enc so out_signature aliasing message cannot corrupt hash) */
    uint8_t r_enc[32];
    k93_ed_scalarmult(&r_pt, &base, r_scalar);
    k93_ed_pack(r_enc, &r_pt);

    /* k = SHA512(R || A || message) mod L */
    uint8_t k_hash[64];
    uint8_t k_scalar[32];
    k93_sha512_ctx_init(&hctx);
    k93_sha512_ctx_update(&hctx, r_enc, 32u);
    k93_sha512_ctx_update(&hctx, pub_key, 32u);
    k93_sha512_ctx_update(&hctx, message, message_len);
    if (k93_sha512_ctx_finish(&hctx, k_hash) != 0) {
        k93_secure_zero(az, sizeof(az));
        k93_secure_zero(r_hash, sizeof(r_hash));
        k93_secure_zero(r_scalar, sizeof(r_scalar));
        k93_secure_zero(r_enc, sizeof(r_enc));
        k93_secure_zero(k_hash, sizeof(k_hash));
        k93_secure_zero(&pub_pt, sizeof(pub_pt));
        k93_secure_zero(&r_pt, sizeof(r_pt));
        k93_secure_zero(out_signature, K93_ED25519_SIG_LEN);
        return -1;
    }
    k93_ed_sc_reduce(k_scalar, k_hash);

    /* S = (r + k * a) mod L */
    memcpy(out_signature, r_enc, 32u);
    k93_ed_sc_muladd(out_signature + 32u, k_scalar, az, r_scalar);

    k93_secure_zero(az, sizeof(az));
    k93_secure_zero(r_hash, sizeof(r_hash));
    k93_secure_zero(r_scalar, sizeof(r_scalar));
    k93_secure_zero(r_enc, sizeof(r_enc));
    k93_secure_zero(k_hash, sizeof(k_hash));
    k93_secure_zero(k_scalar, sizeof(k_scalar));
    k93_secure_zero(&pub_pt, sizeof(pub_pt));
    k93_secure_zero(&r_pt, sizeof(r_pt));
    return 0;
}

int k93_ed25519_verify(const uint8_t public_key[K93_ED25519_PUBKEY_LEN],
                       const uint8_t *message,
                       size_t message_len,
                       const uint8_t signature[K93_ED25519_SIG_LEN]) {
    if (!public_key || !signature) {
        return -1;
    }
    if (message_len > 0 && !message) {
        return -1;
    }
    if (!k93_ed_sc_is_canonical(signature + 32u)) {
        return -1;
    }

    K93EdPoint a_pt;
    if (k93_ed_unpack(&a_pt, public_key) != 0) {
        return -1;
    }

    /* Negate A: -(x, y, z, t) = (-x, y, z, -t) */
    k93_gf zero;
    k93_gf_zero(zero);
    k93_gf_sub(a_pt.x, zero, a_pt.x);
    k93_gf_sub(a_pt.t, zero, a_pt.t);

    /* k = SHA512(R || A || message) mod L */
    uint8_t k_hash[64];
    uint8_t k_scalar[32];
    K93SHA512Ctx hctx;
    k93_sha512_ctx_init(&hctx);
    k93_sha512_ctx_update(&hctx, signature, 32u);
    k93_sha512_ctx_update(&hctx, public_key, 32u);
    k93_sha512_ctx_update(&hctx, message, message_len);
    if (k93_sha512_ctx_finish(&hctx, k_hash) != 0) {
        k93_secure_zero(k_hash, sizeof(k_hash));
        return -1;
    }
    k93_ed_sc_reduce(k_scalar, k_hash);

    /* R_check = [S]B + [k](-A) */
    K93EdPoint base, sb_pt, ka_pt;
    k93_ed_point_base(&base);
    k93_ed_scalarmult(&sb_pt, &base, signature + 32u);
    k93_ed_scalarmult(&ka_pt, &a_pt, k_scalar);
    k93_ed_point_add(&sb_pt, &ka_pt);

    uint8_t r_check[32];
    k93_ed_pack(r_check, &sb_pt);
    int ok = k93_ct_equal(r_check, signature, 32u);

    k93_secure_zero(k_hash, sizeof(k_hash));
    k93_secure_zero(k_scalar, sizeof(k_scalar));
    k93_secure_zero(r_check, sizeof(r_check));
    return ok ? 0 : -1;
}

/* =========================================================================
 * HOTP (RFC 4226) & TOTP (RFC 6238)
 * ========================================================================= */

int k93_hotp_generate(const uint8_t *secret,
                      size_t secret_len,
                      uint64_t counter,
                      K93TOTPAlgorithm algo,
                      uint8_t digits,
                      uint32_t *out_code) {
    if (!secret || secret_len == 0 || !out_code) {
        return -1;
    }
    if (digits != 6u && digits != 8u) {
        return -1;
    }

    uint8_t msg[8];
    k93_store_be64(msg, counter);

    uint8_t digest[K93_SHA512_DIGEST_LEN];
    size_t dlen = 0;
    if (algo == K93_TOTP_SHA1) {
        k93_hmac_sha1(secret, secret_len, msg, sizeof(msg), digest);
        dlen = K93_SHA1_DIGEST_LEN;
    } else if (algo == K93_TOTP_SHA256) {
        k93_hmac_sha256(secret, secret_len, msg, sizeof(msg), digest);
        dlen = K93_SHA256_DIGEST_LEN;
    } else if (algo == K93_TOTP_SHA512) {
        k93_hmac_sha512(secret, secret_len, msg, sizeof(msg), digest);
        dlen = K93_SHA512_DIGEST_LEN;
    } else {
        return -1;
    }

    size_t offset = (size_t)(digest[dlen - 1u] & 0x0Fu);
    uint32_t bin_code = ((uint32_t)(digest[offset]      & 0x7Fu) << 24) |
                        ((uint32_t)(digest[offset + 1u] & 0xFFu) << 16) |
                        ((uint32_t)(digest[offset + 2u] & 0xFFu) << 8)  |
                        ((uint32_t)(digest[offset + 3u] & 0xFFu));
    uint32_t mod = (digits == 6u) ? 1000000u : 100000000u;
    *out_code = bin_code % mod;
    k93_secure_zero(digest, sizeof(digest));
    return 0;
}

int k93_totp_generate(const uint8_t *secret,
                      size_t secret_len,
                      uint64_t unix_time,
                      uint32_t time_step,
                      K93TOTPAlgorithm algo,
                      uint8_t digits,
                      uint32_t *out_code) {
    if (time_step == 0u) {
        return -1;
    }
    return k93_hotp_generate(secret, secret_len, unix_time / (uint64_t)time_step, algo, digits, out_code);
}

int k93_totp_format(const uint8_t *secret,
                    size_t secret_len,
                    uint64_t unix_time,
                    uint32_t time_step,
                    K93TOTPAlgorithm algo,
                    uint8_t digits,
                    char *out_str,
                    size_t out_cap) {
    if (!out_str || (digits != 6u && digits != 8u) || out_cap < (size_t)digits + 1u) {
        return -1;
    }
    uint32_t code = 0;
    if (k93_totp_generate(secret, secret_len, unix_time, time_step, algo, digits, &code) != 0) {
        return -1;
    }
    out_str[digits] = '\0';
    for (int i = (int)digits - 1; i >= 0; i--) {
        out_str[i] = (char)('0' + (code % 10u));
        code /= 10u;
    }
    return 0;
}

int k93_totp_verify(const uint8_t *secret,
                    size_t secret_len,
                    uint64_t unix_time,
                    uint32_t time_step,
                    uint32_t window,
                    K93TOTPAlgorithm algo,
                    uint8_t digits,
                    uint32_t code) {
    if (!secret || secret_len == 0 || time_step == 0u || window > 60u) {
        return -1;
    }
    if (digits != 6u && digits != 8u) {
        return -1;
    }
    if (algo != K93_TOTP_SHA1 && algo != K93_TOTP_SHA256 && algo != K93_TOTP_SHA512) {
        return -1;
    }
    uint32_t max_code = (digits == 6u) ? 1000000u : 100000000u;
    if (code >= max_code) {
        return 0;
    }

    uint64_t cur = unix_time / (uint64_t)time_step;
    uint64_t lo = (cur > (uint64_t)window) ? (cur - (uint64_t)window) : 0u;
    uint64_t hi = (cur <= UINT64_MAX - (uint64_t)window) ? (cur + (uint64_t)window) : UINT64_MAX;

    uint32_t matched = 0;
    for (uint64_t c = lo; ; c++) {
        uint32_t cand = 0;
        if (k93_hotp_generate(secret, secret_len, c, algo, digits, &cand) != 0) {
            return -1;
        }
        uint32_t diff = cand ^ code;
        uint32_t nz = diff | (0u - diff);
        matched |= ((~nz) >> 31) & 1u;
        if (c == hi) {
            break;
        }
    }
    return (int)matched;
}

/* =========================================================================
 * Encrypted Secret Store Primitives (HKDF-SHA256 + AES-256-GCM Envelope)
 * ========================================================================= */

int k93_secret_derive_key(const uint8_t *master_material,
                          size_t master_len,
                          const uint8_t *salt,
                          size_t salt_len,
                          const char *domain,
                          uint8_t out_key[K93_AES256_KEY_LEN]) {
    if (!master_material || master_len == 0 || !out_key) {
        return -1;
    }
    if (salt_len > 0 && !salt) {
        return -1;
    }

    static const char prefix[] = "K93SecretStore-v1|";
    size_t prefix_len = sizeof(prefix) - 1u;
    const char *dom = (domain && domain[0] != '\0') ? domain : "default";
    size_t dom_len = strlen(dom);
    if (dom_len > SIZE_MAX - prefix_len) {
        return -1;
    }

    size_t info_len = prefix_len + dom_len;
    uint8_t info_stack[256];
    uint8_t *info_buf = (info_len <= sizeof(info_stack)) ? info_stack : (uint8_t *)malloc(info_len);
    if (!info_buf) {
        return -1;
    }
    memcpy(info_buf, prefix, prefix_len);
    memcpy(info_buf + prefix_len, dom, dom_len);

    int rc = k93_hkdf_sha256(salt, salt_len, master_material, master_len, info_buf, info_len, out_key, K93_AES256_KEY_LEN);
    k93_secure_zero(info_buf, info_len);
    if (info_buf != info_stack) {
        free(info_buf);
    }
    return rc;
}

int k93_secret_envelope_seal(const uint8_t key[K93_AES256_KEY_LEN],
                             const uint8_t *aad,
                             size_t aad_len,
                             const uint8_t *plaintext,
                             size_t pt_len,
                             uint8_t *out_buf,
                             size_t out_cap,
                             size_t *out_len) {
    if (out_len) {
        *out_len = 0;
    }
    if (!key || !out_buf) {
        return -1;
    }
    if (aad_len > 0 && !aad) {
        return -1;
    }
    if (pt_len > 0 && !plaintext) {
        return -1;
    }
    if (pt_len > SIZE_MAX - K93_SECRET_ENVELOPE_OVERHEAD ||
        aad_len > SIZE_MAX - K93_SECRET_ENVELOPE_HEADER_LEN) {
        return -1;
    }

    size_t total = pt_len + K93_SECRET_ENVELOPE_OVERHEAD;
    if (out_cap < total) {
        return -1;
    }

    out_buf[0] = 'K';
    out_buf[1] = '9';
    out_buf[2] = '3';
    out_buf[3] = 'S';
    out_buf[4] = 1u; /* envelope format version 1 */
    out_buf[5] = 1u; /* cipher algorithm 1 = AES-256-GCM */
    out_buf[6] = 0u;
    out_buf[7] = 0u;
    if (k93_random_bytes(out_buf + 8u, K93_SECRET_ENVELOPE_NONCE_LEN) != 0) {
        k93_secure_zero(out_buf, total);
        return -1;
    }

    size_t eff_aad_len = K93_SECRET_ENVELOPE_HEADER_LEN + aad_len;
    uint8_t aad_stack[256];
    uint8_t *eff_aad = (eff_aad_len <= sizeof(aad_stack)) ? aad_stack : (uint8_t *)malloc(eff_aad_len);
    if (!eff_aad) {
        k93_secure_zero(out_buf, total);
        return -1;
    }
    memcpy(eff_aad, out_buf, K93_SECRET_ENVELOPE_HEADER_LEN);
    if (aad_len > 0) {
        memcpy(eff_aad + K93_SECRET_ENVELOPE_HEADER_LEN, aad, aad_len);
    }

    uint8_t *ct_ptr = (pt_len > 0) ? (out_buf + K93_SECRET_ENVELOPE_HEADER_LEN) : NULL;
    uint8_t *tag_ptr = out_buf + K93_SECRET_ENVELOPE_HEADER_LEN + pt_len;

    int rc = k93_aes256_gcm_encrypt(key,
                                    out_buf + 8u,
                                    K93_SECRET_ENVELOPE_NONCE_LEN,
                                    eff_aad,
                                    eff_aad_len,
                                    plaintext,
                                    pt_len,
                                    ct_ptr,
                                    tag_ptr);
    k93_secure_zero(eff_aad, eff_aad_len);
    if (eff_aad != aad_stack) {
        free(eff_aad);
    }
    if (rc != 0) {
        k93_secure_zero(out_buf, total);
        return -1;
    }
    if (out_len) {
        *out_len = total;
    }
    return 0;
}

int k93_secret_envelope_open(const uint8_t key[K93_AES256_KEY_LEN],
                             const uint8_t *aad,
                             size_t aad_len,
                             const uint8_t *envelope,
                             size_t envelope_len,
                             uint8_t *out_buf,
                             size_t out_cap,
                             size_t *out_len) {
    if (out_len) {
        *out_len = 0;
    }
    if (!key || !envelope || (aad_len > 0 && !aad) ||
        envelope_len < K93_SECRET_ENVELOPE_OVERHEAD ||
        aad_len > SIZE_MAX - K93_SECRET_ENVELOPE_HEADER_LEN) {
        if (out_buf && out_cap > 0u) {
            k93_secure_zero(out_buf, out_cap);
        }
        return -1;
    }

    if (envelope[0] != 'K' || envelope[1] != '9' || envelope[2] != '3' || envelope[3] != 'S' ||
        envelope[4] != 1u  || envelope[5] != 1u  || envelope[6] != 0u  || envelope[7] != 0u) {
        if (out_buf && out_cap > 0u) {
            k93_secure_zero(out_buf, out_cap);
        }
        return -1;
    }

    size_t pt_len = envelope_len - K93_SECRET_ENVELOPE_OVERHEAD;
    if (pt_len > out_cap || (pt_len > 0 && !out_buf)) {
        if (out_buf && out_cap > 0u) {
            k93_secure_zero(out_buf, out_cap);
        }
        return -1;
    }

    size_t eff_aad_len = K93_SECRET_ENVELOPE_HEADER_LEN + aad_len;
    uint8_t aad_stack[256];
    uint8_t *eff_aad = (eff_aad_len <= sizeof(aad_stack)) ? aad_stack : (uint8_t *)malloc(eff_aad_len);
    if (!eff_aad) {
        if (out_buf && out_cap > 0u) {
            k93_secure_zero(out_buf, out_cap);
        }
        return -1;
    }
    memcpy(eff_aad, envelope, K93_SECRET_ENVELOPE_HEADER_LEN);
    if (aad_len > 0) {
        memcpy(eff_aad + K93_SECRET_ENVELOPE_HEADER_LEN, aad, aad_len);
    }

    const uint8_t *ct_ptr = (pt_len > 0) ? (envelope + K93_SECRET_ENVELOPE_HEADER_LEN) : NULL;
    const uint8_t *tag_ptr = envelope + K93_SECRET_ENVELOPE_HEADER_LEN + pt_len;

    int rc = k93_aes256_gcm_decrypt(key,
                                    envelope + 8u,
                                    K93_SECRET_ENVELOPE_NONCE_LEN,
                                    eff_aad,
                                    eff_aad_len,
                                    ct_ptr,
                                    pt_len,
                                    tag_ptr,
                                    out_buf);
    k93_secure_zero(eff_aad, eff_aad_len);
    if (eff_aad != aad_stack) {
        free(eff_aad);
    }
    if (rc != 0) {
        if (pt_len > 0 && out_buf) {
            k93_secure_zero(out_buf, pt_len);
        }
        return -1;
    }
    if (out_len) {
        *out_len = pt_len;
    }
    return 0;
}
