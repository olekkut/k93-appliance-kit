#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/*
 * K93KVStore: Thread-safe, power-loss-safe JSON-backed key-value store.
 * Persists changes atomically via k93_atomic_write_file (tmp -> fsync -> rename).
 */
@interface K93KVStore : NSObject

@property (nonatomic, copy, readonly) NSString *filePath;

/* When YES (default), every mutation atomically flushes to disk immediately. */
@property (nonatomic, assign) BOOL autoFlush;

- (instancetype)initWithFilePath:(NSString *)filePath;

- (nullable NSString *)stringForKey:(NSString *)key;
- (void)setString:(nullable NSString *)value forKey:(NSString *)key;

- (NSInteger)integerForKey:(NSString *)key defaultValue:(NSInteger)defaultValue;
- (void)setInteger:(NSInteger)value forKey:(NSString *)key;

- (double)doubleForKey:(NSString *)key defaultValue:(double)defaultValue;
- (void)setDouble:(double)value forKey:(NSString *)key;

- (BOOL)boolForKey:(NSString *)key defaultValue:(BOOL)defaultValue;
- (void)setBool:(BOOL)value forKey:(NSString *)key;

/* Generic JSON-compatible object getter/setter (NSString, NSNumber, NSArray, NSDictionary). */
- (nullable id)objectForKey:(NSString *)key;
- (void)setObject:(nullable id)value forKey:(NSString *)key;

- (void)removeObjectForKey:(NSString *)key;
- (void)removeAllObjects;
- (NSArray<NSString *> *)allKeys;

/* Atomically flush in-memory state to filePath. Returns YES on success. */
- (BOOL)synchronize;

/* Reload state from filePath on disk. Returns YES if file loaded cleanly (or did not exist). */
- (BOOL)reload;

@end

NS_ASSUME_NONNULL_END
