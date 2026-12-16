#ifndef K93_CRYPTO_H
#define K93_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K93_SHA256_DIGEST_LEN      32u
#define K93_SHA1_DIGEST_LEN        20u
#define K93_MD5_DIGEST_LEN         16u
#define K93_AES256_KEY_LEN         32u
#define K93_AES_BLOCK_LEN          16u
#define K93_AES_IGE_IV_LEN         32u
#define K93_AES_GCM_TAG_LEN        16u
#define K93_KEENETIC_HASH_HEX_LEN  64u

/* Cryptographic hashes & MAC (Mbed TLS 3.6.8 when HAVE_MBEDTLS=1, pure-C99 fallback otherwise). */
void k93_sha256(const void *data, size_t len, uint8_t out[K93_SHA256_DIGEST_LEN]);
void k93_sha1(const void *data, size_t len, uint8_t out[K93_SHA1_DIGEST_LEN]);
void k93_md5(const void *data, size_t len, uint8_t out[K93_MD5_DIGEST_LEN]);
void k93_hmac_sha256(const void *key,
                     size_t key_len,
                     const void *data,
                     size_t data_len,
                     uint8_t out[K93_SHA256_DIGEST_LEN]);

/* Constant-time byte comparison. Returns 0 if identical, non-zero otherwise. */
int  k93_ct_memcmp(const void *a, const void *b, size_t len);

/* Lowercase hex encoding & case-insensitive decoding. Returns 0 on success, -1 on error. */
int  k93_hex_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);
int  k93_hex_decode(const char *hex,
                    size_t hex_len,
                    uint8_t *out,
                    size_t out_cap,
                    size_t *out_len);

/* Standard RFC 4648 Base64 (padded). Returns 0 on success, -1 on error. */
int  k93_base64_encode(const uint8_t *in,
                       size_t in_len,
                       char *out,
                       size_t out_cap,
                       size_t *out_len);
int  k93_base64_decode(const char *b64,
                       size_t b64_len,
                       uint8_t *out,
                       size_t out_cap,
                       size_t *out_len);

/* RFC 4648 Base64URL (unpadded on encode; accepts padded or unpadded on decode). */
int  k93_base64url_encode(const uint8_t *in,
                          size_t in_len,
                          char *out,
                          size_t out_cap,
                          size_t *out_len);
int  k93_base64url_decode(const char *b64u,
                          size_t b64u_len,
                          uint8_t *out,
                          size_t out_cap,
                          size_t *out_len);

/*
 * KeeneticOS <= 5.1.8 challenge auth hash:
 *   SHA256(challenge + lower_hex(MD5(login + ":" + realm + ":" + password)))
 * Writes 64 lowercase hex characters + NUL terminator into `out_hex[65]`.
 * Returns 0 on success, -1 on invalid arguments.
 */
int  k93_keenetic_challenge_hash(const char *login,
                                 const char *realm,
                                 const char *password,
                                 const char *challenge,
                                 char out_hex[K93_KEENETIC_HASH_HEX_LEN + 1]);

/*
 * MTProto 2.0 AES-256-IGE (Infinite Garble Extension).
 * `len` must be a multiple of 16 bytes. Supports in-place operation (in == out).
 * Returns 0 on success, -1 on invalid arguments.
 */
int  k93_aes256_ige_encrypt(const uint8_t key[K93_AES256_KEY_LEN],
                            const uint8_t iv[K93_AES_IGE_IV_LEN],
                            const uint8_t *in,
                            uint8_t *out,
                            size_t len);
int  k93_aes256_ige_decrypt(const uint8_t key[K93_AES256_KEY_LEN],
                            const uint8_t iv[K93_AES_IGE_IV_LEN],
                            const uint8_t *in,
                            uint8_t *out,
                            size_t len);

/*
 * Authenticated AES-256-GCM encryption and decryption (128-bit authentication tag).
 * Decrypt verifies tag in constant time and zeroes `plaintext` on authentication failure.
 * Returns 0 on success, -1 on error or authentication failure.
 */
int  k93_aes256_gcm_encrypt(const uint8_t key[K93_AES256_KEY_LEN],
                            const uint8_t *iv,
                            size_t iv_len,
                            const uint8_t *aad,
                            size_t aad_len,
                            const uint8_t *plaintext,
                            size_t pt_len,
                            uint8_t *ciphertext,
                            uint8_t tag[K93_AES_GCM_TAG_LEN]);
int  k93_aes256_gcm_decrypt(const uint8_t key[K93_AES256_KEY_LEN],
                            const uint8_t *iv,
                            size_t iv_len,
                            const uint8_t *aad,
                            size_t aad_len,
                            const uint8_t *ciphertext,
                            size_t ct_len,
                            const uint8_t tag[K93_AES_GCM_TAG_LEN],
                            uint8_t *plaintext);

/*
 * Cryptographically secure random bytes.
 * Uses Mbed TLS CTR_DRBG seeded with /dev/urandom when HAVE_MBEDTLS=1,
 * and /dev/urandom directly otherwise. Returns 0 on success, -1 on failure.
 */
int  k93_random_bytes(uint8_t *out, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* K93_CRYPTO_H */
