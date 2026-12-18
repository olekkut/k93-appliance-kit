#ifndef K93_CRYPTO_H
#define K93_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K93_SHA256_DIGEST_LEN          32u
#define K93_SHA512_DIGEST_LEN          64u
#define K93_SHA1_DIGEST_LEN            20u
#define K93_MD5_DIGEST_LEN             16u
#define K93_AES256_KEY_LEN             32u
#define K93_AES_BLOCK_LEN              16u
#define K93_AES_IGE_IV_LEN             32u
#define K93_AES_GCM_TAG_LEN            16u
#define K93_KEENETIC_HASH_HEX_LEN      64u

#define K93_HKDF_SHA256_MAX_LEN        (255u * K93_SHA256_DIGEST_LEN)
#define K93_CHACHA20_KEY_LEN           32u
#define K93_CHACHA20_NONCE_LEN         12u
#define K93_POLY1305_TAG_LEN           16u
#define K93_X25519_KEY_LEN             32u
#define K93_ED25519_SEED_LEN           32u
#define K93_ED25519_PUBKEY_LEN         32u
#define K93_ED25519_SIG_LEN            64u

#define K93_SECRET_ENVELOPE_MAGIC_LEN  4u
#define K93_SECRET_ENVELOPE_NONCE_LEN  12u
#define K93_SECRET_ENVELOPE_TAG_LEN    K93_AES_GCM_TAG_LEN
#define K93_SECRET_ENVELOPE_HEADER_LEN 20u
#define K93_SECRET_ENVELOPE_OVERHEAD   (K93_SECRET_ENVELOPE_HEADER_LEN + K93_SECRET_ENVELOPE_TAG_LEN)

typedef enum K93TOTPAlgorithm {
    K93_TOTP_SHA1   = 0,
    K93_TOTP_SHA256 = 1,
    K93_TOTP_SHA512 = 2
} K93TOTPAlgorithm;

/* Cryptographic hashes & MAC (Mbed TLS 3.6.8 when HAVE_MBEDTLS=1, pure-C99 fallback otherwise). */
void k93_sha256(const void *data, size_t len, uint8_t out[K93_SHA256_DIGEST_LEN]);
void k93_sha512(const void *data, size_t len, uint8_t out[K93_SHA512_DIGEST_LEN]);
void k93_sha1(const void *data, size_t len, uint8_t out[K93_SHA1_DIGEST_LEN]);
void k93_md5(const void *data, size_t len, uint8_t out[K93_MD5_DIGEST_LEN]);

void k93_hmac_sha256(const void *key,
                     size_t key_len,
                     const void *data,
                     size_t data_len,
                     uint8_t out[K93_SHA256_DIGEST_LEN]);
void k93_hmac_sha1(const void *key,
                   size_t key_len,
                   const void *data,
                   size_t data_len,
                   uint8_t out[K93_SHA1_DIGEST_LEN]);
void k93_hmac_sha512(const void *key,
                     size_t key_len,
                     const void *data,
                     size_t data_len,
                     uint8_t out[K93_SHA512_DIGEST_LEN]);

/*
 * Secure memory zeroization that cannot be optimized away by the compiler.
 * Uses mbedtls_platform_zeroize() when HAVE_MBEDTLS=1, volatile wipe otherwise.
 */
void k93_secure_zero(void *ptr, size_t len);

/* Constant-time byte comparison. Returns 0 if identical, non-zero otherwise. */
int  k93_ct_memcmp(const void *a, const void *b, size_t len);

/* Constant-time equality check. Returns 1 if identical, 0 otherwise. */
int  k93_ct_equal(const void *a, const void *b, size_t len);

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
 * PBKDF2-HMAC-SHA256 (RFC 2898 / RFC 6070).
 * `iterations` must be >= 1, `out_len` must be >= 1.
 * Returns 0 on success, -1 on invalid arguments or error.
 */
int  k93_pbkdf2_hmac_sha256(const void *password,
                            size_t password_len,
                            const uint8_t *salt,
                            size_t salt_len,
                            uint32_t iterations,
                            uint8_t *out_key,
                            size_t out_len);

/*
 * HKDF-SHA256 (RFC 5869): extract, expand, and one-shot.
 * - Extract: if `salt == NULL` or `salt_len == 0`, uses 32 zero bytes per RFC 5869.
 * - Expand:  `prk_len` must be >= 32 and `okm_len` <= K93_HKDF_SHA256_MAX_LEN (8160).
 * Returns 0 on success, -1 on invalid arguments or error.
 */
int  k93_hkdf_sha256_extract(const uint8_t *salt,
                             size_t salt_len,
                             const uint8_t *ikm,
                             size_t ikm_len,
                             uint8_t out_prk[K93_SHA256_DIGEST_LEN]);
int  k93_hkdf_sha256_expand(const uint8_t *prk,
                            size_t prk_len,
                            const uint8_t *info,
                            size_t info_len,
                            uint8_t *out_okm,
                            size_t okm_len);
int  k93_hkdf_sha256(const uint8_t *salt,
                     size_t salt_len,
                     const uint8_t *ikm,
                     size_t ikm_len,
                     const uint8_t *info,
                     size_t info_len,
                     uint8_t *out_okm,
                     size_t okm_len);

/*
 * ChaCha20-Poly1305 AEAD (RFC 8439, 256-bit key, 96-bit nonce, 128-bit tag).
 * Supports in-place operation (plaintext == ciphertext).
 * Decrypt verifies tag in constant time and zeroes `plaintext` on authentication failure.
 * Returns 0 on success, -1 on error or authentication failure.
 */
int  k93_chacha20_poly1305_encrypt(const uint8_t key[K93_CHACHA20_KEY_LEN],
                                   const uint8_t nonce[K93_CHACHA20_NONCE_LEN],
                                   const uint8_t *aad,
                                   size_t aad_len,
                                   const uint8_t *plaintext,
                                   size_t pt_len,
                                   uint8_t *ciphertext,
                                   uint8_t tag[K93_POLY1305_TAG_LEN]);
int  k93_chacha20_poly1305_decrypt(const uint8_t key[K93_CHACHA20_KEY_LEN],
                                   const uint8_t nonce[K93_CHACHA20_NONCE_LEN],
                                   const uint8_t *aad,
                                   size_t aad_len,
                                   const uint8_t *ciphertext,
                                   size_t ct_len,
                                   const uint8_t tag[K93_POLY1305_TAG_LEN],
                                   uint8_t *plaintext);

/*
 * X25519 Elliptic Curve Diffie-Hellman (RFC 7748).
 * - k93_x25519_public_key: computes X25519(secret_key, basepoint=9).
 * - k93_x25519_keypair: generates random secret_key via k93_random_bytes and derives public_key.
 * - k93_x25519_shared_secret: computes X25519(secret_key, peer_public_key) and rejects
 *   all-zero low-order outputs in constant time per RFC 7748 Section 6.1.
 * Returns 0 on success, -1 on error or low-order public key.
 */
int  k93_x25519_public_key(const uint8_t secret_key[K93_X25519_KEY_LEN],
                           uint8_t out_public_key[K93_X25519_KEY_LEN]);
int  k93_x25519_keypair(uint8_t out_public_key[K93_X25519_KEY_LEN],
                        uint8_t out_secret_key[K93_X25519_KEY_LEN]);
int  k93_x25519_shared_secret(const uint8_t secret_key[K93_X25519_KEY_LEN],
                              const uint8_t peer_public_key[K93_X25519_KEY_LEN],
                              uint8_t out_shared[K93_X25519_KEY_LEN]);

/*
 * Ed25519 PureEdDSA Signatures (RFC 8032).
 * - k93_ed25519_public_key: derives 32-byte public key from 32-byte private seed.
 * - k93_ed25519_keypair: generates random 32-byte seed and derives 32-byte public key.
 * - k93_ed25519_sign: deterministic RFC 8032 signature (64 bytes).
 * - k93_ed25519_verify: strict verification rejecting non-canonical S >= L and invalid points.
 *   Returns 0 on valid signature, -1 on invalid signature or error.
 */
int  k93_ed25519_public_key(const uint8_t seed[K93_ED25519_SEED_LEN],
                            uint8_t out_public_key[K93_ED25519_PUBKEY_LEN]);
int  k93_ed25519_keypair(uint8_t out_public_key[K93_ED25519_PUBKEY_LEN],
                         uint8_t out_seed[K93_ED25519_SEED_LEN]);
int  k93_ed25519_sign(const uint8_t seed[K93_ED25519_SEED_LEN],
                      const uint8_t *message,
                      size_t message_len,
                      uint8_t out_signature[K93_ED25519_SIG_LEN]);
int  k93_ed25519_verify(const uint8_t public_key[K93_ED25519_PUBKEY_LEN],
                        const uint8_t *message,
                        size_t message_len,
                        const uint8_t signature[K93_ED25519_SIG_LEN]);

/*
 * HOTP (RFC 4226) and TOTP (RFC 6238).
 * Supports SHA-1, SHA-256, and SHA-512, 6 or 8 digits, and configurable time_step & +/- window.
 * - generate / format return 0 on success, -1 on invalid arguments.
 * - verify returns 1 if matching code found within [T - window, T + window], 0 if no match, -1 on error.
 */
int  k93_hotp_generate(const uint8_t *secret,
                       size_t secret_len,
                       uint64_t counter,
                       K93TOTPAlgorithm algo,
                       uint8_t digits,
                       uint32_t *out_code);
int  k93_totp_generate(const uint8_t *secret,
                       size_t secret_len,
                       uint64_t unix_time,
                       uint32_t time_step,
                       K93TOTPAlgorithm algo,
                       uint8_t digits,
                       uint32_t *out_code);
int  k93_totp_format(const uint8_t *secret,
                     size_t secret_len,
                     uint64_t unix_time,
                     uint32_t time_step,
                     K93TOTPAlgorithm algo,
                     uint8_t digits,
                     char *out_str,
                     size_t out_cap);
int  k93_totp_verify(const uint8_t *secret,
                     size_t secret_len,
                     uint64_t unix_time,
                     uint32_t time_step,
                     uint32_t window,
                     K93TOTPAlgorithm algo,
                     uint8_t digits,
                     uint32_t code);

/*
 * Encrypted Secret Store Cryptographic Primitives (AES-256-GCM + HKDF-SHA256).
 * Envelope layout (pt_len + 36 bytes):
 *   [4B magic "K93S"][1B ver=1][1B alg=1][2B flags=0][12B random nonce][ciphertext][16B GCM tag]
 * Authenticates the 20-byte header plus optional `aad`. Zeroes `out_buf` on open failure.
 * Returns 0 on success, -1 on error or authentication failure.
 */
int  k93_secret_derive_key(const uint8_t *master_material,
                           size_t master_len,
                           const uint8_t *salt,
                           size_t salt_len,
                           const char *domain,
                           uint8_t out_key[K93_AES256_KEY_LEN]);
int  k93_secret_envelope_seal(const uint8_t key[K93_AES256_KEY_LEN],
                              const uint8_t *aad,
                              size_t aad_len,
                              const uint8_t *plaintext,
                              size_t pt_len,
                              uint8_t *out_buf,
                              size_t out_cap,
                              size_t *out_len);
int  k93_secret_envelope_open(const uint8_t key[K93_AES256_KEY_LEN],
                              const uint8_t *aad,
                              size_t aad_len,
                              const uint8_t *envelope,
                              size_t envelope_len,
                              uint8_t *out_buf,
                              size_t out_cap,
                              size_t *out_len);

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
