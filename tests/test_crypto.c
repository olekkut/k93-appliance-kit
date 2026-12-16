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
    char hex[256];
    if (len * 2 + 1 > sizeof(hex)) {
        g_fail++;
        fprintf(stderr, "FAIL: buffer too small for %s\n", label);
        return;
    }
    int rc = k93_hex_encode(bytes, len, hex, sizeof(hex));
    CHECK(rc == 0 && strcmp(hex, expected_hex) == 0, label);
    if (rc != 0 || strcmp(hex, expected_hex) != 0) {
        fprintf(stderr, "  got=%s expected=%s\n", hex, expected_hex);
    }
}

static void test_hashes_and_hmac(void) {
    uint8_t d32[32];
    uint8_t d20[20];
    uint8_t d16[16];

    /* SHA-256 FIPS 180-4 vectors */
    k93_sha256("", 0, d32);
    check_hex(d32, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 empty");
    k93_sha256("abc", 3, d32);
    check_hex(d32, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 abc");
    const char *m56 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    k93_sha256(m56, strlen(m56), d32);
    check_hex(d32, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "SHA-256 2-block");

    /* SHA-1 FIPS 180-4 + RFC 6455 WebSocket handshake vector */
    k93_sha1("", 0, d20);
    check_hex(d20, 20, "da39a3ee5e6b4b0d3255bfef95601890afd80709", "SHA-1 empty");
    k93_sha1("abc", 3, d20);
    check_hex(d20, 20, "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA-1 abc");
    const char *ws_cat = "dGhlIHNhbXBsZSBub25jZQ==258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    k93_sha1(ws_cat, strlen(ws_cat), d20);
    char b64[64];
    size_t b64_len = 0;
    CHECK(k93_base64_encode(d20, 20, b64, sizeof(b64), &b64_len) == 0, "b64 encode ws accept");
    CHECK(strcmp(b64, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0, "SHA-1 + Base64 RFC 6455 accept key");

    /* MD5 RFC 1321 vectors */
    k93_md5("", 0, d16);
    check_hex(d16, 16, "d41d8cd98f00b204e9800998ecf8427e", "MD5 empty");
    k93_md5("abc", 3, d16);
    check_hex(d16, 16, "900150983cd24fb0d6963f7d28e17f72", "MD5 abc");
    k93_md5("message digest", 14, d16);
    check_hex(d16, 16, "f96b697d7cb7938d525a2f31aaf161d0", "MD5 message digest");

    /* HMAC-SHA256 RFC 4231 Test Case 1, 2, and 6 (long key > 64B) */
    uint8_t k1[20];
    memset(k1, 0x0B, sizeof(k1));
    k93_hmac_sha256(k1, sizeof(k1), "Hi There", 8, d32);
    check_hex(d32, 32, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", "HMAC-SHA256 RFC4231 TC1");

    k93_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d32);
    check_hex(d32, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", "HMAC-SHA256 RFC4231 TC2");

    uint8_t k6[131];
    memset(k6, 0xAA, sizeof(k6));
    const char *d6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    k93_hmac_sha256(k6, sizeof(k6), d6, strlen(d6), d32);
    check_hex(d32, 32, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54", "HMAC-SHA256 RFC4231 TC6");
}

static void test_encodings_ct_keenetic(void) {
    /* Constant-time compare */
    const uint8_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint8_t b[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(k93_ct_memcmp(a, b, 8) == 0, "ct_memcmp equal");
    b[7] ^= 0x01;
    CHECK(k93_ct_memcmp(a, b, 8) != 0, "ct_memcmp last-bit diff");
    b[7] ^= 0x01;
    b[0] ^= 0x80;
    CHECK(k93_ct_memcmp(a, b, 8) != 0, "ct_memcmp first-bit diff");
    CHECK(k93_ct_memcmp(a, b, 0) == 0, "ct_memcmp 0 len");

    /* Hex encode/decode */
    uint8_t bin[4];
    size_t out_len = 0;
    CHECK(k93_hex_decode("DeAdBeEf", 8, bin, sizeof(bin), &out_len) == 0, "hex decode mixed case");
    CHECK(out_len == 4 && bin[0] == 0xDE && bin[1] == 0xAD && bin[2] == 0xBE && bin[3] == 0xEF, "hex decoded bytes");
    CHECK(k93_hex_decode("ABC", 3, bin, sizeof(bin), &out_len) != 0, "hex rejects odd len");
    CHECK(k93_hex_decode("ZZZZ", 4, bin, sizeof(bin), &out_len) != 0, "hex rejects invalid chars");

    /* Base64 RFC 4648 */
    const char *plain_vecs[7] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    const char *b64_vecs[7]   = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (int i = 0; i < 7; i++) {
        char enc[32];
        uint8_t dec[32];
        size_t elen = 0, dlen = 0;
        CHECK(k93_base64_encode((const uint8_t *)plain_vecs[i], strlen(plain_vecs[i]), enc, sizeof(enc), &elen) == 0, "b64 enc");
        CHECK(strcmp(enc, b64_vecs[i]) == 0 && elen == strlen(b64_vecs[i]), "b64 rfc4648 match");
        CHECK(k93_base64_decode(enc, elen, dec, sizeof(dec), &dlen) == 0, "b64 dec");
        CHECK(dlen == strlen(plain_vecs[i]) && memcmp(dec, plain_vecs[i], dlen) == 0, "b64 round-trip");
    }

    /* Base64URL with '-' and '_' and no padding */
    const uint8_t url_raw[4] = {0xFB, 0xFF, 0xBF, 0xFE};
    char uenc[32];
    uint8_t udec[16];
    size_t uelen = 0, udlen = 0;
    CHECK(k93_base64url_encode(url_raw, sizeof(url_raw), uenc, sizeof(uenc), &uelen) == 0, "b64url enc");
    CHECK(strchr(uenc, '+') == NULL && strchr(uenc, '/') == NULL && strchr(uenc, '=') == NULL, "b64url charset unpadded");
    CHECK(strchr(uenc, '-') != NULL && strchr(uenc, '_') != NULL, "b64url uses - and _");
    CHECK(k93_base64url_decode(uenc, uelen, udec, sizeof(udec), &udlen) == 0, "b64url dec");
    CHECK(udlen == sizeof(url_raw) && memcmp(udec, url_raw, sizeof(url_raw)) == 0, "b64url round-trip");

    /* KeeneticOS <= 5.1.8 challenge hash: SHA256(challenge + lower_hex(MD5(login:realm:password))) */
    char khash[65];
    CHECK(k93_keenetic_challenge_hash("admin", "Keenetic", "s3cr3t", "9f8e7d6c", khash) == 0, "keenetic hash call");
    uint8_t md5_raw[16];
    char md5_hex[33];
    k93_md5("admin:Keenetic:s3cr3t", strlen("admin:Keenetic:s3cr3t"), md5_raw);
    k93_hex_encode(md5_raw, 16, md5_hex, sizeof(md5_hex));
    char combined[128];
    snprintf(combined, sizeof(combined), "%s%s", "9f8e7d6c", md5_hex);
    uint8_t expected_sha[32];
    char expected_hex[65];
    k93_sha256(combined, strlen(combined), expected_sha);
    k93_hex_encode(expected_sha, 32, expected_hex, sizeof(expected_hex));
    CHECK(strcmp(khash, expected_hex) == 0, "keenetic hash exact formula match");
}

static void test_aes256_ige_and_gcm(void) {
    /* AES-256-IGE known vector: with IV = 32x 0x00, block 0 equals NIST FIPS 197 App C.3 AES-256-ECB! */
    uint8_t key[32];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    uint8_t zero_iv[32];
    memset(zero_iv, 0, sizeof(zero_iv));
    const uint8_t pt0[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
    };
    uint8_t ct0[16];
    CHECK(k93_aes256_ige_encrypt(key, zero_iv, pt0, ct0, 16) == 0, "AES-256-IGE single-block enc");
    check_hex(ct0, 16, "8ea2b7ca516745bfeafc49904b496089", "AES-256-IGE FIPS-197 block 0 vector");

    uint8_t dec0[16];
    CHECK(k93_aes256_ige_decrypt(key, zero_iv, ct0, dec0, 16) == 0, "AES-256-IGE single-block dec");
    CHECK(memcmp(dec0, pt0, 16) == 0, "AES-256-IGE single-block round-trip");

    /* Multi-block AES-256-IGE with non-zero IV + in-place round-trip */
    uint8_t iv[32];
    for (int i = 0; i < 32; i++) iv[i] = (uint8_t)(0xA0 + i);
    uint8_t pt_multi[64];
    for (int i = 0; i < 64; i++) pt_multi[i] = (uint8_t)(i * 7 + 3);
    uint8_t buf[64];
    memcpy(buf, pt_multi, sizeof(buf));
    CHECK(k93_aes256_ige_encrypt(key, iv, buf, buf, sizeof(buf)) == 0, "AES-256-IGE in-place 4-block enc");
    CHECK(memcmp(buf, pt_multi, sizeof(buf)) != 0, "AES-256-IGE ciphertext differs from plaintext");
    CHECK(k93_aes256_ige_decrypt(key, iv, buf, buf, sizeof(buf)) == 0, "AES-256-IGE in-place 4-block dec");
    CHECK(memcmp(buf, pt_multi, sizeof(buf)) == 0, "AES-256-IGE 4-block round-trip exact");
    CHECK(k93_aes256_ige_encrypt(key, iv, buf, buf, 15) != 0, "AES-256-IGE rejects non-16-byte len");

    /* AES-256-GCM NIST SP 800-38D Test Case 13 & 14 */
    uint8_t zkey[32];
    uint8_t ziv[12];
    uint8_t zpt[16];
    uint8_t gct[16];
    uint8_t gtag[16];
    memset(zkey, 0, sizeof(zkey));
    memset(ziv, 0, sizeof(ziv));
    memset(zpt, 0, sizeof(zpt));

    CHECK(k93_aes256_gcm_encrypt(zkey, ziv, 12, NULL, 0, NULL, 0, NULL, gtag) == 0, "GCM TC13 enc");
    check_hex(gtag, 16, "530f8afbc74536b9a963b4f1c4cb738b", "AES-256-GCM NIST TC13 tag");

    CHECK(k93_aes256_gcm_encrypt(zkey, ziv, 12, NULL, 0, zpt, 16, gct, gtag) == 0, "GCM TC14 enc");
    check_hex(gct, 16, "cea7403d4d606b6e074ec5d3baf39d18", "AES-256-GCM NIST TC14 ct");
    check_hex(gtag, 16, "d0d1c8a799996bf0265b98b5d48ab919", "AES-256-GCM NIST TC14 tag");

    /* AES-256-GCM AAD + arbitrary length + tamper detection */
    const uint8_t aad[] = "K93ApplianceKit-AAD-Header";
    const uint8_t msg[] = "Sub-25MB RSS hardware appliance payload over TLS 1.3!";
    size_t msg_len = strlen((const char *)msg);
    uint8_t ct[128];
    uint8_t out_pt[128];
    uint8_t tag[16];
    uint8_t nonce[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

    CHECK(k93_aes256_gcm_encrypt(key, nonce, sizeof(nonce), aad, sizeof(aad) - 1, msg, msg_len, ct, tag) == 0, "GCM enc");
    CHECK(k93_aes256_gcm_decrypt(key, nonce, sizeof(nonce), aad, sizeof(aad) - 1, ct, msg_len, tag, out_pt) == 0, "GCM dec");
    CHECK(memcmp(out_pt, msg, msg_len) == 0, "GCM round-trip exact");

    /* Tamper ciphertext -> must fail and zero plaintext buffer */
    ct[5] ^= 0x01;
    memset(out_pt, 0xCC, msg_len);
    CHECK(k93_aes256_gcm_decrypt(key, nonce, sizeof(nonce), aad, sizeof(aad) - 1, ct, msg_len, tag, out_pt) != 0, "GCM detects ct tamper");
    int all_zero = 1;
    for (size_t i = 0; i < msg_len; i++) {
        if (out_pt[i] != 0) all_zero = 0;
    }
    CHECK(all_zero == 1, "GCM zeroes output on auth failure");
    ct[5] ^= 0x01;

    /* Tamper tag -> must fail */
    tag[0] ^= 0x80;
    CHECK(k93_aes256_gcm_decrypt(key, nonce, sizeof(nonce), aad, sizeof(aad) - 1, ct, msg_len, tag, out_pt) != 0, "GCM detects tag tamper");
    tag[0] ^= 0x80;

    /* Tamper AAD -> must fail */
    uint8_t bad_aad[64];
    memcpy(bad_aad, aad, sizeof(aad));
    bad_aad[0] ^= 0x01;
    CHECK(k93_aes256_gcm_decrypt(key, nonce, sizeof(nonce), bad_aad, sizeof(aad) - 1, ct, msg_len, tag, out_pt) != 0, "GCM detects AAD tamper");

    /* Random bytes */
    uint8_t r1[32], r2[32];
    memset(r1, 0, sizeof(r1));
    memset(r2, 0, sizeof(r2));
    CHECK(k93_random_bytes(r1, sizeof(r1)) == 0, "random_bytes 1");
    CHECK(k93_random_bytes(r2, sizeof(r2)) == 0, "random_bytes 2");
    CHECK(memcmp(r1, r2, sizeof(r1)) != 0, "random_bytes non-repeating");
}

int main(void) {
    test_hashes_and_hmac();
    test_encodings_ct_keenetic();
    test_aes256_ige_and_gcm();
    printf("test_crypto: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
