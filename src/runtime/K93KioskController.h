#import <UIKit/UIKit.h>
#include <stdint.h>

NS_ASSUME_NONNULL_BEGIN

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Exponential reconnect backoff state with deterministic PRNG jitter and cap.
 * Safe for use in both C99 and Objective-C reconnection loops.
 */
typedef struct K93BackoffState {
    double   base_sec;
    double   max_sec;
    double   jitter_ratio;
    uint32_t attempt;
    uint32_t rng_state;
} K93BackoffState;

void   k93_backoff_init(K93BackoffState *st, double base_sec, double max_sec, double jitter_ratio);
void   k93_backoff_reset(K93BackoffState *st);
double k93_backoff_next_delay(K93BackoffState *st);

#ifdef __cplusplus
}
#endif

typedef NS_ENUM(NSInteger, K93BatteryAlertState) {
    K93BatteryAlertNormal = 0,
    K93BatteryAlertLow    = 1, /* Below minChargePercent (e.g. < 30%) */
    K93BatteryAlertHigh   = 2  /* Above maxChargePercent while charging/full (e.g. > 80% Li-Po guard) */
};

FOUNDATION_EXPORT NSString * const K93KioskBatteryAlertDidChangeNotification;
FOUNDATION_EXPORT NSString * const K93KioskBlackoutDidChangeNotification;

typedef void (^K93BatteryAlertHandler)(K93BatteryAlertState alertState,
                                       float batteryPercent,
                                       UIDeviceBatteryState chargingState);

@interface K93KioskController : NSObject

+ (instancetype)sharedController;

/* Idle timer guard (sets UIApplication.sharedApplication.idleTimerDisabled). */
@property (nonatomic, assign) BOOL keepScreenAwake;

/* Screen dimming & blackout controls. */
@property (nonatomic, assign, readonly, getter=isBlackedOut) BOOL blackedOut;
@property (nonatomic, assign) CGFloat activeBrightness;

- (void)setBrightness:(CGFloat)brightness animated:(BOOL)animated duration:(NSTimeInterval)duration;
- (void)setBlackout:(BOOL)blackout animated:(BOOL)animated;

/* Optional nightly/scheduled screen dim window (24-hour clock, supports wrap e.g. 22 -> 7). */
- (void)configureScheduledDimStartHour:(NSInteger)startHour
                               endHour:(NSInteger)endHour
                         dimBrightness:(CGFloat)dimBrightness;
- (void)disableScheduledDim;
- (void)evaluateScheduleNow;

/* Battery monitoring & configurable Li-Po health window (default 30%..80%). */
@property (nonatomic, assign, readonly, getter=isBatteryMonitoringActive) BOOL batteryMonitoringActive;
@property (nonatomic, assign) float minChargePercent;
@property (nonatomic, assign) float maxChargePercent;
@property (nonatomic, assign, readonly) float batteryPercent;
@property (nonatomic, assign, readonly) UIDeviceBatteryState batteryState;
@property (nonatomic, assign, readonly) K93BatteryAlertState batteryAlertState;
@property (nonatomic, copy, nullable) K93BatteryAlertHandler batteryAlertHandler;

- (void)startBatteryMonitoring;
- (void)stopBatteryMonitoring;

/* Device, network, and uptime telemetry helpers. */
+ (nullable NSString *)wifiIPv4Address;
+ (NSString *)deviceModelIdentifier;
+ (NSString *)osVersionString;
+ (NSTimeInterval)systemUptimeSeconds;
- (NSTimeInterval)appUptimeSeconds;

@end

NS_ASSUME_NONNULL_END
