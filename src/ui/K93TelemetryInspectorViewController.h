/*
 * K93TelemetryInspectorViewController.h
 * K93ApplianceKit v2.0.0 - iOS 8.4.1-Safe Live Telemetry & Postmortem Inspector
 *
 * Strictly zero UIAlertController, zero UIVisualEffectView, zero offscreen FBO drop shadows.
 * Features:
 *   - Postmortem Summary card (session stats, error/warn/memory counters, crash recovery alert,
 *     p50/p95/p99 FPS/RTT/Decode/RSS histogram metrics, and last-error callout)
 *   - Live searchable & filterable log stream (All / Warn+ / Errors Only / Perf / Net)
 *   - Session switcher for persisted rotating JSONL sessions
 *   - 1-tap Export JSONL Bundle (writes redacted postmortem bundle & presents share/summary)
 */

#import <UIKit/UIKit.h>
#import "K93Theme.h"
#import "runtime/K93TelemetryRecorder.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, K93TelemetryFilterMode) {
    K93TelemetryFilterModeAll        = 0,
    K93TelemetryFilterModeWarningsUp = 1,
    K93TelemetryFilterModeErrorsOnly = 2,
    K93TelemetryFilterModePerf       = 3,
    K93TelemetryFilterModeNetwork    = 4
};

@interface K93TelemetryInspectorViewController : UIViewController

@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, strong) K93TelemetryRecorder *recorder;
@property (nonatomic, assign) CGFloat topContentInset;

@property (nonatomic, assign) K93TelemetryFilterMode filterMode;
@property (nonatomic, assign) BOOL errorsOnly;       /* Convenience bridge to K93TelemetryFilterModeErrorsOnly */
@property (nonatomic, assign) BOOL liveAutoRefresh;  /* Default YES */
@property (nonatomic, copy, nullable) NSString *searchText;
@property (nonatomic, copy, nullable) NSString *lanEndpointHint; /* Optional e.g. "http://<ip>:<port>/api/telemetry/latest" */

/* Optional callback invoked after 1-tap Export JSONL Bundle completes. */
@property (nonatomic, copy, nullable) void (^onExportedBundle)(NSString * _Nullable bundlePath, NSError * _Nullable error);

@property (nonatomic, strong, readonly) UITableView *tableView;

- (instancetype)initWithRecorder:(nullable K93TelemetryRecorder *)recorder
                           theme:(nullable K93Theme *)theme;
- (instancetype)initWithTheme:(nullable K93Theme *)theme;

- (void)refreshTelemetry;
- (void)applyTheme:(K93Theme *)theme;

/* Programmatically triggers 1-tap Export JSONL Bundle; returns exported file path or nil on failure. */
- (nullable NSString *)triggerExportBundle;

@end

NS_ASSUME_NONNULL_END
