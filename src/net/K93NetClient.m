#import "net/K93NetClient.h"
#import "runtime/K93TelemetryRecorder.h"

#include "core/K93Crypto.h"
#include "core/K93SQLite.h"
#include "net/K93HTTPParser.h"
#include "net/K93SSEParser.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

NSString * const K93NetErrorDomain                   = @"org.olekkut.k93kit.net";
NSString * const K93NetCABundleDidChangeNotification = @"K93NetCABundleDidChangeNotification";
NSString * const K93NetCustomCABundleURLKey          = @"k93kit_custom_ca_bundle_url";

static NSString * const kK93DefaultUserAgent         = @"K93ApplianceKit/2.0 (iPad2; iOS 8.4.1)";
static const size_t kK93MaxInMemoryBodyBytes         = 16u * 1024u * 1024u;
static const size_t kK93MaxDecompressedBodyBytes     = 16u * 1024u * 1024u;
static const NSUInteger kK93MaxSSECoalesceBytes      = 256u * 1024u;

static NSString * const kK93MemCoordTierNote         = @"K93MemoryCoordinatorDidTriggerTierNotification";
static NSString * const kK93MemCoordTierKey          = @"tier";
static NSString * const kK93AppMemWarningNote        = @"UIApplicationDidReceiveMemoryWarningNotification";
static NSString * const kK93AppDidEnterBgNote        = @"UIApplicationDidEnterBackgroundNotification";

#pragma mark - Helpers

static void k93_net_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0u) {
        *p++ = 0u;
    }
}

static uint64_t k93_now_ms_net(void) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) return 0u;
    return (uint64_t)tv.tv_sec * 1000u + (uint64_t)(tv.tv_usec / 1000);
}

static uint32_t k93_elapsed_ms_net(uint64_t startMs, uint64_t endMs) {
    if (endMs <= startMs) return 0u;
    uint64_t diff = endMs - startMs;
    return (diff > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)diff;
}

static uint32_t k93_clamp_timeout_ms(NSTimeInterval sec, uint32_t defaultMs) {
    if (!isfinite(sec) || sec <= 0.0) return defaultMs;
    if (sec < 0.1) sec = 0.1;
    if (sec > 3600.0) sec = 3600.0;
    return (uint32_t)(sec * 1000.0);
}

static NSString *k93_format_host_header(const K93URL *parsed) {
    if (!parsed) return @"";
    if (parsed->is_ipv6) {
        return parsed->has_explicit_port
            ? [NSString stringWithFormat:@"[%s]:%u", parsed->host, (unsigned int)parsed->port]
            : [NSString stringWithFormat:@"[%s]", parsed->host];
    }
    return parsed->has_explicit_port
        ? [NSString stringWithFormat:@"%s:%u", parsed->host, (unsigned int)parsed->port]
        : [NSString stringWithUTF8String:parsed->host];
}

static NSString *k93_string_from_cstr_lossy(const char *s) {
    if (!s) return @"";
    NSString *str = [NSString stringWithUTF8String:s];
    if (!str) {
        str = [NSString stringWithCString:s encoding:NSISOLatin1StringEncoding];
    }
    return str ?: @"";
}

static K93NetRequest *k93_snapshot_request(K93NetRequest *req) {
    K93NetRequest *snap = [[K93NetRequest alloc] init];
    snap.method = req.method.length > 0 ? [req.method copy] : @"GET";
    snap.urlString = req.urlString ? [req.urlString copy] : @"";
    if (req.headers) {
        NSMutableDictionary<NSString *, NSString *> *hcopy =
            [NSMutableDictionary dictionaryWithCapacity:req.headers.count];
        for (id k in req.headers) {
            id v = req.headers[k];
            if ([k isKindOfClass:[NSString class]] && [v isKindOfClass:[NSString class]]) {
                hcopy[(NSString *)k] = [(NSString *)v copy];
            }
        }
        snap.headers = hcopy;
    }
    snap.body = req.body ? [req.body copy] : nil;
    snap.username = req.username ? [req.username copy] : nil;
    snap.password = req.password ? [req.password copy] : nil;
    snap.timeoutSeconds = req.timeoutSeconds;
    snap.followRedirects = req.followRedirects;
    snap.maxRedirects = req.maxRedirects;
    snap.acceptGzip = req.acceptGzip;
    snap.allowSelfSigned = req.allowSelfSigned;
    snap.pinnedSHA256Hex = req.pinnedSHA256Hex ? [req.pinnedSHA256Hex copy] : nil;
    snap.progressBlock = req.progressBlock ? [req.progressBlock copy] : nil;
    snap.disableKeepAlive = req.disableKeepAlive;
    return snap;
}

static BOOL k93_is_hex_ascii(char c) {
    return (c >= '0' && c <= '9') ||
           (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

static char k93_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static BOOL k93_is_disallowed_http_header(NSString *lowerKey) {
    return [lowerKey isEqualToString:@"host"] ||
           [lowerKey isEqualToString:@"connection"] ||
           [lowerKey isEqualToString:@"accept-encoding"] ||
           [lowerKey isEqualToString:@"user-agent"] ||
           [lowerKey isEqualToString:@"content-length"] ||
           [lowerKey isEqualToString:@"transfer-encoding"];
}

static BOOL k93_is_disallowed_ws_header(NSString *lowerKey) {
    return [lowerKey isEqualToString:@"host"] ||
           [lowerKey isEqualToString:@"upgrade"] ||
           [lowerKey isEqualToString:@"connection"] ||
           [lowerKey isEqualToString:@"sec-websocket-key"] ||
           [lowerKey isEqualToString:@"sec-websocket-version"] ||
           [lowerKey isEqualToString:@"sec-websocket-accept"] ||
           [lowerKey isEqualToString:@"content-length"] ||
           [lowerKey isEqualToString:@"transfer-encoding"];
}

static NSString *k93_formatISODate(NSDate * _Nullable date) {
    if (!date) return @"";
    static NSDateFormatter *fmt = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        fmt = [[NSDateFormatter alloc] init];
        fmt.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
        fmt.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"];
        fmt.dateFormat = @"yyyy-MM-dd'T'HH:mm:ss'Z'";
    });
    @synchronized(fmt) {
        return [fmt stringFromDate:date] ?: @"";
    }
}

static NSString *k93_stripHeaderCTL(NSString *s) {
    if (!s) return @"";
    NSString *out = [s stringByReplacingOccurrencesOfString:@"\r" withString:@""];
    out = [out stringByReplacingOccurrencesOfString:@"\n" withString:@""];
    return [out stringByReplacingOccurrencesOfString:@"\0" withString:@""];
}

static BOOL k93_isRedirectCode(NSInteger code) {
    return (code == 301 || code == 302 || code == 303 || code == 307 || code == 308);
}

static NSError *k93_netError(NSInteger code, NSString *msg) {
    return [NSError errorWithDomain:K93NetErrorDomain
                               code:code
                           userInfo:@{NSLocalizedDescriptionKey: msg ?: @"Network error"}];
}

#pragma mark - K93CABundleMetadata

@implementation K93CABundleMetadata

- (NSDictionary<NSString *, id> *)toJSONDictionary {
    NSString *sourceKey = @"bundled";
    if (self.source == K93CABundleSourceUserUpdated) {
        sourceKey = @"user_updated";
    } else if (self.source == K93CABundleSourceBundledPlusExtra) {
        sourceKey = @"bundled_plus_extra";
    }
    return @{
        @"source": sourceKey,
        @"sourceLabel": self.sourceDisplayName ?: @"Bundled",
        @"certCount": @(self.certCount),
        @"skippedCount": @(self.skippedCount),
        @"bundledCertCount": @(self.bundledCertCount),
        @"extraCertCount": @(self.extraCertCount),
        @"totalPEMBytes": @(self.totalPEMBytes),
        @"extraCertFiles": self.extraCertFiles ?: @[],
        @"hasUserBundle": @(self.hasUserBundle),
        @"lastUpdated": k93_formatISODate(self.lastUpdatedDate),
        @"certsDirectory": self.certsDirectoryPath ?: @"",
        @"hasEmbeddedTLS": @([K93NetClient hasEmbeddedTLS]),
        @"tlsBackend": self.tlsBackendDescription ?: [K93NetClient tlsBackendDescription]
    };
}

@end

#pragma mark - Request / Response / SSE / Task Models

@implementation K93NetRequest

- (instancetype)init {
    self = [super init];
    if (self) {
        _method = @"GET";
        _urlString = @"";
        _timeoutSeconds = 20.0;
        _followRedirects = YES;
        _maxRedirects = 5;
        _acceptGzip = YES;
        _allowSelfSigned = NO; /* Fail-closed default */
    }
    return self;
}

+ (instancetype)requestWithMethod:(NSString *)method urlString:(NSString *)urlString {
    K93NetRequest *r = [[K93NetRequest alloc] init];
    r.method = method.length > 0 ? method : @"GET";
    r.urlString = urlString ?: @"";
    return r;
}

+ (instancetype)getRequestWithURLString:(NSString *)urlString {
    return [self requestWithMethod:@"GET" urlString:urlString];
}

+ (instancetype)postRequestWithURLString:(NSString *)urlString
                                 headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                                    body:(nullable NSData *)body {
    K93NetRequest *r = [self requestWithMethod:@"POST" urlString:urlString];
    r.headers = headers;
    r.body = body;
    return r;
}

@end

@implementation K93NetResponse
@end

@implementation K93NetTelemetryEvent

- (instancetype)init {
    self = [super init];
    if (self) {
        _method = @"";
        _scheme = @"";
        _host = @"";
        _path = @"/";
    }
    return self;
}

- (NSDictionary<NSString *, id> *)toJSONDictionary {
    NSString *kindStr = @"http";
    if (self.kind == K93NetTelemetryKindDownload) kindStr = @"download";
    else if (self.kind == K93NetTelemetryKindSSE) kindStr = @"sse";
    else if (self.kind == K93NetTelemetryKindWebSocket) kindStr = @"websocket";
    else if (self.kind == K93NetTelemetryKindMQTT) kindStr = @"mqtt";

    return @{
        @"kind": kindStr,
        @"method": self.method ?: @"",
        @"scheme": self.scheme ?: @"",
        @"host": self.host ?: @"",
        @"port": @(self.port),
        @"path": self.path ?: @"/",
        @"statusCode": @(self.statusCode),
        @"errorCode": @(self.errorCode),
        @"osErrno": @(self.osErrno),
        @"mbedtlsError": @(self.mbedtlsError),
        @"errorDetail": self.errorDetail ?: @"",
        @"dnsMs": @(self.dnsMs),
        @"tcpMs": @(self.tcpMs),
        @"tlsMs": @(self.tlsMs),
        @"ttfbMs": @(self.ttfbMs),
        @"totalMs": @(self.totalMs),
        @"usedTLS": @(self.usedTLS),
        @"reusedConnection": @(self.reusedConnection),
        @"tlsSessionResumed": @(self.tlsSessionResumed),
        @"tlsVersion": self.tlsVersion ?: @"",
        @"tlsCipher": self.tlsCipher ?: @"",
        @"bytesReceived": @(self.bytesReceived)
    };
}

@end

@implementation K93NetPoolStatistics

- (NSDictionary<NSString *, id> *)toJSONDictionary {
    return @{
        @"idleConnections": @(self.idleConnections),
        @"maxIdleConnections": @(self.maxIdleConnections),
        @"idleTTLSeconds": @(self.idleTTLSeconds),
        @"poolHits": @(self.poolHits),
        @"poolMisses": @(self.poolMisses),
        @"poolReleases": @(self.poolReleases),
        @"poolEvictions": @(self.poolEvictions),
        @"poolExpirations": @(self.poolExpirations),
        @"poolStaleEvictions": @(self.poolStaleEvictions),
        @"cachedTLSSessions": @(self.cachedTLSSessions),
        @"tlsSessionHits": @(self.tlsSessionHits),
        @"tlsSessionMisses": @(self.tlsSessionMisses),
        @"tlsSessionStores": @(self.tlsSessionStores)
    };
}

@end

@implementation K93NetSSEEvent
@end

@interface K93NetTask ()
@property (nonatomic, assign) BOOL cancelledFlag;
@property (nonatomic, assign) int activeFD;
@property (nonatomic, copy, nullable) void (^cancelBlock)(void);
@end

@implementation K93NetTask

- (instancetype)init {
    self = [super init];
    if (self) {
        _activeFD = -1;
    }
    return self;
}

- (BOOL)isCancelled {
    @synchronized(self) {
        return _cancelledFlag;
    }
}

- (void)setTrackedFD:(int)fd {
    @synchronized(self) {
        _activeFD = fd;
        if (_cancelledFlag && _activeFD >= 0) {
            shutdown(_activeFD, SHUT_RDWR);
        }
    }
}

- (void)setCancelBlock:(nullable void (^)(void))block {
    void (^toFire)(void) = nil;
    @synchronized(self) {
        if (_cancelledFlag) {
            toFire = [block copy];
            _cancelBlock = nil;
        } else {
            _cancelBlock = [block copy];
        }
    }
    if (toFire) toFire();
}

- (void)cancel {
    void (^toFire)(void) = nil;
    @synchronized(self) {
        _cancelledFlag = YES;
        if (_activeFD >= 0) {
            shutdown(_activeFD, SHUT_RDWR);
        }
        toFire = _cancelBlock;
        _cancelBlock = nil;
    }
    if (toFire) toFire();
}

@end

#pragma mark - Thread-Safe Shared CA Store Holder

@interface K93SharedCAHolder : NSObject
@property (nonatomic, assign, readonly) K93TLSCAContext *caContext;
@property (nonatomic, assign) K93CADirMetadata dirMeta;
@property (nonatomic, copy, readonly) NSString *certsDir;
@end

@implementation K93SharedCAHolder

- (instancetype)initWithCertsDir:(NSString *)certsDir {
    self = [super init];
    if (self) {
        _certsDir = [certsDir copy] ?: @"";
        const char *cdir = _certsDir.length > 0 ? _certsDir.fileSystemRepresentation : NULL;
        K93CADirMetadata meta;
        memset(&meta, 0, sizeof(meta));
        (void)k93_ca_inspect_dir(cdir, &meta);
        _dirMeta = meta;
        _caContext = k93_tls_ca_create_from_dir(cdir);
    }
    return self;
}

- (void)dealloc {
    if (_caContext) {
        k93_tls_ca_free(_caContext);
        _caContext = NULL;
    }
}

- (K93CABundleMetadata *)toMetadata {
    K93CABundleMetadata *m = [[K93CABundleMetadata alloc] init];
    K93CADirMetadata dm = self.dirMeta;
    if (dm.source == K93_CA_SOURCE_USER_UPDATED) {
        m.source = K93CABundleSourceUserUpdated;
        m.sourceDisplayName = @"User Updated";
    } else if (dm.source == K93_CA_SOURCE_BUNDLED_PLUS_EXTRA) {
        m.source = K93CABundleSourceBundledPlusExtra;
        m.sourceDisplayName = @"Bundled + Custom";
    } else {
        m.source = K93CABundleSourceBundled;
        m.sourceDisplayName = @"Bundled";
    }

    size_t loaded = self.caContext ? k93_tls_ca_loaded_count(self.caContext) : dm.cert_count;
    size_t skipped = self.caContext ? k93_tls_ca_skipped_count(self.caContext) : 0u;
    m.certCount = (NSInteger)loaded;
    m.skippedCount = (NSInteger)skipped;
    m.bundledCertCount = (NSInteger)dm.bundled_cert_count;
    m.extraCertCount = (NSInteger)dm.extra_cert_count;
    m.totalPEMBytes = (NSUInteger)dm.total_pem_bytes;
    m.hasUserBundle = dm.has_user_bundle ? YES : NO;
    m.lastUpdatedDate = (dm.last_updated_epoch > 0)
                            ? [NSDate dateWithTimeIntervalSince1970:(NSTimeInterval)dm.last_updated_epoch]
                            : nil;
    m.certsDirectoryPath = self.certsDir ?: @"";
    m.userBundlePath = [m.certsDirectoryPath stringByAppendingPathComponent:@"cacert.pem"];

    NSMutableArray<NSString *> *extras = [NSMutableArray arrayWithCapacity:dm.extra_file_count];
    for (size_t i = 0u; i < dm.extra_file_count && i < K93_CA_MAX_EXTRA_FILES; i++) {
        NSString *fn = [NSString stringWithUTF8String:dm.extra_files[i]];
        if (fn.length > 0) [extras addObject:fn];
    }
    m.extraCertFiles = extras;

    char ver[64];
    k93_tls_backend_version(ver, sizeof(ver));
    m.tlsBackendDescription = [NSString stringWithFormat:@"%s (%ld %@ CAs)",
                               ver, (long)m.certCount, m.sourceDisplayName];
    return m;
}

@end

static NSString *g_k93_certs_dir = nil;
static K93SharedCAHolder *g_k93_ca_holder = nil;
static uint64_t g_k93_ca_gen = 0u;
static NSHashTable *g_k93_live_clients = nil;

static id k93_net_clients_lock(void) {
    static NSObject *lock = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        lock = [[NSObject alloc] init];
    });
    return lock;
}

static void k93_register_live_client(K93NetClient *client) {
    if (!client) return;
    @synchronized(k93_net_clients_lock()) {
        if (!g_k93_live_clients) {
            g_k93_live_clients = [NSHashTable weakObjectsHashTable];
        }
        [g_k93_live_clients addObject:client];
    }
}

static void k93_unregister_live_client(K93NetClient *client) {
    if (!client) return;
    @synchronized(k93_net_clients_lock()) {
        [g_k93_live_clients removeObject:client];
    }
}

static void k93_drain_all_live_clients(void) {
    NSArray<K93NetClient *> *snapshot = nil;
    @synchronized(k93_net_clients_lock()) {
        snapshot = g_k93_live_clients ? [g_k93_live_clients allObjects] : nil;
    }
    for (K93NetClient *c in snapshot) {
        [c drainConnectionPool];
        [c clearTLSSessionCache];
    }
}

static id k93_net_ca_lock(void) {
    static NSObject *lock = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        lock = [[NSObject alloc] init];
    });
    return lock;
}

static id k93_net_ca_reload_lock(void) {
    static NSObject *lock = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        lock = [[NSObject alloc] init];
    });
    return lock;
}

static NSString *k93_default_certs_dir(void) {
    NSArray<NSString *> *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    NSString *base = docs.firstObject ?: NSTemporaryDirectory();
    return [base stringByAppendingPathComponent:@".certs"];
}

static NSString *k93_effective_certs_dir(void) {
    @synchronized(k93_net_ca_lock()) {
        if (g_k93_certs_dir.length > 0) return g_k93_certs_dir;
        return k93_default_certs_dir();
    }
}

static K93SharedCAHolder *k93_acquire_ca_holder_with_gen(uint64_t *outGen) {
    @synchronized(k93_net_ca_lock()) {
        if (g_k93_ca_holder) {
            if (outGen) *outGen = g_k93_ca_gen;
            return g_k93_ca_holder;
        }
    }
    @synchronized(k93_net_ca_reload_lock()) {
        NSString *dir = nil;
        uint64_t gen = 0u;
        @synchronized(k93_net_ca_lock()) {
            if (g_k93_ca_holder) {
                if (outGen) *outGen = g_k93_ca_gen;
                return g_k93_ca_holder;
            }
            dir = g_k93_certs_dir.length > 0 ? g_k93_certs_dir : k93_default_certs_dir();
            gen = g_k93_ca_gen;
        }
        K93SharedCAHolder *fresh = [[K93SharedCAHolder alloc] initWithCertsDir:dir];
        @synchronized(k93_net_ca_lock()) {
            if (!g_k93_ca_holder && g_k93_ca_gen == gen) {
                g_k93_ca_holder = fresh;
            }
            if (outGen) *outGen = g_k93_ca_gen;
            return g_k93_ca_holder ?: fresh;
        }
    }
}

static uint64_t k93_current_ca_gen(void) {
    @synchronized(k93_net_ca_lock()) {
        return g_k93_ca_gen;
    }
}

static K93SharedCAHolder *k93_acquire_ca_holder(void) {
    return k93_acquire_ca_holder_with_gen(NULL);
}

typedef struct {
    bool has_event;
    K93StreamTelemetryEvent last_event;
} k93_net_stream_tcap_t;

static void k93_net_stream_tcap_cb(const K93StreamTelemetryEvent *ev, void *user_ctx) {
    k93_net_stream_tcap_t *cap = (k93_net_stream_tcap_t *)user_ctx;
    if (!cap || !ev) return;
    cap->has_event = true;
    cap->last_event = *ev;
}

#pragma mark - Fingerprint Pinning Callback Bridge

typedef struct {
    char expected_hex[65];
    char observed_hex[65];
    bool has_expected;
} k93_pin_ctx_t;

static BOOL k93_configure_pin(NSString * _Nullable pinHex,
                              k93_pin_ctx_t *pinCtx,
                              NSError * _Nullable * _Nullable outError) {
    memset(pinCtx, 0, sizeof(*pinCtx));
    if (pinHex.length == 0) {
        return YES;
    }
    const char *utf8 = pinHex.UTF8String;
    if (!utf8 || strlen(utf8) != 64u) {
        if (outError) {
            *outError = k93_netError(K93_STREAM_ERR_TLS_PIN,
                                     @"Invalid TLS SHA-256 pin (must be 64 hex characters)");
        }
        return NO;
    }
    for (size_t i = 0u; i < 64u; i++) {
        if (!k93_is_hex_ascii(utf8[i])) {
            if (outError) {
                *outError = k93_netError(K93_STREAM_ERR_TLS_PIN,
                                         @"Invalid TLS SHA-256 pin (non-hex character)");
            }
            return NO;
        }
        pinCtx->expected_hex[i] = k93_ascii_lower(utf8[i]);
    }
    pinCtx->expected_hex[64] = '\0';
    pinCtx->has_expected = true;
    return YES;
}

static int k93_pin_verify_cb(const uint8_t sha256[32], const char sha256_hex[65], void *user_ctx) {
    (void)sha256;
    k93_pin_ctx_t *p = (k93_pin_ctx_t *)user_ctx;
    if (!p) return 0;
    memcpy(p->observed_hex, sha256_hex, 65u);
    if (!p->has_expected) return 0;
    return (k93_ct_memcmp(sha256_hex, p->expected_hex, 64u) == 0) ? 0 : -1;
}

#pragma mark - HTTP Body Collector Bridge

typedef struct {
    __unsafe_unretained NSMutableData *body_acc;
    FILE *out_fp;
    int64_t received;
    int64_t expected;
    uint64_t last_progress_ms;
    BOOL write_failed;
    __unsafe_unretained K93NetProgressBlock progress;
} k93_client_body_ctx_t;

static int k93_client_body_cb(const uint8_t *data, size_t len, void *user_ctx) {
    k93_client_body_ctx_t *ctx = (k93_client_body_ctx_t *)user_ctx;
    if (!ctx || len == 0u) return 0;

    if (ctx->out_fp) {
        if (fwrite(data, 1u, len, ctx->out_fp) != len) {
            ctx->write_failed = YES;
            return 1;
        }
    } else if (ctx->body_acc) {
        if ((size_t)ctx->received > kK93MaxInMemoryBodyBytes ||
            len > kK93MaxInMemoryBodyBytes - (size_t)ctx->received) {
            ctx->write_failed = YES;
            return 1;
        }
        [ctx->body_acc appendBytes:data length:len];
    }

    ctx->received += (int64_t)len;
    if (ctx->progress) {
        uint64_t now = k93_now_ms_net();
        BOOL atEnd = (ctx->expected > 0 && ctx->received >= ctx->expected);
        if (atEnd || ctx->last_progress_ms == 0u || now >= ctx->last_progress_ms + 50u) {
            ctx->last_progress_ms = now;
            K93NetProgressBlock pb = ctx->progress;
            int64_t rx = ctx->received;
            int64_t ex = ctx->expected;
            dispatch_async(dispatch_get_main_queue(), ^{
                pb(rx, ex);
            });
        }
    }
    return 0;
}

#pragma mark - SSE Coalescer Helper

@interface K93SSECoalescer : NSObject
@property (nonatomic, assign) double coalesceHz;
@property (nonatomic, copy) K93NetSSEEventBlock onEvent;
@property (nonatomic, strong, nullable) NSMutableString *pendingData;
@property (nonatomic, copy, nullable) NSString *pendingEventName;
@property (nonatomic, copy, nullable) NSString *pendingEventID;
@property (nonatomic, assign) int64_t pendingRetryMs;
@property (nonatomic, assign) uint64_t flushGen;
@property (nonatomic, assign) BOOL flushScheduled;
@property (nonatomic, assign) BOOL cancelled;
@end

@implementation K93SSECoalescer

- (instancetype)initWithHz:(double)hz onEvent:(K93NetSSEEventBlock)onEvent {
    self = [super init];
    if (self) {
        _coalesceHz = hz;
        _onEvent = [onEvent copy];
        _pendingRetryMs = -1;
    }
    return self;
}

- (void)cancel {
    @synchronized(self) {
        self.cancelled = YES;
        self.flushGen++;
        self.flushScheduled = NO;
        self.pendingData = nil;
        self.pendingEventName = nil;
        self.pendingEventID = nil;
        self.pendingRetryMs = -1;
    }
}

- (void)emitNowEvent:(NSString *)name data:(NSString *)data eventID:(nullable NSString *)eid retryMs:(int64_t)retry {
    K93NetSSEEvent *ev = [[K93NetSSEEvent alloc] init];
    ev.event = name ?: @"message";
    ev.data = data ?: @"";
    ev.eventID = eid;
    ev.retryMs = retry;
    K93NetSSEEventBlock cb = self.onEvent;
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (strongSelf && strongSelf.cancelled) return;
        if (cb) cb(ev);
    });
}

- (void)flushLocked {
    if (self.cancelled || !self.pendingData) return;
    NSString *name = self.pendingEventName ?: @"message";
    NSString *data = [self.pendingData copy];
    NSString *eid = self.pendingEventID;
    int64_t retry = self.pendingRetryMs;

    self.pendingData = nil;
    self.pendingEventName = nil;
    self.pendingEventID = nil;
    self.pendingRetryMs = -1;
    self.flushGen++;
    self.flushScheduled = NO;

    [self emitNowEvent:name data:data eventID:eid retryMs:retry];
}

- (void)pushEvent:(const K93SSEEvent *)ev {
    NSString *name = ev->event_len > 0u
        ? [[NSString alloc] initWithBytes:ev->event length:ev->event_len encoding:NSUTF8StringEncoding]
        : @"message";
    if (!name) name = @"message";
    NSString *data = ev->data_len > 0u
        ? [[NSString alloc] initWithBytes:ev->data length:ev->data_len encoding:NSUTF8StringEncoding]
        : @"";
    if (!data) {
        data = ev->data_len > 0u
            ? ([[NSString alloc] initWithBytes:ev->data length:ev->data_len encoding:NSISOLatin1StringEncoding] ?: @"")
            : @"";
    }
    NSString *eid = ev->id_len > 0u
        ? [[NSString alloc] initWithBytes:ev->id length:ev->id_len encoding:NSUTF8StringEncoding]
        : nil;

    @synchronized(self) {
        if (self.cancelled) return;
        if (self.coalesceHz <= 0.0) {
            [self emitNowEvent:name data:data eventID:eid retryMs:ev->retry_ms];
            return;
        }

        if (self.pendingData &&
            (![self.pendingEventName isEqualToString:name] ||
             self.pendingData.length + data.length > kK93MaxSSECoalesceBytes)) {
            [self flushLocked];
        }
        if (!self.pendingData) {
            self.pendingData = [data mutableCopy];
            self.pendingEventName = name;
        } else {
            [self.pendingData appendString:data];
        }
        if (eid.length > 0) self.pendingEventID = eid;
        if (ev->retry_ms >= 0) self.pendingRetryMs = ev->retry_ms;

        if (!self.flushScheduled) {
            self.flushScheduled = YES;
            uint64_t scheduledGen = self.flushGen;
            double intervalSec = 1.0 / self.coalesceHz;
            if (!isfinite(intervalSec) || intervalSec < 0.01) intervalSec = 0.01;
            if (intervalSec > 1.0) intervalSec = 1.0;
            dispatch_time_t when = dispatch_time(DISPATCH_TIME_NOW, (int64_t)(intervalSec * (double)NSEC_PER_SEC));
            __weak typeof(self) weakSelf = self;
            dispatch_after(when, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
                @autoreleasepool {
                    __strong typeof(weakSelf) strongSelf = weakSelf;
                    if (!strongSelf) return;
                    @synchronized(strongSelf) {
                        if (strongSelf.cancelled || strongSelf.flushGen != scheduledGen) return;
                        [strongSelf flushLocked];
                    }
                }
            });
        }
    }
}

- (void)flushAll {
    @synchronized(self) {
        if (self.cancelled) return;
        [self flushLocked];
    }
}

@end

typedef struct {
    __unsafe_unretained K93SSECoalescer *coalescer;
    __unsafe_unretained K93NetTask *task;
} k93_sse_bridge_ctx_t;

static int k93_sse_event_bridge_cb(const K93SSEEvent *ev, void *user_ctx) {
    k93_sse_bridge_ctx_t *ctx = (k93_sse_bridge_ctx_t *)user_ctx;
    if (!ctx || [ctx->task isCancelled]) return 1;
    [ctx->coalescer pushEvent:ev];
    return 0;
}

typedef struct {
    K93SSEParser *sse;
    int sse_err;
} k93_sse_http_body_ctx_t;

static int k93_sse_http_body_cb(const uint8_t *data, size_t len, void *user_ctx) {
    k93_sse_http_body_ctx_t *ctx = (k93_sse_http_body_ctx_t *)user_ctx;
    if (!ctx || !ctx->sse) return 1;
    int rc = k93_sse_feed(ctx->sse, data, len);
    if (rc != K93_SSE_OK) {
        ctx->sse_err = rc;
        return 1;
    }
    return 0;
}

#pragma mark - Thread-Safe WebSocket & MQTT Session Wrappers

static BOOL k93_make_wakeup_pipe(int fds[2]) {
    fds[0] = -1;
    fds[1] = -1;
    if (pipe(fds) != 0) return NO;
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0) (void)fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
        int fdfl = fcntl(fds[i], F_GETFD, 0);
        if (fdfl >= 0) (void)fcntl(fds[i], F_SETFD, fdfl | FD_CLOEXEC);
    }
    return YES;
}

static void k93_wakeup_signal(int wfd) {
    if (wfd < 0) return;
    uint8_t b = 1u;
    (void)write(wfd, &b, 1u);
}

static void k93_wakeup_drain(int rfd) {
    if (rfd < 0) return;
    uint8_t tmp[64];
    while (read(rfd, tmp, sizeof(tmp)) > 0) {
    }
}

typedef NS_ENUM(NSInteger, K93WSOutboundKind) {
    K93WSOutboundText   = 0,
    K93WSOutboundBinary = 1,
    K93WSOutboundPing   = 2,
    K93WSOutboundClose  = 3
};

@interface K93WSOutboundCmd : NSObject
@property (nonatomic, assign) K93WSOutboundKind kind;
@property (nonatomic, copy, nullable) NSString *text;
@property (nonatomic, copy, nullable) NSData *data;
@property (nonatomic, assign) uint16_t closeCode;
@end

@implementation K93WSOutboundCmd
@end

@interface K93WebSocketSession () {
    int _wakeupPipe[2];
    BOOL _openFlag;
}
@property (nonatomic, strong) NSMutableArray<K93WSOutboundCmd *> *outbound;
@property (nonatomic, strong, nullable) K93SharedCAHolder *caHolder;
- (instancetype)initWithCAHolder:(K93SharedCAHolder *)holder;
- (int)wakeupReadFD;
- (void)signalWakeup;
- (NSArray<K93WSOutboundCmd *> *)drainOutboundCommands;
- (void)markClosed;
@end

@implementation K93WebSocketSession

- (instancetype)initWithCAHolder:(K93SharedCAHolder *)holder {
    self = [super init];
    if (self) {
        _wakeupPipe[0] = -1;
        _wakeupPipe[1] = -1;
        (void)k93_make_wakeup_pipe(_wakeupPipe);
        _outbound = [NSMutableArray array];
        _caHolder = holder;
        _openFlag = YES;
    }
    return self;
}

- (void)dealloc {
    if (_wakeupPipe[0] >= 0) close(_wakeupPipe[0]);
    if (_wakeupPipe[1] >= 0) close(_wakeupPipe[1]);
    _wakeupPipe[0] = -1;
    _wakeupPipe[1] = -1;
}

- (BOOL)isOpen {
    @synchronized(self) {
        return _openFlag;
    }
}

- (int)wakeupReadFD {
    return _wakeupPipe[0];
}

- (void)signalWakeup {
    @synchronized(self) {
        k93_wakeup_signal(_wakeupPipe[1]);
    }
}

- (BOOL)enqueueCommand:(K93WSOutboundCmd *)cmd {
    @synchronized(self) {
        if (!_openFlag || self.outbound.count >= 1024u) return NO;
        [self.outbound addObject:cmd];
        k93_wakeup_signal(_wakeupPipe[1]);
        return YES;
    }
}

- (BOOL)sendText:(NSString *)text {
    if (!text) return NO;
    K93WSOutboundCmd *cmd = [[K93WSOutboundCmd alloc] init];
    cmd.kind = K93WSOutboundText;
    cmd.text = [text copy];
    return [self enqueueCommand:cmd];
}

- (BOOL)sendBinary:(NSData *)data {
    if (!data) return NO;
    K93WSOutboundCmd *cmd = [[K93WSOutboundCmd alloc] init];
    cmd.kind = K93WSOutboundBinary;
    cmd.data = [data copy];
    return [self enqueueCommand:cmd];
}

- (BOOL)sendPing:(nullable NSData *)payload {
    K93WSOutboundCmd *cmd = [[K93WSOutboundCmd alloc] init];
    cmd.kind = K93WSOutboundPing;
    cmd.data = payload ? [payload copy] : nil;
    return [self enqueueCommand:cmd];
}

- (void)closeWithCode:(uint16_t)code reason:(nullable NSString *)reason {
    K93WSOutboundCmd *cmd = [[K93WSOutboundCmd alloc] init];
    cmd.kind = K93WSOutboundClose;
    cmd.closeCode = code ? code : 1000u;
    cmd.text = reason ? [reason copy] : nil;
    @synchronized(self) {
        if (!_openFlag) return;
        [self.outbound addObject:cmd];
        k93_wakeup_signal(_wakeupPipe[1]);
    }
}

- (NSArray<K93WSOutboundCmd *> *)drainOutboundCommands {
    @synchronized(self) {
        if (self.outbound.count == 0u) return @[];
        NSArray<K93WSOutboundCmd *> *cmds = [self.outbound copy];
        [self.outbound removeAllObjects];
        return cmds;
    }
}

- (void)markClosed {
    @synchronized(self) {
        _openFlag = NO;
        [self.outbound removeAllObjects];
        k93_wakeup_signal(_wakeupPipe[1]);
    }
}

@end

typedef NS_ENUM(NSInteger, K93MQTTOutboundKind) {
    K93MQTTOutboundPublish     = 0,
    K93MQTTOutboundSubscribe   = 1,
    K93MQTTOutboundUnsubscribe = 2,
    K93MQTTOutboundPing        = 3,
    K93MQTTOutboundDisconnect  = 4
};

@interface K93MQTTOutboundCmd : NSObject
@property (nonatomic, assign) K93MQTTOutboundKind kind;
@property (nonatomic, copy, nullable) NSString *topic;
@property (nonatomic, copy, nullable) NSData *payload;
@property (nonatomic, assign) uint8_t qos;
@property (nonatomic, assign) BOOL retainFlag;
@end

@implementation K93MQTTOutboundCmd
@end

@interface K93MQTTSession () {
    int _wakeupPipe[2];
    BOOL _connectedFlag;
}
@property (nonatomic, strong) NSMutableArray<K93MQTTOutboundCmd *> *outbound;
@property (nonatomic, strong, nullable) K93SharedCAHolder *caHolder;
- (instancetype)initWithCAHolder:(K93SharedCAHolder *)holder;
- (int)wakeupReadFD;
- (void)signalWakeup;
- (NSArray<K93MQTTOutboundCmd *> *)drainOutboundCommands;
- (void)markDisconnected;
@end

@implementation K93MQTTSession

- (instancetype)initWithCAHolder:(K93SharedCAHolder *)holder {
    self = [super init];
    if (self) {
        _wakeupPipe[0] = -1;
        _wakeupPipe[1] = -1;
        (void)k93_make_wakeup_pipe(_wakeupPipe);
        _outbound = [NSMutableArray array];
        _caHolder = holder;
        _connectedFlag = YES;
    }
    return self;
}

- (void)dealloc {
    if (_wakeupPipe[0] >= 0) close(_wakeupPipe[0]);
    if (_wakeupPipe[1] >= 0) close(_wakeupPipe[1]);
    _wakeupPipe[0] = -1;
    _wakeupPipe[1] = -1;
}

- (BOOL)isConnected {
    @synchronized(self) {
        return _connectedFlag;
    }
}

- (int)wakeupReadFD {
    return _wakeupPipe[0];
}

- (void)signalWakeup {
    @synchronized(self) {
        k93_wakeup_signal(_wakeupPipe[1]);
    }
}

- (BOOL)enqueueCommand:(K93MQTTOutboundCmd *)cmd {
    @synchronized(self) {
        if (!_connectedFlag || self.outbound.count >= 1024u) return NO;
        [self.outbound addObject:cmd];
        k93_wakeup_signal(_wakeupPipe[1]);
        return YES;
    }
}

- (BOOL)publishTopic:(NSString *)topic
             payload:(nullable NSData *)payload
                 qos:(uint8_t)qos
              retain:(BOOL)retain {
    if (topic.length == 0) return NO;
    K93MQTTOutboundCmd *cmd = [[K93MQTTOutboundCmd alloc] init];
    cmd.kind = K93MQTTOutboundPublish;
    cmd.topic = [topic copy];
    cmd.payload = payload ? [payload copy] : nil;
    cmd.qos = qos;
    cmd.retainFlag = retain;
    return [self enqueueCommand:cmd];
}

- (BOOL)subscribeTopic:(NSString *)topicFilter qos:(uint8_t)qos {
    if (topicFilter.length == 0) return NO;
    K93MQTTOutboundCmd *cmd = [[K93MQTTOutboundCmd alloc] init];
    cmd.kind = K93MQTTOutboundSubscribe;
    cmd.topic = [topicFilter copy];
    cmd.qos = qos;
    return [self enqueueCommand:cmd];
}

- (BOOL)unsubscribeTopic:(NSString *)topicFilter {
    if (topicFilter.length == 0) return NO;
    K93MQTTOutboundCmd *cmd = [[K93MQTTOutboundCmd alloc] init];
    cmd.kind = K93MQTTOutboundUnsubscribe;
    cmd.topic = [topicFilter copy];
    return [self enqueueCommand:cmd];
}

- (BOOL)ping {
    K93MQTTOutboundCmd *cmd = [[K93MQTTOutboundCmd alloc] init];
    cmd.kind = K93MQTTOutboundPing;
    return [self enqueueCommand:cmd];
}

- (void)disconnect {
    K93MQTTOutboundCmd *cmd = [[K93MQTTOutboundCmd alloc] init];
    cmd.kind = K93MQTTOutboundDisconnect;
    @synchronized(self) {
        if (!_connectedFlag) return;
        [self.outbound addObject:cmd];
        k93_wakeup_signal(_wakeupPipe[1]);
    }
}

- (NSArray<K93MQTTOutboundCmd *> *)drainOutboundCommands {
    @synchronized(self) {
        if (self.outbound.count == 0u) return @[];
        NSArray<K93MQTTOutboundCmd *> *cmds = [self.outbound copy];
        [self.outbound removeAllObjects];
        return cmds;
    }
}

- (void)markDisconnected {
    @synchronized(self) {
        _connectedFlag = NO;
        [self.outbound removeAllObjects];
        k93_wakeup_signal(_wakeupPipe[1]);
    }
}

@end

#pragma mark - K93NetClient

@interface K93NetClient () {
    K93StreamPool *_streamPool;
    K93TLSSessionCache *_sessionCache;
    BOOL _keepAliveEnabled;
    NSUInteger _maxIdleConnections;
    NSTimeInterval _idleConnectionTTLSeconds;
    BOOL _sessionResumptionEnabled;
}
@property (nonatomic, strong) dispatch_queue_t netQueue;
@end

@implementation K93NetClient

+ (instancetype)sharedClient {
    static K93NetClient *shared = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        shared = [[K93NetClient alloc] init];
    });
    return shared;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _userAgent = kK93DefaultUserAgent;
        _netQueue = dispatch_queue_create("org.olekkut.k93kit.net", DISPATCH_QUEUE_CONCURRENT);
        _keepAliveEnabled = YES;
        _maxIdleConnections = K93_STREAM_POOL_DEFAULT_MAX_IDLE;
        _idleConnectionTTLSeconds = (NSTimeInterval)K93_STREAM_POOL_DEFAULT_IDLE_TTL_MS / 1000.0;
        _sessionResumptionEnabled = YES;
        _streamPool = k93_stream_pool_create(K93_STREAM_POOL_DEFAULT_MAX_IDLE,
                                             K93_STREAM_POOL_DEFAULT_IDLE_TTL_MS);
        _sessionCache = k93_tls_session_cache_create(K93_TLS_SESSION_CACHE_DEFAULT_MAX_ENTRIES,
                                                     K93_TLS_SESSION_CACHE_DEFAULT_TTL_SEC);

        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:self
               selector:@selector(k93_handleCABundleDidChange:)
                   name:K93NetCABundleDidChangeNotification
                 object:nil];
        [nc addObserver:self
               selector:@selector(k93_handleMemoryCoordinatorTier:)
                   name:kK93MemCoordTierNote
                 object:nil];
        [nc addObserver:self
               selector:@selector(k93_handleSystemMemoryWarning:)
                   name:kK93AppMemWarningNote
                 object:nil];
        [nc addObserver:self
               selector:@selector(k93_handleDidEnterBackground:)
                   name:kK93AppDidEnterBgNote
                 object:nil];
        k93_register_live_client(self);
    }
    return self;
}

- (void)dealloc {
    k93_unregister_live_client(self);
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    /* Always drain & free pooled streams BEFORE freeing the session cache they may reference */
    if (_streamPool) {
        k93_stream_pool_free(_streamPool);
        _streamPool = NULL;
    }
    if (_sessionCache) {
        k93_tls_session_cache_free(_sessionCache);
        _sessionCache = NULL;
    }
}

- (void)k93_handleCABundleDidChange:(NSNotification *)note {
    (void)note;
    [self drainConnectionPool];
    [self clearTLSSessionCache];
}

- (void)k93_handleMemoryCoordinatorTier:(NSNotification *)note {
    NSInteger tier = [note.userInfo[kK93MemCoordTierKey] integerValue];
    if (tier >= 1) {
        [self drainConnectionPool];
    }
    if (tier >= 2) {
        [self clearTLSSessionCache];
    }
}

- (void)k93_handleSystemMemoryWarning:(NSNotification *)note {
    (void)note;
    [self drainConnectionPool];
    [self clearTLSSessionCache];
}

- (void)k93_handleDidEnterBackground:(NSNotification *)note {
    (void)note;
    [self drainConnectionPool];
}

- (BOOL)keepAliveEnabled {
    @synchronized(self) {
        return _keepAliveEnabled;
    }
}

- (void)setKeepAliveEnabled:(BOOL)keepAliveEnabled {
    BOOL shouldDrain = NO;
    @synchronized(self) {
        _keepAliveEnabled = keepAliveEnabled;
        if (!keepAliveEnabled) shouldDrain = YES;
    }
    if (shouldDrain) {
        [self drainConnectionPool];
    }
}

- (NSUInteger)maxIdleConnections {
    @synchronized(self) {
        return _maxIdleConnections;
    }
}

- (void)setMaxIdleConnections:(NSUInteger)maxIdleConnections {
    NSUInteger clamped = maxIdleConnections > 64u ? 64u : maxIdleConnections;
    uint32_t ttlMs = K93_STREAM_POOL_DEFAULT_IDLE_TTL_MS;
    @synchronized(self) {
        _maxIdleConnections = clamped;
        ttlMs = k93_clamp_timeout_ms(_idleConnectionTTLSeconds, K93_STREAM_POOL_DEFAULT_IDLE_TTL_MS);
    }
    if (_streamPool) {
        k93_stream_pool_set_limits(_streamPool, (size_t)clamped, ttlMs);
    }
}

- (NSTimeInterval)idleConnectionTTLSeconds {
    @synchronized(self) {
        return _idleConnectionTTLSeconds;
    }
}

- (void)setIdleConnectionTTLSeconds:(NSTimeInterval)idleConnectionTTLSeconds {
    NSTimeInterval eff = (isfinite(idleConnectionTTLSeconds) && idleConnectionTTLSeconds > 0.0)
                             ? idleConnectionTTLSeconds
                             : 30.0;
    if (eff < 1.0) eff = 1.0;
    if (eff > 600.0) eff = 600.0;
    NSUInteger maxIdle = K93_STREAM_POOL_DEFAULT_MAX_IDLE;
    @synchronized(self) {
        _idleConnectionTTLSeconds = eff;
        maxIdle = _maxIdleConnections;
    }
    if (_streamPool) {
        k93_stream_pool_set_limits(_streamPool, (size_t)maxIdle, (uint32_t)(eff * 1000.0));
    }
}

- (BOOL)sessionResumptionEnabled {
    @synchronized(self) {
        return _sessionResumptionEnabled;
    }
}

- (void)setSessionResumptionEnabled:(BOOL)sessionResumptionEnabled {
    BOOL shouldClear = NO;
    @synchronized(self) {
        _sessionResumptionEnabled = sessionResumptionEnabled;
        if (!sessionResumptionEnabled) shouldClear = YES;
    }
    if (shouldClear) {
        [self clearTLSSessionCache];
    }
}

- (NSUInteger)drainConnectionPool {
    return _streamPool ? (NSUInteger)k93_stream_pool_drain(_streamPool) : 0u;
}

- (NSUInteger)pruneExpiredConnections {
    return _streamPool ? (NSUInteger)k93_stream_pool_prune_expired(_streamPool) : 0u;
}

- (void)clearTLSSessionCache {
    if (_sessionCache) {
        k93_tls_session_cache_clear(_sessionCache);
    }
}

- (K93NetPoolStatistics *)poolStatistics {
    K93NetPoolStatistics *stats = [[K93NetPoolStatistics alloc] init];
    K93StreamPoolStats ps;
    k93_stream_pool_stats(_streamPool, &ps);
    stats.idleConnections = (NSUInteger)ps.idle_count;
    stats.maxIdleConnections = (NSUInteger)ps.max_idle;
    stats.idleTTLSeconds = (NSTimeInterval)ps.idle_ttl_ms / 1000.0;
    stats.poolHits = ps.hits;
    stats.poolMisses = ps.misses;
    stats.poolReleases = ps.releases;
    stats.poolEvictions = ps.evictions;
    stats.poolExpirations = ps.expirations;
    stats.poolStaleEvictions = ps.stale_evictions;

    K93TLSSessionCacheStats ss;
    k93_tls_session_cache_stats(_sessionCache, &ss);
    stats.cachedTLSSessions = (NSUInteger)ss.entry_count;
    stats.tlsSessionHits = ss.hits;
    stats.tlsSessionMisses = ss.misses;
    stats.tlsSessionStores = ss.stores;
    return stats;
}

- (void)attachTelemetryRecorder:(nullable K93TelemetryRecorder *)recorder {
    self.telemetryRecorder = recorder;
}

- (void)k93_emitTelemetryEvent:(K93NetTelemetryEvent *)ev {
    if (!ev) return;
    K93NetTelemetryHandlerBlock handler = self.telemetryHandler;
    if (handler) {
        handler(ev);
    }
    K93TelemetryRecorder *rec = self.telemetryRecorder;
    if (rec) {
        NSString *stage = @"http";
        if (ev.kind == K93NetTelemetryKindDownload) stage = @"download";
        else if (ev.kind == K93NetTelemetryKindSSE) stage = @"sse";
        else if (ev.kind == K93NetTelemetryKindWebSocket) stage = @"websocket";
        else if (ev.kind == K93NetTelemetryKindMQTT) stage = @"mqtt";
        [rec recordNetworkStage:stage
                      subsystem:@"K93NetClient"
                           host:ev.host
                           port:ev.port
                     durationMs:(double)ev.totalMs
                      errorCode:(int32_t)ev.errorCode
                       sysErrno:(int32_t)ev.osErrno
                         detail:ev.errorDetail
                         fields:[ev toJSONDictionary]];
    }
}

+ (NSString *)defaultUserAgent {
    return kK93DefaultUserAgent;
}

+ (NSString *)defaultCABundleURLString {
    return @K93_CA_MOZILLA_BUNDLE_URL;
}

+ (NSString *)caBundleUpdateURL {
    NSString *saved = [[[NSUserDefaults standardUserDefaults] stringForKey:K93NetCustomCABundleURLKey]
                       stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    return (saved.length > 0) ? saved : @K93_CA_MOZILLA_BUNDLE_URL;
}

+ (void)setCABundleUpdateURL:(nullable NSString *)urlString {
    NSString *trimmed = [urlString stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    if (trimmed.length == 0 || [trimmed isEqualToString:@K93_CA_MOZILLA_BUNDLE_URL]) {
        [ud removeObjectForKey:K93NetCustomCABundleURLKey];
    } else {
        [ud setObject:trimmed forKey:K93NetCustomCABundleURLKey];
    }
    [ud synchronize];
}

+ (BOOL)hasEmbeddedTLS {
    return k93_tls_is_available() ? YES : NO;
}

+ (NSString *)tlsBackendDescription {
    return [self currentCABundleMetadata].tlsBackendDescription;
}

+ (NSInteger)loadedRootCACount {
    return [self currentCABundleMetadata].certCount;
}

+ (BOOL)verifyEmbeddedTLSContext:(NSString * _Nullable * _Nullable)outDetails {
    K93SharedCAHolder *holder = k93_acquire_ca_holder();
    K93CABundleMetadata *meta = [holder toMetadata];
    BOOL ok = (holder.caContext != NULL && meta.certCount >= (meta.hasUserBundle ? 1 : 100));
    if (outDetails) {
        *outDetails = [NSString stringWithFormat:@"%@ loaded=%ld skipped=%ld source=%@",
                       meta.tlsBackendDescription,
                       (long)meta.certCount,
                       (long)meta.skippedCount,
                       meta.sourceDisplayName];
    }
    return ok;
}

+ (NSString *)certsDirectoryPath {
    return k93_effective_certs_dir();
}

+ (void)setCertsDirectoryPath:(nullable NSString *)path {
    NSString *trimmed = [path stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    @synchronized(k93_net_ca_reload_lock()) {
        @synchronized(k93_net_ca_lock()) {
            g_k93_certs_dir = (trimmed.length > 0) ? [trimmed copy] : nil;
            g_k93_ca_gen++;
        }
        [self reloadTrustedCABundle];
    }
}

+ (K93CABundleMetadata *)currentCABundleMetadata {
    K93SharedCAHolder *holder = k93_acquire_ca_holder();
    return [holder toMetadata];
}

+ (BOOL)reloadTrustedCABundle {
    NS_VALID_UNTIL_END_OF_SCOPE K93SharedCAHolder *previousHolder = nil;
    @synchronized(k93_net_ca_reload_lock()) {
        NSString *dir = nil;
        @synchronized(k93_net_ca_lock()) {
            dir = g_k93_certs_dir.length > 0 ? g_k93_certs_dir : k93_default_certs_dir();
        }
        K93SharedCAHolder *fresh = [[K93SharedCAHolder alloc] initWithCertsDir:dir];
        if (!fresh.caContext || k93_tls_ca_loaded_count(fresh.caContext) == 0u) {
            return NO;
        }
        @synchronized(k93_net_ca_lock()) {
            previousHolder = g_k93_ca_holder;
            g_k93_ca_holder = fresh;
            g_k93_ca_gen++;
        }
    }
    /* Synchronously drain all pooled sockets & TLS sessions while previousHolder is still retained */
    k93_drain_all_live_clients();
    dispatch_async(dispatch_get_main_queue(), ^{
        [[NSNotificationCenter defaultCenter] postNotificationName:K93NetCABundleDidChangeNotification object:nil];
    });
    return YES;
}

- (BOOL)reloadTrustedCABundle {
    return [[self class] reloadTrustedCABundle];
}

+ (BOOL)installCABundlePEMData:(NSData *)pemData
                      fileName:(nullable NSString *)fileName
                     certCount:(nullable NSInteger *)outCertCount
                         error:(NSError * _Nullable * _Nullable)error {
    if (outCertCount) *outCertCount = 0;
    if (!pemData || pemData.length == 0) {
        if (error) *error = k93_netError(K93_CA_ERR_EMPTY, @"Empty PEM certificate data");
        return NO;
    }

    /* Validate strictly in pure C99 BEFORE modifying disk */
    K93CABundleInfo info;
    int vret = k93_ca_validate_pem((const uint8_t *)pemData.bytes, pemData.length, &info);
    if (vret != K93_CA_OK || info.cert_count == 0u) {
        if (error) {
            NSString *msg = info.error_message[0]
                ? [NSString stringWithUTF8String:info.error_message]
                : @"Invalid PEM certificate bundle";
            *error = k93_netError(vret, msg);
        }
        return NO;
    }

    NSString *targetName = [fileName stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (targetName.length == 0) targetName = @"cacert.pem";
    if (!k93_ca_is_safe_pem_filename(targetName.UTF8String)) {
        if (error) *error = k93_netError(-30, @"Invalid certificate filename (must be safe *.pem)");
        return NO;
    }

    @synchronized(k93_net_ca_reload_lock()) {
        NSString *certsDir = k93_effective_certs_dir();
        NSFileManager *fm = [NSFileManager defaultManager];
        NSError *dirErr = nil;
        if (![fm createDirectoryAtPath:certsDir withIntermediateDirectories:YES attributes:nil error:&dirErr]) {
            if (error) *error = dirErr;
            return NO;
        }

        NSString *destPath = [certsDir stringByAppendingPathComponent:targetName];
        NSData *prevData = [fm fileExistsAtPath:destPath] ? [NSData dataWithContentsOfFile:destPath] : nil;

        if (k93_atomic_write_file(destPath.fileSystemRepresentation, pemData.bytes, pemData.length) != 0) {
            if (error) *error = k93_netError(-31, @"Atomic write of certificate bundle failed");
            return NO;
        }

        if (![self reloadTrustedCABundle]) {
            if (prevData.length > 0) {
                (void)k93_atomic_write_file(destPath.fileSystemRepresentation, prevData.bytes, prevData.length);
            } else {
                unlink(destPath.fileSystemRepresentation);
            }
            [self reloadTrustedCABundle];
            if (error) *error = k93_netError(-32, @"Hot-reload of CA chain failed");
            return NO;
        }
    }

    if (outCertCount) *outCertCount = (NSInteger)info.cert_count;
    return YES;
}

+ (BOOL)resetCABundleToBundledError:(NSError * _Nullable * _Nullable)error {
    return [self resetCABundleToBundledIncludingExtras:NO error:error];
}

+ (BOOL)resetCABundleToBundledIncludingExtras:(BOOL)removeExtras
                                        error:(NSError * _Nullable * _Nullable)error {
    @synchronized(k93_net_ca_reload_lock()) {
        NSString *certsDir = k93_effective_certs_dir();
        NSString *userPath = [certsDir stringByAppendingPathComponent:@"cacert.pem"];
        NSFileManager *fm = [NSFileManager defaultManager];
        if ([fm fileExistsAtPath:userPath]) {
            NSError *rmErr = nil;
            if (![fm removeItemAtPath:userPath error:&rmErr]) {
                if (error) *error = rmErr;
                return NO;
            }
        }
        if (removeExtras) {
            NSArray<NSString *> *entries = [fm contentsOfDirectoryAtPath:certsDir error:nil];
            for (NSString *name in entries) {
                if (k93_ca_is_safe_pem_filename(name.UTF8String)) {
                    [fm removeItemAtPath:[certsDir stringByAppendingPathComponent:name] error:nil];
                }
            }
        }
        if (![self reloadTrustedCABundle]) {
            if (error) *error = k93_netError(-32, @"Hot-reload of bundled CA chain failed");
            return NO;
        }
        return YES;
    }
}

- (BOOL)resetCABundleToBundledError:(NSError * _Nullable * _Nullable)error {
    return [[self class] resetCABundleToBundledError:error];
}

#pragma mark - Core Sync HTTP Execution over K93TLSStream + K93HTTPParser

static NSString *k93_stream_error_message(int crc, const k93_net_stream_tcap_t *tcap) {
    NSString *base = (crc == K93_STREAM_ERR_TLS_VERIFY)   ? @"TLS certificate verification failed"
                   : (crc == K93_STREAM_ERR_TLS_PIN)      ? @"TLS certificate pin mismatch"
                   : (crc == K93_STREAM_ERR_TLS_MISMATCH) ? @"TLS/plaintext protocol mismatch"
                   : (crc == K93_STREAM_ERR_TIMEOUT)      ? @"Connection timed out"
                   : (crc == K93_STREAM_ERR_RESOLVE)      ? @"DNS resolution failed"
                   : [NSString stringWithFormat:@"Connection failed (%d)", crc];
    if (tcap && tcap->has_event && tcap->last_event.error_detail[0] != '\0') {
        NSString *det = k93_string_from_cstr_lossy(tcap->last_event.error_detail);
        if (det.length > 0 && ![base isEqualToString:det]) {
            return [NSString stringWithFormat:@"%@: %@", base, det];
        }
    }
    return base;
}

- (K93NetResponse *)executeRequestSync:(K93NetRequest *)req
                              destPath:(nullable NSString *)destPath
                  allowSchemeDowngrade:(BOOL)allowDowngrade
                                  task:(K93NetTask *)task {
    uint64_t caGen = 0u;
    NS_VALID_UNTIL_END_OF_SCOPE K93SharedCAHolder *caHolder = k93_acquire_ca_holder_with_gen(&caGen);
    K93NetResponse *resp = [[K93NetResponse alloc] init];

    NSString *currentURLStr = req.urlString ?: @"";
    NSString *currentMethod = req.method.length > 0 ? req.method.uppercaseString : @"GET";
    NSMutableDictionary<NSString *, NSString *> *currentHeaders =
        req.headers ? [req.headers mutableCopy] : [NSMutableDictionary dictionary];
    NSData *currentBody = req.body;
    NS_VALID_UNTIL_END_OF_SCOPE K93NetProgressBlock progressCopy = [req.progressBlock copy];
    K93NetTelemetryKind telKind = (destPath.length > 0) ? K93NetTelemetryKindDownload : K93NetTelemetryKindHTTP;

    if (req.username.length > 0 || req.password.length > 0) {
        BOOL hasAuth = NO;
        for (NSString *k in currentHeaders) {
            if ([k.lowercaseString isEqualToString:@"authorization"]) {
                hasAuth = YES;
                break;
            }
        }
        if (!hasAuth) {
            char basic[512];
            int brc = k93_http_build_basic_auth(req.username.UTF8String,
                                                req.password.UTF8String,
                                                basic, sizeof(basic));
            if (brc != K93_HTTP_OK) {
                k93_net_secure_zero(basic, sizeof(basic));
                resp.error = k93_netError(brc, @"Failed encoding Basic Auth credentials");
                return resp;
            }
            currentHeaders[@"Authorization"] = [NSString stringWithUTF8String:basic];
            k93_net_secure_zero(basic, sizeof(basic));
        }
    }

    NSInteger maxHops = req.followRedirects ? MAX((NSInteger)0, req.maxRedirects) : 0;

    for (NSInteger hop = 0; hop <= maxHops; hop++) {
        if ([task isCancelled]) {
            resp.error = k93_netError(-999, @"Request cancelled");
            return resp;
        }

        uint64_t hopStartMs = k93_now_ms_net();
        resp = [[K93NetResponse alloc] init];
        resp.finalURLString = currentURLStr;

        K93URL parsed;
        if (k93_url_parse(currentURLStr.UTF8String, &parsed) != K93_HTTP_OK ||
            (strcmp(parsed.scheme, "http") != 0 && strcmp(parsed.scheme, "https") != 0)) {
            resp.error = k93_netError(-1, @"Invalid HTTP/HTTPS URL");
            return resp;
        }

        if (!allowDowngrade && !parsed.is_tls) {
            resp.error = k93_netError(-21, @"Refused insecure HTTP downgrade");
            return resp;
        }

        k93_pin_ctx_t pinCtx;
        memset(&pinCtx, 0, sizeof(pinCtx));
        if (parsed.is_tls) {
            NSError *pinErr = nil;
            if (!k93_configure_pin(req.pinnedSHA256Hex, &pinCtx, &pinErr)) {
                resp.error = pinErr;
                return resp;
            }
        }

        char authTag[96];
        snprintf(authTag, sizeof(authTag), "ca%llu|%s",
                 (unsigned long long)caGen,
                 (parsed.is_tls && pinCtx.has_expected) ? pinCtx.expected_hex : "nopin");

        BOOL usePool = (self.keepAliveEnabled && !req.disableKeepAlive && self.maxIdleConnections > 0u);
        char poolKey[320];
        if (usePool) {
            if (k93_stream_pool_make_key(parsed.host,
                                         parsed.port,
                                         parsed.is_tls,
                                         req.allowSelfSigned ? true : false,
                                         authTag,
                                         poolKey,
                                         sizeof(poolKey)) != K93_STREAM_OK) {
                usePool = NO;
            }
        }

        uint32_t timeoutMs = k93_clamp_timeout_ms(req.timeoutSeconds, 20000u);

        /* Build HTTP/1.1 request bytes once per hop (reusable across stale-socket retry) */
        NSString *hostHdr = k93_format_host_header(&parsed);
        NSString *target = parsed.query[0] != '\0'
            ? [NSString stringWithFormat:@"%s?%s", parsed.path, parsed.query]
            : [NSString stringWithUTF8String:parsed.path];
        NSString *uaProp = self.userAgent;
        NSString *ua = uaProp.length > 0 ? uaProp : kK93DefaultUserAgent;
        NSString *ae = (req.acceptGzip && destPath.length == 0) ? @"gzip, deflate" : @"identity";
        NSString *connHdr = usePool ? @"keep-alive" : @"close";

        NSMutableString *reqStr = [NSMutableString stringWithFormat:
            @"%@ %@ HTTP/1.1\r\nHost: %@\r\nUser-Agent: %@\r\nAccept-Encoding: %@\r\nConnection: %@\r\n",
            k93_stripHeaderCTL(currentMethod),
            k93_stripHeaderCTL(target),
            k93_stripHeaderCTL(hostHdr),
            k93_stripHeaderCTL(ua),
            ae,
            connHdr];

        for (NSString *k in currentHeaders) {
            NSString *ck = k93_stripHeaderCTL(k);
            NSString *kl = ck.lowercaseString;
            if (ck.length == 0 || k93_is_disallowed_http_header(kl)) {
                continue;
            }
            [reqStr appendFormat:@"%@: %@\r\n", ck, k93_stripHeaderCTL(currentHeaders[k])];
        }
        if (currentBody.length > 0) {
            [reqStr appendFormat:@"Content-Length: %lu\r\n", (unsigned long)currentBody.length];
        } else if ([currentMethod isEqualToString:@"POST"] ||
                   [currentMethod isEqualToString:@"PUT"] ||
                   [currentMethod isEqualToString:@"PATCH"]) {
            [reqStr appendString:@"Content-Length: 0\r\n"];
        }
        [reqStr appendString:@"\r\n"];
        NSData *hdrData = [reqStr dataUsingEncoding:NSUTF8StringEncoding];

        BOOL shouldRedirect = NO;
        NSString *redirectTarget = nil;
        K93NetTelemetryEvent *telEv = [[K93NetTelemetryEvent alloc] init];
        telEv.kind = telKind;
        telEv.method = currentMethod;
        telEv.scheme = k93_string_from_cstr_lossy(parsed.scheme);
        telEv.host = k93_string_from_cstr_lossy(parsed.host);
        telEv.port = parsed.port;
        telEv.path = k93_string_from_cstr_lossy(parsed.path);
        telEv.usedTLS = parsed.is_tls ? YES : NO;

        /* Attempt up to twice when a pooled Keep-Alive socket turns out to be stale/closed by peer */
        for (int attempt = 0; attempt < 2; attempt++) {
            resp.statusCode = 0;
            resp.headers = @{};
            resp.body = nil;
            resp.error = nil;
            resp.tlsVersion = nil;
            resp.tlsCipher = nil;
            resp.peerCertSHA256Hex = nil;
            resp.reusedConnection = NO;
            resp.tlsSessionResumed = NO;
            resp.dnsMs = 0u;
            resp.tcpMs = 0u;
            resp.tlsMs = 0u;
            resp.ttfbMs = 0u;
            resp.totalMs = 0u;
            pinCtx.observed_hex[0] = '\0';

            K93TLSStream *stream = NULL;
            BOOL reusedConn = NO;
            k93_net_stream_tcap_t tcap;
            memset(&tcap, 0, sizeof(tcap));

            if (attempt == 0 && usePool && _streamPool) {
                stream = k93_stream_pool_acquire(_streamPool, poolKey);
                if (stream) {
                    reusedConn = YES;
                    (void)k93_stream_set_timeout(stream, timeoutMs);
                }
            }

            if (!stream) {
                K93TLSStreamConfig tlsCfg;
                k93_tls_config_init(&tlsCfg, parsed.is_tls);
                tlsCfg.allow_self_signed = req.allowSelfSigned ? true : false;
                tlsCfg.timeout_ms = timeoutMs;
                tlsCfg.shared_ca = caHolder.caContext;
                tlsCfg.telemetry_cb = k93_net_stream_tcap_cb;
                tlsCfg.telemetry_ctx = &tcap;
                if (parsed.is_tls) {
                    if (pinCtx.has_expected) {
                        /* Pinned requests verify the live leaf cert on every handshake;
                         * keep-alive pooling still reuses verified pinned connections. */
                        tlsCfg.fingerprint_cb = k93_pin_verify_cb;
                        tlsCfg.fingerprint_ctx = &pinCtx;
                    } else if (self.sessionResumptionEnabled && _sessionCache) {
                        tlsCfg.session_cache = _sessionCache;
                        tlsCfg.session_cache_tag = authTag;
                    }
                }

                int crc = k93_stream_connect(parsed.host, parsed.port, &tlsCfg, &stream);
                if (crc != K93_STREAM_OK || !stream) {
                    NSString *msg = k93_stream_error_message(crc, &tcap);
                    resp.error = k93_netError(crc, msg);
                    if (tcap.has_event) {
                        resp.dnsMs = tcap.last_event.dns_ms;
                        resp.tcpMs = tcap.last_event.tcp_ms;
                        resp.tlsMs = tcap.last_event.tls_ms;
                        telEv.osErrno = tcap.last_event.os_errno;
                        telEv.mbedtlsError = tcap.last_event.mbedtls_err;
                    }
                    resp.totalMs = k93_elapsed_ms_net(hopStartMs, k93_now_ms_net());
                    telEv.errorCode = crc;
                    telEv.errorDetail = msg;
                    telEv.dnsMs = resp.dnsMs;
                    telEv.tcpMs = resp.tcpMs;
                    telEv.tlsMs = resp.tlsMs;
                    telEv.totalMs = resp.totalMs;
                    [self k93_emitTelemetryEvent:telEv];
                    return resp;
                }
                /* Detach stack-scoped telemetry callback before stream can enter pool */
                k93_stream_set_telemetry_cb(stream, NULL, NULL);
            }

            [task setTrackedFD:k93_stream_get_fd(stream)];
            resp.reusedConnection = reusedConn;
            resp.tlsVersion = k93_string_from_cstr_lossy(k93_stream_get_tls_version(stream));
            const char *cipherC = k93_stream_get_tls_cipher(stream);
            resp.tlsCipher = (cipherC && cipherC[0] != '\0') ? k93_string_from_cstr_lossy(cipherC) : nil;

            if (!reusedConn) {
                K93StreamMetrics sm;
                if (k93_stream_get_metrics(stream, &sm)) {
                    resp.dnsMs = sm.dns_ms;
                    resp.tcpMs = sm.tcp_ms;
                    resp.tlsMs = sm.tls_ms;
                    resp.tlsSessionResumed = sm.session_resumed ? YES : NO;
                }
            } else {
                resp.dnsMs = 0u;
                resp.tcpMs = 0u;
                resp.tlsMs = 0u;
                resp.tlsSessionResumed = NO;
            }

            uint8_t peerFp[32];
            if (pinCtx.observed_hex[0] != '\0') {
                resp.peerCertSHA256Hex = [NSString stringWithUTF8String:pinCtx.observed_hex];
            } else if (k93_stream_get_peer_sha256(stream, peerFp)) {
                char hex[65];
                if (k93_hex_encode(peerFp, 32u, hex, sizeof(hex)) == 0) {
                    resp.peerCertSHA256Hex = [NSString stringWithUTF8String:hex];
                }
            }

            BOOL methodIdempotentForRetry =
                ([currentMethod isEqualToString:@"GET"] ||
                 [currentMethod isEqualToString:@"HEAD"] ||
                 [currentMethod isEqualToString:@"OPTIONS"] ||
                 [currentMethod isEqualToString:@"PUT"] ||
                 [currentMethod isEqualToString:@"DELETE"]);

            uint64_t reqSendMs = k93_now_ms_net();
            int wrc = k93_stream_write_all(stream, hdrData.bytes, hdrData.length);
            if (wrc == K93_STREAM_OK && currentBody.length > 0) {
                wrc = k93_stream_write_all(stream, currentBody.bytes, currentBody.length);
            }
            if (wrc != K93_STREAM_OK) {
                int wErrno = k93_stream_last_errno(stream);
                int wMbed = k93_stream_last_mbedtls_error(stream);
                NSString *wErrStr = k93_string_from_cstr_lossy(k93_stream_last_error(stream));
                [task setTrackedFD:-1];
                k93_stream_close(stream);
                if (reusedConn && attempt == 0 && methodIdempotentForRetry && ![task isCancelled]) {
                    continue; /* Stale pooled socket failed on write: retry idempotent request once on fresh socket */
                }
                NSString *msg = (wErrStr.length > 0)
                    ? [NSString stringWithFormat:@"Failed writing HTTP request: %@", wErrStr]
                    : @"Failed writing HTTP request";
                resp.error = k93_netError(wrc, msg);
                resp.totalMs = k93_elapsed_ms_net(hopStartMs, k93_now_ms_net());
                telEv.errorCode = wrc;
                telEv.osErrno = wErrno;
                telEv.mbedtlsError = wMbed;
                telEv.errorDetail = msg;
                telEv.reusedConnection = reusedConn;
                telEv.tlsSessionResumed = resp.tlsSessionResumed;
                telEv.tlsVersion = resp.tlsVersion;
                telEv.tlsCipher = resp.tlsCipher;
                telEv.dnsMs = resp.dnsMs;
                telEv.tcpMs = resp.tcpMs;
                telEv.tlsMs = resp.tlsMs;
                telEv.totalMs = resp.totalMs;
                [self k93_emitTelemetryEvent:telEv];
                return resp;
            }

            /* Read & parse response */
            static volatile unsigned long g_k93_dl_seq = 0UL;
            NSString *tmpPath = nil;
            if (destPath.length > 0) {
                unsigned long seq = __sync_add_and_fetch(&g_k93_dl_seq, 1UL);
                tmpPath = [destPath stringByAppendingFormat:@".tmp.%d.%lu", (int)getpid(), seq];
            }
            FILE *outFP = NULL;
            NS_VALID_UNTIL_END_OF_SCOPE NSMutableData *bodyAcc =
                (destPath.length > 0) ? nil : [NSMutableData data];

            k93_client_body_ctx_t bctx;
            memset(&bctx, 0, sizeof(bctx));
            bctx.body_acc = bodyAcc;
            bctx.expected = -1;
            bctx.progress = progressCopy;

            K93HTTPParser hp;
            k93_http_parser_init(&hp, false, k93_client_body_cb, &bctx);
            hp.forbid_body = [currentMethod isEqualToString:@"HEAD"] ? true : false;
            k93_http_parser_set_limits(&hp, 64u * 1024u,
                                       destPath.length > 0 ? (256u * 1024u * 1024u) : kK93MaxInMemoryBodyBytes);

            uint8_t rbuf[16384];
            int prc = K93_HTTP_INCOMPLETE;
            BOOL hdrProcessed = NO;
            BOOL retryStale = NO;
            BOOL gotFirstByte = NO;
            size_t totalRawRead = 0u;
            size_t leftoverBytes = 0u;
            int readErrno = 0;
            int readMbedErr = 0;
            NSString *readErrDetail = nil;

            while (prc == K93_HTTP_INCOMPLETE) {
                @autoreleasepool {
                    if ([task isCancelled]) {
                        prc = K93_HTTP_ERR_ABORTED;
                        break;
                    }
                    ssize_t got = k93_stream_read(stream, rbuf, sizeof(rbuf));
                    if (got == 0) {
                        if (totalRawRead == 0u && reusedConn && attempt == 0 &&
                            methodIdempotentForRetry && ![task isCancelled]) {
                            retryStale = YES;
                            break;
                        }
                        prc = k93_http_parser_finish_eof(&hp);
                        break;
                    }
                    if (got < 0) {
                        readErrno = k93_stream_last_errno(stream);
                        readMbedErr = k93_stream_last_mbedtls_error(stream);
                        readErrDetail = k93_string_from_cstr_lossy(k93_stream_last_error(stream));
                        if (totalRawRead == 0u && reusedConn && attempt == 0 &&
                            methodIdempotentForRetry && ![task isCancelled] &&
                            got != K93_STREAM_ERR_TIMEOUT) {
                            retryStale = YES;
                            break;
                        }
                        prc = (got == K93_STREAM_ERR_TIMEOUT) ? K93_STREAM_ERR_TIMEOUT : K93_HTTP_ERR_SYNTAX;
                        break;
                    }

                    if (!gotFirstByte) {
                        gotFirstByte = YES;
                        resp.ttfbMs = k93_elapsed_ms_net(reqSendMs, k93_now_ms_net());
                    }
                    totalRawRead += (size_t)got;

                    size_t off = 0u;
                    while (off < (size_t)got && prc == K93_HTTP_INCOMPLETE) {
                        if (!hdrProcessed) {
                            size_t cons = 0u;
                            prc = k93_http_parser_feed(&hp, rbuf + off, 1u, &cons);
                            off += (cons > 0u ? cons : 1u);
                            if (hp.msg.headers_complete) {
                                hdrProcessed = YES;
                                resp.statusCode = hp.msg.status_code;
                                bctx.expected = hp.msg.content_length;

                                NSMutableDictionary<NSString *, NSString *> *hdict =
                                    [NSMutableDictionary dictionaryWithCapacity:hp.msg.header_count];
                                for (size_t i = 0u; i < hp.msg.header_count; i++) {
                                    NSString *k = k93_string_from_cstr_lossy(hp.msg.headers[i].name).lowercaseString;
                                    NSString *v = k93_string_from_cstr_lossy(hp.msg.headers[i].value);
                                    if (k.length > 0 && v) hdict[k] = v;
                                }
                                resp.headers = hdict;

                                if (k93_isRedirectCode(resp.statusCode) &&
                                    hdict[@"location"].length > 0 &&
                                    hop < maxHops) {
                                    NSURL *baseURL = [NSURL URLWithString:currentURLStr];
                                    NSURL *resolved = [NSURL URLWithString:hdict[@"location"] relativeToURL:baseURL];
                                    if (resolved.absoluteString.length > 0) {
                                        redirectTarget = resolved.absoluteString;
                                        shouldRedirect = YES;
                                        prc = K93_HTTP_OK;
                                        break;
                                    }
                                }

                                if ([currentMethod isEqualToString:@"HEAD"]) {
                                    prc = K93_HTTP_OK;
                                    break;
                                }

                                if (tmpPath && resp.statusCode >= 200 && resp.statusCode < 300) {
                                    int dlfd = open(tmpPath.fileSystemRepresentation,
                                                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW,
                                                    0600);
                                    if (dlfd >= 0) {
                                        outFP = fdopen(dlfd, "wb");
                                        if (!outFP) {
                                            close(dlfd);
                                            unlink(tmpPath.fileSystemRepresentation);
                                        }
                                    }
                                    if (!outFP) {
                                        bctx.write_failed = YES;
                                        prc = K93_HTTP_ERR_ABORTED;
                                        break;
                                    }
                                    bctx.out_fp = outFP;
                                }
                            }
                        } else {
                            size_t cons = 0u;
                            prc = k93_http_parser_feed(&hp, rbuf + off, (size_t)got - off, &cons);
                            off += cons;
                            if (cons == 0u) break;
                        }
                    }
                    leftoverBytes = (off < (size_t)got) ? ((size_t)got - off) : 0u;
                }
            }

            if (retryStale) {
                [task setTrackedFD:-1];
                k93_stream_close(stream);
                if (outFP) {
                    fclose(outFP);
                    outFP = NULL;
                }
                if (tmpPath) unlink(tmpPath.fileSystemRepresentation);
                k93_http_parser_free(&hp);
                continue; /* Retry once on fresh connection */
            }

            BOOL canPool = usePool &&
                           _streamPool != NULL &&
                           ![task isCancelled] &&
                           prc == K93_HTTP_OK &&
                           !bctx.write_failed &&
                           hp.msg.keep_alive &&
                           !hp.expect_body_eof &&
                           leftoverBytes == 0u &&
                           !(resp.statusCode >= 100 && resp.statusCode < 200) &&
                           (!shouldRedirect || hp.msg.message_complete) &&
                           (k93_current_ca_gen() == caGen);

            [task setTrackedFD:-1];
            if (canPool) {
                (void)k93_stream_pool_release(_streamPool, poolKey, stream);
                /* Close TOCTOU window if reloadTrustedCABundle incremented caGen concurrently */
                if (k93_current_ca_gen() != caGen) {
                    [self drainConnectionPool];
                }
            } else {
                k93_stream_close(stream);
            }

            if (outFP) {
                BOOL flushOK = (fflush(outFP) == 0);
                if (flushOK && fsync(fileno(outFP)) != 0) flushOK = NO;
                if (fclose(outFP) != 0) flushOK = NO;
                if (!flushOK) bctx.write_failed = YES;
            }

            resp.totalMs = k93_elapsed_ms_net(hopStartMs, k93_now_ms_net());

            if (shouldRedirect && redirectTarget.length > 0) {
                if (tmpPath) unlink(tmpPath.fileSystemRepresentation);
                k93_http_parser_free(&hp);

                telEv.statusCode = resp.statusCode;
                telEv.dnsMs = resp.dnsMs;
                telEv.tcpMs = resp.tcpMs;
                telEv.tlsMs = resp.tlsMs;
                telEv.ttfbMs = resp.ttfbMs;
                telEv.totalMs = resp.totalMs;
                telEv.reusedConnection = resp.reusedConnection;
                telEv.tlsSessionResumed = resp.tlsSessionResumed;
                telEv.tlsVersion = resp.tlsVersion;
                telEv.tlsCipher = resp.tlsCipher;
                telEv.bytesReceived = bctx.received;
                [self k93_emitTelemetryEvent:telEv];
                break;
            }

            if ([task isCancelled]) {
                if (tmpPath) unlink(tmpPath.fileSystemRepresentation);
                resp.error = k93_netError(-999, @"Request cancelled");
            } else if (prc != K93_HTTP_OK || bctx.write_failed) {
                if (tmpPath) unlink(tmpPath.fileSystemRepresentation);
                NSString *emsg = (readErrDetail.length > 0)
                    ? [NSString stringWithFormat:@"HTTP response read failed: %@", readErrDetail]
                    : @"HTTP response read or parse failed";
                resp.error = k93_netError(prc, emsg);
            } else if (tmpPath) {
                if (resp.statusCode >= 200 && resp.statusCode < 300) {
                    if (rename(tmpPath.fileSystemRepresentation, destPath.fileSystemRepresentation) != 0) {
                        unlink(tmpPath.fileSystemRepresentation);
                        resp.error = k93_netError(-28, @"Failed moving downloaded file into place");
                    } else if (progressCopy && bctx.received > 0) {
                        int64_t rx = bctx.received;
                        int64_t ex = bctx.expected;
                        dispatch_async(dispatch_get_main_queue(), ^{
                            progressCopy(rx, ex);
                        });
                    }
                } else {
                    unlink(tmpPath.fileSystemRepresentation);
                }
            } else {
                /* Transparent gzip / deflate decompression when Content-Encoding indicates it */
                const char *ce = k93_http_get_header(&hp.msg, "Content-Encoding");
                if (ce && bodyAcc.length > 0) {
                    if (k93_http_header_contains_token(ce, "gzip")) {
                        uint8_t *dec = NULL;
                        size_t dec_len = 0u;
                        int drc = k93_http_decompress_gzip((const uint8_t *)bodyAcc.bytes,
                                                           bodyAcc.length,
                                                           kK93MaxDecompressedBodyBytes,
                                                           &dec, &dec_len);
                        if (drc == K93_HTTP_OK && dec) {
                            resp.body = [NSData dataWithBytesNoCopy:dec length:dec_len freeWhenDone:YES];
                        } else {
                            free(dec);
                            resp.error = k93_netError(drc, @"Gzip decompression failed or exceeded limit");
                        }
                    } else if (k93_http_header_contains_token(ce, "deflate")) {
                        uint8_t *dec = NULL;
                        size_t dec_len = 0u;
                        int drc = k93_http_decompress_deflate((const uint8_t *)bodyAcc.bytes,
                                                              bodyAcc.length,
                                                              true,
                                                              kK93MaxDecompressedBodyBytes,
                                                              &dec, &dec_len);
                        if (drc != K93_HTTP_OK) {
                            free(dec);
                            dec = NULL;
                            drc = k93_http_decompress_deflate((const uint8_t *)bodyAcc.bytes,
                                                              bodyAcc.length,
                                                              false,
                                                              kK93MaxDecompressedBodyBytes,
                                                              &dec, &dec_len);
                        }
                        if (drc == K93_HTTP_OK && dec) {
                            resp.body = [NSData dataWithBytesNoCopy:dec length:dec_len freeWhenDone:YES];
                        } else {
                            free(dec);
                            resp.error = k93_netError(drc, @"Deflate decompression failed or exceeded limit");
                        }
                    } else {
                        resp.body = bodyAcc;
                    }
                } else {
                    resp.body = bodyAcc;
                }
                if (!resp.error && progressCopy && bctx.received > 0) {
                    int64_t rx = bctx.received;
                    int64_t ex = bctx.expected;
                    dispatch_async(dispatch_get_main_queue(), ^{
                        progressCopy(rx, ex);
                    });
                }
            }

            telEv.statusCode = resp.statusCode;
            telEv.errorCode = resp.error ? resp.error.code : 0;
            telEv.osErrno = readErrno;
            telEv.mbedtlsError = readMbedErr;
            telEv.errorDetail = resp.error ? resp.error.localizedDescription : nil;
            telEv.dnsMs = resp.dnsMs;
            telEv.tcpMs = resp.tcpMs;
            telEv.tlsMs = resp.tlsMs;
            telEv.ttfbMs = resp.ttfbMs;
            telEv.totalMs = resp.totalMs;
            telEv.reusedConnection = resp.reusedConnection;
            telEv.tlsSessionResumed = resp.tlsSessionResumed;
            telEv.tlsVersion = resp.tlsVersion;
            telEv.tlsCipher = resp.tlsCipher;
            telEv.bytesReceived = bctx.received;
            [self k93_emitTelemetryEvent:telEv];

            k93_http_parser_free(&hp);
            break;
        }

        if (shouldRedirect && redirectTarget.length > 0) {
            K93URL nextParsed;
            if (k93_url_parse(redirectTarget.UTF8String, &nextParsed) == K93_HTTP_OK) {
                if (strcmp(parsed.host, nextParsed.host) != 0 ||
                    strcmp(parsed.scheme, nextParsed.scheme) != 0 ||
                    parsed.port != nextParsed.port) {
                    NSArray<NSString *> *keys = [currentHeaders allKeys];
                    for (NSString *k in keys) {
                        NSString *kl = k.lowercaseString;
                        if ([kl isEqualToString:@"authorization"] ||
                            [kl isEqualToString:@"cookie"]) {
                            [currentHeaders removeObjectForKey:k];
                        }
                    }
                }
            }
            if (resp.statusCode == 303 ||
                ((resp.statusCode == 301 || resp.statusCode == 302) &&
                 [currentMethod isEqualToString:@"POST"])) {
                currentMethod = @"GET";
                currentBody = nil;
                NSArray<NSString *> *keys = [currentHeaders allKeys];
                for (NSString *k in keys) {
                    NSString *kl = k.lowercaseString;
                    if ([kl isEqualToString:@"content-type"] ||
                        [kl isEqualToString:@"content-length"]) {
                        [currentHeaders removeObjectForKey:k];
                    }
                }
            }
            currentURLStr = redirectTarget;
            continue;
        }

        break;
    }

    return resp;
}

#pragma mark - Public Async Request & Download APIs

- (K93NetTask *)request:(K93NetRequest *)request
             completion:(K93NetCompletionBlock)completion {
    K93NetTask *task = [[K93NetTask alloc] init];
    if (!request) {
        K93NetResponse *resp = [[K93NetResponse alloc] init];
        resp.error = k93_netError(-1, @"Nil request");
        dispatch_async(dispatch_get_main_queue(), ^{
            if (completion) completion(resp);
        });
        return task;
    }

    K93NetRequest *snap = k93_snapshot_request(request);
    K93NetCompletionBlock done = [completion copy];
    dispatch_async(self.netQueue, ^{
        @autoreleasepool {
            K93NetResponse *resp = [self executeRequestSync:snap
                                                   destPath:nil
                                       allowSchemeDowngrade:YES
                                                       task:task];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (done) done(resp);
            });
        }
    });
    return task;
}

- (K93NetTask *)requestWithMethod:(NSString *)method
                        urlString:(NSString *)urlString
                          headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                             body:(nullable NSData *)body
                       completion:(K93NetCompletionBlock)completion {
    K93NetRequest *req = [K93NetRequest requestWithMethod:method urlString:urlString];
    req.headers = headers;
    req.body = body;
    return [self request:req completion:completion];
}

- (K93NetTask *)downloadURLString:(NSString *)urlString
                       toFilePath:(NSString *)destPath
                          headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                         progress:(nullable K93NetProgressBlock)progress
                       completion:(K93NetDownloadCompletionBlock)completion {
    K93NetTask *task = [[K93NetTask alloc] init];
    K93NetRequest *req = [K93NetRequest getRequestWithURLString:urlString];
    req.headers = headers;
    req.acceptGzip = NO;
    req.progressBlock = progress;
    K93NetRequest *snap = k93_snapshot_request(req);
    NSString *destCopy = [destPath copy];
    K93NetDownloadCompletionBlock copiedCompletion = [completion copy];

    dispatch_async(self.netQueue, ^{
        @autoreleasepool {
            K93NetResponse *resp = [self executeRequestSync:snap
                                                   destPath:destCopy
                                       allowSchemeDowngrade:YES
                                                       task:task];
            BOOL ok = (!resp.error && resp.statusCode >= 200 && resp.statusCode < 300);
            NSError *err = resp.error;
            if (!ok && !err) {
                err = k93_netError(resp.statusCode,
                                   [NSString stringWithFormat:@"HTTP status %ld", (long)resp.statusCode]);
            }
            dispatch_async(dispatch_get_main_queue(), ^{
                if (copiedCompletion) copiedCompletion(ok, resp.statusCode, err);
            });
        }
    });
    return task;
}

- (void)updateCABundleFromURL:(nullable NSString *)urlString
                   completion:(K93CABundleUpdateCompletionBlock)completion {
    NSString *trimmed = [urlString stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSString *targetURL = (trimmed.length > 0) ? trimmed : [K93NetClient caBundleUpdateURL];

    K93URL parsed;
    if (k93_url_parse(targetURL.UTF8String, &parsed) != K93_HTTP_OK || !parsed.is_tls) {
        NSError *err = k93_netError(-1, @"CA bundle updates require an HTTPS URL");
        dispatch_async(dispatch_get_main_queue(), ^{
            if (completion) completion(NO, 0, err);
        });
        return;
    }

    K93NetRequest *req = [K93NetRequest getRequestWithURLString:targetURL];
    req.acceptGzip = YES;
    req.allowSelfSigned = NO; /* Never weaken CA update verification */

    K93NetTask *task = [[K93NetTask alloc] init];
    dispatch_async(self.netQueue, ^{
        @autoreleasepool {
            K93NetResponse *resp = [self executeRequestSync:req
                                                   destPath:nil
                                       allowSchemeDowngrade:NO
                                                       task:task];
            if (resp.error || resp.statusCode < 200 || resp.statusCode >= 300 || resp.body.length == 0) {
                NSError *err = resp.error ?: k93_netError(resp.statusCode,
                                                          [NSString stringWithFormat:@"CA download failed (HTTP %ld)",
                                                           (long)resp.statusCode]);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, 0, err);
                });
                return;
            }

            NSInteger count = 0;
            NSError *instErr = nil;
            BOOL ok = [K93NetClient installCABundlePEMData:resp.body
                                                  fileName:@"cacert.pem"
                                                 certCount:&count
                                                     error:&instErr];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (completion) completion(ok, count, instErr);
            });
        }
    });
}

#pragma mark - Streaming SSE with Configurable Main-Queue Coalescing

- (K93NetTask *)streamSSE:(K93NetRequest *)request
               coalesceHz:(double)coalesceHz
                  onEvent:(K93NetSSEEventBlock)onEvent
               onComplete:(nullable K93NetSSECompletionBlock)onComplete {
    K93NetTask *task = [[K93NetTask alloc] init];
    if (!request || !onEvent) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (onComplete) onComplete(k93_netError(-1, @"Invalid SSE request"));
        });
        return task;
    }

    K93NetRequest *snap = k93_snapshot_request(request);
    K93NetSSEEventBlock copiedOnEvent = [onEvent copy];
    K93NetSSECompletionBlock copiedOnComplete = [onComplete copy];

    dispatch_async(self.netQueue, ^{
        @autoreleasepool {
            if ([task isCancelled]) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnComplete) copiedOnComplete(nil);
                });
                return;
            }

            uint64_t caGen = 0u;
            NS_VALID_UNTIL_END_OF_SCOPE K93SharedCAHolder *caHolder = k93_acquire_ca_holder_with_gen(&caGen);
            uint64_t sseStartMs = k93_now_ms_net();
            K93URL parsed;
            if (k93_url_parse(snap.urlString.UTF8String, &parsed) != K93_HTTP_OK ||
                (strcmp(parsed.scheme, "http") != 0 && strcmp(parsed.scheme, "https") != 0)) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnComplete) copiedOnComplete(k93_netError(-1, @"Invalid SSE URL"));
                });
                return;
            }

            NSMutableDictionary<NSString *, NSString *> *reqHeaders =
                snap.headers ? [snap.headers mutableCopy] : [NSMutableDictionary dictionary];
            if (snap.username.length > 0 || snap.password.length > 0) {
                BOOL hasAuth = NO;
                for (NSString *k in reqHeaders) {
                    if ([k.lowercaseString isEqualToString:@"authorization"]) {
                        hasAuth = YES;
                        break;
                    }
                }
                if (!hasAuth) {
                    char basic[512];
                    int brc = k93_http_build_basic_auth(snap.username.UTF8String,
                                                        snap.password.UTF8String,
                                                        basic, sizeof(basic));
                    if (brc != K93_HTTP_OK) {
                        k93_net_secure_zero(basic, sizeof(basic));
                        dispatch_async(dispatch_get_main_queue(), ^{
                            if (copiedOnComplete) {
                                copiedOnComplete(k93_netError(brc, @"Failed encoding Basic Auth credentials"));
                            }
                        });
                        return;
                    }
                    reqHeaders[@"Authorization"] = [NSString stringWithUTF8String:basic];
                    k93_net_secure_zero(basic, sizeof(basic));
                }
            }

            k93_pin_ctx_t pinCtx;
            memset(&pinCtx, 0, sizeof(pinCtx));
            if (parsed.is_tls) {
                NSError *pinErr = nil;
                if (!k93_configure_pin(snap.pinnedSHA256Hex, &pinCtx, &pinErr)) {
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (copiedOnComplete) copiedOnComplete(pinErr);
                    });
                    return;
                }
            }

            char authTag[96];
            snprintf(authTag, sizeof(authTag), "ca%llu|%s",
                     (unsigned long long)caGen,
                     (parsed.is_tls && pinCtx.has_expected) ? pinCtx.expected_hex : "nopin");

            k93_net_stream_tcap_t tcap;
            memset(&tcap, 0, sizeof(tcap));

            K93TLSStreamConfig cfg;
            k93_tls_config_init(&cfg, parsed.is_tls);
            cfg.allow_self_signed = snap.allowSelfSigned ? true : false;
            cfg.timeout_ms = k93_clamp_timeout_ms(snap.timeoutSeconds, 60000u);
            cfg.shared_ca = caHolder.caContext;
            cfg.telemetry_cb = k93_net_stream_tcap_cb;
            cfg.telemetry_ctx = &tcap;
            if (parsed.is_tls) {
                if (pinCtx.has_expected) {
                    cfg.fingerprint_cb = k93_pin_verify_cb;
                    cfg.fingerprint_ctx = &pinCtx;
                } else if (self.sessionResumptionEnabled && self->_sessionCache) {
                    cfg.session_cache = self->_sessionCache;
                    cfg.session_cache_tag = authTag;
                }
            }

            K93TLSStream *stream = NULL;
            int crc = k93_stream_connect(parsed.host, parsed.port, &cfg, &stream);
            if (crc != K93_STREAM_OK || !stream) {
                NSString *msg = k93_stream_error_message(crc, &tcap);
                K93NetTelemetryEvent *tev = [[K93NetTelemetryEvent alloc] init];
                tev.kind = K93NetTelemetryKindSSE;
                tev.method = snap.method.length > 0 ? snap.method.uppercaseString : @"GET";
                tev.scheme = k93_string_from_cstr_lossy(parsed.scheme);
                tev.host = k93_string_from_cstr_lossy(parsed.host);
                tev.port = parsed.port;
                tev.path = k93_string_from_cstr_lossy(parsed.path);
                tev.usedTLS = parsed.is_tls ? YES : NO;
                tev.errorCode = crc;
                tev.errorDetail = msg;
                if (tcap.has_event) {
                    tev.osErrno = tcap.last_event.os_errno;
                    tev.mbedtlsError = tcap.last_event.mbedtls_err;
                    tev.dnsMs = tcap.last_event.dns_ms;
                    tev.tcpMs = tcap.last_event.tcp_ms;
                    tev.tlsMs = tcap.last_event.tls_ms;
                }
                tev.totalMs = k93_elapsed_ms_net(sseStartMs, k93_now_ms_net());
                [self k93_emitTelemetryEvent:tev];
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnComplete) copiedOnComplete(k93_netError(crc, msg));
                });
                return;
            }
            k93_stream_set_telemetry_cb(stream, NULL, NULL);
            {
                K93NetTelemetryEvent *tev = [[K93NetTelemetryEvent alloc] init];
                tev.kind = K93NetTelemetryKindSSE;
                tev.method = snap.method.length > 0 ? snap.method.uppercaseString : @"GET";
                tev.scheme = k93_string_from_cstr_lossy(parsed.scheme);
                tev.host = k93_string_from_cstr_lossy(parsed.host);
                tev.port = parsed.port;
                tev.path = k93_string_from_cstr_lossy(parsed.path);
                tev.usedTLS = parsed.is_tls ? YES : NO;
                tev.tlsVersion = k93_string_from_cstr_lossy(k93_stream_get_tls_version(stream));
                const char *cph = k93_stream_get_tls_cipher(stream);
                tev.tlsCipher = (cph && cph[0] != '\0') ? k93_string_from_cstr_lossy(cph) : nil;
                K93StreamMetrics sm;
                if (k93_stream_get_metrics(stream, &sm)) {
                    tev.dnsMs = sm.dns_ms;
                    tev.tcpMs = sm.tcp_ms;
                    tev.tlsMs = sm.tls_ms;
                    tev.tlsSessionResumed = sm.session_resumed ? YES : NO;
                }
                tev.totalMs = k93_elapsed_ms_net(sseStartMs, k93_now_ms_net());
                [self k93_emitTelemetryEvent:tev];
            }

            [task setTrackedFD:k93_stream_get_fd(stream)];

            NSString *hostHdr = k93_format_host_header(&parsed);
            NSString *target = parsed.query[0] != '\0'
                ? [NSString stringWithFormat:@"%s?%s", parsed.path, parsed.query]
                : [NSString stringWithUTF8String:parsed.path];
            NSString *method = snap.method.length > 0 ? snap.method.uppercaseString : @"GET";
            NSString *uaProp = self.userAgent;
            NSString *ua = uaProp.length > 0 ? uaProp : kK93DefaultUserAgent;

            NSMutableString *reqStr = [NSMutableString stringWithFormat:
                @"%@ %@ HTTP/1.1\r\nHost: %@\r\nUser-Agent: %@\r\nAccept: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n",
                k93_stripHeaderCTL(method),
                k93_stripHeaderCTL(target),
                k93_stripHeaderCTL(hostHdr),
                k93_stripHeaderCTL(ua)];

            for (NSString *k in reqHeaders) {
                NSString *ck = k93_stripHeaderCTL(k);
                NSString *kl = ck.lowercaseString;
                if (ck.length == 0 || k93_is_disallowed_http_header(kl)) continue;
                [reqStr appendFormat:@"%@: %@\r\n", ck, k93_stripHeaderCTL(reqHeaders[k])];
            }
            if (snap.body.length > 0) {
                [reqStr appendFormat:@"Content-Length: %lu\r\n", (unsigned long)snap.body.length];
            } else if ([method isEqualToString:@"POST"] ||
                       [method isEqualToString:@"PUT"] ||
                       [method isEqualToString:@"PATCH"]) {
                [reqStr appendString:@"Content-Length: 0\r\n"];
            }
            [reqStr appendString:@"\r\n"];

            NSData *hdrData = [reqStr dataUsingEncoding:NSUTF8StringEncoding];
            int wrc = k93_stream_write_all(stream, hdrData.bytes, hdrData.length);
            if (wrc == K93_STREAM_OK && snap.body.length > 0) {
                wrc = k93_stream_write_all(stream, snap.body.bytes, snap.body.length);
            }
            if (wrc != K93_STREAM_OK) {
                [task setTrackedFD:-1];
                k93_stream_close(stream);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnComplete) copiedOnComplete(k93_netError(wrc, @"Failed sending SSE request"));
                });
                return;
            }

            NS_VALID_UNTIL_END_OF_SCOPE K93SSECoalescer *coalescer =
                [[K93SSECoalescer alloc] initWithHz:coalesceHz onEvent:copiedOnEvent];
            NS_VALID_UNTIL_END_OF_SCOPE K93NetTask *retainedTask = task;
            __weak K93SSECoalescer *weakCoalescer = coalescer;
            [task setCancelBlock:^{
                [weakCoalescer cancel];
            }];

            k93_sse_bridge_ctx_t bridge = { coalescer, retainedTask };

            K93SSEParser sse;
            k93_sse_init(&sse, K93_SSE_DEFAULT_MAX_EVENT_BYTES, k93_sse_event_bridge_cb, &bridge);

            k93_sse_http_body_ctx_t bctx = { &sse, K93_SSE_OK };
            K93HTTPParser hp;
            k93_http_parser_init(&hp, false, NULL, &bctx);
            k93_http_parser_set_limits(&hp, 32u * 1024u, 256u * 1024u * 1024u);

            uint8_t rbuf[4096];
            NSError *finalErr = nil;
            int prc = K93_HTTP_INCOMPLETE;
            BOOL hdrChecked = NO;

            while (prc == K93_HTTP_INCOMPLETE && ![task isCancelled]) {
                @autoreleasepool {
                    ssize_t got = k93_stream_read(stream, rbuf, sizeof(rbuf));
                    if (got == 0) {
                        (void)k93_http_parser_finish_eof(&hp);
                        break;
                    }
                    if (got < 0) {
                        if (![task isCancelled]) {
                            finalErr = k93_netError((NSInteger)got, @"SSE stream read error");
                        }
                        break;
                    }
                    size_t off = 0u;
                    while (off < (size_t)got && prc == K93_HTTP_INCOMPLETE && ![task isCancelled]) {
                        if (!hdrChecked) {
                            size_t cons = 0u;
                            prc = k93_http_parser_feed(&hp, rbuf + off, 1u, &cons);
                            off += (cons > 0u ? cons : 1u);
                            if (hp.msg.headers_complete) {
                                hdrChecked = YES;
                                if (hp.msg.status_code < 200 || hp.msg.status_code >= 300) {
                                    finalErr = k93_netError(hp.msg.status_code,
                                                            [NSString stringWithFormat:@"SSE HTTP status %d",
                                                             hp.msg.status_code]);
                                    prc = K93_HTTP_ERR_ABORTED;
                                    break;
                                }
                                hp.on_body = k93_sse_http_body_cb;
                            }
                        } else {
                            size_t cons = 0u;
                            prc = k93_http_parser_feed(&hp, rbuf + off, (size_t)got - off, &cons);
                            off += cons;
                            if (cons == 0u) break;
                        }
                    }
                    if (prc < 0 && !finalErr && ![task isCancelled]) {
                        finalErr = k93_netError(prc, @"SSE stream parse error");
                        break;
                    }
                }
            }

            if (![task isCancelled]) {
                (void)k93_sse_finish(&sse);
                [coalescer flushAll];
            } else {
                [coalescer cancel];
            }

            [task setCancelBlock:nil];
            k93_sse_free(&sse);
            k93_http_parser_free(&hp);
            [task setTrackedFD:-1];
            k93_stream_close(stream);

            dispatch_async(dispatch_get_main_queue(), ^{
                if (copiedOnComplete) copiedOnComplete(finalErr);
            });
        }
    });
    return task;
}

#pragma mark - Async WebSocket & MQTT Helpers

- (K93NetTask *)openWebSocketURLString:(NSString *)urlString
                               headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                       allowSelfSigned:(BOOL)allowSelfSigned
                             onMessage:(void (^)(uint8_t opcode, NSData *payload))onMessage
                               onClose:(nullable void (^)(uint16_t closeCode, NSError * _Nullable error))onClose
                               onReady:(nullable void (^)(K93WebSocketSession * _Nullable session, NSError * _Nullable error))onReady {
    K93NetTask *task = [[K93NetTask alloc] init];
    NSString *urlCopy = [urlString copy] ?: @"";
    NSDictionary<NSString *, NSString *> *hdrCopy = headers ? [headers copy] : nil;
    void (^copiedOnMsg)(uint8_t, NSData *) = [onMessage copy];
    void (^copiedOnClose)(uint16_t, NSError * _Nullable) = [onClose copy];
    void (^copiedOnReady)(K93WebSocketSession * _Nullable, NSError * _Nullable) = [onReady copy];

    dispatch_async(self.netQueue, ^{
        @autoreleasepool {
            if ([task isCancelled]) {
                NSError *err = k93_netError(-999, @"WebSocket cancelled");
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnReady) copiedOnReady(nil, err);
                    if (copiedOnClose) copiedOnClose(1000u, nil);
                });
                return;
            }

            uint64_t caGen = 0u;
            NS_VALID_UNTIL_END_OF_SCOPE K93SharedCAHolder *caHolder = k93_acquire_ca_holder_with_gen(&caGen);
            uint64_t wsStartMs = k93_now_ms_net();
            char wsAuthTag[48];
            snprintf(wsAuthTag, sizeof(wsAuthTag), "ca%llu|ws", (unsigned long long)caGen);
            k93_net_stream_tcap_t wsTcap;
            memset(&wsTcap, 0, sizeof(wsTcap));

            K93TLSStreamConfig cfg;
            k93_tls_config_init(&cfg, false);
            cfg.allow_self_signed = allowSelfSigned ? true : false;
            cfg.shared_ca = caHolder.caContext;
            cfg.telemetry_cb = k93_net_stream_tcap_cb;
            cfg.telemetry_ctx = &wsTcap;
            if (self.sessionResumptionEnabled && self->_sessionCache) {
                cfg.session_cache = self->_sessionCache;
                cfg.session_cache_tag = wsAuthTag;
            }

            NSMutableString *extra = [NSMutableString string];
            for (NSString *k in hdrCopy) {
                NSString *ck = k93_stripHeaderCTL(k);
                NSString *kl = ck.lowercaseString;
                if (ck.length == 0 || k93_is_disallowed_ws_header(kl)) continue;
                [extra appendFormat:@"%@: %@\r\n", ck, k93_stripHeaderCTL(hdrCopy[k])];
            }

            K93WebSocket *ws = (K93WebSocket *)calloc(1u, sizeof(K93WebSocket));
            if (!ws) {
                NSError *err = k93_netError(K93_WS_ERR_OOM, @"WebSocket OOM");
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnReady) copiedOnReady(nil, err);
                    if (copiedOnClose) copiedOnClose(1011u, err);
                });
                return;
            }

            int rc = k93_ws_connect(ws, urlCopy.UTF8String, &cfg,
                                    extra.length > 0 ? extra.UTF8String : NULL,
                                    K93_WS_DEFAULT_MAX_PAYLOAD);
            {
                K93URL wsURL;
                BOOL hasURL = (k93_url_parse(urlCopy.UTF8String, &wsURL) == K93_HTTP_OK);
                K93NetTelemetryEvent *tev = [[K93NetTelemetryEvent alloc] init];
                tev.kind = K93NetTelemetryKindWebSocket;
                tev.method = @"GET";
                tev.scheme = hasURL ? k93_string_from_cstr_lossy(wsURL.scheme) : @"ws";
                tev.host = hasURL ? k93_string_from_cstr_lossy(wsURL.host) : @"";
                tev.port = hasURL ? wsURL.port : 0u;
                tev.path = hasURL ? k93_string_from_cstr_lossy(wsURL.path) : @"/";
                tev.usedTLS = hasURL ? (wsURL.is_tls ? YES : NO) : NO;
                tev.totalMs = k93_elapsed_ms_net(wsStartMs, k93_now_ms_net());
                if (wsTcap.has_event) {
                    tev.dnsMs = wsTcap.last_event.dns_ms;
                    tev.tcpMs = wsTcap.last_event.tcp_ms;
                    tev.tlsMs = wsTcap.last_event.tls_ms;
                    tev.osErrno = wsTcap.last_event.os_errno;
                    tev.mbedtlsError = wsTcap.last_event.mbedtls_err;
                    tev.tlsSessionResumed = wsTcap.last_event.session_resumed ? YES : NO;
                    tev.tlsVersion = k93_string_from_cstr_lossy(wsTcap.last_event.tls_version);
                    if (wsTcap.last_event.tls_cipher[0] != '\0') {
                        tev.tlsCipher = k93_string_from_cstr_lossy(wsTcap.last_event.tls_cipher);
                    }
                }
                if (rc != K93_WS_OK) {
                    tev.errorCode = rc;
                    tev.errorDetail = (wsTcap.has_event && wsTcap.last_event.error_detail[0] != '\0')
                        ? k93_string_from_cstr_lossy(wsTcap.last_event.error_detail)
                        : @"WebSocket handshake failed";
                }
                [self k93_emitTelemetryEvent:tev];
            }
            if (rc != K93_WS_OK) {
                free(ws);
                NSError *err = k93_netError(rc, @"WebSocket handshake failed");
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnReady) copiedOnReady(nil, err);
                    if (copiedOnClose) copiedOnClose(1006u, err);
                });
                return;
            }
            k93_stream_set_telemetry_cb(ws->stream, NULL, NULL);

            K93WebSocketSession *session = [[K93WebSocketSession alloc] initWithCAHolder:caHolder];
            int sockFD = k93_stream_get_fd(ws->stream);
            [task setTrackedFD:sockFD];
            __weak K93WebSocketSession *weakSession = session;
            [task setCancelBlock:^{
                [weakSession signalWakeup];
            }];

            if (copiedOnReady) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    copiedOnReady(session, nil);
                });
            }

            uint16_t closeCode = 1000u;
            NSError *closeErr = nil;
            BOOL clientRequestedClose = NO;

            while (![task isCancelled] && !clientRequestedClose) {
                @autoreleasepool {
                    NSArray<K93WSOutboundCmd *> *cmds = [session drainOutboundCommands];
                    for (K93WSOutboundCmd *cmd in cmds) {
                        int wrc = K93_WS_OK;
                        if (cmd.kind == K93WSOutboundText) {
                            const char *u8 = cmd.text.UTF8String ?: "";
                            wrc = k93_ws_send_text(ws, u8, strlen(u8));
                        } else if (cmd.kind == K93WSOutboundBinary) {
                            wrc = k93_ws_send_binary(ws, cmd.data.bytes, cmd.data.length);
                        } else if (cmd.kind == K93WSOutboundPing) {
                            wrc = k93_ws_send_ping(ws, cmd.data.bytes, cmd.data.length);
                        } else if (cmd.kind == K93WSOutboundClose) {
                            closeCode = cmd.closeCode ? cmd.closeCode : 1000u;
                            (void)k93_ws_send_close(ws, closeCode, cmd.text.UTF8String);
                            clientRequestedClose = YES;
                            break;
                        }
                        if (wrc != K93_WS_OK) {
                            closeErr = k93_netError(wrc, @"WebSocket send error");
                            closeCode = 1006u;
                            clientRequestedClose = YES;
                            break;
                        }
                    }
                    if (clientRequestedClose || [task isCancelled]) break;

                    BOOL readyToRead = (ws->rx_len > 0u) || k93_stream_has_pending(ws->stream);
                    if (!readyToRead) {
                        struct pollfd pfds[2];
                        nfds_t nfds = 0u;
                        pfds[nfds].fd = sockFD;
                        pfds[nfds].events = POLLIN;
                        pfds[nfds].revents = 0;
                        nfds++;

                        int wakeFD = [session wakeupReadFD];
                        if (wakeFD >= 0) {
                            pfds[nfds].fd = wakeFD;
                            pfds[nfds].events = POLLIN;
                            pfds[nfds].revents = 0;
                            nfds++;
                        }

                        int pr = poll(pfds, nfds, 250);
                        if (pr < 0) {
                            if (errno == EINTR) continue;
                            closeErr = k93_netError(K93_WS_ERR_IO, @"WebSocket poll error");
                            closeCode = 1006u;
                            break;
                        }
                        if (pr == 0) continue;
                        if (nfds > 1u && (pfds[1].revents & POLLIN)) {
                            k93_wakeup_drain(wakeFD);
                        }
                        if (!(pfds[0].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
                            continue;
                        }
                    }

                    K93WSMessage msg;
                    int rrc = k93_ws_recv_message(ws, &msg);
                    if (rrc != K93_WS_OK) {
                        if (![task isCancelled] && rrc != K93_WS_ERR_CLOSED) {
                            closeErr = k93_netError(rrc, @"WebSocket receive error");
                            closeCode = 1006u;
                        }
                        break;
                    }
                    if (msg.opcode == K93_WS_OP_CLOSE) {
                        closeCode = msg.close_code ? msg.close_code : 1000u;
                        k93_ws_message_free(&msg);
                        break;
                    }
                    NSData *payload = msg.len > 0u ? [NSData dataWithBytes:msg.data length:msg.len] : [NSData data];
                    uint8_t op = msg.opcode;
                    k93_ws_message_free(&msg);
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (copiedOnMsg) copiedOnMsg(op, payload);
                    });
                }
            }

            [session markClosed];
            [task setCancelBlock:nil];
            [task setTrackedFD:-1];
            k93_ws_close(ws);
            free(ws);

            dispatch_async(dispatch_get_main_queue(), ^{
                if (copiedOnClose) copiedOnClose(closeCode, closeErr);
            });
        }
    });
    return task;
}

typedef struct {
    __unsafe_unretained void (^onMessage)(NSString *topic, NSData *payload, uint8_t qos, BOOL retain);
} k93_mqtt_objc_ctx_t;

static void k93_mqtt_objc_msg_cb(const char *topic,
                                 const uint8_t *payload,
                                 size_t payload_len,
                                 uint8_t qos,
                                 bool retain,
                                 void *user_ctx) {
    k93_mqtt_objc_ctx_t *ctx = (k93_mqtt_objc_ctx_t *)user_ctx;
    if (!ctx || !ctx->onMessage) return;
    NSString *t = [NSString stringWithUTF8String:topic ?: ""] ?: @"";
    NSData *d = payload_len > 0u ? [NSData dataWithBytes:payload length:payload_len] : [NSData data];
    void (^cb)(NSString *, NSData *, uint8_t, BOOL) = ctx->onMessage;
    dispatch_async(dispatch_get_main_queue(), ^{
        cb(t, d, qos, retain ? YES : NO);
    });
}

- (K93NetTask *)connectMQTTHost:(NSString *)host
                           port:(uint16_t)port
                         useTLS:(BOOL)useTLS
                allowSelfSigned:(BOOL)allowSelfSigned
                       clientID:(NSString *)clientID
                       username:(nullable NSString *)username
                       password:(nullable NSString *)password
                   keepaliveSec:(uint16_t)keepaliveSec
                      onMessage:(void (^)(NSString *topic, NSData *payload, uint8_t qos, BOOL retain))onMessage
                   onDisconnect:(nullable void (^)(NSError * _Nullable error))onDisconnect
                     onComplete:(nullable void (^)(K93MQTTSession * _Nullable session, NSError * _Nullable error))onComplete {
    K93NetTask *task = [[K93NetTask alloc] init];
    NSString *hostCopy = [host copy] ?: @"";
    NSString *cidCopy = [clientID copy] ?: @"";
    NSString *userCopy = username ? [username copy] : nil;
    NSString *passCopy = password ? [password copy] : nil;
    void (^copiedOnMsg)(NSString *, NSData *, uint8_t, BOOL) = [onMessage copy];
    void (^copiedOnDisc)(NSError * _Nullable) = [onDisconnect copy];
    void (^copiedOnComp)(K93MQTTSession * _Nullable, NSError * _Nullable) = [onComplete copy];

    dispatch_async(self.netQueue, ^{
        @autoreleasepool {
            if ([task isCancelled]) {
                NSError *err = k93_netError(-999, @"MQTT cancelled");
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnComp) copiedOnComp(nil, err);
                    if (copiedOnDisc) copiedOnDisc(nil);
                });
                return;
            }

            uint64_t caGen = 0u;
            NS_VALID_UNTIL_END_OF_SCOPE K93SharedCAHolder *caHolder = k93_acquire_ca_holder_with_gen(&caGen);
            uint64_t mqttStartMs = k93_now_ms_net();
            NS_VALID_UNTIL_END_OF_SCOPE void (^retainedOnMsg)(NSString *, NSData *, uint8_t, BOOL) = copiedOnMsg;

            K93MQTTClient *client = (K93MQTTClient *)calloc(1u, sizeof(K93MQTTClient));
            k93_mqtt_objc_ctx_t *mctx = (k93_mqtt_objc_ctx_t *)calloc(1u, sizeof(k93_mqtt_objc_ctx_t));
            if (!client || !mctx) {
                free(client);
                free(mctx);
                NSError *err = k93_netError(K93_MQTT_ERR_OOM, @"MQTT OOM");
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnComp) copiedOnComp(nil, err);
                    if (copiedOnDisc) copiedOnDisc(err);
                });
                return;
            }
            mctx->onMessage = retainedOnMsg;
            k93_mqtt_init(client, k93_mqtt_objc_msg_cb, mctx);

            char mqttAuthTag[48];
            snprintf(mqttAuthTag, sizeof(mqttAuthTag), "ca%llu|mqtt", (unsigned long long)caGen);
            k93_net_stream_tcap_t mqttTcap;
            memset(&mqttTcap, 0, sizeof(mqttTcap));

            K93TLSStreamConfig cfg;
            k93_tls_config_init(&cfg, useTLS ? true : false);
            cfg.allow_self_signed = allowSelfSigned ? true : false;
            cfg.shared_ca = caHolder.caContext;
            cfg.telemetry_cb = k93_net_stream_tcap_cb;
            cfg.telemetry_ctx = &mqttTcap;
            if (useTLS && self.sessionResumptionEnabled && self->_sessionCache) {
                cfg.session_cache = self->_sessionCache;
                cfg.session_cache_tag = mqttAuthTag;
            }

            uint16_t effKeepalive = keepaliveSec > 0 ? keepaliveSec : 60u;
            K93MQTTConnectOptions opts;
            memset(&opts, 0, sizeof(opts));
            opts.client_id = cidCopy.length > 0 ? cidCopy.UTF8String : "k93kit";
            opts.username = userCopy.length > 0 ? userCopy.UTF8String : NULL;
            opts.password = passCopy.length > 0 ? passCopy.UTF8String : NULL;
            opts.keepalive_sec = effKeepalive;
            opts.clean_session = true;

            int rc = k93_mqtt_connect(client, hostCopy.UTF8String, port, &cfg, &opts);
            {
                K93NetTelemetryEvent *tev = [[K93NetTelemetryEvent alloc] init];
                tev.kind = K93NetTelemetryKindMQTT;
                tev.method = @"CONNECT";
                tev.scheme = useTLS ? @"mqtts" : @"mqtt";
                tev.host = hostCopy;
                tev.port = port;
                tev.path = @"/";
                tev.usedTLS = useTLS;
                tev.totalMs = k93_elapsed_ms_net(mqttStartMs, k93_now_ms_net());
                if (mqttTcap.has_event) {
                    tev.dnsMs = mqttTcap.last_event.dns_ms;
                    tev.tcpMs = mqttTcap.last_event.tcp_ms;
                    tev.tlsMs = mqttTcap.last_event.tls_ms;
                    tev.osErrno = mqttTcap.last_event.os_errno;
                    tev.mbedtlsError = mqttTcap.last_event.mbedtls_err;
                    tev.tlsSessionResumed = mqttTcap.last_event.session_resumed ? YES : NO;
                    tev.tlsVersion = k93_string_from_cstr_lossy(mqttTcap.last_event.tls_version);
                    if (mqttTcap.last_event.tls_cipher[0] != '\0') {
                        tev.tlsCipher = k93_string_from_cstr_lossy(mqttTcap.last_event.tls_cipher);
                    }
                }
                if (rc != K93_MQTT_OK) {
                    tev.errorCode = rc;
                    tev.errorDetail = (mqttTcap.has_event && mqttTcap.last_event.error_detail[0] != '\0')
                        ? k93_string_from_cstr_lossy(mqttTcap.last_event.error_detail)
                        : @"MQTT connection failed";
                }
                [self k93_emitTelemetryEvent:tev];
            }
            if (rc != K93_MQTT_OK) {
                k93_mqtt_free(client);
                free(client);
                free(mctx);
                NSError *err = k93_netError(rc, @"MQTT connection failed");
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (copiedOnComp) copiedOnComp(nil, err);
                    if (copiedOnDisc) copiedOnDisc(err);
                });
                return;
            }
            k93_stream_set_telemetry_cb(client->stream, NULL, NULL);

            K93MQTTSession *session = [[K93MQTTSession alloc] initWithCAHolder:caHolder];
            int sockFD = k93_stream_get_fd(client->stream);
            [task setTrackedFD:sockFD];
            __weak K93MQTTSession *weakSession = session;
            [task setCancelBlock:^{
                [weakSession signalWakeup];
            }];

            if (copiedOnComp) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    copiedOnComp(session, nil);
                });
            }

            NSError *discErr = nil;
            BOOL clientRequestedDisconnect = NO;
            uint64_t lastActivityMs = k93_now_ms_net();
            uint64_t pingIntervalMs = ((uint64_t)effKeepalive * 1000u) / 2u;
            if (pingIntervalMs < 1000u) pingIntervalMs = 1000u;

            while (![task isCancelled] && client->connected && !clientRequestedDisconnect) {
                @autoreleasepool {
                    NSArray<K93MQTTOutboundCmd *> *cmds = [session drainOutboundCommands];
                    for (K93MQTTOutboundCmd *cmd in cmds) {
                        int orc = K93_MQTT_OK;
                        if (cmd.kind == K93MQTTOutboundPublish) {
                            orc = k93_mqtt_publish(client,
                                                   cmd.topic.UTF8String,
                                                   (const uint8_t *)cmd.payload.bytes,
                                                   cmd.payload.length,
                                                   cmd.qos,
                                                   cmd.retainFlag ? true : false);
                        } else if (cmd.kind == K93MQTTOutboundSubscribe) {
                            orc = k93_mqtt_subscribe(client, cmd.topic.UTF8String, cmd.qos, NULL);
                        } else if (cmd.kind == K93MQTTOutboundUnsubscribe) {
                            orc = k93_mqtt_unsubscribe(client, cmd.topic.UTF8String);
                        } else if (cmd.kind == K93MQTTOutboundPing) {
                            orc = k93_mqtt_ping(client);
                        } else if (cmd.kind == K93MQTTOutboundDisconnect) {
                            clientRequestedDisconnect = YES;
                            break;
                        }
                        if (orc != K93_MQTT_OK) {
                            discErr = k93_netError(orc, @"MQTT operation error");
                            clientRequestedDisconnect = YES;
                            break;
                        }
                        lastActivityMs = k93_now_ms_net();
                    }
                    if (clientRequestedDisconnect || [task isCancelled] || !client->connected) break;

                    uint64_t nowMs = k93_now_ms_net();
                    if (nowMs >= lastActivityMs + pingIntervalMs) {
                        int prc = k93_mqtt_ping(client);
                        if (prc != K93_MQTT_OK) {
                            discErr = k93_netError(prc, @"MQTT keepalive ping failed");
                            break;
                        }
                        lastActivityMs = k93_now_ms_net();
                    }

                    BOOL readyToRead = k93_stream_has_pending(client->stream);
                    if (!readyToRead) {
                        struct pollfd pfds[2];
                        nfds_t nfds = 0u;
                        pfds[nfds].fd = sockFD;
                        pfds[nfds].events = POLLIN;
                        pfds[nfds].revents = 0;
                        nfds++;

                        int wakeFD = [session wakeupReadFD];
                        if (wakeFD >= 0) {
                            pfds[nfds].fd = wakeFD;
                            pfds[nfds].events = POLLIN;
                            pfds[nfds].revents = 0;
                            nfds++;
                        }

                        int pr = poll(pfds, nfds, 250);
                        if (pr < 0) {
                            if (errno == EINTR) continue;
                            discErr = k93_netError(K93_MQTT_ERR_IO, @"MQTT poll error");
                            break;
                        }
                        if (pr == 0) continue;
                        if (nfds > 1u && (pfds[1].revents & POLLIN)) {
                            k93_wakeup_drain(wakeFD);
                        }
                        if (!(pfds[0].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
                            continue;
                        }
                    }

                    int prc = k93_mqtt_poll_once(client, 200u);
                    if (prc == K93_MQTT_ERR_TIMEOUT) continue;
                    if (prc != K93_MQTT_OK) {
                        if (![task isCancelled] && prc != K93_MQTT_ERR_DISCONNECTED) {
                            discErr = k93_netError(prc, @"MQTT stream disconnected");
                        }
                        break;
                    }
                    lastActivityMs = k93_now_ms_net();
                }
            }

            [session markDisconnected];
            [task setCancelBlock:nil];
            [task setTrackedFD:-1];
            k93_mqtt_disconnect(client);
            free(client);
            free(mctx);

            dispatch_async(dispatch_get_main_queue(), ^{
                if (copiedOnDisc) copiedOnDisc(discErr);
            });
        }
    });
    return task;
}

@end
