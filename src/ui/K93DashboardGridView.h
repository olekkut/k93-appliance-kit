#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, K93SemanticLevel) {
    K93SemanticLevelNeutral = 0,
    K93SemanticLevelInfo    = 1,
    K93SemanticLevelSuccess = 2,
    K93SemanticLevelWarning = 3,
    K93SemanticLevelDanger  = 4
};

typedef struct {
    NSInteger col;
    NSInteger row;
    NSInteger colSpan;
    NSInteger rowSpan;
} K93GridSpan;

static inline K93GridSpan K93GridSpanMake(NSInteger col,
                                          NSInteger row,
                                          NSInteger colSpan,
                                          NSInteger rowSpan) {
    K93GridSpan s;
    s.col = col;
    s.row = row;
    s.colSpan = colSpan;
    s.rowSpan = rowSpan;
    return s;
}

/*
 * K93StatusBadgeView
 * Zero-FBO semantic status indicator pill.
 */
@interface K93StatusBadgeView : UIView

@property (nonatomic, copy) NSString *text;
@property (nonatomic, assign) K93SemanticLevel level;

- (instancetype)initWithText:(NSString *)text
                       level:(K93SemanticLevel)level
                       theme:(nullable K93Theme *)theme;
- (void)applyTheme:(K93Theme *)theme;

@end

/*
 * K93MetricTileView
 * Zero-FBO KPI tile with vector icon, title, tabular value, unit, and optional delta badge.
 */
@interface K93MetricTileView : UIView

@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy, nullable) NSString *iconName;
@property (nonatomic, copy) NSString *valueText;
@property (nonatomic, copy, nullable) NSString *unitText;
@property (nonatomic, copy, nullable) NSString *deltaText;
@property (nonatomic, assign) K93SemanticLevel deltaLevel;

- (instancetype)initWithTitle:(NSString *)title
                     iconName:(nullable NSString *)iconName
                        theme:(nullable K93Theme *)theme;
- (void)applyTheme:(K93Theme *)theme;

@end

/*
 * K93SparklineView
 * 120-point ring-buffered CAShapeLayer sparkline + subtle fill.
 * Redraws its path ONLY when a new sample is appended or bounds/theme change.
 */
@interface K93SparklineView : UIView

@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy, nullable) NSString *valueText;
@property (nonatomic, copy, nullable) NSString *unitText;
@property (nonatomic, assign, readonly) NSUInteger capacity;
@property (nonatomic, assign, readonly) NSUInteger sampleCount;
@property (nonatomic, assign) BOOL autoScale; /* default YES */
@property (nonatomic, assign) double minValue;
@property (nonatomic, assign) double maxValue;
@property (nonatomic, assign) BOOL useSecondaryChartColor;

- (instancetype)initWithTitle:(NSString *)title
                     capacity:(NSUInteger)capacity
                        theme:(nullable K93Theme *)theme;
- (void)appendSample:(double)value;
- (void)resetSamples;
- (void)applyTheme:(K93Theme *)theme;

@end

/*
 * K93ArcGaugeView
 * Zero-FBO CAShapeLayer radial gauge with warning/danger threshold semantic colors.
 */
@interface K93ArcGaugeView : UIView

@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy, nullable) NSString *valueText;
@property (nonatomic, copy, nullable) NSString *subtitleText;
@property (nonatomic, assign) double value;            /* normalized 0.0 .. 1.0 */
@property (nonatomic, assign) double warningThreshold; /* default 0.70 */
@property (nonatomic, assign) double dangerThreshold;  /* default 0.85 */

- (instancetype)initWithTitle:(NSString *)title theme:(nullable K93Theme *)theme;
- (void)setValue:(double)value animated:(BOOL)animated;
- (void)applyTheme:(K93Theme *)theme;

@end

/*
 * K93DashboardGridView
 * Declarative integer-aligned 12x8 grid layout (1024x768 1x snapping,
 * responsive 768x1024 portrait reflow) with zero CoreAnimation drop shadows.
 */
@interface K93DashboardGridView : UIView

@property (nonatomic, assign) NSInteger columns; /* default 12 */
@property (nonatomic, assign) NSInteger rows;    /* default 8 */
@property (nonatomic, assign) CGFloat cellGap;   /* default 12.0 */
@property (nonatomic, assign) UIEdgeInsets gridInsets;
@property (nonatomic, assign) UIEdgeInsets portraitGridInsets;
@property (nonatomic, assign) BOOL hasPortraitGridInsets;
@property (nonatomic, assign) CGFloat topContentInset; /* default 0.0; guarantees safe top clearance */
@property (nonatomic, assign) BOOL automaticallyAdjustsForShellChrome; /* default YES */
@property (nonatomic, assign, readonly) UIEdgeInsets effectiveGridInsets;
@property (nonatomic, assign, readonly) BOOL isPortraitLayout;
@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, strong, readonly) UIScrollView *scrollView;
@property (nonatomic, copy, readonly) NSArray<UIView *> *tileViews;

- (instancetype)initWithFrame:(CGRect)frame theme:(nullable K93Theme *)theme;

- (void)addTileView:(UIView *)tileView span:(K93GridSpan)span;
- (void)addTileView:(UIView *)tileView
      landscapeSpan:(K93GridSpan)landscapeSpan
       portraitSpan:(K93GridSpan)portraitSpan;
- (void)removeAllTileViews;
- (void)applyTheme:(K93Theme *)theme;

@end

NS_ASSUME_NONNULL_END
