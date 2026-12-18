#!/usr/bin/env python3
"""
K93ApplianceKit v2.0.0 - CLI Appliance App Scaffolder

Generates a complete, warning-free (-Os -Wall -Wextra -Werror), immediately
buildable iPad 2 (iOS 8.4.1 / armv7) .app & .deb project referencing
make/k93kit.mk, with v2.0.0 Telemetry Flight Recorder and K93SecretStore
opt-in support.

Usage:
  python3 scripts/k93-new-app.py \
      --name K93Terminal \
      --pkg org.olekkut.k93terminal \
      --out /tmp/K93Terminal \
      --template shell|dashboard|terminal|kiosk \
      [--with-telemetry|--without-telemetry] \
      [--with-secret-store|--without-secret-store]
"""

import argparse
import math
import os
import re
import struct
import sys
import zlib
from pathlib import Path

TEMPLATES = ("shell", "dashboard", "terminal", "kiosk")

TEMPLATE_ACCENTS = {
    "shell":     ((44.0, 118.0, 142.0), (32.0, 88.0, 110.0)),
    "dashboard": ((42.0, 140.0, 158.0), (28.0, 104.0, 122.0)),
    "terminal":  ((46.0, 152.0, 112.0), (30.0, 114.0, 84.0)),
    "kiosk":     ((214.0, 118.0, 62.0), (176.0, 86.0, 44.0)),
}


def clamp(v: float, lo: float, hi: float) -> float:
    return lo if v < lo else (hi if v > hi else v)


def smoothstep(edge0: float, edge1: float, x: float) -> float:
    t = clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def lerp(a: float, b: float, t: float) -> float:
    return a + (b - a) * t


def blend(bg, fg, alpha: float):
    a = clamp(alpha, 0.0, 1.0)
    return (
        bg[0] * (1.0 - a) + fg[0] * a,
        bg[1] * (1.0 - a) + fg[1] * a,
        bg[2] * (1.0 - a) + fg[2] * a,
    )


def sdf_rounded_box(px: float, py: float, cx: float, cy: float, hw: float, hh: float, r: float) -> float:
    qx = abs(px - cx) - hw + r
    qy = abs(py - cy) - hh + r
    outside = math.hypot(max(qx, 0.0), max(qy, 0.0))
    inside = min(max(qx, qy), 0.0)
    return outside + inside - r


def png_chunk(chunk_type: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(chunk_type + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)


def render_app_icon(size: int, out_path: Path, template: str, ss: int = 3) -> None:
    acc_top, acc_bot = TEMPLATE_ACCENTS.get(template, TEMPLATE_ACCENTS["shell"])
    raw = bytearray()
    inv_size = 1.0 / size
    inv_ss = 1.0 / ss
    inv_ss2 = 1.0 / (ss * ss)
    offsets = [(i + 0.5) * inv_ss for i in range(ss)]

    for y in range(size):
        raw.append(0)
        for x in range(size):
            sr = sg = sb = 0.0
            for oy in offsets:
                v = (y + oy) * inv_size
                for ox in offsets:
                    u = (x + ox) * inv_size
                    col = (lerp(30.0, 18.0, v), lerp(46.0, 29.0, v), lerp(64.0, 42.0, v))
                    frame_d = abs(sdf_rounded_box(u, v, 0.5, 0.5, 0.43, 0.43, 0.09)) - 0.006
                    if frame_d < 0.01:
                        a = 1.0 - smoothstep(-0.003, 0.004, frame_d)
                        col = blend(col, (186.0, 208.0, 228.0), a * 0.28)
                    badge_d = sdf_rounded_box(u, v, 0.5, 0.5, 0.30, 0.30, 0.075)
                    if badge_d < 0.01:
                        a = 1.0 - smoothstep(-0.003, 0.004, badge_d)
                        t = clamp((v - 0.2) / 0.6, 0.0, 1.0)
                        bcol = (
                            lerp(acc_top[0], acc_bot[0], t),
                            lerp(acc_top[1], acc_bot[1], t),
                            lerp(acc_top[2], acc_bot[2], t),
                        )
                        col = blend(col, bcol, a)
                    inner_d = abs(sdf_rounded_box(u, v, 0.5, 0.5, 0.16, 0.16, 0.045)) - 0.016
                    if inner_d < 0.01:
                        a = 1.0 - smoothstep(-0.003, 0.004, inner_d)
                        col = blend(col, (246.0, 244.0, 238.0), a * 0.94)
                    sr += col[0]
                    sg += col[1]
                    sb += col[2]
            raw.append(int(clamp(round(sr * inv_ss2), 0, 255)))
            raw.append(int(clamp(round(sg * inv_ss2), 0, 255)))
            raw.append(int(clamp(round(sb * inv_ss2), 0, 255)))

    ihdr = struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=9)
    png = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) + png_chunk(b"IDAT", idat) + png_chunk(b"IEND", b"")
    out_path.write_bytes(png)


def portable_kit_dir_expr(kit_dir: Path, for_make: bool = True) -> str:
    """
    Convert paths under $HOME to $(HOME)/... (for Make) or ~/... (for Python) so
    generated projects never leak private absolute home paths.
    """
    home = Path.home().resolve()
    resolved = kit_dir.resolve()
    try:
        rel = resolved.relative_to(home)
        return f"$(HOME)/{rel.as_posix()}" if for_make else f"~/{rel.as_posix()}"
    except ValueError:
        return resolved.as_posix()


def validate_inputs(name: str, pkg: str, version: str = "1.0.0") -> None:
    if not re.match(r"^[A-Za-z][A-Za-z0-9_]{1,47}$", name):
        raise ValueError(
            f"Invalid --name {name!r}: must start with a letter and contain 2-48 ASCII letters/digits/underscores."
        )
    if not re.match(r"^[a-z0-9][a-z0-9.-]{2,95}$", pkg):
        raise ValueError(
            f"Invalid --pkg {pkg!r}: must be a valid Apple CFBundleIdentifier / Debian package id (lowercase letters, digits, '.', '-')."
        )
    if not re.match(r"^[0-9][A-Za-z0-9.~-]{0,31}$", version):
        raise ValueError(
            f"Invalid --version {version!r}: must start with a digit and contain only ASCII letters, digits, '.', '~', '-' (max 32 chars)."
        )


def make_makefile(
    name: str,
    pkg: str,
    version: str,
    template: str,
    kit_dir_make: str,
    with_telemetry: bool = True,
    with_secret_store: bool = True,
    with_discovery: bool = False,
) -> str:
    use_gles2 = 1 if template == "terminal" else 0
    use_vterm = 1 if template == "terminal" else 0
    use_tel = 1 if with_telemetry else 0
    use_sec = 1 if with_secret_store else 0
    use_disc = 1 if with_discovery else 0
    return f"""# {name} - Built with K93ApplianceKit v2.0.0 ({template} template)
# Target: Apple iPad 2 (iPad2,4, armv7, iOS 8.4.1)

K93_APP_NAME         := {name}
K93_APP_PKG          := {pkg}
K93_APP_VERSION      := {version}
K93_KIT_DIR          ?= {kit_dir_make}

K93_USE_MBEDTLS      := 1
K93_USE_TELEMETRY    := {use_tel}
K93_USE_SECRET_STORE := {use_sec}
K93_USE_DISCOVERY    := {use_disc}
K93_USE_GLES2        := {use_gles2}
K93_USE_VIDEOTOOLBOX := 0
K93_USE_AUDIO_MIDI   := 0
K93_USE_VTERM        := {use_vterm}
K93_USE_MD4C         := 1
K93_USE_YYJSON       := 1
K93_USE_MINIZ        := 1

include $(K93_KIT_DIR)/make/k93kit.mk
"""


def make_main_m(name: str) -> str:
    return f"""#import <UIKit/UIKit.h>
#import "{name}AppDelegate.h"
#import "{name}SelfTest.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char *argv[]) {{
    @autoreleasepool {{
        for (int i = 1; i < argc; i++) {{
            if (strcmp(argv[i], "--self-test") == 0) {{
                int rc = [{name}SelfTest runSelfTests];
                fflush(stdout);
                fflush(stderr);
                return rc;
            }}
        }}
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([{name}AppDelegate class]));
    }}
}}
"""


def make_app_delegate_h(name: str) -> str:
    return f"""#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@interface {name}AppDelegate : UIResponder <UIApplicationDelegate>
@property (nonatomic, strong, nullable) UIWindow *window;
@end

NS_ASSUME_NONNULL_END
"""


def make_app_delegate_m(name: str, version: str, template: str, with_telemetry: bool = True) -> str:
    tel_boot = ""
    tel_bg = ""
    tel_term = ""
    if with_telemetry:
        tel_boot = f"""
    K93TelemetryRecorder *telemetry =
        [K93TelemetryRecorder configureSharedRecorderWithAppName:@"{name}"
                                                      appVersion:@"{version}"
                                                   baseDirectory:nil];
    [telemetry installCrashAndExceptionHandlers];
    [telemetry startObservingMemoryAndLifecycle];
    [telemetry startSessionWithMetadata:@{{
        @"template": @"{template}",
        @"kit": @K93_APPLIANCE_KIT_VERSION_STRING
    }}];
"""
        tel_bg = """    [[K93TelemetryRecorder sharedRecorder] flush];
"""
        tel_term = """
- (void)applicationWillTerminate:(UIApplication *)application {
    (void)application;
    [[K93TelemetryRecorder sharedRecorder] endSessionWithReason:@"terminate" metadata:nil];
}
"""
    return f"""#import "{name}AppDelegate.h"
#import "{name}RootViewController.h"
#import <K93ApplianceKit.h>

@implementation {name}AppDelegate

- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)launchOptions {{
    (void)application;
    (void)launchOptions;

    [[K93MemoryCoordinator sharedCoordinator] startObserving];
    K93Theme *theme = [K93Theme currentTheme];
    [K93GlassAssetFactory prebakeAssetsForTheme:theme];
{tel_boot}
    self.window = [[UIWindow alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
    self.window.backgroundColor = theme.canvasColor;
    self.window.rootViewController = [[{name}RootViewController alloc] init];
    [self.window makeKeyAndVisible];
    return YES;
}}

- (void)applicationDidEnterBackground:(UIApplication *)application {{
    (void)application;
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    if (!mc.isObserving) {{
        [mc notifyDidEnterBackground];
    }}
{tel_bg}}}

- (void)applicationDidReceiveMemoryWarning:(UIApplication *)application {{
    (void)application;
    K93MemoryCoordinator *mc = [K93MemoryCoordinator sharedCoordinator];
    if (!mc.isObserving) {{
        [mc handleDidReceiveMemoryWarning];
    }}
}}
{tel_term}
@end
"""


def make_root_vc_h(name: str) -> str:
    return f"""#import <UIKit/UIKit.h>
#import "ui/K93ApplianceShellViewController.h"

NS_ASSUME_NONNULL_BEGIN

@interface {name}RootViewController : K93ApplianceShellViewController
- (instancetype)init;
@end

NS_ASSUME_NONNULL_END
"""


def make_root_vc_m_shell(name: str, version: str, with_telemetry: bool = True) -> str:
    tel_setup = ""
    tel_tab = ""
    if with_telemetry:
        tel_setup = """
    K93TelemetryInspectorViewController *telemetryVC =
        [[K93TelemetryInspectorViewController alloc] initWithRecorder:[K93TelemetryRecorder sharedRecorder]
                                                                theme:theme];
    telemetryVC.topContentInset = 76.0f;
"""
        tel_tab = '        [K93ShellTabItem itemWithTitle:@"Telemetry" iconName:@"list" viewController:telemetryVC],\n'
    return f"""#import "{name}RootViewController.h"
#import "{name}SelfTest.h"
#import <K93ApplianceKit.h>

@interface {name}OverviewViewController : UIViewController
@property (nonatomic, strong) K93RichTextView *richTextView;
@end

@implementation {name}OverviewViewController

- (void)viewDidLoad {{
    [super viewDidLoad];
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;

    self.richTextView = [[K93RichTextView alloc] initWithFrame:self.view.bounds theme:theme];
    self.richTextView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.richTextView.contentInsets = UIEdgeInsetsMake(72.0f, 20.0f, 24.0f, 20.0f);
    self.richTextView.markdownText =
        @"# {name}\\n\\n"
        @"Built with **K93ApplianceKit v2.0.0** for Apple iPad 2 (iOS 8.4.1 / armv7).\\n\\n"
        @"## Appliance Guarantees\\n"
        @"- Native specular overlay sheets, clipped card frost, and CoreText Markdown\\n"
        @"- 60-FPS 9-slice specular glass shell with 32 KB VRAM budget\\n"
        @"- Mbed TLS 3.6.8 TLS 1.3 keep-alive pool, session resumption, and STARTTLS\\n"
        @"- Deep postmortem JSONL telemetry flight recorder & K93SecretStore encrypted vault\\n"
        @"- 3-tier Jetsam survival coordinator targeting < 25 MB RSS\\n\\n"
        @"```sh\\n"
        @"make deb\\n"
        @"```\\n";
    [self.view addSubview:self.richTextView];

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(handleThemeDidChange:)
                                                 name:K93ThemeDidChangeNotification
                                               object:nil];
}}

- (void)dealloc {{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}}

- (void)handleThemeDidChange:(NSNotification *)note {{
    (void)note;
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;
    [self.richTextView applyTheme:theme];
}}

@end

@implementation {name}RootViewController

- (instancetype)init {{
    K93Theme *theme = [K93Theme currentTheme];

    {name}OverviewViewController *overviewVC = [[{name}OverviewViewController alloc] init];
{tel_setup}
    K93DiagnosticsViewController *diagVC = [[K93DiagnosticsViewController alloc] initWithTheme:theme];
    diagVC.appDisplayName = @"{name}";
    diagVC.appVersionString = @"{version}";
    diagVC.topContentInset = 76.0f;
    __weak typeof(diagVC) weakDiag = diagVC;
    diagVC.onRunSelfTest = ^(K93DiagnosticsViewController *controller) {{
        int rc = [{name}SelfTest runSelfTests];
        NSString *msg = (rc == 0) ? @"All appliance self-tests passed." : @"One or more self-tests failed.";
        [K93AlertSheetController presentNoticeFrom:controller
                                             title:@"Self-Test Result"
                                           message:msg
                                           okTitle:@"OK"
                                             theme:[K93Theme currentTheme]
                                        completion:nil];
        [weakDiag refreshMetrics];
    }};

    NSArray<K93ShellTabItem *> *tabs = @[
        [K93ShellTabItem itemWithTitle:@"Overview" iconName:@"home" viewController:overviewVC],
{tel_tab}        [K93ShellTabItem itemWithTitle:@"Diagnostics" iconName:@"diagnostics" viewController:diagVC]
    ];

    self = [super initWithItems:tabs theme:theme];
    if (self) {{
        self.leftStatusText = @"{name}";
        self.leftStatusIconName = @"spark";
        __weak typeof(self) weakSelf = self;
        K93ShellActionItem *themeAction =
            [K93ShellActionItem circleActionWithIconName:@"theme"
                                      accessibilityLabel:@"Switch Theme"
                                                 handler:^(UIView *anchorView) {{
            [weakSelf presentThemeMenuFromView:anchorView];
        }}];
        self.rightActionItems = @[themeAction];
    }}
    return self;
}}

- (void)presentThemeMenuFromView:(UIView *)anchorView {{
    K93Theme *cur = [K93Theme currentTheme];
    NSMutableArray<K93MenuAction *> *actions = [NSMutableArray array];
    __weak typeof(self) weakSelf = self;
    for (K93Theme *t in [K93Theme allThemes]) {{
        K93ThemeMode targetMode = t.mode;
        NSString *label = t.displayName;
        K93MenuAction *act = [K93MenuAction actionWithTitle:label
                                                   subtitle:nil
                                                 detailText:nil
                                                   iconName:@"theme"
                                                      style:K93MenuActionStyleDefault
                                                    checked:(targetMode == cur.mode)
                                                    handler:^{{
            [K93Theme setSavedThemeMode:targetMode];
            [weakSelf showToast:[NSString stringWithFormat:@"Theme: %@", label] iconName:@"theme"];
        }}];
        [actions addObject:act];
    }}
    [actions addObject:[K93MenuAction cancelActionWithTitle:@"Close" handler:nil]];
    [K93MenuSheetController presentMenuFrom:self
                                      title:@"Appearance"
                                    message:nil
                                    actions:actions
                                 sourceView:anchorView
                                 sourceRect:anchorView.bounds
                                      theme:cur];
}}

@end
"""


def make_root_vc_m_dashboard(name: str, version: str, with_telemetry: bool = True) -> str:
    tel_setup = ""
    tel_tab = ""
    if with_telemetry:
        tel_setup = """
    K93TelemetryInspectorViewController *telemetryVC =
        [[K93TelemetryInspectorViewController alloc] initWithRecorder:[K93TelemetryRecorder sharedRecorder]
                                                                theme:theme];
    telemetryVC.topContentInset = 76.0f;
"""
        tel_tab = '        [K93ShellTabItem itemWithTitle:@"Telemetry" iconName:@"list" viewController:telemetryVC],\n'
    return f"""#import "{name}RootViewController.h"
#import "{name}SelfTest.h"
#import <K93ApplianceKit.h>

@interface {name}DashboardViewController : UIViewController
@property (nonatomic, strong) K93DashboardGridView *gridView;
@property (nonatomic, strong) K93MetricTileView *rssTile;
@property (nonatomic, strong) K93MetricTileView *wifiTile;
@property (nonatomic, strong) K93MetricTileView *uptimeTile;
@property (nonatomic, strong) K93SparklineView *rssSparkline;
@property (nonatomic, strong) K93ArcGaugeView *budgetGauge;
@property (nonatomic, strong, nullable) dispatch_source_t pollTimer;
@end

@implementation {name}DashboardViewController

- (void)viewDidLoad {{
    [super viewDidLoad];
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;

    self.gridView = [[K93DashboardGridView alloc] initWithFrame:self.view.bounds theme:theme];
    self.gridView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.gridView.gridInsets = UIEdgeInsetsMake(72.0f, 16.0f, 16.0f, 16.0f);

    self.rssTile = [[K93MetricTileView alloc] initWithTitle:@"Resident RAM" iconName:@"memory" theme:theme];
    self.rssTile.unitText = @"MB";
    [self.gridView addTileView:self.rssTile span:K93GridSpanMake(0, 0, 4, 2)];

    self.wifiTile = [[K93MetricTileView alloc] initWithTitle:@"Wi-Fi LAN IP" iconName:@"wifi" theme:theme];
    [self.gridView addTileView:self.wifiTile span:K93GridSpanMake(4, 0, 4, 2)];

    self.uptimeTile = [[K93MetricTileView alloc] initWithTitle:@"App Uptime" iconName:@"cpu" theme:theme];
    self.uptimeTile.unitText = @"sec";
    [self.gridView addTileView:self.uptimeTile span:K93GridSpanMake(8, 0, 4, 2)];

    self.rssSparkline = [[K93SparklineView alloc] initWithTitle:@"RSS Telemetry (120 Samples)" capacity:120 theme:theme];
    self.rssSparkline.unitText = @"MB";
    [self.gridView addTileView:self.rssSparkline span:K93GridSpanMake(0, 2, 8, 4)];

    self.budgetGauge = [[K93ArcGaugeView alloc] initWithTitle:@"RAM Budget" theme:theme];
    self.budgetGauge.warningThreshold = 0.70;
    self.budgetGauge.dangerThreshold = 0.85;
    [self.gridView addTileView:self.budgetGauge span:K93GridSpanMake(8, 2, 4, 4)];

    [self.view addSubview:self.gridView];
    [self refreshTelemetry];

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(handleThemeDidChange:)
                                                 name:K93ThemeDidChangeNotification
                                               object:nil];
}}

- (void)viewDidAppear:(BOOL)animated {{
    [super viewDidAppear:animated];
    [self startPolling];
}}

- (void)viewWillDisappear:(BOOL)animated {{
    [super viewWillDisappear:animated];
    [self stopPolling];
}}

- (void)dealloc {{
    [self stopPolling];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}}

- (void)startPolling {{
    if (self.pollTimer != nil) {{
        return;
    }}
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    if (!timer) {{
        return;
    }}
    uint64_t intervalNs = 2ULL * NSEC_PER_SEC;
    dispatch_source_set_timer(timer,
                              dispatch_time(DISPATCH_TIME_NOW, (int64_t)intervalNs),
                              intervalNs,
                              NSEC_PER_SEC / 4ULL);
    __weak typeof(self) weakSelf = self;
    dispatch_source_set_event_handler(timer, ^{{
        [weakSelf refreshTelemetry];
    }});
    self.pollTimer = timer;
    dispatch_resume(timer);
}}

- (void)stopPolling {{
    if (self.pollTimer != nil) {{
        dispatch_source_cancel(self.pollTimer);
        self.pollTimer = nil;
    }}
}}

- (void)refreshTelemetry {{
    K93MemoryCoordinator *mem = [K93MemoryCoordinator sharedCoordinator];
    double rssMB = (double)[mem currentRSSBytes] / (1024.0 * 1024.0);
    double budgetMB = (double)(mem.rssBudgetBytes > 0 ? mem.rssBudgetBytes : (30ULL * 1024ULL * 1024ULL)) / (1024.0 * 1024.0);
    double ratio = (budgetMB > 0.0) ? (rssMB / budgetMB) : 0.0;
    if (ratio > 1.0) {{
        ratio = 1.0;
    }}

    self.rssTile.valueText = [NSString stringWithFormat:@"%.1f", rssMB];
    self.rssTile.deltaText = (ratio < 0.70) ? @"Nominal" : @"Elevated";
    self.rssTile.deltaLevel = (ratio < 0.70) ? K93SemanticLevelSuccess : K93SemanticLevelWarning;

    NSString *ip = [K93KioskController wifiIPv4Address];
    self.wifiTile.valueText = (ip != nil && ip.length > 0) ? ip : @"Offline";
    self.wifiTile.deltaText = (ip != nil) ? @"en0" : @"No LAN";
    self.wifiTile.deltaLevel = (ip != nil) ? K93SemanticLevelInfo : K93SemanticLevelNeutral;

    NSTimeInterval up = [[K93KioskController sharedController] appUptimeSeconds];
    self.uptimeTile.valueText = [NSString stringWithFormat:@"%.0f", up];

    [self.rssSparkline appendSample:rssMB];
    self.rssSparkline.valueText = [NSString stringWithFormat:@"%.1f", rssMB];

    [self.budgetGauge setValue:ratio animated:NO];
    self.budgetGauge.valueText = [NSString stringWithFormat:@"%.0f%%", ratio * 100.0];
    self.budgetGauge.subtitleText = [NSString stringWithFormat:@"of %.0f MB", budgetMB];
}}

- (void)handleThemeDidChange:(NSNotification *)note {{
    (void)note;
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;
    [self.gridView applyTheme:theme];
}}

@end

@implementation {name}RootViewController

- (instancetype)init {{
    K93Theme *theme = [K93Theme currentTheme];

    {name}DashboardViewController *dashVC = [[{name}DashboardViewController alloc] init];
{tel_setup}
    K93DiagnosticsViewController *diagVC = [[K93DiagnosticsViewController alloc] initWithTheme:theme];
    diagVC.appDisplayName = @"{name}";
    diagVC.appVersionString = @"{version}";
    diagVC.topContentInset = 76.0f;
    diagVC.onRunSelfTest = ^(K93DiagnosticsViewController *controller) {{
        int rc = [{name}SelfTest runSelfTests];
        [K93AlertSheetController presentNoticeFrom:controller
                                             title:@"Self-Test Result"
                                           message:(rc == 0) ? @"All dashboard self-tests passed." : @"Self-test failure."
                                           okTitle:@"OK"
                                             theme:[K93Theme currentTheme]
                                        completion:nil];
    }};

    NSArray<K93ShellTabItem *> *tabs = @[
        [K93ShellTabItem itemWithTitle:@"Dashboard" iconName:@"dashboard" viewController:dashVC],
{tel_tab}        [K93ShellTabItem itemWithTitle:@"Diagnostics" iconName:@"diagnostics" viewController:diagVC]
    ];

    self = [super initWithItems:tabs theme:theme];
    if (self) {{
        self.leftStatusText = @"{name}";
        self.leftStatusIconName = @"dashboard";
        __weak typeof(dashVC) weakDash = dashVC;
        __weak typeof(self) weakSelf = self;
        K93ShellActionItem *refreshItem =
            [K93ShellActionItem circleActionWithIconName:@"refresh"
                                      accessibilityLabel:@"Refresh Telemetry"
                                                 handler:^(UIView *anchorView) {{
            (void)anchorView;
            [weakDash refreshTelemetry];
            [weakSelf showToast:@"Telemetry refreshed" iconName:@"refresh"];
        }}];
        self.rightActionItems = @[refreshItem];
    }}
    return self;
}}

@end
"""


def make_root_vc_m_terminal(name: str, version: str, with_telemetry: bool = True) -> str:
    tel_setup = ""
    tel_tab = ""
    if with_telemetry:
        tel_setup = """
    K93TelemetryInspectorViewController *telemetryVC =
        [[K93TelemetryInspectorViewController alloc] initWithRecorder:[K93TelemetryRecorder sharedRecorder]
                                                                theme:theme];
    telemetryVC.topContentInset = 76.0f;
"""
        tel_tab = '        [K93ShellTabItem itemWithTitle:@"Telemetry" iconName:@"list" viewController:telemetryVC],\n'
    return f"""#import "{name}RootViewController.h"
#import "{name}SelfTest.h"
#import <K93ApplianceKit.h>

@interface {name}TerminalViewController : UIViewController
@property (nonatomic, strong) K93GLESTerminalView *terminalView;
@property (nonatomic, strong) K93KeyboardAccessoryBar *accessoryBar;
@end

@implementation {name}TerminalViewController

- (void)viewDidLoad {{
    [super viewDidLoad];
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;

    CGRect bounds = self.view.bounds;
    CGFloat topInset = 76.0f;
    CGRect termFrame = CGRectMake(0.0f, topInset, MAX(120.0f, bounds.size.width), MAX(120.0f, bounds.size.height - topInset));
    self.terminalView = [[K93GLESTerminalView alloc] initWithFrame:termFrame
                                                              rows:36
                                                              cols:100
                                                   scrollbackLines:1000];
    self.accessoryBar = [[K93KeyboardAccessoryBar alloc] initWithPreset:K93KeyboardBarPresetTerminal theme:theme];
    self.terminalView.accessoryBar = self.accessoryBar;

    __weak typeof(self.terminalView) weakTerm = self.terminalView;
    self.terminalView.onUserInput = ^(NSData *bytes) {{
        [weakTerm feedData:bytes];
    }};

    [self applyTerminalPaletteForTheme:theme];
    [self.view addSubview:self.terminalView];

    [self.terminalView feedUTF8String:
        @"\\x1b[1;36m{name}\\x1b[0m (K93ApplianceKit v2.0.0 GLES2 + libvterm)\\r\\n"
        @"\\x1b[32mReady on iPad 2 (armv7 / PowerVR SGX543MP2)\\x1b[0m\\r\\n"
        @"Local echo active. Wire K93TLSStream or libssh to onUserInput.\\r\\n"
        @"$ "];

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(handleThemeDidChange:)
                                                 name:K93ThemeDidChangeNotification
                                               object:nil];
}}

- (void)viewDidLayoutSubviews {{
    [super viewDidLayoutSubviews];
    CGRect bounds = self.view.bounds;
    CGFloat topInset = 76.0f;
    self.terminalView.frame = CGRectMake(0.0f,
                                         topInset,
                                         MAX(120.0f, bounds.size.width),
                                         MAX(120.0f, bounds.size.height - topInset));
}}

- (void)viewDidAppear:(BOOL)animated {{
    [super viewDidAppear:animated];
    [self.terminalView startRendering];
}}

- (void)viewWillDisappear:(BOOL)animated {{
    [super viewWillDisappear:animated];
    [self.terminalView pauseRendering];
}}

- (void)dealloc {{
    [self.terminalView pauseRendering];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}}

- (void)applyTerminalPaletteForTheme:(K93Theme *)theme {{
    if (theme.isDark) {{
        [self.terminalView applyThemeForegroundRGBA:0xE6EDF3FFu
                                     backgroundRGBA:0x0E141BFFu
                                         cursorRGBA:0x66D9B8FFu];
    }} else {{
        [self.terminalView applyThemeForegroundRGBA:0x1C242EFFu
                                     backgroundRGBA:0xF7F5F0FFu
                                         cursorRGBA:0x2B7288FFu];
    }}
}}

- (void)handleThemeDidChange:(NSNotification *)note {{
    (void)note;
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;
    [self.accessoryBar applyTheme:theme];
    [self applyTerminalPaletteForTheme:theme];
}}

@end

@implementation {name}RootViewController

- (instancetype)init {{
    K93Theme *theme = [K93Theme currentTheme];

    {name}TerminalViewController *termVC = [[{name}TerminalViewController alloc] init];
{tel_setup}
    K93DiagnosticsViewController *diagVC = [[K93DiagnosticsViewController alloc] initWithTheme:theme];
    diagVC.appDisplayName = @"{name}";
    diagVC.appVersionString = @"{version}";
    diagVC.topContentInset = 76.0f;
    diagVC.onRunSelfTest = ^(K93DiagnosticsViewController *controller) {{
        int rc = [{name}SelfTest runSelfTests];
        [K93AlertSheetController presentNoticeFrom:controller
                                             title:@"Self-Test Result"
                                           message:(rc == 0) ? @"All terminal self-tests passed." : @"Self-test failure."
                                           okTitle:@"OK"
                                             theme:[K93Theme currentTheme]
                                        completion:nil];
    }};

    NSArray<K93ShellTabItem *> *tabs = @[
        [K93ShellTabItem itemWithTitle:@"Terminal" iconName:@"terminal" viewController:termVC],
{tel_tab}        [K93ShellTabItem itemWithTitle:@"Diagnostics" iconName:@"diagnostics" viewController:diagVC]
    ];

    self = [super initWithItems:tabs theme:theme];
    if (self) {{
        self.leftStatusText = @"{name}";
        self.leftStatusIconName = @"terminal";
        __weak typeof(termVC) weakTermVC = termVC;
        K93ShellActionItem *kbdAction =
            [K93ShellActionItem circleActionWithIconName:@"keyboard"
                                      accessibilityLabel:@"Toggle Keyboard"
                                                 handler:^(UIView *anchorView) {{
            (void)anchorView;
            if ([weakTermVC.terminalView isFirstResponder]) {{
                [weakTermVC.terminalView resignFirstResponder];
            }} else {{
                [weakTermVC.terminalView becomeFirstResponder];
            }}
        }}];
        self.rightActionItems = @[kbdAction];
    }}
    return self;
}}

@end
"""


def make_root_vc_m_kiosk(name: str, version: str, with_telemetry: bool = True) -> str:
    tel_setup = ""
    tel_tab = ""
    if with_telemetry:
        tel_setup = """
    K93TelemetryInspectorViewController *telemetryVC =
        [[K93TelemetryInspectorViewController alloc] initWithRecorder:[K93TelemetryRecorder sharedRecorder]
                                                                theme:theme];
    telemetryVC.topContentInset = 76.0f;
"""
        tel_tab = '        [K93ShellTabItem itemWithTitle:@"Telemetry" iconName:@"list" viewController:telemetryVC],\n'
    return f"""#import "{name}RootViewController.h"
#import "{name}SelfTest.h"
#import <K93ApplianceKit.h>

@interface {name}KioskWallViewController : UIViewController
@property (nonatomic, strong) K93DashboardGridView *gridView;
@property (nonatomic, strong) K93MetricTileView *batteryTile;
@property (nonatomic, strong) K93MetricTileView *networkTile;
@property (nonatomic, strong) K93MetricTileView *deviceTile;
@property (nonatomic, strong) K93ArcGaugeView *batteryGauge;
@property (nonatomic, strong, nullable) dispatch_source_t refreshTimer;
@end

@implementation {name}KioskWallViewController

- (void)viewDidLoad {{
    [super viewDidLoad];
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;

    K93KioskController *kiosk = [K93KioskController sharedController];
    kiosk.keepScreenAwake = YES;
    kiosk.minChargePercent = 30.0f;
    kiosk.maxChargePercent = 80.0f;
    [kiosk startBatteryMonitoring];

    self.gridView = [[K93DashboardGridView alloc] initWithFrame:self.view.bounds theme:theme];
    self.gridView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.gridView.gridInsets = UIEdgeInsetsMake(72.0f, 16.0f, 16.0f, 16.0f);

    self.batteryTile = [[K93MetricTileView alloc] initWithTitle:@"Li-Po Charge" iconName:@"battery" theme:theme];
    self.batteryTile.unitText = @"%";
    [self.gridView addTileView:self.batteryTile span:K93GridSpanMake(0, 0, 4, 3)];

    self.networkTile = [[K93MetricTileView alloc] initWithTitle:@"Wi-Fi Endpoint" iconName:@"wifi" theme:theme];
    [self.gridView addTileView:self.networkTile span:K93GridSpanMake(4, 0, 4, 3)];

    self.deviceTile = [[K93MetricTileView alloc] initWithTitle:@"Hardware" iconName:@"cpu" theme:theme];
    [self.gridView addTileView:self.deviceTile span:K93GridSpanMake(8, 0, 4, 3)];

    self.batteryGauge = [[K93ArcGaugeView alloc] initWithTitle:@"Charge Window (30-80%)" theme:theme];
    self.batteryGauge.warningThreshold = 0.80;
    self.batteryGauge.dangerThreshold = 0.92;
    [self.gridView addTileView:self.batteryGauge span:K93GridSpanMake(0, 3, 12, 4)];

    [self.view addSubview:self.gridView];
    [self refreshWall];

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(handleThemeDidChange:)
                                                 name:K93ThemeDidChangeNotification
                                               object:nil];
}}

- (void)viewDidAppear:(BOOL)animated {{
    [super viewDidAppear:animated];
    if (self.refreshTimer == nil) {{
        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        if (timer) {{
            uint64_t intervalNs = 5ULL * NSEC_PER_SEC;
            dispatch_source_set_timer(timer,
                                      dispatch_time(DISPATCH_TIME_NOW, (int64_t)intervalNs),
                                      intervalNs,
                                      NSEC_PER_SEC / 2ULL);
            __weak typeof(self) weakSelf = self;
            dispatch_source_set_event_handler(timer, ^{{
                [weakSelf refreshWall];
            }});
            self.refreshTimer = timer;
            dispatch_resume(timer);
        }}
    }}
}}

- (void)viewWillDisappear:(BOOL)animated {{
    [super viewWillDisappear:animated];
    if (self.refreshTimer != nil) {{
        dispatch_source_cancel(self.refreshTimer);
        self.refreshTimer = nil;
    }}
}}

- (void)dealloc {{
    if (self.refreshTimer != nil) {{
        dispatch_source_cancel(self.refreshTimer);
        self.refreshTimer = nil;
    }}
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}}

- (void)refreshWall {{
    K93KioskController *kiosk = [K93KioskController sharedController];
    float pct = kiosk.batteryPercent;
    if (pct < 0.0f) {{
        self.batteryTile.valueText = @"N/A";
        [self.batteryGauge setValue:0.0 animated:NO];
        self.batteryGauge.valueText = @"N/A";
    }} else {{
        self.batteryTile.valueText = [NSString stringWithFormat:@"%.0f", pct];
        [self.batteryGauge setValue:(double)(pct / 100.0f) animated:NO];
        self.batteryGauge.valueText = [NSString stringWithFormat:@"%.0f%%", pct];
    }}

    K93BatteryAlertState alert = kiosk.batteryAlertState;
    if (alert == K93BatteryAlertHigh) {{
        self.batteryTile.deltaText = @"Unplug (>80%)";
        self.batteryTile.deltaLevel = K93SemanticLevelWarning;
    }} else if (alert == K93BatteryAlertLow) {{
        self.batteryTile.deltaText = @"Low (<30%)";
        self.batteryTile.deltaLevel = K93SemanticLevelDanger;
    }} else {{
        self.batteryTile.deltaText = @"Healthy";
        self.batteryTile.deltaLevel = K93SemanticLevelSuccess;
    }}

    NSString *ip = [K93KioskController wifiIPv4Address];
    self.networkTile.valueText = (ip != nil && ip.length > 0) ? ip : @"Offline";
    self.networkTile.deltaText = (ip != nil) ? @"24/7 LAN" : @"Reconnecting";
    self.networkTile.deltaLevel = (ip != nil) ? K93SemanticLevelSuccess : K93SemanticLevelWarning;

    self.deviceTile.valueText = [K93KioskController deviceModelIdentifier];
    self.deviceTile.deltaText = [K93KioskController osVersionString];
    self.deviceTile.deltaLevel = K93SemanticLevelInfo;
}}

- (void)handleThemeDidChange:(NSNotification *)note {{
    (void)note;
    K93Theme *theme = [K93Theme currentTheme];
    self.view.backgroundColor = theme.canvasColor;
    [self.gridView applyTheme:theme];
}}

@end

@implementation {name}RootViewController

- (instancetype)init {{
    K93Theme *theme = [K93Theme currentTheme];

    {name}KioskWallViewController *wallVC = [[{name}KioskWallViewController alloc] init];
{tel_setup}
    K93DiagnosticsViewController *diagVC = [[K93DiagnosticsViewController alloc] initWithTheme:theme];
    diagVC.appDisplayName = @"{name}";
    diagVC.appVersionString = @"{version}";
    diagVC.topContentInset = 76.0f;
    diagVC.onRunSelfTest = ^(K93DiagnosticsViewController *controller) {{
        int rc = [{name}SelfTest runSelfTests];
        [K93AlertSheetController presentNoticeFrom:controller
                                             title:@"Self-Test Result"
                                           message:(rc == 0) ? @"All kiosk self-tests passed." : @"Self-test failure."
                                           okTitle:@"OK"
                                             theme:[K93Theme currentTheme]
                                        completion:nil];
    }};

    NSArray<K93ShellTabItem *> *tabs = @[
        [K93ShellTabItem itemWithTitle:@"Kiosk" iconName:@"fullscreen" viewController:wallVC],
{tel_tab}        [K93ShellTabItem itemWithTitle:@"Diagnostics" iconName:@"diagnostics" viewController:diagVC]
    ];

    self = [super initWithItems:tabs theme:theme];
    if (self) {{
        self.leftStatusText = @"{name}";
        self.leftStatusIconName = @"battery";
        __weak typeof(self) weakSelf = self;
        K93ShellActionItem *blackoutAction =
            [K93ShellActionItem pillActionWithTitle:@"Dim"
                                           iconName:@"fullscreen"
                                            handler:^(UIView *anchorView) {{
            (void)anchorView;
            K93KioskController *k = [K93KioskController sharedController];
            BOOL nextBlackout = !k.isBlackedOut;
            [k setBlackout:nextBlackout animated:YES];
            [weakSelf showToast:(nextBlackout ? @"Blackout enabled" : @"Display restored") iconName:@"fullscreen"];
        }}];
        self.rightActionItems = @[blackoutAction];
    }}
    return self;
}}

@end
"""


def make_selftest_h(name: str) -> str:
    return f"""#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface {name}SelfTest : NSObject
+ (int)runSelfTests;
@end

NS_ASSUME_NONNULL_END
"""


def make_selftest_m(
    name: str,
    version: str,
    template: str,
    with_telemetry: bool = True,
    with_secret_store: bool = True,
) -> str:
    extra_check = ""
    if template == "terminal":
        extra_check += """
    /* Terminal Core smoke check */
    K93TerminalCore *term = k93_terminal_create(24, 80, 200);
    K93_CHECK(term != NULL, "K93TerminalCore created 24x80");
    if (term != NULL) {
        const char *msg = "\\x1b[32mOK\\x1b[0m";
        k93_terminal_feed(term, (const uint8_t *)msg, strlen(msg));
        K93TerminalCell cell;
        memset(&cell, 0, sizeof(cell));
        K93_CHECK(k93_terminal_get_cell(term, 0, 0, &cell) == 0 && cell.codepoint == 'O', "K93TerminalCore rendered ANSI");
        k93_terminal_destroy(term);
    }
"""
    if with_telemetry:
        extra_check += f"""
    /* v2.0.0 Telemetry Flight Recorder persistence & secret redaction check */
    @autoreleasepool {{
        NSString *telDir = [NSTemporaryDirectory() stringByAppendingPathComponent:
                            [NSString stringWithFormat:@"k93_scaf_tel_%d", (int)getpid()]];
        K93TelemetryRecorder *rec = [[K93TelemetryRecorder alloc] initWithAppName:@"{name}"
                                                                       appVersion:@"{version}"
                                                                    baseDirectory:telDir];
        [rec startSessionWithMetadata:@{{@"mode": @"self-test"}}];
        [rec logLevel:K93_TELEMETRY_LEVEL_INFO
             category:K93_TELEMETRY_CAT_AUTH
            subsystem:@"self-test"
                event:@"auth_probe"
              message:@"checking redaction"
               fields:@{{@"password": @"scaf-canary-pw-99"}}];
        [rec flush];
        NSString *sessPath = [rec.activeSessionPath copy];
        [rec endSessionWithReason:@"self-test-done" metadata:nil];
        rec = nil;
        NSString *jsonl = sessPath.length > 0
            ? [NSString stringWithContentsOfFile:sessPath encoding:NSUTF8StringEncoding error:nil]
            : nil;
        K93_CHECK(jsonl.length > 0 && ![jsonl containsString:@"scaf-canary-pw-99"],
                  "K93TelemetryRecorder JSONL persisted with secret redaction");
        [[NSFileManager defaultManager] removeItemAtPath:telDir error:nil];
    }}
"""
    if with_secret_store:
        extra_check += """
    /* v2.0.0 K93SecretStore encrypted vault round-trip check */
    @autoreleasepool {
        NSString *vaultPath = [NSTemporaryDirectory() stringByAppendingPathComponent:
                               [NSString stringWithFormat:@"k93_scaf_vault_%d.bin", (int)getpid()]];
        K93SecretStore *store = [[K93SecretStore alloc] initWithService:@"org.olekkut.k93.scaf.test"
                                                            backendMode:K93SecretStoreBackendEncryptedFileOnly
                                                       fallbackFilePath:vaultPath];
        NSError *serr = nil;
        BOOL saved = [store setString:@"vault-secret-42" forAccount:@"api" error:&serr];
        NSString *loaded = [store stringForAccount:@"api" error:&serr];
        NSData *rawVault = [NSData dataWithContentsOfFile:vaultPath];
        NSData *plainBytes = [@"vault-secret-42" dataUsingEncoding:NSUTF8StringEncoding];
        BOOL notPlain = (rawVault.length > 0 && [rawVault rangeOfData:plainBytes options:0 range:NSMakeRange(0, rawVault.length)].location == NSNotFound);
        K93_CHECK(saved && [loaded isEqualToString:@"vault-secret-42"] && notPlain,
                  "K93SecretStore AES-256-GCM encrypted vault round-trip");
        [store deleteSecretForAccount:@"api" error:nil];
        [[NSFileManager defaultManager] removeItemAtPath:vaultPath error:nil];
        [[NSFileManager defaultManager] removeItemAtPath:[vaultPath stringByAppendingString:@".key"] error:nil];
    }
"""
    return f"""#import "{name}SelfTest.h"
#import "{name}RootViewController.h"
#import <K93ApplianceKit.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

@implementation {name}SelfTest

+ (int)runSelfTests {{
    int passed = 0;
    int failed = 0;

#define K93_CHECK(cond, label) do {{ \\
    if (cond) {{ \\
        passed++; \\
        printf("[PASS] %s\\n", (label)); \\
    }} else {{ \\
        failed++; \\
        printf("[FAIL] %s\\n", (label)); \\
    }} \\
}} while (0)

    printf("=== {name} Self-Test ({template} template) ===\\n");

    /* 1. Memory Coordinator */
    K93MemoryCoordinator *mem = [K93MemoryCoordinator sharedCoordinator];
    [mem startObserving];
    uint64_t rss = [mem currentRSSBytes];
    K93_CHECK(rss > 0, "Mach currentRSSBytes > 0");
    [mem handleMemoryTier:K93MemoryTier1];
    K93_CHECK(mem.lastTriggeredTier == K93MemoryTier1, "MemoryCoordinator Tier 1 dispatched");

    /* 2. Theme & 9-slice Glass Asset Cache */
    NSArray<K93Theme *> *themes = [K93Theme allThemes];
    K93_CHECK(themes.count == 5, "5 calibrated WCAG IPS themes available");
    K93Theme *cur = [K93Theme currentTheme];
    [K93GlassAssetFactory prebakeAssetsForTheme:cur];
    NSUInteger glassBytes = [K93GlassAssetFactory totalCachedBytes];
    K93_CHECK(glassBytes > 0 && glassBytes <= 32768u, "9-slice glass template cache within 32 KB budget");
    [K93GlassAssetFactory clearCache];
    K93_CHECK([K93GlassAssetFactory totalCachedBytes] == 0, "Glass cache purges cleanly to 0 bytes");

    /* 3. Kiosk Backoff & Device Telemetry */
    K93BackoffState backoff;
    k93_backoff_init(&backoff, 1.0, 30.0, 0.1);
    double d1 = k93_backoff_next_delay(&backoff);
    double d2 = k93_backoff_next_delay(&backoff);
    K93_CHECK(d1 >= 0.9 && d2 > d1, "Exponential reconnect backoff increases cleanly");
    NSString *model = [K93KioskController deviceModelIdentifier];
    K93_CHECK(model.length > 0, "Device model identifier non-empty");

    /* 4. Root Shell Instantiation */
    {name}RootViewController *root = [[{name}RootViewController alloc] init];
    K93_CHECK(root != nil && root.tabItems.count >= 2, "Root shell initializes with tabs");

    /* 5. Pure-C99 Ring Buffer sanity */
    K93ByteRing ring;
    K93_CHECK(k93_byte_ring_init(&ring, 256u) == 0, "K93ByteRing init");
    const uint8_t sample[4] = {{ 0x4Bu, 0x39u, 0x33u, 0x21u }};
    uint8_t out[4] = {{ 0, 0, 0, 0 }};
    K93_CHECK(k93_byte_ring_write(&ring, sample, 4u) == 4u, "K93ByteRing write");
    K93_CHECK(k93_byte_ring_read(&ring, out, 4u) == 4u && memcmp(sample, out, 4u) == 0, "K93ByteRing read round-trip");
    k93_byte_ring_free(&ring);
{extra_check}
    double peakMB = (double)[mem peakRSSBytes] / (1024.0 * 1024.0);
    printf("=== Summary: %d passed, %d failed, Peak RSS: %.2f MB ===\\n", passed, failed, peakMB);

#undef K93_CHECK
    return (failed == 0) ? 0 : 1;
}}

@end
"""


def make_info_plist(name: str, pkg: str, version: str) -> str:
    return f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<key>CFBundleDevelopmentRegion</key>
\t<string>en</string>
\t<key>CFBundleDisplayName</key>
\t<string>{name}</string>
\t<key>CFBundleExecutable</key>
\t<string>{name}</string>
\t<key>CFBundleIdentifier</key>
\t<string>{pkg}</string>
\t<key>CFBundleInfoDictionaryVersion</key>
\t<string>6.0</string>
\t<key>CFBundleName</key>
\t<string>{name}</string>
\t<key>CFBundlePackageType</key>
\t<string>APPL</string>
\t<key>CFBundleShortVersionString</key>
\t<string>{version}</string>
\t<key>CFBundleVersion</key>
\t<string>{version}</string>
\t<key>LSRequiresIPhoneOS</key>
\t<true/>
\t<key>MinimumOSVersion</key>
\t<string>8.0</string>
\t<key>UIDeviceFamily</key>
\t<array>
\t\t<integer>1</integer>
\t\t<integer>2</integer>
\t</array>
\t<key>UIFileSharingEnabled</key>
\t<true/>
\t<key>UIRequiresFullScreen</key>
\t<false/>
\t<key>UIStatusBarStyle</key>
\t<string>UIStatusBarStyleDefault</string>
\t<key>UIViewControllerBasedStatusBarAppearance</key>
\t<true/>
\t<key>UISupportedInterfaceOrientations</key>
\t<array>
\t\t<string>UIInterfaceOrientationPortrait</string>
\t\t<string>UIInterfaceOrientationPortraitUpsideDown</string>
\t\t<string>UIInterfaceOrientationLandscapeLeft</string>
\t\t<string>UIInterfaceOrientationLandscapeRight</string>
\t</array>
\t<key>UISupportedInterfaceOrientations~ipad</key>
\t<array>
\t\t<string>UIInterfaceOrientationPortrait</string>
\t\t<string>UIInterfaceOrientationPortraitUpsideDown</string>
\t\t<string>UIInterfaceOrientationLandscapeLeft</string>
\t\t<string>UIInterfaceOrientationLandscapeRight</string>
\t</array>
\t<key>CFBundleIcons</key>
\t<dict>
\t\t<key>CFBundlePrimaryIcon</key>
\t\t<dict>
\t\t\t<key>CFBundleIconFiles</key>
\t\t\t<array>
\t\t\t\t<string>Icon-60</string>
\t\t\t</array>
\t\t\t<key>UIPrerenderedIcon</key>
\t\t\t<true/>
\t\t</dict>
\t</dict>
\t<key>CFBundleIcons~ipad</key>
\t<dict>
\t\t<key>CFBundlePrimaryIcon</key>
\t\t<dict>
\t\t\t<key>CFBundleIconFiles</key>
\t\t\t<array>
\t\t\t\t<string>Icon-76</string>
\t\t\t\t<string>Icon-60</string>
\t\t\t</array>
\t\t\t<key>UIPrerenderedIcon</key>
\t\t\t<true/>
\t\t</dict>
\t</dict>
\t<key>CFBundleIconFiles</key>
\t<array>
\t\t<string>Icon-76.png</string>
\t\t<string>Icon-76@2x.png</string>
\t\t<string>Icon-60@2x.png</string>
\t</array>
\t<key>NSAppTransportSecurity</key>
\t<dict>
\t\t<key>NSAllowsArbitraryLoads</key>
\t\t<true/>
\t</dict>
</dict>
</plist>
"""


def make_control(name: str, pkg: str, version: str, template: str) -> str:
    return f"""Package: {pkg}
Name: {name}
Version: {version}
Architecture: iphoneos-arm
Description: {name} iPad 2 appliance application ({template} template) built on K93ApplianceKit v2.0.0 for iOS 8.4.1 (armv7).
Maintainer: olekkut <74899889+olekkut@users.noreply.github.com>
Author: olekkut <74899889+olekkut@users.noreply.github.com>
Section: Utilities
Priority: optional
Depends: firmware (>= 8.0)
"""


def make_postinst(name: str) -> str:
    return f"""#!/bin/sh
set -e
PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:$PATH"
export PATH

DOCS_DIR="/var/mobile/Documents/{name}"
if [ ! -d "$DOCS_DIR" ]; then
    mkdir -p "$DOCS_DIR"
fi
chown -R mobile:mobile "$DOCS_DIR" 2>/dev/null || true
chmod 0755 "$DOCS_DIR" 2>/dev/null || true

if [ -f "/Applications/{name}.app/{name}" ]; then
    chmod 0755 "/Applications/{name}.app/{name}"
fi

if command -v uicache >/dev/null 2>&1; then
    su mobile -c uicache || true
fi

exit 0
"""


def make_postrm() -> str:
    return """#!/bin/sh
set -e
PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:$PATH"
export PATH

if command -v uicache >/dev/null 2>&1; then
    su mobile -c uicache || true
fi

exit 0
"""


def make_host_tests_py(name: str, kit_dir_py: str) -> str:
    return f"""#!/usr/bin/env python3
\"\"\"Host verification suite for {name} (runs K93ApplianceKit 10-gate checks).\"\"\"

import os
import subprocess
import sys
from pathlib import Path

APP_ROOT = Path(__file__).resolve().parent.parent
KIT_DIR = Path(os.environ.get("K93_KIT_DIR", os.path.expanduser({kit_dir_py!r}))).resolve()


def main() -> int:
    gates_script = KIT_DIR / "scripts/k93_gates.py"
    if not gates_script.is_file():
        print(f"ERROR: K93ApplianceKit gates script not found at {{gates_script}}", file=sys.stderr)
        return 1

    cmd = [
        sys.executable,
        str(gates_script),
        "--repo", str(APP_ROOT),
        "--kit-dir", str(KIT_DIR),
    ]
    binary = APP_ROOT / "build/{name}.app/{name}"
    if binary.is_file():
        cmd.extend(["--binary", str(binary)])

    res = subprocess.run(cmd)
    return res.returncode


if __name__ == "__main__":
    sys.exit(main())
"""


def scaffold_app(
    name: str,
    pkg: str,
    out_dir: Path,
    template: str,
    kit_dir: Path,
    version: str,
    with_telemetry: bool = True,
    with_secret_store: bool = True,
    with_discovery: bool = False,
) -> None:
    validate_inputs(name, pkg, version)
    if template not in TEMPLATES:
        raise ValueError(f"Unknown template {template!r}; expected one of: {', '.join(TEMPLATES)}")

    (out_dir / "src").mkdir(parents=True, exist_ok=True)
    (out_dir / "resources").mkdir(parents=True, exist_ok=True)
    (out_dir / "packaging/DEBIAN").mkdir(parents=True, exist_ok=True)
    (out_dir / "tests").mkdir(parents=True, exist_ok=True)

    kit_make = portable_kit_dir_expr(kit_dir, for_make=True)
    kit_py = portable_kit_dir_expr(kit_dir, for_make=False)

    (out_dir / ".gitignore").write_text("build/\n*.o\n*.a\n*.deb\n__pycache__/\n*.pyc\n.DS_Store\n", encoding="utf-8")
    (out_dir / "Makefile").write_text(
        make_makefile(
            name,
            pkg,
            version,
            template,
            kit_make,
            with_telemetry=with_telemetry,
            with_secret_store=with_secret_store,
            with_discovery=with_discovery,
        ),
        encoding="utf-8",
    )

    (out_dir / "src/main.m").write_text(make_main_m(name), encoding="utf-8")
    (out_dir / f"src/{name}AppDelegate.h").write_text(make_app_delegate_h(name), encoding="utf-8")
    (out_dir / f"src/{name}AppDelegate.m").write_text(
        make_app_delegate_m(name, version, template, with_telemetry=with_telemetry),
        encoding="utf-8",
    )
    (out_dir / f"src/{name}RootViewController.h").write_text(make_root_vc_h(name), encoding="utf-8")

    if template == "shell":
        root_m = make_root_vc_m_shell(name, version, with_telemetry=with_telemetry)
    elif template == "dashboard":
        root_m = make_root_vc_m_dashboard(name, version, with_telemetry=with_telemetry)
    elif template == "terminal":
        root_m = make_root_vc_m_terminal(name, version, with_telemetry=with_telemetry)
    else:
        root_m = make_root_vc_m_kiosk(name, version, with_telemetry=with_telemetry)
    (out_dir / f"src/{name}RootViewController.m").write_text(root_m, encoding="utf-8")

    (out_dir / f"src/{name}SelfTest.h").write_text(make_selftest_h(name), encoding="utf-8")
    (out_dir / f"src/{name}SelfTest.m").write_text(
        make_selftest_m(
            name,
            version,
            template,
            with_telemetry=with_telemetry,
            with_secret_store=with_secret_store,
        ),
        encoding="utf-8",
    )

    (out_dir / "resources/Info.plist").write_text(make_info_plist(name, pkg, version), encoding="utf-8")
    render_app_icon(76, out_dir / "resources/Icon-76.png", template)
    render_app_icon(152, out_dir / "resources/Icon-76@2x.png", template)
    render_app_icon(120, out_dir / "resources/Icon-60@2x.png", template)

    (out_dir / "packaging/DEBIAN/control").write_text(make_control(name, pkg, version, template), encoding="utf-8")
    postinst_path = out_dir / "packaging/DEBIAN/postinst"
    postrm_path = out_dir / "packaging/DEBIAN/postrm"
    postinst_path.write_text(make_postinst(name), encoding="utf-8")
    postrm_path.write_text(make_postrm(), encoding="utf-8")
    os.chmod(postinst_path, 0o755)
    os.chmod(postrm_path, 0o755)

    host_tests_path = out_dir / "tests/run_host_tests.py"
    host_tests_path.write_text(make_host_tests_py(name, kit_py), encoding="utf-8")
    os.chmod(host_tests_path, 0o755)


def main() -> int:
    default_kit = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Scaffold a new iPad 2 (iOS 8.4.1 / armv7) K93ApplianceKit app")
    parser.add_argument("--name", required=True, help="App executable & class prefix name (e.g. K93Terminal)")
    parser.add_argument("--pkg", required=True, help="Debian package / CFBundleIdentifier (e.g. org.olekkut.k93terminal)")
    parser.add_argument("--out", required=True, help="Output directory for the generated project")
    parser.add_argument("--template", choices=TEMPLATES, default="shell", help="Starter template (default: shell)")
    parser.add_argument("--version", default="1.0.0", help="App version string (default: 1.0.0)")
    parser.add_argument("--kit-dir", default=str(default_kit), help="Path to K93ApplianceKit root")
    parser.add_argument("--with-telemetry", dest="with_telemetry", action="store_true", default=True, help="Wire K93TelemetryRecorder & Telemetry Inspector tab (default: enabled)")
    parser.add_argument("--without-telemetry", dest="with_telemetry", action="store_false", help="Disable K93TelemetryRecorder scaffolding")
    parser.add_argument("--with-secret-store", dest="with_secret_store", action="store_true", default=True, help="Wire K93SecretStore encrypted vault opt-in & self-test (default: enabled)")
    parser.add_argument("--without-secret-store", dest="with_secret_store", action="store_false", help="Disable K93SecretStore scaffolding")
    parser.add_argument("--with-discovery", dest="with_discovery", action="store_true", default=False, help="Enable K93_USE_DISCOVERY=1 in generated Makefile")
    parser.add_argument("--without-discovery", dest="with_discovery", action="store_false", help="Disable K93_USE_DISCOVERY in generated Makefile")
    args = parser.parse_args()

    out_dir = Path(args.out).resolve()
    kit_dir = Path(args.kit_dir).resolve()
    scaffold_app(
        args.name,
        args.pkg,
        out_dir,
        args.template,
        kit_dir,
        args.version,
        with_telemetry=args.with_telemetry,
        with_secret_store=args.with_secret_store,
        with_discovery=args.with_discovery,
    )

    print(f"Scaffolded {args.name} ({args.pkg} v{args.version}, template={args.template}) -> {out_dir}")
    print(f"Next steps:\n  cd {out_dir}\n  make deb\n  make test")
    return 0


if __name__ == "__main__":
    sys.exit(main())
