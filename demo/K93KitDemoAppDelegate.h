#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

@class K93KitDemoShell;

@interface K93KitDemoAppDelegate : UIResponder <UIApplicationDelegate>

@property (nonatomic, strong, nullable) UIWindow *window;
@property (nonatomic, strong, readonly, nullable) K93KitDemoShell *demoShell;

@end

NS_ASSUME_NONNULL_END
