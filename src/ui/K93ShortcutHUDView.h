#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

@interface K93ShortcutItem : NSObject

@property (nonatomic, copy, readonly) NSArray<NSString *> *keycaps;
@property (nonatomic, copy, readonly) NSString *keysDisplayString;
@property (nonatomic, copy, readonly) NSString *summary;

/* Splits combinations like @"Cmd+Shift+F" or @"Cmd+/" into individual keycaps. */
+ (instancetype)itemWithKeys:(NSString *)keys summary:(NSString *)summary;
+ (instancetype)itemWithKeycaps:(NSArray<NSString *> *)keycaps summary:(NSString *)summary;

@end

@interface K93ShortcutGroup : NSObject

@property (nonatomic, copy, readonly) NSString *title;
@property (nonatomic, copy, readonly) NSArray<K93ShortcutItem *> *items;

+ (instancetype)groupWithTitle:(NSString *)title items:(NSArray<K93ShortcutItem *> *)items;

@end

/*
 * K93ShortcutHUDView
 * Hardware keyboard shortcut cheat-sheet HUD overlay triggered by Cmd+/.
 * Styled with K93Theme specular glass assets and code keycap tokens.
 * Dismisses on Escape, Cmd+/, close button, or tap outside the HUD card.
 * Strictly iOS 8.4.1 / armv7 safe (zero UIVisualEffectView, zero discoverabilityTitle).
 */
@interface K93ShortcutHUDView : UIView

@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy, nullable) NSString *subtitle;
@property (nonatomic, copy) NSArray<K93ShortcutGroup *> *groups;
@property (nonatomic, assign) BOOL dismissesOnBackgroundTap; /* default YES */
@property (nonatomic, assign, readonly, getter=isVisible) BOOL visible;
@property (nonatomic, copy, nullable) void (^onDismiss)(void);

@property (nonatomic, strong, readonly) UIControl *scrimControl;
@property (nonatomic, strong, readonly) UIView *cardView;

- (instancetype)initWithGroups:(NSArray<K93ShortcutGroup *> *)groups
                         theme:(nullable K93Theme *)theme;
- (instancetype)initWithTitle:(nullable NSString *)title
                       groups:(NSArray<K93ShortcutGroup *> *)groups
                        theme:(nullable K93Theme *)theme;

- (void)showInView:(UIView *)parentView animated:(BOOL)animated;
- (void)hideAnimated:(BOOL)animated;
- (void)hideAnimated:(BOOL)animated completion:(nullable void (^)(void))completion;
- (void)toggleInView:(UIView *)parentView animated:(BOOL)animated;
- (void)applyTheme:(K93Theme *)theme;

/* iOS 8-safe UIKeyCommand helpers (zero iOS 9+ discoverabilityTitle) */
+ (UIKeyCommand *)toggleKeyCommandWithAction:(SEL)action;
+ (UIKeyCommand *)dismissKeyCommandWithAction:(SEL)action;
+ (NSArray<UIKeyCommand *> *)hudKeyCommandsWithToggleAction:(SEL)toggleAction
                                              dismissAction:(SEL)dismissAction;

+ (nullable K93ShortcutHUDView *)activeHUDInView:(UIView *)parentView;
+ (nullable K93ShortcutHUDView *)toggleInView:(UIView *)parentView
                                        title:(nullable NSString *)title
                                       groups:(NSArray<K93ShortcutGroup *> *)groups
                                        theme:(nullable K93Theme *)theme;

+ (NSArray<K93ShortcutGroup *> *)defaultApplianceShortcutGroups;

@end

NS_ASSUME_NONNULL_END
