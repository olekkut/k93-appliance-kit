#import "runtime/K93MemoryCoordinator.h"

#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>
#include <mach/mach.h>
#include <sqlite3.h>
#include <limits.h>

NSString * const K93MemoryCoordinatorDidTriggerTierNotification  = @"K93MemoryCoordinatorDidTriggerTierNotification";
NSString * const K93MemoryCoordinatorTierKey                     = @"tier";
NSString * const K93MemoryCoordinatorRSSBytesKey                 = @"rssBytes";
NSString * const K93MemoryCoordinatorDidExceedBudgetNotification = @"K93MemoryCoordinatorDidExceedBudgetNotification";

static const double   kK93MemoryEscalationWindowSec = 30.0;
static const uint64_t kK93DefaultRSSBudgetBytes     = 30ULL * 1024ULL * 1024ULL; /* 30 MB */

static uint64_t k93_read_mach_rss_bytes(void) {
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    kern_return_t kr = task_info(mach_task_self(),
                                 MACH_TASK_BASIC_INFO,
                                 (task_info_t)&info,
                                 &count);
    if (kr == KERN_SUCCESS) {
        return (uint64_t)info.resident_size;
    }
    return 0;
}

@interface K93MemoryTierHandlerEntry : NSObject
@property (nonatomic, copy) NSString *key;
@property (nonatomic, assign) K93MemoryTier minTier;
@property (nonatomic, assign) NSInteger priority;
@property (nonatomic, assign) uint64_t order;
@property (nonatomic, copy) K93MemoryTierHandlerBlock handler;
@end

@implementation K93MemoryTierHandlerEntry
@end

@interface K93MemoryCoordinator () {
    NSLock *_lock;
    BOOL _observing;
    K93MemoryTier _lastTriggeredTier;
    NSUInteger _warningCountInWindow;
    NSUInteger _totalDispatchCount;
    double _lastWarningTime;
    uint64_t _peakRSSBytes;
    uint64_t _rssBudgetBytes;
    BOOL _budgetCrossed;
    uint64_t _nextOrder;
    K93MemoryBudgetWarningBlock _budgetWarningHandler;
    NSMutableDictionary<NSString *, K93MemoryTierHandlerEntry *> *_handlers;
}
@end

@implementation K93MemoryCoordinator

+ (instancetype)sharedCoordinator {
    static K93MemoryCoordinator *shared = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        shared = [[K93MemoryCoordinator alloc] init];
    });
    return shared;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _lock = [[NSLock alloc] init];
        _observing = NO;
        _lastTriggeredTier = K93MemoryTierNone;
        _warningCountInWindow = 0;
        _totalDispatchCount = 0;
        _lastWarningTime = 0.0;
        _rssBudgetBytes = kK93DefaultRSSBudgetBytes;
        _peakRSSBytes = k93_read_mach_rss_bytes();
        _budgetCrossed = NO;
        _nextOrder = 1;
        _handlers = [NSMutableDictionary dictionary];

        /* Zero shared NSURLCache RAM & disk capacity on init to stop silent RSS growth. */
        NSURLCache *sharedCache = [NSURLCache sharedURLCache];
        sharedCache.memoryCapacity = 0;
        sharedCache.diskCapacity = 0;
        [sharedCache removeAllCachedResponses];
    }
    return self;
}

- (void)dealloc {
    [self stopObserving];
}

- (BOOL)isObserving {
    [_lock lock];
    BOOL obs = _observing;
    [_lock unlock];
    return obs;
}

- (K93MemoryTier)lastTriggeredTier {
    [_lock lock];
    K93MemoryTier tier = _lastTriggeredTier;
    [_lock unlock];
    return tier;
}

- (NSUInteger)warningCountInWindow {
    [_lock lock];
    NSUInteger count = _warningCountInWindow;
    [_lock unlock];
    return count;
}

- (NSUInteger)totalDispatchCount {
    [_lock lock];
    NSUInteger count = _totalDispatchCount;
    [_lock unlock];
    return count;
}

- (uint64_t)rssBudgetBytes {
    [_lock lock];
    uint64_t budget = _rssBudgetBytes;
    [_lock unlock];
    return budget;
}

- (void)setRssBudgetBytes:(uint64_t)rssBudgetBytes {
    [_lock lock];
    _rssBudgetBytes = rssBudgetBytes;
    _budgetCrossed = NO;
    [_lock unlock];
}

- (K93MemoryBudgetWarningBlock)budgetWarningHandler {
    [_lock lock];
    K93MemoryBudgetWarningBlock cb = _budgetWarningHandler;
    [_lock unlock];
    return cb;
}

- (void)setBudgetWarningHandler:(K93MemoryBudgetWarningBlock)budgetWarningHandler {
    [_lock lock];
    _budgetWarningHandler = [budgetWarningHandler copy];
    [_lock unlock];
}

- (uint64_t)sampleRSSAndNotifyOnForce:(BOOL)forceNotify outOverBudget:(BOOL *)outOverBudget {
    uint64_t rss = k93_read_mach_rss_bytes();
    uint64_t budget = 0;
    BOOL over = NO;
    BOOL shouldFire = NO;
    K93MemoryBudgetWarningBlock cb = nil;

    [_lock lock];
    if (rss > _peakRSSBytes) {
        _peakRSSBytes = rss;
    }
    budget = _rssBudgetBytes;
    if (budget > 0 && rss > budget) {
        over = YES;
        if (forceNotify || !_budgetCrossed) {
            _budgetCrossed = YES;
            shouldFire = YES;
            cb = _budgetWarningHandler;
        }
    } else {
        _budgetCrossed = NO;
    }
    [_lock unlock];

    if (outOverBudget) {
        *outOverBudget = over;
    }

    if (shouldFire) {
        if (cb) {
            cb(rss, budget);
        }
        [[NSNotificationCenter defaultCenter] postNotificationName:K93MemoryCoordinatorDidExceedBudgetNotification
                                                            object:self
                                                          userInfo:@{
                                                              K93MemoryCoordinatorRSSBytesKey: @(rss)
                                                          }];
    }
    return rss;
}

- (uint64_t)currentRSSBytes {
    return [self sampleRSSAndNotifyOnForce:NO outOverBudget:NULL];
}

- (uint64_t)peakRSSBytes {
    uint64_t live = k93_read_mach_rss_bytes();
    [_lock lock];
    if (live > _peakRSSBytes) {
        _peakRSSBytes = live;
    }
    uint64_t peak = _peakRSSBytes;
    [_lock unlock];
    return peak;
}

- (void)resetPeakRSS {
    uint64_t live = k93_read_mach_rss_bytes();
    [_lock lock];
    _peakRSSBytes = live;
    [_lock unlock];
}

- (BOOL)checkRSSBudget {
    BOOL over = NO;
    (void)[self sampleRSSAndNotifyOnForce:YES outOverBudget:&over];
    return over;
}

- (void)startObserving {
    [_lock lock];
    if (_observing) {
        [_lock unlock];
        return;
    }
    _observing = YES;
    [_lock unlock];

    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self
           selector:@selector(onMemoryWarningNotification:)
               name:UIApplicationDidReceiveMemoryWarningNotification
             object:nil];
    [nc addObserver:self
           selector:@selector(onDidEnterBackgroundNotification:)
               name:UIApplicationDidEnterBackgroundNotification
             object:nil];
    [nc addObserver:self
           selector:@selector(onWillEnterForegroundNotification:)
               name:UIApplicationWillEnterForegroundNotification
             object:nil];
}

- (void)stopObserving {
    [_lock lock];
    if (!_observing) {
        [_lock unlock];
        return;
    }
    _observing = NO;
    [_lock unlock];

    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)onMemoryWarningNotification:(NSNotification *)note {
    (void)note;
    [self handleDidReceiveMemoryWarning];
}

- (void)onDidEnterBackgroundNotification:(NSNotification *)note {
    (void)note;
    [self notifyDidEnterBackground];
}

- (void)onWillEnterForegroundNotification:(NSNotification *)note {
    (void)note;
    [self resetWarningEscalation];
}

- (void)notifyDidEnterBackground {
    [self handleMemoryTier:K93MemoryTier1];
}

- (void)resetWarningEscalation {
    [_lock lock];
    _warningCountInWindow = 0;
    _lastWarningTime = 0.0;
    [_lock unlock];
}

- (void)handleDidReceiveMemoryWarning {
    double now = CACurrentMediaTime();
    K93MemoryTier targetTier = K93MemoryTier2;

    [_lock lock];
    if (_lastWarningTime > 0.0 && (now - _lastWarningTime) <= kK93MemoryEscalationWindowSec) {
        _warningCountInWindow++;
    } else {
        _warningCountInWindow = 1;
    }
    _lastWarningTime = now;
    if (_warningCountInWindow >= 2) {
        targetTier = K93MemoryTier3;
    }
    [_lock unlock];

    [self handleMemoryTier:targetTier];
}

- (void)registerHandler:(K93MemoryTierHandlerBlock)handler
             forMinTier:(K93MemoryTier)minTier
                    key:(NSString *)key {
    [self registerHandler:handler
               forMinTier:minTier
                 priority:K93MemoryHandlerPriorityNormal
                      key:key];
}

- (void)registerHandler:(K93MemoryTierHandlerBlock)handler
             forMinTier:(K93MemoryTier)minTier
               priority:(NSInteger)priority
                    key:(NSString *)key {
    if (!handler || key.length == 0) {
        return;
    }

    K93MemoryTierHandlerEntry *entry = [[K93MemoryTierHandlerEntry alloc] init];
    entry.key = key;
    entry.minTier = minTier;
    entry.priority = priority;
    entry.handler = handler;

    [_lock lock];
    entry.order = _nextOrder++;
    _handlers[key] = entry;
    [_lock unlock];
}

- (void)unregisterHandlerForKey:(NSString *)key {
    if (key.length == 0) {
        return;
    }
    [_lock lock];
    [_handlers removeObjectForKey:key];
    [_lock unlock];
}

- (NSArray<NSString *> *)registeredHandlerKeys {
    [_lock lock];
    NSArray<NSString *> *keys = [_handlers.allKeys copy];
    [_lock unlock];
    return keys ? keys : @[];
}

- (void)handleMemoryTier:(K93MemoryTier)tier {
    if (tier < K93MemoryTier1 || tier > K93MemoryTier3) {
        return;
    }

    NSMutableArray<K93MemoryTierHandlerEntry *> *matching = nil;
    [_lock lock];
    _lastTriggeredTier = tier;
    _totalDispatchCount++;
    if (_handlers.count > 0) {
        matching = [NSMutableArray arrayWithCapacity:_handlers.count];
        for (K93MemoryTierHandlerEntry *entry in _handlers.allValues) {
            if (entry.minTier <= tier) {
                [matching addObject:entry];
            }
        }
    }
    [_lock unlock];

    /* Built-in Tier 1+ baseline purge: zero NSURLCache & release SQLite scratch memory. */
    NSURLCache *sharedCache = [NSURLCache sharedURLCache];
    sharedCache.memoryCapacity = 0;
    [sharedCache removeAllCachedResponses];
    (void)sqlite3_release_memory(INT_MAX);

    if (matching.count > 1) {
        [matching sortUsingComparator:^NSComparisonResult(K93MemoryTierHandlerEntry *a,
                                                          K93MemoryTierHandlerEntry *b) {
            if (a.priority > b.priority) return NSOrderedAscending;
            if (a.priority < b.priority) return NSOrderedDescending;
            if (a.order < b.order) return NSOrderedAscending;
            if (a.order > b.order) return NSOrderedDescending;
            return NSOrderedSame;
        }];
    }

    for (K93MemoryTierHandlerEntry *entry in matching) {
        if (entry.handler) {
            entry.handler(tier);
        }
    }

    uint64_t rss = [self currentRSSBytes];
    [[NSNotificationCenter defaultCenter] postNotificationName:K93MemoryCoordinatorDidTriggerTierNotification
                                                        object:self
                                                      userInfo:@{
                                                          K93MemoryCoordinatorTierKey: @(tier),
                                                          K93MemoryCoordinatorRSSBytesKey: @(rss)
                                                      }];
}

@end
