#import "K93KitSelfTest.h"
#import "K93KitDemoShell.h"
#import <K93ApplianceKit.h>

#import <arpa/inet.h>
#import <math.h>
#import <netinet/in.h>
#import <pthread.h>
#import <sqlite3.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/socket.h>
#import <sys/time.h>
#import <unistd.h>

static void k93_st_tick_runloop(NSTimeInterval seconds) {
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while ([deadline timeIntervalSinceNow] > 0.0) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.015, true);
    }
}

static void k93_st_run_on_main(dispatch_block_t block) {
    if (!block) return;
    if ([NSThread isMainThread]) {
        block();
    } else {
        dispatch_sync(dispatch_get_main_queue(), block);
    }
}

/* Waits on a semaphore without deadlocking when callbacks dispatch onto main queue. */
static BOOL k93_st_wait_sem(dispatch_semaphore_t sem, NSTimeInterval timeoutSec) {
    if (!sem) return NO;
    if ([NSThread isMainThread]) {
        NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:timeoutSec];
        while (dispatch_semaphore_wait(sem, DISPATCH_TIME_NOW) != 0) {
            if ([deadline timeIntervalSinceNow] <= 0.0) {
                return NO;
            }
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
        }
        return YES;
    }
    return dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(timeoutSec * (double)NSEC_PER_SEC))) == 0;
}

static BOOL k93_st_save_view_png(UIView *view, NSString *path, NSUInteger *outBytes) {
    if (outBytes) *outBytes = 0;
    if (!view || path.length == 0) return NO;
    CGSize sz = view.bounds.size;
    if (sz.width < 10.0f || sz.height < 10.0f) return NO;
    UIGraphicsBeginImageContextWithOptions(sz, YES, 1.0f);
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (ctx) {
        [view.layer renderInContext:ctx];
    }
    UIImage *img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    if (!img) return NO;
    NSData *png = UIImagePNGRepresentation(img);
    if (png.length == 0) return NO;
    if (outBytes) *outBytes = png.length;
    return [png writeToFile:path atomically:YES];
}

/* =========================================================================
 * Loopback Server & Mock MQTT Broker Helpers for On-Device Self-Tests
 * ========================================================================= */

static void k93_st_route_health(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)req;
    (void)ctx;
    k93_server_send_json(res, 200, "{\"ok\":true,\"device\":\"k93\"}");
}

static void k93_st_route_echo(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)ctx;
    k93_server_send_response(res, 200, "text/plain", NULL, req->body, req->body_len);
}

static void k93_st_route_sse(const K93ServerRequest *req, K93ServerResponse *res, void *ctx) {
    (void)req;
    (void)ctx;
    if (k93_server_begin_sse(res, NULL) == K93_SERVER_OK) {
        k93_server_send_sse_event(res, "delta", "1", "alpha");
        k93_server_send_sse_event(res, "delta", "2", "beta");
    }
}

static void k93_st_route_ws(const K93ServerRequest *req, K93WebSocket *ws, void *ctx) {
    (void)req;
    (void)ctx;
    for (int i = 0; i < 4; i++) {
        K93WSMessage msg;
        if (k93_ws_recv_message(ws, &msg) != K93_WS_OK) break;
        if (msg.opcode == K93_WS_OP_CLOSE) {
            k93_ws_send_close(ws, 1000, "ok");
            k93_ws_message_free(&msg);
            break;
        }
        if (msg.opcode == K93_WS_OP_TEXT) {
            k93_ws_send_text(ws, (const char *)msg.data, msg.len);
        }
        k93_ws_message_free(&msg);
    }
}

typedef struct K93STMockBroker {
    int listen_fd;
    int completed;
} K93STMockBroker;

static int k93_st_read_exact(int fd, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int k93_st_read_mqtt(int fd, uint8_t *buf, size_t cap, size_t *out_len) {
    if (k93_st_read_exact(fd, buf, 1) != 0) return -1;
    uint32_t mult = 1, rem = 0;
    size_t idx = 1;
    for (int i = 0; i < 4; i++) {
        uint8_t b = 0;
        if (k93_st_read_exact(fd, &b, 1) != 0) return -1;
        buf[idx++] = b;
        rem += (uint32_t)(b & 0x7Fu) * mult;
        if ((b & 0x80u) == 0) break;
        mult *= 128u;
    }
    if (idx + rem > cap) return -1;
    if (rem > 0 && k93_st_read_exact(fd, buf + idx, rem) != 0) return -1;
    *out_len = idx + rem;
    return 0;
}

static void *k93_st_mqtt_thread(void *arg) {
    K93STMockBroker *b = (K93STMockBroker *)arg;
    int cfd = accept(b->listen_fd, NULL, NULL);
    if (cfd < 0) return NULL;
    struct timeval tv = {4, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    uint8_t pkt[256];
    size_t plen = 0;
    while (k93_st_read_mqtt(cfd, pkt, sizeof(pkt), &plen) == 0) {
        uint8_t ptype = (uint8_t)(pkt[0] >> 4);
        if (ptype == K93_MQTT_PKT_CONNECT) {
            const uint8_t ca[4] = {0x20, 0x02, 0x00, 0x00};
            if (send(cfd, ca, 4, 0) != 4) break;
        } else if (ptype == K93_MQTT_PKT_SUBSCRIBE) {
            uint8_t sa[5] = {0x90, 0x03, pkt[2], pkt[3], 0x01};
            if (send(cfd, sa, 5, 0) != 5) break;
        } else if (ptype == K93_MQTT_PKT_PUBLISH) {
            K93MQTTPublishView pv;
            if (k93_mqtt_decode_publish(pkt, plen, &pv) == K93_MQTT_OK && pv.qos == 1) {
                uint8_t pa[4];
                k93_mqtt_encode_puback(pv.packet_id, pa, sizeof(pa));
                if (send(cfd, pa, 4, 0) != 4) break;
            }
        } else if (ptype == K93_MQTT_PKT_PINGREQ) {
            uint8_t pr[2];
            k93_mqtt_encode_pingresp(pr);
            if (send(cfd, pr, 2, 0) != 2) break;
        } else if (ptype == K93_MQTT_PKT_DISCONNECT) {
            b->completed = 1;
            break;
        }
    }
    close(cfd);
    return NULL;
}

static int k93_st_ndjson_cb(const char *line, size_t len, void *ctx) {
    (void)line;
    (void)len;
    int *cnt = (int *)ctx;
    (*cnt)++;
    return 0;
}

static void k93_st_ts_cb(const uint8_t pkt[K93_TS_PACKET_SIZE], void *ctx) {
    if (pkt[0] == K93_TS_SYNC_BYTE) {
        int *cnt = (int *)ctx;
        (*cnt)++;
    }
}

static void k93_st_rtp_cb(const uint8_t *pkt, size_t len, void *ctx) {
    if (len >= K93_RTP_HEADER_SIZE && len <= K93_RTP_DEFAULT_MTU && (pkt[0] >> 6) == 2u) {
        int *cnt = (int *)ctx;
        (*cnt)++;
    }
}

/* =========================================================================
 * Self-Test Runner (120+ Live Silicon Assertions)
 * ========================================================================= */

@implementation K93KitSelfTest

+ (int)runSelfTest {
    K93SelfTestSummary s = [self runSelfTestWithSummary];
    return (s.failed == 0 && s.passed >= 115) ? 0 : 1;
}

+ (K93SelfTestSummary)runSelfTestWithSummary {
    __block NSInteger passed = 0;
    __block NSInteger failed = 0;

    void (^assertCheck)(BOOL, NSString *) = ^(BOOL cond, NSString *label) {
        if (cond) {
            passed++;
            printf("[PASS] %s\n", label.UTF8String);
        } else {
            failed++;
            printf("[FAIL] %s\n", label.UTF8String);
        }
        fflush(stdout);
    };

    printf("=== K93ApplianceKit v%s Live Silicon Self-Test ===\n", K93_APPLIANCE_KIT_VERSION_STRING);
    fflush(stdout);

    static volatile int32_t gSelfTestSeq = 0;
    int32_t runSeq = __sync_add_and_fetch(&gSelfTestSeq, 1);
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *tmpRoot = [NSTemporaryDirectory() stringByAppendingPathComponent:
                         [NSString stringWithFormat:@"k93kit_selftest_%d_%d", getpid(), (int)runSeq]];
    [fm createDirectoryAtPath:tmpRoot withIntermediateDirectories:YES attributes:nil error:nil];

    /* 1. K93MemoryCoordinator (6 assertions) */
    @autoreleasepool {
        K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
        mc.rssBudgetBytes = 25u * 1024u * 1024u;
        [mc startObserving];
        uint64_t rss = [mc currentRSSBytes];
        uint64_t peak = [mc peakRSSBytes];
        assertCheck(rss > 0, @"MemoryCoordinator.currentRSSBytes > 0");
        assertCheck(peak >= rss, @"MemoryCoordinator.peakRSSBytes >= currentRSS");

        NSMutableArray<NSString *> *order = [NSMutableArray array];
        [mc registerHandler:^(K93MemoryTier t) { (void)t; [order addObject:@"low"]; }
                 forMinTier:K93MemoryTier1 priority:K93MemoryHandlerPriorityLow key:@"st.low"];
        [mc registerHandler:^(K93MemoryTier t) { (void)t; [order addObject:@"high"]; }
                 forMinTier:K93MemoryTier1 priority:K93MemoryHandlerPriorityHigh key:@"st.high"];
        [mc registerHandler:^(K93MemoryTier t) { if (t >= K93MemoryTier3) [order addObject:@"t3"]; }
                 forMinTier:K93MemoryTier3 priority:K93MemoryHandlerPriorityNormal key:@"st.t3"];

        [mc handleMemoryTier:K93MemoryTier1];
        assertCheck(order.count == 2 && [order[0] isEqualToString:@"high"] && [order[1] isEqualToString:@"low"],
                    @"MemoryCoordinator.Tier1 priority order (high before low)");
        assertCheck([NSURLCache sharedURLCache].memoryCapacity == 0, @"MemoryCoordinator.NSURLCache memoryCapacity == 0");

        [order removeAllObjects];
        [mc handleMemoryTier:K93MemoryTier2];
        assertCheck(mc.lastTriggeredTier == K93MemoryTier2, @"MemoryCoordinator.Tier2 dispatched");

        [order removeAllObjects];
        [mc handleMemoryTier:K93MemoryTier3];
        assertCheck([order containsObject:@"t3"], @"MemoryCoordinator.Tier3 critical handler fired");

        [mc unregisterHandlerForKey:@"st.low"];
        [mc unregisterHandlerForKey:@"st.high"];
        [mc unregisterHandlerForKey:@"st.t3"];
    }

    /* 2. K93ImageDecoder & K93ImageCache (6 assertions) */
    @autoreleasepool {
        UIGraphicsBeginImageContextWithOptions(CGSizeMake(512.0f, 512.0f), YES, 1.0f);
        [[UIColor colorWithRed:0.15f green:0.45f blue:0.75f alpha:1.0f] setFill];
        UIRectFill(CGRectMake(0.0f, 0.0f, 512.0f, 512.0f));
        UIImage *srcImg = UIGraphicsGetImageFromCurrentImageContext();
        UIGraphicsEndImageContext();
        NSData *pngData = UIImagePNGRepresentation(srcImg);

        CGSize headerSz = [K93ImageDecoder imagePixelSizeFromData:pngData];
        assertCheck(fabs(headerSz.width - 512.0) < 1.0 && fabs(headerSz.height - 512.0) < 1.0,
                    @"ImageDecoder.imagePixelSizeFromData == 512x512");

        UIImage *thumb = [K93ImageDecoder decodeImageFromData:pngData maxPixelDimension:128 opaque:YES];
        assertCheck(thumb != nil && thumb.size.width <= 128.5f && thumb.size.height <= 128.5f,
                    @"ImageDecoder.1x thumbnail downsampled <= 128px");
        NSUInteger estBytes = [K93ImageDecoder estimatedMemoryBytesForImage:thumb];
        assertCheck(estBytes > 0 && estBytes <= 128u * 128u * 4u + 1024u,
                    @"ImageDecoder.estimatedMemoryBytes sane for 128x128");

        K93ImageCache *cache = [[K93ImageCache alloc] initWithMaxBytes:(estBytes * 2 + 64)
                                                        coordinatorKey:@"st.imgcache"];
        [cache setImage:thumb forKey:@"a"];
        [cache setImage:thumb forKey:@"b"];
        assertCheck([cache imageForKey:@"a"] != nil && cache.itemCount == 2, @"ImageCache.store & hit");
        [cache setImage:thumb forKey:@"c"];
        assertCheck(cache.currentBytes <= cache.maxBytes && cache.itemCount <= 2, @"ImageCache.LRU budget eviction");
        [cache clearCache];
        assertCheck(cache.currentBytes == 0 && cache.itemCount == 0, @"ImageCache.clearCache drops to 0B");
    }

    /* 3. K93KioskController (5 assertions) */
    @autoreleasepool {
        K93KioskController *kc = [K93KioskController sharedController];
        assertCheck([K93KioskController deviceModelIdentifier].length > 0, @"KioskController.deviceModelIdentifier");
        assertCheck([K93KioskController osVersionString].length > 0, @"KioskController.osVersionString");
        assertCheck([K93KioskController systemUptimeSeconds] > 0.0, @"KioskController.systemUptimeSeconds > 0");
        assertCheck(kc.appUptimeSeconds >= 0.0, @"KioskController.appUptimeSeconds >= 0");

        K93BackoffState bo;
        k93_backoff_init(&bo, 1.0, 10.0, 0.0);
        double d1 = k93_backoff_next_delay(&bo);
        double d2 = k93_backoff_next_delay(&bo);
        double d3 = k93_backoff_next_delay(&bo);
        double d6 = 0.0;
        for (int i = 0; i < 4; i++) d6 = k93_backoff_next_delay(&bo);
        k93_backoff_reset(&bo);
        double dr = k93_backoff_next_delay(&bo);
        assertCheck(d1 >= 0.99 && d2 > d1 && d3 > d2 && d6 <= 10.01 && fabs(dr - d1) < 0.01,
                    @"KioskController.K93BackoffState exponential + cap + reset");
    }

    /* 4. K93KVStore & K93PluginRegistry (6 assertions) */
    @autoreleasepool {
        NSString *kvPath = [tmpRoot stringByAppendingPathComponent:@"kv.json"];
        K93KVStore *kv = [[K93KVStore alloc] initWithFilePath:kvPath];
        [kv setString:@"iPad2,4" forKey:@"model"];
        [kv setInteger:42 forKey:@"count"];
        [kv setDouble:18.59 forKey:@"rss"];
        [kv setBool:YES forKey:@"tls13"];
        assertCheck([kv synchronize], @"KVStore.atomic synchronize");

        K93KVStore *kv2 = [[K93KVStore alloc] initWithFilePath:kvPath];
        assertCheck([[kv2 stringForKey:@"model"] isEqualToString:@"iPad2,4"] &&
                    [kv2 integerForKey:@"count" defaultValue:0] == 42 &&
                    fabs([kv2 doubleForKey:@"rss" defaultValue:0.0] - 18.59) < 1e-5 &&
                    [kv2 boolForKey:@"tls13" defaultValue:NO] == YES,
                    @"KVStore.reload persisted values exact");

        NSString *regPath = [tmpRoot stringByAppendingPathComponent:@"plugins.json"];
        K93KVStore *regStore = [[K93KVStore alloc] initWithFilePath:regPath];
        K93PluginRegistry *reg = [[K93PluginRegistry alloc] initWithStore:regStore];
        K93PluginDescriptor *desc = [K93PluginDescriptor descriptorWithIdentifier:@"mod.ssh"
                                                                      displayName:@"SSH"
                                                                          summary:@"libssh"
                                                                         category:@"Net"
                                                                   defaultEnabled:YES];
        [reg registerPlugin:desc];
        assertCheck([reg isPluginEnabled:@"mod.ssh"] == YES, @"PluginRegistry.defaultEnabled YES");
        __block BOOL notified = NO;
        id tok = [[NSNotificationCenter defaultCenter] addObserverForName:K93PluginRegistryDidChangeNotification
                                                                   object:reg
                                                                    queue:nil
                                                               usingBlock:^(NSNotification *n) {
            if ([n.userInfo[K93PluginIdentifierKey] isEqualToString:@"mod.ssh"]) notified = YES;
        }];
        [reg setPluginEnabled:NO forIdentifier:@"mod.ssh"];
        assertCheck([reg isPluginEnabled:@"mod.ssh"] == NO && notified, @"PluginRegistry.toggle + notification");
        [reg resetAllToDefaults];
        assertCheck([reg isPluginEnabled:@"mod.ssh"] == YES, @"PluginRegistry.resetAllToDefaults");
        [[NSNotificationCenter defaultCenter] removeObserver:tok];
        assertCheck([reg pluginsInCategory:@"Net"].count == 1, @"PluginRegistry.pluginsInCategory");
    }

    /* 5. K93RingBuffer (5 assertions) */
    @autoreleasepool {
        K93ByteRing br;
        assertCheck(k93_byte_ring_init(&br, 16) == 0, @"RingBuffer.byte_init");
        k93_byte_ring_write(&br, "0123456789", 10);
        k93_byte_ring_consume(&br, 6);
        k93_byte_ring_write(&br, "ABCDEFGH", 8);
        uint8_t out[12];
        size_t rd = k93_byte_ring_read(&br, out, 12);
        assertCheck(rd == 12 && memcmp(out, "6789ABCDEFGH", 12) == 0, @"RingBuffer.byte_wrap_roundtrip");
        k93_byte_ring_free(&br);

        K93FrameRing fr;
        assertCheck(k93_frame_ring_init(&fr, 48, 4) == 0, @"RingBuffer.frame_init");
        uint8_t d1[20], d2[20], d3[20];
        memset(d1, 1, 20); memset(d2, 2, 20); memset(d3, 3, 20);
        k93_frame_ring_push(&fr, d1, 20, 100, K93_FRAME_FLAG_KEYFRAME, NULL);
        k93_frame_ring_push(&fr, d2, 20, 200, 0, NULL);
        K93FrameCursor cur;
        k93_frame_cursor_init(&cur, &fr, 0);
        k93_frame_ring_push(&fr, d3, 20, 300, K93_FRAME_FLAG_KEYFRAME, NULL);
        uint8_t fbuf[32];
        K93FrameMeta fm_meta;
        int rc = k93_frame_cursor_read(&cur, &fr, fbuf, sizeof(fbuf), &fm_meta);
        assertCheck(rc == 1 && cur.skipped_count == 1 && fm_meta.seq == 2, @"RingBuffer.frame_eviction_and_cursor_skip");
        K93FrameCursor kfcur;
        k93_frame_cursor_init(&kfcur, &fr, 1);
        rc = k93_frame_cursor_read(&kfcur, &fr, fbuf, sizeof(fbuf), &fm_meta);
        assertCheck(rc == 1 && fm_meta.seq == 3 && (fm_meta.flags & K93_FRAME_FLAG_KEYFRAME),
                    @"RingBuffer.frame_keyframe_cursor");
        k93_frame_ring_free(&fr);
    }

    /* 6. K93JSON / JSON-RPC / NDJSON (5 assertions) */
    @autoreleasepool {
        yyjson_doc *doc = k93_json_parse_cstr("{\"a\":{\"b\":[10,{\"msg\":\"k93\"}]}}");
        yyjson_val *root = doc ? yyjson_doc_get_root(doc) : NULL;
        assertCheck(doc != NULL && strcmp(k93_json_path_str(root, "a.b.1.msg", ""), "k93") == 0,
                    @"JSON.dom_and_dot_path");
        yyjson_doc_free(doc);

        size_t rlen = 0;
        char *req = k93_jsonrpc_build_request(9, "ping", "{\"v\":1}", &rlen);
        K93JSONRPCMessage jmsg;
        memset(&jmsg, 0, sizeof(jmsg));
        BOOL rpcOk = (req != NULL && k93_jsonrpc_parse_message(req, rlen, &jmsg) == 0 &&
                      jmsg.kind == K93_JSONRPC_REQUEST && jmsg.id_num == 9 && strcmp(jmsg.method, "ping") == 0);
        if (req) { k93_jsonrpc_message_free(&jmsg); free(req); }
        assertCheck(rpcOk, @"JSON.jsonrpc_request_roundtrip");

        memset(&jmsg, 0, sizeof(jmsg));
        char *eresp = k93_jsonrpc_build_response(9, NULL, -32600, "Bad", &rlen);
        BOOL errOk = (eresp != NULL && k93_jsonrpc_parse_message(eresp, rlen, &jmsg) == 0 &&
                      jmsg.kind == K93_JSONRPC_RESPONSE_ERROR && jmsg.error_code == -32600);
        if (eresp) { k93_jsonrpc_message_free(&jmsg); free(eresp); }
        assertCheck(errOk, @"JSON.jsonrpc_error_roundtrip");

        K93NDJSONScanner sc;
        k93_ndjson_init(&sc, 24);
        int lines = 0;
        const char *nd = "{\"a\":1}\n{\"b\":2}\n";
        assertCheck(k93_ndjson_feed(&sc, nd, strlen(nd), k93_st_ndjson_cb, &lines) == 0 && lines == 2,
                    @"JSON.ndjson_streaming");
        const char *big = "{\"oversized\":\"012345678901234567890123456789\"}\n{\"ok\":1}\n";
        assertCheck(k93_ndjson_feed(&sc, big, strlen(big), k93_st_ndjson_cb, &lines) == -2 && sc.lines_dropped == 1,
                    @"JSON.ndjson_oversized_drop");
        k93_ndjson_free(&sc);
    }

    /* 7. K93Crypto (10 assertions) */
    @autoreleasepool {
        uint8_t d32[32], d20[20], d16[16];
        char hex[65];
        k93_sha256("abc", 3, d32);
        k93_hex_encode(d32, 32, hex, sizeof(hex));
        assertCheck(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0, @"Crypto.SHA256");

        k93_sha1("abc", 3, d20);
        k93_hex_encode(d20, 20, hex, sizeof(hex));
        assertCheck(strcmp(hex, "a9993e364706816aba3e25717850c26c9cd0d89d") == 0, @"Crypto.SHA1");

        k93_md5("abc", 3, d16);
        k93_hex_encode(d16, 16, hex, sizeof(hex));
        assertCheck(strcmp(hex, "900150983cd24fb0d6963f7d28e17f72") == 0, @"Crypto.MD5");

        k93_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d32);
        k93_hex_encode(d32, 32, hex, sizeof(hex));
        assertCheck(strcmp(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843") == 0, @"Crypto.HMAC_SHA256");

        assertCheck(k93_ct_memcmp("abcd", "abcd", 4) == 0 && k93_ct_memcmp("abcd", "abce", 4) != 0, @"Crypto.ct_memcmp");

        char b64[32];
        uint8_t dec[16];
        size_t blen = 0, dlen = 0;
        k93_base64_encode((const uint8_t *)"foobar", 6, b64, sizeof(b64), &blen);
        k93_base64_decode(b64, blen, dec, sizeof(dec), &dlen);
        assertCheck(strcmp(b64, "Zm9vYmFy") == 0 && dlen == 6 && memcmp(dec, "foobar", 6) == 0, @"Crypto.Base64");

        char khash[65];
        assertCheck(k93_keenetic_challenge_hash("admin", "Keenetic", "pw", "chal", khash) == 0 && strlen(khash) == 64,
                    @"Crypto.Keenetic_challenge_hash");

        uint8_t key[32], ziv[32], ct[16], pt[16];
        for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
        memset(ziv, 0, sizeof(ziv));
        const uint8_t fips_pt[16] = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
        k93_aes256_ige_encrypt(key, ziv, fips_pt, ct, 16);
        k93_hex_encode(ct, 16, hex, sizeof(hex));
        k93_aes256_ige_decrypt(key, ziv, ct, pt, 16);
        assertCheck(strcmp(hex, "8ea2b7ca516745bfeafc49904b496089") == 0 && memcmp(pt, fips_pt, 16) == 0,
                    @"Crypto.AES256_IGE_vector_and_roundtrip");

        uint8_t gnonce[12] = {1,2,3,4,5,6,7,8,9,10,11,12}, gct[16], gpt[16], gtag[16];
        BOOL gcmOk = (k93_aes256_gcm_encrypt(key, gnonce, 12, (const uint8_t *)"aad", 3, fips_pt, 16, gct, gtag) == 0 &&
                      k93_aes256_gcm_decrypt(key, gnonce, 12, (const uint8_t *)"aad", 3, gct, 16, gtag, gpt) == 0 &&
                      memcmp(gpt, fips_pt, 16) == 0);
        gct[0] ^= 0x01;
        BOOL tamperCaught = (k93_aes256_gcm_decrypt(key, gnonce, 12, (const uint8_t *)"aad", 3, gct, 16, gtag, gpt) != 0);
        assertCheck(gcmOk && tamperCaught, @"Crypto.AES256_GCM_roundtrip_and_tamper_reject");

        uint8_t r1[16], r2[16];
        assertCheck(k93_random_bytes(r1, 16) == 0 && k93_random_bytes(r2, 16) == 0 && memcmp(r1, r2, 16) != 0,
                    @"Crypto.random_bytes");
    }

    /* 8. K93SQLite (5 assertions) */
    @autoreleasepool {
        NSString *dbPath = [tmpRoot stringByAppendingPathComponent:@"st.sqlite"];
        sqlite3 *db = NULL;
        assertCheck(k93_sqlite_open_appliance_db(dbPath.UTF8String, 1024, &db) == SQLITE_OK && db != NULL,
                    @"SQLite.open_appliance_db");
        const K93SQLiteMigration migs[2] = {
            {1, "CREATE TABLE t1 (id INTEGER PRIMARY KEY, val TEXT);"},
            {2, "INSERT INTO t1(val) VALUES ('ok');"}
        };
        int ver = 0;
        assertCheck(k93_sqlite_migrate(db, migs, 2) == SQLITE_OK && k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 2,
                    @"SQLite.transactional_migrations_v2");
        const K93SQLiteMigration bad[1] = {{3, "CREATE TABLE nope (x INT); BAD SYNTAX;"}};
        assertCheck(k93_sqlite_migrate(db, bad, 1) != SQLITE_OK && k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 2,
                    @"SQLite.migration_rollback_on_error");
        k93_sqlite_release_memory(db);
        sqlite3_close(db);

        char folded[64];
        k93_utf8_fold_ascii("Caf\xc3\xa9 \xc3\x9c" "ber", folded, sizeof(folded));
        assertCheck(strcmp(folded, "cafe uber") == 0, @"SQLite.utf8_fold_ascii");

        NSString *awPath = [tmpRoot stringByAppendingPathComponent:@"atomic.txt"];
        assertCheck(k93_atomic_write_file(awPath.UTF8String, "k93", 3) == 0 &&
                    [[NSString stringWithContentsOfFile:awPath encoding:NSUTF8StringEncoding error:nil] isEqualToString:@"k93"],
                    @"SQLite.atomic_write_file");
    }

    /* 9. K93CABundle & Mbed TLS 3.6.8 (6 assertions) */
    @autoreleasepool {
        assertCheck(k93_mozilla_ca_cert_count >= 100, @"CABundle.mozilla_cert_count >= 100");
        uint8_t *pem = NULL;
        size_t pemLen = 0;
        K93CABundleInfo info;
        BOOL pemOk = (k93_ca_load_bundle_pem(NULL, &pem, &pemLen, NULL) == K93_CA_OK &&
                      k93_ca_validate_pem(pem, pemLen, &info) == K93_CA_OK && info.cert_count >= 100);
        free(pem);
        assertCheck(pemOk, @"CABundle.validate_pem_bundled_OK");
        const char *badHtml = "<html>404</html>";
        assertCheck(k93_ca_validate_pem((const uint8_t *)badHtml, strlen(badHtml), &info) < 0,
                    @"CABundle.validate_pem_rejects_HTML");
        assertCheck([K93NetClient hasEmbeddedTLS], @"NetClient.hasEmbeddedTLS == YES (Mbed TLS 3.6.8)");
        NSString *tlsDetails = nil;
        assertCheck([K93NetClient verifyEmbeddedTLSContext:&tlsDetails], @"NetClient.verifyEmbeddedTLSContext");
        K93CABundleMetadata *meta = [K93NetClient currentCABundleMetadata];
        assertCheck(meta != nil && meta.certCount >= 100, @"NetClient.currentCABundleMetadata >= 100 roots");
    }

    /* 10. K93LANServer + K93NetClient Live 127.0.0.1 HTTP + SSE + WS + MQTT Loopback (9 assertions) */
    @autoreleasepool {
        char clean[128];
        assertCheck(k93_url_sanitize_path("/%252e%252e/etc/passwd", clean, sizeof(clean)) == K93_SERVER_ERR_PATH_REJECTED,
                    @"LANServer.url_sanitize_rejects_traversal");

        K93LANServerConfig scfg;
        k93_server_config_init(&scfg, 0);
        scfg.bind_address = "127.0.0.1";
        scfg.conn_timeout_ms = 5000;
        K93LANServer *srv = k93_server_create(&scfg);
        k93_server_add_route(srv, "GET", "/health", k93_st_route_health, NULL);
        k93_server_add_route(srv, "POST", "/echo", k93_st_route_echo, NULL);
        k93_server_add_route(srv, "GET", "/events", k93_st_route_sse, NULL);
        k93_server_add_ws_route(srv, "/ws", k93_st_route_ws, NULL);
        BOOL srvUp = (srv != NULL && k93_server_start(srv) == K93_SERVER_OK);
        uint16_t port = srvUp ? k93_server_bound_port(srv) : 0;
        assertCheck(srvUp && port > 0, @"LANServer.start_127.0.0.1_ephemeral");

        if (port > 0) {
            K93NetClient *nc = [K93NetClient sharedClient];

            /* Async HTTP GET */
            dispatch_semaphore_t getSem = dispatch_semaphore_create(0);
            __block K93NetResponse *getResp = nil;
            NSString *healthURL = [NSString stringWithFormat:@"http://127.0.0.1:%u/health", (unsigned)port];
            [nc request:[K93NetRequest getRequestWithURLString:healthURL] completion:^(K93NetResponse *r) {
                getResp = r;
                dispatch_semaphore_signal(getSem);
            }];
            (void)k93_st_wait_sem(getSem, 5.0);
            NSString *getBody = getResp.body ? [[NSString alloc] initWithData:getResp.body encoding:NSUTF8StringEncoding] : @"";
            assertCheck(getResp.statusCode == 200 && [getBody containsString:@"\"ok\":true"],
                        @"NetClient.loopback_GET_200");

            /* Async HTTP POST */
            dispatch_semaphore_t postSem = dispatch_semaphore_create(0);
            __block K93NetResponse *postResp = nil;
            NSString *echoURL = [NSString stringWithFormat:@"http://127.0.0.1:%u/echo", (unsigned)port];
            K93NetRequest *preq = [K93NetRequest postRequestWithURLString:echoURL
                                                                  headers:@{@"Content-Type": @"text/plain"}
                                                                     body:[@"k93-echo" dataUsingEncoding:NSUTF8StringEncoding]];
            [nc request:preq completion:^(K93NetResponse *r) {
                postResp = r;
                dispatch_semaphore_signal(postSem);
            }];
            (void)k93_st_wait_sem(postSem, 5.0);
            NSString *postBody = postResp.body ? [[NSString alloc] initWithData:postResp.body encoding:NSUTF8StringEncoding] : @"";
            assertCheck(postResp.statusCode == 200 && [postBody isEqualToString:@"k93-echo"],
                        @"NetClient.loopback_POST_echo");

            /* Path traversal rejection over live loopback */
            dispatch_semaphore_t travSem = dispatch_semaphore_create(0);
            __block K93NetResponse *travResp = nil;
            NSString *travURL = [NSString stringWithFormat:@"http://127.0.0.1:%u/%%2e%%2e/etc/passwd", (unsigned)port];
            [nc request:[K93NetRequest getRequestWithURLString:travURL] completion:^(K93NetResponse *r) {
                travResp = r;
                dispatch_semaphore_signal(travSem);
            }];
            (void)k93_st_wait_sem(travSem, 5.0);
            assertCheck(travResp.statusCode == 400,
                        @"LANServer.loopback_rejects_traversal_400");

            /* Live SSE streaming via K93NetClient */
            dispatch_semaphore_t sseSem = dispatch_semaphore_create(0);
            __block NSMutableArray<NSString *> *ssePayloads = [NSMutableArray array];
            __block BOOL sseDone = NO;
            NSString *sseURL = [NSString stringWithFormat:@"http://127.0.0.1:%u/events", (unsigned)port];
            [nc streamSSE:[K93NetRequest getRequestWithURLString:sseURL]
               coalesceHz:0.0
                  onEvent:^(K93NetSSEEvent *ev) {
                if (ev.data) [ssePayloads addObject:ev.data];
            } onComplete:^(NSError *err) {
                (void)err;
                sseDone = YES;
                dispatch_semaphore_signal(sseSem);
            }];
            (void)k93_st_wait_sem(sseSem, 3.0);
            assertCheck(sseDone && ssePayloads.count == 2 && [ssePayloads[0] isEqualToString:@"alpha"] && [ssePayloads[1] isEqualToString:@"beta"],
                        @"NetClient.loopback_SSE_roundtrip");

            /* Live WebSocket round-trip */
            char wsUrl[96];
            snprintf(wsUrl, sizeof(wsUrl), "ws://127.0.0.1:%u/ws", (unsigned)port);
            K93TLSStreamConfig wcfg;
            k93_tls_config_init(&wcfg, false);
            wcfg.timeout_ms = 4000;
            K93WebSocket ws;
            BOOL wsOk = NO;
            if (k93_ws_connect(&ws, wsUrl, &wcfg, NULL, 32768) == K93_WS_OK) {
                if (k93_ws_send_text(&ws, "ws-k93", 6) == K93_WS_OK) {
                    K93WSMessage wm;
                    if (k93_ws_recv_message(&ws, &wm) == K93_WS_OK) {
                        wsOk = (wm.opcode == K93_WS_OP_TEXT && wm.len == 6 && memcmp(wm.data, "ws-k93", 6) == 0);
                        k93_ws_message_free(&wm);
                    }
                }
                k93_ws_send_close(&ws, 1000, "bye");
                k93_ws_close(&ws);
            }
            assertCheck(wsOk, @"WebSocket.loopback_RFC6455_roundtrip");
        }

        if (srv) {
            k93_server_stop(srv);
            k93_server_destroy(srv);
        }

        /* Live MQTT 3.1.1 loopback round-trip */
        BOOL mqttOk = NO;
        int lfd = socket(AF_INET, SOCK_STREAM, 0);
        if (lfd >= 0) {
            int yes = 1;
            setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            struct timeval acceptTV = {4, 0};
            setsockopt(lfd, SOL_SOCKET, SO_RCVTIMEO, &acceptTV, sizeof(acceptTV));
            if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(lfd, 2) == 0) {
                socklen_t alen = sizeof(addr);
                getsockname(lfd, (struct sockaddr *)&addr, &alen);
                uint16_t mport = ntohs(addr.sin_port);
                K93STMockBroker broker = { lfd, 0 };
                pthread_t th;
                if (pthread_create(&th, NULL, k93_st_mqtt_thread, &broker) == 0) {
                    K93MQTTClient mc;
                    k93_mqtt_init(&mc, NULL, NULL);
                    K93TLSStreamConfig tcfg;
                    k93_tls_config_init(&tcfg, false);
                    tcfg.timeout_ms = 4000;
                    K93MQTTConnectOptions opts;
                    memset(&opts, 0, sizeof(opts));
                    opts.client_id = "k93-st";
                    opts.keepalive_sec = 30;
                    opts.clean_session = true;
                    uint8_t gqos = 0;
                    if (k93_mqtt_connect(&mc, "127.0.0.1", mport, &tcfg, &opts) == K93_MQTT_OK &&
                        k93_mqtt_subscribe(&mc, "k93/#", 1, &gqos) == K93_MQTT_OK && gqos == 1 &&
                        k93_mqtt_publish(&mc, "k93/ping", (const uint8_t *)"1", 1, 1, false) == K93_MQTT_OK &&
                        k93_mqtt_ping(&mc) == K93_MQTT_OK &&
                        k93_mqtt_disconnect(&mc) == K93_MQTT_OK) {
                        mqttOk = YES;
                    }
                    k93_mqtt_free(&mc);
                    /* Unblock accept() in case k93_mqtt_connect failed before connecting */
                    shutdown(lfd, SHUT_RDWR);
                    close(lfd);
                    lfd = -1;
                    pthread_join(th, NULL);
                    mqttOk = mqttOk && (broker.completed == 1);
                }
            }
            if (lfd >= 0) close(lfd);
        }
        assertCheck(mqttOk, @"MQTTClient.loopback_CONNECT_SUB_PUB_PING_DISCONNECT");
        assertCheck(k93_mqtt_topic_matches("home/+/temp", "home/desk/temp") && !k93_mqtt_topic_matches("#", "$SYS/x"),
                    @"MQTTClient.wildcard_matcher");
    }

    /* 11. K93Theme & K93GlassAssetFactory (6 assertions) */
    @autoreleasepool {
        NSArray<K93Theme *> *themes = [K93Theme allThemes];
        BOOL allWCAG = (themes.count == 5);
        for (K93Theme *t in themes) {
            K93ThemeTokenSpec sp = t.tokenSpec;
            if (k93_wcag_contrast_ratio(sp.page_text_rgb, sp.canvas_rgb) < 7.0) allWCAG = NO;
            if (k93_wcag_contrast_ratio(sp.codeTextRGB, sp.codeBgRGB) < 7.0) allWCAG = NO;
        }
        assertCheck(allWCAG, @"Theme.all_5_themes_WCAG_AAA");

        K93Theme *day = [K93Theme themeForMode:K93ThemeModeDay];
        [K93GlassAssetFactory clearCache];
        [K93GlassAssetFactory prebakeAssetsForTheme:day];
        NSUInteger cached = [K93GlassAssetFactory totalCachedBytes];
        assertCheck(cached > 0 && cached <= 32768u, @"GlassAssetFactory.prebake <= 32KB");

        NSArray<NSString *> *names = [K93GlassAssetFactory supportedVectorIconNames];
        NSInteger renderedIcons = 0;
        for (NSString *n in names) {
            UIImage *ic = [K93GlassAssetFactory vectorIconNamed:n size:16.0f color:day.primaryOnGlassColor];
            if (ic && ic.size.width >= 15.0f) renderedIcons++;
        }
        assertCheck(names.count >= 40 && renderedIcons == (NSInteger)names.count,
                    @"GlassAssetFactory.40+_vector_icons_rendered");

        K93Theme *eink = [K93Theme themeForMode:K93ThemeModeEInk];
        assertCheck([K93GlassAssetFactory isUsingOpaqueFallbackForTheme:eink], @"GlassAssetFactory.EInk_opaque_fallback");

        UIImage *forcedOpaque = [K93GlassAssetFactory bakedGlassImageWithTheme:day size:CGSizeMake(36.0f, 36.0f)
                                                                  cornerRadius:18.0f isSheet:YES forceOpaque:YES];
        assertCheck(forcedOpaque != nil, @"GlassAssetFactory.forceOpaque_bake");

        [K93GlassAssetFactory clearCache];
        assertCheck([K93GlassAssetFactory totalCachedBytes] == 0, @"GlassAssetFactory.clearCache == 0B");
    }

    /* 12-15: UIKit / CoreAnimation / OpenGL ES 2.0 assertions MUST run on the main thread. */
    k93_st_run_on_main(^{
    /* 12. K93OverlayViewController (All 4 Sheets + Toast + Clipped Backdrop 0 KB Post-Dismiss) (7 assertions) */
    @autoreleasepool {
        K93Theme *night = [K93Theme themeForMode:K93ThemeModeNight];
        UIView *host = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 1024.0f, 768.0f)];
        host.backgroundColor = night.canvasColor;

        K93AlertSheetController *alert = [[K93AlertSheetController alloc] initWithTitle:@"Notice" message:@"Body" theme:night];
        [alert addButton:[K93AlertButton buttonWithTitle:@"OK" style:K93AlertButtonStylePrimary handler:nil]];
        alert.view.frame = host.bounds;
        [alert.view layoutIfNeeded];
        [alert captureBackdropFromView:host];
        BOOL captured = (alert.frostedBackdropImageView.image != nil);
        [alert releaseFrostedBackdrop];
        BOOL released = (alert.frostedBackdropImageView.image == nil);
        assertCheck(captured, @"Overlay.AlertSheet_clipped_frosted_backdrop_captured");
        assertCheck(released, @"Overlay.AlertSheet_frosted_backdrop_0KB_post_dismiss");

        K93MenuSheetController *menu = [[K93MenuSheetController alloc] initWithTitle:@"Menu" message:nil theme:night];
        for (int i = 0; i < 10; i++) {
            [menu addAction:[K93MenuAction actionWithTitle:[NSString stringWithFormat:@"Action %d", i]
                                                  iconName:@"spark"
                                                     style:K93MenuActionStyleDefault
                                                   handler:nil]];
        }
        menu.view.frame = host.bounds;
        [menu.view layoutIfNeeded];
        assertCheck(menu.actions.count == 10 && menu.tableView != nil, @"Overlay.MenuSheet_10_rows_icons");

        K93NumberPickerSheetController *picker =
            [[K93NumberPickerSheetController alloc] initWithTitle:@"Interval" message:nil minimumValue:1 maximumValue:100
                                                     initialValue:20 stepperStep:5 unitLabel:@"sec" confirmTitle:@"Set" theme:night];
        picker.view.frame = host.bounds;
        [picker.view layoutIfNeeded];
        BOOL wheelClassOk = ([picker.pickerView isKindOfClass:[K93WheelRollerView class]] &&
                             picker.pickerView.tableView != nil &&
                             picker.pickerView.pickerSelectionHighlightView != nil &&
                             picker.pickerView.selectedRow == 19);
        assertCheck(wheelClassOk, @"Overlay.NumberPicker_K93WheelRollerView_pure_UIKit");
        [picker.pickerView.tableView.delegate tableView:picker.pickerView.tableView
                                didSelectRowAtIndexPath:[NSIndexPath indexPathForRow:29 inSection:0]];
        BOOL wheelTapOk = (picker.currentValue == 30 &&
                           picker.pickerView.selectedRow == 29 &&
                           [picker.valueReadoutLabel.text isEqualToString:@"30 sec"]);
        assertCheck(wheelTapOk, @"Overlay.NumberPicker_wheel_tap_select_and_readout");
        [picker.pickerView selectRow:19 animated:NO];
        picker.currentValue = 20;
        [picker incrementValue];
        NSInteger afterInc = picker.currentValue;
        [picker decrementValue];
        [picker setKeyboardModeEnabled:YES animated:NO];
        assertCheck(afterInc == 25 && picker.currentValue == 20 && picker.isKeyboardMode,
                    @"Overlay.NumberPicker_steppers_and_keyboard_toggle");

        K93PromptFieldConfig *f1 = [K93PromptFieldConfig secureFieldWithLabel:@"Token" placeholder:@"secret"];
        K93TextInputSheetController *input =
            [[K93TextInputSheetController alloc] initWithTitle:@"Auth" message:nil fields:@[f1]
                                                  confirmTitle:@"Save" cancelTitle:@"Cancel" theme:night];
        input.view.frame = host.bounds;
        [input.view layoutIfNeeded];
        assertCheck(input.textFields.count == 1 && input.textFields[0].secureTextEntry,
                    @"Overlay.TextInputSheet_secure_field");

        K93CredentialsPromptSheet *creds = [[K93CredentialsPromptSheet alloc] initWithTheme:night];
        creds.promptTitle = @"Sign In";
        creds.errorBannerText = @"Authentication rejected";
        creds.showUsernameField = YES;
        creds.initialUsername = @"operator";
        creds.passwordPlaceholder = @"Password";
        creds.showRememberToggle = YES;
        creds.rememberCredentials = YES;
        creds.confirmTitle = @"Connect";
        creds.view.frame = host.bounds;
        [creds.view layoutIfNeeded];
        CGRect credsFrameNoKB = [creds targetCardFrameForContainerBounds:host.bounds keyboardOverlap:0.0f];
        CGRect credsFrameWithKB = [creds targetCardFrameForContainerBounds:host.bounds keyboardOverlap:352.0f];
        __block NSString *gotUser = nil;
        __block NSString *gotPass = nil;
        __block BOOL gotRemember = NO;
        creds.onSubmit = ^(NSString *u, NSString *p, BOOL rem) {
            gotUser = u;
            gotPass = p;
            gotRemember = rem;
        };
        creds.passwordTextField.text = @"pass123";
        [creds.passwordTextField.delegate textFieldShouldReturn:creds.passwordTextField];
        assertCheck(creds.usernameTextField != nil &&
                    creds.passwordTextField.secureTextEntry &&
                    CGRectGetMaxY(credsFrameWithKB) <= host.bounds.size.height - 352.0f + 1.0f &&
                    credsFrameWithKB.origin.y < credsFrameNoKB.origin.y &&
                    [gotUser isEqualToString:@"operator"] &&
                    [gotPass isEqualToString:@"pass123"] &&
                    gotRemember == YES,
                    @"Overlay.CredentialsPromptSheet_error_banner_kb_and_submit");

        K93ToastView *toast = [K93ToastView showInView:host message:@"Saved" iconName:@"check" theme:night duration:1.0];
        assertCheck(toast != nil && [toast.message isEqualToString:@"Saved"], @"Overlay.ToastView_created");
        [toast dismissAnimated:NO];

        assertCheck(fabs(alert.activeScrimAlpha - 0.14) < 0.05, @"Overlay.activeScrimAlpha ~ 0.14");
    }

    /* 13. K93MarkdownRenderer & K93RichTextView (4 assertions) */
    @autoreleasepool {
        NSString *sample = [K93DemoMarkdownViewController showcaseMarkdownDocument];
        K93MDParseOptions opts = k93_md_default_options();
        K93MDDocument doc;
        const char *utf8 = sample.UTF8String;
        assertCheck(k93_md_parse(utf8, strlen(utf8), &opts, &doc) == 0 && doc.block_count >= 8,
                    @"MarkdownRenderer.parses_GFM_thinking_table_code");
        k93_md_document_free(&doc);

        K93RichTextView *rtv = [[K93RichTextView alloc] initWithFrame:CGRectMake(0, 0, 1024, 768)
                                                                theme:[K93Theme themeForMode:K93ThemeModeDay]];
        rtv.markdownText = sample;
        [rtv layoutIfNeeded];
        assertCheck(rtv.blockCount >= 8, @"RichTextView.blockCount >= 8");
        [rtv setThinkingBlockExpanded:YES atBlockIndex:0];
        assertCheck([rtv isThinkingBlockExpandedAtBlockIndex:0] == YES, @"RichTextView.thinking_expand_YES");
        [rtv setThinkingBlockExpanded:NO atBlockIndex:0];
        assertCheck([rtv isThinkingBlockExpandedAtBlockIndex:0] == NO, @"RichTextView.thinking_expand_NO");
    }

    /* 14. K93DashboardGridView, Shell & KeyboardAccessoryBar (4 assertions) */
    @autoreleasepool {
        K93Theme *day = [K93Theme themeForMode:K93ThemeModeDay];
        K93DashboardGridView *grid = [[K93DashboardGridView alloc] initWithFrame:CGRectMake(0, 0, 1024, 768) theme:day];
        K93MetricTileView *mt = [[K93MetricTileView alloc] initWithTitle:@"CPU" iconName:@"cpu" theme:day];
        K93SparklineView *sp = [[K93SparklineView alloc] initWithTitle:@"Load" capacity:120 theme:day];
        for (int i = 0; i < 30; i++) [sp appendSample:(double)i];
        K93ArcGaugeView *ag = [[K93ArcGaugeView alloc] initWithTitle:@"RAM" theme:day];
        ag.value = 0.55;
        K93StatusBadgeView *sb = [[K93StatusBadgeView alloc] initWithText:@"OK" level:K93SemanticLevelSuccess theme:day];
        [grid addTileView:mt span:K93GridSpanMake(0, 0, 3, 2)];
        [grid addTileView:sp span:K93GridSpanMake(3, 0, 6, 3)];
        [grid addTileView:ag span:K93GridSpanMake(9, 0, 3, 3)];
        [grid addTileView:sb span:K93GridSpanMake(0, 2, 3, 1)];
        [grid layoutIfNeeded];
        assertCheck(grid.tileViews.count == 4 && sp.sampleCount == 30 && CGRectGetWidth(mt.frame) > 50.0f,
                    @"DashboardGridView.12x8_layout_and_widgets");

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:day];
        shell.view.frame = CGRectMake(0, 0, 1024, 768);
        [shell.view layoutIfNeeded];
        CGFloat landTop = shell.dashboardVC.gridView.gridInsets.top;
        shell.view.frame = CGRectMake(0, 0, 768, 1024);
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        CGFloat portTop = shell.dashboardVC.gridView.gridInsets.top;
        shell.view.frame = CGRectMake(0, 0, 1024, 768);
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        [shell selectTabAtIndex:5];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        BOOL diagInsetOk = (fabs(shell.diagnosticsVC.topContentInset - 76.0) < 0.5 &&
                            fabs(shell.diagnosticsVC.tableView.contentInset.top - 76.0) < 0.5 &&
                            shell.diagnosticsVC.tableView.contentOffset.y <= -75.0f &&
                            landTop >= 80.0f && portTop >= 78.0f && portTop <= landTop);
        assertCheck(diagInsetOk, @"ApplianceShell.diagnostics_76pt_and_portrait_top_inset");
        [shell selectTabAtIndex:2];
        BOOL tabOk = (shell.selectedIndex == 2 && shell.selectedViewController == shell.gpuTermVC);
        [shell selectTabAtIndex:3];
        BOOL workTabOk = (shell.selectedIndex == 3 && shell.selectedViewController == shell.workspaceVC);
        [shell selectTabAtIndex:4];
        BOOL telTabOk = (shell.selectedIndex == 4 && shell.selectedViewController == shell.telemetryVC);
        [shell selectTabAtIndex:0];
        assertCheck(tabOk && workTabOk && telTabOk && shell.tabItems.count == 6,
                    @"ApplianceShell.6_tabs_and_switching_v200");

        /* v2.0.0 Layer 5 UI: K93DashboardGridView portrait fix, SettingsForm, SplitView & ShortcutHUD */
        K93DashboardGridView *pgrid = [[K93DashboardGridView alloc] initWithFrame:CGRectMake(0, 0, 768, 1024) theme:day];
        pgrid.topContentInset = 76.0f;
        [pgrid layoutIfNeeded];
        assertCheck(pgrid.isPortraitLayout && pgrid.effectiveGridInsets.top >= 76.0f,
                    @"DashboardGridView.v200_portrait_top_padding_safe");

        K93FormRow *fHost = [K93FormRow textRowWithKey:@"host" title:@"Host" value:@"127.0.0.1" placeholder:@"IP" keyboardType:UIKeyboardTypeURL onChange:nil];
        fHost.required = YES;
        K93FormRow *fTls = [K93FormRow toggleRowWithKey:@"tls" title:@"TLS" value:YES onChange:nil];
        K93FormRow *fSec = [K93FormRow secretRowWithKey:@"tok" title:@"Token" value:@"demo" placeholder:@"Secret" onChange:nil];
        K93FormRow *fPick = [K93FormRow pickerRowWithKey:@"mode" title:@"Mode" options:@[@"A", @"B"] selectedIndex:0 onChange:nil];
        K93FormSection *fSection = [K93FormSection sectionWithTitle:@"Config" rows:@[fHost, fTls, fSec, fPick]];
        K93SettingsFormViewController *formVC = [[K93SettingsFormViewController alloc] initWithSections:@[fSection] theme:day];
        formVC.view.frame = CGRectMake(0, 0, 640, 700);
        [formVC.view layoutIfNeeded];
        BOOL formValid = [formVC validateAllRows];
        [formVC setValue:@"" forKey:@"host"];
        BOOL formRejectsEmpty = ![formVC validateAllRows] && [formVC.validationErrorKeys containsObject:@"host"];
        [formVC setValue:@"127.0.0.1" forKey:@"host"];
        [formVC clearValidationErrors];
        assertCheck(formValid && formRejectsEmpty && [[formVC valueForKey:@"host"] isEqualToString:@"127.0.0.1"],
                    @"SettingsFormViewController.declarative_rows_and_validation");

        UIViewController *mVC = [[UIViewController alloc] init];
        UIViewController *dVC = [[UIViewController alloc] init];
        K93SplitViewController *splitVC = [[K93SplitViewController alloc] initWithMasterViewController:mVC
                                                                                  detailViewController:dVC
                                                                                                 theme:day];
        splitVC.view.frame = CGRectMake(0, 0, 1024, 768);
        [splitVC.view layoutIfNeeded];
        BOOL splitLandOk = splitVC.isLandscapeSplit && !splitVC.isCollapsedToDrawer && (mVC.k93_splitViewController == splitVC);
        splitVC.view.frame = CGRectMake(0, 0, 768, 1024);
        [splitVC.view setNeedsLayout];
        [splitVC.view layoutIfNeeded];
        [splitVC setDrawerOpen:YES animated:NO];
        BOOL splitPortOk = splitVC.isCollapsedToDrawer && splitVC.isDrawerOpen;
        [splitVC setDrawerOpen:NO animated:NO];
        assertCheck(splitLandOk && splitPortOk && !splitVC.isDrawerOpen,
                    @"SplitViewController.landscape_split_and_portrait_drawer");

        UIView *hudHost = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 1024, 768)];
        K93ShortcutHUDView *hud = [[K93ShortcutHUDView alloc] initWithTitle:@"Shortcuts"
                                                                     groups:[K93ShortcutHUDView defaultApplianceShortcutGroups]
                                                                      theme:day];
        [hud showInView:hudHost animated:NO];
        BOOL hudShown = hud.isVisible && ([K93ShortcutHUDView activeHUDInView:hudHost] == hud);
        [hud hideAnimated:NO];
        NSArray<UIKeyCommand *> *hudCmds = [K93ShortcutHUDView hudKeyCommandsWithToggleAction:@selector(description)
                                                                                dismissAction:@selector(description)];
        assertCheck(hudShown && !hud.isVisible && hudCmds.count == 4,
                    @"ShortcutHUDView.toggle_visibility_and_keyCommands");

        K93KeyboardAccessoryBar *kb = [[K93KeyboardAccessoryBar alloc] initWithPreset:K93KeyboardBarPresetTerminal theme:day];
        assertCheck(kb.items.count >= 8, @"KeyboardAccessoryBar.Terminal_preset_items");
        K93HardwareKeyRouter *router = [[K93HardwareKeyRouter alloc] init];
        [router bindCtrlLetter:@"c" handler:^{}];
        assertCheck([router keyCommandsForAction:@selector(description)].count == 1, @"HardwareKeyRouter.UIKeyCommand_binding");
    }

    /* 15. K93GLESContext + K93TerminalCore + K93GLESTerminalView + K93GLESFramebufferRenderer (6 assertions) */
    @autoreleasepool {
        K93GLESContext *gctx = [[K93GLESContext alloc] initStandalone];
        BOOL ctxOk = (gctx != nil && [gctx makeCurrent]);
        assertCheck(ctxOk, @"GLESContext.standalone_ES2_context");

        K93GLESShaderProgram *prog = nil;
        if (ctxOk) {
            NSString *vs = @"attribute vec2 aPos; void main() { gl_Position = vec4(aPos, 0.0, 1.0); }";
            NSString *fs = @"precision mediump float; void main() { gl_FragColor = vec4(0.1, 0.8, 0.4, 1.0); }";
            prog = [[K93GLESShaderProgram alloc] initWithVertexSource:vs fragmentSource:fs attributeBindings:@{@0: @"aPos"}];
        }
        assertCheck(prog != nil && prog.isValid, @"GLESShaderProgram.GLSL_ES_100_compile_link");
        [prog invalidate];

        K93GLESFramebufferRenderer *fbr = [[K93GLESFramebufferRenderer alloc] initWithGLESContext:gctx];
        BOOL fbrCfg = [fbr configureWithWidth:64 height:64 pixelFormat:K93GLESPixelFormatRGBA8];
        uint8_t patch[16 * 16 * 4];
        memset(patch, 0xFF, sizeof(patch));
        BOOL fbrDirty = fbrCfg && [fbr updateDirtyRect:CGRectMake(8, 8, 16, 16) pixels:patch stride:(16 * 4)];
        assertCheck(fbrCfg && fbrDirty && fbr.textureID != 0, @"GLESFramebufferRenderer.dirty_rect_glTexSubImage2D");

        BOOL rgb565Cfg = [fbr configureWithWidth:1440 height:900 pixelFormat:K93GLESPixelFormatRGB565];
        uint8_t odd565[7 * 64];
        memset(odd565, 0x5A, sizeof(odd565));
        BOOL rgb565Dirty = rgb565Cfg && [fbr updateDirtyRect:CGRectMake(3, 5, 13, 7) pixels:odd565 stride:64u];
        size_t capAfter1 = fbr.scratchBufferCapacity;
        BOOL rgb565Reuse = rgb565Dirty && [fbr updateDirtyRect:CGRectMake(7, 9, 11, 5) pixels:odd565 stride:64u] &&
                           fbr.scratchBufferCapacity == capAfter1;
        CGRect landRect = [fbr renderedContentRectForBounds:CGRectMake(0, 0, 1024, 768)];
        CGRect portRect = [fbr renderedContentRectForBounds:CGRectMake(0, 0, 768, 1024)];
        BOOL rectOk = (fabs(landRect.origin.y - 64.0) < 0.5 && fabs(landRect.size.height - 640.0) < 0.5 &&
                       fabs(portRect.origin.y - 272.0) < 0.5 && fabs(portRect.size.height - 480.0) < 0.5);
        assertCheck(rgb565Cfg && rgb565Reuse && fbr.pixelFormat == K93GLESPixelFormatRGB565 && rectOk,
                    @"GLESFramebufferRenderer.RGB565_odd_width_zero_alloc_and_contentRect");

        /* v2.0.0 Circular Waterfall uRowOffset zero-memmove verification */
        BOOL wfCfg = [fbr configureWithWidth:64 height:32 pixelFormat:K93GLESPixelFormatRGBA8];
        uint8_t wfRow[64 * 4];
        memset(wfRow, 0xCC, sizeof(wfRow));
        [fbr resetWaterfall];
        BOOL wfUp1 = wfCfg && [fbr uploadWaterfallRow:wfRow];
        float off1 = fbr.rowOffset;
        BOOL wfUp2 = wfUp1 && [fbr uploadWaterfallRow:wfRow];
        float off2 = fbr.rowOffset;
        [fbr trimScratchBuffer];
        assertCheck(wfUp2 && off1 > 0.0f && off2 != off1 && fbr.scratchBufferCapacity == 0u,
                    @"GLESFramebufferRenderer.v200_circular_waterfall_uRowOffset_and_trim");

        /* Offscreen FBO test for K93GLESNV12Renderer zero-copy CVOpenGLESTextureCache */
        BOOL nv12Ok = NO;
        if (ctxOk) {
            GLuint offFBO = 0, offTex = 0;
            glGenTextures(1, &offTex);
            glBindTexture(GL_TEXTURE_2D, offTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            glGenFramebuffers(1, &offFBO);
            glBindFramebuffer(GL_FRAMEBUFFER, offFBO);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, offTex, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                glViewport(0, 0, 64, 64);
                NSDictionary *nvAttrs = @{ (id)kCVPixelBufferIOSurfacePropertiesKey: @{} };
                CVPixelBufferRef nvPB = NULL;
                if (CVPixelBufferCreate(kCFAllocatorDefault, 64, 64,
                                        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                        (__bridge CFDictionaryRef)nvAttrs, &nvPB) == kCVReturnSuccess && nvPB) {
                    CVPixelBufferLockBaseAddress(nvPB, 0);
                    uint8_t *yp = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(nvPB, 0);
                    size_t ys = CVPixelBufferGetBytesPerRowOfPlane(nvPB, 0);
                    if (yp) memset(yp, 0x80, ys * 64u);
                    uint8_t *uvp = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(nvPB, 1);
                    size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(nvPB, 1);
                    if (uvp) memset(uvp, 0x80, uvs * 32u);
                    CVPixelBufferUnlockBaseAddress(nvPB, 0);

                    K93GLESNV12Renderer *nv12 = [[K93GLESNV12Renderer alloc] initWithGLESContext:gctx];
                    nv12Ok = [nv12 renderPixelBuffer:nvPB viewportSize:CGSizeMake(64, 64)] &&
                             nv12.renderedFrameCount == 1;
                    [nv12 invalidateGLResources];
                    CVPixelBufferRelease(nvPB);
                }
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (offFBO) glDeleteFramebuffers(1, &offFBO);
            if (offTex) glDeleteTextures(1, &offTex);
        }
        assertCheck(nv12Ok, @"GLESNV12Renderer.offscreen_NV12_CVOpenGLESTextureCache_render");

        [fbr invalidateGLResources];
        [gctx invalidate];

        K93GLESTerminalView *tv = [[K93GLESTerminalView alloc] initWithFrame:CGRectMake(0, 0, 512, 320)
                                                                        rows:24 cols:80 scrollbackLines:200];
        UIWindow *hostWin = [UIApplication sharedApplication].keyWindow;
        if (hostWin) {
            [hostWin insertSubview:tv atIndex:0];
            [tv layoutIfNeeded];
        }
        [tv feedUTF8String:@"\x1b[38;2;10;200;120mK93GLES\x1b[0m\r\n"];
        BOOL atlasOk = [tv rebuildGlyphAtlasIfNeeded];
        assertCheck(atlasOk && tv.atlasWidth == 512 && tv.atlasHeight == 512 && tv.atlasVRAMBytes == 262144u,
                    @"GLESTerminalView.512x512_GL_ALPHA_256KB_atlas");
        K93TerminalCell tc;
        assertCheck(k93_terminal_get_cell(tv.terminalCore, 0, 0, &tc) == 0 && tc.codepoint == 'K' && tc.fg_rgba == 0x0AC878FFu,
                    @"TerminalCore.truecolor_cell_exact");
        [tv renderFrameNow];
        BOOL drawOk = (tv.glesContext.drawableWidth > 0)
            ? (tv.lastFrameDrawCalls >= 1 && tv.lastFrameDrawCalls <= 2)
            : (atlasOk && tv.lastFrameDrawCalls <= 2);
        assertCheck(drawOk, @"GLESTerminalView.batched_draw_calls_1_to_2");
        [tv pauseRendering];
        if (hostWin) {
            [tv removeFromSuperview];
        }
    }
    }); /* end k93_st_run_on_main */

    /* 16. K93H264Parser + VideoToolbox Hardware H.264 Encoder/Decoder Loopback (5 assertions) */
    @autoreleasepool {
        const uint8_t annexb[] = {
            0x00,0x00,0x00,0x01, 0x67,0x42,0xC0,0x1F,
            0x00,0x00,0x01,      0x68,0xCE,0x3C,0x80,
            0x00,0x00,0x00,0x01, 0x65,0x88,0x84,0x00,0x10
        };
        uint8_t avcc[64];
        size_t avccLen = 0;
        assertCheck(k93_h264_annexb_to_avcc(annexb, sizeof(annexb), avcc, sizeof(avcc), &avccLen) == 0 && avccLen > 0,
                    @"H264Parser.AnnexB_to_AVCC");

        K93TSMuxer mux;
        k93_ts_muxer_init(&mux);
        int tsCount = 0;
        int np = k93_ts_write_h264_frame(&mux, annexb, sizeof(annexb), 90000, 90000, 1, k93_st_ts_cb, &tsCount);
        assertCheck(np >= 3 && tsCount == np, @"H264Parser.MPEGTS_188B_muxer");

        K93RTPPacketizer rtp;
        k93_rtp_init(&rtp, 0xAABBCCDDu, 96, 1400);
        uint8_t bigNal[3200];
        bigNal[0] = 0x65;
        memset(bigNal + 1, 0x55, sizeof(bigNal) - 1);
        int rtpCount = 0;
        int nr = k93_rtp_packetize_nal(&rtp, bigNal, sizeof(bigNal), 90000, 1, k93_st_rtp_cb, &rtpCount);
        assertCheck(nr >= 3 && rtpCount == nr, @"H264Parser.RTP_FUA_packetizer");

        NSString *vtSummary = nil;
        BOOL vtOk = [K93KitDemoShell runVideoToolboxLoopbackSummary:&vtSummary];
        assertCheck(vtOk, [NSString stringWithFormat:@"VideoToolbox.H264_hw_encode_decode_loopback (%@)", vtSummary ?: @""]);

        K93H264Decoder *dlDec = [[K93H264Decoder alloc] initWithMode:K93H264DecoderModeDisplayLayer];
        BOOL decSyncDefault = (dlDec != nil && dlDec.displayLayer != nil && dlDec.asynchronousDecompression == NO);
        [dlDec trimMemory];
        assertCheck(decSyncDefault && dlDec.stagingBufferCapacity == 0u,
                    @"H264Decoder.v200_sync_default_trimMemory_and_displayLayer");
        [dlDec invalidate];
    }

    /* 17. K93DSP (Accelerate/vDSP NEON) + K93AudioEngine + K93MIDIClient OSC (6 assertions) */
    @autoreleasepool {
        const size_t N = 256;
        float sig[256], re[256], im[256], db[129];
        for (size_t i = 0; i < N; i++) {
            sig[i] = cosf(6.2831853f * 7.0f * (float)i / (float)N);
        }
        K93DSPFFTPlan *plan = k93_dsp_fft_create(N);
        BOOL fftOk = (plan != NULL && k93_dsp_fft_forward(plan, sig, NULL, re, im) == 0);
        float peak = fftOk ? sqrtf(re[7] * re[7] + im[7] * im[7]) : 0.0f;
        assertCheck(fftOk && fabsf(peak - 128.0f) < 0.05f, @"DSP.vDSP_NEON_FFT_256_peak_exact");
        k93_dsp_power_spectrum_db(re, im, N, db, 129, -120.0f);
        assertCheck(fabsf(db[7] - (-6.02f)) < 0.1f, @"DSP.power_spectrum_dBFS");
        k93_dsp_fft_destroy(plan);

        uint8_t iq8[2] = {0, 255};
        float fi = 0.0f, fq = 0.0f;
        k93_dsp_iq_u8_to_float(iq8, 1, &fi, &fq);
        assertCheck(fabsf(fi + 1.0f) < 0.01f && fabsf(fq - 1.0f) < 0.01f, @"DSP.iq_u8_to_float");

        K93AudioEngine *audio = [[K93AudioEngine alloc] initWithPlaybackSampleRate:48000.0
                                                                 captureSampleRate:16000.0
                                                                 ringCapacityBytes:16384u];
        int16_t pcm[64];
        memset(pcm, 0x12, sizeof(pcm));
        size_t written = [audio writePlaybackPCM:pcm byteLength:sizeof(pcm)];
        assertCheck(audio != nil && written == sizeof(pcm) && k93_byte_ring_available(audio.playbackRing) == sizeof(pcm),
                    @"AudioEngine.init_and_playback_ring");
        [audio stopAll];

        K93AudioEngine *auEngine = [[K93AudioEngine alloc] initWithPlaybackSampleRate:48000.0
                                                                    captureSampleRate:16000.0
                                                                    ringCapacityBytes:16384u
                                                                          backendMode:K93AudioBackendModeAudioUnit];
        size_t auWritten = [auEngine writePlaybackPCM:pcm byteLength:sizeof(pcm)];
        assertCheck(auEngine != nil &&
                    auEngine.backendMode == K93AudioBackendModeAudioUnit &&
                    auEngine.estimatedLatencyMs > 0.0 &&
                    auEngine.estimatedLatencyMs < 15.0 &&
                    auWritten == sizeof(pcm) &&
                    auEngine.playbackBufferedBytes == sizeof(pcm),
                    @"AudioEngine.v200_AudioUnit_RemoteIO_sub15ms_lockfree_ring");
        [auEngine stopAll];

        K93OSCArg args[3];
        args[0].type = K93_OSC_TYPE_INT32;  args[0].value.i = 42;
        args[1].type = K93_OSC_TYPE_FLOAT;  args[1].value.f = 0.75f;
        args[2].type = K93_OSC_TYPE_STRING; args[2].value.s = "k93";
        uint8_t oscBuf[128];
        size_t oscLen = 0;
        K93OSCMessage oscDec;
        char strBuf[128];
        BOOL oscCodecOk = (k93_osc_encode("/k93/fader", args, 3, oscBuf, sizeof(oscBuf), &oscLen) == 0 &&
                           k93_osc_decode(oscBuf, oscLen, &oscDec, strBuf, sizeof(strBuf)) == 0 &&
                           strcmp(oscDec.address, "/k93/fader") == 0 && oscDec.arg_count == 3 &&
                           oscDec.args[0].value.i == 42 && fabsf(oscDec.args[1].value.f - 0.75f) < 1e-5f &&
                           strcmp(oscDec.args[2].value.s, "k93") == 0);
        assertCheck(oscCodecOk, @"MIDIClient.OSC_encode_decode_i_f_s");

        K93MIDIClient *midi = [[K93MIDIClient alloc] initWithClientName:@"K93SelfTest"];
        NSError *oscErr = nil;
        dispatch_semaphore_t oscSem = dispatch_semaphore_create(0);
        __block BOOL oscRx = NO;
        midi.onOSCMessage = ^(NSString *address, NSArray *arguments, NSString *senderHost) {
            (void)senderHost;
            if ([address isEqualToString:@"/k93/ping"] && arguments.count == 1) {
                oscRx = YES;
                dispatch_semaphore_signal(oscSem);
            }
        };
        if ([midi startOSCListenerOnPort:0 error:&oscErr] && midi.oscListenPort > 0) {
            [midi sendOSCAddress:@"/k93/ping" args:args count:1 toHost:@"127.0.0.1" port:midi.oscListenPort error:&oscErr];
            (void)k93_st_wait_sem(oscSem, 1.5);
        }
        [midi invalidate];
        assertCheck(oscRx, @"MIDIClient.UDP_OSC_127.0.0.1_loopback");
    }

    /* 18. v2.0.0 Deep Telemetry Flight Recorder, Redaction, LAN HTTP & Inspector (5 assertions) */
    @autoreleasepool {
        NSString *telBase = [tmpRoot stringByAppendingPathComponent:@"tel_test"];
        K93TelemetryRecorder *rec = [[K93TelemetryRecorder alloc] initWithAppName:@"K93SelfTest"
                                                                       appVersion:@K93_APPLIANCE_KIT_VERSION_STRING
                                                                    baseDirectory:telBase];
        [rec registerEphemeralSecret:@"ephemeral-canary-8842"];
        [rec startSessionWithMetadata:@{@"suite": @"v200"}];
        [rec recordStateTransitionFrom:@"idle" to:@"connected" subsystem:@"net" reason:@"test" fields:nil];
        [rec recordNetworkStage:@"tls_handshake" subsystem:@"net" host:@"127.0.0.1" port:443 durationMs:12.5 errorCode:0 sysErrno:0 detail:@"password=leak-test-pw1 ephemeral-canary-8842" fields:@{@"token": @"secret-token-xyz"}];
        K93TelemetryPerfSnapshot ps;
        k93_telemetry_perf_snapshot_init(&ps);
        ps.fps = 60.0;
        ps.rtt_ms = 8.4;
        ps.decode_ms = 3.1;
        ps.rss_mb = 11.2;
        [rec recordPerfSnapshot:ps subsystem:@"video" extraFields:nil];
        [rec flush];

        NSString *jsonlText = [NSString stringWithContentsOfFile:rec.activeSessionPath
                                                        encoding:NSUTF8StringEncoding
                                                           error:nil];
        BOOL redactedOk = (jsonlText.length > 0 &&
                           ![jsonlText containsString:@"ephemeral-canary-8842"] &&
                           ![jsonlText containsString:@"leak-test-pw1"] &&
                           ![jsonlText containsString:@"secret-token-xyz"]);
        assertCheck(redactedOk, @"TelemetryRecorder.JSONL_persisted_and_secrets_redacted");

        K93TelemetryPostmortemSummary pm = [rec postmortemSummary];
        assertCheck(pm.total_events >= 3 && pm.metrics[K93_TELEMETRY_METRIC_FPS].total_samples >= 1,
                    @"TelemetryRecorder.postmortem_summary_and_histograms");

        NSInteger httpStatus = 0;
        NSString *httpCT = nil;
        NSData *httpBody = nil;
        BOOL routeSessions = [rec handleHTTPMethod:@"GET" path:@"/api/telemetry/sessions" query:nil
                                        statusCode:&httpStatus contentType:&httpCT filename:nil responseBody:&httpBody];
        BOOL routeLatest = [rec handleHTTPMethod:@"GET" path:@"/api/telemetry/latest" query:@"limit=10"
                                      statusCode:&httpStatus contentType:&httpCT filename:nil responseBody:&httpBody];
        assertCheck(routeSessions && routeLatest && httpStatus == 200 && httpBody.length > 0,
                    @"TelemetryRecorder.HTTP_api_sessions_and_latest");

        K93LANServerConfig tcfg;
        k93_server_config_init(&tcfg, 0);
        tcfg.bind_address = "127.0.0.1";
        K93LANServer *tsrv = k93_server_create(&tcfg);
        BOOL regOk = (tsrv != NULL && [rec registerRoutesOnLANServer:tsrv]);
        if (tsrv) k93_server_destroy(tsrv);
        assertCheck(regOk, @"TelemetryRecorder.registerRoutesOnLANServer");

        __block BOOL inspOk = NO;
        k93_st_run_on_main(^{
            K93TelemetryInspectorViewController *insp =
                [[K93TelemetryInspectorViewController alloc] initWithRecorder:rec
                                                                        theme:[K93Theme themeForMode:K93ThemeModeDay]];
            insp.view.frame = CGRectMake(0, 0, 1024, 768);
            [insp.view layoutIfNeeded];
            [insp refreshTelemetry];
            NSString *expPath = [insp triggerExportBundle];
            inspOk = (insp.tableView != nil && expPath.length > 0 && [[NSFileManager defaultManager] fileExistsAtPath:expPath]);
        });
        assertCheck(inspOk, @"TelemetryInspectorVC.render_and_export_bundle");
        [rec clearEphemeralSecrets];
    }

    /* 19. v2.0.0 Modern Crypto (PBKDF2/HKDF/ChaCha20-Poly1305/X25519/Ed25519/TOTP) & K93SecretStore (5 assertions) */
    @autoreleasepool {
        uint8_t dk[32], okm[42], ikm[22];
        memset(ikm, 0x0b, sizeof(ikm));
        const uint8_t hkSalt[13] = { 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c };
        const uint8_t hkInfo[10] = { 0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9 };
        const uint8_t expPBKDF2[32] = {
            0x12,0x0f,0xb6,0xcf,0xfc,0xf8,0xb3,0x2c,0x43,0xe7,0x22,0x52,0x56,0xc4,0xf8,0x37,
            0xa8,0x65,0x48,0xc9,0x2c,0xcc,0x35,0x48,0x08,0x05,0x98,0x7c,0xb7,0x0b,0xe1,0x7b
        };
        const uint8_t expHKDF[42] = {
            0x3c,0xb2,0x5f,0x25,0xfa,0xac,0xd5,0x7a,0x90,0x43,0x4f,0x64,0xd0,0x36,0x2f,0x2a,
            0x2d,0x2d,0x0a,0x90,0xcf,0x1a,0x5a,0x4c,0x5d,0xb0,0x2d,0x56,0xec,0xc4,0xc5,0xbf,
            0x34,0x00,0x72,0x08,0xd5,0xb8,0x87,0x18,0x58,0x65
        };
        BOOL kdfOk = (k93_pbkdf2_hmac_sha256("password", 8, (const uint8_t *)"salt", 4, 1, dk, 32) == 0 &&
                      k93_ct_equal(dk, expPBKDF2, 32) == 1 &&
                      k93_hkdf_sha256(hkSalt, sizeof(hkSalt), ikm, sizeof(ikm), hkInfo, sizeof(hkInfo), okm, sizeof(okm)) == 0 &&
                      k93_ct_equal(okm, expHKDF, sizeof(expHKDF)) == 1);
        assertCheck(kdfOk, @"CryptoV2.PBKDF2_and_HKDF_SHA256");

        uint8_t ckey[32], cnonce[12], cct[16], cpt[16], ctag[16];
        memset(ckey, 0x42, sizeof(ckey));
        memset(cnonce, 0x07, sizeof(cnonce));
        const uint8_t msg16[] = "K93ApplianceV200";
        BOOL chachaOk = (k93_chacha20_poly1305_encrypt(ckey, cnonce, (const uint8_t *)"aad", 3, msg16, 16, cct, ctag) == 0 &&
                         k93_chacha20_poly1305_decrypt(ckey, cnonce, (const uint8_t *)"aad", 3, cct, 16, ctag, cpt) == 0 &&
                         k93_ct_equal(cpt, msg16, 16) == 1);
        cct[0] ^= 0xFF;
        chachaOk = chachaOk && (k93_chacha20_poly1305_decrypt(ckey, cnonce, (const uint8_t *)"aad", 3, cct, 16, ctag, cpt) != 0);
        k93_secure_zero(ckey, sizeof(ckey));
        assertCheck(chachaOk && ckey[0] == 0, @"CryptoV2.ChaCha20_Poly1305_tamper_and_secure_zero");

        uint8_t pubA[32], secA[32], pubB[32], secB[32], shAB[32], shBA[32];
        BOOL xOk = (k93_x25519_keypair(pubA, secA) == 0 &&
                    k93_x25519_keypair(pubB, secB) == 0 &&
                    k93_x25519_shared_secret(secA, pubB, shAB) == 0 &&
                    k93_x25519_shared_secret(secB, pubA, shBA) == 0 &&
                    k93_ct_equal(shAB, shBA, 32) == 1);
        uint8_t edPub[32], edSeed[32], edSig[64];
        BOOL edOk = (k93_ed25519_keypair(edPub, edSeed) == 0 &&
                     k93_ed25519_sign(edSeed, msg16, 16, edSig) == 0 &&
                     k93_ed25519_verify(edPub, msg16, 16, edSig) == 0);
        assertCheck(xOk && edOk, @"CryptoV2.X25519_ECDH_and_Ed25519_sign_verify");

        const uint8_t totpKey[] = "12345678901234567890";
        uint32_t code = 0;
        BOOL totpOk = (k93_totp_generate(totpKey, 20, 59, 30, K93_TOTP_SHA1, 8, &code) == 0 &&
                       code == 94287082u &&
                       k93_totp_verify(totpKey, 20, 59, 30, 1, K93_TOTP_SHA1, 8, code) == 1);
        assertCheck(totpOk, @"CryptoV2.TOTP_RFC6238_vector");

        NSString *vaultPath = [tmpRoot stringByAppendingPathComponent:@"secrets.vault"];
        K93SecretStore *ss = [[K93SecretStore alloc] initWithService:@"org.olekkut.k93.selftest"
                                                         backendMode:K93SecretStoreBackendEncryptedFileOnly
                                                    fallbackFilePath:vaultPath];
        NSError *ssErr = nil;
        BOOL saved = [ss setString:@"k93-vault-pass-v2" forAccount:@"host1" error:&ssErr];
        NSString *got = [ss stringForAccount:@"host1" error:&ssErr];
        NSData *rawVault = [NSData dataWithContentsOfFile:vaultPath];
        NSData *needle = [@"k93-vault-pass-v2" dataUsingEncoding:NSUTF8StringEncoding];
        BOOL noPlaintext = (rawVault.length > 0 &&
                            [rawVault rangeOfData:needle options:0 range:NSMakeRange(0, rawVault.length)].location == NSNotFound);
        BOOL migrated = NO;
        NSString *resMig = [ss resolveOrMigratePlaintextSecret:@"legacy-pw-9"
                                                    forAccount:@"host2"
                                                       service:nil
                                                    didMigrate:&migrated
                                                         error:&ssErr];
        assertCheck(saved && [got isEqualToString:@"k93-vault-pass-v2"] && noPlaintext && migrated && [resMig isEqualToString:@"legacy-pw-9"],
                    @"SecretStore.AES256_GCM_vault_zero_plaintext_and_migration");
    }

    /* 20. v2.0.0 UDP/WOL, Bonjour K93LANDiscovery, TLS Session Cache & Keep-Alive Pool (4 assertions) */
    @autoreleasepool {
        uint8_t wol[K93_UDP_WOL_PACKET_LEN];
        BOOL wolOk = (k93_udp_build_wol_packet_from_str("AA:BB:CC:DD:EE:FF", wol) == K93_UDP_OK &&
                      wol[0] == 0xFF && wol[5] == 0xFF && wol[6] == 0xAA && wol[101] == 0xFF);
        K93UDPSocketConfig ucfg;
        k93_udp_config_init(&ucfg, K93_UDP_FAMILY_IPV4);
        K93UDPSocket *rx = NULL, *tx = NULL;
        BOOL udpOk = NO;
        if (k93_udp_open(&ucfg, &rx) == K93_UDP_OK && k93_udp_bind(rx, "127.0.0.1", 0) == K93_UDP_OK &&
            k93_udp_open(&ucfg, &tx) == K93_UDP_OK) {
            uint16_t uport = k93_udp_local_port(rx);
            char rbuf[32];
            K93UDPAddress srcAddr;
            if (k93_udp_sendto(tx, "k93udp", 6, "127.0.0.1", uport) == 6 &&
                k93_udp_wait_readable(rx, 500) == 1 &&
                k93_udp_recvfrom(rx, rbuf, sizeof(rbuf), &srcAddr, 500) == 6 &&
                memcmp(rbuf, "k93udp", 6) == 0) {
                udpOk = YES;
            }
        }
        k93_udp_close(tx);
        k93_udp_close(rx);
        assertCheck(wolOk && udpOk, @"UDPSocket.WOL_magic_packet_and_loopback_datagram");

        K93LANDiscovery *disc = [[K93LANDiscovery alloc] init];
        K93LANDiscoveredService *s1 = [[K93LANDiscoveredService alloc] initWithName:@"DeskHost"
                                                                        serviceType:K93LANServiceTypeK93Beam
                                                                             domain:K93LANDomainLocal
                                                                           hostName:@"desk.local"
                                                                        ipv4Address:@"127.0.0.1"
                                                                        ipv6Address:nil
                                                                               port:49300
                                                                      txtRecordDict:@{@"tls": @"0"}
                                                                           lastSeen:[NSDate date]];
        BOOL ins = [disc upsertDiscoveredService:s1];
        BOOL upd = ![disc upsertDiscoveredService:s1];
        BOOL rem = [disc removeDiscoveredServiceWithKey:s1.serviceKey];
        assertCheck(ins && upd && rem && [K93LANDiscovery defaultServiceTypes].count >= 7,
                    @"LANDiscovery.presets_dedup_and_upsert_remove");

        K93TLSSessionCache *scache = k93_tls_session_cache_create(8, 60);
        uint8_t sblob[8] = {1,2,3,4,5,6,7,8}, sgot[16];
        size_t sgotLen = 0;
        BOOL cacheOk = (scache != NULL &&
                        k93_tls_session_cache_put(scache, "k1", sblob, 8, 0) == K93_STREAM_OK &&
                        k93_tls_session_cache_get(scache, "k1", sgot, sizeof(sgot), &sgotLen) == K93_STREAM_OK &&
                        sgotLen == 8 && memcmp(sgot, sblob, 8) == 0);
        k93_tls_session_cache_free(scache);
        assertCheck(cacheOk, @"TLSStream.v200_session_ticket_cache_roundtrip");

        K93StreamPool *spool = k93_stream_pool_create(4, 15000);
        K93StreamPoolStats pstats;
        if (spool) k93_stream_pool_stats(spool, &pstats);
        BOOL poolOk = (spool != NULL && pstats.max_idle == 4 &&
                       [[K93NetClient sharedClient] poolStatistics] != nil);
        k93_stream_pool_free(spool);
        assertCheck(poolOk, @"NetClient.v200_keepalive_pool_and_stats");
    }

    /* Cleanup temp directory & flush caches before final Peak RSS check */
    [fm removeItemAtPath:tmpRoot error:nil];
    [[K93MemoryCoordinator sharedCoordinator] handleMemoryTier:K93MemoryTier1];

    /* 21. Final Peak RSS Budget Assertion (< 25.0 MB) */
    K93MemoryCoordinator *mcFinal = [K93MemoryCoordinator sharedCoordinator];
    double curMB = (double)[mcFinal currentRSSBytes] / (1024.0 * 1024.0);
    double peakMB = (double)[mcFinal peakRSSBytes] / (1024.0 * 1024.0);
    assertCheck(peakMB < 25.0, [NSString stringWithFormat:@"MemoryBudget.peak_RSS_under_25MB (peak=%.2f MB, cur=%.2f MB)", peakMB, curMB]);

    printf("SELFTEST_SUMMARY passed=%ld failed=%ld current_rss_mb=%.2f peak_rss_mb=%.2f\n",
           (long)passed, (long)failed, curMB, peakMB);
    fflush(stdout);

    K93SelfTestSummary summary;
    summary.passed = passed;
    summary.failed = failed;
    summary.currentRSSMB = curMB;
    summary.peakRSSMB = peakMB;
    return summary;
}

/* =========================================================================
 * Live 1024x768 Preview Renderer (8 PNGs)
 * ========================================================================= */

+ (int)renderPreviewsToDirectory:(NSString *)outDir window:(nullable UIWindow *)window {
    if (outDir.length == 0) {
        fprintf(stderr, "RENDER_PREVIEWS_ERROR: missing output directory\n");
        return 1;
    }

    NSFileManager *fm = [NSFileManager defaultManager];
    NSError *dirErr = nil;
    if (![fm createDirectoryAtPath:outDir withIntermediateDirectories:YES attributes:nil error:&dirErr]) {
        fprintf(stderr, "RENDER_PREVIEWS_ERROR: cannot create %s\n", outDir.UTF8String);
        return 1;
    }

    const CGRect canvasRect = CGRectMake(0.0f, 0.0f, 1024.0f, 768.0f);
    K93Theme *dayTheme = [K93Theme themeForMode:K93ThemeModeDay];
    K93Theme *nightTheme = [K93Theme themeForMode:K93ThemeModeNight];

    __block int okCount = 0;
    __block int failCount = 0;
    void (^recordPNG)(NSString *, BOOL, NSUInteger) = ^(NSString *fname, BOOL ok, NSUInteger bytes) {
        if (ok && bytes > 2048u) {
            okCount++;
            printf("[PREVIEW PASS] %s (%lu bytes, 1024x768)\n", fname.UTF8String, (unsigned long)bytes);
        } else {
            failCount++;
            printf("[PREVIEW FAIL] %s (ok=%d bytes=%lu)\n", fname.UTF8String, ok, (unsigned long)bytes);
        }
        fflush(stdout);
    };

    /* 01_dashboard_day.png: 12x8 Dashboard grid in Day Paper theme */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:dayTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = dayTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:dayTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:0];
        [shell.dashboardVC refreshTelemetry];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        k93_st_tick_runloop(0.08);

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"01_dashboard_day.png"];
        BOOL ok = k93_st_save_view_png(stage, p, &bytes);
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"01_dashboard_day.png", ok, bytes);
    }

    /* 02_dashboard_night_menu.png: Night IPS theme with sharp background + frosted Menu sheet */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:nightTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = nightTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:nightTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:0];
        [shell.dashboardVC refreshTelemetry];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        k93_st_tick_runloop(0.08);

        K93MenuSheetController *menu = [shell.dashboardVC buildShowcaseMenuForTheme:nightTheme];
        [menu setAnchorView:stage rect:CGRectMake(canvasRect.size.width - 68.0f, 22.0f, 44.0f, 44.0f)];
        [menu beginAppearanceTransition:YES animated:NO];
        menu.view.frame = canvasRect;
        [stage addSubview:menu.view];
        [menu endAppearanceTransition];
        [menu.view setNeedsLayout];
        [menu.view layoutIfNeeded];
        [menu captureBackdropFromView:shell.view];
        menu.scrimControl.alpha = 1.0f;
        menu.cardContainerView.alpha = 1.0f;
        menu.cardContainerView.transform = CGAffineTransformIdentity;
        k93_st_tick_runloop(0.06);

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"02_dashboard_night_menu.png"];
        BOOL ok = k93_st_save_view_png(stage, p, &bytes);
        [menu releaseFrostedBackdrop];
        [menu beginAppearanceTransition:NO animated:NO];
        [menu.view removeFromSuperview];
        [menu endAppearanceTransition];
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"02_dashboard_night_menu.png", ok, bytes);
    }

    /* 03_markdown_coretext.png: K93RichTextView with headings, GFM table, thinking card & code block */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:dayTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = dayTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:dayTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:1];
        [shell.markdownVC.richTextView setThinkingBlockExpanded:YES atBlockIndex:0];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        k93_st_tick_runloop(0.08);

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"03_markdown_coretext.png"];
        BOOL ok = k93_st_save_view_png(stage, p, &bytes);
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"03_markdown_coretext.png", ok, bytes);
    }

    /* 04_gles2_terminal_keybar.png: Live GLES2 Terminal (composited via glReadPixels snapshotImage) + Keybar */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:nightTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = nightTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:nightTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:2];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        [shell.gpuTermVC.terminalView rebuildGlyphAtlasIfNeeded];
        [shell.gpuTermVC.terminalView renderFrameNow];
        k93_st_tick_runloop(0.08);

        /* Composite live GLES2 glReadPixels image into the terminal frame so CAEAGLLayer is never black */
        UIImage *glImg = [shell.gpuTermVC.terminalView snapshotImage];
        UIImageView *glOverlay = nil;
        if (glImg) {
            CGRect termRect = [shell.gpuTermVC.terminalView convertRect:shell.gpuTermVC.terminalView.bounds toView:stage];
            glOverlay = [[UIImageView alloc] initWithFrame:termRect];
            glOverlay.image = glImg;
            glOverlay.contentMode = UIViewContentModeScaleToFill;
            [stage addSubview:glOverlay];
        }

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"04_gles2_terminal_keybar.png"];
        BOOL ok = (glImg != nil) && k93_st_save_view_png(stage, p, &bytes);
        [glOverlay removeFromSuperview];
        [shell.gpuTermVC.terminalView pauseRendering];
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"04_gles2_terminal_keybar.png", ok, bytes);
    }

    /* 05_number_picker_alert.png: Night IPS K93NumberPickerSheetController verifying crisp readable wheel + steppers */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:nightTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = nightTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:nightTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:0];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        k93_st_tick_runloop(0.06);

        K93NumberPickerSheetController *picker = [shell.dashboardVC buildShowcasePickerForTheme:nightTheme];
        [picker beginAppearanceTransition:YES animated:NO];
        picker.view.frame = canvasRect;
        [stage addSubview:picker.view];
        [picker endAppearanceTransition];
        [picker.view setNeedsLayout];
        [picker.view layoutIfNeeded];
        [picker.pickerView reloadData];
        [picker.pickerView setNeedsLayout];
        [picker.pickerView layoutIfNeeded];
        [picker captureBackdropFromView:shell.view];
        picker.scrimControl.alpha = 1.0f;
        picker.cardContainerView.alpha = 1.0f;
        picker.cardContainerView.transform = CGAffineTransformIdentity;
        k93_st_tick_runloop(0.08);

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"05_number_picker_alert.png"];
        BOOL ok = k93_st_save_view_png(stage, p, &bytes);
        [picker releaseFrostedBackdrop];
        [picker beginAppearanceTransition:NO animated:NO];
        [picker.view removeFromSuperview];
        [picker endAppearanceTransition];
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"05_number_picker_alert.png", ok, bytes);
    }

    /* 06_diagnostics_immortal_tls.png: K93DiagnosticsViewController showing Mach RSS, Tiers, Battery & Mbed TLS CA roots */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:dayTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = dayTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:dayTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:5];
        [shell.diagnosticsVC refreshMetrics];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        k93_st_tick_runloop(0.08);

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"06_diagnostics_immortal_tls.png"];
        BOOL ok = k93_st_save_view_png(stage, p, &bytes);
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"06_diagnostics_immortal_tls.png", ok, bytes);
    }

    /* 07_workspace_split_settings.png: Adaptive K93SplitViewController + Bonjour Discovery + Settings Form */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:dayTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = dayTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:dayTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:3];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        k93_st_tick_runloop(0.08);

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"07_workspace_split_settings.png"];
        BOOL ok = k93_st_save_view_png(stage, p, &bytes);
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"07_workspace_split_settings.png", ok, bytes);
    }

    /* 08_telemetry_inspector.png: K93TelemetryInspectorViewController with Postmortem Summary & Log Stream */
    @autoreleasepool {
        [K93GlassAssetFactory prebakeAssetsForTheme:nightTheme];
        UIView *stage = [[UIView alloc] initWithFrame:canvasRect];
        stage.backgroundColor = nightTheme.canvasColor;
        if (window) [window addSubview:stage];

        K93KitDemoShell *shell = [[K93KitDemoShell alloc] initWithTheme:nightTheme];
        [shell beginAppearanceTransition:YES animated:NO];
        shell.view.frame = canvasRect;
        [stage addSubview:shell.view];
        [shell endAppearanceTransition];
        [shell selectTabAtIndex:4];
        [shell.telemetryVC refreshTelemetry];
        [shell.view setNeedsLayout];
        [shell.view layoutIfNeeded];
        k93_st_tick_runloop(0.08);

        NSUInteger bytes = 0;
        NSString *p = [outDir stringByAppendingPathComponent:@"08_telemetry_inspector.png"];
        BOOL ok = k93_st_save_view_png(stage, p, &bytes);
        [shell beginAppearanceTransition:NO animated:NO];
        [shell.view removeFromSuperview];
        [shell endAppearanceTransition];
        [stage removeFromSuperview];
        recordPNG(@"08_telemetry_inspector.png", ok, bytes);
    }

    [K93GlassAssetFactory clearCache];
    printf("RENDER_PREVIEWS_DONE passed=%d failed=%d dir=%s\n", okCount, failCount, outDir.UTF8String);
    fflush(stdout);
    return (failCount == 0 && okCount == 8) ? 0 : 1;
}

@end
