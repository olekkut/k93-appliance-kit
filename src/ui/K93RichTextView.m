#import "K93RichTextView.h"
#import "K93MarkdownRenderer.h"
#import "K93GlassAssetFactory.h"
#import "K93OverlayViewController.h"
#import "runtime/K93MemoryCoordinator.h"
#import <CoreText/CoreText.h>
#import <math.h>

static NSString * const kK93MDLinkURLAttributeName = @"K93MDLinkURL";

#pragma mark - CoreText Helpers

static CTFontRef k93_createCTFont(NSString *name, CGFloat size) {
    CTFontRef f = CTFontCreateWithName((__bridge CFStringRef)name, size, NULL);
    if (!f) {
        f = CTFontCreateWithName(CFSTR("HelveticaNeue"), size, NULL);
    }
    return f;
}

static CGSize k93_measureAttributedString(NSAttributedString *attr, CGFloat maxWidth) {
    if (!attr || attr.length == 0 || maxWidth <= 8.0f) {
        return CGSizeMake(maxWidth, 20.0f);
    }
    CTFramesetterRef fs = CTFramesetterCreateWithAttributedString((__bridge CFAttributedStringRef)attr);
    if (!fs) return CGSizeMake(maxWidth, 20.0f);
    CFRange fitRange = CFRangeMake(0, 0);
    CGSize sz = CTFramesetterSuggestFrameSizeWithConstraints(
        fs, CFRangeMake(0, (CFIndex)attr.length), NULL, CGSizeMake(maxWidth, 20000.0f), &fitRange);
    CFRelease(fs);
    return CGSizeMake(ceilf((float)sz.width), ceilf((float)sz.height) + 2.0f);
}

#pragma mark - K93CoreTextBlockCanvas (Direct CoreText View with Link Hit-Testing)

@interface K93CoreTextBlockCanvas : UIView
@property (nonatomic, copy, nullable) NSAttributedString *attributedText;
@property (nonatomic, copy, nullable) void (^onLinkTapped)(NSURL *url);
@end

@implementation K93CoreTextBlockCanvas

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        UITapGestureRecognizer *tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(handleTap:)];
        [self addGestureRecognizer:tap];
    }
    return self;
}

- (void)setAttributedText:(nullable NSAttributedString *)attributedText {
    _attributedText = [attributedText copy];
    [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect {
    (void)rect;
    if (self.attributedText.length == 0) return;

    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (!ctx) return;

    CGRect b = self.bounds;
    if (b.size.width <= 4.0f || b.size.height <= 4.0f) return;

    CGContextSaveGState(ctx);
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CGContextTranslateCTM(ctx, 0.0f, b.size.height);
    CGContextScaleCTM(ctx, 1.0f, -1.0f);

    CTFramesetterRef fs = CTFramesetterCreateWithAttributedString((__bridge CFAttributedStringRef)self.attributedText);
    if (fs) {
        CGMutablePathRef path = CGPathCreateMutable();
        CGPathAddRect(path, NULL, CGRectMake(0.0f, 0.0f, b.size.width, b.size.height));
        CTFrameRef frame = CTFramesetterCreateFrame(fs, CFRangeMake(0, (CFIndex)self.attributedText.length), path, NULL);
        if (frame) {
            CTFrameDraw(frame, ctx);

            /* CoreText ignores NSStrikethroughStyleAttributeName; draw 1px strikethrough lines explicitly. */
            CFArrayRef lines = CTFrameGetLines(frame);
            CFIndex lineCount = CFArrayGetCount(lines);
            if (lineCount > 0) {
                CGPoint *origins = (CGPoint *)calloc((size_t)lineCount, sizeof(CGPoint));
                if (origins) {
                    CTFrameGetLineOrigins(frame, CFRangeMake(0, 0), origins);
                    for (CFIndex i = 0; i < lineCount; i++) {
                        CTLineRef line = (CTLineRef)CFArrayGetValueAtIndex(lines, i);
                        CFArrayRef runs = CTLineGetGlyphRuns(line);
                        CFIndex runCount = CFArrayGetCount(runs);
                        for (CFIndex r = 0; r < runCount; r++) {
                            CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs, r);
                            CFDictionaryRef rAttrs = CTRunGetAttributes(run);
                            if (!rAttrs) continue;
                            NSNumber *strikeNum = (__bridge NSNumber *)CFDictionaryGetValue(
                                rAttrs, (__bridge const void *)NSStrikethroughStyleAttributeName);
                            if (!strikeNum || [strikeNum integerValue] == 0) continue;

                            CFRange rRange = CTRunGetStringRange(run);
                            if (rRange.length <= 0) continue;
                            CGFloat x0 = origins[i].x + CTLineGetOffsetForStringIndex(line, rRange.location, NULL);
                            CGFloat x1 = origins[i].x + CTLineGetOffsetForStringIndex(line, rRange.location + rRange.length, NULL);
                            if (x1 <= x0 + 0.5f) continue;

                            CTFontRef rf = (CTFontRef)CFDictionaryGetValue(rAttrs, kCTFontAttributeName);
                            CGFloat xh = rf ? CTFontGetXHeight(rf) : 8.0f;
                            CGFloat strikeY = floorf((float)(origins[i].y + xh * 0.5f)) + 0.5f;

                            CGColorRef fg = (CGColorRef)CFDictionaryGetValue(rAttrs, kCTForegroundColorAttributeName);
                            CGContextSaveGState(ctx);
                            CGContextSetLineWidth(ctx, 1.0f);
                            if (fg) {
                                CGContextSetStrokeColorWithColor(ctx, fg);
                            } else {
                                CGContextSetRGBStrokeColor(ctx, 0.5f, 0.5f, 0.5f, 1.0f);
                            }
                            CGContextMoveToPoint(ctx, floorf((float)x0), strikeY);
                            CGContextAddLineToPoint(ctx, ceilf((float)x1), strikeY);
                            CGContextStrokePath(ctx);
                            CGContextRestoreGState(ctx);
                        }
                    }
                    free(origins);
                }
            }
            CFRelease(frame);
        }
        CGPathRelease(path);
        CFRelease(fs);
    }
    CGContextRestoreGState(ctx);
}

- (void)handleTap:(UITapGestureRecognizer *)gr {
    if (!self.onLinkTapped || self.attributedText.length == 0) return;
    CGPoint pt = [gr locationInView:self];
    CGRect b = self.bounds;
    if (b.size.width <= 4.0f || b.size.height <= 4.0f) return;

    CTFramesetterRef fs = CTFramesetterCreateWithAttributedString((__bridge CFAttributedStringRef)self.attributedText);
    if (!fs) return;

    CGMutablePathRef path = CGPathCreateMutable();
    CGPathAddRect(path, NULL, CGRectMake(0.0f, 0.0f, b.size.width, b.size.height));
    CTFrameRef frame = CTFramesetterCreateFrame(fs, CFRangeMake(0, (CFIndex)self.attributedText.length), path, NULL);
    NSURL *hitURL = nil;

    if (frame) {
        CFArrayRef lines = CTFrameGetLines(frame);
        CFIndex lineCount = CFArrayGetCount(lines);
        if (lineCount > 0) {
            CGPoint *origins = (CGPoint *)calloc((size_t)lineCount, sizeof(CGPoint));
            if (origins) {
                CTFrameGetLineOrigins(frame, CFRangeMake(0, 0), origins);
                CGPoint ctPt = CGPointMake(pt.x, b.size.height - pt.y);
                for (CFIndex i = 0; i < lineCount; i++) {
                    CTLineRef line = (CTLineRef)CFArrayGetValueAtIndex(lines, i);
                    CGFloat ascent = 0.0f, descent = 0.0f, leading = 0.0f;
                    double lineW = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
                    CGFloat lineMinY = origins[i].y - descent - 4.0f;
                    CGFloat lineMaxY = origins[i].y + ascent + 4.0f;
                    if (ctPt.y >= lineMinY && ctPt.y <= lineMaxY) {
                        CGPoint rel = CGPointMake(ctPt.x - origins[i].x, ctPt.y - origins[i].y);
                        if (rel.x >= 0.0f && (double)rel.x <= lineW) {
                            CFRange lRange = CTLineGetStringRange(line);
                            CFIndex idx = CTLineGetStringIndexForPosition(line, rel);
                            if (idx > lRange.location) {
                                if (idx >= lRange.location + lRange.length ||
                                    CTLineGetOffsetForStringIndex(line, idx, NULL) > rel.x) {
                                    idx--;
                                }
                            }
                            if (idx >= lRange.location &&
                                idx < lRange.location + lRange.length &&
                                (NSUInteger)idx < self.attributedText.length) {
                                id attrVal = [self.attributedText attribute:kK93MDLinkURLAttributeName
                                                                    atIndex:(NSUInteger)idx
                                                             effectiveRange:NULL];
                                if ([attrVal isKindOfClass:[NSString class]]) {
                                    NSString *urlStr = (NSString *)attrVal;
                                    hitURL = [NSURL URLWithString:urlStr];
                                    if (!hitURL && urlStr.length > 0) {
                                        NSString *enc = [urlStr stringByAddingPercentEncodingWithAllowedCharacters:
                                                         [NSCharacterSet URLFragmentAllowedCharacterSet]];
                                        if (enc.length > 0) {
                                            hitURL = [NSURL URLWithString:enc];
                                        }
                                    }
                                }
                            }
                        }
                        break;
                    }
                }
                free(origins);
            }
        }
        CFRelease(frame);
    }
    CGPathRelease(path);
    CFRelease(fs);

    if (hitURL && self.onLinkTapped) {
        self.onLinkTapped(hitURL);
    }
}

@end

#pragma mark - Recycled Table Cells (Zero WebView, Zero FBO Shadows)

@interface K93MDTextCell : UITableViewCell
@property (nonatomic, strong) K93CoreTextBlockCanvas *canvas;
@property (nonatomic, strong) UIView *quoteBarView;
@property (nonatomic, strong) UIView *headingUnderlineView;
@property (nonatomic, assign) CGFloat leftInset;
@property (nonatomic, assign) CGFloat topPad;
@property (nonatomic, assign) BOOL showQuoteBar;
@property (nonatomic, assign) BOOL showHeadingUnderline;
@end

@implementation K93MDTextCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        self.backgroundColor = [UIColor clearColor];
        self.contentView.backgroundColor = [UIColor clearColor];

        _quoteBarView = [[UIView alloc] initWithFrame:CGRectZero];
        _quoteBarView.hidden = YES;
        [self.contentView addSubview:_quoteBarView];

        _canvas = [[K93CoreTextBlockCanvas alloc] initWithFrame:CGRectZero];
        [self.contentView addSubview:_canvas];

        _headingUnderlineView = [[UIView alloc] initWithFrame:CGRectZero];
        _headingUnderlineView.hidden = YES;
        [self.contentView addSubview:_headingUnderlineView];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    CGFloat rightPad = 16.0f;
    CGFloat x = self.leftInset;
    CGFloat cw = MAX(40.0f, w - x - rightPad);

    if (self.showQuoteBar) {
        self.quoteBarView.hidden = NO;
        self.quoteBarView.frame = CGRectMake(MAX(16.0f, x - 12.0f), self.topPad, 3.0f, MAX(12.0f, h - self.topPad - 8.0f));
    } else {
        self.quoteBarView.hidden = YES;
    }

    CGFloat underlineExtra = self.showHeadingUnderline ? 6.0f : 0.0f;
    self.canvas.frame = CGRectMake(x, self.topPad, cw, MAX(12.0f, h - self.topPad - 6.0f - underlineExtra));

    if (self.showHeadingUnderline) {
        self.headingUnderlineView.hidden = NO;
        self.headingUnderlineView.frame = CGRectMake(16.0f, h - 4.0f, MAX(40.0f, w - 32.0f), 1.0f);
    } else {
        self.headingUnderlineView.hidden = YES;
    }
}

@end

@interface K93MDCodeCell : UITableViewCell
@property (nonatomic, strong) UIView *boxView;
@property (nonatomic, strong) UIView *headerBar;
@property (nonatomic, strong) UILabel *langLabel;
@property (nonatomic, strong) UIButton *codeCopyButton;
@property (nonatomic, strong) UIView *headerDivider;
@property (nonatomic, strong) UIScrollView *codeScrollView;
@property (nonatomic, strong) UILabel *codeLabel;
@property (nonatomic, copy) NSString *rawCode;
@property (nonatomic, copy, nullable) NSString *languageTag;
@property (nonatomic, copy, nullable) void (^onCopyTapped)(NSString *code, NSString * _Nullable lang);
@end

@implementation K93MDCodeCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        self.backgroundColor = [UIColor clearColor];
        self.contentView.backgroundColor = [UIColor clearColor];

        _boxView = [[UIView alloc] initWithFrame:CGRectZero];
        _boxView.opaque = YES;
        _boxView.layer.borderWidth = 1.0f;
        [self.contentView addSubview:_boxView];

        _headerBar = [[UIView alloc] initWithFrame:CGRectZero];
        _headerBar.opaque = YES;
        [_boxView addSubview:_headerBar];

        _langLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _langLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:11.5f] ?: [UIFont boldSystemFontOfSize:11.5f];
        [_headerBar addSubview:_langLabel];

        _codeCopyButton = [UIButton buttonWithType:UIButtonTypeCustom];
        _codeCopyButton.titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:12.5f] ?: [UIFont systemFontOfSize:12.5f];
        [_codeCopyButton setTitle:@"Copy" forState:UIControlStateNormal];
        _codeCopyButton.imageEdgeInsets = UIEdgeInsetsMake(0.0f, 0.0f, 0.0f, 5.0f);
        _codeCopyButton.contentEdgeInsets = UIEdgeInsetsMake(0.0f, 10.0f, 0.0f, 10.0f);
        [_codeCopyButton addTarget:self action:@selector(handleCopyTap) forControlEvents:UIControlEventTouchUpInside];
        [_headerBar addSubview:_codeCopyButton];

        _headerDivider = [[UIView alloc] initWithFrame:CGRectZero];
        [_boxView addSubview:_headerDivider];

        _codeScrollView = [[UIScrollView alloc] initWithFrame:CGRectZero];
        _codeScrollView.showsVerticalScrollIndicator = YES;
        _codeScrollView.showsHorizontalScrollIndicator = YES;
        _codeScrollView.alwaysBounceHorizontal = YES;
        [_boxView addSubview:_codeScrollView];

        _codeLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _codeLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
        _codeLabel.numberOfLines = 0;
        _codeLabel.lineBreakMode = NSLineBreakByClipping;
        [_codeScrollView addSubview:_codeLabel];
    }
    return self;
}

- (void)prepareForReuse {
    [super prepareForReuse];
    self.codeScrollView.contentOffset = CGPointZero;
}

- (void)handleCopyTap {
    if (self.onCopyTapped) {
        self.onCopyTapped(self.rawCode ?: @"", self.languageTag);
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    CGFloat boxW = MAX(80.0f, w - 32.0f);
    CGFloat boxH = MAX(64.0f, h - 12.0f);
    self.boxView.frame = CGRectMake(16.0f, 6.0f, boxW, boxH);

    CGFloat hdrH = 32.0f;
    self.headerBar.frame = CGRectMake(1.0f, 1.0f, boxW - 2.0f, hdrH);
    self.codeCopyButton.frame = CGRectMake(boxW - 86.0f, 2.0f, 80.0f, hdrH - 4.0f);
    self.langLabel.frame = CGRectMake(12.0f, 0.0f, MAX(60.0f, boxW - 106.0f), hdrH);
    self.headerDivider.frame = CGRectMake(1.0f, hdrH + 1.0f, boxW - 2.0f, 1.0f);

    CGFloat bodyY = hdrH + 2.0f;
    CGFloat bodyH = MAX(24.0f, boxH - bodyY - 1.0f);
    self.codeScrollView.frame = CGRectMake(1.0f, bodyY, boxW - 2.0f, bodyH);

    CGSize codeSz = [self.codeLabel sizeThatFits:CGSizeMake(10000.0f, 20000.0f)];
    CGFloat contentW = MAX(boxW - 2.0f, ceilf((float)codeSz.width) + 24.0f);
    CGFloat contentH = MAX(bodyH, ceilf((float)codeSz.height) + 18.0f);
    self.codeLabel.frame = CGRectMake(12.0f, 9.0f, contentW - 24.0f, contentH - 18.0f);
    self.codeScrollView.contentSize = CGSizeMake(contentW, contentH);
}

@end

@interface K93MDThinkingCell : UITableViewCell
@property (nonatomic, strong) UIView *cardView;
@property (nonatomic, strong) UIButton *headerButton;
@property (nonatomic, strong) UIImageView *iconView;
@property (nonatomic, strong) UILabel *titleLabel;
@property (nonatomic, strong) UILabel *chevronLabel;
@property (nonatomic, strong) UIView *divider;
@property (nonatomic, strong) UILabel *bodyLabel;
@property (nonatomic, assign) BOOL expanded;
@property (nonatomic, copy, nullable) void (^onToggleExpanded)(void);
@end

@implementation K93MDThinkingCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        self.backgroundColor = [UIColor clearColor];
        self.contentView.backgroundColor = [UIColor clearColor];

        _cardView = [[UIView alloc] initWithFrame:CGRectZero];
        _cardView.opaque = YES;
        _cardView.layer.borderWidth = 1.0f;
        [self.contentView addSubview:_cardView];

        _headerButton = [UIButton buttonWithType:UIButtonTypeCustom];
        [_headerButton addTarget:self action:@selector(handleHeaderTap) forControlEvents:UIControlEventTouchUpInside];
        [_cardView addSubview:_headerButton];

        _iconView = [[UIImageView alloc] initWithFrame:CGRectZero];
        _iconView.contentMode = UIViewContentModeCenter;
        _iconView.userInteractionEnabled = NO;
        [_headerButton addSubview:_iconView];

        _titleLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _titleLabel.font = [UIFont fontWithName:@"HelveticaNeue-Medium" size:13.5f] ?: [UIFont systemFontOfSize:13.5f];
        _titleLabel.userInteractionEnabled = NO;
        [_headerButton addSubview:_titleLabel];

        _chevronLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _chevronLabel.font = [UIFont fontWithName:@"Menlo-Bold" size:12.0f] ?: [UIFont boldSystemFontOfSize:12.0f];
        _chevronLabel.textAlignment = NSTextAlignmentRight;
        _chevronLabel.userInteractionEnabled = NO;
        [_headerButton addSubview:_chevronLabel];

        _divider = [[UIView alloc] initWithFrame:CGRectZero];
        [_cardView addSubview:_divider];

        _bodyLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _bodyLabel.font = [UIFont fontWithName:@"Menlo-Regular" size:12.5f] ?: [UIFont systemFontOfSize:12.5f];
        _bodyLabel.numberOfLines = 0;
        [_cardView addSubview:_bodyLabel];
    }
    return self;
}

- (void)handleHeaderTap {
    if (self.onToggleExpanded) {
        self.onToggleExpanded();
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    CGFloat cardW = MAX(80.0f, w - 32.0f);
    CGFloat cardH = MAX(40.0f, h - 12.0f);
    self.cardView.frame = CGRectMake(16.0f, 6.0f, cardW, cardH);

    CGFloat hdrH = 38.0f;
    self.headerButton.frame = CGRectMake(1.0f, 1.0f, cardW - 2.0f, hdrH);
    self.iconView.frame = CGRectMake(12.0f, 11.0f, 16.0f, 16.0f);
    self.chevronLabel.frame = CGRectMake(cardW - 58.0f, 0.0f, 44.0f, hdrH);
    self.titleLabel.frame = CGRectMake(36.0f, 0.0f, MAX(40.0f, cardW - 102.0f), hdrH);

    if (self.expanded) {
        self.divider.hidden = NO;
        self.bodyLabel.hidden = NO;
        self.divider.frame = CGRectMake(1.0f, hdrH + 1.0f, cardW - 2.0f, 1.0f);
        self.bodyLabel.frame = CGRectMake(14.0f, hdrH + 10.0f, MAX(40.0f, cardW - 28.0f), MAX(16.0f, cardH - hdrH - 20.0f));
    } else {
        self.divider.hidden = YES;
        self.bodyLabel.hidden = YES;
    }
}

@end

#pragma mark - K93MDTableCanvas & Cell (Native GFM Tables via CoreGraphics + CoreText)

@interface K93MDTableModel : NSObject
@property (nonatomic, assign) NSUInteger rowCount;
@property (nonatomic, assign) NSUInteger colCount;
@property (nonatomic, copy) NSArray<NSArray<NSString *> *> *rows;
@property (nonatomic, copy) NSArray<NSNumber *> *colWidths;
@property (nonatomic, copy) NSArray<NSNumber *> *colAligns;
@property (nonatomic, assign) CGFloat totalWidth;
@property (nonatomic, assign) CGFloat totalHeight;
@end

@implementation K93MDTableModel
@end

@interface K93MDTableCanvas : UIView
@property (nonatomic, strong, nullable) K93MDTableModel *model;
@property (nonatomic, strong, nullable) K93Theme *theme;
@end

@implementation K93MDTableCanvas

- (instancetype)initWithFrame:(CGRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.opaque = YES;
        self.contentMode = UIViewContentModeRedraw;
    }
    return self;
}

- (void)drawRect:(CGRect)rect {
    (void)rect;
    K93MDTableModel *m = self.model;
    K93Theme *t = self.theme ?: [K93Theme currentTheme];
    if (!m || m.rowCount == 0 || m.colCount == 0) return;

    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (!ctx) return;

    CGFloat w = self.bounds.size.width;
    CGFloat h = self.bounds.size.height;
    [t.elevatedColor setFill];
    CGContextFillRect(ctx, self.bounds);

    const CGFloat rowH = 34.0f;
    UIFont *hdrFont = [UIFont fontWithName:@"HelveticaNeue-Bold" size:13.0f] ?: [UIFont boldSystemFontOfSize:13.0f];
    UIFont *bodyFont = [UIFont fontWithName:@"HelveticaNeue" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];

    for (NSUInteger r = 0; r < m.rowCount; r++) {
        CGFloat y = (CGFloat)r * rowH;
        CGRect rowRect = CGRectMake(0.0f, y, w, rowH);
        if (r == 0) {
            [t.activePillFillColor setFill];
            CGContextFillRect(ctx, rowRect);
        } else if (r % 2 == 0) {
            [[t.activePillFillColor colorWithAlphaComponent:0.04f] setFill];
            CGContextFillRect(ctx, rowRect);
        }

        NSArray<NSString *> *cells = (r < m.rows.count) ? m.rows[r] : @[];
        CGFloat x = 0.0f;
        for (NSUInteger c = 0; c < m.colCount; c++) {
            CGFloat cw = (c < m.colWidths.count) ? (CGFloat)[m.colWidths[c] doubleValue] : 100.0f;
            NSString *txt = (c < cells.count) ? cells[c] : @"";
            NSInteger align = (c < m.colAligns.count) ? m.colAligns[c].integerValue : K93_MD_ALIGN_LEFT;

            NSMutableParagraphStyle *ps = [[NSMutableParagraphStyle alloc] init];
            ps.lineBreakMode = NSLineBreakByTruncatingTail;
            if (align == K93_MD_ALIGN_CENTER) ps.alignment = NSTextAlignmentCenter;
            else if (align == K93_MD_ALIGN_RIGHT) ps.alignment = NSTextAlignmentRight;
            else ps.alignment = NSTextAlignmentLeft;

            NSDictionary *attrs = @{
                NSFontAttributeName: (r == 0 ? hdrFont : bodyFont),
                NSForegroundColorAttributeName: (r == 0 ? t.primaryOnGlassColor : t.inkColor),
                NSParagraphStyleAttributeName: ps
            };
            CGRect textRect = CGRectMake(x + 10.0f, y + 8.0f, MAX(20.0f, cw - 20.0f), rowH - 12.0f);
            [txt drawInRect:textRect withAttributes:attrs];
            x += cw;
        }
    }

    /* Crisp 1x integer-snapped grid lines */
    CGContextSetStrokeColorWithColor(ctx, t.gridLineColor.CGColor);
    CGContextSetLineWidth(ctx, 1.0f);
    for (NSUInteger r = 0; r <= m.rowCount; r++) {
        CGFloat ly = floorf((float)((CGFloat)r * rowH)) + 0.5f;
        if (ly > h - 0.5f) ly = h - 0.5f;
        CGContextMoveToPoint(ctx, 0.0f, ly);
        CGContextAddLineToPoint(ctx, w, ly);
    }
    CGFloat gx = 0.0f;
    for (NSUInteger c = 0; c <= m.colCount; c++) {
        CGFloat lx = floorf((float)gx) + 0.5f;
        if (lx > w - 0.5f) lx = w - 0.5f;
        CGContextMoveToPoint(ctx, lx, 0.0f);
        CGContextAddLineToPoint(ctx, lx, h);
        if (c < m.colWidths.count) {
            gx += (CGFloat)[m.colWidths[c] doubleValue];
        }
    }
    CGContextStrokePath(ctx);
}

@end

@interface K93MDTableCell : UITableViewCell
@property (nonatomic, strong) UIScrollView *scrollView;
@property (nonatomic, strong) K93MDTableCanvas *tableCanvas;
@end

@implementation K93MDTableCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        self.backgroundColor = [UIColor clearColor];
        self.contentView.backgroundColor = [UIColor clearColor];

        _scrollView = [[UIScrollView alloc] initWithFrame:CGRectZero];
        _scrollView.showsVerticalScrollIndicator = NO;
        _scrollView.showsHorizontalScrollIndicator = YES;
        [self.contentView addSubview:_scrollView];

        _tableCanvas = [[K93MDTableCanvas alloc] initWithFrame:CGRectZero];
        [_scrollView addSubview:_tableCanvas];
    }
    return self;
}

- (void)prepareForReuse {
    [super prepareForReuse];
    self.scrollView.contentOffset = CGPointZero;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    self.scrollView.frame = CGRectMake(16.0f, 6.0f, MAX(40.0f, w - 32.0f), MAX(24.0f, h - 12.0f));
    K93MDTableModel *m = self.tableCanvas.model;
    if (m) {
        CGFloat cw = MAX(self.scrollView.bounds.size.width, m.totalWidth);
        CGFloat ch = m.totalHeight;
        self.tableCanvas.frame = CGRectMake(0.0f, 0.0f, cw, ch);
        self.scrollView.contentSize = CGSizeMake(cw, ch);
    }
}

@end

@interface K93MDHRCell : UITableViewCell
@property (nonatomic, strong) UIView *lineView;
@end

@implementation K93MDHRCell

- (instancetype)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(nullable NSString *)reuseIdentifier {
    self = [super initWithStyle:style reuseIdentifier:reuseIdentifier];
    if (self) {
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        self.backgroundColor = [UIColor clearColor];
        self.contentView.backgroundColor = [UIColor clearColor];
        _lineView = [[UIView alloc] initWithFrame:CGRectZero];
        [self.contentView addSubview:_lineView];
    }
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.contentView.bounds));
    CGFloat h = floorf((float)CGRectGetHeight(self.contentView.bounds));
    self.lineView.frame = CGRectMake(16.0f, floorf((float)(h * 0.5f)), MAX(40.0f, w - 32.0f), 1.0f);
}

@end

#pragma mark - K93RichTextView

@interface K93RichTextView () <UITableViewDataSource, UITableViewDelegate> {
    K93MDDocument _doc;
    BOOL _hasDoc;
}
@property (nonatomic, strong, readwrite) UITableView *tableView;
@property (nonatomic, strong) NSMutableIndexSet *expandedThinkingIndices;
@property (nonatomic, strong) NSMutableDictionary<NSNumber *, NSAttributedString *> *attrCache;
@property (nonatomic, strong) NSMutableDictionary<NSNumber *, K93MDTableModel *> *tableCache;
@property (nonatomic, strong) NSMutableDictionary<NSNumber *, NSNumber *> *heightCache;
@property (nonatomic, assign) CGFloat lastMeasuredWidth;
@property (nonatomic, copy) NSString *memoryHandlerKey;
@end

@implementation K93RichTextView

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithFrame:frame theme:nil];
}

- (instancetype)initWithFrame:(CGRect)frame theme:(nullable K93Theme *)theme {
    self = [super initWithFrame:frame];
    if (self) {
        _theme = theme ?: [K93Theme currentTheme];
        _baseFontSize = 15.0f;
        _contentInsets = UIEdgeInsetsMake(12.0f, 0.0f, 20.0f, 0.0f);
        _expandedThinkingIndices = [NSMutableIndexSet indexSet];
        _attrCache = [NSMutableDictionary dictionary];
        _tableCache = [NSMutableDictionary dictionary];
        _heightCache = [NSMutableDictionary dictionary];

        _tableView = [[UITableView alloc] initWithFrame:self.bounds style:UITableViewStylePlain];
        _tableView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _tableView.dataSource = self;
        _tableView.delegate = self;
        _tableView.separatorStyle = UITableViewCellSeparatorStyleNone;
        _tableView.contentInset = _contentInsets;
        _tableView.scrollIndicatorInsets = _contentInsets;
        _tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectZero];
        [self addSubview:_tableView];

        [self applyTheme:_theme];

        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(handleThemeNotification:)
                                                     name:K93ThemeDidChangeNotification
                                                   object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(handleMemoryWarningNotification:)
                                                     name:UIApplicationDidReceiveMemoryWarningNotification
                                                   object:nil];

        _memoryHandlerKey = [NSString stringWithFormat:@"K93RichTextView_%p", (void *)self];
        __weak typeof(self) weakSelf = self;
        [[K93MemoryCoordinator sharedCoordinator] registerHandler:^(K93MemoryTier tier) {
            (void)tier;
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            [strongSelf purgeRenderCaches];
        }
                                                       forMinTier:K93MemoryTier1
                                                         priority:K93MemoryHandlerPriorityNormal
                                                              key:_memoryHandlerKey];
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    if (_memoryHandlerKey.length > 0) {
        [[K93MemoryCoordinator sharedCoordinator] unregisterHandlerForKey:_memoryHandlerKey];
    }
    _tableView.dataSource = nil;
    _tableView.delegate = nil;
    if (_hasDoc) {
        k93_md_document_free(&_doc);
        _hasDoc = NO;
    }
}

- (void)purgeRenderCaches {
    [self.attrCache removeAllObjects];
    [self.tableCache removeAllObjects];
    [self.heightCache removeAllObjects];
}

- (void)handleMemoryWarningNotification:(NSNotification *)note {
    (void)note;
    [self purgeRenderCaches];
}

- (void)handleThemeNotification:(NSNotification *)note {
    (void)note;
    [self applyTheme:[K93Theme currentTheme]];
}

- (NSUInteger)blockCount {
    return _hasDoc ? (NSUInteger)_doc.block_count : 0;
}

- (void)setContentInsets:(UIEdgeInsets)contentInsets {
    UIEdgeInsets prev = _contentInsets;
    _contentInsets = contentInsets;
    BOOL atTop = (self.tableView.contentOffset.y <= -prev.top + 1.0f ||
                  fabs((double)self.tableView.contentOffset.y) < 1.0);
    self.tableView.contentInset = contentInsets;
    self.tableView.scrollIndicatorInsets = contentInsets;
    if (atTop) {
        self.tableView.contentOffset = CGPointMake(0.0f, -contentInsets.top);
    }
}

- (void)setBaseFontSize:(CGFloat)baseFontSize {
    _baseFontSize = MAX(11.0f, MIN(28.0f, baseFontSize));
    [self invalidateCachesAndReload];
}

- (void)invalidateCachesAndReload {
    [self.attrCache removeAllObjects];
    [self.tableCache removeAllObjects];
    [self.heightCache removeAllObjects];
    [self.tableView reloadData];
}

- (void)applyMarkdownText:(nullable NSString *)markdownText preserveExpanded:(BOOL)preserveExpanded {
    _markdownText = [markdownText copy];
    if (!preserveExpanded) {
        [self.expandedThinkingIndices removeAllIndexes];
    }
    if (_hasDoc) {
        k93_md_document_free(&_doc);
        _hasDoc = NO;
    }
    if (_markdownText.length > 0) {
        NSData *utf8 = [_markdownText dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES];
        K93MDParseOptions opts = k93_md_default_options();
        if (utf8 && k93_md_parse((const char *)utf8.bytes, (size_t)utf8.length, &opts, &_doc) == 0) {
            _hasDoc = YES;
        }
    }
    [self invalidateCachesAndReload];
}

- (void)setMarkdownText:(nullable NSString *)markdownText {
    [self applyMarkdownText:markdownText preserveExpanded:NO];
}

- (void)appendMarkdownChunk:(NSString *)chunk {
    if (chunk.length == 0) return;
    NSString *combined = self.markdownText ? [self.markdownText stringByAppendingString:chunk] : chunk;
    [self applyMarkdownText:combined preserveExpanded:YES];
}

- (void)applyTheme:(K93Theme *)theme {
    self.theme = theme ?: [K93Theme currentTheme];
    self.backgroundColor = self.theme.canvasColor;
    self.tableView.backgroundColor = self.theme.canvasColor;
    self.tableView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;
    [self invalidateCachesAndReload];
}

- (void)scrollToBottomAnimated:(BOOL)animated {
    if (!_hasDoc || _doc.block_count == 0) return;
    NSIndexPath *last = [NSIndexPath indexPathForRow:(NSInteger)(_doc.block_count - 1) inSection:0];
    [self.tableView scrollToRowAtIndexPath:last atScrollPosition:UITableViewScrollPositionBottom animated:animated];
}

- (void)setThinkingBlockExpanded:(BOOL)expanded atBlockIndex:(NSUInteger)blockIndex {
    if (expanded) {
        [self.expandedThinkingIndices addIndex:blockIndex];
    } else {
        [self.expandedThinkingIndices removeIndex:blockIndex];
    }
    [self.heightCache removeObjectForKey:@(blockIndex)];
    if (_hasDoc && blockIndex < (NSUInteger)_doc.block_count) {
        NSIndexPath *ip = [NSIndexPath indexPathForRow:(NSInteger)blockIndex inSection:0];
        [self.tableView reloadRowsAtIndexPaths:@[ip] withRowAnimation:UITableViewRowAnimationFade];
    }
}

- (BOOL)isThinkingBlockExpandedAtBlockIndex:(NSUInteger)blockIndex {
    return [self.expandedThinkingIndices containsIndex:blockIndex];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    CGFloat w = floorf((float)CGRectGetWidth(self.bounds));
    if (w > 40.0f && fabs((double)(w - self.lastMeasuredWidth)) > 1.0) {
        self.lastMeasuredWidth = w;
        [self.heightCache removeAllObjects];
        [self.tableCache removeAllObjects];
        [self.tableView reloadData];
    }
}

#pragma mark - Attributed String & Table Builders

- (NSString *)stringFromSlice:(const char *)ptr length:(size_t)len {
    if (!ptr || len == 0) return @"";
    NSString *s = [[NSString alloc] initWithBytes:ptr length:len encoding:NSUTF8StringEncoding];
    if (!s) {
        s = [[NSString alloc] initWithBytes:ptr length:len encoding:NSISOLatin1StringEncoding];
    }
    return s ?: @"";
}

- (NSAttributedString *)attributedStringForBlockIndex:(NSUInteger)idx {
    NSNumber *key = @(idx);
    NSAttributedString *cached = self.attrCache[key];
    if (cached) return cached;
    if (!_hasDoc || idx >= (NSUInteger)_doc.block_count) return [[NSAttributedString alloc] init];

    const K93MDBlock *blk = &_doc.blocks[idx];
    NSMutableAttributedString *out = [[NSMutableAttributedString alloc] init];

    CGFloat fontSize = self.baseFontSize;
    BOOL baseBold = NO;
    UIColor *baseColor = self.theme.inkColor;

    if (blk->type == K93_MD_BLOCK_HEADING) {
        baseBold = YES;
        baseColor = self.theme.primaryOnGlassColor;
        static const CGFloat hScales[6] = { 1.55f, 1.32f, 1.18f, 1.08f, 1.02f, 0.96f };
        uint8_t lvl = (blk->heading_level >= 1 && blk->heading_level <= 6) ? blk->heading_level : 1;
        fontSize = floorf((float)(self.baseFontSize * hScales[lvl - 1]));
    } else if (blk->type == K93_MD_BLOCK_QUOTE) {
        baseColor = self.theme.mutedColor;
    }

    /* List item prefix (ASCII only, zero AI-slop bullet Unicode) */
    if (blk->type == K93_MD_BLOCK_LIST_ITEM) {
        NSString *prefix = nil;
        if (blk->is_task) {
            prefix = blk->task_checked ? @"[x] " : @"[ ] ";
        } else if (blk->list_ordered) {
            prefix = [NSString stringWithFormat:@"%u. ", (unsigned)blk->list_index];
        } else {
            prefix = @"- ";
        }
        CTFontRef pFont = k93_createCTFont(@"Menlo-Bold", MAX(12.0f, fontSize - 1.0f));
        NSDictionary *pAttrs = @{
            (id)kCTFontAttributeName: (__bridge id)pFont,
            (id)kCTForegroundColorAttributeName: (id)self.theme.accentColor.CGColor
        };
        [out appendAttributedString:[[NSAttributedString alloc] initWithString:prefix attributes:pAttrs]];
        CFRelease(pFont);
    }

    for (uint32_t i = 0; i < blk->span_count; i++) {
        size_t sidx = (size_t)blk->first_span + (size_t)i;
        if (sidx >= _doc.span_count) break;
        const K93MDSpan *sp = &_doc.spans[sidx];
        size_t tlen = 0;
        const char *tptr = k93_md_span_text(&_doc, sp, &tlen);
        NSString *chunk = [self stringFromSlice:tptr length:tlen];
        if (chunk.length == 0) continue;

        BOOL isBold = baseBold || ((sp->style_flags & K93_MD_SPAN_BOLD) != 0);
        BOOL isItalic = ((sp->style_flags & K93_MD_SPAN_ITALIC) != 0);
        BOOL isCode = ((sp->style_flags & K93_MD_SPAN_CODE) != 0);
        BOOL isStrike = ((sp->style_flags & K93_MD_SPAN_STRIKETHROUGH) != 0);
        BOOL isLink = ((sp->style_flags & K93_MD_SPAN_LINK) != 0);

        NSString *fontName = @"HelveticaNeue";
        CGFloat sz = fontSize;
        if (isCode) {
            fontName = isBold ? @"Menlo-Bold" : @"Menlo-Regular";
            sz = MAX(12.0f, fontSize - 1.5f);
        } else if (isBold && isItalic) {
            fontName = @"HelveticaNeue-BoldItalic";
        } else if (isBold) {
            fontName = @"HelveticaNeue-Bold";
        } else if (isItalic) {
            fontName = @"HelveticaNeue-Italic";
        }

        UIColor *fg = baseColor;
        if (isLink) fg = self.theme.accentColor;
        else if (isCode) fg = self.theme.codeTextColor;

        CTFontRef ctFont = k93_createCTFont(fontName, sz);
        NSMutableDictionary *attrs = [NSMutableDictionary dictionaryWithObjectsAndKeys:
            (__bridge id)ctFont, (id)kCTFontAttributeName,
            (id)fg.CGColor, (id)kCTForegroundColorAttributeName,
            nil];
        if (isLink) {
            attrs[(id)kCTUnderlineStyleAttributeName] = @(kCTUnderlineStyleSingle);
            size_t hlen = 0;
            const char *hptr = k93_md_span_href(&_doc, sp, &hlen);
            NSString *hrefStr = [self stringFromSlice:hptr length:hlen];
            if (hrefStr.length > 0) {
                attrs[kK93MDLinkURLAttributeName] = hrefStr;
            }
        }
        if (isStrike) {
            attrs[NSStrikethroughStyleAttributeName] = @(NSUnderlineStyleSingle);
        }
        [out appendAttributedString:[[NSAttributedString alloc] initWithString:chunk attributes:attrs]];
        CFRelease(ctFont);
    }

    if (out.length > 0) {
        CGFloat lineSpace = (blk->type == K93_MD_BLOCK_HEADING) ? 3.0f : 4.5f;
        CTParagraphStyleSetting settings[1] = {
            { kCTParagraphStyleSpecifierLineSpacingAdjustment, sizeof(CGFloat), &lineSpace }
        };
        CTParagraphStyleRef ps = CTParagraphStyleCreate(settings, 1);
        if (ps) {
            [out addAttribute:(id)kCTParagraphStyleAttributeName
                        value:(__bridge id)ps
                        range:NSMakeRange(0, out.length)];
            CFRelease(ps);
        }
    }

    self.attrCache[key] = out;
    return out;
}

- (K93MDTableModel *)tableModelForBlockIndex:(NSUInteger)idx availableWidth:(CGFloat)availW {
    NSNumber *key = @(idx);
    K93MDTableModel *cached = self.tableCache[key];
    if (cached) return cached;

    K93MDTableModel *m = [[K93MDTableModel alloc] init];
    if (!_hasDoc || idx >= (NSUInteger)_doc.block_count) return m;
    const K93MDBlock *blk = &_doc.blocks[idx];

    NSUInteger rCount = blk->table_rows;
    NSUInteger cCount = blk->table_cols;
    if (rCount == 0 || cCount == 0) return m;

    NSMutableArray<NSMutableArray<NSMutableString *> *> *grid = [NSMutableArray arrayWithCapacity:rCount];
    NSMutableArray<NSNumber *> *aligns = [NSMutableArray arrayWithCapacity:cCount];
    for (NSUInteger c = 0; c < cCount; c++) [aligns addObject:@(K93_MD_ALIGN_LEFT)];
    for (NSUInteger r = 0; r < rCount; r++) {
        NSMutableArray<NSMutableString *> *rowArr = [NSMutableArray arrayWithCapacity:cCount];
        for (NSUInteger c = 0; c < cCount; c++) [rowArr addObject:[NSMutableString string]];
        [grid addObject:rowArr];
    }

    for (uint32_t i = 0; i < blk->span_count; i++) {
        size_t sidx = (size_t)blk->first_span + (size_t)i;
        if (sidx >= _doc.span_count) break;
        const K93MDSpan *sp = &_doc.spans[sidx];
        if (sp->row_index < rCount && sp->col_index < cCount) {
            size_t tlen = 0;
            const char *tptr = k93_md_span_text(&_doc, sp, &tlen);
            NSString *txt = [self stringFromSlice:tptr length:tlen];
            if (txt.length > 0) {
                [grid[sp->row_index][sp->col_index] appendString:txt];
            }
            if (sp->align != K93_MD_ALIGN_DEFAULT) {
                aligns[sp->col_index] = @(sp->align);
            }
        }
    }

    UIFont *measureFont = [UIFont fontWithName:@"HelveticaNeue-Bold" size:13.0f] ?: [UIFont boldSystemFontOfSize:13.0f];
    NSMutableArray<NSNumber *> *colWs = [NSMutableArray arrayWithCapacity:cCount];
    CGFloat totalW = 0.0f;
    for (NSUInteger c = 0; c < cCount; c++) {
        CGFloat maxW = 84.0f;
        for (NSUInteger r = 0; r < rCount; r++) {
            NSString *cellTxt = grid[r][c];
            CGSize sz = [cellTxt sizeWithAttributes:@{ NSFontAttributeName: measureFont }];
            maxW = MAX(maxW, MIN(260.0f, ceilf((float)sz.width) + 24.0f));
        }
        [colWs addObject:@(maxW)];
        totalW += maxW;
    }

    /* Stretch evenly to fill availableWidth if natural table is narrower (put integer remainder on last col) */
    CGFloat targetW = MAX(100.0f, floorf((float)(availW - 32.0f)));
    if (totalW < targetW && totalW > 0.0f) {
        CGFloat extraPerCol = floorf((float)((targetW - totalW) / (CGFloat)cCount));
        totalW = 0.0f;
        for (NSUInteger c = 0; c < cCount; c++) {
            CGFloat nw = (CGFloat)[colWs[c] doubleValue] + extraPerCol;
            colWs[c] = @(nw);
            totalW += nw;
        }
        CGFloat rem = targetW - totalW;
        if (rem > 0.0f && cCount > 0) {
            colWs[cCount - 1] = @((CGFloat)[colWs[cCount - 1] doubleValue] + rem);
            totalW += rem;
        }
    }

    m.rowCount = rCount;
    m.colCount = cCount;
    m.rows = grid;
    m.colWidths = colWs;
    m.colAligns = aligns;
    m.totalWidth = totalW;
    m.totalHeight = (CGFloat)rCount * 34.0f + 1.0f;
    self.tableCache[key] = m;
    return m;
}

- (CGFloat)leftInsetForBlock:(const K93MDBlock *)blk {
    CGFloat inset = 16.0f;
    if (blk->type == K93_MD_BLOCK_QUOTE || blk->quote_depth > 0) {
        inset += 18.0f * (CGFloat)MAX(1u, blk->quote_depth);
    }
    if (blk->type == K93_MD_BLOCK_LIST_ITEM) {
        inset += 18.0f * (CGFloat)blk->list_depth;
    }
    return inset;
}

#pragma mark - UITableViewDataSource / Delegate

- (NSInteger)tableView:(UITableView *)tableView numberOfRowsInSection:(NSInteger)section {
    (void)tableView;
    (void)section;
    return _hasDoc ? (NSInteger)_doc.block_count : 0;
}

- (CGFloat)tableView:(UITableView *)tableView heightForRowAtIndexPath:(NSIndexPath *)indexPath {
    NSUInteger idx = (NSUInteger)indexPath.row;
    if (!_hasDoc || idx >= (NSUInteger)_doc.block_count) return 24.0f;

    NSNumber *key = @(idx);
    NSNumber *cached = self.heightCache[key];
    if (cached) return (CGFloat)[cached doubleValue];

    CGFloat w = floorf((float)CGRectGetWidth(tableView.bounds));
    if (w < 80.0f) w = 768.0f;
    const K93MDBlock *blk = &_doc.blocks[idx];
    CGFloat h = 32.0f;

    switch (blk->type) {
        case K93_MD_BLOCK_THEMATIC_BREAK:
            h = 22.0f;
            break;

        case K93_MD_BLOCK_CODE: {
            size_t clen = 0;
            const char *cptr = k93_md_block_text(&_doc, blk, &clen);
            NSString *code = [self stringFromSlice:cptr length:clen];
            UIFont *font = [UIFont fontWithName:@"Menlo-Regular" size:13.0f] ?: [UIFont systemFontOfSize:13.0f];
            CGSize sz = [code sizeWithAttributes:@{ NSFontAttributeName: font }];
            /* Count newlines for exact multiline height */
            NSUInteger lines = 1;
            for (NSUInteger i = 0; i < code.length; i++) {
                if ([code characterAtIndex:i] == '\n') lines++;
            }
            CGFloat lineH = ceilf((float)font.lineHeight);
            CGFloat bodyH = MAX(ceilf((float)sz.height), (CGFloat)lines * lineH) + 20.0f;
            h = 12.0f + 34.0f + MIN(bodyH, 420.0f);
            break;
        }

        case K93_MD_BLOCK_THINKING: {
            BOOL exp = [self.expandedThinkingIndices containsIndex:idx];
            if (!exp) {
                h = 52.0f;
            } else {
                size_t tlen = 0;
                const char *tptr = k93_md_block_text(&_doc, blk, &tlen);
                NSString *body = [self stringFromSlice:tptr length:tlen];
                UIFont *font = [UIFont fontWithName:@"Menlo-Regular" size:12.5f] ?: [UIFont systemFontOfSize:12.5f];
                CGFloat innerW = MAX(80.0f, w - 60.0f);
                CGRect r = [body boundingRectWithSize:CGSizeMake(innerW, 20000.0f)
                                              options:(NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingUsesFontLeading)
                                           attributes:@{ NSFontAttributeName: font }
                                              context:nil];
                h = 12.0f + 40.0f + ceilf((float)r.size.height) + 22.0f;
            }
            break;
        }

        case K93_MD_BLOCK_TABLE: {
            K93MDTableModel *tm = [self tableModelForBlockIndex:idx availableWidth:w];
            h = tm.totalHeight + 14.0f;
            break;
        }

        default: {
            NSAttributedString *attr = [self attributedStringForBlockIndex:idx];
            CGFloat leftInset = [self leftInsetForBlock:blk];
            CGFloat availW = MAX(60.0f, w - leftInset - 16.0f);
            CGSize sz = k93_measureAttributedString(attr, availW);
            CGFloat topPad = (blk->type == K93_MD_BLOCK_HEADING) ? 14.0f : 5.0f;
            CGFloat bottomPad = (blk->type == K93_MD_BLOCK_HEADING && blk->heading_level <= 2) ? 14.0f : 8.0f;
            h = ceilf((float)sz.height) + topPad + bottomPad;
            break;
        }
    }

    self.heightCache[key] = @(h);
    return h;
}

- (UITableViewCell *)tableView:(UITableView *)tableView cellForRowAtIndexPath:(NSIndexPath *)indexPath {
    NSUInteger idx = (NSUInteger)indexPath.row;
    const K93MDBlock *blk = &_doc.blocks[idx];
    __weak typeof(self) weakSelf = self;

    if (blk->type == K93_MD_BLOCK_THEMATIC_BREAK) {
        K93MDHRCell *cell = (K93MDHRCell *)[tableView dequeueReusableCellWithIdentifier:@"K93MDHRCell"];
        if (!cell) cell = [[K93MDHRCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"K93MDHRCell"];
        cell.lineView.backgroundColor = self.theme.hairlineColor;
        return cell;
    }

    if (blk->type == K93_MD_BLOCK_CODE) {
        K93MDCodeCell *cell = (K93MDCodeCell *)[tableView dequeueReusableCellWithIdentifier:@"K93MDCodeCell"];
        if (!cell) cell = [[K93MDCodeCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"K93MDCodeCell"];
        size_t llen = 0, clen = 0;
        const char *lptr = k93_md_block_lang(&_doc, blk, &llen);
        const char *cptr = k93_md_block_text(&_doc, blk, &clen);
        NSString *lang = [self stringFromSlice:lptr length:llen];
        NSString *code = [self stringFromSlice:cptr length:clen];

        cell.rawCode = code;
        cell.languageTag = lang;
        cell.boxView.backgroundColor = self.theme.codeBackgroundColor;
        cell.boxView.layer.borderColor = self.theme.hairlineColor.CGColor;
        cell.headerBar.backgroundColor = self.theme.elevatedColor;
        cell.headerDivider.backgroundColor = self.theme.hairlineColor;
        cell.langLabel.text = (lang.length > 0) ? [lang uppercaseString] : @"CODE";
        cell.langLabel.textColor = self.theme.mutedColor;
        cell.codeLabel.text = code;
        cell.codeLabel.textColor = self.theme.codeTextColor;
        cell.codeScrollView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;
        [cell.codeCopyButton setTitleColor:self.theme.accentColor forState:UIControlStateNormal];
        UIImage *copyIcon = [K93GlassAssetFactory vectorIconNamed:@"copy" size:13.0f color:self.theme.accentColor];
        [cell.codeCopyButton setImage:copyIcon forState:UIControlStateNormal];
        cell.onCopyTapped = ^(NSString *copiedCode, NSString * _Nullable copiedLang) {
            [UIPasteboard generalPasteboard].string = copiedCode ?: @"";
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            UIView *toastHost = strongSelf.window ?: strongSelf;
            [K93ToastView showInView:toastHost
                             message:@"Code copied to clipboard"
                            iconName:@"check"
                               theme:strongSelf.theme
                            duration:1.8];
            if (strongSelf.onCodeCopied) {
                strongSelf.onCodeCopied(copiedCode ?: @"", copiedLang);
            }
        };
        [cell setNeedsLayout];
        return cell;
    }

    if (blk->type == K93_MD_BLOCK_THINKING) {
        K93MDThinkingCell *cell = (K93MDThinkingCell *)[tableView dequeueReusableCellWithIdentifier:@"K93MDThinkingCell"];
        if (!cell) cell = [[K93MDThinkingCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"K93MDThinkingCell"];

        size_t llen = 0, tlen = 0;
        const char *lptr = k93_md_block_lang(&_doc, blk, &llen);
        const char *tptr = k93_md_block_text(&_doc, blk, &tlen);
        NSString *title = [self stringFromSlice:lptr length:llen];
        NSString *body = [self stringFromSlice:tptr length:tlen];
        BOOL exp = [self.expandedThinkingIndices containsIndex:idx];

        cell.expanded = exp;
        cell.cardView.backgroundColor = self.theme.elevatedColor;
        cell.cardView.layer.borderColor = self.theme.hairlineColor.CGColor;
        cell.divider.backgroundColor = self.theme.hairlineColor;
        cell.iconView.image = [K93GlassAssetFactory vectorIconNamed:@"spark" size:14.0f color:self.theme.accentColor];
        cell.titleLabel.textColor = self.theme.primaryOnGlassColor;
        cell.titleLabel.text = [NSString stringWithFormat:@"%@ (%lu chars)",
                                (title.length > 0 ? title : @"Thinking"),
                                (unsigned long)body.length];
        cell.chevronLabel.textColor = self.theme.accentColor;
        cell.chevronLabel.text = exp ? @"[-]" : @"[+]";
        cell.bodyLabel.textColor = self.theme.mutedColor;
        cell.bodyLabel.text = body;
        cell.onToggleExpanded = ^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            BOOL currently = [strongSelf isThinkingBlockExpandedAtBlockIndex:idx];
            [strongSelf setThinkingBlockExpanded:!currently atBlockIndex:idx];
        };
        [cell setNeedsLayout];
        return cell;
    }

    if (blk->type == K93_MD_BLOCK_TABLE) {
        K93MDTableCell *cell = (K93MDTableCell *)[tableView dequeueReusableCellWithIdentifier:@"K93MDTableCell"];
        if (!cell) cell = [[K93MDTableCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"K93MDTableCell"];
        CGFloat w = floorf((float)CGRectGetWidth(tableView.bounds));
        if (w < 80.0f) w = 768.0f;
        cell.tableCanvas.model = [self tableModelForBlockIndex:idx availableWidth:w];
        cell.tableCanvas.theme = self.theme;
        cell.scrollView.indicatorStyle = self.theme.isDark ? UIScrollViewIndicatorStyleWhite : UIScrollViewIndicatorStyleBlack;
        [cell.tableCanvas setNeedsDisplay];
        [cell setNeedsLayout];
        return cell;
    }

    K93MDTextCell *cell = (K93MDTextCell *)[tableView dequeueReusableCellWithIdentifier:@"K93MDTextCell"];
    if (!cell) cell = [[K93MDTextCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"K93MDTextCell"];
    cell.leftInset = [self leftInsetForBlock:blk];
    cell.topPad = (blk->type == K93_MD_BLOCK_HEADING) ? 14.0f : 5.0f;
    cell.showQuoteBar = (blk->type == K93_MD_BLOCK_QUOTE || blk->quote_depth > 0);
    cell.quoteBarView.backgroundColor = self.theme.accentColor;
    cell.showHeadingUnderline = (blk->type == K93_MD_BLOCK_HEADING && blk->heading_level <= 2);
    cell.headingUnderlineView.backgroundColor = self.theme.hairlineColor;
    cell.canvas.attributedText = [self attributedStringForBlockIndex:idx];
    cell.canvas.onLinkTapped = ^(NSURL *url) {
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (strongSelf && strongSelf.onLinkTapped) {
            strongSelf.onLinkTapped(url);
        }
    };
    [cell setNeedsLayout];
    return cell;
}

@end
