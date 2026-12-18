#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "K93ApplianceKit.h"
#include "core/K93RingBuffer.h"
#include "core/K93JSON.h"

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

static void test_byte_ring(void) {
    K93ByteRing r;
    CHECK(k93_byte_ring_init(&r, 16) == 0, "byte ring init 16");
    CHECK(k93_byte_ring_capacity(&r) == 16, "byte ring capacity 16");
    CHECK(k93_byte_ring_available(&r) == 0, "byte ring empty initially");
    CHECK(k93_byte_ring_space(&r) == 16, "byte ring full space initially");

    const uint8_t msg1[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    CHECK(k93_byte_ring_write(&r, msg1, 10) == 10, "byte ring write 10");
    CHECK(k93_byte_ring_available(&r) == 10, "byte ring avail 10");
    CHECK(k93_byte_ring_space(&r) == 6, "byte ring space 6");

    uint8_t peek_buf[6];
    CHECK(k93_byte_ring_peek(&r, peek_buf, 6) == 6, "byte ring peek 6");
    CHECK(memcmp(peek_buf, msg1, 6) == 0, "byte ring peek data matches");
    CHECK(k93_byte_ring_peek_at(&r, 4, peek_buf, 6) == 6, "byte ring peek_at 4");
    CHECK(memcmp(peek_buf, msg1 + 4, 6) == 0, "byte ring peek_at data matches");
    CHECK(k93_byte_ring_available(&r) == 10, "byte ring peek does not consume");

    CHECK(k93_byte_ring_consume(&r, 6) == 6, "byte ring consume 6");
    CHECK(k93_byte_ring_available(&r) == 4, "byte ring avail 4 after consume");

    /* Write across wrap-around boundary and test saturation */
    const uint8_t msg2[16] = {10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 99, 99, 99, 99};
    CHECK(k93_byte_ring_write(&r, msg2, 16) == 12, "byte ring saturates at remaining 12 bytes");
    CHECK(k93_byte_ring_available(&r) == 16, "byte ring full");
    CHECK(k93_byte_ring_space(&r) == 0, "byte ring 0 space");

    uint8_t out[16];
    CHECK(k93_byte_ring_read(&r, out, 16) == 16, "byte ring read wrapped 16");
    for (int i = 0; i < 16; i++) {
        CHECK(out[i] == (uint8_t)(i + 6), "byte ring wrapped sequence exact");
    }
    CHECK(k93_byte_ring_available(&r) == 0, "byte ring drained");

    k93_byte_ring_write(&r, msg1, 5);
    k93_byte_ring_reset(&r);
    CHECK(k93_byte_ring_available(&r) == 0, "byte ring reset clears");
    k93_byte_ring_free(&r);

    /* Static zero-alloc backing buffer */
    uint8_t backing[8];
    K93ByteRing sr;
    CHECK(k93_byte_ring_init_static(&sr, backing, sizeof(backing)) == 0, "static byte ring init");
    CHECK(k93_byte_ring_write(&sr, "ABCDEFGH", 8) == 8, "static byte ring write 8");
    uint8_t sout[8];
    CHECK(k93_byte_ring_read(&sr, sout, 8) == 8, "static byte ring read 8");
    CHECK(memcmp(sout, "ABCDEFGH", 8) == 0, "static byte ring content");
    k93_byte_ring_free(&sr);

    /* Invalid arguments */
    CHECK(k93_byte_ring_init(&r, 0) != 0, "byte ring rejects 0 capacity");
    CHECK(k93_byte_ring_init_static(&sr, NULL, 8) != 0, "static byte ring rejects NULL buf");
}

static void test_frame_ring(void) {
    K93FrameRing fr;
    CHECK(k93_frame_ring_init(&fr, 64, 4) == 0, "frame ring init 64B / 4 slots");

    uint8_t f1[16];
    uint8_t f2[16];
    uint8_t f3[20];
    uint8_t f4[24];
    memset(f1, 0x11, sizeof(f1));
    memset(f2, 0x22, sizeof(f2));
    memset(f3, 0x33, sizeof(f3));
    memset(f4, 0x44, sizeof(f4));

    uint64_t s1 = 0, s2 = 0, s3 = 0, s4 = 0;
    CHECK(k93_frame_ring_push(&fr, f1, sizeof(f1), 1000, K93_FRAME_FLAG_KEYFRAME | K93_FRAME_FLAG_SPS_PPS, &s1) == 0, "push f1");
    CHECK(k93_frame_ring_push(&fr, f2, sizeof(f2), 2000, K93_FRAME_FLAG_NONE, &s2) == 0, "push f2");
    CHECK(k93_frame_ring_push(&fr, f3, sizeof(f3), 3000, K93_FRAME_FLAG_KEYFRAME, &s3) == 0, "push f3");
    CHECK(s1 == 1 && s2 == 2 && s3 == 3, "frame ring monotonic seq 1..3");
    CHECK(k93_frame_ring_count(&fr) == 3, "frame ring count 3");
    CHECK(k93_frame_ring_used_bytes(&fr) == 52, "frame ring used 52B");

    /* Oversized frame rejected cleanly */
    uint8_t huge[80];
    memset(huge, 0xAA, sizeof(huge));
    CHECK(k93_frame_ring_push(&fr, huge, sizeof(huge), 9999, 0, NULL) != 0, "frame ring rejects len > data_cap");

    /* Two independent cursors: cur_old starts at oldest, cur_kf starts at latest keyframe (s3) */
    K93FrameCursor cur_old, cur_kf;
    k93_frame_cursor_init(&cur_old, &fr, 0);
    k93_frame_cursor_init(&cur_kf, &fr, 1);

    /* Test small buffer rejection does not advance cursor */
    uint8_t tiny[4];
    K93FrameMeta meta;
    CHECK(k93_frame_cursor_read(&cur_kf, &fr, tiny, sizeof(tiny), &meta) == -1, "small dst returns -1");
    CHECK(meta.size == sizeof(f3), "small dst reports required frame size");

    /* Read from cur_kf -> gets f3 */
    uint8_t dst[64];
    CHECK(k93_frame_cursor_read(&cur_kf, &fr, dst, sizeof(dst), &meta) == 1, "cur_kf reads f3");
    CHECK(meta.seq == s3 && meta.pts_us == 3000 && meta.size == sizeof(f3), "cur_kf f3 meta exact");
    CHECK(memcmp(dst, f3, sizeof(f3)) == 0, "cur_kf f3 payload exact");
    CHECK(k93_frame_cursor_read(&cur_kf, &fr, dst, sizeof(dst), &meta) == 0, "cur_kf caught up");

    /* Push f4 (24B): 52 + 24 = 76 > 64 -> must evict f1 (16B, leaving 36+24=60 <= 64) */
    CHECK(k93_frame_ring_push(&fr, f4, sizeof(f4), 4000, K93_FRAME_FLAG_NONE, &s4) == 0, "push f4 triggers eviction");
    CHECK(s4 == 4, "f4 seq == 4");
    CHECK(fr.evicted_count >= 1, "evicted_count >= 1");
    CHECK(k93_frame_ring_oldest_seq(&fr) == s2, "oldest_seq advanced to s2");

    /* cur_old was pointing at s1 (evicted) -> skips to s2 and counts gap */
    CHECK(k93_frame_cursor_read(&cur_old, &fr, dst, sizeof(dst), &meta) == 1, "cur_old recovers after eviction");
    CHECK(meta.seq == s2 && cur_old.skipped_count == 1, "cur_old skipped_count == 1 and got s2");
    CHECK(memcmp(dst, f2, sizeof(f2)) == 0, "cur_old f2 payload exact");

    /* cur_kf reads new f4 across wrap-around */
    CHECK(k93_frame_cursor_read(&cur_kf, &fr, dst, sizeof(dst), &meta) == 1, "cur_kf reads wrapped f4");
    CHECK(meta.seq == s4 && meta.size == sizeof(f4), "cur_kf f4 meta exact");
    CHECK(memcmp(dst, f4, sizeof(f4)) == 0, "cur_kf f4 payload exact");

    /* Reset preserves next_seq continuity */
    k93_frame_ring_reset(&fr);
    CHECK(k93_frame_ring_count(&fr) == 0, "frame ring reset count 0");
    uint64_t s5 = 0;
    CHECK(k93_frame_ring_push(&fr, f1, sizeof(f1), 5000, K93_FRAME_FLAG_KEYFRAME, &s5) == 0, "push after reset");
    CHECK(s5 > s4, "seq continues monotonically after reset");

    k93_frame_ring_free(&fr);
}

typedef struct NDJSONCapture {
    char lines[8][128];
    int count;
    int stop_after;
} NDJSONCapture;

static int on_ndjson_line(const char *line, size_t len, void *ctx) {
    NDJSONCapture *cap = (NDJSONCapture *)ctx;
    if (cap->count < 8) {
        size_t copy = len < 127 ? len : 127;
        memcpy(cap->lines[cap->count], line, copy);
        cap->lines[cap->count][copy] = '\0';
        cap->count++;
    }
    if (cap->stop_after > 0 && cap->count >= cap->stop_after) {
        return 1;
    }
    return 0;
}

static void test_json_and_rpc(void) {
    const char *sample =
        "{"
        "\"name\":\"K93ApplianceKit\","
        "\"version\":100,"
        "\"rss_mb\":18.59,"
        "\"active\":true,"
        "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"hello world\"}}]"
        "}";

    yyjson_doc *doc = k93_json_parse(sample, strlen(sample));
    CHECK(doc != NULL, "k93_json_parse valid");
    yyjson_val *root = yyjson_doc_get_root(doc);
    CHECK(strcmp(k93_json_get_str(root, "name", ""), "K93ApplianceKit") == 0, "get_str name");
    CHECK(strcmp(k93_json_get_str(root, "missing", "fb"), "fb") == 0, "get_str fallback");
    CHECK(k93_json_get_i64(root, "version", -1) == 100, "get_i64 version");
    CHECK(fabs(k93_json_get_double(root, "rss_mb", 0.0) - 18.59) < 1e-6, "get_double rss_mb");
    CHECK(k93_json_get_bool(root, "active", false) == true, "get_bool active");
    CHECK(k93_json_get_bool(root, "version", false) == false, "get_bool type mismatch fallback");

    CHECK(strcmp(k93_json_path_str(root, "choices.0.delta.content", ""), "hello world") == 0, "dot-path array+obj str");
    CHECK(k93_json_path_i64(root, "choices.0.index", -1) == 0, "dot-path array+obj i64");
    CHECK(strcmp(k93_json_path_str(root, "choices.9.delta.content", "none"), "none") == 0, "dot-path out-of-bounds fallback");
    yyjson_doc_free(doc);

    CHECK(k93_json_parse_cstr("{broken json") == NULL, "invalid JSON returns NULL");

    /* JSON-RPC 2.0 Request */
    size_t req_len = 0;
    char *req = k93_jsonrpc_build_request(42, "textDocument/hover", "{\"line\":10}", &req_len);
    CHECK(req != NULL && req_len > 0, "jsonrpc build request");
    K93JSONRPCMessage msg;
    CHECK(k93_jsonrpc_parse_message(req, req_len, &msg) == 0, "jsonrpc parse request");
    CHECK(msg.kind == K93_JSONRPC_REQUEST, "jsonrpc kind REQUEST");
    CHECK(msg.has_id == 1 && msg.id_is_string == 0 && msg.id_num == 42, "jsonrpc id 42");
    CHECK(msg.method != NULL && strcmp(msg.method, "textDocument/hover") == 0, "jsonrpc method");
    CHECK(k93_json_get_i64(msg.params, "line", -1) == 10, "jsonrpc params.line == 10");
    k93_jsonrpc_message_free(&msg);
    free(req);

    /* JSON-RPC 2.0 Notification */
    size_t notif_len = 0;
    char *notif = k93_jsonrpc_build_notification("printer.status", "{\"temp\":210}", &notif_len);
    CHECK(notif != NULL && notif_len > 0, "jsonrpc build notification");
    CHECK(k93_jsonrpc_parse_message(notif, notif_len, &msg) == 0, "jsonrpc parse notification");
    CHECK(msg.kind == K93_JSONRPC_NOTIFICATION && msg.has_id == 0, "jsonrpc kind NOTIFICATION");
    CHECK(msg.method != NULL && strcmp(msg.method, "printer.status") == 0, "jsonrpc notif method");
    k93_jsonrpc_message_free(&msg);
    free(notif);

    /* JSON-RPC 2.0 Result Response */
    size_t resp_len = 0;
    char *resp = k93_jsonrpc_build_response(42, "{\"ok\":true}", 0, NULL, &resp_len);
    CHECK(resp != NULL && resp_len > 0, "jsonrpc build result response");
    CHECK(k93_jsonrpc_parse_message(resp, resp_len, &msg) == 0, "jsonrpc parse result response");
    CHECK(msg.kind == K93_JSONRPC_RESPONSE_RESULT && msg.id_num == 42, "jsonrpc kind RESPONSE_RESULT");
    CHECK(k93_json_get_bool(msg.result, "ok", false) == true, "jsonrpc result.ok == true");
    k93_jsonrpc_message_free(&msg);
    free(resp);

    /* JSON-RPC 2.0 Error Response */
    char *err_resp = k93_jsonrpc_build_response(7, NULL, -32601, "Method not found", &resp_len);
    CHECK(err_resp != NULL && resp_len > 0, "jsonrpc build error response");
    CHECK(k93_jsonrpc_parse_message(err_resp, resp_len, &msg) == 0, "jsonrpc parse error response");
    CHECK(msg.kind == K93_JSONRPC_RESPONSE_ERROR && msg.error_code == -32601, "jsonrpc error code");
    CHECK(msg.error_message != NULL && strcmp(msg.error_message, "Method not found") == 0, "jsonrpc error msg");
    k93_jsonrpc_message_free(&msg);
    free(err_resp);

    /* Invalid JSON-RPC missing version */
    const char *bad_rpc = "{\"id\":1,\"method\":\"foo\"}";
    CHECK(k93_jsonrpc_parse_message(bad_rpc, strlen(bad_rpc), &msg) != 0, "jsonrpc rejects missing version 2.0");

    /* Regression: JSON-RPC uint64 error.code > INT64_MAX must be rejected */
    const char *over_err_rpc = "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":9223372036854775808,\"message\":\"overflow\"}}";
    CHECK(k93_jsonrpc_parse_message(over_err_rpc, strlen(over_err_rpc), &msg) != 0,
          "jsonrpc rejects error.code > INT64_MAX");
    const char *max_err_rpc = "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":9223372036854775807,\"message\":\"max\"}}";
    CHECK(k93_jsonrpc_parse_message(max_err_rpc, strlen(max_err_rpc), &msg) == 0 &&
          msg.kind == K93_JSONRPC_RESPONSE_ERROR && msg.error_code == INT64_MAX,
          "jsonrpc accepts error.code == INT64_MAX");
    k93_jsonrpc_message_free(&msg);

    /* NDJSON streaming scanner: byte-by-byte + CRLF + flush + oversized cap */
    K93NDJSONScanner sc;
    CHECK(k93_ndjson_init(&sc, 32) == 0, "ndjson init max 32B");
    NDJSONCapture cap;
    memset(&cap, 0, sizeof(cap));
    const char *stream = "{\"a\":1}\r\n\n{\"b\":2}\n{\"c\":3}";
    for (size_t i = 0; stream[i] != '\0'; i++) {
        CHECK(k93_ndjson_feed(&sc, stream + i, 1, on_ndjson_line, &cap) == 0, "ndjson 1-byte feed");
    }
    CHECK(k93_ndjson_flush(&sc, on_ndjson_line, &cap) == 0, "ndjson flush EOF line");
    CHECK(cap.count == 3, "ndjson emitted 3 lines");
    CHECK(strcmp(cap.lines[0], "{\"a\":1}") == 0, "ndjson line 0");
    CHECK(strcmp(cap.lines[1], "{\"b\":2}") == 0, "ndjson line 1");
    CHECK(strcmp(cap.lines[2], "{\"c\":3}") == 0, "ndjson line 2");

    /* Oversized line safely dropped and recovery on next line */
    memset(&cap, 0, sizeof(cap));
    const char *over = "{\"huge\":\"0123456789012345678901234567890123456789\"}\n{\"ok\":1}\n";
    int rc = k93_ndjson_feed(&sc, over, strlen(over), on_ndjson_line, &cap);
    CHECK(rc == -2, "ndjson returns -2 when oversized line dropped");
    CHECK(sc.lines_dropped == 1, "ndjson lines_dropped == 1");
    CHECK(cap.count == 1 && strcmp(cap.lines[0], "{\"ok\":1}") == 0, "ndjson recovers after oversized line");

    /* Callback early stop */
    memset(&cap, 0, sizeof(cap));
    cap.stop_after = 1;
    const char *two = "{\"x\":1}\n{\"x\":2}\n";
    CHECK(k93_ndjson_feed(&sc, two, strlen(two), on_ndjson_line, &cap) == 1, "ndjson stops early on cb != 0");
    CHECK(cap.count == 1, "ndjson stopped after 1 line");

    k93_ndjson_free(&sc);
}

int main(void) {
    CHECK(K93_APPLIANCE_KIT_VERSION_MAJOR == 2 &&
          K93_APPLIANCE_KIT_VERSION_MINOR == 0 &&
          K93_APPLIANCE_KIT_VERSION_PATCH == 0 &&
          strcmp(K93_APPLIANCE_KIT_VERSION_STRING, "2.0.0") == 0,
          "K93ApplianceKit umbrella header version == 2.0.0");
    test_byte_ring();
    test_frame_ring();
    test_json_and_rpc();
    printf("test_core: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
