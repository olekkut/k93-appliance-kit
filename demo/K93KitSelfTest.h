#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

typedef struct K93SelfTestSummary {
    NSInteger passed;
    NSInteger failed;
    double    peakRSSMB;
    double    currentRSSMB;
} K93SelfTestSummary;

@interface K93KitSelfTest : NSObject

/* Runs 120+ live silicon assertions covering every K93ApplianceKit v2.0.0 module.
 * Prints structured PASS/FAIL lines + Peak RSS and returns 0 on 100% pass. */
+ (int)runSelfTest;
+ (K93SelfTestSummary)runSelfTestWithSummary;

/* Renders 8 exact 1024x768 live PNG previews into outDir and returns 0 on success. */
+ (int)renderPreviewsToDirectory:(NSString *)outDir window:(nullable UIWindow *)window;

@end

NS_ASSUME_NONNULL_END
