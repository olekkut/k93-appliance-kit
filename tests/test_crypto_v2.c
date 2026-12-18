#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/K93Crypto.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

static void check_hex(const uint8_t *bytes, size_t len, const char *expected_hex, const char *label) {
    char hex[512] = {0};
    if (len * 2u + 1u > sizeof(hex)) {
        g_fail++;
        fprintf(stderr, "FAIL: hex buffer too small for %s\n", label);
        return;
    }
    int rc = k93_hex_encode(bytes, len, hex, sizeof(hex));
    CHECK(rc == 0 && strcmp(hex, expected_hex) == 0, label);
    if (rc != 0 || strcmp(hex, expected_hex) != 0) {
        fprintf(stderr, "  got=%s\n  exp=%s\n", hex, expected_hex);
    }
}

static size_t must_hex_decode(const char *hex, uint8_t *out, size_t cap) {
    size_t len = 0;
    int rc = k93_hex_decode(hex, strlen(hex), out, cap, &len);
    CHECK(rc == 0, "test vector hex decode");
    return len;
}

static void test_zero_ct_and_sha512_hmac(void) {
    /* k93_secure_zero */
    uint8_t secret[32];
    memset(secret, 0xA5, sizeof(secret));
    k93_secure_zero(secret, sizeof(secret));
    int all_zero = 1;
    for (size_t i = 0; i < sizeof(secret); i++) {
        if (secret[i] != 0) all_zero = 0;
    }
    CHECK(all_zero == 1, "k93_secure_zero wipes buffer");
    k93_secure_zero(NULL, 16);
    k93_secure_zero(secret, 0);

    /* k93_ct_equal */
    const uint8_t a[8] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80 };
    uint8_t b[8] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80 };
    CHECK(k93_ct_equal(a, b, 8) == 1, "k93_ct_equal identical");
    CHECK(k93_ct_equal(a, b, 0) == 1, "k93_ct_equal len 0");
    CHECK(k93_ct_equal(NULL, b, 4) == 0, "k93_ct_equal NULL a");
    CHECK(k93_ct_equal(a, NULL, 4) == 0, "k93_ct_equal NULL b");
    b[0] ^= 0x01;
    CHECK(k93_ct_equal(a, b, 8) == 0, "k93_ct_equal first byte diff");
    b[0] ^= 0x01;
    b[7] ^= 0x80;
    CHECK(k93_ct_equal(a, b, 8) == 0, "k93_ct_equal last byte diff");

    /* SHA-512 FIPS 180-4 vectors */
    uint8_t d64[64];
    k93_sha512("", 0, d64);
    check_hex(d64, 64,
              "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
              "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e",
              "SHA-512 empty");
    k93_sha512("abc", 3, d64);
    check_hex(d64, 64,
              "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
              "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
              "SHA-512 abc");
    const char *m2 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
                     "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    k93_sha512(m2, strlen(m2), d64);
    check_hex(d64, 64,
              "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
              "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909",
              "SHA-512 2-block");

    /* HMAC-SHA1 RFC 2202 TC1, TC2, TC6 */
    uint8_t d20[20];
    uint8_t k20[20];
    memset(k20, 0x0B, sizeof(k20));
    k93_hmac_sha1(k20, sizeof(k20), "Hi There", 8, d20);
    check_hex(d20, 20, "b617318655057264e28bc0b6fb378c8ef146be00", "HMAC-SHA1 RFC2202 TC1");

    k93_hmac_sha1("Jefe", 4, "what do ya want for nothing?", 28, d20);
    check_hex(d20, 20, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79", "HMAC-SHA1 RFC2202 TC2");

    uint8_t k80[80];
    memset(k80, 0xAA, sizeof(k80));
    const char *d6_s1 = "Test Using Larger Than Block-Size Key - Hash Key First";
    k93_hmac_sha1(k80, sizeof(k80), d6_s1, strlen(d6_s1), d20);
    check_hex(d20, 20, "aa4ae5e15272d00e95705637ce8a3b55ed402112", "HMAC-SHA1 RFC2202 TC6");

    /* HMAC-SHA512 RFC 4231 TC1, TC2, TC6 */
    k93_hmac_sha512(k20, sizeof(k20), "Hi There", 8, d64);
    check_hex(d64, 64,
              "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cde"
              "daa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854",
              "HMAC-SHA512 RFC4231 TC1");

    uint8_t k131[131];
    memset(k131, 0xAA, sizeof(k131));
    k93_hmac_sha512(k131, sizeof(k131), d6_s1, strlen(d6_s1), d64);
    check_hex(d64, 64,
              "80b24263c7c1a3ebb71493c1dd7be8b49b46d1f41b4aeec1121b013783f8f352"
              "6b56d037e05f2598bd0fd2215d6a1e5295e64f73f63f0aec8b915a985d786598",
              "HMAC-SHA512 RFC4231 TC6");
}

static void test_pbkdf2_hmac_sha256(void) {
    uint8_t dk[64];

    /* Standard PBKDF2-HMAC-SHA256 KAT vectors (RFC 6070 adapted to SHA-256 / RFC 7914) */
    CHECK(k93_pbkdf2_hmac_sha256("password", 8, (const uint8_t *)"salt", 4, 1, dk, 32) == 0, "PBKDF2 c=1 call");
    check_hex(dk, 32, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b", "PBKDF2-SHA256 c=1");

    CHECK(k93_pbkdf2_hmac_sha256("password", 8, (const uint8_t *)"salt", 4, 2, dk, 32) == 0, "PBKDF2 c=2 call");
    check_hex(dk, 32, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43", "PBKDF2-SHA256 c=2");

    CHECK(k93_pbkdf2_hmac_sha256("password", 8, (const uint8_t *)"salt", 4, 4096, dk, 32) == 0, "PBKDF2 c=4096 call");
    check_hex(dk, 32, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a", "PBKDF2-SHA256 c=4096");

    const char *pw4 = "passwordPASSWORDpassword";
    const uint8_t *s4 = (const uint8_t *)"saltSALTsaltSALTsaltSALTsaltSALTsalt";
    CHECK(k93_pbkdf2_hmac_sha256(pw4, 24, s4, 36, 4096, dk, 40) == 0, "PBKDF2 multi-block call");
    check_hex(dk, 40,
              "348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1c635518c7dac47e9",
              "PBKDF2-SHA256 multi-block dkLen=40");

    const uint8_t pw5[9] = { 'p','a','s','s',0,'w','o','r','d' };
    const uint8_t s5[5]  = { 's','a',0,'l','t' };
    CHECK(k93_pbkdf2_hmac_sha256(pw5, sizeof(pw5), s5, sizeof(s5), 4096, dk, 16) == 0, "PBKDF2 embedded NUL call");
    check_hex(dk, 16, "89b69d0516f829893c696226650a8687", "PBKDF2-SHA256 embedded NUL");

    /* Invalid args */
    CHECK(k93_pbkdf2_hmac_sha256("pw", 2, (const uint8_t *)"s", 1, 0, dk, 32) != 0, "PBKDF2 rejects iter=0");
    CHECK(k93_pbkdf2_hmac_sha256("pw", 2, (const uint8_t *)"s", 1, 1, dk, 0) != 0, "PBKDF2 rejects out_len=0");
    CHECK(k93_pbkdf2_hmac_sha256("pw", 2, (const uint8_t *)"s", 1, 1, NULL, 32) != 0, "PBKDF2 rejects NULL out");
    CHECK(k93_pbkdf2_hmac_sha256(NULL, 2, (const uint8_t *)"s", 1, 1, dk, 32) != 0, "PBKDF2 rejects NULL pw with len>0");
}

static void test_hkdf_sha256(void) {
    uint8_t prk[32];
    uint8_t okm[128];
    uint8_t okm_oneshot[128];

    /* RFC 5869 Appendix A.1 - Test Case 1 */
    uint8_t ikm1[22];
    memset(ikm1, 0x0b, sizeof(ikm1));
    const uint8_t salt1[13] = { 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c };
    const uint8_t info1[10] = { 0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9 };

    CHECK(k93_hkdf_sha256_extract(salt1, sizeof(salt1), ikm1, sizeof(ikm1), prk) == 0, "HKDF TC1 extract");
    check_hex(prk, 32, "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5", "HKDF RFC5869 TC1 PRK");
    CHECK(k93_hkdf_sha256_expand(prk, sizeof(prk), info1, sizeof(info1), okm, 42) == 0, "HKDF TC1 expand");
    check_hex(okm, 42,
              "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
              "HKDF RFC5869 TC1 OKM");
    CHECK(k93_hkdf_sha256(salt1, sizeof(salt1), ikm1, sizeof(ikm1), info1, sizeof(info1), okm_oneshot, 42) == 0,
          "HKDF TC1 one-shot");
    CHECK(memcmp(okm, okm_oneshot, 42) == 0, "HKDF TC1 one-shot matches extract+expand");

    /* RFC 5869 Appendix A.2 - Test Case 2 (longer inputs/outputs) */
    uint8_t ikm2[80], salt2[80], info2[80];
    for (size_t i = 0; i < 80; i++) {
        ikm2[i]  = (uint8_t)i;
        salt2[i] = (uint8_t)(0x60u + i);
        info2[i] = (uint8_t)(0xb0u + i);
    }
    CHECK(k93_hkdf_sha256_extract(salt2, sizeof(salt2), ikm2, sizeof(ikm2), prk) == 0, "HKDF TC2 extract");
    check_hex(prk, 32, "06a6b88c5853361a06104c9ceb35b45cef760014904671014a193f40c15fc244", "HKDF RFC5869 TC2 PRK");
    CHECK(k93_hkdf_sha256_expand(prk, sizeof(prk), info2, sizeof(info2), okm, 82) == 0, "HKDF TC2 expand");
    check_hex(okm, 82,
              "b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c"
              "59045a99cac7827271cb41c65e590e09da3275600c2f09b8367793a9aca3db71"
              "cc30c58179ec3e87c14c01d5c1f3434f1d87",
              "HKDF RFC5869 TC2 OKM");

    /* RFC 5869 Appendix A.3 - Test Case 3 (zero-length salt & info) */
    CHECK(k93_hkdf_sha256_extract(NULL, 0, ikm1, sizeof(ikm1), prk) == 0, "HKDF TC3 extract NULL salt");
    check_hex(prk, 32, "19ef24a32c717b167f33a91d6f648bdf96596776afdb6377ac434c1c293ccb04", "HKDF RFC5869 TC3 PRK");
    CHECK(k93_hkdf_sha256_expand(prk, sizeof(prk), NULL, 0, okm, 42) == 0, "HKDF TC3 expand NULL info");
    check_hex(okm, 42,
              "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8",
              "HKDF RFC5869 TC3 OKM");

    /* Empty non-NULL salt must behave identically to NULL salt */
    uint8_t prk3b[32];
    const uint8_t empty_salt[1] = { 0 };
    CHECK(k93_hkdf_sha256_extract(empty_salt, 0, ikm1, sizeof(ikm1), prk3b) == 0, "HKDF TC3 empty salt");
    CHECK(memcmp(prk, prk3b, 32) == 0, "HKDF empty salt matches NULL salt");

    /* Bounds & error checks */
    CHECK(k93_hkdf_sha256_expand(prk, 31, NULL, 0, okm, 32) != 0, "HKDF rejects short PRK");
    CHECK(k93_hkdf_sha256_expand(prk, 32, NULL, 0, okm, K93_HKDF_SHA256_MAX_LEN + 1u) != 0, "HKDF rejects OKM > 255*32");
    CHECK(k93_hkdf_sha256_expand(prk, 32, NULL, 0, NULL, 0) == 0, "HKDF allows okm_len == 0");
}

static void test_chacha20_poly1305(void) {
    /* RFC 8439 Section 2.8.2 AEAD test vector */
    uint8_t key[32], nonce[12], aad[12], exp_ct[114], exp_tag[16];
    must_hex_decode("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key, sizeof(key));
    must_hex_decode("070000004041424344454647", nonce, sizeof(nonce));
    must_hex_decode("50515253c0c1c2c3c4c5c6c7", aad, sizeof(aad));
    must_hex_decode("d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
                    "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
                    "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
                    "3ff4def08e4b7a9de576d26586cec64b6116",
                    exp_ct, sizeof(exp_ct));
    must_hex_decode("1ae10b594f09e26a7e902ecbd0600691", exp_tag, sizeof(exp_tag));

    const char *pt_str = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    size_t pt_len = strlen(pt_str);
    CHECK(pt_len == 114u, "RFC 8439 plaintext length is 114");

    uint8_t ct[114], dec[114], tag[16];
    CHECK(k93_chacha20_poly1305_encrypt(key, nonce, aad, sizeof(aad),
                                        (const uint8_t *)pt_str, pt_len, ct, tag) == 0,
          "ChaCha20-Poly1305 RFC 8439 encrypt");
    CHECK(memcmp(ct, exp_ct, pt_len) == 0, "ChaCha20-Poly1305 RFC 8439 ciphertext exact");
    CHECK(memcmp(tag, exp_tag, sizeof(tag)) == 0, "ChaCha20-Poly1305 RFC 8439 tag exact");

    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad),
                                        ct, pt_len, tag, dec) == 0,
          "ChaCha20-Poly1305 RFC 8439 decrypt");
    CHECK(memcmp(dec, pt_str, pt_len) == 0, "ChaCha20-Poly1305 RFC 8439 roundtrip");

    /* In-place encrypt & decrypt */
    uint8_t inplace[114];
    memcpy(inplace, pt_str, pt_len);
    CHECK(k93_chacha20_poly1305_encrypt(key, nonce, aad, sizeof(aad), inplace, pt_len, inplace, tag) == 0,
          "ChaCha20-Poly1305 in-place encrypt");
    CHECK(memcmp(inplace, exp_ct, pt_len) == 0 && memcmp(tag, exp_tag, 16) == 0, "ChaCha20-Poly1305 in-place ct+tag");
    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), inplace, pt_len, tag, inplace) == 0,
          "ChaCha20-Poly1305 in-place decrypt");
    CHECK(memcmp(inplace, pt_str, pt_len) == 0, "ChaCha20-Poly1305 in-place roundtrip");

    /* Tamper ciphertext -> must fail and zero output */
    ct[17] ^= 0x01;
    memset(dec, 0xCC, sizeof(dec));
    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ct, pt_len, tag, dec) != 0,
          "ChaCha20-Poly1305 detects ct tamper");
    int zeroed = 1;
    for (size_t i = 0; i < pt_len; i++) {
        if (dec[i] != 0) zeroed = 0;
    }
    CHECK(zeroed == 1, "ChaCha20-Poly1305 zeroes output on ct tamper");
    ct[17] ^= 0x01;

    /* Tamper tag */
    tag[15] ^= 0x80;
    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ct, pt_len, tag, dec) != 0,
          "ChaCha20-Poly1305 detects tag tamper");
    tag[15] ^= 0x80;

    /* Tamper AAD */
    aad[0] ^= 0x01;
    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ct, pt_len, tag, dec) != 0,
          "ChaCha20-Poly1305 detects AAD tamper");
    aad[0] ^= 0x01;

    /* Tamper nonce */
    nonce[11] ^= 0x01;
    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ct, pt_len, tag, dec) != 0,
          "ChaCha20-Poly1305 detects nonce tamper");
    nonce[11] ^= 0x01;

    /* Empty plaintext with AAD */
    uint8_t empty_tag[16];
    CHECK(k93_chacha20_poly1305_encrypt(key, nonce, aad, sizeof(aad), NULL, 0, NULL, empty_tag) == 0,
          "ChaCha20-Poly1305 empty pt enc");
    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), NULL, 0, empty_tag, NULL) == 0,
          "ChaCha20-Poly1305 empty pt dec");
    empty_tag[0] ^= 0x01;
    CHECK(k93_chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), NULL, 0, empty_tag, NULL) != 0,
          "ChaCha20-Poly1305 empty pt tag tamper");
}

static void test_x25519(void) {
    uint8_t sk[32], pk[32], out[32];

    /* RFC 7748 Section 5.2 Vector 1 */
    must_hex_decode("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", sk, 32);
    must_hex_decode("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", pk, 32);
    CHECK(k93_x25519_shared_secret(sk, pk, out) == 0, "X25519 RFC7748 5.2 V1 call");
    check_hex(out, 32, "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552", "X25519 RFC7748 5.2 V1");

    /* RFC 7748 Section 5.2 Vector 2 */
    must_hex_decode("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d", sk, 32);
    must_hex_decode("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493", pk, 32);
    CHECK(k93_x25519_shared_secret(sk, pk, out) == 0, "X25519 RFC7748 5.2 V2 call");
    check_hex(out, 32, "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957", "X25519 RFC7748 5.2 V2");

    /* RFC 7748 Section 5.2 Iterated test: 1 and 1000 iterations */
    uint8_t k[32], u[32], next[32];
    memset(k, 0, sizeof(k));
    memset(u, 0, sizeof(u));
    k[0] = 9;
    u[0] = 9;
    for (int iter = 1; iter <= 1000; iter++) {
        CHECK(k93_x25519_shared_secret(k, u, next) == 0, "X25519 iter step");
        memcpy(u, k, 32);
        memcpy(k, next, 32);
        if (iter == 1) {
            check_hex(k, 32, "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079",
                      "X25519 RFC7748 1 iteration");
        }
    }
    check_hex(k, 32, "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51",
              "X25519 RFC7748 1000 iterations");

    /* RFC 7748 Section 6.1 Diffie-Hellman Alice & Bob */
    uint8_t a_priv[32], a_pub[32], b_priv[32], b_pub[32], sh_a[32], sh_b[32];
    must_hex_decode("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a_priv, 32);
    must_hex_decode("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", b_priv, 32);
    CHECK(k93_x25519_public_key(a_priv, a_pub) == 0, "X25519 Alice pubkey");
    CHECK(k93_x25519_public_key(b_priv, b_pub) == 0, "X25519 Bob pubkey");
    check_hex(a_pub, 32, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", "X25519 RFC7748 Alice pub");
    check_hex(b_pub, 32, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", "X25519 RFC7748 Bob pub");
    CHECK(k93_x25519_shared_secret(a_priv, b_pub, sh_a) == 0, "X25519 Alice shared");
    CHECK(k93_x25519_shared_secret(b_priv, a_pub, sh_b) == 0, "X25519 Bob shared");
    check_hex(sh_a, 32, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", "X25519 RFC7748 DH secret");
    CHECK(k93_ct_equal(sh_a, sh_b, 32) == 1, "X25519 Alice == Bob shared");

    /* Random keypair DH agreement */
    uint8_t r_apub[32], r_apriv[32], r_bpub[32], r_bpriv[32];
    CHECK(k93_x25519_keypair(r_apub, r_apriv) == 0, "X25519 random keypair A");
    CHECK(k93_x25519_keypair(r_bpub, r_bpriv) == 0, "X25519 random keypair B");
    CHECK(k93_x25519_shared_secret(r_apriv, r_bpub, sh_a) == 0, "X25519 random DH A");
    CHECK(k93_x25519_shared_secret(r_bpriv, r_apub, sh_b) == 0, "X25519 random DH B");
    CHECK(k93_ct_equal(sh_a, sh_b, 32) == 1, "X25519 random DH match");

    /* Low-order point rejection (all-zero peer public key & order-8 point) */
    uint8_t low_zero[32];
    memset(low_zero, 0, sizeof(low_zero));
    memset(out, 0xFF, sizeof(out));
    CHECK(k93_x25519_shared_secret(a_priv, low_zero, out) != 0, "X25519 rejects zero point");
    int zcheck = 1;
    for (int i = 0; i < 32; i++) {
        if (out[i] != 0) zcheck = 0;
    }
    CHECK(zcheck == 1, "X25519 zeroes shared secret on low-order rejection");

    uint8_t low_order8[32];
    must_hex_decode("e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800", low_order8, 32);
    CHECK(k93_x25519_shared_secret(a_priv, low_order8, out) != 0, "X25519 rejects order-8 low-order point");
}

static void test_ed25519(void) {
    uint8_t seed[32], pub[32], sig[64];

    /* RFC 8032 Section 7.1 TEST 1 (empty message) */
    must_hex_decode("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed, 32);
    CHECK(k93_ed25519_public_key(seed, pub) == 0, "Ed25519 TV1 pubkey");
    check_hex(pub, 32, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "Ed25519 RFC8032 TV1 pub");
    CHECK(k93_ed25519_sign(seed, NULL, 0, sig) == 0, "Ed25519 TV1 sign");
    check_hex(sig, 64,
              "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
              "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
              "Ed25519 RFC8032 TV1 sig");
    CHECK(k93_ed25519_verify(pub, NULL, 0, sig) == 0, "Ed25519 TV1 verify");

    /* RFC 8032 Section 7.1 TEST 2 (1-byte message 0x72) */
    must_hex_decode("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", seed, 32);
    const uint8_t msg2[1] = { 0x72 };
    CHECK(k93_ed25519_public_key(seed, pub) == 0, "Ed25519 TV2 pubkey");
    check_hex(pub, 32, "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "Ed25519 RFC8032 TV2 pub");
    CHECK(k93_ed25519_sign(seed, msg2, sizeof(msg2), sig) == 0, "Ed25519 TV2 sign");
    check_hex(sig, 64,
              "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
              "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
              "Ed25519 RFC8032 TV2 sig");
    CHECK(k93_ed25519_verify(pub, msg2, sizeof(msg2), sig) == 0, "Ed25519 TV2 verify");

    /* RFC 8032 Section 7.1 TEST 3 (2-byte message 0xaf 0x82) */
    must_hex_decode("c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7", seed, 32);
    const uint8_t msg3[2] = { 0xaf, 0x82 };
    CHECK(k93_ed25519_public_key(seed, pub) == 0, "Ed25519 TV3 pubkey");
    check_hex(pub, 32, "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "Ed25519 RFC8032 TV3 pub");
    CHECK(k93_ed25519_sign(seed, msg3, sizeof(msg3), sig) == 0, "Ed25519 TV3 sign");
    check_hex(sig, 64,
              "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
              "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a",
              "Ed25519 RFC8032 TV3 sig");
    CHECK(k93_ed25519_verify(pub, msg3, sizeof(msg3), sig) == 0, "Ed25519 TV3 verify");

    /* RFC 8032 Section 7.1 TEST SHA(abc) (64-byte message) */
    uint8_t msg4[64];
    must_hex_decode("833fe62409237b9d62ec77587520911e9a759cec1d19755b7da901b96dca3d42", seed, 32);
    must_hex_decode("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                    "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
                    msg4, 64);
    CHECK(k93_ed25519_public_key(seed, pub) == 0, "Ed25519 TV-SHA pubkey");
    check_hex(pub, 32, "ec172b93ad5e563bf4932c70e1245034c35467ef2efd4d64ebf819683467e2bf", "Ed25519 RFC8032 TV-SHA pub");
    CHECK(k93_ed25519_sign(seed, msg4, sizeof(msg4), sig) == 0, "Ed25519 TV-SHA sign");
    check_hex(sig, 64,
              "dc2a4459e7369633a52b1bf277839a00201009a3efbf3ecb69bea2186c26b589"
              "09351fc9ac90b3ecfdfbc7c66431e0303dca179c138ac17ad9bef1177331a704",
              "Ed25519 RFC8032 TV-SHA sig");
    CHECK(k93_ed25519_verify(pub, msg4, sizeof(msg4), sig) == 0, "Ed25519 TV-SHA verify");

    /* Tamper tests */
    msg4[0] ^= 0x01;
    CHECK(k93_ed25519_verify(pub, msg4, sizeof(msg4), sig) != 0, "Ed25519 rejects tampered message");
    msg4[0] ^= 0x01;

    sig[0] ^= 0x01;
    CHECK(k93_ed25519_verify(pub, msg4, sizeof(msg4), sig) != 0, "Ed25519 rejects tampered R");
    sig[0] ^= 0x01;

    sig[63] ^= 0x01;
    CHECK(k93_ed25519_verify(pub, msg4, sizeof(msg4), sig) != 0, "Ed25519 rejects tampered S");
    sig[63] ^= 0x01;

    pub[10] ^= 0x02;
    CHECK(k93_ed25519_verify(pub, msg4, sizeof(msg4), sig) != 0, "Ed25519 rejects wrong pubkey");
    pub[10] ^= 0x02;

    /* Malleability check: S == L and S == L + 1 must be rejected */
    uint8_t bad_sig[64];
    memcpy(bad_sig, sig, 64);
    static const uint8_t order_L[32] = {
        0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
        0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
    };
    memcpy(bad_sig + 32, order_L, 32);
    CHECK(k93_ed25519_verify(pub, msg4, sizeof(msg4), bad_sig) != 0, "Ed25519 rejects S == L");
    bad_sig[32] += 1u;
    CHECK(k93_ed25519_verify(pub, msg4, sizeof(msg4), bad_sig) != 0, "Ed25519 rejects S == L + 1");

    /* Non-canonical public key y >= 2^255 - 19 */
    uint8_t bad_pub[32];
    memset(bad_pub, 0xff, sizeof(bad_pub));
    bad_pub[0] = 0xed;
    bad_pub[31] = 0x7f;
    CHECK(k93_ed25519_verify(bad_pub, msg4, sizeof(msg4), sig) != 0, "Ed25519 rejects non-canonical y == p");

    /* Random keypair sign & verify */
    uint8_t rpub[32], rseed[32], rsig[64];
    const char *rmsg = "K93ApplianceKit v2.0.0 Ed25519 signed message";
    CHECK(k93_ed25519_keypair(rpub, rseed) == 0, "Ed25519 random keypair");
    CHECK(k93_ed25519_sign(rseed, (const uint8_t *)rmsg, strlen(rmsg), rsig) == 0, "Ed25519 random sign");
    CHECK(k93_ed25519_verify(rpub, (const uint8_t *)rmsg, strlen(rmsg), rsig) == 0, "Ed25519 random verify");
}

static void test_hotp_and_totp(void) {
    /* RFC 4226 Appendix D HOTP-SHA1 test vectors (6 digits, counter 0..9) */
    const uint8_t s1[] = "12345678901234567890";
    const uint32_t exp_hotp[10] = {
        755224u, 287082u, 359152u, 969429u, 338314u,
        254676u, 287922u, 162583u, 399871u, 520489u
    };
    for (uint64_t c = 0; c < 10; c++) {
        uint32_t code = 0;
        CHECK(k93_hotp_generate(s1, 20, c, K93_TOTP_SHA1, 6, &code) == 0, "HOTP generate");
        CHECK(code == exp_hotp[c], "HOTP RFC4226 exact vector");
    }

    /* RFC 6238 Appendix B TOTP test vectors (8 digits, step=30s) */
    const uint8_t s256[] = "12345678901234567890123456789012";
    const uint8_t s512[] = "1234567890123456789012345678901234567890123456789012345678901234";
    const uint64_t times[6] = {
        59ULL, 1111111109ULL, 1111111111ULL, 1234567890ULL, 2000000000ULL, 20000000000ULL
    };
    const uint32_t exp_sha1[6] = {
        94287082u, 7081804u, 14050471u, 89005924u, 69279037u, 65353130u
    };
    const uint32_t exp_sha256[6] = {
        46119246u, 68084774u, 67062674u, 91819424u, 90698825u, 77737706u
    };
    const uint32_t exp_sha512[6] = {
        90693936u, 25091201u, 99943326u, 93441116u, 38618901u, 47863826u
    };

    for (size_t i = 0; i < 6; i++) {
        uint32_t c1 = 0, c256 = 0, c512 = 0;
        CHECK(k93_totp_generate(s1,   20, times[i], 30u, K93_TOTP_SHA1,   8, &c1)   == 0 && c1   == exp_sha1[i],
              "TOTP RFC6238 SHA1 8-digit");
        CHECK(k93_totp_generate(s256, 32, times[i], 30u, K93_TOTP_SHA256, 8, &c256) == 0 && c256 == exp_sha256[i],
              "TOTP RFC6238 SHA256 8-digit");
        CHECK(k93_totp_generate(s512, 64, times[i], 30u, K93_TOTP_SHA512, 8, &c512) == 0 && c512 == exp_sha512[i],
              "TOTP RFC6238 SHA512 8-digit");
    }

    /* Leading-zero formatting check (t=1111111109 SHA1 => "07081804") */
    char formatted[16];
    CHECK(k93_totp_format(s1, 20, 1111111109ULL, 30u, K93_TOTP_SHA1, 8, formatted, sizeof(formatted)) == 0,
          "TOTP format 8-digit");
    CHECK(strcmp(formatted, "07081804") == 0, "TOTP format preserves leading zero");

    /* 6-digit TOTP + verify window +/-1 */
    uint32_t c_prev = 0, c_cur = 0, c_next = 0, c_far = 0;
    CHECK(k93_totp_generate(s256, 32, 1234567890ULL - 30ULL, 30u, K93_TOTP_SHA256, 6, &c_prev) == 0, "TOTP t-1");
    CHECK(k93_totp_generate(s256, 32, 1234567890ULL,         30u, K93_TOTP_SHA256, 6, &c_cur)  == 0, "TOTP t");
    CHECK(k93_totp_generate(s256, 32, 1234567890ULL + 30ULL, 30u, K93_TOTP_SHA256, 6, &c_next) == 0, "TOTP t+1");
    CHECK(k93_totp_generate(s256, 32, 1234567890ULL + 60ULL, 30u, K93_TOTP_SHA256, 6, &c_far)  == 0, "TOTP t+2");

    CHECK(k93_totp_verify(s256, 32, 1234567890ULL, 30u, 0u, K93_TOTP_SHA256, 6, c_cur)  == 1, "TOTP verify w=0 exact");
    CHECK(k93_totp_verify(s256, 32, 1234567890ULL, 30u, 0u, K93_TOTP_SHA256, 6, c_prev) == 0, "TOTP verify w=0 rejects t-1");
    CHECK(k93_totp_verify(s256, 32, 1234567890ULL, 30u, 1u, K93_TOTP_SHA256, 6, c_prev) == 1, "TOTP verify w=1 accepts t-1");
    CHECK(k93_totp_verify(s256, 32, 1234567890ULL, 30u, 1u, K93_TOTP_SHA256, 6, c_next) == 1, "TOTP verify w=1 accepts t+1");
    CHECK(k93_totp_verify(s256, 32, 1234567890ULL, 30u, 1u, K93_TOTP_SHA256, 6, c_far)  == 0, "TOTP verify w=1 rejects t+2");

    /* Time=0 underflow safety & custom 60s step */
    uint32_t c_zero = 0;
    CHECK(k93_totp_generate(s1, 20, 0ULL, 60u, K93_TOTP_SHA1, 6, &c_zero) == 0, "TOTP t=0 step=60");
    CHECK(k93_totp_verify(s1, 20, 0ULL, 60u, 2u, K93_TOTP_SHA1, 6, c_zero) == 1, "TOTP verify t=0 window=2 no underflow");

    /* Invalid arguments */
    CHECK(k93_totp_generate(s1, 20, 59ULL, 0u, K93_TOTP_SHA1, 6, &c_cur) != 0, "TOTP rejects step=0");
    CHECK(k93_totp_generate(s1, 20, 59ULL, 30u, K93_TOTP_SHA1, 7, &c_cur) != 0, "TOTP rejects digits=7");
    CHECK(k93_totp_verify(s1, 20, 59ULL, 30u, 1u, K93_TOTP_SHA1, 6, 1000000u) == 0, "TOTP verify rejects out-of-range code");
}

static void test_secret_store_primitives(void) {
    /* Deterministic key derivation & domain separation */
    const uint8_t master[] = "iPad2,4|K93aAP|org.olekkut.k93desk";
    const uint8_t salt[]   = "K93SecretVaultSalt";
    uint8_t key_a1[32], key_a2[32], key_b[32];

    CHECK(k93_secret_derive_key(master, sizeof(master) - 1u, salt, sizeof(salt) - 1u, "org.olekkut.k93desk", key_a1) == 0,
          "secret_derive_key A1");
    CHECK(k93_secret_derive_key(master, sizeof(master) - 1u, salt, sizeof(salt) - 1u, "org.olekkut.k93desk", key_a2) == 0,
          "secret_derive_key A2");
    CHECK(k93_secret_derive_key(master, sizeof(master) - 1u, salt, sizeof(salt) - 1u, "org.olekkut.k93reader", key_b) == 0,
          "secret_derive_key B");
    CHECK(k93_ct_equal(key_a1, key_a2, 32) == 1, "secret_derive_key deterministic");
    CHECK(k93_ct_equal(key_a1, key_b, 32) == 0, "secret_derive_key domain separation");

    /* Seal / open roundtrip & fresh random 96-bit nonces */
    const char *vault_json = "{\"v\":1,\"s\":{\"org.olekkut.k93desk\":{\"host-1\":\"SuperSecretToken_987654321\"}}}";
    size_t pt_len = strlen(vault_json);
    const uint8_t aad[] = "K93SecretStoreVault-v1";
    size_t aad_len = sizeof(aad) - 1u;

    uint8_t env1[256], env2[256], out[256];
    size_t env1_len = 0, env2_len = 0, out_len = 0;

    CHECK(k93_secret_envelope_seal(key_a1, aad, aad_len, (const uint8_t *)vault_json, pt_len,
                                   env1, sizeof(env1), &env1_len) == 0,
          "secret_envelope_seal 1");
    CHECK(k93_secret_envelope_seal(key_a1, aad, aad_len, (const uint8_t *)vault_json, pt_len,
                                   env2, sizeof(env2), &env2_len) == 0,
          "secret_envelope_seal 2");
    CHECK(env1_len == pt_len + K93_SECRET_ENVELOPE_OVERHEAD, "envelope overhead exact (36 bytes)");
    CHECK(memcmp(env1, "K93S", 4) == 0 && env1[4] == 1 && env1[5] == 1, "envelope header magic/ver/alg");
    CHECK(memcmp(env1 + 8, env2 + 8, K93_SECRET_ENVELOPE_NONCE_LEN) != 0, "envelope uses fresh random 96-bit nonces");
    CHECK(memcmp(env1 + 20, env2 + 20, pt_len) != 0, "envelope ciphertexts differ per write");

    /* Verify zero plaintext secret string appears in envelope bytes */
    int leaked = 0;
    const char *needle = "SuperSecretToken";
    size_t needle_len = strlen(needle);
    for (size_t i = 0; i + needle_len <= env1_len; i++) {
        if (memcmp(env1 + i, needle, needle_len) == 0) {
            leaked = 1;
        }
    }
    CHECK(leaked == 0, "envelope contains zero plaintext secrets");

    /* Open roundtrip */
    CHECK(k93_secret_envelope_open(key_a1, aad, aad_len, env1, env1_len, out, sizeof(out), &out_len) == 0,
          "secret_envelope_open 1");
    CHECK(out_len == pt_len && memcmp(out, vault_json, pt_len) == 0, "secret_envelope_open exact payload");

    /* Tamper tests: wrong key, wrong AAD, header flip, nonce flip, ciphertext flip, tag flip */
    memset(out, 0xEE, pt_len);
    CHECK(k93_secret_envelope_open(key_b, aad, aad_len, env1, env1_len, out, sizeof(out), &out_len) != 0,
          "envelope rejects wrong key");
    int wiped = 1;
    for (size_t i = 0; i < pt_len; i++) {
        if (out[i] != 0) wiped = 0;
    }
    CHECK(wiped == 1, "envelope zeroes output buffer on auth failure");

    CHECK(k93_secret_envelope_open(key_a1, (const uint8_t *)"WrongAAD", 8, env1, env1_len, out, sizeof(out), &out_len) != 0,
          "envelope rejects wrong AAD");

    env1[4] ^= 0x01;
    CHECK(k93_secret_envelope_open(key_a1, aad, aad_len, env1, env1_len, out, sizeof(out), &out_len) != 0,
          "envelope rejects tampered header version");
    env1[4] ^= 0x01;

    env1[10] ^= 0x40;
    CHECK(k93_secret_envelope_open(key_a1, aad, aad_len, env1, env1_len, out, sizeof(out), &out_len) != 0,
          "envelope rejects tampered nonce");
    env1[10] ^= 0x40;

    env1[25] ^= 0x04;
    CHECK(k93_secret_envelope_open(key_a1, aad, aad_len, env1, env1_len, out, sizeof(out), &out_len) != 0,
          "envelope rejects tampered ciphertext");
    env1[25] ^= 0x04;

    env1[env1_len - 1u] ^= 0x01;
    CHECK(k93_secret_envelope_open(key_a1, aad, aad_len, env1, env1_len, out, sizeof(out), &out_len) != 0,
          "envelope rejects tampered tag");
    env1[env1_len - 1u] ^= 0x01;

    /* Empty plaintext envelope roundtrip & truncated rejection */
    uint8_t empty_env[64];
    size_t empty_len = 0, dec_empty_len = 99;
    CHECK(k93_secret_envelope_seal(key_a1, aad, aad_len, NULL, 0, empty_env, sizeof(empty_env), &empty_len) == 0,
          "envelope seal empty payload");
    CHECK(empty_len == K93_SECRET_ENVELOPE_OVERHEAD, "empty envelope length == 36");
    CHECK(k93_secret_envelope_open(key_a1, aad, aad_len, empty_env, empty_len, NULL, 0, &dec_empty_len) == 0 && dec_empty_len == 0,
          "envelope open empty payload");
    CHECK(k93_secret_envelope_open(key_a1, aad, aad_len, empty_env, empty_len - 1u, NULL, 0, &dec_empty_len) != 0,
          "envelope rejects truncated buffer");
}

static void test_v200_review_regressions(void) {
    /* 1. Strict canonical Base64 trailing-bit & padding validation (RFC 4648 §3.5) */
    uint8_t b64out[32];
    size_t b64len = 0;
    CHECK(k93_base64_decode("AA==", 4, b64out, sizeof(b64out), &b64len) == 0 && b64len == 1 && b64out[0] == 0,
          "canonical base64 AA== succeeds");
    CHECK(k93_base64_decode("AB==", 4, b64out, sizeof(b64out), &b64len) != 0,
          "non-canonical base64 trailing bits AB== rejected");
    CHECK(k93_base64_decode("AAB=", 4, b64out, sizeof(b64out), &b64len) != 0,
          "non-canonical base64 trailing bits AAB= rejected");
    CHECK(k93_base64_decode("AA", 2, b64out, sizeof(b64out), &b64len) != 0,
          "unpadded std base64 rejected");
    CHECK(k93_base64url_decode("AB", 2, b64out, sizeof(b64out), &b64len) != 0,
          "non-canonical base64url trailing bits AB rejected");

    /* 2. Streaming zero-malloc HMAC-SHA256 & HMAC-SHA1 on large payloads (> 512B) */
    uint8_t big_msg[1536];
    for (size_t i = 0; i < sizeof(big_msg); i++) {
        big_msg[i] = (uint8_t)((i * 73u + 19u) & 0xFFu);
    }
    uint8_t key80[80];
    for (size_t i = 0; i < sizeof(key80); i++) {
        key80[i] = (uint8_t)(0xA0u + (i & 0x3Fu));
    }
    uint8_t h256_a[32], h256_b[32], h1_a[20], h1_b[20];
    k93_hmac_sha256(key80, sizeof(key80), big_msg, sizeof(big_msg), h256_a);
    k93_hmac_sha256(key80, sizeof(key80), big_msg, sizeof(big_msg), h256_b);
    CHECK(memcmp(h256_a, h256_b, 32) == 0 && !(h256_a[0] == 0 && h256_a[1] == 0 && h256_a[2] == 0),
          "large-payload streaming HMAC-SHA256 deterministic and non-zero");
    k93_hmac_sha1(key80, sizeof(key80), big_msg, sizeof(big_msg), h1_a);
    k93_hmac_sha1(key80, sizeof(key80), big_msg, sizeof(big_msg), h1_b);
    CHECK(memcmp(h1_a, h1_b, 20) == 0 && !(h1_a[0] == 0 && h1_a[1] == 0 && h1_a[2] == 0),
          "large-payload streaming HMAC-SHA1 deterministic and non-zero");

    /* 3. Aliasing safety in PBKDF2, HKDF-Expand, and Ed25519 sign */
    uint8_t ref_dk[32], alias_buf[64];
    CHECK(k93_pbkdf2_hmac_sha256("password", 8, (const uint8_t *)"salt", 4, 2, ref_dk, 32) == 0,
          "PBKDF2 ref");
    memcpy(alias_buf, "password", 8);
    CHECK(k93_pbkdf2_hmac_sha256(alias_buf, 8, (const uint8_t *)"salt", 4, 2, alias_buf, 32) == 0 &&
          memcmp(alias_buf, ref_dk, 32) == 0,
          "PBKDF2 aliasing out_key == password matches ref");

    uint8_t prk[32], ref_okm[42], alias_okm[42];
    memset(prk, 0x3Cu, sizeof(prk));
    CHECK(k93_hkdf_sha256_expand(prk, 32, (const uint8_t *)"info", 4, ref_okm, 42) == 0, "HKDF expand ref");
    memcpy(alias_okm, prk, 32);
    CHECK(k93_hkdf_sha256_expand(alias_okm, 32, (const uint8_t *)"info", 4, alias_okm, 42) == 0 &&
          memcmp(alias_okm, ref_okm, 42) == 0,
          "HKDF-Expand aliasing out_okm == prk matches ref");

    uint8_t ed_pub[32], ed_seed[32], ed_ref_sig[64], ed_alias[64];
    memset(ed_seed, 0x5Au, sizeof(ed_seed));
    CHECK(k93_ed25519_public_key(ed_seed, ed_pub) == 0, "Ed25519 pub from seed");
    memcpy(ed_alias, "overlap-msg-test", 16);
    CHECK(k93_ed25519_sign(ed_seed, ed_alias, 16, ed_ref_sig) == 0, "Ed25519 ref sign");
    CHECK(k93_ed25519_sign(ed_seed, ed_alias, 16, ed_alias) == 0 &&
          memcmp(ed_alias, ed_ref_sig, 64) == 0 &&
          k93_ed25519_verify(ed_pub, (const uint8_t *)"overlap-msg-test", 16, ed_alias) == 0,
          "Ed25519 sign aliasing out_sig == message matches ref");

    /* 4. k93_secret_envelope_open zeroes caller out_buf even on early magic/length errors */
    uint8_t key[32], out_buf[32], bad_env[64];
    size_t out_len = 99u;
    memset(key, 0x11, sizeof(key));
    memset(bad_env, 0x41, sizeof(bad_env));
    memset(out_buf, 0xCC, sizeof(out_buf));
    CHECK(k93_secret_envelope_open(key, NULL, 0, bad_env, sizeof(bad_env), out_buf, sizeof(out_buf), &out_len) != 0,
          "envelope rejects bad magic");
    int wiped_magic = 1;
    for (size_t i = 0; i < sizeof(out_buf); i++) {
        if (out_buf[i] != 0) wiped_magic = 0;
    }
    CHECK(wiped_magic == 1 && out_len == 0u, "envelope zeroes out_buf on bad magic failure");

    memset(out_buf, 0xDD, sizeof(out_buf));
    CHECK(k93_secret_envelope_open(key, NULL, 0, bad_env, 10u, out_buf, sizeof(out_buf), &out_len) != 0,
          "envelope rejects short buffer");
    int wiped_short = 1;
    for (size_t i = 0; i < sizeof(out_buf); i++) {
        if (out_buf[i] != 0) wiped_short = 0;
    }
    CHECK(wiped_short == 1 && out_len == 0u, "envelope zeroes out_buf on short length failure");
}

int main(void) {
    test_zero_ct_and_sha512_hmac();
    test_pbkdf2_hmac_sha256();
    test_hkdf_sha256();
    test_chacha20_poly1305();
    test_x25519();
    test_ed25519();
    test_hotp_and_totp();
    test_secret_store_primitives();
    test_v200_review_regressions();
    printf("test_crypto_v2: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
