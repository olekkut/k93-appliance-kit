#import "runtime/K93KVStore.h"
#include "core/K93SQLite.h"
#include <math.h>

static id k93_kv_sanitize_json_value(id obj, int depth) {
    if (depth > 32 || obj == nil || obj == [NSNull null]) {
        return nil;
    }
    if ([obj isKindOfClass:[NSString class]]) {
        return [(NSString *)obj copy];
    }
    if ([obj isKindOfClass:[NSNumber class]]) {
        double d = [(NSNumber *)obj doubleValue];
        if (isnan(d) || isinf(d)) {
            return nil;
        }
        return obj;
    }
    if ([obj isKindOfClass:[NSArray class]]) {
        NSArray *arr = (NSArray *)obj;
        NSMutableArray *copy = [NSMutableArray arrayWithCapacity:arr.count];
        for (id item in arr) {
            if (item == [NSNull null]) {
                [copy addObject:[NSNull null]];
            } else {
                id clean = k93_kv_sanitize_json_value(item, depth + 1);
                if (!clean) {
                    return nil;
                }
                [copy addObject:clean];
            }
        }
        return [copy copy];
    }
    if ([obj isKindOfClass:[NSDictionary class]]) {
        NSDictionary *dict = (NSDictionary *)obj;
        NSMutableDictionary *copy = [NSMutableDictionary dictionaryWithCapacity:dict.count];
        for (id k in dict) {
            if (![k isKindOfClass:[NSString class]]) {
                return nil;
            }
            id v = dict[k];
            if (v == [NSNull null]) {
                copy[(NSString *)k] = [NSNull null];
            } else {
                id clean = k93_kv_sanitize_json_value(v, depth + 1);
                if (!clean) {
                    return nil;
                }
                copy[(NSString *)k] = clean;
            }
        }
        return [copy copy];
    }
    return nil;
}

@interface K93KVStore () {
    NSLock *_lock;
    NSLock *_ioLock;
    NSString *_filePath;
    BOOL _autoFlush;
    NSMutableDictionary<NSString *, id> *_storage;
}
@end

@implementation K93KVStore

- (instancetype)initWithFilePath:(NSString *)filePath {
    self = [super init];
    if (self) {
        _lock = [[NSLock alloc] init];
        _ioLock = [[NSLock alloc] init];
        _filePath = [filePath copy];
        _autoFlush = YES;
        _storage = [NSMutableDictionary dictionary];
        [self reload];
    }
    return self;
}

- (NSString *)filePath {
    return _filePath;
}

- (BOOL)autoFlush {
    [_lock lock];
    BOOL v = _autoFlush;
    [_lock unlock];
    return v;
}

- (void)setAutoFlush:(BOOL)autoFlush {
    [_lock lock];
    _autoFlush = autoFlush;
    [_lock unlock];
}

- (nullable NSString *)stringForKey:(NSString *)key {
    id val = [self objectForKey:key];
    return [val isKindOfClass:[NSString class]] ? (NSString *)val : nil;
}

- (void)setString:(nullable NSString *)value forKey:(NSString *)key {
    [self setObject:value forKey:key];
}

- (NSInteger)integerForKey:(NSString *)key defaultValue:(NSInteger)defaultValue {
    id val = [self objectForKey:key];
    if ([val isKindOfClass:[NSNumber class]]) {
        return [(NSNumber *)val integerValue];
    }
    return defaultValue;
}

- (void)setInteger:(NSInteger)value forKey:(NSString *)key {
    [self setObject:@(value) forKey:key];
}

- (double)doubleForKey:(NSString *)key defaultValue:(double)defaultValue {
    id val = [self objectForKey:key];
    if ([val isKindOfClass:[NSNumber class]]) {
        return [(NSNumber *)val doubleValue];
    }
    return defaultValue;
}

- (void)setDouble:(double)value forKey:(NSString *)key {
    if (isnan(value) || isinf(value)) {
        return;
    }
    [self setObject:@(value) forKey:key];
}

- (BOOL)boolForKey:(NSString *)key defaultValue:(BOOL)defaultValue {
    id val = [self objectForKey:key];
    if ([val isKindOfClass:[NSNumber class]]) {
        return [(NSNumber *)val boolValue];
    }
    return defaultValue;
}

- (void)setBool:(BOOL)value forKey:(NSString *)key {
    [self setObject:@(value) forKey:key];
}

- (nullable id)objectForKey:(NSString *)key {
    if (key.length == 0) {
        return nil;
    }
    [_lock lock];
    id val = _storage[key];
    [_lock unlock];
    return val;
}

- (void)setObject:(nullable id)value forKey:(NSString *)key {
    if (key.length == 0) {
        return;
    }
    id sanitized = nil;
    if (value != nil && value != [NSNull null]) {
        sanitized = k93_kv_sanitize_json_value(value, 0);
        if (!sanitized) {
            return;
        }
    }
    BOOL shouldFlush = NO;
    [_lock lock];
    if (sanitized == nil) {
        [_storage removeObjectForKey:key];
    } else {
        _storage[key] = sanitized;
    }
    shouldFlush = _autoFlush;
    [_lock unlock];

    if (shouldFlush) {
        [self synchronize];
    }
}

- (void)removeObjectForKey:(NSString *)key {
    [self setObject:nil forKey:key];
}

- (void)removeAllObjects {
    BOOL shouldFlush = NO;
    [_lock lock];
    [_storage removeAllObjects];
    shouldFlush = _autoFlush;
    [_lock unlock];

    if (shouldFlush) {
        [self synchronize];
    }
}

- (NSArray<NSString *> *)allKeys {
    [_lock lock];
    NSArray<NSString *> *keys = [_storage.allKeys copy];
    [_lock unlock];
    return keys ? keys : @[];
}

- (BOOL)synchronize {
    if (_filePath.length == 0) {
        return NO;
    }

    [_ioLock lock];

    NSDictionary<NSString *, id> *snapshot = nil;
    [_lock lock];
    snapshot = [_storage copy];
    [_lock unlock];

    if (!snapshot || ![NSJSONSerialization isValidJSONObject:snapshot]) {
        [_ioLock unlock];
        return NO;
    }

    NSError *err = nil;
    NSData *jsonData = nil;
    @try {
        jsonData = [NSJSONSerialization dataWithJSONObject:snapshot
                                                   options:NSJSONWritingPrettyPrinted
                                                     error:&err];
    } @catch (NSException *ex) {
        (void)ex;
        jsonData = nil;
    }
    if (!jsonData || err) {
        [_ioLock unlock];
        return NO;
    }

    NSString *parentDir = [_filePath stringByDeletingLastPathComponent];
    if (parentDir.length > 0) {
        [[NSFileManager defaultManager] createDirectoryAtPath:parentDir
                                  withIntermediateDirectories:YES
                                                   attributes:nil
                                                        error:nil];
    }

    const char *cpath = [_filePath fileSystemRepresentation];
    if (!cpath) {
        [_ioLock unlock];
        return NO;
    }
    BOOL ok = (k93_atomic_write_file(cpath, jsonData.bytes, (size_t)jsonData.length) == 0);
    [_ioLock unlock];
    return ok;
}

- (BOOL)reload {
    if (_filePath.length == 0) {
        return NO;
    }

    NSFileManager *fm = [NSFileManager defaultManager];
    if (![fm fileExistsAtPath:_filePath]) {
        [_lock lock];
        [_storage removeAllObjects];
        [_lock unlock];
        return YES;
    }

    NSData *data = [NSData dataWithContentsOfFile:_filePath];
    if (!data) {
        return NO;
    }
    if (data.length == 0) {
        [_lock lock];
        [_storage removeAllObjects];
        [_lock unlock];
        return YES;
    }

    NSError *err = nil;
    id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:&err];
    if (err || ![obj isKindOfClass:[NSDictionary class]]) {
        return NO;
    }

    [_lock lock];
    [_storage removeAllObjects];
    [_storage addEntriesFromDictionary:(NSDictionary *)obj];
    [_lock unlock];
    return YES;
}

@end
