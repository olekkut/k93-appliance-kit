/*
 * K93TelemetryRecorder.h
 * K93ApplianceKit v2.0.0 - Objective-C Deep Postmortem Telemetry & Flight Recorder Wrapper
 *
 * Wraps pure-C99 K93TelemetryCore for iOS 8.4.1 / armv7 appliances:
 *   - Persists rotating JSONL under /var/mobile/Documents/<AppName>/K93Telemetry/
 *     (or a custom base directory for unit/self-tests)
 *   - Captures session start/end, state transitions, DNS/TCP/TLS/STARTTLS/auth/protocol
 *     errors + errno + raw detail strings (auto-redacted), periodic perf histograms,
 *     memory pressure warnings, and crash/exception breadcrumbs
 *   - Registers read-only LAN HTTP pull endpoints on any K93LANServer instance:
 *       GET /api/telemetry/sessions
 *       GET /api/telemetry/latest
 *       GET /api/telemetry/export/<id>
 */

#import <Foundation/Foundation.h>
#include "core/K93TelemetryCore.h"
#include "net/K93LANServer.h"

NS_ASSUME_NONNULL_BEGIN

/* Coalesced on the main queue when new telemetry events arrive (object is K93TelemetryRecorder). */
FOUNDATION_EXPORT NSString * const K93TelemetryRecorderDidRecordEventNotification;

/* Lightweight immutable snapshot of a structured telemetry event for UI & inspection. */
@interface K93TelemetryEventRecord : NSObject

@property (nonatomic, assign, readonly) uint64_t seq;
@property (nonatomic, assign, readonly) uint64_t timestampMs;
@property (nonatomic, assign, readonly) K93TelemetryLevel level;
@property (nonatomic, assign, readonly) K93TelemetryCategory category;
@property (nonatomic, assign, readonly) int32_t errorCode;
@property (nonatomic, assign, readonly) int32_t sysErrno;
@property (nonatomic, assign, readonly) double durationMs;
@property (nonatomic, copy, readonly) NSString *subsystem;
@property (nonatomic, copy, readonly) NSString *eventName;
@property (nonatomic, copy, readonly) NSString *message;
@property (nonatomic, copy, readonly) NSString *fieldsJSON;

- (instancetype)initWithCoreEvent:(const K93TelemetryEvent *)event;

- (NSString *)levelString;
- (NSString *)categoryString;
- (NSString *)formattedTimestamp;
- (NSString *)formattedSummaryLine;

@end

@interface K93TelemetryRecorder : NSObject

@property (nonatomic, assign, readonly, nullable) K93TelemetryCore *core;
@property (nonatomic, copy, readonly) NSString *appName;
@property (nonatomic, copy, readonly) NSString *appVersion;
@property (nonatomic, copy, readonly) NSString *telemetryDirectory;
@property (nonatomic, copy, readonly) NSString *activeSessionId;
@property (nonatomic, copy, readonly) NSString *activeSessionPath;
@property (nonatomic, assign, readonly) BOOL hasRecoveredCrashBreadcrumb;
@property (nonatomic, copy, readonly, nullable) NSString *recoveredCrashSummary;

/* Process-wide default recorder (auto-configured from main bundle name/version if not configured yet). */
+ (instancetype)sharedRecorder;

/*
 * Explicitly configure (or reconfigure) the shared recorder early in app launch.
 * When `baseDirectory` is nil, resolves to /var/mobile/Documents/<appName> on iPad 2
 * (creating /var/mobile/Documents/<appName>/K93Telemetry/session_<YYYYMMDD_HHMMSS>.jsonl).
 */
+ (instancetype)configureSharedRecorderWithAppName:(NSString *)appName
                                        appVersion:(nullable NSString *)appVersion
                                     baseDirectory:(nullable NSString *)baseDirectory;

/* Create an independent recorder instance (e.g. per-subsystem or isolated test directory). */
- (instancetype)initWithAppName:(NSString *)appName
                     appVersion:(nullable NSString *)appVersion
                  baseDirectory:(nullable NSString *)baseDirectory;

- (instancetype)initWithConfig:(K93TelemetryConfig)config;

/* ---- Session Lifecycle ---- */
- (void)startSessionWithMetadata:(nullable NSDictionary<NSString *, id> *)metadata;
- (void)endSessionWithReason:(nullable NSString *)reason
                    metadata:(nullable NSDictionary<NSString *, id> *)metadata;
- (BOOL)rotateSessionWithReason:(nullable NSString *)reason;
- (void)flush;

/* ---- Structured Event Capture (All Auto-Redacted) ---- */
- (uint64_t)logLevel:(K93TelemetryLevel)level
            category:(K93TelemetryCategory)category
           subsystem:(NSString *)subsystem
               event:(NSString *)eventName
             message:(nullable NSString *)message
              fields:(nullable NSDictionary<NSString *, id> *)fields;

- (uint64_t)logLevel:(K93TelemetryLevel)level
            category:(K93TelemetryCategory)category
           subsystem:(NSString *)subsystem
               event:(NSString *)eventName
           errorCode:(int32_t)errorCode
            sysErrno:(int32_t)sysErrno
          durationMs:(double)durationMs
             message:(nullable NSString *)message
              fields:(nullable NSDictionary<NSString *, id> *)fields;

- (uint64_t)recordStateTransitionFrom:(nullable NSString *)fromState
                                   to:(NSString *)toState
                            subsystem:(NSString *)subsystem
                               reason:(nullable NSString *)reason
                               fields:(nullable NSDictionary<NSString *, id> *)fields;

- (uint64_t)recordNetworkStage:(NSString *)stage
                     subsystem:(NSString *)subsystem
                          host:(nullable NSString *)host
                          port:(uint16_t)port
                    durationMs:(double)durationMs
                     errorCode:(int32_t)errorCode
                      sysErrno:(int32_t)sysErrno
                        detail:(nullable NSString *)detail
                        fields:(nullable NSDictionary<NSString *, id> *)fields;

- (uint64_t)recordAuthEvent:(NSString *)eventName
                  subsystem:(NSString *)subsystem
                 authMethod:(nullable NSString *)authMethod
                    success:(BOOL)success
                  errorCode:(int32_t)errorCode
                     detail:(nullable NSString *)detail
                     fields:(nullable NSDictionary<NSString *, id> *)fields;

- (uint64_t)recordErrorInSubsystem:(NSString *)subsystem
                          category:(K93TelemetryCategory)category
                             event:(NSString *)eventName
                         errorCode:(int32_t)errorCode
                          sysErrno:(int32_t)sysErrno
                            detail:(nullable NSString *)detail
                            fields:(nullable NSDictionary<NSString *, id> *)fields;

- (uint64_t)recordPerfSnapshot:(K93TelemetryPerfSnapshot)snapshot
                     subsystem:(nullable NSString *)subsystem
                   extraFields:(nullable NSDictionary<NSString *, id> *)extraFields;

- (void)recordMetric:(K93TelemetryMetricKind)metric value:(double)value;

- (uint64_t)recordMemoryPressureTier:(NSInteger)tier
                     currentRSSBytes:(uint64_t)currentRSSBytes
                        peakRSSBytes:(uint64_t)peakRSSBytes
                         budgetBytes:(uint64_t)budgetBytes;

/* ---- Secret Redaction Helpers ---- */
- (void)registerEphemeralSecret:(nullable NSString *)secret;
- (void)clearEphemeralSecrets;
- (NSString *)redactString:(nullable NSString *)input;

/* ---- Automatic Crash, Exception, Memory & App Lifecycle Hooks ---- */
/* Installs NSSetUncaughtExceptionHandler (chaining prior handler) + POSIX signal breadcrumb handlers. */
- (void)installCrashAndExceptionHandlers;

/* Subscribes to K93MemoryCoordinator + UIApplication memory/background/foreground notifications. */
- (void)startObservingMemoryAndLifecycle;
- (void)stopObservingMemoryAndLifecycle;

/* ---- Inspection, Postmortem Summary & Export ---- */
- (NSArray<K93TelemetryEventRecord *> *)recentEventsWithLimit:(NSUInteger)limit
                                                   errorsOnly:(BOOL)errorsOnly
                                                  searchQuery:(nullable NSString *)searchQuery;

- (K93TelemetryPostmortemSummary)postmortemSummary;
- (NSString *)postmortemSummaryText;

/* Returns array of dicts: @{@"id":..., @"filename":..., @"path":..., @"bytes":..., @"mtime":..., @"active":...} */
- (NSArray<NSDictionary<NSString *, id> *> *)persistedSessions;

/* Atomically writes a combined JSONL postmortem bundle. If destPath is nil, writes under <telemetryDir>/exports/. */
- (nullable NSString *)exportJSONLBundleToPath:(nullable NSString *)destPath
                                         error:(NSError * _Nullable * _Nullable)error;

- (nullable NSData *)exportSessionDataForId:(nullable NSString *)sessionId
                                      error:(NSError * _Nullable * _Nullable)error;

- (BOOL)clearPersistedSessionsAndStartFresh;

/* ---- Read-Only LAN HTTP Pull Integration ---- */
/*
 * Attaches read-only GET routes onto an existing K93LANServer instance:
 *   GET /api/telemetry/sessions
 *   GET /api/telemetry/latest
 *   GET /api/telemetry/export/<id>
 */
- (BOOL)registerRoutesOnLANServer:(K93LANServer *)server;
+ (BOOL)registerRoutesOnLANServer:(K93LANServer *)server;

/*
 * Direct HTTP dispatcher for apps using a custom HTTP server (e.g. K93Reader Web Server).
 * Returns YES if `path` matched a /api/telemetry/<endpoint> route, NO otherwise.
 */
- (BOOL)handleHTTPMethod:(NSString *)method
                    path:(NSString *)path
                   query:(nullable NSString *)query
              statusCode:(NSInteger *)outStatusCode
             contentType:(NSString * _Nullable * _Nullable)outContentType
                filename:(NSString * _Nullable * _Nullable)outFilename
            responseBody:(NSData * _Nullable * _Nullable)outBody;

@end

NS_ASSUME_NONNULL_END
