#import "K93SettingsFormViewController.h"
#import "K93GlassAssetFactory.h"
#import <QuartzCore/QuartzCore.h>
#import <math.h>

static UIImage *k93_formStretchImage(UIColor * _Nullable fillColor,
                                     UIColor * _Nullable borderColor,
                                     CGFloat radius) {
    const CGFloat w = 24.0f;
    const CGFloat h = 24.0f;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(w, h), NO, 1.0f);
    CGRect r = CGRectMake(0.5f, 0.5f, w - 1.0f, h - 1.0f);
    UIBezierPath *path = [UIBezierPath bezierPathWithRoundedRect:r cornerRadius:MAX(1.0f, radius - 0.5f)];
    if (fillColor) {
        [fillColor setFill];
        [path fill];
    }
    if (borderColor) {
        [borderColor setStroke];
        path.lineWidth = 1.0f;
        [path stroke];
    }
    UIImage *raw = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    CGFloat cap = MIN(radius, 10.0f);
    return [raw resizableImageWithCapInsets:UIEdgeInsetsMake(cap, cap, cap, cap)
                               resizingMode:UIImageResizingModeStretch];
}

#pragma mark - K93OptionPickerSheetController

@interface K93OptionPickerSheetController ()
@property (nonatomic, strong, readwrite) K93WheelRollerView *pickerView;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *messageLabel;
@property (nonatomic, strong) UIView *headerDivider;
@property (nonatomic, strong) UIView *buttonDivider;
@property (nonatomic, strong) UIButton *cancelButton;
@property (nonatomic, strong) UIButton *confirmButton;
@end

@implementation K93OptionPickerSheetController

- (instancetype)initWithTitle:(nullable NSString *)title
                      message:(nullable NSString *)message
                      options:(NSArray<NSString *> *)options
                selectedIndex:(NSInteger)selectedIndex
                 confirmTitle:(nullable NSString *)confirmTitle
                        theme:(nullable K93Theme *)theme {
    self = [super initWithTheme:theme];
    if (self) {
        _pickerTitle = [title copy];
        _pickerMessage = [message copy];
        _options = [options copy] ?: @[];
        if (_options.count > 0) {
            _selectedIndex = MAX(0, MIN((NSInteger)_options.count - 1, selectedIndex));
        } else {
            _selectedIndex = 0;
        }
        _confirmTitle = (confirmTitle.length > 0) ? [confirmTitle copy] : @"Select";
        _cancelTitle = @"Cancel";
        _preferredWidth = 360.0f;
        self.automaticallyAdjustsScrollViewInsets = NO;
    }
    return self;
}

- (void)dealloc {
    _pickerView.titleForRow = nil;
    _pickerView.onSelectedRowChanged = nil;
}

+ (instancetype)presentOptionPickerFrom:(UIViewController *)presenter
                                  title:(nullable NSString *)title
                                message:(nullable NSString *)message
                                options:(NSArray<NSString *> *)options
                          selectedIndex:(NSInteger)selectedIndex
                           confirmTitle:(nullable NSString *)confirmTitle
                                  theme:(nullable K93Theme *)theme
                              onConfirm:(void (^)(NSInteger selectedIndex, NSString *selectedOption))onConfirm {
    K93OptionPickerSheetController *sheet =
        [[K93OptionPickerSheetController alloc] initWithTitle:title
                                                      message:message
                                                      options:options
                                                selectedIndex:selectedIndex
                                                 confirmTitle:confirmTitle
                                                        theme:theme];
    sheet.onConfirm = onConfirm;
    [sheet presentFromViewController:presenter];
    return sheet;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    UIView *card = self.cardContainerView;

    self.titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:17.0f] ?: [UIFont boldSystemFontOfSize:17.0f];
    self.titleLabel.textAlignment = NSTextAlignmentCenter;
    self.titleLabel.numberOfLines = 2;
    self.titleLabel.text = self.pickerTitle;
    [card addSubview:self.titleLabel];

    self.messageLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    self.messageLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
    self.messageLabel.textAlignment = NSTextAlignmentCenter;
    self.messageLabel.numberOfLines = 2;
    self.messageLabel.text = self.pickerMessage;
    [card addSubview:self.messageLabel];

    self.headerDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [card addSubview:self.headerDivider];

    self.pickerView = [[K93WheelRollerView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 320.0f, 180.0f) theme:self.theme];
    self.pickerView.rowHeight = 36.0f;
    self.pickerView.numberOfRows = (NSInteger)self.options.count;
    __weak typeof(self) weakSelf = self;
    self.pickerView.titleForRow = ^NSString *(NSInteger row) {
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf || row < 0 || row >= (NSInteger)strongSelf.options.count) return @"";
        return strongSelf.options[(NSUInteger)row];
    };
    self.pickerView.onSelectedRowChanged = ^(NSInteger row) {
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (!strongSelf) return;
        if (strongSelf.options.count > 0) {
            strongSelf->_selectedIndex = MAX(0, MIN((NSInteger)strongSelf.options.count - 1, row));
        } else {
            strongSelf->_selectedIndex = 0;
        }
    };
    [card addSubview:self.pickerView];

    self.buttonDivider = [[UIView alloc] initWithFrame:CGRectZero];
    [card addSubview:self.buttonDivider];

    self.cancelButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.cancelButton setTitle:self.cancelTitle forState:UIControlStateNormal];
    self.cancelButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
    [self.cancelButton addTarget:self action:@selector(handleCancelTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.cancelButton];

    self.confirmButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [self.confirmButton setTitle:self.confirmTitle forState:UIControlStateNormal];
    self.confirmButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f];
    [self.confirmButton addTarget:self action:@selector(handleConfirmTap:) forControlEvents:UIControlEventTouchUpInside];
    [card addSubview:self.confirmButton];

    [self applyTheme:self.theme];
    [self syncSelectionAnimated:NO];
}

- (void)setOptions:(NSArray<NSString *> *)options {
    _options = [options copy] ?: @[];
    if (self.isViewLoaded) {
        [self syncSelectionAnimated:NO];
    }
}

- (void)setSelectedIndex:(NSInteger)selectedIndex {
    if (self.options.count > 0) {
        _selectedIndex = MAX(0, MIN((NSInteger)self.options.count - 1, selectedIndex));
    } else {
        _selectedIndex = 0;
    }
    if (self.isViewLoaded && self.pickerView && self.options.count > 0 &&
        self.pickerView.selectedRow != _selectedIndex) {
        [self.pickerView selectRow:_selectedIndex animated:NO];
    }
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self syncSelectionAnimated:NO];
}

- (void)syncSelectionAnimated:(BOOL)animated {
    self.pickerView.numberOfRows = (NSInteger)self.options.count;
    [self.pickerView reloadData];
    if (self.options.count > 0) {
        NSInteger clamped = MAX(0, MIN((NSInteger)self.options.count - 1, _selectedIndex));
        _selectedIndex = clamped;
        [self.pickerView selectRow:clamped animated:animated];
    }
    self.confirmButton.enabled = (self.options.count > 0);
    self.confirmButton.alpha = (self.options.count > 0) ? 1.0f : 0.4f;
}

- (void)applyTheme:(K93Theme *)theme {
    [super applyTheme:theme];
    if (!self.isViewLoaded || !self.pickerView) return;

    self.titleLabel.textColor = self.theme.primaryOnGlassColor;
    self.messageLabel.textColor = self.theme.secondaryOnGlassColor;
    self.headerDivider.backgroundColor = self.theme.hairlineColor;
    self.buttonDivider.backgroundColor = self.theme.hairlineColor;

    UIImage *subtleHl = k93_formStretchImage(self.theme.activePillFillColor, nil, 10.0f);
    [self.cancelButton setTitleColor:self.theme.secondaryOnGlassColor forState:UIControlStateNormal];
    [self.cancelButton setBackgroundImage:subtleHl forState:UIControlStateHighlighted];

    UIImage *primaryBg = k93_formStretchImage(self.theme.accentOnGlassColor, nil, 10.0f);
    UIImage *primaryHl = k93_formStretchImage([self.theme.accentOnGlassColor colorWithAlphaComponent:0.80f], nil, 10.0f);
    [self.confirmButton setBackgroundImage:primaryBg forState:UIControlStateNormal];
    [self.confirmButton setBackgroundImage:primaryHl forState:UIControlStateHighlighted];
    [self.confirmButton setTitleColor:self.theme.onAccentButtonColor forState:UIControlStateNormal];

    [self.pickerView applyTheme:self.theme];
}

- (CGFloat)computedHeaderHeightForWidth:(CGFloat)width {
    CGFloat innerW = MAX(120.0f, width - 40.0f);
    CGFloat h = 16.0f;
    if (self.pickerTitle.length > 0) {
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        h += ceilf((float)sz.height);
    }
    if (self.pickerMessage.length > 0) {
        if (self.pickerTitle.length > 0) h += 4.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        h += ceilf((float)sz.height);
    }
    h += 14.0f;
    return h;
}

- (CGRect)targetCardFrameForContainerBounds:(CGRect)bounds keyboardOverlap:(CGFloat)keyboardOverlap {
    CGFloat w = floorf((float)MIN(self.preferredWidth, bounds.size.width - 32.0f));
    CGFloat headerH = [self computedHeaderHeightForWidth:w];
    CGFloat wheelH = 188.0f;
    CGFloat buttonAreaH = 68.0f;
    CGFloat totalH = headerH + 1.0f + wheelH + 1.0f + buttonAreaH;
    CGFloat maxH = floorf((float)(bounds.size.height - keyboardOverlap - 44.0f));
    CGFloat h = floorf((float)MIN(totalH, maxH));
    CGFloat availH = MAX(h + 24.0f, bounds.size.height - keyboardOverlap);
    CGFloat x = floorf((float)((bounds.size.width - w) * 0.5f));
    CGFloat y = floorf((float)MAX(28.0f, (availH - h) * 0.5f));
    return CGRectMake(x, y, w, h);
}

- (void)layoutCardContents {
    if (!self.isViewLoaded) return;
    CGRect b = self.cardContainerView.bounds;
    CGFloat w = floorf((float)b.size.width);
    CGFloat h = floorf((float)b.size.height);
    if (w < 120.0f || h < 120.0f) return;

    CGFloat innerW = MAX(100.0f, w - 40.0f);
    CGFloat y = 16.0f;

    if (self.pickerTitle.length > 0) {
        self.titleLabel.hidden = NO;
        CGSize sz = [self.titleLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        self.titleLabel.frame = CGRectMake(20.0f, y, innerW, ceilf((float)sz.height));
        y += ceilf((float)sz.height);
    } else {
        self.titleLabel.hidden = YES;
    }

    if (self.pickerMessage.length > 0) {
        self.messageLabel.hidden = NO;
        if (self.pickerTitle.length > 0) y += 4.0f;
        CGSize sz = [self.messageLabel sizeThatFits:CGSizeMake(innerW, 60.0f)];
        self.messageLabel.frame = CGRectMake(20.0f, y, innerW, ceilf((float)sz.height));
        y += ceilf((float)sz.height);
    } else {
        self.messageLabel.hidden = YES;
    }

    y += 14.0f;
    self.headerDivider.frame = CGRectMake(1.0f, y, w - 2.0f, 1.0f);
    y += 1.0f;

    CGFloat dividerY = h - 69.0f;
    CGFloat wheelAvailH = MAX(72.0f, dividerY - y - 16.0f);
    CGFloat wheelH = MIN(172.0f, wheelAvailH);
    CGFloat wheelY = y + floorf((float)((dividerY - y - wheelH) * 0.5f));
    self.pickerView.frame = CGRectMake(16.0f, wheelY, w - 32.0f, wheelH);

    self.buttonDivider.frame = CGRectMake(1.0f, dividerY, w - 2.0f, 1.0f);
    CGFloat pad = 16.0f;
    CGFloat gap = 12.0f;
    CGFloat bw = floorf((float)((w - pad * 2.0f - gap) * 0.5f));
    self.cancelButton.frame = CGRectMake(pad, dividerY + 13.0f, bw, 44.0f);
    self.confirmButton.frame = CGRectMake(pad + bw + gap, dividerY + 13.0f, w - pad * 2.0f - bw - gap, 44.0f);
}

- (void)handleBackgroundTapDismiss {
    [self handleCancelTap:nil];
}

- (void)handleCancelTap:(id)sender {
    (void)sender;
    void (^cancelBlock)(void) = [self.onCancel copy];
    self.onConfirm = nil;
    self.onCancel = nil;
    [self dismissOverlayWithCompletion:^{
        if (cancelBlock) cancelBlock();
    }];
}

- (void)handleConfirmTap:(id)sender {
    (void)sender;
    if (self.options.count == 0) {
        [self handleCancelTap:nil];
        return;
    }
    NSInteger rawIdx = self.pickerView ? self.pickerView.selectedRow : self.selectedIndex;
    NSInteger idx = MAX(0, MIN((NSInteger)self.options.count - 1, rawIdx));
    NSString *opt = self.options[(NSUInteger)idx];
    _selectedIndex = idx;
    void (^confirmBlock)(NSInteger, NSString *) = [self.onConfirm copy];
    self.onConfirm = nil;
    self.onCancel = nil;
    [self dismissOverlayWithCompletion:^{
        if (confirmBlock) confirmBlock(idx, opt);
    }];
}

@end

#pragma mark - K93FormRow & K93FormSection

@implementation K93FormRow

- (instancetype)init {
    self = [super init];
    if (self) {
        _key = @"";
        _title = @"";
        _enabled = YES;
        _keyboardType = UIKeyboardTypeDefault;
        _autocapitalizationType = UITextAutocapitalizationTypeNone;
        _autocorrectionType = UITextAutocorrectionTypeNo;
        _clearButtonMode = UITextFieldViewModeWhileEditing;
        _pickerPresentation = K93FormPickerPresentationSheet;
        _minimumValue = 0;
        _maximumValue = 100;
        _stepperStep = 1;
        _actionStyle = K93FormActionStyleDefault;
    }
    return self;
}

- (BOOL)boolValue {
    if ([self.value respondsToSelector:@selector(boolValue)]) {
        return [self.value boolValue];
    }
    return NO;
}

- (void)setBoolValue:(BOOL)boolValue {
    self.value = @(boolValue);
}

- (NSInteger)integerValue {
    if ([self.value respondsToSelector:@selector(integerValue)]) {
        return [self.value integerValue];
    }
    return 0;
}

- (void)setIntegerValue:(NSInteger)integerValue {
    self.value = @(integerValue);
}

- (nullable NSString *)stringValue {
    if (!self.value) return nil;
    if ([self.value isKindOfClass:[NSString class]]) {
        return (NSString *)self.value;
    }
    return [self.value description];
}

- (void)setStringValue:(nullable NSString *)stringValue {
    self.value = [stringValue copy];
}

+ (instancetype)toggleRowWithKey:(NSString *)key
                           title:(NSString *)title
                           value:(BOOL)value
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypeToggle;
    r.title = title ?: @"";
    r.value = @(value);
    r.onValueChanged = onChange;
    return r;
}

+ (instancetype)pickerRowWithKey:(NSString *)key
                           title:(NSString *)title
                         options:(NSArray<NSString *> *)options
                   selectedIndex:(NSInteger)selectedIndex
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypePicker;
    r.title = title ?: @"";
    r.options = options ?: @[];
    NSInteger clamped = (r.options.count > 0) ? MAX(0, MIN((NSInteger)r.options.count - 1, selectedIndex)) : 0;
    r.value = @(clamped);
    r.onValueChanged = onChange;
    return r;
}

+ (instancetype)textRowWithKey:(NSString *)key
                         title:(NSString *)title
                         value:(nullable NSString *)value
                   placeholder:(nullable NSString *)placeholder
                  keyboardType:(UIKeyboardType)keyboardType
                      onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypeText;
    r.title = title ?: @"";
    r.value = value ? [value copy] : @"";
    r.placeholder = placeholder;
    r.keyboardType = keyboardType;
    r.onValueChanged = onChange;
    return r;
}

+ (instancetype)secretRowWithKey:(NSString *)key
                           title:(NSString *)title
                           value:(nullable NSString *)value
                     placeholder:(nullable NSString *)placeholder
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypeSecret;
    r.title = title ?: @"";
    r.value = value ? [value copy] : @"";
    r.placeholder = placeholder;
    r.secretRevealed = NO;
    r.clearButtonMode = UITextFieldViewModeNever;
    r.onValueChanged = onChange;
    return r;
}

+ (instancetype)segmentedRowWithKey:(NSString *)key
                              title:(NSString *)title
                            options:(NSArray<NSString *> *)options
                      selectedIndex:(NSInteger)selectedIndex
                           onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypeSegmented;
    r.title = title ?: @"";
    r.options = options ?: @[];
    NSInteger clamped = (r.options.count > 0) ? MAX(0, MIN((NSInteger)r.options.count - 1, selectedIndex)) : 0;
    r.value = @(clamped);
    r.onValueChanged = onChange;
    return r;
}

+ (instancetype)numberRowWithKey:(NSString *)key
                           title:(NSString *)title
                           value:(NSInteger)value
                             min:(NSInteger)minValue
                             max:(NSInteger)maxValue
                            step:(NSInteger)stepperStep
                            unit:(nullable NSString *)unitLabel
                        onChange:(nullable void (^)(K93FormRow *row, id _Nullable newValue))onChange {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypeNumber;
    r.title = title ?: @"";
    r.minimumValue = MIN(minValue, maxValue);
    r.maximumValue = MAX(minValue, maxValue);
    r.stepperStep = MAX(1, stepperStep);
    r.unitLabel = unitLabel;
    r.value = @(MAX(r.minimumValue, MIN(r.maximumValue, value)));
    r.onValueChanged = onChange;
    return r;
}

+ (instancetype)actionRowWithKey:(NSString *)key
                           title:(NSString *)title
                        iconName:(nullable NSString *)iconName
                           style:(K93FormActionStyle)style
                        onAction:(nullable void (^)(K93FormRow *row))onAction {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypeAction;
    r.title = title ?: @"";
    r.iconName = iconName;
    r.actionStyle = style;
    r.onAction = onAction;
    return r;
}

+ (instancetype)infoRowWithKey:(NSString *)key
                         title:(NSString *)title
                        detail:(nullable NSString *)detail {
    K93FormRow *r = [[K93FormRow alloc] init];
    r.key = key ?: @"";
    r.type = K93FormRowTypeInfo;
    r.title = title ?: @"";
    r.detailText = detail;
    r.value = detail;
    return r;
}

@end

@implementation K93FormSection

+ (instancetype)sectionWithTitle:(nullable NSString *)title
                          footer:(nullable NSString *)footer
                            rows:(NSArray<K93FormRow *> *)rows {
    K93FormSection *sec = [[K93FormSection alloc] init];
    sec.title = title;
    sec.footer = footer;
    sec.rows = rows ?: @[];
    return sec;
}

+ (instancetype)sectionWithTitle:(nullable NSString *)title
                            rows:(NSArray<K93FormRow *> *)rows {
    return [self sectionWithTitle:title footer:nil rows:rows];
}

@end

#pragma mark - Internal Table Cells (Zero-FBO, Zero cornerRadius+masksToBounds)

@interface K93FormBaseCell : UITableViewCell
@property (nonatomic, strong) UIImageView *leadingIconView;
@property (nonatomic, strong) UILabel *rowTitleLabel;
@property (nonatomic, strong) UILabel *rowSubtitleLabel;
@property (nonatomic, strong) UILabel *rowErrorLabel;
@property (nonatomic, copy, nullable) NSString *rowKey;
@property (nonatomic, assign) BOOL hasLeadingIcon;
@property (nonatomic, assign) BOOL hasSubtitle;
@property (nonatomic, assign) BOOL hasError;
- (void)configureCommonWithRow:(K93FormRow *)row theme:(K93Theme *)theme;
- (CGFloat)titleOriginX;
- (void)layoutLeftLabelsInWidth:(CGFloat)availW topHeight:(CGFloat)topH;
- (void)layoutErrorLabelForWidth:(CGFloat)w height:(CGFloat)h;
@end

@implementation K93FormBaseCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectedBackgroundView = [[UIView alloc] initWithFrame:CGRectZero];

        _leadingIconView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _leadingIconView.contentMode = UIViewContentModeCenter;
        _leadingIconView.userInteractionEnabled = NO;
        _leadingIconView.hidden = YES;
        [self.contentView addSubview:_leadingIconView];

        _rowTitleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _rowTitleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:14.5f] ?: [UIFont systemFontOfSize:14.5f];
        _rowTitleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        [self.contentView addSubview:_rowTitleLabel];

        _rowSubtitleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _rowSubtitleLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
        _rowSubtitleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        _rowSubtitleLabel.hidden = YES;
        [self.contentView addSubview:_rowSubtitleLabel];

        _rowErrorLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _rowErrorLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:11.5f] ?: [UIFont boldSystemFontOfSize:11.5f];
        _rowErrorLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        _rowErrorLabel.hidden = YES;
        [self.contentView addSubview:_rowErrorLabel];
    }
    return self;
}

- (void)configureCommonWithRow:(K93FormRow *)row theme:(K93Theme *)theme {
    self.rowKey = row.key;
    self.backgroundColor = theme.elevatedColor;
    self.contentView.backgroundColor = theme.elevatedColor;
    self.selectedBackgroundView.backgroundColor = theme.activePillFillColor;

    self.rowTitleLabel.text = row.title ?: @"";
    self.rowTitleLabel.textColor = row.enabled ? theme.inkColor : theme.mutedColor;

    self.hasSubtitle = (row.subtitle.length > 0);
    self.rowSubtitleLabel.text = row.subtitle;
    self.rowSubtitleLabel.textColor = theme.mutedColor;
    self.rowSubtitleLabel.hidden = !self.hasSubtitle;

    self.hasError = (row.validationError.length > 0);
    self.rowErrorLabel.text = row.validationError;
    self.rowErrorLabel.textColor = theme.dangerColor;
    self.rowErrorLabel.hidden = !self.hasError;

    if (row.iconName.length > 0) {
        UIColor *iconCol = row.enabled ? theme.accentColor : theme.mutedColor;
        self.leadingIconView.image = [K93GlassAssetFactory vectorIconNamed:row.iconName size:16.0f color:iconCol];
        self.hasLeadingIcon = (self.leadingIconView.image != nil);
        self.leadingIconView.hidden = !self.hasLeadingIcon;
    } else {
        self.leadingIconView.image = nil;
        self.hasLeadingIcon = NO;
        self.leadingIconView.hidden = YES;
    }
    self.userInteractionEnabled = row.enabled || row.type == K93FormRowTypeInfo;
}

- (CGFloat)titleOriginX {
    return self.hasLeadingIcon ? 42.0f : 16.0f;
}

- (void)layoutLeftLabelsInWidth:(CGFloat)availW topHeight:(CGFloat)topH {
    CGFloat x = [self titleOriginX];
    if (self.hasLeadingIcon) {
        self.leadingIconView.frame = CGRectMake(16.0f, floorf((float)((topH - 16.0f) * 0.5f)), 16.0f, 16.0f);
    }
    CGFloat w = MAX(40.0f, availW);
    if (self.hasSubtitle) {
        CGFloat y0 = floorf((float)((topH - 36.0f) * 0.5f));
        self.rowTitleLabel.frame = CGRectMake(x, y0, w, 20.0f);
        self.rowSubtitleLabel.frame = CGRectMake(x, y0 + 20.0f, w, 16.0f);
    } else {
        self.rowTitleLabel.frame = CGRectMake(x, floorf((float)((topH - 20.0f) * 0.5f)), w, 20.0f);
        self.rowSubtitleLabel.frame = CGRectZero;
    }
}

- (void)layoutErrorLabelForWidth:(CGFloat)w height:(CGFloat)h {
    if (self.hasError) {
        CGFloat x = [self titleOriginX];
        self.rowErrorLabel.frame = CGRectMake(x, h - 20.0f, MAX(40.0f, w - x - 16.0f), 16.0f);
    } else {
        self.rowErrorLabel.frame = CGRectZero;
    }
}

@end

@interface K93FormToggleCell : K93FormBaseCell
@property (nonatomic, strong) UISwitch *toggleSwitch;
@property (nonatomic, copy, nullable) void (^onToggle)(BOOL isOn);
@end

@implementation K93FormToggleCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        _toggleSwitch = [[UISwitch alloc] initWithFrame:CGRectZero];
        [_toggleSwitch addTarget:self action:@selector(handleSwitchChanged:) forControlEvents:UIControlEventValueChanged];
        [self.contentView addSubview:_toggleSwitch];
    }
    return self;
}

- (void)handleSwitchChanged:(UISwitch *)sw {
    if (self.onToggle) {
        self.onToggle(sw.isOn);
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    CGFloat topH = self.hasError ? (h - 20.0f) : h;
    CGSize swSize = self.toggleSwitch.bounds.size;
    CGFloat swX = floorf((float)(w - 16.0f - swSize.width));
    CGFloat swY = floorf((float)((topH - swSize.height) * 0.5f));
    self.toggleSwitch.frame = CGRectMake(swX, swY, swSize.width, swSize.height);
    CGFloat labelW = MAX(40.0f, swX - [self titleOriginX] - 12.0f);
    [self layoutLeftLabelsInWidth:labelW topHeight:topH];
    [self layoutErrorLabelForWidth:w height:h];
}

- (void)prepareForReuse {
    [super prepareForReuse];
    self.onToggle = nil;
    self.rowKey = nil;
}

@end

@interface K93FormSecureTextField : UITextField
@property (nonatomic, assign) BOOL blockSecretClipboardActions;
@end

@implementation K93FormSecureTextField

- (BOOL)canPerformAction:(SEL)action withSender:(nullable id)sender {
    if (self.blockSecretClipboardActions) {
        if (action == @selector(copy:) ||
            action == @selector(cut:) ||
            action == NSSelectorFromString(@"_share:") ||
            action == NSSelectorFromString(@"_define:") ||
            action == NSSelectorFromString(@"_lookup:")) {
            return NO;
        }
    }
    return [super canPerformAction:action withSender:sender];
}

@end

@interface K93FormTextCell : K93FormBaseCell
@property (nonatomic, strong) UIImageView *fieldBgView;
@property (nonatomic, strong) K93FormSecureTextField *textField;
@property (nonatomic, strong) UIButton *revealButton;
@property (nonatomic, assign) BOOL isSecretField;
@property (nonatomic, copy, nullable) void (^onTextChanged)(NSString *text);
@property (nonatomic, copy, nullable) void (^onRevealToggled)(BOOL revealed);
@end

@implementation K93FormTextCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;

        _fieldBgView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _fieldBgView.userInteractionEnabled = NO;
        [self.contentView addSubview:_fieldBgView];

        _textField = [[K93FormSecureTextField alloc] initWithFrame:CGRectZero];
        _textField.borderStyle = UITextBorderStyleNone;
        _textField.font = [UIFont fontWithName:@"HelveticaNeue" size:14.5f] ?: [UIFont systemFontOfSize:14.5f];
        [_textField addTarget:self action:@selector(handleEditingChanged:) forControlEvents:UIControlEventEditingChanged];
        [self.contentView addSubview:_textField];

        _revealButton = [UIButton buttonWithType:UIButtonTypeCustom];
        _revealButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
        _revealButton.hidden = YES;
        [_revealButton addTarget:self action:@selector(handleRevealTap:) forControlEvents:UIControlEventTouchUpInside];
        [self.contentView addSubview:_revealButton];
    }
    return self;
}

- (void)prepareForReuse {
    [super prepareForReuse];
    self.onTextChanged = nil;
    self.onRevealToggled = nil;
    if (self.textField.isFirstResponder) {
        [self.textField resignFirstResponder];
    }
    self.textField.delegate = nil;
    self.textField.blockSecretClipboardActions = NO;
    self.textField.secureTextEntry = NO;
    self.textField.text = @"";
    self.isSecretField = NO;
    self.rowKey = nil;
}

- (void)dealloc {
    _textField.delegate = nil;
}

- (void)handleEditingChanged:(UITextField *)tf {
    if (self.onTextChanged) {
        self.onTextChanged(tf.text ?: @"");
    }
}

- (void)handleRevealTap:(UIButton *)sender {
    (void)sender;
    BOOL nowRevealed = self.textField.secureTextEntry;
    NSString *savedText = self.textField.text ?: @"";
    BOOL wasEditing = self.textField.isFirstResponder;
    self.textField.secureTextEntry = !nowRevealed;
    if (wasEditing) {
        /* Prevent iOS 8 UITextField from clearing text on next keystroke after toggling secureTextEntry */
        self.textField.text = @"";
        self.textField.text = savedText;
    }
    [self.revealButton setTitle:(nowRevealed ? @"Hide" : @"Show") forState:UIControlStateNormal];
    if (self.onRevealToggled) {
        self.onRevealToggled(nowRevealed);
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    CGFloat topH = self.hasError ? (h - 20.0f) : h;

    CGFloat x0 = [self titleOriginX];
    CGFloat titleColW = floorf((float)MAX(100.0f, MIN(190.0f, w * 0.30f)));
    [self layoutLeftLabelsInWidth:(titleColW - 8.0f) topHeight:topH];

    CGFloat fieldX = x0 + titleColW;
    CGFloat fieldH = 34.0f;
    CGFloat fieldY = floorf((float)((topH - fieldH) * 0.5f));
    CGFloat rightEdge = w - 16.0f;

    if (self.isSecretField) {
        CGFloat revW = 54.0f;
        self.revealButton.hidden = NO;
        self.revealButton.frame = CGRectMake(rightEdge - revW, fieldY, revW, fieldH);
        rightEdge -= (revW + 8.0f);
    } else {
        self.revealButton.hidden = YES;
    }

    CGFloat fieldW = MAX(80.0f, rightEdge - fieldX);
    self.fieldBgView.frame = CGRectMake(fieldX, fieldY, fieldW, fieldH);
    self.textField.frame = CGRectMake(fieldX + 10.0f, fieldY + 2.0f, MAX(40.0f, fieldW - 18.0f), fieldH - 4.0f);
    [self layoutErrorLabelForWidth:w height:h];
}

@end

@interface K93FormSegmentedCell : K93FormBaseCell
@property (nonatomic, strong) UISegmentedControl *segmentedControl;
@property (nonatomic, assign) BOOL stackedLayout;
@property (nonatomic, copy, nullable) void (^onSegmentChanged)(NSInteger index);
@end

@implementation K93FormSegmentedCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        _segmentedControl = [[UISegmentedControl alloc] initWithItems:@[]];
        [_segmentedControl addTarget:self action:@selector(handleSegmentChanged:) forControlEvents:UIControlEventValueChanged];
        [self.contentView addSubview:_segmentedControl];
    }
    return self;
}

- (void)configureOptions:(NSArray<NSString *> *)options selectedIndex:(NSInteger)index {
    BOOL needsRebuild = (self.segmentedControl.numberOfSegments != options.count);
    if (!needsRebuild) {
        for (NSUInteger i = 0; i < options.count; i++) {
            NSString *existing = [self.segmentedControl titleForSegmentAtIndex:i];
            if (![existing isEqualToString:options[i]]) {
                needsRebuild = YES;
                break;
            }
        }
    }
    if (needsRebuild) {
        [self.segmentedControl removeAllSegments];
        for (NSUInteger i = 0; i < options.count; i++) {
            [self.segmentedControl insertSegmentWithTitle:options[i] atIndex:i animated:NO];
        }
    }
    if (options.count > 0) {
        NSInteger clamped = MAX(0, MIN((NSInteger)options.count - 1, index));
        self.segmentedControl.selectedSegmentIndex = clamped;
    } else {
        self.segmentedControl.selectedSegmentIndex = UISegmentedControlNoSegment;
    }
}

- (void)prepareForReuse {
    [super prepareForReuse];
    self.onSegmentChanged = nil;
    self.rowKey = nil;
}

- (void)handleSegmentChanged:(UISegmentedControl *)seg {
    if (self.onSegmentChanged) {
        self.onSegmentChanged(seg.selectedSegmentIndex);
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    CGFloat topH = self.hasError ? (h - 20.0f) : h;
    CGFloat x0 = [self titleOriginX];

    if (self.stackedLayout) {
        [self layoutLeftLabelsInWidth:(w - x0 - 16.0f) topHeight:38.0f];
        self.segmentedControl.frame = CGRectMake(x0, 42.0f, MAX(120.0f, w - x0 - 16.0f), 30.0f);
    } else {
        CGFloat segW = floorf((float)MAX(140.0f, MIN(320.0f, w * 0.44f)));
        CGFloat segX = w - 16.0f - segW;
        CGFloat segY = floorf((float)((topH - 30.0f) * 0.5f));
        self.segmentedControl.frame = CGRectMake(segX, segY, segW, 30.0f);
        [self layoutLeftLabelsInWidth:MAX(60.0f, segX - x0 - 12.0f) topHeight:topH];
    }
    [self layoutErrorLabelForWidth:w height:h];
}

@end

@interface K93FormValueCell : K93FormBaseCell
@property (nonatomic, strong) UILabel *valueLabel;
@property (nonatomic, strong) UILabel *chevronLabel;
@property (nonatomic, assign) BOOL showChevron;
@end

@implementation K93FormValueCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        _valueLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _valueLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
        _valueLabel.textAlignment = NSTextAlignmentRight;
        _valueLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        [self.contentView addSubview:_valueLabel];

        _chevronLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _chevronLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:13.0f] ?: [UIFont boldSystemFontOfSize:13.0f];
        _chevronLabel.textAlignment = NSTextAlignmentRight;
        _chevronLabel.text = @">";
        [self.contentView addSubview:_chevronLabel];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    CGFloat topH = self.hasError ? (h - 20.0f) : h;
    CGFloat x0 = [self titleOriginX];

    CGFloat rightEdge = w - 16.0f;
    if (self.showChevron) {
        self.chevronLabel.hidden = NO;
        self.chevronLabel.frame = CGRectMake(rightEdge - 14.0f, floorf((float)((topH - 18.0f) * 0.5f)), 14.0f, 18.0f);
        rightEdge -= 20.0f;
    } else {
        self.chevronLabel.hidden = YES;
    }

    CGFloat maxValW = floorf((float)MAX(80.0f, (rightEdge - x0) * 0.52f));
    CGSize vsz = [self.valueLabel sizeThatFits:CGSizeMake(maxValW, 22.0f)];
    CGFloat valW = MIN(maxValW, ceilf((float)vsz.width) + 4.0f);
    self.valueLabel.frame = CGRectMake(rightEdge - valW, floorf((float)((topH - 20.0f) * 0.5f)), valW, 20.0f);

    CGFloat titleW = MAX(60.0f, rightEdge - valW - x0 - 10.0f);
    [self layoutLeftLabelsInWidth:titleW topHeight:topH];
    [self layoutErrorLabelForWidth:w height:h];
}

@end

@interface K93FormActionCell : K93FormBaseCell
@property (nonatomic, strong) UIImageView *primaryBgView;
@property (nonatomic, strong) UILabel *actionLabel;
@property (nonatomic, strong) UILabel *detailRightLabel;
@property (nonatomic, assign) K93FormActionStyle actionStyle;
@end

@implementation K93FormActionCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        _primaryBgView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _primaryBgView.userInteractionEnabled = NO;
        _primaryBgView.hidden = YES;
        [self.contentView addSubview:_primaryBgView];

        _actionLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _actionLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f];
        _actionLabel.textAlignment = NSTextAlignmentCenter;
        [self.contentView addSubview:_actionLabel];

        _detailRightLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _detailRightLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
        _detailRightLabel.textAlignment = NSTextAlignmentRight;
        [self.contentView addSubview:_detailRightLabel];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));

    self.rowTitleLabel.frame = CGRectZero;
    self.rowSubtitleLabel.frame = CGRectZero;
    self.rowErrorLabel.frame = CGRectZero;

    if (self.actionStyle == K93FormActionStylePrimary) {
        self.primaryBgView.hidden = NO;
        self.primaryBgView.frame = CGRectMake(14.0f, 6.0f, MAX(60.0f, w - 28.0f), MAX(32.0f, h - 12.0f));
        self.actionLabel.textAlignment = NSTextAlignmentCenter;
        self.actionLabel.frame = self.primaryBgView.frame;
        self.leadingIconView.hidden = YES;
        self.detailRightLabel.frame = CGRectZero;
    } else {
        self.primaryBgView.hidden = YES;
        CGFloat x0 = self.hasLeadingIcon ? 42.0f : 16.0f;
        if (self.hasLeadingIcon) {
            self.leadingIconView.hidden = NO;
            self.leadingIconView.frame = CGRectMake(16.0f, floorf((float)((h - 16.0f) * 0.5f)), 16.0f, 16.0f);
        }
        if (self.detailRightLabel.text.length > 0) {
            self.actionLabel.textAlignment = NSTextAlignmentLeft;
            CGFloat dw = floorf((float)MIN(140.0f, (w - x0 - 24.0f) * 0.40f));
            self.detailRightLabel.frame = CGRectMake(w - 16.0f - dw, floorf((float)((h - 20.0f) * 0.5f)), dw, 20.0f);
            self.actionLabel.frame = CGRectMake(x0, floorf((float)((h - 22.0f) * 0.5f)), MAX(60.0f, w - 16.0f - dw - x0 - 8.0f), 22.0f);
        } else {
            self.actionLabel.textAlignment = self.hasLeadingIcon ? NSTextAlignmentLeft : NSTextAlignmentCenter;
            self.actionLabel.frame = CGRectMake(x0, floorf((float)((h - 22.0f) * 0.5f)), MAX(60.0f, w - x0 - 16.0f), 22.0f);
            self.detailRightLabel.frame = CGRectZero;
        }
    }
}

@end

@interface K93FormInlineWheelCell : UITableViewCell
@property (nonatomic, strong) K93WheelRollerView *wheelView;
@end

@implementation K93FormInlineWheelCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        _wheelView = [[K93WheelRollerView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 320.0f, 152.0f) theme:nil];
        _wheelView.rowHeight = 34.0f;
        [self.contentView addSubview:_wheelView];
    }
    return self;
}

- (void)prepareForReuse {
    [super prepareForReuse];
    self.wheelView.titleForRow = nil;
    self.wheelView.onSelectedRowChanged = nil;
}

- (void)dealloc {
    _wheelView.titleForRow = nil;
    _wheelView.onSelectedRowChanged = nil;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    self.wheelView.frame = CGRectMake(16.0f, 6.0f, MAX(100.0f, w - 32.0f), MAX(80.0f, h - 12.0f));
}

@end

#pragma mark - K93SettingsFormViewController

@interface K93SettingsFormViewController () <UITableViewDataSource, UITableViewDelegate, UITextFieldDelegate>
@property (nonatomic, strong, readwrite) UITableView *tableView;
@property (nonatomic, copy, nullable) NSString *expandedInlinePickerKey;
@property (nonatomic, copy, nullable) NSString *activeTextFieldKey;
@property (nonatomic, assign) CGFloat keyboardOverlap;
@property (nonatomic, assign) CGFloat lastLayoutWidth;

@property (nonatomic, strong, nullable) UIView *formHeaderView;
@property (nonatomic, strong, nullable) UILabel *formTitleLabel;
@property (nonatomic, strong, nullable) UIView *formHeaderDivider;

@property (nonatomic, strong, nullable) UIView *formFooterView;
@property (nonatomic, strong, nullable) UIButton *submitButton;
@property (nonatomic, strong, nullable) UIButton *cancelButton;

@property (nonatomic, strong, nullable) UIImage *fieldNormalImage;
@property (nonatomic, strong, nullable) UIImage *fieldErrorImage;
@property (nonatomic, strong, nullable) UIImage *revealPillImage;
@property (nonatomic, strong, nullable) UIImage *primaryButtonImage;
@property (nonatomic, strong, nullable) UIImage *primaryButtonHighlightImage;
@property (nonatomic, strong, nullable) UIImage *secondaryButtonImage;
@end

@implementation K93SettingsFormViewController

- (instancetype)init {
    return [self initWithSections:@[] theme:nil];
}

- (instancetype)initWithTheme:(nullable K93Theme *)theme {
    return [self initWithSections:@[] theme:theme];
}

- (instancetype)initWithSections:(NSArray<K93FormSection *> *)sections
                           theme:(nullable K93Theme *)theme {
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _sections = [sections copy] ?: @[];
        _topContentInset = 0.0f;
        _validatesOnEdit = YES;
        _keyboardOverlap = 0.0f;
        _lastLayoutWidth = 0.0f;
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _tableView.dataSource = nil;
    _tableView.delegate = nil;
}

- (UIStatusBarStyle)preferredStatusBarStyle {
    return self.theme.statusBarStyle;
}

#pragma mark - Lifecycle

- (void)viewDidLoad {
    [super viewDidLoad];
    self.automaticallyAdjustsScrollViewInsets = NO;

    self.tableView = [[UITableView alloc] initWithFrame:self.view.bounds style:UITableViewStyleGrouped];
    self.tableView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.tableView.dataSource = self;
    self.tableView.delegate = self;
    self.tableView.keyboardDismissMode = UIScrollViewKeyboardDismissModeInteractive;
    [self.view addSubview:self.tableView];

    [self rebuildHeaderAndFooterViews];
    [self updateTableInsetsPreservingTop:YES];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self selector:@selector(handleThemeDidChange:) name:K93ThemeDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(handleWillResignActive:) name:UIApplicationWillResignActiveNotification object:nil];

    [self applyTheme:self.theme];
}

- (void)remaskAllSecretRows {
    BOOL changed = NO;
    for (K93FormSection *sec in self.sections) {
        for (K93FormRow *row in sec.rows) {
            if (row.type == K93FormRowTypeSecret && row.secretRevealed) {
                row.secretRevealed = NO;
                changed = YES;
            }
        }
    }
    if (changed && self.isViewLoaded) {
        [self.view endEditing:YES];
        [self.tableView reloadData];
    }
}

- (void)handleWillResignActive:(NSNotification *)note {
    (void)note;
    [self remaskAllSecretRows];
}

- (BOOL)isValidTableIndexPath:(nullable NSIndexPath *)ip {
    if (!self.isViewLoaded || !ip || ip.section < 0 || ip.row < 0) {
        return NO;
    }
    NSInteger secCount = [self.tableView numberOfSections];
    if (ip.section >= secCount) {
        return NO;
    }
    return (ip.row < [self.tableView numberOfRowsInSection:ip.section]);
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc removeObserver:self name:UIKeyboardWillChangeFrameNotification object:nil];
    [nc removeObserver:self name:UIKeyboardWillHideNotification object:nil];
    [nc addObserver:self selector:@selector(handleKeyboardNotification:) name:UIKeyboardWillChangeFrameNotification object:nil];
    [nc addObserver:self selector:@selector(handleKeyboardNotification:) name:UIKeyboardWillHideNotification object:nil];
}

- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    [self remaskAllSecretRows];
    [[NSNotificationCenter defaultCenter] removeObserver:self name:UIKeyboardWillChangeFrameNotification object:nil];
    [[NSNotificationCenter defaultCenter] removeObserver:self name:UIKeyboardWillHideNotification object:nil];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.view.bounds));
    if (w < 80.0f) return;

    if (fabs((double)(w - self.lastLayoutWidth)) > 0.5) {
        CGFloat prevW = self.lastLayoutWidth;
        self.lastLayoutWidth = w;
        [self layoutHeaderAndFooterForWidth:w];
        if (prevW > 10.0f && ((prevW < 440.0f) != (w < 440.0f))) {
            [self.tableView reloadData];
        }
    }
    [self updateTableInsetsPreservingTop:NO];
}

#pragma mark - Header & Footer Bars

- (void)rebuildHeaderAndFooterViews {
    if (!self.isViewLoaded) return;
    CGFloat w = MAX(320.0f, floorf((float)CGRectGetWidth(self.view.bounds)));

    if (self.formTitle.length > 0) {
        self.formHeaderView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, w, 54.0f)];
        self.formTitleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        self.formTitleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:20.0f] ?: [UIFont boldSystemFontOfSize:20.0f];
        self.formTitleLabel.text = self.formTitle;
        [self.formHeaderView addSubview:self.formTitleLabel];

        self.formHeaderDivider = [[UIView alloc] initWithFrame:CGRectZero];
        [self.formHeaderView addSubview:self.formHeaderDivider];
        self.tableView.tableHeaderView = self.formHeaderView;
    } else {
        self.formHeaderView = nil;
        self.formTitleLabel = nil;
        self.formHeaderDivider = nil;
        self.tableView.tableHeaderView = nil;
    }

    if (self.submitButtonTitle.length > 0 || self.cancelButtonTitle.length > 0) {
        self.formFooterView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, w, 72.0f)];
        if (self.cancelButtonTitle.length > 0) {
            self.cancelButton = [UIButton buttonWithType:UIButtonTypeCustom];
            [self.cancelButton setTitle:self.cancelButtonTitle forState:UIControlStateNormal];
            self.cancelButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:15.0f] ?: [UIFont systemFontOfSize:15.0f];
            [self.cancelButton addTarget:self action:@selector(handleCancelTapped:) forControlEvents:UIControlEventTouchUpInside];
            [self.formFooterView addSubview:self.cancelButton];
        } else {
            self.cancelButton = nil;
        }
        if (self.submitButtonTitle.length > 0) {
            self.submitButton = [UIButton buttonWithType:UIButtonTypeCustom];
            [self.submitButton setTitle:self.submitButtonTitle forState:UIControlStateNormal];
            self.submitButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:15.0f] ?: [UIFont boldSystemFontOfSize:15.0f];
            [self.submitButton addTarget:self action:@selector(handleSubmitTapped:) forControlEvents:UIControlEventTouchUpInside];
            [self.formFooterView addSubview:self.submitButton];
        } else {
            self.submitButton = nil;
        }
        self.tableView.tableFooterView = self.formFooterView;
    } else {
        self.formFooterView = nil;
        self.submitButton = nil;
        self.cancelButton = nil;
        self.tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectMake(0.0f, 0.0f, 1.0f, 12.0f)];
    }

    [self layoutHeaderAndFooterForWidth:w];
    [self styleHeaderAndFooter];
}

- (void)layoutHeaderAndFooterForWidth:(CGFloat)w {
    if (self.formHeaderView) {
        self.formHeaderView.frame = CGRectMake(0.0f, 0.0f, w, 54.0f);
        self.formTitleLabel.frame = CGRectMake(20.0f, 14.0f, MAX(80.0f, w - 40.0f), 26.0f);
        self.formHeaderDivider.frame = CGRectMake(0.0f, 53.0f, w, 1.0f);
        self.tableView.tableHeaderView = self.formHeaderView;
    }
    if (self.formFooterView) {
        self.formFooterView.frame = CGRectMake(0.0f, 0.0f, w, 76.0f);
        CGFloat pad = 20.0f;
        CGFloat gap = 12.0f;
        CGFloat btnH = 44.0f;
        CGFloat btnY = 14.0f;
        if (self.cancelButton && self.submitButton) {
            CGFloat bw = floorf((float)((w - pad * 2.0f - gap) * 0.5f));
            self.cancelButton.frame = CGRectMake(pad, btnY, bw, btnH);
            self.submitButton.frame = CGRectMake(pad + bw + gap, btnY, w - pad * 2.0f - bw - gap, btnH);
        } else if (self.submitButton) {
            self.submitButton.frame = CGRectMake(pad, btnY, MAX(80.0f, w - pad * 2.0f), btnH);
        } else if (self.cancelButton) {
            self.cancelButton.frame = CGRectMake(pad, btnY, MAX(80.0f, w - pad * 2.0f), btnH);
        }
        self.tableView.tableFooterView = self.formFooterView;
    }
}

- (void)styleHeaderAndFooter {
    if (self.formHeaderView) {
        self.formHeaderView.backgroundColor = self.theme.canvasColor;
        self.formTitleLabel.textColor = self.theme.inkColor;
        self.formHeaderDivider.backgroundColor = self.theme.hairlineColor;
    }
    if (self.formFooterView) {
        self.formFooterView.backgroundColor = [UIColor clearColor];
        if (self.cancelButton) {
            [self.cancelButton setBackgroundImage:self.secondaryButtonImage forState:UIControlStateNormal];
            [self.cancelButton setTitleColor:self.theme.primaryOnGlassColor forState:UIControlStateNormal];
        }
        if (self.submitButton) {
            [self.submitButton setBackgroundImage:self.primaryButtonImage forState:UIControlStateNormal];
            [self.submitButton setBackgroundImage:self.primaryButtonHighlightImage forState:UIControlStateHighlighted];
            [self.submitButton setTitleColor:self.theme.onAccentButtonColor forState:UIControlStateNormal];
        }
    }
}

#pragma mark - Properties & Public API

- (void)setSections:(NSArray<K93FormSection *> *)sections {
    _sections = [sections copy] ?: @[];
    self.expandedInlinePickerKey = nil;
    if (self.isViewLoaded) {
        [self.tableView reloadData];
    }
}

- (void)setFormTitle:(nullable NSString *)formTitle {
    _formTitle = [formTitle copy];
    [self rebuildHeaderAndFooterViews];
}

- (void)setSubmitButtonTitle:(nullable NSString *)submitButtonTitle {
    _submitButtonTitle = [submitButtonTitle copy];
    [self rebuildHeaderAndFooterViews];
}

- (void)setCancelButtonTitle:(nullable NSString *)cancelButtonTitle {
    _cancelButtonTitle = [cancelButtonTitle copy];
    [self rebuildHeaderAndFooterViews];
}

- (void)setTopContentInset:(CGFloat)topContentInset {
    CGFloat clamped = MAX(0.0f, topContentInset);
    if (fabs((double)(_topContentInset - clamped)) < 0.5) return;
    CGFloat prevTop = _topContentInset;
    _topContentInset = clamped;
    if (self.isViewLoaded) {
        BOOL wasAtTop = (self.tableView.contentOffset.y <= -prevTop + 1.0f ||
                         fabs((double)self.tableView.contentOffset.y) < 1.0);
        [self updateTableInsetsPreservingTop:wasAtTop];
    }
}

- (void)reloadForm {
    if (self.isViewLoaded) {
        [self.tableView reloadData];
    }
}

- (nullable K93FormRow *)rowForKey:(NSString *)key {
    if (key.length == 0) return nil;
    for (K93FormSection *sec in self.sections) {
        for (K93FormRow *row in sec.rows) {
            if ([row.key isEqualToString:key]) {
                return row;
            }
        }
    }
    return nil;
}

- (nullable id)valueForKey:(NSString *)key {
    return [self rowForKey:key].value;
}

- (void)setValue:(nullable id)value forKey:(NSString *)key {
    K93FormRow *row = [self rowForKey:key];
    if (!row) return;
    row.value = value;
    if (row.type == K93FormRowTypeInfo && [value isKindOfClass:[NSString class]]) {
        row.detailText = (NSString *)value;
    }
    if (self.isViewLoaded) {
        NSIndexPath *ip = [self indexPathForRowKey:key];
        NSMutableArray<NSIndexPath *> *toReload = [NSMutableArray arrayWithCapacity:2];
        if ([self isValidTableIndexPath:ip]) {
            [toReload addObject:ip];
            if ([self.expandedInlinePickerKey isEqualToString:key]) {
                NSIndexPath *wheelIP = [NSIndexPath indexPathForRow:(ip.row + 1) inSection:ip.section];
                if ([self isValidTableIndexPath:wheelIP]) {
                    [toReload addObject:wheelIP];
                }
            }
        }
        if (toReload.count > 0) {
            [self.tableView reloadRowsAtIndexPaths:toReload withRowAnimation:UITableViewRowAnimationNone];
        }
    }
}

- (NSDictionary<NSString *, id> *)allValues {
    NSMutableDictionary<NSString *, id> *dict = [NSMutableDictionary dictionary];
    for (K93FormSection *sec in self.sections) {
        for (K93FormRow *row in sec.rows) {
            if (row.key.length == 0) continue;
            if (row.type == K93FormRowTypeAction) continue;
            if (row.value != nil) {
                dict[row.key] = row.value;
            } else if (row.type == K93FormRowTypeText || row.type == K93FormRowTypeSecret) {
                dict[row.key] = @"";
            } else if (row.type == K93FormRowTypeToggle) {
                dict[row.key] = @(NO);
            }
        }
    }
    return [dict copy];
}

#pragma mark - Validation

- (nullable NSString *)evaluateValidationForRow:(K93FormRow *)row {
    if (!row || !row.enabled) {
        row.validationError = nil;
        return nil;
    }
    NSString *err = nil;
    if (row.required) {
        if (row.type == K93FormRowTypeText || row.type == K93FormRowTypeSecret) {
            NSString *trimmed = [row.stringValue stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
            if (trimmed.length == 0) {
                err = [NSString stringWithFormat:@"%@ is required", row.title.length > 0 ? row.title : @"Field"];
            }
        } else if (row.type == K93FormRowTypePicker || row.type == K93FormRowTypeSegmented) {
            NSInteger idx = row.integerValue;
            if (row.options.count == 0 || idx < 0 || idx >= (NSInteger)row.options.count) {
                err = [NSString stringWithFormat:@"Select a value for %@", row.title.length > 0 ? row.title : @"field"];
            }
        }
    }
    if (!err && row.validator) {
        err = row.validator(row.value);
    }
    row.validationError = (err.length > 0) ? err : nil;
    return row.validationError;
}

- (nullable NSString *)validateRowWithKey:(NSString *)key {
    K93FormRow *row = [self rowForKey:key];
    if (!row) return nil;
    NSString *prev = row.validationError;
    NSString *next = [self evaluateValidationForRow:row];
    BOOL changed = (prev != next) && ![prev isEqualToString:next];
    if (changed && self.isViewLoaded) {
        NSIndexPath *ip = [self indexPathForRowKey:key];
        if (ip &&
            ip.section < [self.tableView numberOfSections] &&
            ip.row < [self.tableView numberOfRowsInSection:ip.section]) {
            [self.tableView beginUpdates];
            [self.tableView reloadRowsAtIndexPaths:@[ip] withRowAnimation:UITableViewRowAnimationNone];
            [self.tableView endUpdates];
        }
    }
    return next;
}

- (BOOL)validateAllRows {
    NSIndexPath *firstErrorPath = nil;
    BOOL allValid = YES;
    for (NSUInteger s = 0; s < self.sections.count; s++) {
        K93FormSection *sec = self.sections[s];
        NSInteger wheelRow = [self inlineWheelTableRowInSection:(NSInteger)s];
        for (NSUInteger r = 0; r < sec.rows.count; r++) {
            K93FormRow *row = sec.rows[r];
            NSString *err = [self evaluateValidationForRow:row];
            if (err.length > 0) {
                allValid = NO;
                if (!firstErrorPath) {
                    NSInteger tblRow = (NSInteger)r;
                    if (wheelRow != NSNotFound && tblRow >= wheelRow) {
                        tblRow += 1;
                    }
                    firstErrorPath = [NSIndexPath indexPathForRow:tblRow inSection:(NSInteger)s];
                }
            }
        }
    }
    if (self.isViewLoaded) {
        [self.tableView reloadData];
        if ([self isValidTableIndexPath:firstErrorPath]) {
            [self.tableView scrollToRowAtIndexPath:firstErrorPath
                                  atScrollPosition:UITableViewScrollPositionMiddle
                                          animated:(self.view.window != nil)];
        }
    }
    return allValid;
}

- (void)clearValidationErrors {
    for (K93FormSection *sec in self.sections) {
        for (K93FormRow *row in sec.rows) {
            row.validationError = nil;
        }
    }
    if (self.isViewLoaded) {
        [self.tableView reloadData];
    }
}

- (NSArray<NSString *> *)validationErrorKeys {
    NSMutableArray<NSString *> *keys = [NSMutableArray array];
    for (K93FormSection *sec in self.sections) {
        for (K93FormRow *row in sec.rows) {
            if (row.validationError.length > 0 && row.key.length > 0) {
                [keys addObject:row.key];
            }
        }
    }
    return [keys copy];
}

#pragma mark - Theme

- (void)handleThemeDidChange:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    if (!self.isViewLoaded) return;

    UIColor *fieldFill = self.theme.isEInk
        ? [UIColor whiteColor]
        : (self.theme.isDark ? [UIColor colorWithWhite:1.0f alpha:0.07f] : [UIColor colorWithWhite:0.0f alpha:0.04f]);
    UIColor *fieldBorder = self.theme.isEInk ? [UIColor blackColor] : self.theme.hairlineColor;
    self.fieldNormalImage = k93_formStretchImage(fieldFill, fieldBorder, 7.0f);
    self.fieldErrorImage  = k93_formStretchImage(fieldFill, self.theme.dangerColor, 7.0f);
    self.revealPillImage  = k93_formStretchImage(self.theme.activePillFillColor, fieldBorder, 7.0f);

    self.primaryButtonImage = k93_formStretchImage(self.theme.accentOnGlassColor, nil, 10.0f);
    self.primaryButtonHighlightImage = k93_formStretchImage([self.theme.accentOnGlassColor colorWithAlphaComponent:0.80f], nil, 10.0f);
    self.secondaryButtonImage = k93_formStretchImage(self.theme.elevatedColor, fieldBorder, 10.0f);

    self.view.backgroundColor = self.theme.canvasColor;
    self.tableView.backgroundColor = self.theme.canvasColor;
    self.tableView.separatorColor = self.theme.hairlineColor;
    self.tableView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;

    [self styleHeaderAndFooter];
    [self.tableView reloadData];
    [self setNeedsStatusBarAppearanceUpdate];
}

#pragma mark - Keyboard Inset Handling

- (void)updateTableInsetsPreservingTop:(BOOL)preserveTop {
    if (!self.isViewLoaded) return;
    CGFloat bottomInset = MAX(24.0f, self.keyboardOverlap + 16.0f);
    UIEdgeInsets ins = UIEdgeInsetsMake(self.topContentInset, 0.0f, bottomInset, 0.0f);
    if (!UIEdgeInsetsEqualToEdgeInsets(self.tableView.contentInset, ins)) {
        self.tableView.contentInset = ins;
        self.tableView.scrollIndicatorInsets = ins;
        if (preserveTop && self.topContentInset > 0.0f) {
            self.tableView.contentOffset = CGPointMake(0.0f, -self.topContentInset);
        }
    }
}

- (void)handleKeyboardNotification:(NSNotification *)note {
    if (!self.isViewLoaded || !self.view.window) return;
    CGRect endFrame = [note.userInfo[UIKeyboardFrameEndUserInfoKey] CGRectValue];
    NSTimeInterval duration = [note.userInfo[UIKeyboardAnimationDurationUserInfoKey] doubleValue];
    if (duration <= 0.0) duration = 0.22;

    CGFloat overlap = 0.0f;
    if (![note.name isEqualToString:UIKeyboardWillHideNotification] && !CGRectIsEmpty(endFrame)) {
        CGRect localEnd = [self.view convertRect:endFrame fromView:nil];
        CGRect inter = CGRectIntersection(self.view.bounds, localEnd);
        if (!CGRectIsNull(inter) && !CGRectIsEmpty(inter)) {
            overlap = MAX(0.0f, CGRectGetMaxY(self.view.bounds) - CGRectGetMinY(inter));
        }
    }
    if (fabs((double)(overlap - self.keyboardOverlap)) < 0.5) return;
    self.keyboardOverlap = overlap;

    __weak typeof(self) weakSelf = self;
    [UIView animateWithDuration:duration
                          delay:0.0
                        options:(UIViewAnimationOptionCurveEaseOut | UIViewAnimationOptionBeginFromCurrentState)
                     animations:^{
        [weakSelf updateTableInsetsPreservingTop:NO];
    } completion:^(BOOL finished) {
        (void)finished;
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (strongSelf && overlap > 0.0f && strongSelf.activeTextFieldKey.length > 0) {
            NSIndexPath *ip = [strongSelf indexPathForRowKey:strongSelf.activeTextFieldKey];
            if ([strongSelf isValidTableIndexPath:ip]) {
                [strongSelf.tableView scrollToRowAtIndexPath:ip
                                            atScrollPosition:UITableViewScrollPositionMiddle
                                                    animated:YES];
            }
        }
    }];
}

#pragma mark - Inline Picker Row Mapping

- (NSInteger)inlineWheelTableRowInSection:(NSInteger)section {
    if (self.expandedInlinePickerKey.length == 0) return NSNotFound;
    if (section < 0 || section >= (NSInteger)self.sections.count) return NSNotFound;
    K93FormSection *sec = self.sections[(NSUInteger)section];
    for (NSUInteger i = 0; i < sec.rows.count; i++) {
        K93FormRow *row = sec.rows[i];
        if (row.type == K93FormRowTypePicker &&
            row.pickerPresentation == K93FormPickerPresentationInline &&
            [row.key isEqualToString:self.expandedInlinePickerKey]) {
            return (NSInteger)i + 1;
        }
    }
    return NSNotFound;
}

- (nullable K93FormRow *)modelRowForIndexPath:(NSIndexPath *)indexPath isInlineWheel:(BOOL * _Nullable)outIsWheel {
    if (outIsWheel) *outIsWheel = NO;
    if (indexPath.section < 0 || indexPath.section >= (NSInteger)self.sections.count) return nil;
    K93FormSection *sec = self.sections[(NSUInteger)indexPath.section];
    NSInteger wheelRow = [self inlineWheelTableRowInSection:indexPath.section];
    if (wheelRow != NSNotFound) {
        if (indexPath.row == wheelRow) {
            if (outIsWheel) *outIsWheel = YES;
            return (wheelRow - 1 >= 0 && wheelRow - 1 < (NSInteger)sec.rows.count)
                ? sec.rows[(NSUInteger)(wheelRow - 1)]
                : nil;
        }
        NSInteger modelIdx = (indexPath.row > wheelRow) ? (indexPath.row - 1) : indexPath.row;
        if (modelIdx < 0 || modelIdx >= (NSInteger)sec.rows.count) return nil;
        return sec.rows[(NSUInteger)modelIdx];
    }
    if (indexPath.row < 0 || indexPath.row >= (NSInteger)sec.rows.count) return nil;
    return sec.rows[(NSUInteger)indexPath.row];
}

- (nullable NSIndexPath *)indexPathForRowKey:(NSString *)key {
    if (key.length == 0) return nil;
    for (NSUInteger s = 0; s < self.sections.count; s++) {
        K93FormSection *sec = self.sections[s];
        NSInteger wheelRow = [self inlineWheelTableRowInSection:(NSInteger)s];
        for (NSUInteger r = 0; r < sec.rows.count; r++) {
            if ([sec.rows[r].key isEqualToString:key]) {
                NSInteger tblRow = (NSInteger)r;
                if (wheelRow != NSNotFound && tblRow >= wheelRow) {
                    tblRow += 1;
                }
                return [NSIndexPath indexPathForRow:tblRow inSection:(NSInteger)s];
            }
        }
    }
    return nil;
}

#pragma mark - Value Dispatch & Actions

- (void)dispatchValueChangedForRow:(K93FormRow *)row newValue:(nullable id)newValue {
    row.value = newValue;
    if (self.validatesOnEdit) {
        NSString *prevErr = row.validationError;
        NSString *nextErr = [self evaluateValidationForRow:row];
        BOOL errChanged = (prevErr != nextErr) && ![prevErr isEqualToString:nextErr];
        if (errChanged && self.isViewLoaded &&
            row.type != K93FormRowTypeText && row.type != K93FormRowTypeSecret) {
            NSIndexPath *ip = [self indexPathForRowKey:row.key];
            if ([self isValidTableIndexPath:ip]) {
                [self.tableView reloadRowsAtIndexPaths:@[ip] withRowAnimation:UITableViewRowAnimationNone];
            }
        }
    }
    if (row.onValueChanged) {
        row.onValueChanged(row, newValue);
    }
    if (self.onRowValueChanged) {
        self.onRowValueChanged(row, newValue);
    }
    if ([self.delegate respondsToSelector:@selector(settingsForm:didChangeRowKey:value:)]) {
        [self.delegate settingsForm:self didChangeRowKey:row.key value:newValue];
    }
}

- (void)handleSubmitTapped:(id)sender {
    (void)sender;
    [self.view endEditing:YES];
    if (![self validateAllRows]) {
        return;
    }
    NSDictionary<NSString *, id> *vals = [self allValues];
    if (self.onSubmit) {
        self.onSubmit(vals);
    }
    if ([self.delegate respondsToSelector:@selector(settingsForm:didSubmitValues:)]) {
        [self.delegate settingsForm:self didSubmitValues:vals];
    }
}

- (void)handleCancelTapped:(id)sender {
    (void)sender;
    [self.view endEditing:YES];
    if (self.onCancel) {
        self.onCancel();
    }
    if ([self.delegate respondsToSelector:@selector(settingsFormDidCancel:)]) {
        [self.delegate settingsFormDidCancel:self];
    }
}

#pragma mark - UITextFieldDelegate

- (void)textFieldDidBeginEditing:(UITextField *)textField {
    UIView *v = textField.superview;
    while (v && ![v isKindOfClass:[K93FormTextCell class]]) {
        v = v.superview;
    }
    if ([v isKindOfClass:[K93FormTextCell class]]) {
        self.activeTextFieldKey = ((K93FormTextCell *)v).rowKey;
    }
}

- (void)textFieldDidEndEditing:(UITextField *)textField {
    UIView *v = textField.superview;
    while (v && ![v isKindOfClass:[K93FormTextCell class]]) {
        v = v.superview;
    }
    if ([v isKindOfClass:[K93FormTextCell class]]) {
        NSString *key = ((K93FormTextCell *)v).rowKey;
        if ([self.activeTextFieldKey isEqualToString:key]) {
            self.activeTextFieldKey = nil;
        }
        if (self.validatesOnEdit && key.length > 0) {
            [self validateRowWithKey:key];
        }
    }
}

- (nullable NSString *)nextEditableKeyAfterKey:(NSString *)currentKey {
    BOOL found = NO;
    for (K93FormSection *sec in self.sections) {
        for (K93FormRow *row in sec.rows) {
            if (found && row.enabled &&
                (row.type == K93FormRowTypeText || row.type == K93FormRowTypeSecret)) {
                return row.key;
            }
            if ([row.key isEqualToString:currentKey]) {
                found = YES;
            }
        }
    }
    return nil;
}

- (BOOL)textFieldShouldReturn:(UITextField *)textField {
    UIView *v = textField.superview;
    while (v && ![v isKindOfClass:[K93FormTextCell class]]) {
        v = v.superview;
    }
    if ([v isKindOfClass:[K93FormTextCell class]]) {
        NSString *curKey = ((K93FormTextCell *)v).rowKey;
        NSString *nextKey = [self nextEditableKeyAfterKey:curKey];
        if (nextKey.length > 0) {
            NSIndexPath *nextIP = [self indexPathForRowKey:nextKey];
            if (nextIP) {
                [self.tableView scrollToRowAtIndexPath:nextIP
                                      atScrollPosition:UITableViewScrollPositionMiddle
                                              animated:YES];
                UITableViewCell *nextCell = [self.tableView cellForRowAtIndexPath:nextIP];
                if ([nextCell isKindOfClass:[K93FormTextCell class]]) {
                    [((K93FormTextCell *)nextCell).textField becomeFirstResponder];
                    return YES;
                }
            }
        }
    }
    [textField resignFirstResponder];
    return YES;
}

#pragma mark - UITableViewDataSource & UITableViewDelegate

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tableView {
    (void)tableView;
    return (NSInteger)self.sections.count;
}

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section {
    (void)tableView;
    if (section < 0 || section >= (NSInteger)self.sections.count) return 0;
    NSInteger base = (NSInteger)self.sections[(NSUInteger)section].rows.count;
    if ([self inlineWheelTableRowInSection:section] != NSNotFound) {
        base += 1;
    }
    return base;
}

- (nullable NSString *)tableView:(UITableView *)tableView titleForHeaderInSection:(NSInteger)section {
    (void)tableView;
    if (section < 0 || section >= (NSInteger)self.sections.count) return nil;
    return self.sections[(NSUInteger)section].title;
}

- (nullable NSString *)tableView:(UITableView *)tableView titleForFooterInSection:(NSInteger)section {
    (void)tableView;
    if (section < 0 || section >= (NSInteger)self.sections.count) return nil;
    return self.sections[(NSUInteger)section].footer;
}

- (void)tableView:(UITableView *)tableView willDisplayHeaderView:(UIView *)view forSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    if ([view isKindOfClass:[UITableViewHeaderFooterView class]]) {
        UITableViewHeaderFooterView *hf = (UITableViewHeaderFooterView *)view;
        hf.textLabel.textColor = self.theme.mutedColor;
        hf.textLabel.font = [UIFont fontWithName:@"HelveticaNeue-Bold" size:12.0f] ?: [UIFont boldSystemFontOfSize:12.0f];
    }
}

- (void)tableView:(UITableView *)tableView willDisplayFooterView:(UIView *)view forSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    if ([view isKindOfClass:[UITableViewHeaderFooterView class]]) {
        UITableViewHeaderFooterView *hf = (UITableViewHeaderFooterView *)view;
        hf.textLabel.textColor = self.theme.mutedColor;
        hf.textLabel.font = [UIFont fontWithName:@"HelveticaNeue" size:12.0f] ?: [UIFont systemFontOfSize:12.0f];
    }
}

- (BOOL)shouldStackSegmentedRow:(K93FormRow *)row {
    CGFloat w = CGRectGetWidth(self.tableView.bounds);
    return (row.options.count >= 4 || (w > 10.0f && w < 440.0f));
}

- (CGFloat)tableView:(UITableView *)tableView heightForRowAtIndexPath:(NSIndexPath *)indexPath {
    (void)tableView;
    BOOL isWheel = NO;
    K93FormRow *row = [self modelRowForIndexPath:indexPath isInlineWheel:&isWheel];
    if (isWheel) {
        return 164.0f;
    }
    if (!row) return 48.0f;

    CGFloat h = 50.0f;
    if (row.type == K93FormRowTypeText || row.type == K93FormRowTypeSecret) {
        h = (row.subtitle.length > 0) ? 58.0f : 52.0f;
    } else if (row.type == K93FormRowTypeSegmented) {
        h = [self shouldStackSegmentedRow:row] ? 82.0f : ((row.subtitle.length > 0) ? 58.0f : 52.0f);
    } else if (row.type == K93FormRowTypeAction && row.actionStyle == K93FormActionStylePrimary) {
        h = 56.0f;
    } else if (row.subtitle.length > 0) {
        h = 56.0f;
    }
    if (row.validationError.length > 0) {
        h += 20.0f;
    }
    return h;
}

- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)indexPath {
    BOOL isWheel = NO;
    K93FormRow *row = [self modelRowForIndexPath:indexPath isInlineWheel:&isWheel];

    if (isWheel && row) {
        static NSString *kWheelID = @"K93FormInlineWheelCell";
        K93FormInlineWheelCell *cell = [tableView dequeueReusableCellWithIdentifier:kWheelID];
        if (!cell) {
            cell = [[K93FormInlineWheelCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kWheelID];
        }
        cell.backgroundColor = self.theme.elevatedColor;
        cell.contentView.backgroundColor = self.theme.elevatedColor;
        [cell.wheelView applyTheme:self.theme];
        cell.wheelView.numberOfRows = (NSInteger)row.options.count;
        NSArray<NSString *> *opts = row.options ?: @[];
        cell.wheelView.titleForRow = ^NSString *(NSInteger r) {
            if (r < 0 || r >= (NSInteger)opts.count) return @"";
            return opts[(NSUInteger)r];
        };
        __weak typeof(self) weakSelf = self;
        NSString *rowKey = [row.key copy];
        cell.wheelView.onSelectedRowChanged = ^(NSInteger r) {
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            K93FormRow *target = [strongSelf rowForKey:rowKey];
            if (!target) return;
            [strongSelf dispatchValueChangedForRow:target newValue:@(r)];
            NSIndexPath *parentIP = [strongSelf indexPathForRowKey:rowKey];
            if (parentIP) {
                UITableViewCell *parentCell = [strongSelf.tableView cellForRowAtIndexPath:parentIP];
                if ([parentCell isKindOfClass:[K93FormValueCell class]]) {
                    NSString *disp = (r >= 0 && r < (NSInteger)target.options.count) ? target.options[(NSUInteger)r] : @"";
                    ((K93FormValueCell *)parentCell).valueLabel.text = disp;
                    [parentCell setNeedsLayout];
                }
            }
        };
        [cell.wheelView reloadData];
        if (opts.count > 0) {
            NSInteger idx = MAX(0, MIN((NSInteger)opts.count - 1, row.integerValue));
            [cell.wheelView selectRow:idx animated:NO];
        }
        return cell;
    }

    if (!row) {
        return [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"K93Empty"];
    }

    __weak typeof(self) weakSelf = self;
    __weak K93FormRow *weakRow = row;
    NSString *rowKey = [row.key copy];

    switch (row.type) {
        case K93FormRowTypeToggle: {
            static NSString *kToggleID = @"K93FormToggleCell";
            K93FormToggleCell *cell = [tableView dequeueReusableCellWithIdentifier:kToggleID];
            if (!cell) {
                cell = [[K93FormToggleCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kToggleID];
            }
            [cell configureCommonWithRow:row theme:self.theme];
            cell.toggleSwitch.onTintColor = self.theme.accentColor;
            cell.toggleSwitch.tintColor = self.theme.hairlineColor;
            cell.toggleSwitch.enabled = row.enabled;
            cell.toggleSwitch.on = row.boolValue;
            cell.onToggle = ^(BOOL isOn) {
                __strong typeof(weakSelf) strongSelf = weakSelf;
                K93FormRow *target = (rowKey.length > 0 ? [strongSelf rowForKey:rowKey] : nil) ?: weakRow;
                if (strongSelf && target) {
                    [strongSelf dispatchValueChangedForRow:target newValue:@(isOn)];
                }
            };
            return cell;
        }

        case K93FormRowTypeText:
        case K93FormRowTypeSecret: {
            static NSString *kTextID = @"K93FormTextCell";
            K93FormTextCell *cell = [tableView dequeueReusableCellWithIdentifier:kTextID];
            if (!cell) {
                cell = [[K93FormTextCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kTextID];
            }
            [cell configureCommonWithRow:row theme:self.theme];
            BOOL isSecret = (row.type == K93FormRowTypeSecret);
            cell.isSecretField = isSecret;
            cell.fieldBgView.image = (row.validationError.length > 0) ? self.fieldErrorImage : self.fieldNormalImage;

            K93FormSecureTextField *tf = cell.textField;
            tf.delegate = self;
            tf.enabled = row.enabled;
            tf.blockSecretClipboardActions = isSecret;
            tf.secureTextEntry = (isSecret && !row.secretRevealed);
            tf.autocapitalizationType = isSecret ? UITextAutocapitalizationTypeNone : row.autocapitalizationType;
            tf.autocorrectionType = isSecret ? UITextAutocorrectionTypeNo : row.autocorrectionType;
            tf.spellCheckingType = isSecret ? UITextSpellCheckingTypeNo : UITextSpellCheckingTypeDefault;
            tf.clearButtonMode = isSecret ? UITextFieldViewModeNever : row.clearButtonMode;
            tf.text = row.stringValue ?: @"";
            tf.font = row.monospaceValue
                ? ([UIFont fontWithName:@"Menlo" size:13.5f] ?: [UIFont systemFontOfSize:13.5f])
                : ([UIFont fontWithName:@"HelveticaNeue" size:14.5f] ?: [UIFont systemFontOfSize:14.5f]);
            tf.textColor = row.enabled ? self.theme.inkColor : self.theme.mutedColor;
            tf.tintColor = self.theme.accentColor;
            tf.keyboardType = row.keyboardType;
            tf.keyboardAppearance = self.theme.isDark ? UIKeyboardAppearanceDark : UIKeyboardAppearanceDefault;
            tf.returnKeyType = ([self nextEditableKeyAfterKey:row.key] != nil) ? UIReturnKeyNext : UIReturnKeyDone;
            if (row.placeholder.length > 0) {
                tf.attributedPlaceholder = [[NSAttributedString alloc] initWithString:row.placeholder
                                                                           attributes:@{
                    NSForegroundColorAttributeName: self.theme.mutedColor
                }];
            } else {
                tf.attributedPlaceholder = nil;
                tf.placeholder = nil;
            }

            if (isSecret) {
                [cell.revealButton setTitle:(row.secretRevealed ? @"Hide" : @"Show") forState:UIControlStateNormal];
                [cell.revealButton setTitleColor:self.theme.accentOnGlassColor forState:UIControlStateNormal];
                [cell.revealButton setBackgroundImage:self.revealPillImage forState:UIControlStateNormal];
                cell.revealButton.enabled = row.enabled;
            }

            __weak K93FormTextCell *weakCell = cell;
            cell.onTextChanged = ^(NSString *text) {
                __strong typeof(weakSelf) strongSelf = weakSelf;
                K93FormRow *target = (rowKey.length > 0 ? [strongSelf rowForKey:rowKey] : nil) ?: weakRow;
                if (!strongSelf || !target) return;
                [strongSelf dispatchValueChangedForRow:target newValue:text];
                if (strongSelf.validatesOnEdit && weakCell) {
                    BOOL hasErr = (target.validationError.length > 0);
                    weakCell.fieldBgView.image = hasErr
                        ? strongSelf.fieldErrorImage
                        : strongSelf.fieldNormalImage;
                    weakCell.rowErrorLabel.text = target.validationError;
                    weakCell.rowErrorLabel.hidden = !hasErr;
                    if (weakCell.hasError != hasErr) {
                        weakCell.hasError = hasErr;
                        [weakCell setNeedsLayout];
                        [strongSelf.tableView beginUpdates];
                        [strongSelf.tableView endUpdates];
                    }
                }
            };
            cell.onRevealToggled = ^(BOOL revealed) {
                __strong typeof(weakSelf) strongSelf = weakSelf;
                K93FormRow *target = (rowKey.length > 0 ? [strongSelf rowForKey:rowKey] : nil) ?: weakRow;
                if (target) {
                    target.secretRevealed = revealed;
                }
            };
            return cell;
        }

        case K93FormRowTypeSegmented: {
            static NSString *kSegID = @"K93FormSegmentedCell";
            K93FormSegmentedCell *cell = [tableView dequeueReusableCellWithIdentifier:kSegID];
            if (!cell) {
                cell = [[K93FormSegmentedCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kSegID];
            }
            [cell configureCommonWithRow:row theme:self.theme];
            cell.stackedLayout = [self shouldStackSegmentedRow:row];
            cell.segmentedControl.tintColor = self.theme.accentColor;
            UIFont *segFont = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.5f] ?: [UIFont systemFontOfSize:12.5f];
            [cell.segmentedControl setTitleTextAttributes:@{
                NSForegroundColorAttributeName: self.theme.onAccentButtonColor,
                NSFontAttributeName: segFont
            } forState:UIControlStateSelected];
            [cell.segmentedControl setTitleTextAttributes:@{
                NSForegroundColorAttributeName: self.theme.accentColor,
                NSFontAttributeName: segFont
            } forState:UIControlStateNormal];
            cell.segmentedControl.enabled = row.enabled;
            [cell configureOptions:(row.options ?: @[]) selectedIndex:row.integerValue];
            cell.onSegmentChanged = ^(NSInteger index) {
                __strong typeof(weakSelf) strongSelf = weakSelf;
                K93FormRow *target = (rowKey.length > 0 ? [strongSelf rowForKey:rowKey] : nil) ?: weakRow;
                if (strongSelf && target) {
                    [strongSelf dispatchValueChangedForRow:target newValue:@(index)];
                }
            };
            return cell;
        }

        case K93FormRowTypePicker:
        case K93FormRowTypeNumber:
        case K93FormRowTypeInfo: {
            static NSString *kValID = @"K93FormValueCell";
            K93FormValueCell *cell = [tableView dequeueReusableCellWithIdentifier:kValID];
            if (!cell) {
                cell = [[K93FormValueCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kValID];
            }
            [cell configureCommonWithRow:row theme:self.theme];

            if (row.type == K93FormRowTypePicker) {
                NSInteger idx = row.integerValue;
                NSString *disp = (idx >= 0 && idx < (NSInteger)row.options.count) ? row.options[(NSUInteger)idx] : @"--";
                cell.valueLabel.text = disp;
                cell.valueLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:14.0f] ?: [UIFont systemFontOfSize:14.0f];
                cell.valueLabel.textColor = row.enabled ? self.theme.accentColor : self.theme.mutedColor;
                cell.showChevron = YES;
                BOOL expanded = (row.pickerPresentation == K93FormPickerPresentationInline &&
                                 [self.expandedInlinePickerKey isEqualToString:row.key]);
                cell.chevronLabel.text = expanded ? @"v" : @">";
                cell.chevronLabel.textColor = self.theme.mutedColor;
                cell.selectionStyle = row.enabled ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
            } else if (row.type == K93FormRowTypeNumber) {
                NSString *unit = row.unitLabel;
                cell.valueLabel.text = (unit.length > 0)
                    ? [NSString stringWithFormat:@"%ld %@", (long)row.integerValue, unit]
                    : [NSString stringWithFormat:@"%ld", (long)row.integerValue];
                cell.valueLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:13.5f] ?: [UIFont boldSystemFontOfSize:13.5f];
                cell.valueLabel.textColor = row.enabled ? self.theme.accentColor : self.theme.mutedColor;
                cell.showChevron = YES;
                cell.chevronLabel.text = @">";
                cell.chevronLabel.textColor = self.theme.mutedColor;
                cell.selectionStyle = row.enabled ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
            } else {
                NSString *detail = row.detailText ?: row.stringValue ?: @"";
                cell.valueLabel.text = detail;
                cell.valueLabel.font = row.monospaceValue
                    ? ([UIFont fontWithName:@"Menlo" size:13.0f] ?: [UIFont systemFontOfSize:13.0f])
                    : ([UIFont fontWithName:@"HelveticaNeue" size:13.5f] ?: [UIFont systemFontOfSize:13.5f]);
                cell.valueLabel.textColor = self.theme.secondaryTextColor;
                cell.showChevron = NO;
                cell.selectionStyle = row.copyableOnTap ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
            }
            return cell;
        }

        case K93FormRowTypeAction: {
            static NSString *kActID = @"K93FormActionCell";
            K93FormActionCell *cell = [tableView dequeueReusableCellWithIdentifier:kActID];
            if (!cell) {
                cell = [[K93FormActionCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kActID];
            }
            [cell configureCommonWithRow:row theme:self.theme];
            cell.actionStyle = row.actionStyle;
            cell.actionLabel.text = row.title ?: @"";
            cell.detailRightLabel.text = row.detailText;
            cell.detailRightLabel.textColor = self.theme.mutedColor;
            cell.selectionStyle = row.enabled ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;

            if (row.actionStyle == K93FormActionStylePrimary) {
                cell.primaryBgView.image = self.primaryButtonImage;
                cell.actionLabel.textColor = self.theme.onAccentButtonColor;
            } else if (row.actionStyle == K93FormActionStyleDestructive) {
                cell.actionLabel.textColor = row.enabled ? self.theme.dangerColor : self.theme.mutedColor;
                if (row.iconName.length > 0) {
                    cell.leadingIconView.image = [K93GlassAssetFactory vectorIconNamed:row.iconName
                                                                                 size:16.0f
                                                                                color:cell.actionLabel.textColor];
                }
            } else {
                cell.actionLabel.textColor = row.enabled ? self.theme.accentColor : self.theme.mutedColor;
            }
            return cell;
        }
    }
}

- (void)tableView:(UITableView *)tableView didSelectRowAtIndexPath:(NSIndexPath *)indexPath {
    [tableView deselectRowAtIndexPath:indexPath animated:YES];

    BOOL isWheel = NO;
    K93FormRow *row = [self modelRowForIndexPath:indexPath isInlineWheel:&isWheel];
    if (isWheel || !row) return;

    if (row.type == K93FormRowTypeText || row.type == K93FormRowTypeSecret) {
        UITableViewCell *cell = [tableView cellForRowAtIndexPath:indexPath];
        if ([cell isKindOfClass:[K93FormTextCell class]] && row.enabled) {
            [((K93FormTextCell *)cell).textField becomeFirstResponder];
        }
        return;
    }

    [self.view endEditing:YES];

    if (row.type == K93FormRowTypeInfo) {
        if (row.copyableOnTap) {
            NSString *val = row.detailText ?: row.stringValue;
            if (val.length > 0) {
                [UIPasteboard generalPasteboard].string = val;
                [K93ToastView showInView:self.view
                                 message:[NSString stringWithFormat:@"Copied %@", row.title.length ? row.title : @"value"]
                                iconName:@"copy"
                                   theme:self.theme
                                duration:1.6];
            }
        }
        return;
    }

    if (!row.enabled) return;

    __weak typeof(self) weakSelf = self;
    __weak K93FormRow *weakRow = row;
    NSString *rowKey = [row.key copy];

    if (row.type == K93FormRowTypePicker) {
        if (row.pickerPresentation == K93FormPickerPresentationInline) {
            if (row.options.count == 0) {
                return;
            }
            if ([self.expandedInlinePickerKey isEqualToString:row.key]) {
                self.expandedInlinePickerKey = nil;
            } else {
                self.expandedInlinePickerKey = row.key;
            }
            [self.tableView reloadData];
        } else {
            [K93OptionPickerSheetController presentOptionPickerFrom:self
                                                              title:row.title
                                                            message:row.pickerMessage
                                                            options:(row.options ?: @[])
                                                      selectedIndex:row.integerValue
                                                       confirmTitle:@"Apply"
                                                              theme:self.theme
                                                          onConfirm:^(NSInteger selectedIndex, NSString *selectedOption) {
                (void)selectedOption;
                __strong typeof(weakSelf) strongSelf = weakSelf;
                K93FormRow *target = (rowKey.length > 0 ? [strongSelf rowForKey:rowKey] : nil) ?: weakRow;
                if (!strongSelf || !target) return;
                [strongSelf dispatchValueChangedForRow:target newValue:@(selectedIndex)];
                NSIndexPath *ip = [strongSelf indexPathForRowKey:rowKey];
                if (ip &&
                    ip.section < [strongSelf.tableView numberOfSections] &&
                    ip.row < [strongSelf.tableView numberOfRowsInSection:ip.section]) {
                    [strongSelf.tableView reloadRowsAtIndexPaths:@[ip] withRowAnimation:UITableViewRowAnimationNone];
                } else {
                    [strongSelf.tableView reloadData];
                }
            }];
        }
    } else if (row.type == K93FormRowTypeNumber) {
        [K93NumberPickerSheetController presentNumberPickerFrom:self
                                                          title:row.title
                                                        message:row.pickerMessage
                                                   minimumValue:row.minimumValue
                                                   maximumValue:row.maximumValue
                                                   initialValue:row.integerValue
                                                    stepperStep:MAX(1, row.stepperStep)
                                                      unitLabel:row.unitLabel
                                                   confirmTitle:@"Apply"
                                                          theme:self.theme
                                                      onConfirm:^(NSInteger value) {
            __strong typeof(weakSelf) strongSelf = weakSelf;
            K93FormRow *target = (rowKey.length > 0 ? [strongSelf rowForKey:rowKey] : nil) ?: weakRow;
            if (!strongSelf || !target) return;
            [strongSelf dispatchValueChangedForRow:target newValue:@(value)];
            NSIndexPath *ip = [strongSelf indexPathForRowKey:rowKey];
            if (ip &&
                ip.section < [strongSelf.tableView numberOfSections] &&
                ip.row < [strongSelf.tableView numberOfRowsInSection:ip.section]) {
                [strongSelf.tableView reloadRowsAtIndexPaths:@[ip] withRowAnimation:UITableViewRowAnimationNone];
            } else {
                [strongSelf.tableView reloadData];
            }
        }];
    } else if (row.type == K93FormRowTypeAction) {
        if (row.onAction) {
            row.onAction(row);
        }
    }
}

@end
