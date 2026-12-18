/*
 * K93TelemetryRecorder.m
 * K93ApplianceKit v2.0.0 - Objective-C Deep Postmortem Telemetry & Flight Recorder Wrapper
 *
 * iOS 8.4.1 / armv7 safe (ARC, zero UIAlertController, zero UIVisualEffectView,
 * zero hard link dependency on K93MemoryCoordinator.o).
 */

#import "runtime/K93TelemetryRecorder.h"

#include <mach/mach.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

NSString * const K93TelemetryRecorderDidRecordEventNotification = @"K93TelemetryRecorderDidRecordEventNotification";

static NSString * const kK93MemDidTriggerTierNote  = @"K93MemoryCoordinatorDidTriggerTierNotification";
static NSString * const kK93MemDidExceedBudgetNote = @"K93MemoryCoordinatorDidExceedBudgetNotification";
static NSString * const kK93UIAppMemWarningNote    = @"UIApplicationDidReceiveMemoryWarningNotification";
static NSString * const kK93UIAppEnterBgNote       = @"UIApplicationDidEnterBackgroundNotification";
static NSString * const kK93UIAppWillEnterFgNote   = @"UIApplicationWillEnterForegroundNotification";
static NSString * const kK93UIAppWillTerminateNote = @"UIApplicationWillTerminateNotification";

static NSString * const kK93TelemetryErrorDomain = @"org.olekkut.k93appliancekit.telemetry";

/* Global shared singleton and crash handler state */
static K93TelemetryRecorder *gSharedRecorder = nil;
static NSLock *gSharedRecorderLock = nil;

static pthread_mutex_t gCrashHandlerMutex = PTHREAD_MUTEX_INITIALIZER;
static NSUncaughtExceptionHandler *gPrevUncaughtHandler = NULL;
static BOOL gExceptionHandlerInstalled = NO;
static K93TelemetryCore *gCrashCoreRef = NULL;

/*
 * Thread-safe weak-reference registry mapping opaque uintptr_t tokens to live
 * K93TelemetryRecorder instances so C callbacks (observer + K93LANServer routes)
 * never dereference a deallocated __bridge pointer.
 */
#define K93_TEL_WEAK_SLOTS 32u

@interface K93TelemetryWeakSlot : NSObject
@property (nonatomic, assign) uintptr_t token;
@property (nonatomic, weak, nullable) K93TelemetryRecorder *recorder;
@end

@implementation K93TelemetryWeakSlot
@end

static NSLock *gWeakRegistryLock = nil;
static NSMutableArray<K93TelemetryWeakSlot *> *gWeakRegistrySlots = nil;
static uintptr_t gWeakTokenSeq = 1u;

static uintptr_t k93_tel_register_weak_recorder(K93TelemetryRecorder *rec) {
    if (!rec) return 0u;
    [gWeakRegistryLock lock];
    if (!gWeakRegistrySlots) {
        gWeakRegistrySlots = [NSMutableArray arrayWithCapacity:K93_TEL_WEAK_SLOTS];
    }
    /* Reclaim dead slots first */
    for (NSInteger i = (NSInteger)gWeakRegistrySlots.count - 1; i >= 0; i--) {
        if (gWeakRegistrySlots[(NSUInteger)i].recorder == nil) {
            [gWeakRegistrySlots removeObjectAtIndex:(NSUInteger)i];
        }
    }
    /* Return existing token if already registered */
    for (K93TelemetryWeakSlot *slot in gWeakRegistrySlots) {
        if (slot.recorder == rec) {
            uintptr_t existing = slot.token;
            [gWeakRegistryLock unlock];
            return existing;
        }
    }
    uintptr_t tok = gWeakTokenSeq++;
    if (tok == 0u) tok = gWeakTokenSeq++;
    K93TelemetryWeakSlot *slot = [[K93TelemetryWeakSlot alloc] init];
    slot.token = tok;
    slot.recorder = rec;
    [gWeakRegistrySlots addObject:slot];
    [gWeakRegistryLock unlock];
    return tok;
}

static void k93_tel_unregister_weak_token(uintptr_t tok) {
    if (tok == 0u) return;
    [gWeakRegistryLock lock];
    for (NSInteger i = (NSInteger)gWeakRegistrySlots.count - 1; i >= 0; i--) {
        K93TelemetryWeakSlot *slot = gWeakRegistrySlots[(NSUInteger)i];
        if (slot.token == tok || slot.recorder == nil) {
            [gWeakRegistrySlots removeObjectAtIndex:(NSUInteger)i];
        }
    }
    [gWeakRegistryLock unlock];
}

static K93TelemetryRecorder * _Nullable k93_tel_lookup_weak_recorder(uintptr_t tok) {
    if (tok == 0u) return nil;
    K93TelemetryRecorder *found = nil;
    [gWeakRegistryLock lock];
    for (K93TelemetryWeakSlot *slot in gWeakRegistrySlots) {
        if (slot.token == tok) {
            found = slot.recorder;
            break;
        }
    }
    [gWeakRegistryLock unlock];
    return found;
}

static uint64_t k93_tel_current_mach_rss_bytes(void) {
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    kern_return_t kr = task_info(mach_task_self(),
                                 MACH_TASK_BASIC_INFO,
                                 (task_info_t)&info,
                                 &count);
    if (kr == KERN_SUCCESS) {
        return (uint64_t)info.resident_size;
    }
    return 0u;
}

static NSString *k93_tel_sanitize_dir_component(NSString *raw) {
    if (raw.length == 0) return @"K93App";
    NSMutableString *out = [NSMutableString stringWithCapacity:raw.length];
    for (NSUInteger i = 0; i < raw.length; i++) {
        unichar c = [raw characterAtIndex:i];
        BOOL ok = ((c >= 'A' && c <= 'Z') ||
                   (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') ||
                   c == '_' || c == '-');
        unichar outCh = ok ? c : (unichar)'_';
        [out appendFormat:@"%C", outCh];
    }
    return out.length > 0 ? out : @"K93App";
}

static NSString *k93_tel_default_base_directory(NSString *appName) {
    NSString *safeName = k93_tel_sanitize_dir_component(appName);
    NSArray<NSString *> *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    NSString *docsDir = (docs.count > 0 && docs.firstObject.length > 0)
        ? docs.firstObject
        : @"/var/mobile/Documents";
    if ([docsDir.lastPathComponent isEqualToString:safeName]) {
        return docsDir;
    }
    return [docsDir stringByAppendingPathComponent:safeName];
}

static id k93_tel_sanitize_json_obj(id obj, int depth) {
    if (depth > 10 || obj == nil || obj == [NSNull null]) {
        return [NSNull null];
    }
    if ([obj isKindOfClass:[NSString class]]) {
        return (NSString *)obj;
    }
    if ([obj isKindOfClass:[NSNumber class]]) {
        double d = [(NSNumber *)obj doubleValue];
        if (isnan(d) || isinf(d)) {
            return @(0);
        }
        return obj;
    }
    if ([obj isKindOfClass:[NSArray class]]) {
        NSArray *arr = (NSArray *)obj;
        NSMutableArray *res = [NSMutableArray arrayWithCapacity:arr.count];
        for (id item in arr) {
            [res addObject:k93_tel_sanitize_json_obj(item, depth + 1)];
        }
        return res;
    }
    if ([obj isKindOfClass:[NSDictionary class]]) {
        NSDictionary *dict = (NSDictionary *)obj;
        NSMutableDictionary *res = [NSMutableDictionary dictionaryWithCapacity:dict.count];
        for (id k in dict) {
            NSString *ks = [k isKindOfClass:[NSString class]] ? (NSString *)k : [k description];
            if (ks.length > 0) {
                res[ks] = k93_tel_sanitize_json_obj(dict[k], depth + 1);
            }
        }
        return res;
    }
    return [obj description] ?: @"";
}

static NSString * _Nullable k93_tel_dict_to_json_string(NSDictionary<NSString *, id> * _Nullable dict) {
    if (!dict || dict.count == 0) return nil;
    id clean = k93_tel_sanitize_json_obj(dict, 0);
    if (![NSJSONSerialization isValidJSONObject:clean]) {
        return nil;
    }
    NSError *err = nil;
    NSData *data = [NSJSONSerialization dataWithJSONObject:clean options:0 error:&err];
    if (!data || err) return nil;
    return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

static void k93_tel_uncaught_exception_handler(NSException *exception) {
    NSUncaughtExceptionHandler *prev = NULL;
    @autoreleasepool {
        pthread_mutex_lock(&gCrashHandlerMutex);
        K93TelemetryCore *core = gCrashCoreRef;
        prev = gPrevUncaughtHandler;
        pthread_mutex_unlock(&gCrashHandlerMutex);
        if (core && exception) {
            NSString *name = exception.name ?: @"NSException";
            NSString *reason = exception.reason ?: @"";
            NSArray<NSString *> *syms = exception.callStackSymbols;
            NSMutableString *stack = [NSMutableString string];
            NSUInteger limit = MIN(syms.count, (NSUInteger)8);
            for (NSUInteger i = 0; i < limit; i++) {
                if (i > 0) [stack appendString:@" | "];
                [stack appendString:syms[i] ?: @""];
            }
            (void)k93_telemetry_write_exception_breadcrumb(core,
                                                           name.UTF8String,
                                                           reason.UTF8String,
                                                           stack.UTF8String);
        }
    }
    if (prev && prev != k93_tel_uncaught_exception_handler) {
        prev(exception);
    }
}

/* =========================================================================
 * K93TelemetryEventRecord
 * ========================================================================= */

@implementation K93TelemetryEventRecord

- (instancetype)initWithCoreEvent:(const K93TelemetryEvent *)event {
    self = [super init];
    if (self && event) {
        _seq = event->seq;
        _timestampMs = event->timestamp_ms;
        _level = event->level;
        _category = event->category;
        _errorCode = event->error_code;
        _sysErrno = event->sys_errno;
        _durationMs = event->duration_ms;
        _subsystem = [NSString stringWithUTF8String:event->subsystem] ?: @"";
        _eventName = [NSString stringWithUTF8String:event->event_name] ?: @"";
        _message = [NSString stringWithUTF8String:event->message] ?: @"";
        _fieldsJSON = [NSString stringWithUTF8String:event->fields_json] ?: @"";
    }
    return self;
}

- (NSString *)levelString {
    return [NSString stringWithUTF8String:k93_telemetry_level_name(self.level)] ?: @"INFO";
}

- (NSString *)categoryString {
    return [NSString stringWithUTF8String:k93_telemetry_category_name(self.category)] ?: @"custom";
}

- (NSString *)formattedTimestamp {
    time_t secs = (time_t)(self.timestampMs / 1000u);
    unsigned int ms = (unsigned int)(self.timestampMs % 1000u);
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof(tm_utc));
    if (gmtime_r(&secs, &tm_utc) == NULL) {
        return @"00:00:00.000";
    }
    return [NSString stringWithFormat:@"%02d:%02d:%02d.%03u",
            tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec, ms];
}

- (NSString *)formattedSummaryLine {
    NSMutableString *line = [NSMutableString stringWithFormat:@"%@ [%@] [%@] %@",
                             [self formattedTimestamp],
                             [self levelString],
                             self.subsystem,
                             self.eventName];
    if (self.errorCode != 0) {
        [line appendFormat:@" err=%d", (int)self.errorCode];
    }
    if (self.sysErrno != 0) {
        [line appendFormat:@" errno=%d", (int)self.sysErrno];
    }
    if (self.durationMs >= 0.0) {
        [line appendFormat:@" (%.1fms)", self.durationMs];
    }
    if (self.message.length > 0) {
        [line appendFormat:@" - %@", self.message];
    }
    return line;
}

@end

/* =========================================================================
 * K93TelemetryRecorder
 * ========================================================================= */

@interface K93TelemetryRecorder () {
    K93TelemetryCore *_core;
    uintptr_t _weakToken;
    NSLock *_notifyLock;
    BOOL _notifyScheduled;
    BOOL _observingLifecycle;
    NSString *_appName;
    NSString *_appVersion;
}
- (void)scheduleCoalescedEventNotification;
@end

static void k93_tel_core_observer_cb(const K93TelemetryEvent *event, void *user_ctx) {
    (void)event;
    uintptr_t tok = (uintptr_t)user_ctx;
    if (tok == 0u) return;
    @autoreleasepool {
        K93TelemetryRecorder *rec = k93_tel_lookup_weak_recorder(tok);
        if (rec) {
            [rec scheduleCoalescedEventNotification];
        }
    }
}

static void k93_tel_lan_route_cb(const K93ServerRequest *req,
                                 K93ServerResponse *res,
                                 void *user_ctx) {
    @autoreleasepool {
        if (!req || !res) return;
        K93TelemetryRecorder *rec = k93_tel_lookup_weak_recorder((uintptr_t)user_ctx);
        K93TelemetryCore *core = rec ? rec.core : NULL;
        if (!core) {
            (void)k93_server_send_json(res, 503, "{\"error\":\"telemetry recorder unavailable\"}");
            return;
        }

        int status = 500;
        char ctype[96];
        char filename[128];
        char *body = NULL;
        size_t body_len = 0u;
        ctype[0] = '\0';
        filename[0] = '\0';

        int rc = k93_telemetry_handle_http_request(core,
                                                   req->method,
                                                   req->path,
                                                   req->query,
                                                   &status,
                                                   ctype,
                                                   sizeof(ctype),
                                                   filename,
                                                   sizeof(filename),
                                                   &body,
                                                   &body_len);
        if (rc != 0) {
            free(body);
            (void)k93_server_send_json(res, 404, "{\"error\":\"not found\"}");
            return;
        }

        char extra_hdrs[256];
        if (filename[0] != '\0' && status == 200) {
            (void)snprintf(extra_hdrs, sizeof(extra_hdrs),
                           "Cache-Control: no-store\r\n"
                           "Content-Disposition: attachment; filename=\"%s\"\r\n",
                           filename);
        } else {
            (void)snprintf(extra_hdrs, sizeof(extra_hdrs), "Cache-Control: no-store\r\n");
        }

        (void)k93_server_send_response(res,
                                       status,
                                       (ctype[0] != '\0') ? ctype : "application/json; charset=utf-8",
                                       extra_hdrs,
                                       body ? body : "",
                                       body ? body_len : 0u);
        free(body);
    }
}

@implementation K93TelemetryRecorder

+ (void)initialize {
    if (self == [K93TelemetryRecorder class]) {
        gSharedRecorderLock = [[NSLock alloc] init];
        gWeakRegistryLock = [[NSLock alloc] init];
    }
}

+ (instancetype)sharedRecorder {
    [gSharedRecorderLock lock];
    if (!gSharedRecorder) {
        NSBundle *bundle = [NSBundle mainBundle];
        NSString *name = [bundle objectForInfoDictionaryKey:@"CFBundleDisplayName"]
            ?: [bundle objectForInfoDictionaryKey:@"CFBundleName"]
            ?: @"K93App";
        NSString *ver = [bundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"2.0.0";
        gSharedRecorder = [[K93TelemetryRecorder alloc] initWithAppName:name
                                                             appVersion:ver
                                                          baseDirectory:nil];
    }
    K93TelemetryRecorder *inst = gSharedRecorder;
    [gSharedRecorderLock unlock];
    return inst;
}

+ (instancetype)configureSharedRecorderWithAppName:(NSString *)appName
                                        appVersion:(nullable NSString *)appVersion
                                     baseDirectory:(nullable NSString *)baseDirectory {
    [gSharedRecorderLock lock];
    K93TelemetryRecorder *fresh = [[K93TelemetryRecorder alloc] initWithAppName:appName
                                                                     appVersion:appVersion
                                                                  baseDirectory:baseDirectory];
    gSharedRecorder = fresh;
    [gSharedRecorderLock unlock];
    return fresh;
}

- (instancetype)init {
    return [self initWithAppName:@"K93App" appVersion:@"2.0.0" baseDirectory:nil];
}

- (instancetype)initWithAppName:(NSString *)appName
                     appVersion:(nullable NSString *)appVersion
                  baseDirectory:(nullable NSString *)baseDirectory {
    NSString *resolvedApp = (appName.length > 0) ? appName : @"K93App";
    NSString *resolvedVer = (appVersion.length > 0) ? appVersion : @"2.0.0";
    NSString *resolvedBase = (baseDirectory.length > 0)
        ? baseDirectory
        : k93_tel_default_base_directory(resolvedApp);

    K93TelemetryConfig cfg;
    k93_telemetry_config_init(&cfg,
                              resolvedBase.UTF8String,
                              resolvedApp.UTF8String,
                              resolvedVer.UTF8String);
    return [self initWithConfig:cfg];
}

- (instancetype)initWithConfig:(K93TelemetryConfig)config {
    self = [super init];
    if (self) {
        _notifyLock = [[NSLock alloc] init];
        _notifyScheduled = NO;
        _observingLifecycle = NO;
        _appName = (config.app_name ? [NSString stringWithUTF8String:config.app_name] : nil) ?: @"K93App";
        _appVersion = (config.app_version ? [NSString stringWithUTF8String:config.app_version] : nil) ?: @"2.0.0";
        _weakToken = k93_tel_register_weak_recorder(self);
        _core = k93_telemetry_create(&config);
        if (_core) {
            k93_telemetry_set_observer(_core, k93_tel_core_observer_cb, (void *)_weakToken);
        }
    }
    return self;
}

- (void)dealloc {
    [self stopObservingMemoryAndLifecycle];
    k93_tel_unregister_weak_token(_weakToken);
    _weakToken = 0u;
    if (_core) {
        k93_telemetry_set_observer(_core, NULL, NULL);
        pthread_mutex_lock(&gCrashHandlerMutex);
        if (gCrashCoreRef == _core) {
            gCrashCoreRef = NULL;
        }
        pthread_mutex_unlock(&gCrashHandlerMutex);
        k93_telemetry_destroy(_core);
        _core = NULL;
    }
}

- (nullable K93TelemetryCore *)core {
    return _core;
}

- (NSString *)appName {
    return _appName;
}

- (NSString *)appVersion {
    return _appVersion;
}

- (NSString *)telemetryDirectory {
    if (!_core) return @"";
    char buf[512];
    if (k93_telemetry_get_dir(_core, buf, sizeof(buf)) == 0) {
        return [NSString stringWithUTF8String:buf] ?: @"";
    }
    return @"";
}

- (NSString *)activeSessionId {
    if (!_core) return @"";
    char buf[96];
    if (k93_telemetry_get_active_session_id(_core, buf, sizeof(buf)) == 0) {
        return [NSString stringWithUTF8String:buf] ?: @"";
    }
    return @"";
}

- (NSString *)activeSessionPath {
    if (!_core) return @"";
    char buf[512];
    if (k93_telemetry_get_active_session_path(_core, buf, sizeof(buf)) == 0) {
        return [NSString stringWithUTF8String:buf] ?: @"";
    }
    return @"";
}

- (BOOL)hasRecoveredCrashBreadcrumb {
    if (!_core) return NO;
    K93TelemetryPostmortemSummary sum;
    if (k93_telemetry_get_summary(_core, &sum) == 0) {
        return sum.has_recovered_crash ? YES : NO;
    }
    return NO;
}

- (nullable NSString *)recoveredCrashSummary {
    if (!_core) return nil;
    K93TelemetryPostmortemSummary sum;
    if (k93_telemetry_get_summary(_core, &sum) == 0 && sum.has_recovered_crash) {
        return [NSString stringWithUTF8String:sum.recovered_crash_summary];
    }
    return nil;
}

- (void)scheduleCoalescedEventNotification {
    [_notifyLock lock];
    if (_notifyScheduled) {
        [_notifyLock unlock];
        return;
    }
    _notifyScheduled = YES;
    [_notifyLock unlock];

    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.15 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf->_notifyLock lock];
        strongSelf->_notifyScheduled = NO;
        [strongSelf->_notifyLock unlock];
        [[NSNotificationCenter defaultCenter] postNotificationName:K93TelemetryRecorderDidRecordEventNotification
                                                            object:strongSelf];
    });
}

#pragma mark - Session Lifecycle

- (void)startSessionWithMetadata:(nullable NSDictionary<NSString *, id> *)metadata {
    if (!_core) return;
    k93_telemetry_set_last_state(_core, "session_active");
    [self logLevel:K93_TELEMETRY_LEVEL_INFO
          category:K93_TELEMETRY_CAT_LIFECYCLE
         subsystem:@"session"
             event:@"session_begin"
           message:@"App session started"
            fields:metadata];
}

- (void)endSessionWithReason:(nullable NSString *)reason
                    metadata:(nullable NSDictionary<NSString *, id> *)metadata {
    if (!_core) return;
    k93_telemetry_set_last_state(_core, "session_ended");
    [self logLevel:K93_TELEMETRY_LEVEL_INFO
          category:K93_TELEMETRY_CAT_LIFECYCLE
         subsystem:@"session"
             event:@"session_end"
           message:(reason.length > 0 ? reason : @"Session ended")
            fields:metadata];
    [self flush];
}

- (BOOL)rotateSessionWithReason:(nullable NSString *)reason {
    if (!_core) return NO;
    return k93_telemetry_rotate_session(_core, reason ? reason.UTF8String : NULL) == 0;
}

- (void)flush {
    if (_core) {
        (void)k93_telemetry_flush(_core);
    }
}

#pragma mark - Structured Event Capture

- (uint64_t)logLevel:(K93TelemetryLevel)level
            category:(K93TelemetryCategory)category
           subsystem:(NSString *)subsystem
               event:(NSString *)eventName
             message:(nullable NSString *)message
              fields:(nullable NSDictionary<NSString *, id> *)fields {
    return [self logLevel:level
                 category:category
                subsystem:subsystem
                    event:eventName
                errorCode:0
                 sysErrno:0
               durationMs:-1.0
                  message:message
                   fields:fields];
}

- (uint64_t)logLevel:(K93TelemetryLevel)level
            category:(K93TelemetryCategory)category
           subsystem:(NSString *)subsystem
               event:(NSString *)eventName
           errorCode:(int32_t)errorCode
            sysErrno:(int32_t)sysErrno
          durationMs:(double)durationMs
             message:(nullable NSString *)message
              fields:(nullable NSDictionary<NSString *, id> *)fields {
    if (!_core) return 0u;
    NSString *fieldsJSON = k93_tel_dict_to_json_string(fields);
    return k93_telemetry_log(_core,
                             level,
                             category,
                             subsystem.length > 0 ? subsystem.UTF8String : "app",
                             eventName.length > 0 ? eventName.UTF8String : "event",
                             errorCode,
                             sysErrno,
                             durationMs,
                             message ? message.UTF8String : NULL,
                             fieldsJSON ? fieldsJSON.UTF8String : NULL);
}

- (uint64_t)recordStateTransitionFrom:(nullable NSString *)fromState
                                   to:(NSString *)toState
                            subsystem:(NSString *)subsystem
                               reason:(nullable NSString *)reason
                               fields:(nullable NSDictionary<NSString *, id> *)fields {
    if (!_core) return 0u;
    NSString *fromS = fromState.length > 0 ? fromState : @"unknown";
    NSString *toS = toState.length > 0 ? toState : @"unknown";
    k93_telemetry_set_last_state(_core, toS.UTF8String);

    NSMutableDictionary<NSString *, id> *merged = [NSMutableDictionary dictionary];
    if (fields) [merged addEntriesFromDictionary:fields];
    merged[@"from"] = fromS;
    merged[@"to"] = toS;
    if (reason.length > 0) merged[@"reason"] = reason;

    NSString *msg = (reason.length > 0)
        ? [NSString stringWithFormat:@"%@ -> %@ (%@)", fromS, toS, reason]
        : [NSString stringWithFormat:@"%@ -> %@", fromS, toS];
    return [self logLevel:K93_TELEMETRY_LEVEL_INFO
                 category:K93_TELEMETRY_CAT_STATE
                subsystem:(subsystem.length > 0 ? subsystem : @"state")
                    event:@"state_transition"
                  message:msg
                   fields:merged];
}

- (uint64_t)recordNetworkStage:(NSString *)stage
                     subsystem:(NSString *)subsystem
                          host:(nullable NSString *)host
                          port:(uint16_t)port
                    durationMs:(double)durationMs
                     errorCode:(int32_t)errorCode
                      sysErrno:(int32_t)sysErrno
                        detail:(nullable NSString *)detail
                        fields:(nullable NSDictionary<NSString *, id> *)fields {
    if (!_core) return 0u;
    NSString *stg = stage.length > 0 ? stage : @"connect";
    NSMutableDictionary<NSString *, id> *merged = [NSMutableDictionary dictionary];
    if (fields) [merged addEntriesFromDictionary:fields];
    merged[@"stage"] = stg;
    if (host.length > 0) merged[@"host"] = host;
    if (port > 0) merged[@"port"] = @(port);

    K93TelemetryLevel lvl = (errorCode != 0 || sysErrno != 0)
        ? K93_TELEMETRY_LEVEL_ERROR
        : K93_TELEMETRY_LEVEL_INFO;
    return [self logLevel:lvl
                 category:K93_TELEMETRY_CAT_NETWORK
                subsystem:(subsystem.length > 0 ? subsystem : @"net")
                    event:[NSString stringWithFormat:@"net_%@", stg]
                errorCode:errorCode
                 sysErrno:sysErrno
               durationMs:durationMs
                  message:detail
                   fields:merged];
}

- (uint64_t)recordAuthEvent:(NSString *)eventName
                  subsystem:(NSString *)subsystem
                 authMethod:(nullable NSString *)authMethod
                    success:(BOOL)success
                  errorCode:(int32_t)errorCode
                     detail:(nullable NSString *)detail
                     fields:(nullable NSDictionary<NSString *, id> *)fields {
    if (!_core) return 0u;
    NSMutableDictionary<NSString *, id> *merged = [NSMutableDictionary dictionary];
    if (fields) [merged addEntriesFromDictionary:fields];
    if (authMethod.length > 0) merged[@"auth_method"] = authMethod;
    merged[@"auth_result"] = success ? @"ok" : @"failed";

    K93TelemetryLevel lvl = success ? K93_TELEMETRY_LEVEL_INFO : K93_TELEMETRY_LEVEL_ERROR;
    return [self logLevel:lvl
                 category:K93_TELEMETRY_CAT_AUTH
                subsystem:(subsystem.length > 0 ? subsystem : @"auth")
                    event:(eventName.length > 0 ? eventName : @"auth_event")
                errorCode:errorCode
                 sysErrno:0
               durationMs:-1.0
                  message:detail
                   fields:merged];
}

- (uint64_t)recordErrorInSubsystem:(NSString *)subsystem
                          category:(K93TelemetryCategory)category
                             event:(NSString *)eventName
                         errorCode:(int32_t)errorCode
                          sysErrno:(int32_t)sysErrno
                            detail:(nullable NSString *)detail
                            fields:(nullable NSDictionary<NSString *, id> *)fields {
    return [self logLevel:K93_TELEMETRY_LEVEL_ERROR
                 category:category
                subsystem:(subsystem.length > 0 ? subsystem : @"error")
                    event:(eventName.length > 0 ? eventName : @"error")
                errorCode:errorCode
                 sysErrno:sysErrno
               durationMs:-1.0
                  message:detail
                   fields:fields];
}

- (uint64_t)recordPerfSnapshot:(K93TelemetryPerfSnapshot)snapshot
                     subsystem:(nullable NSString *)subsystem
                   extraFields:(nullable NSDictionary<NSString *, id> *)extraFields {
    if (!_core) return 0u;
    if (snapshot.rss_mb < 0.0) {
        uint64_t rss = k93_tel_current_mach_rss_bytes();
        if (rss > 0u) {
            snapshot.rss_mb = (double)rss / (1024.0 * 1024.0);
        }
    }
    NSString *extraJSON = k93_tel_dict_to_json_string(extraFields);
    return k93_telemetry_record_perf_snapshot(_core,
                                              subsystem.length > 0 ? subsystem.UTF8String : "perf",
                                              &snapshot,
                                              extraJSON ? extraJSON.UTF8String : NULL);
}

- (void)recordMetric:(K93TelemetryMetricKind)metric value:(double)value {
    if (_core) {
        k93_telemetry_record_metric(_core, metric, value);
    }
}

- (uint64_t)recordMemoryPressureTier:(NSInteger)tier
                     currentRSSBytes:(uint64_t)currentRSSBytes
                        peakRSSBytes:(uint64_t)peakRSSBytes
                         budgetBytes:(uint64_t)budgetBytes {
    if (!_core) return 0u;
    uint64_t rss = (currentRSSBytes > 0u) ? currentRSSBytes : k93_tel_current_mach_rss_bytes();
    return k93_telemetry_log_memory_pressure(_core, (int32_t)tier, rss, peakRSSBytes, budgetBytes);
}

#pragma mark - Secret Redaction Helpers

- (void)registerEphemeralSecret:(nullable NSString *)secret {
    if (_core && secret.length > 0) {
        (void)k93_telemetry_register_secret(_core, secret.UTF8String);
    }
}

- (void)clearEphemeralSecrets {
    if (_core) {
        k93_telemetry_clear_secrets(_core);
    }
}

- (NSString *)redactString:(nullable NSString *)input {
    if (input.length == 0) return @"";
    const char *utf8 = input.UTF8String;
    if (!utf8) return @"";
    size_t inLen = strlen(utf8);
    char stackBuf[1024];
    size_t cap = (inLen + 64u > sizeof(stackBuf)) ? (inLen + 64u) : sizeof(stackBuf);
    if (cap > 65536u) cap = 65536u;
    char *buf = (cap <= sizeof(stackBuf)) ? stackBuf : (char *)malloc(cap);
    if (!buf) {
        buf = stackBuf;
        cap = sizeof(stackBuf);
    }
    (void)k93_telemetry_redact_text_for_core(_core, utf8, buf, cap);
    NSString *out = [NSString stringWithUTF8String:buf] ?: @"";
    if (buf != stackBuf) {
        free(buf);
    }
    return out;
}

#pragma mark - Crash, Exception, Memory & Lifecycle Hooks

- (void)installCrashAndExceptionHandlers {
    if (!_core) return;
    pthread_mutex_lock(&gCrashHandlerMutex);
    gCrashCoreRef = _core;
    if (!gExceptionHandlerInstalled) {
        NSUncaughtExceptionHandler *existing = NSGetUncaughtExceptionHandler();
        if (existing != k93_tel_uncaught_exception_handler) {
            gPrevUncaughtHandler = existing;
        }
        NSSetUncaughtExceptionHandler(k93_tel_uncaught_exception_handler);
        gExceptionHandlerInstalled = YES;
    }
    pthread_mutex_unlock(&gCrashHandlerMutex);
    (void)k93_telemetry_install_signal_handlers(_core);
}

- (void)startObservingMemoryAndLifecycle {
    if (_observingLifecycle) return;
    _observingLifecycle = YES;

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(handleMemoryCoordinatorTier:) name:kK93MemDidTriggerTierNote object:nil];
    [nc addObserver:self selector:@selector(handleMemoryCoordinatorBudget:) name:kK93MemDidExceedBudgetNote object:nil];
    [nc addObserver:self selector:@selector(handleSystemMemoryWarning:) name:kK93UIAppMemWarningNote object:nil];
    [nc addObserver:self selector:@selector(handleDidEnterBackground:) name:kK93UIAppEnterBgNote object:nil];
    [nc addObserver:self selector:@selector(handleWillEnterForeground:) name:kK93UIAppWillEnterFgNote object:nil];
    [nc addObserver:self selector:@selector(handleWillTerminate:) name:kK93UIAppWillTerminateNote object:nil];
}

- (void)stopObservingMemoryAndLifecycle {
    if (!_observingLifecycle) return;
    _observingLifecycle = NO;
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)handleMemoryCoordinatorTier:(NSNotification *)note {
    id tierObj = note.userInfo[@"tier"];
    id rssObj = note.userInfo[@"rssBytes"];
    NSInteger tier = [tierObj respondsToSelector:@selector(integerValue)] ? [tierObj integerValue] : 1;
    uint64_t rss = [rssObj respondsToSelector:@selector(unsignedLongLongValue)]
        ? [rssObj unsignedLongLongValue]
        : k93_tel_current_mach_rss_bytes();
    [self recordMemoryPressureTier:tier currentRSSBytes:rss peakRSSBytes:rss budgetBytes:0u];
}

- (void)handleMemoryCoordinatorBudget:(NSNotification *)note {
    id rssObj = note.userInfo[@"rssBytes"];
    uint64_t rss = [rssObj respondsToSelector:@selector(unsignedLongLongValue)]
        ? [rssObj unsignedLongLongValue]
        : k93_tel_current_mach_rss_bytes();
    [self recordMemoryPressureTier:2 currentRSSBytes:rss peakRSSBytes:rss budgetBytes:0u];
}

- (void)handleSystemMemoryWarning:(NSNotification *)note {
    (void)note;
    uint64_t rss = k93_tel_current_mach_rss_bytes();
    [self recordMemoryPressureTier:2 currentRSSBytes:rss peakRSSBytes:rss budgetBytes:0u];
    [self flush];
}

- (void)handleDidEnterBackground:(NSNotification *)note {
    (void)note;
    if (_core) k93_telemetry_set_last_state(_core, "background");
    [self logLevel:K93_TELEMETRY_LEVEL_INFO
          category:K93_TELEMETRY_CAT_LIFECYCLE
         subsystem:@"app"
             event:@"did_enter_background"
           message:@"Application entered background"
            fields:nil];
    [self flush];
}

- (void)handleWillEnterForeground:(NSNotification *)note {
    (void)note;
    if (_core) k93_telemetry_set_last_state(_core, "foreground");
    [self logLevel:K93_TELEMETRY_LEVEL_INFO
          category:K93_TELEMETRY_CAT_LIFECYCLE
         subsystem:@"app"
             event:@"will_enter_foreground"
           message:@"Application entering foreground"
            fields:nil];
}

- (void)handleWillTerminate:(NSNotification *)note {
    (void)note;
    [self endSessionWithReason:@"Application terminating" metadata:nil];
}

#pragma mark - Inspection, Summary & Export

- (NSArray<K93TelemetryEventRecord *> *)recentEventsWithLimit:(NSUInteger)limit
                                                   errorsOnly:(BOOL)errorsOnly
                                                  searchQuery:(nullable NSString *)searchQuery {
    if (!_core) return @[];
    size_t cap = (limit > 0 && limit <= K93_TELEMETRY_MAX_RING_CAPACITY) ? (size_t)limit : 256u;
    K93TelemetryEvent *buf = (K93TelemetryEvent *)calloc(cap, sizeof(K93TelemetryEvent));
    if (!buf) return @[];

    size_t got = k93_telemetry_read_events(_core,
                                           buf,
                                           cap,
                                           errorsOnly ? true : false,
                                           searchQuery.length > 0 ? searchQuery.UTF8String : NULL);
    NSMutableArray<K93TelemetryEventRecord *> *out = [NSMutableArray arrayWithCapacity:got];
    for (size_t i = 0u; i < got; i++) {
        K93TelemetryEventRecord *rec = [[K93TelemetryEventRecord alloc] initWithCoreEvent:&buf[i]];
        if (rec) [out addObject:rec];
    }
    free(buf);
    return out;
}

- (K93TelemetryPostmortemSummary)postmortemSummary {
    K93TelemetryPostmortemSummary sum;
    memset(&sum, 0, sizeof(sum));
    if (_core) {
        (void)k93_telemetry_get_summary(_core, &sum);
    }
    return sum;
}

- (NSString *)postmortemSummaryText {
    K93TelemetryPostmortemSummary sum = [self postmortemSummary];
    NSMutableString *txt = [NSMutableString string];
    [txt appendFormat:@"App: %s %s\n", sum.app_name, sum.app_version];
    [txt appendFormat:@"Session: %s (%.1fs)\n", sum.session_id, (double)sum.duration_ms / 1000.0];
    [txt appendFormat:@"Events: %llu total (%u in ring) | Errors: %llu | Warnings: %llu | MemWarn: %llu\n",
     (unsigned long long)sum.total_events,
     (unsigned int)sum.ring_count,
     (unsigned long long)sum.error_count,
     (unsigned long long)sum.warn_count,
     (unsigned long long)sum.memory_warning_count];
    [txt appendFormat:@"Disk: %u session(s), %.1f KB\n",
     (unsigned int)sum.disk_session_count,
     (double)sum.disk_total_bytes / 1024.0];

    if (sum.has_recovered_crash) {
        [txt appendFormat:@"CRASH RECOVERED: %s\n", sum.recovered_crash_summary];
    }
    if (sum.has_last_error) {
        [txt appendFormat:@"Last Error: [%s] %s (err=%d errno=%d) %s\n",
         sum.last_error_event.subsystem,
         sum.last_error_event.event_name,
         (int)sum.last_error_event.error_code,
         (int)sum.last_error_event.sys_errno,
         sum.last_error_event.message];
    }

    const K93TelemetryHistStats *fps = &sum.metrics[K93_TELEMETRY_METRIC_FPS];
    const K93TelemetryHistStats *rtt = &sum.metrics[K93_TELEMETRY_METRIC_RTT_MS];
    const K93TelemetryHistStats *dec = &sum.metrics[K93_TELEMETRY_METRIC_DECODE_MS];
    const K93TelemetryHistStats *rss = &sum.metrics[K93_TELEMETRY_METRIC_RSS_MB];
    if (fps->window_count > 0 || rtt->window_count > 0 || rss->window_count > 0) {
        [txt appendFormat:@"Perf p50/p95/p99 | FPS: %.1f/%.1f/%.1f | RTT: %.1f/%.1f/%.1f ms | Dec: %.1f/%.1f ms | RSS: %.2f/%.2f MB\n",
         fps->p50, fps->p95, fps->p99,
         rtt->p50, rtt->p95, rtt->p99,
         dec->p50, dec->p95,
         rss->p50, rss->max_val];
        [txt appendFormat:@"Frames: dropped=%llu | keyframe_req=%llu\n",
         (unsigned long long)sum.dropped_frames_total,
         (unsigned long long)sum.keyframe_requests_total];
    }
    return txt;
}

- (NSArray<NSDictionary<NSString *, id> *> *)persistedSessions {
    if (!_core) return @[];
    K93TelemetrySessionInfo *list = (K93TelemetrySessionInfo *)calloc(64u, sizeof(K93TelemetrySessionInfo));
    if (!list) return @[];
    size_t n = k93_telemetry_list_sessions(_core, list, 64u);
    NSMutableArray<NSDictionary<NSString *, id> *> *out = [NSMutableArray arrayWithCapacity:n];
    for (size_t i = 0u; i < n; i++) {
        [out addObject:@{
            @"id": [NSString stringWithUTF8String:list[i].session_id] ?: @"",
            @"filename": [NSString stringWithUTF8String:list[i].filename] ?: @"",
            @"path": [NSString stringWithUTF8String:list[i].path] ?: @"",
            @"bytes": @(list[i].size_bytes),
            @"mtime": @(list[i].mtime_epoch),
            @"active": @(list[i].is_active ? YES : NO)
        }];
    }
    free(list);
    return out;
}

- (nullable NSString *)exportJSONLBundleToPath:(nullable NSString *)destPath
                                         error:(NSError * _Nullable * _Nullable)error {
    if (!_core) {
        if (error) {
            *error = [NSError errorWithDomain:kK93TelemetryErrorDomain
                                         code:1
                                     userInfo:@{NSLocalizedDescriptionKey: @"Telemetry core not initialized"}];
        }
        return nil;
    }

    NSString *target = destPath;
    if (target.length == 0) {
        NSString *tdir = self.telemetryDirectory;
        NSString *exportDir = (tdir.length > 0)
            ? [tdir stringByAppendingPathComponent:@"exports"]
            : NSTemporaryDirectory();
        NSString *sid = self.activeSessionId.length > 0 ? self.activeSessionId : @"bundle";
        NSString *fname = [NSString stringWithFormat:@"%@_postmortem_bundle.jsonl", sid];
        target = [exportDir stringByAppendingPathComponent:fname];
    }

    int rc = k93_telemetry_export_bundle_file(_core, target.UTF8String);
    if (rc != 0) {
        if (error) {
            *error = [NSError errorWithDomain:kK93TelemetryErrorDomain
                                         code:2
                                     userInfo:@{NSLocalizedDescriptionKey: @"Failed to write telemetry JSONL bundle"}];
        }
        return nil;
    }
    return target;
}

- (nullable NSData *)exportSessionDataForId:(nullable NSString *)sessionId
                                      error:(NSError * _Nullable * _Nullable)error {
    if (!_core) {
        if (error) {
            *error = [NSError errorWithDomain:kK93TelemetryErrorDomain
                                         code:1
                                     userInfo:@{NSLocalizedDescriptionKey: @"Telemetry core not initialized"}];
        }
        return nil;
    }

    const char *sid = (sessionId.length > 0) ? sessionId.UTF8String : "latest";
    char *buf = NULL;
    size_t len = 0u;
    int rc = k93_telemetry_export_session_jsonl(_core, sid, &buf, &len);
    if (rc != 0 || !buf) {
        free(buf);
        if (error) {
            NSString *msg = (rc == -2) ? @"Telemetry session not found" : @"Invalid session id or export error";
            *error = [NSError errorWithDomain:kK93TelemetryErrorDomain
                                         code:(rc == -2 ? 404 : 400)
                                     userInfo:@{NSLocalizedDescriptionKey: msg}];
        }
        return nil;
    }
    NSData *data = [NSData dataWithBytesNoCopy:buf length:len freeWhenDone:YES];
    return data;
}

- (BOOL)clearPersistedSessionsAndStartFresh {
    if (!_core) return NO;
    return k93_telemetry_clear_sessions(_core) == 0;
}

#pragma mark - Read-Only LAN HTTP Pull Integration

- (BOOL)registerRoutesOnLANServer:(K93LANServer *)server {
    if (!server || !_core) return NO;
    if (_weakToken == 0u) {
        _weakToken = k93_tel_register_weak_recorder(self);
    }
    void *ctx = (void *)_weakToken;
    int r1 = k93_server_add_route(server, "*", "/api/telemetry/sessions", k93_tel_lan_route_cb, ctx);
    int r2 = k93_server_add_route(server, "*", "/api/telemetry/latest", k93_tel_lan_route_cb, ctx);
    int r3 = k93_server_add_route(server, "*", "/api/telemetry/export/*", k93_tel_lan_route_cb, ctx);
    return (r1 == K93_SERVER_OK && r2 == K93_SERVER_OK && r3 == K93_SERVER_OK);
}

+ (BOOL)registerRoutesOnLANServer:(K93LANServer *)server {
    return [[self sharedRecorder] registerRoutesOnLANServer:server];
}

- (BOOL)handleHTTPMethod:(NSString *)method
                    path:(NSString *)path
                   query:(nullable NSString *)query
              statusCode:(NSInteger *)outStatusCode
             contentType:(NSString * _Nullable * _Nullable)outContentType
                filename:(NSString * _Nullable * _Nullable)outFilename
            responseBody:(NSData * _Nullable * _Nullable)outBody {
    if (!_core || path.length == 0) return NO;

    int status = 500;
    char ctype[96];
    char fname[128];
    char *body = NULL;
    size_t body_len = 0u;
    ctype[0] = '\0';
    fname[0] = '\0';

    int rc = k93_telemetry_handle_http_request(_core,
                                               method.length > 0 ? method.UTF8String : "GET",
                                               path.UTF8String,
                                               query ? query.UTF8String : NULL,
                                               &status,
                                               ctype,
                                               sizeof(ctype),
                                               fname,
                                               sizeof(fname),
                                               &body,
                                               &body_len);
    if (rc != 0) {
        free(body);
        return NO;
    }

    if (outStatusCode) *outStatusCode = (NSInteger)status;
    if (outContentType) {
        *outContentType = (ctype[0] != '\0')
            ? [NSString stringWithUTF8String:ctype]
            : @"application/json; charset=utf-8";
    }
    if (outFilename) {
        *outFilename = (fname[0] != '\0') ? [NSString stringWithUTF8String:fname] : nil;
    }
    if (outBody) {
        if (body) {
            *outBody = [NSData dataWithBytesNoCopy:body length:body_len freeWhenDone:YES];
        } else {
            *outBody = [NSData data];
        }
    } else {
        free(body);
    }
    return YES;
}

@end
