#import "runtime/K93KioskController.h"

#import <QuartzCore/QuartzCore.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>

NSString * const K93KioskBatteryAlertDidChangeNotification = @"K93KioskBatteryAlertDidChangeNotification";
NSString * const K93KioskBlackoutDidChangeNotification     = @"K93KioskBlackoutDidChangeNotification";

/* =========================================================================
 * Exponential Reconnect Backoff (with Jitter & Cap)
 * ========================================================================= */

static uint32_t k93_xorshift32(uint32_t *state) {
    uint32_t x = *state;
    if (x == 0) {
        x = 0x9E3779B9u;
    }
    x ^= (x << 13);
    x ^= (x >> 17);
    x ^= (x << 5);
    *state = x;
    return x;
}

void k93_backoff_init(K93BackoffState *st, double base_sec, double max_sec, double jitter_ratio) {
    if (!st) {
        return;
    }
    if (!(base_sec > 0.0) || isnan(base_sec) || isinf(base_sec)) {
        base_sec = 0.5;
    }
    if (!(max_sec >= base_sec) || isnan(max_sec) || isinf(max_sec)) {
        max_sec = base_sec * 60.0;
    }
    if (isnan(jitter_ratio) || jitter_ratio < 0.0) {
        jitter_ratio = 0.0;
    } else if (jitter_ratio > 1.0) {
        jitter_ratio = 1.0;
    }
    st->base_sec = base_sec;
    st->max_sec = max_sec;
    st->jitter_ratio = jitter_ratio;
    st->attempt = 0;
    st->rng_state = (uint32_t)getpid() ^ 0xA5A55A5Au;
    if (st->rng_state == 0) {
        st->rng_state = 0x9E3779B9u;
    }
}

void k93_backoff_reset(K93BackoffState *st) {
    if (!st) {
        return;
    }
    st->attempt = 0;
}

double k93_backoff_next_delay(K93BackoffState *st) {
    if (!st) {
        return 1.0;
    }
    uint32_t shift = (st->attempt < 30u) ? st->attempt : 30u;
    double mult = (double)(1u << shift);
    double raw = st->base_sec * mult;
    if (raw > st->max_sec || isnan(raw) || isinf(raw)) {
        raw = st->max_sec;
    }

    if (st->attempt < 30u) {
        st->attempt++;
    }

    double delay = raw;
    if (st->jitter_ratio > 0.0) {
        uint32_t r = k93_xorshift32(&st->rng_state);
        /* Map uint32_t uniformly onto [-1.0, +1.0]. */
        double unit = ((double)r / (double)UINT32_MAX) * 2.0 - 1.0;
        delay = raw * (1.0 + unit * st->jitter_ratio);
        if (delay < 0.0) {
            delay = 0.0;
        }
        if (delay > st->max_sec) {
            delay = st->max_sec;
        }
    }
    return delay;
}

/* =========================================================================
 * K93KioskController
 * ========================================================================= */

@interface K93KioskController () {
    BOOL _keepScreenAwake;
    BOOL _blackedOut;
    CGFloat _activeBrightness;

    BOOL _scheduleEnabled;
    NSInteger _dimStartHour;
    NSInteger _dimEndHour;
    CGFloat _dimBrightness;
    BOOL _currentlyDimmedBySchedule;

    BOOL _batteryMonitoringActive;
    float _minChargePercent;
    float _maxChargePercent;
    float _batteryPercent;
    UIDeviceBatteryState _batteryState;
    K93BatteryAlertState _batteryAlertState;

    double _startMediaTime;
    dispatch_source_t _brightnessTimer;
    dispatch_source_t _scheduleTimer;
}
@end

@implementation K93KioskController

+ (instancetype)sharedController {
    static K93KioskController *shared = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        shared = [[K93KioskController alloc] init];
    });
    return shared;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _keepScreenAwake = NO;
        _blackedOut = NO;
        _activeBrightness = [UIScreen mainScreen].brightness;
        if (_activeBrightness <= 0.05f || _activeBrightness > 1.0f) {
            _activeBrightness = 0.7f;
        }

        _scheduleEnabled = NO;
        _dimStartHour = 22;
        _dimEndHour = 7;
        _dimBrightness = 0.12f;
        _currentlyDimmedBySchedule = NO;

        _batteryMonitoringActive = NO;
        _minChargePercent = 30.0f;
        _maxChargePercent = 80.0f;
        _batteryPercent = -1.0f;
        _batteryState = UIDeviceBatteryStateUnknown;
        _batteryAlertState = K93BatteryAlertNormal;

        _startMediaTime = CACurrentMediaTime();
    }
    return self;
}

- (void)dealloc {
    [self cancelBrightnessTimer];
    [self disableScheduledDim];
    [self stopBatteryMonitoring];
}

- (BOOL)keepScreenAwake {
    return _keepScreenAwake;
}

- (void)setKeepScreenAwake:(BOOL)keepScreenAwake {
    _keepScreenAwake = keepScreenAwake;
    dispatch_block_t apply = ^{
        [UIApplication sharedApplication].idleTimerDisabled = keepScreenAwake;
    };
    if ([NSThread isMainThread]) {
        apply();
    } else {
        dispatch_async(dispatch_get_main_queue(), apply);
    }
}

- (BOOL)isBlackedOut {
    return _blackedOut;
}

- (CGFloat)activeBrightness {
    return _activeBrightness;
}

- (void)setActiveBrightness:(CGFloat)activeBrightness {
    if (activeBrightness < 0.0f) activeBrightness = 0.0f;
    if (activeBrightness > 1.0f) activeBrightness = 1.0f;
    _activeBrightness = activeBrightness;
}

- (void)cancelBrightnessTimer {
    if (_brightnessTimer) {
        dispatch_source_cancel(_brightnessTimer);
        _brightnessTimer = nil;
    }
}

- (void)setBrightness:(CGFloat)brightness animated:(BOOL)animated duration:(NSTimeInterval)duration {
    if (brightness < 0.0f) brightness = 0.0f;
    if (brightness > 1.0f) brightness = 1.0f;

    __weak typeof(self) weakSelf = self;
    dispatch_block_t work = ^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) {
            return;
        }
        [strongSelf cancelBrightnessTimer];

        if (!animated || duration <= 0.02) {
            [UIScreen mainScreen].brightness = brightness;
            return;
        }

        CGFloat startVal = [UIScreen mainScreen].brightness;
        double startTime = CACurrentMediaTime();
        double totalDur = duration;

        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        if (!timer) {
            [UIScreen mainScreen].brightness = brightness;
            return;
        }
        strongSelf->_brightnessTimer = timer;

        uint64_t intervalNs = (uint64_t)(NSEC_PER_SEC / 30ULL);
        dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 0), intervalNs, intervalNs / 4ULL);
        dispatch_source_set_event_handler(timer, ^{
            __strong typeof(weakSelf) s = weakSelf;
            if (!s) {
                return;
            }
            double elapsed = CACurrentMediaTime() - startTime;
            double t = (totalDur > 0.0) ? (elapsed / totalDur) : 1.0;
            if (t >= 1.0) {
                [UIScreen mainScreen].brightness = brightness;
                [s cancelBrightnessTimer];
                return;
            }
            /* Ease-out quad curve */
            double eased = 1.0 - (1.0 - t) * (1.0 - t);
            CGFloat val = startVal + (brightness - startVal) * (CGFloat)eased;
            [UIScreen mainScreen].brightness = val;
        });
        dispatch_resume(timer);
    };

    if ([NSThread isMainThread]) {
        work();
    } else {
        dispatch_async(dispatch_get_main_queue(), work);
    }
}

- (void)setBlackout:(BOOL)blackout animated:(BOOL)animated {
    __weak typeof(self) weakSelf = self;
    dispatch_block_t work = ^{
        __strong typeof(weakSelf) s = weakSelf;
        if (!s || s->_blackedOut == blackout) {
            return;
        }
        if (blackout) {
            CGFloat current = [UIScreen mainScreen].brightness;
            if (current > 0.05f && !s->_currentlyDimmedBySchedule) {
                s->_activeBrightness = current;
            }
            s->_blackedOut = YES;
            [s setBrightness:0.0f animated:animated duration:0.35];
        } else {
            s->_blackedOut = NO;
            CGFloat target = s->_currentlyDimmedBySchedule ? s->_dimBrightness : s->_activeBrightness;
            [s setBrightness:target animated:animated duration:0.35];
        }

        [[NSNotificationCenter defaultCenter] postNotificationName:K93KioskBlackoutDidChangeNotification
                                                            object:s
                                                          userInfo:@{ @"blackout": @(s->_blackedOut) }];
    };
    if ([NSThread isMainThread]) {
        work();
    } else {
        dispatch_async(dispatch_get_main_queue(), work);
    }
}

- (void)configureScheduledDimStartHour:(NSInteger)startHour
                               endHour:(NSInteger)endHour
                         dimBrightness:(CGFloat)dimBrightness {
    _dimStartHour = ((startHour % 24) + 24) % 24;
    _dimEndHour = ((endHour % 24) + 24) % 24;
    if (dimBrightness < 0.0f) dimBrightness = 0.0f;
    if (dimBrightness > 1.0f) dimBrightness = 1.0f;
    _dimBrightness = dimBrightness;
    _scheduleEnabled = YES;

    if (!_scheduleTimer) {
        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        if (timer) {
            _scheduleTimer = timer;
            uint64_t intervalNs = 60ULL * NSEC_PER_SEC;
            dispatch_source_set_timer(timer,
                                      dispatch_time(DISPATCH_TIME_NOW, (int64_t)intervalNs),
                                      intervalNs,
                                      5ULL * NSEC_PER_SEC);
            __weak typeof(self) weakSelf = self;
            dispatch_source_set_event_handler(timer, ^{
                [weakSelf evaluateScheduleNow];
            });
            dispatch_resume(timer);
        }
    }
    [self evaluateScheduleNow];
}

- (void)disableScheduledDim {
    _scheduleEnabled = NO;
    if (_scheduleTimer) {
        dispatch_source_cancel(_scheduleTimer);
        _scheduleTimer = nil;
    }
    if (_currentlyDimmedBySchedule) {
        _currentlyDimmedBySchedule = NO;
        if (!_blackedOut) {
            [self setBrightness:_activeBrightness animated:YES duration:0.35];
        }
    }
}

- (void)evaluateScheduleNow {
    if (!_scheduleEnabled) {
        return;
    }
    NSCalendar *cal = [NSCalendar currentCalendar];
    NSDateComponents *comps = [cal components:NSCalendarUnitHour fromDate:[NSDate date]];
    NSInteger hour = comps.hour;

    BOOL inWindow = NO;
    if (_dimStartHour == _dimEndHour) {
        inWindow = NO;
    } else if (_dimStartHour < _dimEndHour) {
        inWindow = (hour >= _dimStartHour && hour < _dimEndHour);
    } else {
        inWindow = (hour >= _dimStartHour || hour < _dimEndHour);
    }

    if (inWindow != _currentlyDimmedBySchedule) {
        _currentlyDimmedBySchedule = inWindow;
        if (!_blackedOut) {
            CGFloat target = inWindow ? _dimBrightness : _activeBrightness;
            [self setBrightness:target animated:YES duration:0.5];
        }
    }
}

/* =========================================================================
 * Battery Monitoring & Li-Po Window Alerts
 * ========================================================================= */

- (BOOL)isBatteryMonitoringActive {
    return _batteryMonitoringActive;
}

- (float)minChargePercent {
    return _minChargePercent;
}

- (void)setMinChargePercent:(float)minChargePercent {
    if (minChargePercent < 0.0f) minChargePercent = 0.0f;
    if (minChargePercent > 100.0f) minChargePercent = 100.0f;
    _minChargePercent = minChargePercent;
    if (_batteryMonitoringActive) {
        [self updateBatteryTelemetryAndAlert];
    }
}

- (float)maxChargePercent {
    return _maxChargePercent;
}

- (void)setMaxChargePercent:(float)maxChargePercent {
    if (maxChargePercent < 0.0f) maxChargePercent = 0.0f;
    if (maxChargePercent > 100.0f) maxChargePercent = 100.0f;
    _maxChargePercent = maxChargePercent;
    if (_batteryMonitoringActive) {
        [self updateBatteryTelemetryAndAlert];
    }
}

- (float)batteryPercent {
    if (_batteryMonitoringActive) {
        float lvl = [UIDevice currentDevice].batteryLevel;
        _batteryPercent = (lvl >= 0.0f) ? (lvl * 100.0f) : -1.0f;
    }
    return _batteryPercent;
}

- (UIDeviceBatteryState)batteryState {
    if (_batteryMonitoringActive) {
        _batteryState = [UIDevice currentDevice].batteryState;
    }
    return _batteryState;
}

- (K93BatteryAlertState)batteryAlertState {
    return _batteryAlertState;
}

- (void)startBatteryMonitoring {
    if (_batteryMonitoringActive) {
        return;
    }
    _batteryMonitoringActive = YES;
    [UIDevice currentDevice].batteryMonitoringEnabled = YES;

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self
           selector:@selector(onBatteryDidChange:)
               name:UIDeviceBatteryLevelDidChangeNotification
             object:nil];
    [nc addObserver:self
           selector:@selector(onBatteryDidChange:)
               name:UIDeviceBatteryStateDidChangeNotification
             object:nil];

    [self updateBatteryTelemetryAndAlert];
}

- (void)stopBatteryMonitoring {
    if (!_batteryMonitoringActive) {
        return;
    }
    _batteryMonitoringActive = NO;
    [[NSNotificationCenter defaultCenter] removeObserver:self
                                                    name:UIDeviceBatteryLevelDidChangeNotification
                                                  object:nil];
    [[NSNotificationCenter defaultCenter] removeObserver:self
                                                    name:UIDeviceBatteryStateDidChangeNotification
                                                  object:nil];
    [UIDevice currentDevice].batteryMonitoringEnabled = NO;
}

- (void)onBatteryDidChange:(NSNotification *)note {
    (void)note;
    [self updateBatteryTelemetryAndAlert];
}

- (void)updateBatteryTelemetryAndAlert {
    UIDevice *dev = [UIDevice currentDevice];
    float lvl = dev.batteryLevel;
    _batteryPercent = (lvl >= 0.0f) ? (lvl * 100.0f) : -1.0f;
    _batteryState = dev.batteryState;

    K93BatteryAlertState nextState = K93BatteryAlertNormal;
    if (_batteryPercent >= 0.0f) {
        BOOL charging = (_batteryState == UIDeviceBatteryStateCharging ||
                         _batteryState == UIDeviceBatteryStateFull);
        if (_batteryPercent <= _minChargePercent && !charging) {
            nextState = K93BatteryAlertLow;
        } else if (_batteryPercent >= _maxChargePercent && charging) {
            nextState = K93BatteryAlertHigh;
        }
    }

    if (nextState != _batteryAlertState) {
        _batteryAlertState = nextState;
        K93BatteryAlertHandler handler = self.batteryAlertHandler;
        if (handler) {
            handler(nextState, _batteryPercent, _batteryState);
        }
        [[NSNotificationCenter defaultCenter] postNotificationName:K93KioskBatteryAlertDidChangeNotification
                                                            object:self
                                                          userInfo:@{
                                                              @"alertState": @(nextState),
                                                              @"batteryPercent": @(_batteryPercent),
                                                              @"batteryState": @(_batteryState)
                                                          }];
    }
}

/* =========================================================================
 * Device, Network, and Uptime Telemetry
 * ========================================================================= */

+ (nullable NSString *)wifiIPv4Address {
    struct ifaddrs *addrs = NULL;
    if (getifaddrs(&addrs) != 0 || !addrs) {
        return nil;
    }

    NSString *en0IP = nil;
    NSString *fallbackIP = nil;

    for (struct ifaddrs *cur = addrs; cur != NULL; cur = cur->ifa_next) {
        if (!cur->ifa_addr || cur->ifa_addr->sa_family != AF_INET) {
            continue;
        }
        if ((cur->ifa_flags & IFF_UP) == 0 || (cur->ifa_flags & IFF_LOOPBACK) != 0) {
            continue;
        }
        if (!cur->ifa_name) {
            continue;
        }
        char ipbuf[INET_ADDRSTRLEN];
        struct sockaddr_in sin;
        memcpy(&sin, cur->ifa_addr, sizeof(sin));
        if (!inet_ntop(AF_INET, &sin.sin_addr, ipbuf, sizeof(ipbuf))) {
            continue;
        }
        if (strcmp(cur->ifa_name, "en0") == 0) {
            en0IP = [NSString stringWithUTF8String:ipbuf];
            break;
        } else if (!fallbackIP && strncmp(cur->ifa_name, "en", 2) == 0) {
            fallbackIP = [NSString stringWithUTF8String:ipbuf];
        }
    }

    freeifaddrs(addrs);
    return en0IP ? en0IP : fallbackIP;
}

+ (NSString *)deviceModelIdentifier {
    size_t sz = 0;
    if (sysctlbyname("hw.machine", NULL, &sz, NULL, 0) != 0 || sz == 0 || sz > 256) {
        return @"Unknown";
    }
    char buf[257];
    memset(buf, 0, sizeof(buf));
    if (sysctlbyname("hw.machine", buf, &sz, NULL, 0) != 0) {
        return @"Unknown";
    }
    buf[256] = '\0';
    NSString *s = [NSString stringWithUTF8String:buf];
    return s.length > 0 ? s : @"Unknown";
}

+ (NSString *)osVersionString {
    UIDevice *dev = [UIDevice currentDevice];
    NSString *name = dev.systemName.length > 0 ? dev.systemName : @"iOS";
    NSString *ver = dev.systemVersion.length > 0 ? dev.systemVersion : @"8.0";
    return [NSString stringWithFormat:@"%@ %@", name, ver];
}

+ (NSTimeInterval)systemUptimeSeconds {
    return [[NSProcessInfo processInfo] systemUptime];
}

- (NSTimeInterval)appUptimeSeconds {
    double elapsed = CACurrentMediaTime() - _startMediaTime;
    return (elapsed > 0.0) ? elapsed : 0.0;
}

@end
