#import <Foundation/Foundation.h>
#include <stdint.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, K93MemoryTier) {
    K93MemoryTierNone = 0,
    K93MemoryTier1    = 1, /* Background / gentle trim: NSURLCache, SQLite memory, trim image LRU */
    K93MemoryTier2    = 2, /* First memory warning: clear image/glass caches, drop scratch buffers */
    K93MemoryTier3    = 3  /* Repeated/critical warning: aggressive purge of all evictable state */
};

/*
 * Posted synchronously on every handleMemoryTier: invocation.
 * userInfo[K93MemoryCoordinatorTierKey] contains @(K93MemoryTier).
 * userInfo[K93MemoryCoordinatorRSSBytesKey] contains @(uint64_t).
 */
FOUNDATION_EXPORT NSString * const K93MemoryCoordinatorDidTriggerTierNotification;
FOUNDATION_EXPORT NSString * const K93MemoryCoordinatorTierKey;
FOUNDATION_EXPORT NSString * const K93MemoryCoordinatorRSSBytesKey;
FOUNDATION_EXPORT NSString * const K93MemoryCoordinatorDidExceedBudgetNotification;

typedef void (^K93MemoryTierHandlerBlock)(K93MemoryTier tier);
typedef void (^K93MemoryBudgetWarningBlock)(uint64_t currentRSSBytes, uint64_t budgetBytes);

static const NSInteger K93MemoryHandlerPriorityHigh   = 100;
static const NSInteger K93MemoryHandlerPriorityNormal = 0;
static const NSInteger K93MemoryHandlerPriorityLow    = -100;

@interface K93MemoryCoordinator : NSObject

@property (nonatomic, assign, readonly, getter=isObserving) BOOL observing;
@property (nonatomic, assign, readonly) K93MemoryTier lastTriggeredTier;
@property (nonatomic, assign, readonly) NSUInteger warningCountInWindow;
@property (nonatomic, assign, readonly) NSUInteger totalDispatchCount;

/* Soft RSS budget in bytes (default: 30 MB). Crossing triggers budgetWarningHandler & notification. */
@property (nonatomic, assign) uint64_t rssBudgetBytes;
@property (nonatomic, copy, nullable) K93MemoryBudgetWarningBlock budgetWarningHandler;

+ (instancetype)sharedCoordinator;

/* Installs UIApplication lifecycle and memory warning observers (idempotent). */
- (void)startObserving;
- (void)stopObserving;

/* Live Mach resident memory telemetry. */
- (uint64_t)currentRSSBytes;
- (uint64_t)peakRSSBytes;
- (void)resetPeakRSS;

/* Samples current RSS, updates peak, and triggers budget warning if RSS > rssBudgetBytes. */
- (BOOL)checkRSSBudget;

/* Lifecycle entry points. */
- (void)notifyDidEnterBackground;
- (void)handleDidReceiveMemoryWarning;
- (void)resetWarningEscalation;

/* Synchronously executes the specified memory pressure tier in priority order (highest first). */
- (void)handleMemoryTier:(K93MemoryTier)tier;

/* Extensible keyed subsystem handler registration (higher priority executes earlier). */
- (void)registerHandler:(K93MemoryTierHandlerBlock)handler
             forMinTier:(K93MemoryTier)minTier
                    key:(NSString *)key;

- (void)registerHandler:(K93MemoryTierHandlerBlock)handler
             forMinTier:(K93MemoryTier)minTier
               priority:(NSInteger)priority
                    key:(NSString *)key;

- (void)unregisterHandlerForKey:(NSString *)key;
- (NSArray<NSString *> *)registeredHandlerKeys;

@end

NS_ASSUME_NONNULL_END
