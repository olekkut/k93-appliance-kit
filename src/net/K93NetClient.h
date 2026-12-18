#import <Foundation/Foundation.h>

#include "net/K93CABundle.h"
#include "net/K93TLSStream.h"
#include "net/K93WebSocket.h"
#include "net/K93MQTTClient.h"

NS_ASSUME_NONNULL_BEGIN

@class K93TelemetryRecorder;

FOUNDATION_EXPORT NSString * const K93NetErrorDomain;
FOUNDATION_EXPORT NSString * const K93NetCABundleDidChangeNotification;
FOUNDATION_EXPORT NSString * const K93NetCustomCABundleURLKey;

typedef NS_ENUM(NSInteger, K93CABundleSource) {
    K93CABundleSourceBundled          = 0,
    K93CABundleSourceBundledPlusExtra = 1,
    K93CABundleSourceUserUpdated      = 2
};

@interface K93CABundleMetadata : NSObject
@property (nonatomic, assign) K93CABundleSource source;
@property (nonatomic, copy) NSString *sourceDisplayName;
@property (nonatomic, assign) NSInteger certCount;
@property (nonatomic, assign) NSInteger skippedCount;
@property (nonatomic, assign) NSInteger bundledCertCount;
@property (nonatomic, assign) NSInteger extraCertCount;
@property (nonatomic, assign) NSUInteger totalPEMBytes;
@property (nonatomic, copy) NSArray<NSString *> *extraCertFiles;
@property (nonatomic, strong, nullable) NSDate *lastUpdatedDate;
@property (nonatomic, copy) NSString *certsDirectoryPath;
@property (nonatomic, copy) NSString *userBundlePath;
@property (nonatomic, assign) BOOL hasUserBundle;
@property (nonatomic, copy) NSString *tlsBackendDescription;
- (NSDictionary<NSString *, id> *)toJSONDictionary;
@end

typedef void (^K93NetProgressBlock)(int64_t bytesReceived, int64_t expectedBytes);

@interface K93NetRequest : NSObject
@property (nonatomic, copy) NSString *method;
@property (nonatomic, copy) NSString *urlString;
@property (nonatomic, copy, nullable) NSDictionary<NSString *, NSString *> *headers;
@property (nonatomic, strong, nullable) NSData *body;
@property (nonatomic, copy, nullable) NSString *username;
@property (nonatomic, copy, nullable) NSString *password;
@property (nonatomic, assign) NSTimeInterval timeoutSeconds;
@property (nonatomic, assign) BOOL followRedirects;
@property (nonatomic, assign) NSInteger maxRedirects;
@property (nonatomic, assign) BOOL acceptGzip;
@property (nonatomic, assign) BOOL allowSelfSigned; /* Default NO (fail-closed) */
@property (nonatomic, copy, nullable) NSString *pinnedSHA256Hex;
@property (nonatomic, copy, nullable) K93NetProgressBlock progressBlock;
@property (nonatomic, assign) BOOL disableKeepAlive; /* Default NO (uses Keep-Alive pool when client enabled) */

+ (instancetype)requestWithMethod:(NSString *)method urlString:(NSString *)urlString;
+ (instancetype)getRequestWithURLString:(NSString *)urlString;
+ (instancetype)postRequestWithURLString:(NSString *)urlString
                                 headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                                    body:(nullable NSData *)body;
@end

@interface K93NetResponse : NSObject
@property (nonatomic, assign) NSInteger statusCode;
@property (nonatomic, copy) NSDictionary<NSString *, NSString *> *headers;
@property (nonatomic, strong, nullable) NSData *body;
@property (nonatomic, strong, nullable) NSError *error;
@property (nonatomic, copy, nullable) NSString *finalURLString;
@property (nonatomic, copy, nullable) NSString *tlsVersion;
@property (nonatomic, copy, nullable) NSString *peerCertSHA256Hex;
/* --- v2.0.0 connection pool, TLS resumption & stage timing metadata --- */
@property (nonatomic, copy, nullable) NSString *tlsCipher;
@property (nonatomic, assign) BOOL reusedConnection;
@property (nonatomic, assign) BOOL tlsSessionResumed;
@property (nonatomic, assign) uint32_t dnsMs;
@property (nonatomic, assign) uint32_t tcpMs;
@property (nonatomic, assign) uint32_t tlsMs;
@property (nonatomic, assign) uint32_t ttfbMs;
@property (nonatomic, assign) uint32_t totalMs;
@end

typedef NS_ENUM(NSInteger, K93NetTelemetryKind) {
    K93NetTelemetryKindHTTP      = 0,
    K93NetTelemetryKindDownload  = 1,
    K93NetTelemetryKindSSE       = 2,
    K93NetTelemetryKindWebSocket = 3,
    K93NetTelemetryKindMQTT      = 4
};

/* Sanitized stage timing & error telemetry record (excludes query strings, auth headers, passwords). */
@interface K93NetTelemetryEvent : NSObject
@property (nonatomic, assign) K93NetTelemetryKind kind;
@property (nonatomic, copy) NSString *method;
@property (nonatomic, copy) NSString *scheme;
@property (nonatomic, copy) NSString *host;
@property (nonatomic, assign) uint16_t port;
@property (nonatomic, copy) NSString *path;
@property (nonatomic, assign) NSInteger statusCode;
@property (nonatomic, assign) NSInteger errorCode;
@property (nonatomic, assign) int osErrno;
@property (nonatomic, assign) int mbedtlsError;
@property (nonatomic, copy, nullable) NSString *errorDetail;
@property (nonatomic, assign) uint32_t dnsMs;
@property (nonatomic, assign) uint32_t tcpMs;
@property (nonatomic, assign) uint32_t tlsMs;
@property (nonatomic, assign) uint32_t ttfbMs;
@property (nonatomic, assign) uint32_t totalMs;
@property (nonatomic, assign) BOOL usedTLS;
@property (nonatomic, assign) BOOL reusedConnection;
@property (nonatomic, assign) BOOL tlsSessionResumed;
@property (nonatomic, copy, nullable) NSString *tlsVersion;
@property (nonatomic, copy, nullable) NSString *tlsCipher;
@property (nonatomic, assign) int64_t bytesReceived;
- (NSDictionary<NSString *, id> *)toJSONDictionary;
@end

@interface K93NetPoolStatistics : NSObject
@property (nonatomic, assign) NSUInteger idleConnections;
@property (nonatomic, assign) NSUInteger maxIdleConnections;
@property (nonatomic, assign) NSTimeInterval idleTTLSeconds;
@property (nonatomic, assign) uint64_t poolHits;
@property (nonatomic, assign) uint64_t poolMisses;
@property (nonatomic, assign) uint64_t poolReleases;
@property (nonatomic, assign) uint64_t poolEvictions;
@property (nonatomic, assign) uint64_t poolExpirations;
@property (nonatomic, assign) uint64_t poolStaleEvictions;
@property (nonatomic, assign) NSUInteger cachedTLSSessions;
@property (nonatomic, assign) uint64_t tlsSessionHits;
@property (nonatomic, assign) uint64_t tlsSessionMisses;
@property (nonatomic, assign) uint64_t tlsSessionStores;
- (NSDictionary<NSString *, id> *)toJSONDictionary;
@end

@interface K93NetSSEEvent : NSObject
@property (nonatomic, copy) NSString *event;
@property (nonatomic, copy) NSString *data;
@property (nonatomic, copy, nullable) NSString *eventID;
@property (nonatomic, assign) int64_t retryMs;
@end

@interface K93NetTask : NSObject
@property (nonatomic, assign, readonly, getter=isCancelled) BOOL cancelled;
- (void)cancel;
@end

/*
 * Thread-safe, ARC-managed WebSocket session wrapper.
 * All socket / Mbed TLS reads and writes are serialized on the session's I/O loop
 * via an internal wakeup pipe + outbound queue; safe to call send/close from any thread.
 */
@interface K93WebSocketSession : NSObject
@property (nonatomic, assign, readonly, getter=isOpen) BOOL open;
- (BOOL)sendText:(NSString *)text;
- (BOOL)sendBinary:(NSData *)data;
- (BOOL)sendPing:(nullable NSData *)payload;
- (void)closeWithCode:(uint16_t)code reason:(nullable NSString *)reason;
@end

/*
 * Thread-safe, ARC-managed MQTT 3.1.1 session wrapper.
 * All socket / Mbed TLS I/O is serialized on the session's I/O loop; safe to call
 * publish/subscribe/unsubscribe/ping/disconnect from any thread.
 */
@interface K93MQTTSession : NSObject
@property (nonatomic, assign, readonly, getter=isConnected) BOOL connected;
- (BOOL)publishTopic:(NSString *)topic
             payload:(nullable NSData *)payload
                 qos:(uint8_t)qos
              retain:(BOOL)retain;
- (BOOL)subscribeTopic:(NSString *)topicFilter qos:(uint8_t)qos;
- (BOOL)unsubscribeTopic:(NSString *)topicFilter;
- (BOOL)ping;
- (void)disconnect;
@end

typedef void (^K93NetCompletionBlock)(K93NetResponse *response);
typedef void (^K93NetDownloadCompletionBlock)(BOOL success, NSInteger statusCode, NSError * _Nullable error);
typedef void (^K93NetSSEEventBlock)(K93NetSSEEvent *event);
typedef void (^K93NetSSECompletionBlock)(NSError * _Nullable error);
typedef void (^K93CABundleUpdateCompletionBlock)(BOOL success, NSInteger certCount, NSError * _Nullable error);
typedef void (^K93NetTelemetryHandlerBlock)(K93NetTelemetryEvent *event);

@interface K93NetClient : NSObject

@property (atomic, copy) NSString *userAgent;

/* --- v2.0.0 HTTP/1.1 Keep-Alive Pool, TLS Resumption & Stage Telemetry --- */
@property (atomic, assign) BOOL keepAliveEnabled;                 /* Default YES */
@property (atomic, assign) NSUInteger maxIdleConnections;         /* Default 6 (0 disables pool) */
@property (atomic, assign) NSTimeInterval idleConnectionTTLSeconds;/* Default 30.0s */
@property (atomic, assign) BOOL sessionResumptionEnabled;         /* Default YES */
@property (atomic, copy, nullable) K93NetTelemetryHandlerBlock telemetryHandler;
@property (atomic, weak, nullable) K93TelemetryRecorder *telemetryRecorder;

+ (instancetype)sharedClient;

+ (NSString *)defaultUserAgent;
+ (NSString *)defaultCABundleURLString;
+ (NSString *)caBundleUpdateURL;
+ (void)setCABundleUpdateURL:(nullable NSString *)urlString;

/* TLS backend & verification diagnostics. */
+ (BOOL)hasEmbeddedTLS;
+ (NSString *)tlsBackendDescription;
+ (NSInteger)loadedRootCACount;
+ (BOOL)verifyEmbeddedTLSContext:(NSString * _Nullable * _Nullable)outDetails;

/* Updatable TLS Root CA Bundle management ("Immortal App"). */
+ (NSString *)certsDirectoryPath;
+ (void)setCertsDirectoryPath:(nullable NSString *)path;
+ (K93CABundleMetadata *)currentCABundleMetadata;
+ (BOOL)reloadTrustedCABundle;
- (BOOL)reloadTrustedCABundle;

/* Validates PEM via k93_ca_validate_pem BEFORE atomic write via k93_atomic_write_file and hot-reloads. */
+ (BOOL)installCABundlePEMData:(NSData *)pemData
                      fileName:(nullable NSString *)fileName
                     certCount:(nullable NSInteger *)outCertCount
                         error:(NSError * _Nullable * _Nullable)error;

/* Removes user override cacert.pem (and optionally extra .pem files) and hot-reloads bundled Mozilla CAs. */
+ (BOOL)resetCABundleToBundledError:(NSError * _Nullable * _Nullable)error;
+ (BOOL)resetCABundleToBundledIncludingExtras:(BOOL)removeExtras
                                        error:(NSError * _Nullable * _Nullable)error;
- (BOOL)resetCABundleToBundledError:(NSError * _Nullable * _Nullable)error;

/* Downloads PEM bundle over verified TLS, validates BEFORE atomic swap, and hot-reloads CA chain. */
- (void)updateCABundleFromURL:(nullable NSString *)urlString
                   completion:(K93CABundleUpdateCompletionBlock)completion;

/* Connection pool & TLS session cache management (also drained automatically on memory warnings & CA reload). */
- (NSUInteger)drainConnectionPool;
- (NSUInteger)pruneExpiredConnections;
- (void)clearTLSSessionCache;
- (K93NetPoolStatistics *)poolStatistics;
- (void)attachTelemetryRecorder:(nullable K93TelemetryRecorder *)recorder;

/* Async HTTP/HTTPS request (GET/POST/PUT/DELETE, Keep-Alive pool, TLS resumption, redirect cap, gzip, progress). */
- (K93NetTask *)request:(K93NetRequest *)request
             completion:(K93NetCompletionBlock)completion;

- (K93NetTask *)requestWithMethod:(NSString *)method
                        urlString:(NSString *)urlString
                          headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                             body:(nullable NSData *)body
                       completion:(K93NetCompletionBlock)completion;

/* Streaming file download over HTTP/HTTPS (bounded RAM, atomic swap on completion). */
- (K93NetTask *)downloadURLString:(NSString *)urlString
                       toFilePath:(NSString *)destPath
                          headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                         progress:(nullable K93NetProgressBlock)progress
                       completion:(K93NetDownloadCompletionBlock)completion;

/*
 * Streaming Server-Sent Events client over HTTP/HTTPS with configurable main-queue
 * coalescing rate (`coalesceHz`, e.g. 15.0 - 20.0 Hz for high-rate AI token deltas;
 * pass 0 to deliver every event immediately on main queue).
 */
- (K93NetTask *)streamSSE:(K93NetRequest *)request
               coalesceHz:(double)coalesceHz
                  onEvent:(K93NetSSEEventBlock)onEvent
               onComplete:(nullable K93NetSSECompletionBlock)onComplete;

/* Async WebSocket session helper (WS + WSS over K93TLSStream). */
- (K93NetTask *)openWebSocketURLString:(NSString *)urlString
                               headers:(nullable NSDictionary<NSString *, NSString *> *)headers
                       allowSelfSigned:(BOOL)allowSelfSigned
                             onMessage:(void (^)(uint8_t opcode, NSData *payload))onMessage
                               onClose:(nullable void (^)(uint16_t closeCode, NSError * _Nullable error))onClose
                               onReady:(nullable void (^)(K93WebSocketSession * _Nullable session, NSError * _Nullable error))onReady;

/* Async MQTT 3.1.1 client helper (TCP + MQTTS over K93TLSStream). */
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
                     onComplete:(nullable void (^)(K93MQTTSession * _Nullable session, NSError * _Nullable error))onComplete;

@end

NS_ASSUME_NONNULL_END
