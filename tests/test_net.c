#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "miniz.h"
#include "net/K93CABundle.h"
#include "net/K93HTTPParser.h"
#include "net/K93LANServer.h"
#include "net/K93MQTTClient.h"
#include "net/K93SSEParser.h"
#include "net/K93TLSStream.h"
#include "net/K93WebSocket.h"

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

/* =========================================================================
 * 1. K93CABundle PEM Validator & Directory Loader
 * ========================================================================= */

static void test_ca_bundle(void) {
    CHECK(k93_mozilla_ca_cert_count >= 100, "bundled Mozilla CA count >= 100");

    uint8_t *pem = NULL;
    size_t pem_len = 0;
    K93CADirMetadata meta;
    CHECK(k93_ca_load_bundle_pem(NULL, &pem, &pem_len, &meta) == K93_CA_OK, "load bundled CA PEM");
    CHECK(pem != NULL && pem_len > 10000, "bundled CA PEM non-empty");
    CHECK(meta.source == K93_CA_SOURCE_BUNDLED, "bundled CA source kind");
    CHECK(meta.cert_count == k93_mozilla_ca_cert_count, "bundled CA metadata count matches");

    K93CABundleInfo info;
    CHECK(k93_ca_validate_pem(pem, pem_len, &info) == K93_CA_OK, "validate bundled CA PEM");
    CHECK(info.cert_count == k93_mozilla_ca_cert_count, "validated cert count matches");
    CHECK(info.min_der_bytes >= 256 && info.max_der_bytes >= info.min_der_bytes, "DER cert size bounds sane");

    /* Reject malformed inputs */
    CHECK(k93_ca_validate_pem(NULL, 0, &info) < 0, "reject NULL PEM");
    const char *html = "<html><body>404 Not Found</body></html>";
    CHECK(k93_ca_validate_pem((const uint8_t *)html, strlen(html), &info) == K93_CA_ERR_NO_CERTS, "reject HTML error page");
    const char *bad_b64 = "-----BEGIN CERTIFICATE-----\n!!!INVALID!!!\n-----END CERTIFICATE-----\n";
    CHECK(k93_ca_validate_pem((const uint8_t *)bad_b64, strlen(bad_b64), &info) < 0, "reject invalid base64 PEM");
    const char *unclosed = "-----BEGIN CERTIFICATE-----\nMIIB\n";
    CHECK(k93_ca_validate_pem((const uint8_t *)unclosed, strlen(unclosed), &info) < 0, "reject unclosed PEM");
    const char *stray_end = "-----END CERTIFICATE-----\n";
    CHECK(k93_ca_validate_pem((const uint8_t *)stray_end, strlen(stray_end), &info) < 0, "reject stray END marker");
    uint8_t bin_nul[32] = {'-', '-', '-', 0, '-', '-', '-'};
    CHECK(k93_ca_validate_pem(bin_nul, sizeof(bin_nul), &info) < 0, "reject embedded NUL binary");

    /* Safe PEM filename checks */
    CHECK(k93_ca_is_safe_pem_filename("homelab-ca.pem") == true, "accept valid pem filename");
    CHECK(k93_ca_is_safe_pem_filename("../evil.pem") == false, "reject traversal pem filename");
    CHECK(k93_ca_is_safe_pem_filename("sub/root.pem") == false, "reject slash pem filename");
    CHECK(k93_ca_is_safe_pem_filename(".hidden.pem") == false, "reject hidden pem filename");
    CHECK(k93_ca_is_safe_pem_filename("notes.txt") == false, "reject non-.pem extension");

    /* Extra cert directory inspection */
    char dir[256];
    snprintf(dir, sizeof(dir), "/tmp/k93_test_certs_%ld", (long)getpid());
    mkdir(dir, 0700);
    char extra_path[320];
    snprintf(extra_path, sizeof(extra_path), "%s/homelab.pem", dir);
    FILE *fp = fopen(extra_path, "wb");
    if (fp) {
        fwrite(k93_mozilla_ca_certs[0], 1, strlen(k93_mozilla_ca_certs[0]), fp);
        fclose(fp);
    }
    K93CADirMetadata extra_meta;
    CHECK(k93_ca_inspect_dir(dir, &extra_meta) == K93_CA_OK, "inspect dir with extra cert");
    CHECK(extra_meta.source == K93_CA_SOURCE_BUNDLED_PLUS_EXTRA, "dir source BUNDLED_PLUS_EXTRA");
    CHECK(extra_meta.extra_file_count == 1 && extra_meta.extra_cert_count == 1, "extra cert counted");
    unlink(extra_path);
    rmdir(dir);

    free(pem);
}

/* =========================================================================
 * 2. K93HTTPParser (Chunked, Gzip, Multipart, Digest, Range, URL)
 * ========================================================================= */

typedef struct BufAccum {
    uint8_t data[4096];
    size_t len;
} BufAccum;

static int on_http_body(const uint8_t *data, size_t len, void *ctx) {
    BufAccum *a = (BufAccum *)ctx;
    if (a->len + len > sizeof(a->data)) return -1;
    memcpy(a->data + a->len, data, len);
    a->len += len;
    return 0;
}

typedef struct MPCapture {
    int parts;
    char name[2][64];
    char filename[2][64];
    char ctype[2][64];
    char body[2][256];
    size_t body_len[2];
    int ends;
} MPCapture;

static int on_mp_begin(const char *name, const char *filename, const char *ctype, void *ctx) {
    MPCapture *c = (MPCapture *)ctx;
    int idx = c->parts;
    if (idx < 2) {
        snprintf(c->name[idx], sizeof(c->name[idx]), "%s", name ? name : "");
        snprintf(c->filename[idx], sizeof(c->filename[idx]), "%s", filename ? filename : "");
        snprintf(c->ctype[idx], sizeof(c->ctype[idx]), "%s", ctype ? ctype : "");
        c->body_len[idx] = 0;
    }
    c->parts++;
    return 0;
}

static int on_mp_data(const uint8_t *data, size_t len, void *ctx) {
    MPCapture *c = (MPCapture *)ctx;
    int idx = c->parts - 1;
    if (idx >= 0 && idx < 2 && c->body_len[idx] + len < sizeof(c->body[idx])) {
        memcpy(c->body[idx] + c->body_len[idx], data, len);
        c->body_len[idx] += len;
        c->body[idx][c->body_len[idx]] = '\0';
    }
    return 0;
}

static int on_mp_end(void *ctx) {
    MPCapture *c = (MPCapture *)ctx;
    c->ends++;
    return 0;
}

static int build_gzip_blob(const uint8_t *src, size_t src_len, uint8_t *out, size_t out_cap, size_t *out_len) {
    if (out_cap < 18) return -1;
    out[0] = 0x1F; out[1] = 0x8B; out[2] = 0x08; out[3] = 0x00;
    out[4] = 0; out[5] = 0; out[6] = 0; out[7] = 0;
    out[8] = 0x00; out[9] = 0x03;

    mz_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (mz_deflateInit2(&zs, MZ_DEFAULT_COMPRESSION, MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 8, MZ_DEFAULT_STRATEGY) != MZ_OK) {
        return -1;
    }
    zs.next_in = src;
    zs.avail_in = (unsigned int)src_len;
    zs.next_out = out + 10;
    zs.avail_out = (unsigned int)(out_cap - 18);
    int rc = mz_deflate(&zs, MZ_FINISH);
    size_t comp_len = zs.total_out;
    mz_deflateEnd(&zs);
    if (rc != MZ_STREAM_END) return -1;

    uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, src, src_len);
    uint32_t isize = (uint32_t)(src_len & 0xFFFFFFFFu);
    size_t pos = 10 + comp_len;
    out[pos + 0] = (uint8_t)(crc & 0xFFu);
    out[pos + 1] = (uint8_t)((crc >> 8) & 0xFFu);
    out[pos + 2] = (uint8_t)((crc >> 16) & 0xFFu);
    out[pos + 3] = (uint8_t)((crc >> 24) & 0xFFu);
    out[pos + 4] = (uint8_t)(isize & 0xFFu);
    out[pos + 5] = (uint8_t)((isize >> 8) & 0xFFu);
    out[pos + 6] = (uint8_t)((isize >> 16) & 0xFFu);
    out[pos + 7] = (uint8_t)((isize >> 24) & 0xFFu);
    *out_len = pos + 8;
    return 0;
}

static void test_http_parser(void) {
    /* 1-byte streaming chunked HTTP/1.1 response */
    const char *chunked_resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Transfer-Encoding: chunked\r\n"
        "Connection: keep-alive\r\n"
        "\r\n"
        "5;ext=1\r\n"
        "Hello\r\n"
        "7\r\n"
        ", K93!!\r\n"
        "0\r\n"
        "\r\n";

    K93HTTPParser p;
    BufAccum acc;
    memset(&acc, 0, sizeof(acc));
    k93_http_parser_init(&p, false, on_http_body, &acc);
    int status = K93_HTTP_INCOMPLETE;
    for (size_t i = 0; chunked_resp[i] != '\0'; i++) {
        status = k93_http_parser_feed(&p, (const uint8_t *)(chunked_resp + i), 1, NULL);
        if (status != K93_HTTP_INCOMPLETE) break;
    }
    CHECK(status == K93_HTTP_OK, "chunked 1-byte streaming parse OK");
    CHECK(p.msg.status_code == 200 && p.msg.is_chunked && p.msg.keep_alive, "chunked status & flags");
    const char *ct = k93_http_get_header(&p.msg, "content-type");
    CHECK(ct != NULL && strcmp(ct, "text/plain") == 0, "case-insensitive header lookup");
    CHECK(k93_http_header_contains_token("gzip, chunked", "CHUNKED") == true, "header contains token");
    CHECK(acc.len == 12 && memcmp(acc.data, "Hello, K93!!", 12) == 0, "de-chunked payload exact");

    /* CL + TE smuggling rejection */
    k93_http_parser_reset(&p, true);
    const char *smuggle =
        "POST /api HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Length: 4\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)smuggle, strlen(smuggle), NULL) == K93_HTTP_ERR_SMUGGLING,
          "reject CL+TE request smuggling");

    /* Regression: bare LF / bare CR in header value & reason rejected */
    k93_http_parser_reset(&p, true);
    const char *bare_lf_hdr = "GET / HTTP/1.1\r\nHost: local\nX-Injected: 1\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)bare_lf_hdr, strlen(bare_lf_hdr), NULL) < 0,
          "reject bare LF inside HTTP header value");

    k93_http_parser_reset(&p, true);
    const char *bare_cr_hdr = "GET / HTTP/1.1\r\nHost: local\rX-Injected: 1\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)bare_cr_hdr, strlen(bare_cr_hdr), NULL) < 0,
          "reject bare CR inside HTTP header value");

    k93_http_parser_reset(&p, false);
    const char *bare_cr_reason = "HTTP/1.1 200 OK\rEvil\r\nContent-Length: 0\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)bare_cr_reason, strlen(bare_cr_reason), NULL) < 0,
          "reject bare CR in response reason phrase");

    /* Regression: RFC 9112 TE smuggling variants */
    k93_http_parser_reset(&p, true);
    const char *te_nonchunk = "POST /api HTTP/1.1\r\nHost: local\r\nTransfer-Encoding: gzip\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)te_nonchunk, strlen(te_nonchunk), NULL) == K93_HTTP_ERR_SMUGGLING,
          "reject non-chunked Transfer-Encoding on request");

    k93_http_parser_reset(&p, true);
    const char *te_not_final = "POST /api HTTP/1.1\r\nHost: local\r\nTransfer-Encoding: chunked, identity\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)te_not_final, strlen(te_not_final), NULL) == K93_HTTP_ERR_SMUGGLING,
          "reject chunked not final Transfer-Encoding");

    k93_http_parser_reset(&p, true);
    const char *te_dup_chunk = "POST /api HTTP/1.1\r\nHost: local\r\nTransfer-Encoding: chunked, chunked\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)te_dup_chunk, strlen(te_dup_chunk), NULL) == K93_HTTP_ERR_SMUGGLING,
          "reject duplicate chunked Transfer-Encoding");

    /* Regression: 304 Not Modified with Content-Length completes immediately with 0 body */
    k93_http_parser_reset(&p, false);
    const char *resp_304 = "HTTP/1.1 304 Not Modified\r\nContent-Length: 9999\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)resp_304, strlen(resp_304), NULL) == K93_HTTP_OK &&
          p.msg.status_code == 304,
          "304 Not Modified with Content-Length completes immediately");

    /* Regression: chunked leading whitespace & bare-LF trailer & trailer cap */
    k93_http_parser_reset(&p, false);
    const char *chunk_ws = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n 5\r\nHello\r\n0\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)chunk_ws, strlen(chunk_ws), NULL) < 0,
          "reject leading whitespace in chunk hex size");

    k93_http_parser_reset(&p, false);
    const char *chunk_barelf_tr = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nX-Trailer: 1\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)chunk_barelf_tr, strlen(chunk_barelf_tr), NULL) < 0,
          "reject bare-LF chunked trailer");

    k93_http_parser_reset(&p, false);
    k93_http_parser_set_limits(&p, 128, 1024);
    const char *chunk_big_tr =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n"
        "X-T1: 0123456789012345678901234567890123456789\r\n"
        "X-T2: 0123456789012345678901234567890123456789\r\n"
        "X-T3: 0123456789012345678901234567890123456789\r\n"
        "X-T4: 0123456789012345678901234567890123456789\r\n\r\n";
    CHECK(k93_http_parser_feed(&p, (const uint8_t *)chunk_big_tr, strlen(chunk_big_tr), NULL) == K93_HTTP_ERR_HEADER_TOO_BIG,
          "enforce chunked trailer total byte cap");
    k93_http_parser_free(&p);

    /* Range parser */
    K93HTTPRange rng;
    CHECK(k93_http_parse_range("bytes=0-99", 1000, &rng) == K93_HTTP_OK && rng.start == 0 && rng.end == 99, "range 0-99");
    CHECK(k93_http_parse_range("bytes=900-", 1000, &rng) == K93_HTTP_OK && rng.start == 900 && rng.end == 999, "range 900-");
    CHECK(k93_http_parse_range("bytes=-50", 1000, &rng) == K93_HTTP_OK && rng.start == 950 && rng.end == 999, "range -50");

    /* URL parser & percent codec */
    K93URL u;
    CHECK(k93_url_parse("https://admin:pw@router.local:8443/rci/show?a=1#top", &u) == K93_HTTP_OK, "url parse https");
    CHECK(u.is_tls && u.port == 8443 && u.has_explicit_port, "url tls & port");
    CHECK(strcmp(u.host, "router.local") == 0 && strcmp(u.path, "/rci/show") == 0 && strcmp(u.query, "a=1") == 0, "url fields");
    CHECK(k93_url_parse("http://[::1]:8080/ipv6", &u) == K93_HTTP_OK && u.is_ipv6 && u.port == 8080 && strcmp(u.host, "::1") == 0,
          "url parse IPv6 literal");
    CHECK(k93_url_parse("http://127.0.0.1/a HTTP/1.1\r\nX: 1", &u) == K93_HTTP_ERR_SYNTAX,
          "url parse rejects space/CRLF injection");
    CHECK(k93_url_parse("http://127.0.0.1/a\x7f", &u) == K93_HTTP_ERR_SYNTAX,
          "url parse rejects DEL CTL");

    char uenc[128], udec[128];
    int elen = k93_url_encode("hello world/a+b?", 16, uenc, sizeof(uenc));
    CHECK(elen > 0 && strstr(uenc, "%20") != NULL && strstr(uenc, "%2F") != NULL, "url encode");
    int dlen = k93_url_decode(uenc, (size_t)elen, udec, sizeof(udec), false);
    CHECK(dlen == 16 && strcmp(udec, "hello world/a+b?") == 0, "url decode round-trip");

    /* Gzip decompression + zip-bomb cap */
    const char *plain_text = "K93ApplianceKit gzip payload repeated repeated repeated repeated repeated!";
    uint8_t gz[512];
    size_t gz_len = 0;
    CHECK(build_gzip_blob((const uint8_t *)plain_text, strlen(plain_text), gz, sizeof(gz), &gz_len) == 0, "build gzip test blob");
    uint8_t *unz = NULL;
    size_t unz_len = 0;
    CHECK(k93_http_decompress_gzip(gz, gz_len, 4096, &unz, &unz_len) == K93_HTTP_OK, "gzip decompress OK");
    CHECK(unz != NULL && unz_len == strlen(plain_text) && strcmp((const char *)unz, plain_text) == 0, "gzip payload exact");
    free(unz);
    unz = NULL;
    CHECK(k93_http_decompress_gzip(gz, gz_len, 16, &unz, &unz_len) == K93_HTTP_ERR_BOMB_LIMIT, "gzip bomb limit enforced");
    free(unz);
    unz = NULL;
    CHECK(k93_http_decompress_deflate(gz, gz_len, false, SIZE_MAX, &unz, &unz_len) == K93_HTTP_ERR_INVALID_ARG,
          "deflate rejects SIZE_MAX max_out_bytes wrap");

    /* Streaming multipart/form-data */
    char boundary[64];
    CHECK(k93_multipart_extract_boundary("multipart/form-data; boundary=\"----K93Bound\"", boundary, sizeof(boundary)) == K93_HTTP_OK, "extract boundary");
    CHECK(strcmp(boundary, "----K93Bound") == 0, "boundary value unquoted");

    const char *mp_body =
        "------K93Bound\r\n"
        "Content-Disposition: form-data; name=\"title\"\r\n\r\n"
        "Appliance\r\n"
        "------K93Bound\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"note.txt\"\r\n"
        "Content-Type: text/plain\r\n\r\n"
        "line1\r\nline2\r\n"
        "------K93Bound--\r\n";

    K93MultipartParser mp;
    MPCapture mcap;
    memset(&mcap, 0, sizeof(mcap));
    CHECK(k93_multipart_init(&mp, boundary, on_mp_begin, on_mp_data, on_mp_end, &mcap) == K93_HTTP_OK, "multipart init");
    size_t mp_len = strlen(mp_body);
    for (size_t off = 0; off < mp_len; off += 7) {
        size_t take = (mp_len - off < 7) ? (mp_len - off) : 7;
        int mrc = k93_multipart_feed(&mp, (const uint8_t *)(mp_body + off), take);
        CHECK(mrc == K93_HTTP_OK || mrc == K93_HTTP_INCOMPLETE, "multipart chunk feed");
    }
    CHECK(k93_multipart_finish(&mp) == K93_HTTP_OK, "multipart finish");
    CHECK(mcap.parts == 2 && mcap.ends == 2, "multipart 2 parts parsed");
    CHECK(strcmp(mcap.name[0], "title") == 0 && strcmp(mcap.body[0], "Appliance") == 0, "multipart part 0 exact");
    CHECK(strcmp(mcap.name[1], "file") == 0 && strcmp(mcap.filename[1], "note.txt") == 0 &&
          strcmp(mcap.ctype[1], "text/plain") == 0 && strcmp(mcap.body[1], "line1\r\nline2") == 0,
          "multipart part 1 exact including full last header line Content-Type");
    k93_multipart_free(&mp);

    /* Regression: headerless multipart part */
    const char *mp_hdrless = "------K93Bound\r\n\r\nrawbody\r\n------K93Bound--\r\n";
    memset(&mcap, 0, sizeof(mcap));
    CHECK(k93_multipart_init(&mp, boundary, on_mp_begin, on_mp_data, on_mp_end, &mcap) == K93_HTTP_OK, "multipart headerless init");
    CHECK(k93_multipart_feed(&mp, (const uint8_t *)mp_hdrless, strlen(mp_hdrless)) == K93_HTTP_OK, "multipart headerless feed");
    CHECK(k93_multipart_finish(&mp) == K93_HTTP_OK && mcap.parts == 1 && strcmp(mcap.body[0], "rawbody") == 0,
          "multipart headerless part parsed cleanly");
    k93_multipart_free(&mp);

    /* Basic & Digest Auth */
    char auth[512];
    CHECK(k93_http_build_basic_auth("Aladdin", "open sesame", auth, sizeof(auth)) == K93_HTTP_OK, "build basic auth");
    CHECK(strcmp(auth, "Basic QWxhZGRpbjpvcGVuIHNlc2FtZQ==") == 0, "basic auth RFC vector");
    CHECK(k93_http_build_basic_auth("bad:user", "pw", auth, sizeof(auth)) == K93_HTTP_ERR_INVALID_ARG,
          "basic auth rejects ':' in username");

    K93DigestChallenge ch;
    const char *www_auth =
        "Digest realm=\"testrealm@host.com\", qop=\"auth,auth-int\", "
        "nonce=\"dcd98b7102dd2f0e8b11d0f600bfb0c093\", opaque=\"5ccc069c403ebaf9f0171e9517f40e41\"";
    CHECK(k93_http_parse_digest_challenge(www_auth, &ch) == K93_HTTP_OK, "parse digest challenge");
    CHECK(strcmp(ch.realm, "testrealm@host.com") == 0 && strcmp(ch.nonce, "dcd98b7102dd2f0e8b11d0f600bfb0c093") == 0, "digest fields");
    CHECK(k93_http_build_digest_auth(&ch, "GET", "/dir/index.html", "Mufasa", "Circle Of Life", "0a4f113b", 1, auth, sizeof(auth)) == K93_HTTP_OK,
          "build digest auth");
    CHECK(strstr(auth, "response=\"6629fae49393a05397450978507c4ef1\"") != NULL, "digest RFC 2617 exact response");

    /* Regression: Digest SHA-256, quote escaping, unknown alg rejection, CRLF rejection, CSPRNG cnonce */
    char auth_r1[512], auth_r2[512];
    CHECK(k93_http_build_digest_auth(&ch, "GET", "/dir/index.html", "Mufasa", "Circle Of Life", NULL, 1, auth_r1, sizeof(auth_r1)) == K93_HTTP_OK &&
          k93_http_build_digest_auth(&ch, "GET", "/dir/index.html", "Mufasa", "Circle Of Life", NULL, 1, auth_r2, sizeof(auth_r2)) == K93_HTTP_OK &&
          strcmp(auth_r1, auth_r2) != 0,
          "digest generates random CSPRNG cnonce when omitted");
    CHECK(k93_http_build_digest_auth(&ch, "GET", "/dir/index.html", "user\"\\quote", "pw", "0a4f113b", 1, auth, sizeof(auth)) == K93_HTTP_OK &&
          strstr(auth, "username=\"user\\\"\\\\quote\"") != NULL,
          "digest escapes quotes and backslashes in quoted-strings");
    CHECK(k93_http_build_digest_auth(&ch, "GET", "/dir/index.html", "bad\r\nuser", "pw", "0a4f113b", 1, auth, sizeof(auth)) == K93_HTTP_ERR_INVALID_ARG,
          "digest rejects CRLF in username");

    K93DigestChallenge ch_bad_alg;
    CHECK(k93_http_parse_digest_challenge("Digest realm=\"r\", nonce=\"n\", algorithm=SHA-512-256", &ch_bad_alg) == K93_HTTP_OK, "parse unknown alg");
    CHECK(k93_http_build_digest_auth(&ch_bad_alg, "GET", "/", "u", "p", "1234", 1, auth, sizeof(auth)) == K93_HTTP_ERR_SYNTAX,
          "digest rejects unknown algorithm instead of downgrading to MD5");

    K93DigestChallenge ch_sha256;
    CHECK(k93_http_parse_digest_challenge("Digest realm=\"r\", nonce=\"n\", qop=\"auth\", algorithm=SHA-256", &ch_sha256) == K93_HTTP_OK, "parse SHA-256 challenge");
    CHECK(k93_http_build_digest_auth(&ch_sha256, "GET", "/", "u", "p", "1234", 1, auth, sizeof(auth)) == K93_HTTP_OK &&
          strstr(auth, "algorithm=SHA-256") != NULL,
          "digest builds SHA-256 response cleanly");
}

/* =========================================================================
 * 3. K93SSEParser
 * ========================================================================= */

typedef struct SSECapture {
    int count;
    int comments;
    char events[8][64];
    char data[8][256];
    char ids[8][64];
    int64_t retries[8];
} SSECapture;

static int on_sse_event(const K93SSEEvent *ev, void *ctx) {
    SSECapture *c = (SSECapture *)ctx;
    if (c->count < 8) {
        snprintf(c->events[c->count], sizeof(c->events[c->count]), "%s", ev->event);
        snprintf(c->data[c->count], sizeof(c->data[c->count]), "%s", ev->data);
        snprintf(c->ids[c->count], sizeof(c->ids[c->count]), "%s", ev->id);
        c->retries[c->count] = ev->retry_ms;
    }
    c->count++;
    return 0;
}

static int on_sse_comment(const char *comment, size_t len, void *ctx) {
    (void)comment;
    (void)len;
    SSECapture *c = (SSECapture *)ctx;
    c->comments++;
    return 0;
}

static void test_sse_parser(void) {
    K93SSEParser p;
    SSECapture cap;
    memset(&cap, 0, sizeof(cap));
    CHECK(k93_sse_init(&p, 128, on_sse_event, &cap) == K93_SSE_OK, "sse init 128B cap");
    k93_sse_set_comment_cb(&p, on_sse_comment);

    const char *stream =
        ": keepalive\r\n"
        "event: content_block_delta\r\n"
        "id: 42\r\n"
        "retry: 2500\r\n"
        "data: line one\r\n"
        "data: line two\r\n"
        "\r\n"
        "event: future_unknown_event\n"
        "data: {\"ok\":true}\n"
        "\n";

    size_t len = strlen(stream);
    for (size_t off = 0; off < len; off += 3) {
        size_t take = (len - off < 3) ? (len - off) : 3;
        CHECK(k93_sse_feed(&p, (const uint8_t *)(stream + off), take) == K93_SSE_OK, "sse 3-byte chunk feed");
    }
    CHECK(k93_sse_finish(&p) == K93_SSE_OK, "sse finish");
    CHECK(cap.comments == 1, "sse comment callback invoked");
    CHECK(cap.count == 2, "sse 2 events dispatched");
    CHECK(strcmp(cap.events[0], "content_block_delta") == 0, "sse event 0 name");
    CHECK(strcmp(cap.data[0], "line one\nline two") == 0, "sse multi-line data concat");
    CHECK(strcmp(cap.ids[0], "42") == 0 && cap.retries[0] == 2500, "sse id & retry");
    CHECK(strcmp(cap.events[1], "future_unknown_event") == 0 && strcmp(cap.data[1], "{\"ok\":true}") == 0, "sse unknown event pass-through");
    CHECK(strcmp(k93_sse_last_id(&p), "42") == 0, "sse remembers last_id");
    CHECK(k93_sse_retry_ms(&p) == 2500, "sse remembers retry_ms");

    /* Regression: standalone retry directive without data persists via k93_sse_retry_ms */
    const char *standalone_retry = "retry: 3500\n\n";
    CHECK(k93_sse_feed(&p, (const uint8_t *)standalone_retry, strlen(standalone_retry)) == K93_SSE_OK &&
          k93_sse_retry_ms(&p) == 3500,
          "sse preserves standalone retry directive");

    /* Max event size cap */
    k93_sse_reset(&p);
    char big[256];
    memset(big, 'A', sizeof(big));
    memcpy(big, "data: ", 6);
    big[254] = '\n';
    big[255] = '\n';
    CHECK(k93_sse_feed(&p, (const uint8_t *)big, sizeof(big)) == K93_SSE_ERR_TOO_LARGE, "sse enforces max_event_bytes cap");
    k93_sse_free(&p);
}

/* =========================================================================
 * 4. WebSocket & MQTT Pure Codecs + Wildcard Matcher
 * ========================================================================= */

static void test_ws_and_mqtt_codecs(void) {
    char accept[32];
    CHECK(k93_ws_compute_accept_key("dGhlIHNhbXBsZSBub25jZQ==", accept) == K93_WS_OK, "ws accept compute");
    CHECK(strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0, "ws accept RFC 6455 exact");

    uint8_t payload[200];
    for (int i = 0; i < 200; i++) payload[i] = (uint8_t)(i ^ 0x5A);
    const uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};
    uint8_t frame[256];
    size_t flen = 0;
    CHECK(k93_ws_encode_frame(K93_WS_OP_BINARY, true, true, mask, payload, sizeof(payload), frame, sizeof(frame), &flen) == K93_WS_OK,
          "ws encode 200B masked frame");
    K93WSFrameHeader hdr;
    int hlen = k93_ws_decode_frame_header(frame, flen, &hdr);
    CHECK(hlen > 0 && hdr.fin && hdr.masked && hdr.opcode == K93_WS_OP_BINARY && hdr.payload_len == 200, "ws decode header");
    k93_ws_mask_payload(frame + hlen, (size_t)hdr.payload_len, hdr.mask_key);
    CHECK(memcmp(frame + hlen, payload, sizeof(payload)) == 0, "ws unmask round-trip exact");

    /* Regression: WS non-minimal extended lengths & 64-bit MSB bit rejected */
    const uint8_t ws_nonmin16[4] = { 0x82u, 126u, 0x00u, 10u };
    CHECK(k93_ws_decode_frame_header(ws_nonmin16, sizeof(ws_nonmin16), &hdr) == K93_WS_ERR_PROTOCOL,
          "ws rejects non-minimal 16-bit length");
    const uint8_t ws_nonmin64[10] = { 0x82u, 127u, 0, 0, 0, 0, 0, 0, 0x01u, 0x00u };
    CHECK(k93_ws_decode_frame_header(ws_nonmin64, sizeof(ws_nonmin64), &hdr) == K93_WS_ERR_PROTOCOL,
          "ws rejects non-minimal 64-bit length");
    const uint8_t ws_msb64[10] = { 0x82u, 127u, 0x80u, 0, 0, 0, 0, 0, 0, 1 };
    CHECK(k93_ws_decode_frame_header(ws_msb64, sizeof(ws_msb64), &hdr) == K93_WS_ERR_PROTOCOL,
          "ws rejects 64-bit length with MSB set");

    /* MQTT wildcards */
    CHECK(k93_mqtt_topic_matches("home/+/temp", "home/living/temp") == true, "mqtt + match");
    CHECK(k93_mqtt_topic_matches("home/+/temp", "home/living/a/temp") == false, "mqtt + single level only");
    CHECK(k93_mqtt_topic_matches("home/#", "home/living/temp/c") == true, "mqtt # multi-level");
    CHECK(k93_mqtt_topic_matches("home/#", "home") == true, "mqtt # matches parent level");
    CHECK(k93_mqtt_topic_matches("#", "$SYS/broker/uptime") == false, "mqtt # ignores $SYS");
    CHECK(k93_mqtt_topic_matches("$SYS/#", "$SYS/broker/uptime") == true, "mqtt explicit $SYS/# matches");

    /* MQTT variable-length integer codec */
    const uint32_t rem_vals[6] = {0, 127, 128, 16383, 16384, 268435455u};
    for (int i = 0; i < 6; i++) {
        uint8_t enc[4];
        int n = k93_mqtt_encode_rem_len(rem_vals[i], enc);
        uint32_t dec = 0;
        size_t cons = 0;
        CHECK(n > 0 && k93_mqtt_decode_rem_len(enc, (size_t)n, &dec, &cons) == K93_MQTT_OK && dec == rem_vals[i] && cons == (size_t)n,
              "mqtt rem_len round-trip");
    }

    /* MQTT packet codec round-trips */
    K93MQTTConnectOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.client_id = "k93-ipad2";
    opts.username = "kiosk";
    opts.password = "secret";
    opts.keepalive_sec = 60;
    opts.clean_session = true;
    opts.will_topic = "k93/lwt";
    opts.will_payload = (const uint8_t *)"offline";
    opts.will_payload_len = 7;
    opts.will_qos = 1;
    opts.will_retain = true;

    uint8_t pkt[256];
    int plen = k93_mqtt_encode_connect(&opts, pkt, sizeof(pkt));
    CHECK(plen > 20 && (pkt[0] >> 4) == K93_MQTT_PKT_CONNECT, "mqtt encode CONNECT with LWT");

    const uint8_t connack_raw[4] = {0x20, 0x02, 0x01, 0x00};
    K93MQTTConnack ack;
    CHECK(k93_mqtt_decode_connack(connack_raw, 4, &ack) == K93_MQTT_OK && ack.session_present && ack.return_code == 0, "mqtt decode CONNACK");

    plen = k93_mqtt_encode_publish("home/bat", (const uint8_t *)"78%", 3, 1, true, false, 123, pkt, sizeof(pkt));
    CHECK(plen > 0, "mqtt encode PUBLISH QoS 1");
    K93MQTTPublishView pv;
    CHECK(k93_mqtt_decode_publish(pkt, (size_t)plen, &pv) == K93_MQTT_OK, "mqtt decode PUBLISH QoS 1");
    CHECK(pv.qos == 1 && pv.retain && pv.packet_id == 123 && pv.topic_len == 8 && memcmp(pv.topic, "home/bat", 8) == 0 &&
          pv.payload_len == 3 && memcmp(pv.payload, "78%", 3) == 0, "mqtt PUBLISH fields exact");

    plen = k93_mqtt_encode_puback(123, pkt, sizeof(pkt));
    uint16_t pid = 0;
    CHECK(plen == 4 && k93_mqtt_decode_puback(pkt, 4, &pid) == K93_MQTT_OK && pid == 123, "mqtt PUBACK round-trip");

    plen = k93_mqtt_encode_subscribe(9, "home/#", 1, pkt, sizeof(pkt));
    CHECK(plen > 0 && (pkt[0] >> 4) == K93_MQTT_PKT_SUBSCRIBE, "mqtt encode SUBSCRIBE");
    const uint8_t suback_raw[5] = {0x90, 0x03, 0x00, 0x09, 0x01};
    uint8_t granted = 0xFF;
    CHECK(k93_mqtt_decode_suback(suback_raw, 5, &pid, &granted) == K93_MQTT_OK && pid == 9 && granted == 1, "mqtt decode SUBACK");

    /* Regression: MQTT malformed varint, NULL LWT payload, wildcard/NUL PUBLISH, packet_id==0 */
    const uint8_t bad_varint[5] = { 0x80u, 0x80u, 0x80u, 0x80u, 0x01u };
    uint32_t bad_dec = 0;
    size_t bad_cons = 0;
    CHECK(k93_mqtt_decode_rem_len(bad_varint, sizeof(bad_varint), &bad_dec, &bad_cons) == K93_MQTT_ERR_PROTOCOL,
          "mqtt rejects 5-byte malformed varint");

    K93MQTTConnectOptions bad_lwt = opts;
    bad_lwt.will_payload = NULL;
    bad_lwt.will_payload_len = 5;
    CHECK(k93_mqtt_encode_connect(&bad_lwt, pkt, sizeof(pkt)) == K93_MQTT_ERR_INVALID_ARG,
          "mqtt encode_connect rejects NULL will_payload with non-zero length");

    CHECK(k93_mqtt_encode_publish("home/+/temp", (const uint8_t *)"1", 1, 0, false, false, 0, pkt, sizeof(pkt)) == K93_MQTT_ERR_INVALID_ARG,
          "mqtt encode_publish rejects wildcard '+' in topic");

    /* Craft raw PUBLISH with embedded NUL in topic */
    const uint8_t nul_pub[9] = { 0x30u, 0x07u, 0x00u, 0x04u, 'a', 0x00u, 'b', 'c', '!' };
    CHECK(k93_mqtt_decode_publish(nul_pub, sizeof(nul_pub), &pv) == K93_MQTT_ERR_PROTOCOL,
          "mqtt decode_publish rejects embedded NUL in topic");
    /* Craft raw QoS 1 PUBLISH with packet_id == 0 */
    const uint8_t pid0_pub[8] = { 0x32u, 0x06u, 0x00u, 0x02u, 'a', 'b', 0x00u, 0x00u };
    CHECK(k93_mqtt_decode_publish(pid0_pub, sizeof(pid0_pub), &pv) == K93_MQTT_ERR_PROTOCOL,
          "mqtt decode_publish rejects qos=1 packet_id=0");
    /* Craft raw PUBLISH with trailing bytes beyond rem_len */
    const uint8_t trail_pub[7] = { 0x30u, 0x04u, 0x00u, 0x02u, 'a', 'b', 0xFFu };
    CHECK(k93_mqtt_decode_publish(trail_pub, sizeof(trail_pub), &pv) == K93_MQTT_ERR_PROTOCOL,
          "mqtt decode_publish rejects trailing bytes");
}

/* =========================================================================
 * 5. Live 127.0.0.1 Loopback: K93LANServer (HTTP + SSE + WS + Proxy + Traversal)
 * ========================================================================= */

static void route_health(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)req;
    (void)ctx;
    k93_server_send_json(res, 200, "{\"status\":\"ok\",\"kit\":\"k93\"}");
}

static void route_echo(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)ctx;
    k93_server_send_response(res, 200, "application/octet-stream", NULL, req->body, req->body_len);
}

static void route_sse(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)req;
    (void)ctx;
    if (k93_server_begin_sse(res, NULL) == K93_SERVER_OK) {
        k93_server_send_sse_event(res, "token", "1", "hello");
        k93_server_send_sse_event(res, "token", "2", "world");
    }
}

typedef struct ProxyCtx {
    uint16_t port;
} ProxyCtx;

static void route_proxy(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    ProxyCtx *pc = (ProxyCtx *)ctx;
    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/health", (unsigned)pc->port);
    K93TLSStreamConfig tcfg;
    k93_tls_config_init(&tcfg, false);
    tcfg.timeout_ms = 5000;
    k93_server_proxy_to_tls(res, req, url, &tcfg);
}

static void route_echo_range(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)ctx;
    const char *rng = k93_http_get_header(req->http, "range");
    if (rng && strcmp(rng, "bytes=0-3") == 0 && req->body_len == 4 && memcmp(req->body, "BODY", 4) == 0) {
        k93_server_send_text(res, 200, "RANGE-BODY-OK");
    } else {
        k93_server_send_text(res, 400, "MISMATCH");
    }
}

static void route_proxy_range_echo(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    ProxyCtx *pc = (ProxyCtx *)ctx;
    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/echo-range", (unsigned)pc->port);
    K93TLSStreamConfig tcfg;
    k93_tls_config_init(&tcfg, false);
    tcfg.timeout_ms = 5000;
    k93_server_proxy_to_tls(res, req, url, &tcfg);
}

static void route_long_ct(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)req;
    (void)ctx;
    char raw[2300];
    int p = snprintf(raw, sizeof(raw), "HTTP/1.1 200 OK\r\nContent-Type: text/plain; pad=");
    if (p > 0 && (size_t)p + 1850u < sizeof(raw)) {
        memset(raw + p, 'A', 1800u);
        p += 1800;
        int t = snprintf(raw + p, sizeof(raw) - (size_t)p, "\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK");
        if (t > 0) {
            res->headers_sent = true;
            res->status_code = 200;
            k93_stream_write_all(res->stream, raw, (size_t)(p + t));
        }
    }
}

static void route_proxy_long_ct(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    ProxyCtx *pc = (ProxyCtx *)ctx;
    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/long-ct", (unsigned)pc->port);
    K93TLSStreamConfig tcfg;
    k93_tls_config_init(&tcfg, false);
    tcfg.timeout_ms = 5000;
    k93_server_proxy_to_tls(res, req, url, &tcfg);
}

static void route_sse_hold(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)req;
    (void)ctx;
    if (k93_server_begin_sse(res, NULL) != K93_SERVER_OK) return;
    if (k93_server_send_sse_event(res, "hold", "1", "ready") != K93_SERVER_OK) return;
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 25000000L; /* 25 ms */
    for (int i = 0; i < 200; i++) {
        nanosleep(&ts, NULL);
        if (k93_server_send_sse_event(res, "ping", NULL, "tick") != K93_SERVER_OK) {
            break;
        }
    }
}

static void route_ws_echo(const K93ServerRequest *req, K93WebSocket *ws, void *ctx) {
    (void)req;
    (void)ctx;
    for (int i = 0; i < 16; i++) {
        K93WSMessage msg;
        int rc = k93_ws_recv_message(ws, &msg);
        if (rc != K93_WS_OK) break;
        if (msg.opcode == K93_WS_OP_CLOSE) {
            k93_ws_send_close(ws, 1000, "bye");
            k93_ws_message_free(&msg);
            break;
        }
        if (msg.opcode == K93_WS_OP_TEXT) {
            k93_ws_send_text(ws, (const char *)msg.data, msg.len);
        } else if (msg.opcode == K93_WS_OP_BINARY) {
            k93_ws_send_binary(ws, msg.data, msg.len);
        }
        k93_ws_message_free(&msg);
    }
}

static int loopback_http_exchange(uint16_t port, const char *raw_req, int *out_status, BufAccum *out_body) {
    K93TLSStreamConfig cfg;
    k93_tls_config_init(&cfg, false);
    cfg.timeout_ms = 5000;
    K93TLSStream *s = NULL;
    if (k93_stream_connect("127.0.0.1", port, &cfg, &s) != K93_STREAM_OK) return -1;
    if (k93_stream_write_all(s, raw_req, strlen(raw_req)) != K93_STREAM_OK) {
        k93_stream_close(s);
        return -1;
    }
    K93HTTPParser p;
    memset(out_body, 0, sizeof(*out_body));
    k93_http_parser_init(&p, false, on_http_body, out_body);
    uint8_t buf[1024];
    int status = K93_HTTP_INCOMPLETE;
    for (;;) {
        ssize_t n = k93_stream_read(s, buf, sizeof(buf));
        if (n < 0) break;
        if (n == 0) {
            status = k93_http_parser_finish_eof(&p);
            break;
        }
        status = k93_http_parser_feed(&p, buf, (size_t)n, NULL);
        if (status != K93_HTTP_INCOMPLETE) break;
    }
    *out_status = p.msg.status_code;
    k93_http_parser_free(&p);
    k93_stream_close(s);
    return (status == K93_HTTP_OK) ? 0 : -1;
}

static void test_lan_server_loopback(void) {
    /* Pure path sanitizer checks */
    char clean[256];
    CHECK(k93_url_sanitize_path("/a/./b//c", clean, sizeof(clean)) == K93_SERVER_OK && strcmp(clean, "/a/b/c") == 0,
          "sanitize collapses . and //");
    CHECK(k93_url_sanitize_path("/../etc/passwd", clean, sizeof(clean)) == K93_SERVER_ERR_PATH_REJECTED, "reject /../");
    CHECK(k93_url_sanitize_path("/%2e%2e/etc/passwd", clean, sizeof(clean)) == K93_SERVER_ERR_PATH_REJECTED, "reject %2e%2e");
    CHECK(k93_url_sanitize_path("/%252e%252e/secret", clean, sizeof(clean)) == K93_SERVER_ERR_PATH_REJECTED, "reject double-encoded traversal");
    CHECK(k93_url_sanitize_path("/foo\\bar", clean, sizeof(clean)) == K93_SERVER_ERR_PATH_REJECTED, "reject backslash");
    CHECK(k93_url_sanitize_path("/foo%5cbar", clean, sizeof(clean)) == K93_SERVER_ERR_PATH_REJECTED, "reject %5c backslash");
    CHECK(k93_url_sanitize_path("/foo%00bar", clean, sizeof(clean)) == K93_SERVER_ERR_PATH_REJECTED, "reject %00 NUL");

    /* Regression: oversized bearer_token (>= 256B) rejected by k93_server_create */
    char huge_tok[300];
    memset(huge_tok, 'T', sizeof(huge_tok) - 1u);
    huge_tok[sizeof(huge_tok) - 1u] = '\0';
    K93LANServerConfig bad_scfg;
    k93_server_config_init(&bad_scfg, 0);
    bad_scfg.bearer_token = huge_tok;
    CHECK(k93_server_create(&bad_scfg) == NULL, "server_create rejects oversized bearer_token");

    /* Regression: Bearer auth enforcement (401 on missing/wrong, 200 on case-insensitive scheme) */
    K93LANServerConfig auth_scfg;
    k93_server_config_init(&auth_scfg, 0);
    auth_scfg.bind_address = "127.0.0.1";
    auth_scfg.conn_timeout_ms = 3000;
    auth_scfg.bearer_token = "k93-secret-token";
    K93LANServer *auth_srv = k93_server_create(&auth_scfg);
    CHECK(auth_srv != NULL, "auth server create");
    if (auth_srv) {
        k93_server_add_route(auth_srv, "GET", "/health", route_health, NULL);
        if (k93_server_start(auth_srv) == K93_SERVER_OK) {
            uint16_t aport = k93_server_bound_port(auth_srv);
            BufAccum abody;
            int acode = 0;
            CHECK(loopback_http_exchange(aport, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", &acode, &abody) == 0 && acode == 401,
                  "bearer auth rejects missing token with 401");
            CHECK(loopback_http_exchange(aport, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: BEARER k93-secret-token\r\nConnection: close\r\n\r\n", &acode, &abody) == 0 && acode == 200,
                  "bearer auth accepts case-insensitive BEARER scheme with valid token");
        }
        k93_server_stop(auth_srv);
        k93_server_destroy(auth_srv);
    }

    /* Start K93LANServer on 127.0.0.1:0 */
    K93LANServerConfig scfg;
    k93_server_config_init(&scfg, 0);
    scfg.bind_address = "127.0.0.1";
    scfg.conn_timeout_ms = 5000;
    K93LANServer *srv = k93_server_create(&scfg);
    CHECK(srv != NULL, "server create");
    if (!srv) return;

    ProxyCtx pctx = {0};
    CHECK(k93_server_add_route(srv, "GET", "/health", route_health, NULL) == K93_SERVER_OK, "add /health route");
    CHECK(k93_server_add_route(srv, "POST", "/echo", route_echo, NULL) == K93_SERVER_OK, "add /echo route");
    CHECK(k93_server_add_route(srv, "GET", "/events", route_sse, NULL) == K93_SERVER_OK, "add /events SSE route");
    CHECK(k93_server_add_route(srv, "GET", "/proxy", route_proxy, &pctx) == K93_SERVER_OK, "add /proxy route");
    CHECK(k93_server_add_route(srv, "POST", "/echo-range", route_echo_range, NULL) == K93_SERVER_OK, "add /echo-range route");
    CHECK(k93_server_add_route(srv, "POST", "/proxy-range", route_proxy_range_echo, &pctx) == K93_SERVER_OK, "add /proxy-range route");
    CHECK(k93_server_add_route(srv, "GET", "/long-ct", route_long_ct, NULL) == K93_SERVER_OK, "add /long-ct route");
    CHECK(k93_server_add_route(srv, "GET", "/proxy-long-ct", route_proxy_long_ct, &pctx) == K93_SERVER_OK, "add /proxy-long-ct route");
    CHECK(k93_server_add_route(srv, "GET", "/sse-hold", route_sse_hold, NULL) == K93_SERVER_OK, "add /sse-hold route");
    CHECK(k93_server_add_ws_route(srv, "/ws", route_ws_echo, NULL) == K93_SERVER_OK, "add /ws route");
    CHECK(k93_server_start(srv) == K93_SERVER_OK, "server start");

    uint16_t port = k93_server_bound_port(srv);
    pctx.port = port;
    CHECK(port > 0, "server bound ephemeral port");

    /* 1. Live HTTP GET /health */
    BufAccum body;
    int http_code = 0;
    CHECK(loopback_http_exchange(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", &http_code, &body) == 0,
          "loopback GET /health");
    CHECK(http_code == 200 && body.len > 0 && strstr((const char *)body.data, "\"kit\":\"k93\"") != NULL, "GET /health JSON body");

    /* 2. Live HTTP POST /echo */
    CHECK(loopback_http_exchange(port,
        "POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 11\r\nConnection: close\r\n\r\nhello-k93!!",
        &http_code, &body) == 0, "loopback POST /echo");
    CHECK(http_code == 200 && body.len == 11 && memcmp(body.data, "hello-k93!!", 11) == 0, "POST /echo round-trip");

    /* 3. Live Path Traversal Rejection (exact 400) + #fragment strip */
    CHECK(loopback_http_exchange(port, "GET /%2e%2e/etc/passwd HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
        &http_code, &body) == 0, "loopback traversal request completed");
    CHECK(http_code == 400, "server rejects path traversal with exact HTTP 400");

    CHECK(loopback_http_exchange(port, "GET /health#section HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
        &http_code, &body) == 0 && http_code == 200, "server strips #fragment from target");

    /* 4. Live Loopback Proxy Route + Range+Body + >1KB Content-Type Stack-Overread Regression */
    CHECK(loopback_http_exchange(port, "GET /proxy HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
        &http_code, &body) == 0, "loopback GET /proxy");
    CHECK(http_code == 200 && strstr((const char *)body.data, "\"status\":\"ok\"") != NULL, "proxy forwards upstream JSON");

    CHECK(loopback_http_exchange(port,
        "POST /proxy-range HTTP/1.1\r\nHost: 127.0.0.1\r\nRange: bytes=0-3\r\nContent-Length: 4\r\nConnection: close\r\n\r\nBODY",
        &http_code, &body) == 0 && http_code == 200 && body.len == 13 && memcmp(body.data, "RANGE-BODY-OK", 13) == 0,
        "proxy forwards both Range and Content-Length without smuggling");

    CHECK(loopback_http_exchange(port, "GET /proxy-long-ct HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
        &http_code, &body) == 0 && http_code == 200 && body.len == 2 && memcmp(body.data, "OK", 2) == 0,
        "proxy safely handles >1KB upstream Content-Type without stack over-read");

    /* 5. Live Loopback SSE Stream */
    CHECK(loopback_http_exchange(port, "GET /events HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n",
        &http_code, &body) == 0, "loopback GET /events SSE");
    CHECK(http_code == 200, "SSE HTTP 200");
    K93SSEParser ssep;
    SSECapture scap;
    memset(&scap, 0, sizeof(scap));
    k93_sse_init(&ssep, 4096, on_sse_event, &scap);
    CHECK(k93_sse_feed(&ssep, body.data, body.len) == K93_SSE_OK, "feed live SSE response");
    CHECK(scap.count == 2 && strcmp(scap.data[0], "hello") == 0 && strcmp(scap.data[1], "world") == 0, "live SSE events exact");
    k93_sse_free(&ssep);

    /* 6. Live Loopback WebSocket (Text + Binary + Fragmented + Ping/Pong + Close) */
    char ws_url[128];
    snprintf(ws_url, sizeof(ws_url), "ws://127.0.0.1:%u/ws", (unsigned)port);
    K93TLSStreamConfig wscfg;
    k93_tls_config_init(&wscfg, false);
    wscfg.timeout_ms = 5000;
    K93WebSocket ws;
    CHECK(k93_ws_connect(&ws, ws_url, &wscfg, NULL, 65536) == K93_WS_OK, "live WS connect");

    CHECK(k93_ws_send_text(&ws, "ping-k93", 8) == K93_WS_OK, "live WS send text");
    K93WSMessage rmsg;
    CHECK(k93_ws_recv_message(&ws, &rmsg) == K93_WS_OK && rmsg.opcode == K93_WS_OP_TEXT &&
          rmsg.len == 8 && memcmp(rmsg.data, "ping-k93", 8) == 0, "live WS echo text");
    k93_ws_message_free(&rmsg);

    /* Fragmented 2-frame message reassembly WITH interleaved unsolicited PONG (RFC 6455 §5.4) */
    CHECK(k93_ws_send_frame(&ws, K93_WS_OP_TEXT, false, (const uint8_t *)"frag-", 5) == K93_WS_OK, "live WS send frag 1");
    CHECK(k93_ws_send_frame(&ws, K93_WS_OP_PONG, true, (const uint8_t *)"hb", 2) == K93_WS_OK, "live WS send interleaved PONG");
    CHECK(k93_ws_send_frame(&ws, K93_WS_OP_CONT, true, (const uint8_t *)"joined", 6) == K93_WS_OK, "live WS send frag 2");
    CHECK(k93_ws_recv_message(&ws, &rmsg) == K93_WS_OK && rmsg.opcode == K93_WS_OP_TEXT &&
          rmsg.len == 11 && memcmp(rmsg.data, "frag-joined", 11) == 0, "live WS fragmented reassembly survives interleaved PONG");
    k93_ws_message_free(&rmsg);

    const uint8_t bin_msg[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    CHECK(k93_ws_send_binary(&ws, bin_msg, 4) == K93_WS_OK, "live WS send binary");
    CHECK(k93_ws_recv_message(&ws, &rmsg) == K93_WS_OK && rmsg.opcode == K93_WS_OP_BINARY &&
          rmsg.len == 4 && memcmp(rmsg.data, bin_msg, 4) == 0, "live WS echo binary");
    k93_ws_message_free(&rmsg);

    k93_ws_send_close(&ws, 1000, "done");
    k93_ws_close(&ws);

    /* Regression: k93_server_stop() must promptly unblock active SSE clients via shutdown() */
    K93TLSStreamConfig sse_cfg;
    k93_tls_config_init(&sse_cfg, false);
    sse_cfg.timeout_ms = 5000;
    K93TLSStream *sse_cli = NULL;
    CHECK(k93_stream_connect("127.0.0.1", port, &sse_cfg, &sse_cli) == K93_STREAM_OK, "connect active SSE client");
    if (sse_cli) {
        const char *sse_req = "GET /sse-hold HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
        k93_stream_write_all(sse_cli, sse_req, strlen(sse_req));
        uint8_t first_chunk[256];
        ssize_t got = k93_stream_read(sse_cli, first_chunk, sizeof(first_chunk));
        CHECK(got > 0, "active SSE client received initial response");
    }

    k93_server_stop(srv);
    if (sse_cli) k93_stream_close(sse_cli);
    k93_server_destroy(srv);
}

/* =========================================================================
 * 6. Live 127.0.0.1 Loopback MQTT 3.1.1 Broker Thread + K93MQTTClient
 * ========================================================================= */

typedef struct MockMQTTBroker {
    int listen_fd;
    int got_connect;
    int got_subscribe;
    int got_puback;
    int got_pub_qos0;
    int got_pub_qos1;
    int got_ping;
    int got_disconnect;
} MockMQTTBroker;

static int read_exact_fd(int fd, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int read_mqtt_pkt_fd(int fd, uint8_t *buf, size_t cap, size_t *out_len) {
    if (read_exact_fd(fd, buf, 1) != 0) return -1;
    uint32_t mult = 1, rem = 0;
    size_t idx = 1;
    for (int i = 0; i < 4; i++) {
        uint8_t b = 0;
        if (read_exact_fd(fd, &b, 1) != 0) return -1;
        buf[idx++] = b;
        rem += (uint32_t)(b & 0x7Fu) * mult;
        if ((b & 0x80u) == 0) break;
        mult *= 128u;
    }
    if (idx + rem > cap) return -1;
    if (rem > 0 && read_exact_fd(fd, buf + idx, rem) != 0) return -1;
    *out_len = idx + rem;
    return 0;
}

static void *mock_mqtt_broker_thread(void *arg) {
    MockMQTTBroker *b = (MockMQTTBroker *)arg;
    int cfd = accept(b->listen_fd, NULL, NULL);
    if (cfd < 0) return NULL;
    struct timeval tv = {5, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    uint8_t pkt[512];
    size_t plen = 0;
    while (read_mqtt_pkt_fd(cfd, pkt, sizeof(pkt), &plen) == 0) {
        uint8_t ptype = (uint8_t)(pkt[0] >> 4);
        if (ptype == K93_MQTT_PKT_CONNECT) {
            b->got_connect = 1;
            const uint8_t connack[4] = {0x20, 0x02, 0x00, 0x00};
            if (send(cfd, connack, 4, 0) != 4) break;
        } else if (ptype == K93_MQTT_PKT_SUBSCRIBE) {
            b->got_subscribe = 1;
            /* packet_id is at offset 2..3 for small remaining length */
            uint8_t suback[5] = {0x90, 0x03, pkt[2], pkt[3], 0x01};
            if (send(cfd, suback, 5, 0) != 5) break;
            /* Push a QoS 1 PUBLISH down to the client */
            uint8_t pub[128];
            int pub_len = k93_mqtt_encode_publish("k93/status", (const uint8_t *)"ready", 5, 1, false, false, 7, pub, sizeof(pub));
            if (pub_len > 0 && send(cfd, pub, (size_t)pub_len, 0) != pub_len) break;
        } else if (ptype == K93_MQTT_PKT_PUBACK) {
            uint16_t pid = 0;
            if (k93_mqtt_decode_puback(pkt, plen, &pid) == K93_MQTT_OK && pid == 7) {
                b->got_puback = 1;
            }
        } else if (ptype == K93_MQTT_PKT_PUBLISH) {
            K93MQTTPublishView pv;
            if (k93_mqtt_decode_publish(pkt, plen, &pv) == K93_MQTT_OK) {
                if (pv.qos == 0) {
                    b->got_pub_qos0 = 1;
                } else if (pv.qos == 1) {
                    b->got_pub_qos1 = 1;
                    uint8_t pa[4];
                    k93_mqtt_encode_puback(pv.packet_id, pa, sizeof(pa));
                    if (send(cfd, pa, 4, 0) != 4) break;
                }
            }
        } else if (ptype == K93_MQTT_PKT_PINGREQ) {
            b->got_ping = 1;
            uint8_t pr[2];
            k93_mqtt_encode_pingresp(pr);
            if (send(cfd, pr, 2, 0) != 2) break;
        } else if (ptype == K93_MQTT_PKT_DISCONNECT) {
            b->got_disconnect = 1;
            break;
        }
    }
    close(cfd);
    return NULL;
}

typedef struct MQTTMsgCap {
    int count;
    char topic[64];
    char payload[64];
    uint8_t qos;
} MQTTMsgCap;

static void on_mqtt_msg(const char *topic, const uint8_t *payload, size_t len, uint8_t qos, bool retain, void *ctx) {
    (void)retain;
    MQTTMsgCap *c = (MQTTMsgCap *)ctx;
    c->count++;
    snprintf(c->topic, sizeof(c->topic), "%s", topic ? topic : "");
    size_t copy = len < sizeof(c->payload) - 1 ? len : sizeof(c->payload) - 1;
    memcpy(c->payload, payload, copy);
    c->payload[copy] = '\0';
    c->qos = qos;
}

static void test_mqtt_loopback(void) {
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(lfd >= 0, "mqtt mock socket");
    if (lfd < 0) return;

    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0, "mqtt mock bind");
    CHECK(listen(lfd, 2) == 0, "mqtt mock listen");

    socklen_t alen = sizeof(addr);
    CHECK(getsockname(lfd, (struct sockaddr *)&addr, &alen) == 0, "mqtt mock getsockname");
    uint16_t port = ntohs(addr.sin_port);

    MockMQTTBroker broker;
    memset(&broker, 0, sizeof(broker));
    broker.listen_fd = lfd;
    pthread_t th;
    CHECK(pthread_create(&th, NULL, mock_mqtt_broker_thread, &broker) == 0, "mqtt mock thread");

    K93MQTTClient cli;
    MQTTMsgCap mcap;
    memset(&mcap, 0, sizeof(mcap));
    k93_mqtt_init(&cli, on_mqtt_msg, &mcap);

    K93TLSStreamConfig tcfg;
    k93_tls_config_init(&tcfg, false);
    tcfg.timeout_ms = 5000;
    K93MQTTConnectOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.client_id = "k93-test";
    opts.keepalive_sec = 30;
    opts.clean_session = true;

    CHECK(k93_mqtt_connect(&cli, "127.0.0.1", port, &tcfg, &opts) == K93_MQTT_OK, "live MQTT connect");
    uint8_t granted = 0;
    CHECK(k93_mqtt_subscribe(&cli, "k93/#", 1, &granted) == K93_MQTT_OK && granted == 1, "live MQTT subscribe");
    CHECK(k93_mqtt_poll_once(&cli, 2000) == K93_MQTT_OK, "live MQTT poll_once receives broker PUBLISH");
    CHECK(mcap.count == 1 && strcmp(mcap.topic, "k93/status") == 0 && strcmp(mcap.payload, "ready") == 0 && mcap.qos == 1,
          "live MQTT received QoS 1 message");
    CHECK(k93_mqtt_publish(&cli, "k93/bat", (const uint8_t *)"77", 2, 0, false) == K93_MQTT_OK, "live MQTT publish QoS 0");
    CHECK(k93_mqtt_publish(&cli, "k93/cmd", (const uint8_t *)"ok", 2, 1, false) == K93_MQTT_OK, "live MQTT publish QoS 1 + PUBACK");
    CHECK(k93_mqtt_ping(&cli) == K93_MQTT_OK, "live MQTT PINGREQ/PINGRESP");
    CHECK(k93_mqtt_disconnect(&cli) == K93_MQTT_OK, "live MQTT DISCONNECT");
    k93_mqtt_free(&cli);

    pthread_join(th, NULL);
    close(lfd);

    CHECK(broker.got_connect && broker.got_subscribe && broker.got_puback &&
          broker.got_pub_qos0 && broker.got_pub_qos1 && broker.got_ping && broker.got_disconnect,
          "mock broker verified full MQTT 3.1.1 lifecycle including auto-PUBACK");
}

int main(void) {
    test_ca_bundle();
    test_http_parser();
    test_sse_parser();
    test_ws_and_mqtt_codecs();
    test_lan_server_loopback();
    test_mqtt_loopback();
    printf("test_net: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
