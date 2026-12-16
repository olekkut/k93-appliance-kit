#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

/*
 * K93RichTextView
 * Zero-WebView CoreText + K93MarkdownRenderer native document view backed by
 * a recycled UITableView (60 FPS on iPad 2). Renders CommonMark + GFM headings,
 * styled inline spans, blockquotes, lists/task lists, tables, collapsible
 * thinking trace cards, and horizontally scrollable monospace fenced code
 * blocks with a 1-tap Copy button and specular glass toast confirmation.
 */
@interface K93RichTextView : UIView

@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, copy, nullable) NSString *markdownText;
@property (nonatomic, assign) CGFloat baseFontSize; /* default 15.0 */
@property (nonatomic, assign) UIEdgeInsets contentInsets;
@property (nonatomic, strong, readonly) UITableView *tableView;
@property (nonatomic, assign, readonly) NSUInteger blockCount;

@property (nonatomic, copy, nullable) void (^onLinkTapped)(NSURL *url);
@property (nonatomic, copy, nullable) void (^onCodeCopied)(NSString *code, NSString * _Nullable language);

- (instancetype)initWithFrame:(CGRect)frame theme:(nullable K93Theme *)theme;

- (void)setMarkdownText:(nullable NSString *)markdownText;
- (void)appendMarkdownChunk:(NSString *)chunk;
- (void)applyTheme:(K93Theme *)theme;
- (void)scrollToBottomAnimated:(BOOL)animated;
- (void)setThinkingBlockExpanded:(BOOL)expanded atBlockIndex:(NSUInteger)blockIndex;
- (BOOL)isThinkingBlockExpandedAtBlockIndex:(NSUInteger)blockIndex;

@end

NS_ASSUME_NONNULL_END
