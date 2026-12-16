#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

@interface K93ShellTabItem : NSObject

@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy, nullable) NSString *iconName;
@property (nonatomic, copy, nullable) NSString *badgeText;
@property (nonatomic, strong, nullable) UIViewController *viewController;
@property (nonatomic, copy, nullable) UIViewController * (^viewControllerFactory)(void);

+ (instancetype)itemWithTitle:(NSString *)title
                     iconName:(nullable NSString *)iconName
               viewController:(UIViewController *)viewController;

+ (instancetype)itemWithTitle:(NSString *)title
                     iconName:(nullable NSString *)iconName
                      factory:(UIViewController * (^)(void))factory;

- (UIViewController *)resolvedViewController;

@end

@interface K93ShellActionItem : NSObject

@property (nonatomic, copy, nullable) NSString *title;
@property (nonatomic, copy, nullable) NSString *iconName;
@property (nonatomic, copy, nullable) NSString *accessibilityLabel;
@property (nonatomic, assign) BOOL circular;
@property (nonatomic, assign) BOOL accentTinted;
@property (nonatomic, copy, nullable) void (^handler)(UIView *anchorView);

+ (instancetype)circleActionWithIconName:(NSString *)iconName
                      accessibilityLabel:(nullable NSString *)accessibilityLabel
                                 handler:(nullable void (^)(UIView *anchorView))handler;

+ (instancetype)pillActionWithTitle:(NSString *)title
                           iconName:(nullable NSString *)iconName
                            handler:(nullable void (^)(UIView *anchorView))handler;

@end

/*
 * K93ApplianceShellViewController
 * Universal floating top specular capsule tab shell for iPad 2 appliances.
 * Supports 1..6 tabs with zero text truncation on 768 px portrait and 1024 px
 * landscape, optional left status pill and right action pills, fullscreen/kiosk
 * chrome hide/show toggle, live K93ThemeDidChangeNotification updates, and
 * hardware keyboard Cmd+1..6 tab switching.
 */
@interface K93ApplianceShellViewController : UIViewController

@property (nonatomic, copy, readonly) NSArray<K93ShellTabItem *> *tabItems;
@property (nonatomic, assign, readonly) NSInteger selectedIndex;
@property (nonatomic, strong, readonly, nullable) UIViewController *selectedViewController;
@property (nonatomic, strong, readonly) K93Theme *currentTheme;

@property (nonatomic, copy, nullable) NSString *leftStatusText;
@property (nonatomic, copy, nullable) NSString *leftStatusIconName;
@property (nonatomic, assign) BOOL leftStatusAccentBarVisible;
@property (nonatomic, copy, nullable) void (^onLeftStatusTapped)(UIView *anchorView);

@property (nonatomic, copy, nullable) NSArray<K93ShellActionItem *> *rightActionItems;
@property (nonatomic, assign) BOOL chromeHidden;
@property (nonatomic, assign, readonly) CGFloat topContentInset;

@property (nonatomic, copy, nullable) void (^onSelectedIndexChanged)(NSInteger index, UIViewController *viewController);

- (instancetype)initWithItems:(NSArray<K93ShellTabItem *> *)items;
- (instancetype)initWithItems:(NSArray<K93ShellTabItem *> *)items theme:(nullable K93Theme *)theme;

- (void)selectTabAtIndex:(NSInteger)index;
- (void)setChromeHidden:(BOOL)hidden animated:(BOOL)animated;
- (void)toggleChromeHiddenAnimated:(BOOL)animated;
- (void)applyTheme:(K93Theme *)theme;
- (void)showToast:(NSString *)message iconName:(nullable NSString *)iconName;

@end

NS_ASSUME_NONNULL_END
