#import <UIKit/UIKit.h>
#import "K93Theme.h"

NS_ASSUME_NONNULL_BEGIN

@class K93SplitViewController;

@protocol K93SplitViewControllerDelegate <NSObject>
@optional
- (void)splitViewController:(K93SplitViewController *)splitViewController
        didChangeDrawerOpen:(BOOL)open;
- (void)splitViewController:(K93SplitViewController *)splitViewController
        didChangeLayoutMode:(BOOL)isLandscapeSplit;
@end

/*
 * K93SplitViewController
 * Adaptive iOS 8.4.1 / armv7 safe master-detail container:
 *   - Landscape (width >= splitBreakpointWidth): side-by-side layout with
 *     configurable masterWidth and crisp 1px theme hairline divider.
 *   - Portrait (width < splitBreakpointWidth): slide-over left drawer with
 *     translucent dismiss scrim, edge-swipe/drag gesture, and smooth
 *     CoreAnimation transitions (zero FBO shadows, zero UIVisualEffectView).
 */
@interface K93SplitViewController : UIViewController

@property (nonatomic, strong) K93Theme *theme;
@property (nonatomic, strong, nullable) UIViewController *masterViewController;
@property (nonatomic, strong, nullable) UIViewController *detailViewController;

@property (nonatomic, assign) CGFloat masterWidth;          /* default 300.0 */
@property (nonatomic, assign) CGFloat splitBreakpointWidth; /* default 820.0 */
@property (nonatomic, assign) CGFloat topContentInset;      /* default 0.0 */

@property (nonatomic, assign) BOOL edgeSwipeEnabled;          /* default YES */
@property (nonatomic, assign) BOOL dismissesDrawerOnScrimTap; /* default YES */
@property (nonatomic, assign) BOOL masterHiddenInLandscape;   /* default NO */

@property (nonatomic, assign, readonly) BOOL isLandscapeSplit;
@property (nonatomic, assign, readonly, getter=isCollapsedToDrawer) BOOL collapsedToDrawer;
@property (nonatomic, assign, readonly, getter=isDrawerOpen) BOOL drawerOpen;

@property (nonatomic, strong, readonly) UIView *dividerView;
@property (nonatomic, strong, readonly) UIControl *scrimControl;

@property (nonatomic, weak, nullable) id<K93SplitViewControllerDelegate> delegate;
@property (nonatomic, copy, nullable) void (^onDrawerStateChanged)(BOOL open);
@property (nonatomic, copy, nullable) void (^onLayoutModeChanged)(BOOL isLandscapeSplit);

- (instancetype)initWithMasterViewController:(nullable UIViewController *)master
                        detailViewController:(nullable UIViewController *)detail
                                       theme:(nullable K93Theme *)theme;

- (void)setDetailViewController:(nullable UIViewController *)detailViewController
          dismissDrawerAnimated:(BOOL)animated;

- (void)setDrawerOpen:(BOOL)open animated:(BOOL)animated;
- (void)toggleDrawerAnimated:(BOOL)animated;

- (void)setMasterHiddenInLandscape:(BOOL)hidden animated:(BOOL)animated;
- (void)toggleMasterAnimated:(BOOL)animated;

- (void)applyTheme:(K93Theme *)theme;

@end

@interface UIViewController (K93SplitViewController)
@property (nonatomic, readonly, nullable) K93SplitViewController *k93_splitViewController;
@end

NS_ASSUME_NONNULL_END
