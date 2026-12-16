#import <Foundation/Foundation.h>

#include "net/K93CABundle.h"
#include "net/K93TLSStream.h"
#include "net/K93WebSocket.h"
#include "net/K93MQTTClient.h"

NS_ASSUME_NONNULL_BEGIN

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

@interface K93NetClient : NSObject

@property (atomic, copy) NSString *userAgent;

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

/* Async HTTP/HTTPS request (GET/POST/PUT/DELETE, redirect cap, custom headers, gzip, progress). */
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
