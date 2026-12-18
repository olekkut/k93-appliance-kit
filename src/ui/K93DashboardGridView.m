#import "K93DashboardGridView.h"
#import "K93GlassAssetFactory.h"
#import <QuartzCore/QuartzCore.h>
#import <math.h>
#import <stdlib.h>

static UIColor *k93_colorForSemanticLevel(K93Theme *theme, K93SemanticLevel level) {
    switch (level) {
        case K93SemanticLevelInfo:    return theme.infoColor;
        case K93SemanticLevelSuccess: return theme.successColor;
        case K93SemanticLevelWarning: return theme.warningColor;
        case K93SemanticLevelDanger:  return theme.dangerColor;
        case K93SemanticLevelNeutral:
        default:                      return theme.mutedColor;
    }
}

#pragma mark - K93StatusBadgeView

@interface K93StatusBadgeView ()
@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, strong) UILabel *label;
@end

@implementation K93StatusBadgeView

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithText:@"" level:K93SemanticLevelNeutral theme:nil];
}

- (instancetype)initWithText:(NSString *)text
                       level:(K93SemanticLevel)level
                       theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:CGRectMake(0.0f, 0.0f, 84.0f, 24.0f)];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _text = [text copy] ?: @"";
        _level = level;
        self.opaque = YES;
        self.layer.borderWidth = 1.0f;

        _label = [[UILabel alloc] initWithFrame:self.bounds];
        _label.font = [UIFont fontWithName:@"Menlo-Bold" size:11.0f] ?: [UIFont boldSystemFontOfSize:11.0f];
        _label.textAlignment = NSTextAlignmentCenter;
        _label.text = _text;
        [self addSubview:_label];

        [self applyTheme:_theme];
    }
    return self;
}

- (void)setText:(NSString *)text {
    _text = [text copy] ?: @"";
    self.label.text = _text;
    [self setNeedsLayout];
}

- (void)setLevel:(K93SemanticLevel)level {
    _level = level;
    [self applyTheme:self.theme];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    UIColor *fg = k93_colorForSemanticLevel(self.theme, self.level);
    self.backgroundColor = self.theme.elevatedColor;
    self.layer.borderColor = fg.CGColor;
    self.label.textColor = fg;
    self.label.backgroundColor = self.backgroundColor;
}

- (CGSize)sizeThatFits:(CGSize)size {
    (void)size;
    CGSize sz = [self.label sizeThatFits:CGSizeMake(220.0f, 22.0f)];
    return CGSizeMake(ceilf((float)sz.width) + 16.0f, 22.0f);
}

- (void)layoutSubviews {
    [super layoutSubviews];
    self.label.frame = CGRectInset(self.bounds, 6.0f, 1.0f);
}

@end

#pragma mark - K93MetricTileView

@interface K93MetricTileView ()
@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, strong) UIImageView *iconView;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *valueLabel;
@property (nonatomic, strong) UILabel *unitLabel;
@property (nonatomic, strong) K93StatusBadgeView *deltaBadge;
@end

@implementation K93MetricTileView

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithTitle:@"" iconName:nil theme:nil];
}

- (instancetype)initWithTitle:(NSString *)title
                     iconName:(nullable NSString *)iconName
                        theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:CGRectMake(0.0f, 0.0f, 200.0f, 120.0f)];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _title = [title copy] ?: @"";
        _iconName = [iconName copy];
        _valueText = @"--";
        _deltaLevel = K93SemanticLevelNeutral;

        self.opaque = YES;
        self.layer.borderWidth = 1.0f;

        _iconView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _iconView.contentMode = UIViewContentModeCenter;
        [self addSubview:_iconView];

        _titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:12.0f] ?: [UIFont boldSystemFontOfSize:12.0f];
        _titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        _titleLabel.text = [_title uppercaseString];
        [self addSubview:_titleLabel];

        _valueLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _valueLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:26.0f] ?: [UIFont boldSystemFontOfSize:26.0f];
        _valueLabel.adjustsFontSizeToFitWidth = YES;
        _valueLabel.minimumScaleFactor = 0.65f;
        _valueLabel.text = _valueText;
        [self addSubview:_valueLabel];

        _unitLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _unitLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.5f] ?: [UIFont systemFontOfSize:12.5f];
        [self addSubview:_unitLabel];

        _deltaBadge = [[K93StatusBadgeView alloc] initWithText:@"" level:K93SemanticLevelNeutral theme:_theme];
        _deltaBadge.hidden = YES;
        [self addSubview:_deltaBadge];

        [self applyTheme:_theme];
    }
    return self;
}

- (void)setTitle:(NSString *)title {
    _title = [title copy] ?: @"";
    self.titleLabel.text = [_title uppercaseString];
    [self setNeedsLayout];
}

- (void)setIconName:(nullable NSString *)iconName {
    _iconName = [iconName copy];
    [self applyTheme:self.theme];
    [self setNeedsLayout];
}

- (void)setValueText:(NSString *)valueText {
    _valueText = [valueText copy] ?: @"";
    self.valueLabel.text = _valueText;
    [self setNeedsLayout];
}

- (void)setUnitText:(nullable NSString *)unitText {
    _unitText = [unitText copy];
    self.unitLabel.text = _unitText;
    self.unitLabel.hidden = (_unitText.length == 0);
    [self setNeedsLayout];
}

- (void)setDeltaText:(nullable NSString *)deltaText {
    _deltaText = [deltaText copy];
    self.deltaBadge.text = _deltaText ?: @"";
    self.deltaBadge.hidden = (_deltaText.length == 0);
    [self setNeedsLayout];
}

- (void)setDeltaLevel:(K93SemanticLevel)deltaLevel {
    _deltaLevel = deltaLevel;
    self.deltaBadge.level = deltaLevel;
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    self.backgroundColor = self.theme.elevatedColor;
    self.layer.borderColor = self.theme.hairlineColor.CGColor;
    self.titleLabel.textColor = self.theme.mutedColor;
    self.valueLabel.textColor = self.theme.primaryOnGlassColor;
    self.unitLabel.textColor = self.theme.mutedColor;
    if (self.iconName.length > 0) {
        self.iconView.image = [K93GlassAssetFactory vectorIconNamed:self.iconName
                                                              size:16.0f
                                                             color:self.theme.accentColor];
        self.iconView.hidden = (self.iconView.image == nil);
    } else {
        self.iconView.image = nil;
        self.iconView.hidden = YES;
    }
    [self.deltaBadge applyTheme:self.theme];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 60.0f || h < 50.0f) return;

    CGFloat pad = (h < 104.0f) ? 10.0f : 14.0f;
    CGFloat titleX = pad;
    if (!self.iconView.hidden) {
        self.iconView.frame = CGRectMake(pad, pad, 16.0f, 16.0f);
        titleX = pad + 22.0f;
    }
    self.titleLabel.frame = CGRectMake(titleX, pad, MAX(40.0f, w - titleX - pad), 16.0f);

    CGFloat bottomAreaH = self.deltaBadge.hidden ? 0.0f : ((h < 104.0f) ? 24.0f : 28.0f);
    CGFloat valY = pad + ((h < 104.0f) ? 20.0f : 24.0f);
    CGFloat availValH = MAX(18.0f, h - valY - pad - bottomAreaH);
    CGFloat valH = (h < 104.0f) ? availValH : MAX(28.0f, availValH);

    if (!self.unitLabel.hidden && self.unitText.length > 0) {
        CGFloat availW = MAX(40.0f, w - pad * 2.0f);
        CGSize usz = [self.unitLabel sizeThatFits:CGSizeMake(floorf((float)(availW * 0.45f)), 20.0f)];
        CGFloat uw = MIN(ceilf((float)usz.width), floorf((float)(availW * 0.45f)));
        CGFloat maxVW = MAX(20.0f, availW - uw - 6.0f);
        CGSize vsz = [self.valueLabel sizeThatFits:CGSizeMake(maxVW, valH)];
        CGFloat vw = MIN(ceilf((float)vsz.width) + 2.0f, maxVW);
        self.valueLabel.frame = CGRectMake(pad, valY, vw, valH);
        self.unitLabel.frame = CGRectMake(pad + vw + 6.0f, valY + floorf((float)(valH * 0.5f)) - 4.0f,
                                          MAX(0.0f, w - pad - (pad + vw + 6.0f)), 18.0f);
    } else {
        self.valueLabel.frame = CGRectMake(pad, valY, MAX(40.0f, w - pad * 2.0f), valH);
    }

    if (!self.deltaBadge.hidden) {
        CGSize bsz = [self.deltaBadge sizeThatFits:CGSizeMake(w - pad * 2.0f, 22.0f)];
        self.deltaBadge.frame = CGRectMake(pad, h - pad - 22.0f, MIN(w - pad * 2.0f, bsz.width), 22.0f);
    }
}

@end

#pragma mark - K93SparklineView (120-point Ring-Buffered CAShapeLayer)

@interface K93SparklineView () {
    double    *_samples;
    NSUInteger _cap;
    NSUInteger _head;
    NSUInteger _count;
    CGSize     _lastPlotSize;
}
@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *valueLabel;
@property (nonatomic, strong) UIView *plotContainer;
@property (nonatomic, strong) CAShapeLayer *gridLayer;
@property (nonatomic, strong) CAShapeLayer *fillLayer;
@property (nonatomic, strong) CAShapeLayer *lineLayer;
@end

@implementation K93SparklineView

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithTitle:@"" capacity:120 theme:nil];
}

- (instancetype)initWithTitle:(NSString *)title
                     capacity:(NSUInteger)capacity
                        theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:CGRectMake(0.0f, 0.0f, 320.0f, 150.0f)];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _title = [title copy] ?: @"";
        _cap = MAX((NSUInteger)8, MIN((NSUInteger)1024, (capacity > 0 ? capacity : 120)));
        _samples = (double *)calloc(_cap, sizeof(double));
        _head = 0;
        _count = 0;
        _autoScale = YES;
        _minValue = 0.0;
        _maxValue = 100.0;
        _lastPlotSize = CGSizeZero;

        self.opaque = YES;
        self.layer.borderWidth = 1.0f;

        _titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:12.0f] ?: [UIFont boldSystemFontOfSize:12.0f];
        _titleLabel.text = [_title uppercaseString];
        [self addSubview:_titleLabel];

        _valueLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _valueLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:14.0f] ?: [UIFont boldSystemFontOfSize:14.0f];
        _valueLabel.textAlignment = NSTextAlignmentRight;
        [self addSubview:_valueLabel];

        _plotContainer = [[UIView alloc] initWithFrame:CGRectZero];
        _plotContainer.backgroundColor = [UIColor clearColor];
        _plotContainer.clipsToBounds = YES;
        [self addSubview:_plotContainer];

        _gridLayer = [CAShapeLayer layer];
        _gridLayer.fillColor = [UIColor clearColor].CGColor;
        _gridLayer.lineWidth = 1.0f;
        [_plotContainer.layer addSublayer:_gridLayer];

        _fillLayer = [CAShapeLayer layer];
        _fillLayer.strokeColor = [UIColor clearColor].CGColor;
        [_plotContainer.layer addSublayer:_fillLayer];

        _lineLayer = [CAShapeLayer layer];
        _lineLayer.fillColor = [UIColor clearColor].CGColor;
        _lineLayer.lineWidth = 2.0f;
        _lineLayer.lineJoin = kCALineJoinRound;
        _lineLayer.lineCap = kCALineCapRound;
        [_plotContainer.layer addSublayer:_lineLayer];

        [self updateValueLabel];
        [self applyTheme:_theme];
    }
    return self;
}

- (void)dealloc {
    free(_samples);
    _samples = NULL;
}

- (NSUInteger)capacity { return _cap; }
- (NSUInteger)sampleCount { return _count; }

- (void)setTitle:(NSString *)title {
    _title = [title copy] ?: @"";
    self.titleLabel.text = [_title uppercaseString];
}

- (void)setValueText:(nullable NSString *)valueText {
    _valueText = [valueText copy];
    [self updateValueLabel];
}

- (void)setUnitText:(nullable NSString *)unitText {
    _unitText = [unitText copy];
    [self updateValueLabel];
}

- (void)setUseSecondaryChartColor:(BOOL)useSecondaryChartColor {
    _useSecondaryChartColor = useSecondaryChartColor;
    [self applyTheme:self.theme];
}

- (void)setAutoScale:(BOOL)autoScale {
    _autoScale = autoScale;
    [self rebuildPaths];
}

- (void)setMinValue:(double)minValue {
    _minValue = minValue;
    if (!self.autoScale) [self rebuildPaths];
}

- (void)setMaxValue:(double)maxValue {
    _maxValue = maxValue;
    if (!self.autoScale) [self rebuildPaths];
}

- (void)updateValueLabel {
    if (self.valueText.length > 0 && self.unitText.length > 0) {
        self.valueLabel.text = [NSString stringWithFormat:@"%@ %@", self.valueText, self.unitText];
    } else if (self.valueText.length > 0) {
        self.valueLabel.text = self.valueText;
    } else if (_count > 0 && _samples) {
        NSUInteger lastIdx = (_head + _cap - 1) % _cap;
        if (self.unitText.length > 0) {
            self.valueLabel.text = [NSString stringWithFormat:@"%.1f %@", _samples[lastIdx], self.unitText];
        } else {
            self.valueLabel.text = [NSString stringWithFormat:@"%.1f", _samples[lastIdx]];
        }
    } else {
        self.valueLabel.text = @"--";
    }
}

- (void)appendSample:(double)value {
    if (!_samples || _cap == 0) return;
    if (!isfinite(value)) value = 0.0;
    _samples[_head] = value;
    _head = (_head + 1) % _cap;
    if (_count < _cap) _count++;
    [self updateValueLabel];
    [self rebuildPaths];
}

- (void)resetSamples {
    _head = 0;
    _count = 0;
    [self updateValueLabel];
    [self rebuildPaths];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    self.backgroundColor = self.theme.elevatedColor;
    self.layer.borderColor = self.theme.hairlineColor.CGColor;
    self.titleLabel.textColor = self.theme.mutedColor;
    self.valueLabel.textColor = self.theme.primaryOnGlassColor;

    UIColor *stroke = self.useSecondaryChartColor ? self.theme.chartLine2Color : self.theme.chartLine1Color;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.gridLayer.strokeColor = self.theme.gridLineColor.CGColor;
    self.lineLayer.strokeColor = stroke.CGColor;
    self.fillLayer.fillColor = [stroke colorWithAlphaComponent:(self.theme.isEInk ? 0.08f : 0.14f)].CGColor;
    [CATransaction commit];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 60.0f || h < 50.0f) return;

    CGFloat pad = 14.0f;
    CGFloat innerW = MAX(40.0f, w - pad * 2.0f);
    CGFloat titleW = floorf((float)((innerW - 8.0f) * 0.55f));
    CGFloat valueX = pad + titleW + 8.0f;
    CGFloat valueW = MAX(20.0f, w - pad - valueX);
    self.titleLabel.frame = CGRectMake(pad, pad, titleW, 16.0f);
    self.valueLabel.frame = CGRectMake(valueX, pad - 1.0f, valueW, 18.0f);

    CGRect plotRect = CGRectMake(pad, pad + 24.0f, MAX(20.0f, w - pad * 2.0f), MAX(20.0f, h - pad * 2.0f - 24.0f));
    self.plotContainer.frame = plotRect;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.gridLayer.frame = self.plotContainer.bounds;
    self.fillLayer.frame = self.plotContainer.bounds;
    self.lineLayer.frame = self.plotContainer.bounds;
    [CATransaction commit];

    if (!CGSizeEqualToSize(plotRect.size, _lastPlotSize)) {
        _lastPlotSize = plotRect.size;
        [self rebuildGridPath];
        [self rebuildPaths];
    }
}

- (void)rebuildGridPath {
    CGFloat pw = self.plotContainer.bounds.size.width;
    CGFloat ph = self.plotContainer.bounds.size.height;
    if (pw < 8.0f || ph < 8.0f) return;

    CGMutablePathRef gp = CGPathCreateMutable();
    const CGFloat fracs[3] = { 0.05f, 0.50f, 0.95f };
    for (int i = 0; i < 3; i++) {
        CGFloat y = floorf((float)(ph * fracs[i])) + 0.5f;
        CGPathMoveToPoint(gp, NULL, 0.0f, y);
        CGPathAddLineToPoint(gp, NULL, pw, y);
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.gridLayer.path = gp;
    [CATransaction commit];
    CGPathRelease(gp);
}

- (void)rebuildPaths {
    CGFloat pw = self.plotContainer.bounds.size.width;
    CGFloat ph = self.plotContainer.bounds.size.height;
    if (pw < 8.0f || ph < 8.0f || _count == 0 || !_samples) {
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        self.lineLayer.path = NULL;
        self.fillLayer.path = NULL;
        [CATransaction commit];
        return;
    }

    double lo = isfinite(self.minValue) ? self.minValue : 0.0;
    double hi = isfinite(self.maxValue) ? self.maxValue : 100.0;
    if (lo > hi) {
        double tmp = lo;
        lo = hi;
        hi = tmp;
    }
    NSUInteger startIdx = (_count < _cap) ? 0 : _head;
    if (self.autoScale) {
        lo = _samples[startIdx];
        hi = lo;
        for (NSUInteger i = 1; i < _count; i++) {
            double v = _samples[(startIdx + i) % _cap];
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        double span = hi - lo;
        if (!isfinite(span) || span < 1e-6) {
            lo -= 1.0;
            hi += 1.0;
        } else {
            lo -= span * 0.10;
            hi += span * 0.10;
        }
    }
    double denom = (isfinite(hi - lo) && (hi - lo) > 1e-9) ? (hi - lo) : 1.0;
    CGFloat topPad = 3.0f;
    CGFloat botY = ph - 2.0f;
    CGFloat usableH = MAX(4.0f, botY - topPad);

    CGMutablePathRef lp = CGPathCreateMutable();
    CGMutablePathRef fp = CGPathCreateMutable();

    if (_count == 1) {
        double v = _samples[startIdx];
        double norm = isfinite(v) ? ((v - lo) / denom) : 0.0;
        if (!isfinite(norm) || norm < 0.0) norm = 0.0;
        if (norm > 1.0) norm = 1.0;
        CGFloat y = botY - (CGFloat)norm * usableH;
        CGPathMoveToPoint(lp, NULL, 0.0f, y);
        CGPathAddLineToPoint(lp, NULL, pw, y);
        CGPathMoveToPoint(fp, NULL, 0.0f, botY);
        CGPathAddLineToPoint(fp, NULL, 0.0f, y);
        CGPathAddLineToPoint(fp, NULL, pw, y);
        CGPathAddLineToPoint(fp, NULL, pw, botY);
        CGPathCloseSubpath(fp);
    } else {
        CGFloat firstX = 0.0f;
        CGFloat lastX = 0.0f;
        for (NSUInteger i = 0; i < _count; i++) {
            double v = _samples[(startIdx + i) % _cap];
            double norm = isfinite(v) ? ((v - lo) / denom) : 0.0;
            if (!isfinite(norm) || norm < 0.0) norm = 0.0;
            if (norm > 1.0) norm = 1.0;
            CGFloat x = ((CGFloat)i / (CGFloat)(_count - 1)) * pw;
            CGFloat y = botY - (CGFloat)norm * usableH;
            if (i == 0) {
                firstX = x;
                CGPathMoveToPoint(lp, NULL, x, y);
                CGPathMoveToPoint(fp, NULL, x, botY);
                CGPathAddLineToPoint(fp, NULL, x, y);
            } else {
                CGPathAddLineToPoint(lp, NULL, x, y);
                CGPathAddLineToPoint(fp, NULL, x, y);
            }
            lastX = x;
        }
        CGPathAddLineToPoint(fp, NULL, lastX, botY);
        CGPathAddLineToPoint(fp, NULL, firstX, botY);
        CGPathCloseSubpath(fp);
    }

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.lineLayer.path = lp;
    self.fillLayer.path = fp;
    [CATransaction commit];

    CGPathRelease(lp);
    CGPathRelease(fp);
}

@end

#pragma mark - K93ArcGaugeView

@interface K93ArcGaugeView ()
@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *valueLabel;
@property (nonatomic, strong) UILabel *subtitleLabel;
@property (nonatomic, strong) CAShapeLayer *trackLayer;
@property (nonatomic, strong) CAShapeLayer *progressLayer;
@property (nonatomic, assign) CGSize lastBoundsSize;
@end

@implementation K93ArcGaugeView

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithTitle:@"" theme:nil];
}

- (instancetype)initWithTitle:(NSString *)title theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:CGRectMake(0.0f, 0.0f, 180.0f, 160.0f)];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _title = [title copy] ?: @"";
        _value = 0.0;
        _warningThreshold = 0.70;
        _dangerThreshold = 0.85;
        _lastBoundsSize = CGSizeZero;

        self.opaque = YES;
        self.layer.borderWidth = 1.0f;

        _titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:12.0f] ?: [UIFont boldSystemFontOfSize:12.0f];
        _titleLabel.textAlignment = NSTextAlignmentCenter;
        _titleLabel.text = [_title uppercaseString];
        [self addSubview:_titleLabel];

        _trackLayer = [CAShapeLayer layer];
        _trackLayer.fillColor = [UIColor clearColor].CGColor;
        _trackLayer.lineWidth = 9.0f;
        _trackLayer.lineCap = kCALineCapRound;
        [self.layer addSublayer:_trackLayer];

        _progressLayer = [CAShapeLayer layer];
        _progressLayer.fillColor = [UIColor clearColor].CGColor;
        _progressLayer.lineWidth = 9.0f;
        _progressLayer.lineCap = kCALineCapRound;
        _progressLayer.strokeStart = 0.0f;
        _progressLayer.strokeEnd = 0.0f;
        [self.layer addSublayer:_progressLayer];

        _valueLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _valueLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:20.0f] ?: [UIFont boldSystemFontOfSize:20.0f];
        _valueLabel.textAlignment = NSTextAlignmentCenter;
        _valueLabel.adjustsFontSizeToFitWidth = YES;
        _valueLabel.minimumScaleFactor = 0.7f;
        _valueLabel.text = @"0%";
        [self addSubview:_valueLabel];

        _subtitleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _subtitleLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:11.5f] ?: [UIFont systemFontOfSize:11.5f];
        _subtitleLabel.textAlignment = NSTextAlignmentCenter;
        [self addSubview:_subtitleLabel];

        [self applyTheme:_theme];
    }
    return self;
}

- (void)setTitle:(NSString *)title {
    _title = [title copy] ?: @"";
    self.titleLabel.text = [_title uppercaseString];
}

- (void)setValueText:(nullable NSString *)valueText {
    _valueText = [valueText copy];
    self.valueLabel.text = _valueText ?: [NSString stringWithFormat:@"%.0f%%", self.value * 100.0];
}

- (void)setSubtitleText:(nullable NSString *)subtitleText {
    _subtitleText = [subtitleText copy];
    self.subtitleLabel.text = _subtitleText;
}

- (void)setWarningThreshold:(double)warningThreshold {
    _warningThreshold = warningThreshold;
    [self updateProgressColor];
}

- (void)setDangerThreshold:(double)dangerThreshold {
    _dangerThreshold = dangerThreshold;
    [self updateProgressColor];
}

- (void)setValue:(double)value {
    [self setValue:value animated:NO];
}

- (void)setValue:(double)value animated:(BOOL)animated {
    if (!isfinite(value)) value = 0.0;
    if (value < 0.0) value = 0.0;
    if (value > 1.0) value = 1.0;
    _value = value;

    if (!self.valueText) {
        self.valueLabel.text = [NSString stringWithFormat:@"%.0f%%", value * 100.0];
    }
    [self updateProgressColor];

    if (animated) {
        CAShapeLayer *pres = (CAShapeLayer *)self.progressLayer.presentationLayer;
        CGFloat fromVal = pres ? pres.strokeEnd : self.progressLayer.strokeEnd;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        self.progressLayer.strokeEnd = (CGFloat)value;
        [CATransaction commit];
        CABasicAnimation *anim = [CABasicAnimation animationWithKeyPath:@"strokeEnd"];
        anim.fromValue = @(fromVal);
        anim.toValue = @((CGFloat)value);
        anim.duration = 0.22;
        anim.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];
        [self.progressLayer addAnimation:anim forKey:@"k93ArcStroke"];
    } else {
        [self.progressLayer removeAnimationForKey:@"k93ArcStroke"];
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        self.progressLayer.strokeEnd = (CGFloat)value;
        [CATransaction commit];
    }
}

- (void)updateProgressColor {
    UIColor *col = self.theme.chartLine1Color;
    if (self.value >= self.dangerThreshold) {
        col = self.theme.dangerColor;
    } else if (self.value >= self.warningThreshold) {
        col = self.theme.warningColor;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.progressLayer.strokeColor = col.CGColor;
    [CATransaction commit];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    self.backgroundColor = self.theme.elevatedColor;
    self.layer.borderColor = self.theme.hairlineColor.CGColor;
    self.titleLabel.textColor = self.theme.mutedColor;
    self.valueLabel.textColor = self.theme.primaryOnGlassColor;
    self.subtitleLabel.textColor = self.theme.mutedColor;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.trackLayer.strokeColor = self.theme.gridLineColor.CGColor;
    [CATransaction commit];
    [self updateProgressColor];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 60.0f || h < 60.0f) return;

    self.titleLabel.frame = CGRectMake(10.0f, 12.0f, w - 20.0f, 16.0f);

    CGFloat availH = MAX(40.0f, h - 36.0f);
    CGFloat radius = floorf((float)(MIN(w - 32.0f, availH - 12.0f) * 0.5f));
    radius = MAX(22.0f, radius);
    CGPoint center = CGPointMake(floorf((float)(w * 0.5f)), floorf((float)(30.0f + availH * 0.52f)));

    if (!CGSizeEqualToSize(self.bounds.size, _lastBoundsSize)) {
        _lastBoundsSize = self.bounds.size;
        CGFloat startAng = (CGFloat)(M_PI * 0.78);
        CGFloat endAng   = (CGFloat)(M_PI * 2.22);
        UIBezierPath *arc = [UIBezierPath bezierPathWithArcCenter:center
                                                           radius:radius
                                                       startAngle:startAng
                                                         endAngle:endAng
                                                        clockwise:YES];
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        self.trackLayer.frame = self.bounds;
        self.progressLayer.frame = self.bounds;
        self.trackLayer.path = arc.CGPath;
        self.progressLayer.path = arc.CGPath;
        [CATransaction commit];
    }

    CGFloat labelW = MAX(48.0f, radius * 1.45f);
    self.valueLabel.frame = CGRectMake(floorf((float)(center.x - labelW * 0.5f)),
                                       floorf((float)(center.y - 14.0f)),
                                       labelW, 24.0f);
    CGFloat subW = MIN(w - 20.0f, MAX(56.0f, radius * 1.45f));
    self.subtitleLabel.frame = CGRectMake(floorf((float)(center.x - subW * 0.5f)),
                                          floorf((float)(center.y + 12.0f)),
                                          subW, 16.0f);
}

@end

#pragma mark - K93DashboardGridView

@protocol K93DashboardTopInsetProvider <NSObject>
@property (nonatomic, assign, readonly) CGFloat topContentInset;
@end

@interface K93GridEntry : NSObject
@property (nonatomic, strong) UIView *tileView;
@property (nonatomic, assign) K93GridSpan landscapeSpan;
@property (nonatomic, assign) K93GridSpan portraitSpan;
@property (nonatomic, assign) BOOL hasCustomPortraitSpan;
@end

@implementation K93GridEntry
@end

@interface K93DashboardGridView ()
@property (nonatomic, strong, readwrite) UIScrollView *scrollView;
@property (nonatomic, strong) NSMutableArray<K93GridEntry *> *entries;
@property (nonatomic, assign, readwrite) UIEdgeInsets effectiveGridInsets;
@property (nonatomic, assign, readwrite) BOOL isPortraitLayout;
@property (nonatomic, assign) CGSize lastLayoutSize;
@property (nonatomic, assign) BOOL lastLayoutWasPortrait;
@end

@implementation K93DashboardGridView

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithFrame:frame theme:nil];
}

- (instancetype)initWithFrame:(CGRect)frame theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:frame];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _columns = 12;
        _rows = 8;
        _cellGap = 12.0f;
        _gridInsets = UIEdgeInsetsMake(16.0f, 16.0f, 16.0f, 16.0f);
        _portraitGridInsets = _gridInsets;
        _hasPortraitGridInsets = NO;
        _topContentInset = 0.0f;
        _automaticallyAdjustsForShellChrome = YES;
        _effectiveGridInsets = _gridInsets;
        _isPortraitLayout = NO;
        _lastLayoutSize = CGSizeZero;
        _lastLayoutWasPortrait = NO;
        _entries = [NSMutableArray array];

        _scrollView = [[UIScrollView alloc] initWithFrame:self.bounds];
        _scrollView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _scrollView.showsHorizontalScrollIndicator = NO;
        _scrollView.alwaysBounceVertical = NO;
        [self addSubview:_scrollView];

        [self applyTheme:_theme];

        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(handleThemeNotification:)
                                                     name:K93ThemeDidChangeNotification
                                                   object:nil];
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)didMoveToSuperview {
    [super didMoveToSuperview];
    if (self.superview) {
        [self setNeedsLayout];
    }
}

- (void)didMoveToWindow {
    [super didMoveToWindow];
    if (self.window) {
        [self setNeedsLayout];
    }
}

- (void)handleThemeNotification:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (NSArray<UIView *> *)tileViews {
    NSMutableArray<UIView *> *views = [NSMutableArray arrayWithCapacity:self.entries.count];
    for (K93GridEntry *e in self.entries) {
        [views addObject:e.tileView];
    }
    return [views copy];
}

- (void)addTileView:(UIView *)tileView span:(K93GridSpan)span {
    if (!tileView) return;
    K93GridEntry *existing = nil;
    for (K93GridEntry *e in self.entries) {
        if (e.tileView == tileView) {
            existing = e;
            break;
        }
    }
    K93GridEntry *e = existing ?: [[K93GridEntry alloc] init];
    e.tileView = tileView;
    e.landscapeSpan = span;
    e.portraitSpan = span;
    e.hasCustomPortraitSpan = NO;
    if (!existing) {
        [self.entries addObject:e];
    }
    if (tileView.superview != self.scrollView) {
        [self.scrollView addSubview:tileView];
    }
    if ([tileView respondsToSelector:@selector(applyTheme:)]) {
        [(id)tileView applyTheme:self.theme];
    }
    [self setNeedsLayout];
}

- (void)addTileView:(UIView *)tileView
      landscapeSpan:(K93GridSpan)landscapeSpan
       portraitSpan:(K93GridSpan)portraitSpan {
    if (!tileView) return;
    K93GridEntry *existing = nil;
    for (K93GridEntry *e in self.entries) {
        if (e.tileView == tileView) {
            existing = e;
            break;
        }
    }
    K93GridEntry *e = existing ?: [[K93GridEntry alloc] init];
    e.tileView = tileView;
    e.landscapeSpan = landscapeSpan;
    e.portraitSpan = portraitSpan;
    e.hasCustomPortraitSpan = YES;
    if (!existing) {
        [self.entries addObject:e];
    }
    if (tileView.superview != self.scrollView) {
        [self.scrollView addSubview:tileView];
    }
    if ([tileView respondsToSelector:@selector(applyTheme:)]) {
        [(id)tileView applyTheme:self.theme];
    }
    [self setNeedsLayout];
}

- (void)removeAllTileViews {
    for (K93GridEntry *e in self.entries) {
        [e.tileView removeFromSuperview];
    }
    [self.entries removeAllObjects];
    [self setNeedsLayout];
}

- (void)setColumns:(NSInteger)columns {
    _columns = MAX(1, columns);
    [self setNeedsLayout];
}

- (void)setRows:(NSInteger)rows {
    _rows = MAX(1, rows);
    [self setNeedsLayout];
}

- (void)setCellGap:(CGFloat)cellGap {
    _cellGap = MAX(0.0f, cellGap);
    [self setNeedsLayout];
}

- (void)setGridInsets:(UIEdgeInsets)gridInsets {
    _gridInsets = gridInsets;
    [self setNeedsLayout];
}

- (void)setPortraitGridInsets:(UIEdgeInsets)portraitGridInsets {
    _portraitGridInsets = portraitGridInsets;
    _hasPortraitGridInsets = YES;
    [self setNeedsLayout];
}

- (void)setHasPortraitGridInsets:(BOOL)hasPortraitGridInsets {
    _hasPortraitGridInsets = hasPortraitGridInsets;
    [self setNeedsLayout];
}

- (void)setTopContentInset:(CGFloat)topContentInset {
    CGFloat clamped = MAX(0.0f, topContentInset);
    if (fabs((double)(_topContentInset - clamped)) < 0.5) return;
    _topContentInset = clamped;
    [self setNeedsLayout];
}

- (void)setAutomaticallyAdjustsForShellChrome:(BOOL)automaticallyAdjustsForShellChrome {
    if (_automaticallyAdjustsForShellChrome == automaticallyAdjustsForShellChrome) return;
    _automaticallyAdjustsForShellChrome = automaticallyAdjustsForShellChrome;
    [self setNeedsLayout];
}

- (CGFloat)detectedShellTopInset {
    CGFloat found = 0.0f;
    UIResponder *responder = self.nextResponder;
    NSInteger hops = 0;
    while (responder && hops < 16) {
        if ([responder isKindOfClass:[UIViewController class]]) {
            UIViewController *vc = (UIViewController *)responder;
            NSInteger vcHops = 0;
            while (vc && vcHops < 8) {
                if ([vc respondsToSelector:@selector(topContentInset)]) {
                    CGFloat inset = [(id<K93DashboardTopInsetProvider>)vc topContentInset];
                    if (inset > 0.0f) {
                        if (vc.isViewLoaded && [self isDescendantOfView:vc.view]) {
                            CGRect myRectInVC = [self convertRect:self.bounds toView:vc.view];
                            CGFloat overlap = inset - CGRectGetMinY(myRectInVC);
                            if (overlap > found) {
                                found = overlap;
                            }
                        } else if (inset > found) {
                            found = inset;
                        }
                    }
                }
                vc = vc.parentViewController;
                vcHops++;
            }
            break;
        }
        responder = responder.nextResponder;
        hops++;
    }
    return MAX(0.0f, found);
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    self.backgroundColor = self.theme.canvasColor;
    self.scrollView.backgroundColor = self.theme.canvasColor;
    self.scrollView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;
    for (K93GridEntry *e in self.entries) {
        if ([e.tileView respondsToSelector:@selector(applyTheme:)]) {
            [(id)e.tileView applyTheme:self.theme];
        }
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.bounds));
    if (w < 80.0f || h < 80.0f) return;

    self.scrollView.frame = self.bounds;
    BOOL isPortrait = (h > w + 20.0f);
    self.isPortraitLayout = isPortrait;

    NSInteger cols = MAX(1, self.columns);
    NSInteger rows = MAX(1, self.rows);
    CGFloat gap = floorf((float)MAX(0.0f, self.cellGap));

    UIEdgeInsets ins = (isPortrait && self.hasPortraitGridInsets) ? self.portraitGridInsets : self.gridInsets;
    CGFloat shellTop = self.automaticallyAdjustsForShellChrome ? [self detectedShellTopInset] : 0.0f;
    CGFloat minTop = MAX(self.topContentInset, shellTop);
    if (minTop > 0.0f) {
        CGFloat requiredTop = ceilf((float)minTop) + 4.0f;
        if (ins.top < requiredTop) {
            ins.top = requiredTop;
        }
    }
    self.effectiveGridInsets = ins;

    CGFloat scrollTopInset = MAX(0.0f, self.scrollView.contentInset.top);
    CGFloat scrollBottomInset = MAX(0.0f, self.scrollView.contentInset.bottom);
    CGFloat layoutTop = (scrollTopInset > 0.5f) ? MAX(16.0f, ins.top - scrollTopInset) : ins.top;

    UIEdgeInsets indInsets = UIEdgeInsetsMake(MAX(ins.top, scrollTopInset), 0.0f,
                                              MAX(ins.bottom, scrollBottomInset), 0.0f);
    if (!UIEdgeInsetsEqualToEdgeInsets(self.scrollView.scrollIndicatorInsets, indInsets)) {
        self.scrollView.scrollIndicatorInsets = indInsets;
    }

    CGFloat innerW = MAX(60.0f, w - ins.left - ins.right);
    CGFloat visibleH = MAX(1.0f, h - scrollTopInset - scrollBottomInset);
    CGFloat innerH = MAX(60.0f, visibleH - layoutTop - ins.bottom);

    /* Exact integer-aligned cell pitch */
    CGFloat colW = MAX(1.0f, floorf((float)((innerW - gap * (CGFloat)(cols - 1)) / (CGFloat)cols)));
    CGFloat rowH = isPortrait
        ? MAX(64.0f, floorf((float)((innerH - gap * (CGFloat)(rows - 1)) / (CGFloat)rows)))
        : floorf((float)((innerH - gap * (CGFloat)(rows - 1)) / (CGFloat)rows));
    rowH = MAX(44.0f, rowH);

    /* Re-center residual integer pixels horizontally */
    CGFloat usedW = colW * (CGFloat)cols + gap * (CGFloat)(cols - 1);
    CGFloat originX = ins.left + floorf((float)((innerW - usedW) * 0.5f));
    CGFloat maxBottom = layoutTop;

    for (K93GridEntry *e in self.entries) {
        K93GridSpan sp = (isPortrait && e.hasCustomPortraitSpan) ? e.portraitSpan : e.landscapeSpan;
        NSInteger c = MAX(0, MIN(cols - 1, sp.col));
        NSInteger r = MAX(0, sp.row);
        NSInteger cs = MAX(1, MIN(cols - c, sp.colSpan));
        NSInteger rs = MAX(1, sp.rowSpan);

        CGFloat tx = originX + (CGFloat)c * (colW + gap);
        CGFloat ty = layoutTop + (CGFloat)r * (rowH + gap);
        CGFloat tw = (CGFloat)cs * colW + (CGFloat)(cs - 1) * gap;
        CGFloat th = (CGFloat)rs * rowH + (CGFloat)(rs - 1) * gap;

        CGRect newFrame = CGRectMake(floorf((float)tx), floorf((float)ty),
                                     floorf((float)tw), floorf((float)th));
        if (!CGRectEqualToRect(e.tileView.frame, newFrame)) {
            e.tileView.frame = newFrame;
            [e.tileView setNeedsLayout];
        }
        CGFloat b = ty + th;
        if (b > maxBottom) maxBottom = b;
    }

    CGFloat contentH = MAX(visibleH, maxBottom + ins.bottom);
    self.scrollView.contentSize = CGSizeMake(w, contentH);
    BOOL canScroll = (contentH > visibleH + 2.0f);
    self.scrollView.scrollEnabled = canScroll;

    BOOL orientationChanged = (self.lastLayoutSize.width > 0.0f && self.lastLayoutWasPortrait != isPortrait);
    CGFloat minOffsetY = -scrollTopInset;
    CGFloat maxOffsetY = MAX(minOffsetY, contentH - h + scrollBottomInset);
    CGFloat curY = self.scrollView.contentOffset.y;
    if (!canScroll || orientationChanged) {
        if (fabs((double)(curY - minOffsetY)) > 0.5) {
            self.scrollView.contentOffset = CGPointMake(0.0f, minOffsetY);
        }
    } else {
        CGFloat clampedY = MAX(minOffsetY, MIN(maxOffsetY, curY));
        if (fabs((double)(curY - clampedY)) > 0.5) {
            self.scrollView.contentOffset = CGPointMake(0.0f, clampedY);
        }
    }
    self.lastLayoutSize = CGSizeMake(w, h);
    self.lastLayoutWasPortrait = isPortrait;
}

@end
