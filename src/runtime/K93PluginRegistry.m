#import "runtime/K93PluginRegistry.h"
#import "runtime/K93KVStore.h"

NSString * const K93PluginRegistryDidChangeNotification = @"K93PluginRegistryDidChangeNotification";
NSString * const K93PluginIdentifierKey                 = @"identifier";
NSString * const K93PluginEnabledKey                    = @"enabled";

@interface K93PluginDescriptor ()
@property (nonatomic, copy, readwrite) NSString *identifier;
@property (nonatomic, copy, readwrite) NSString *displayName;
@property (nonatomic, copy, readwrite) NSString *summary;
@property (nonatomic, copy, readwrite) NSString *category;
@property (nonatomic, assign, readwrite) BOOL defaultEnabled;
@end

@implementation K93PluginDescriptor

+ (instancetype)descriptorWithIdentifier:(NSString *)identifier
                             displayName:(NSString *)displayName
                                 summary:(NSString *)summary
                                category:(NSString *)category
                          defaultEnabled:(BOOL)defaultEnabled {
    K93PluginDescriptor *desc = [[K93PluginDescriptor alloc] init];
    desc.identifier = identifier ? identifier : @"";
    desc.displayName = displayName ? displayName : @"";
    desc.summary = summary ? summary : @"";
    desc.category = category ? category : @"General";
    desc.defaultEnabled = defaultEnabled;
    return desc;
}

@end

@interface K93PluginRegistry () {
    NSLock *_lock;
    K93KVStore *_store;
    NSMutableArray<NSString *> *_orderedKeys;
    NSMutableDictionary<NSString *, K93PluginDescriptor *> *_descriptors;
}
@end

@implementation K93PluginRegistry

+ (instancetype)sharedRegistry {
    static K93PluginRegistry *shared = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        shared = [[K93PluginRegistry alloc] initWithStore:nil];
    });
    return shared;
}

- (instancetype)init {
    return [self initWithStore:nil];
}

- (instancetype)initWithStore:(nullable K93KVStore *)store {
    self = [super init];
    if (self) {
        _lock = [[NSLock alloc] init];
        _store = store;
        _orderedKeys = [NSMutableArray array];
        _descriptors = [NSMutableDictionary dictionary];
    }
    return self;
}

- (NSString *)persistenceKeyForIdentifier:(NSString *)identifier {
    return [NSString stringWithFormat:@"k93kit_plugin_%@_enabled", identifier];
}

- (void)registerPlugin:(K93PluginDescriptor *)descriptor {
    if (!descriptor || descriptor.identifier.length == 0) {
        return;
    }
    [_lock lock];
    if (!_descriptors[descriptor.identifier]) {
        [_orderedKeys addObject:descriptor.identifier];
    }
    _descriptors[descriptor.identifier] = descriptor;
    [_lock unlock];
}

- (void)unregisterPluginWithIdentifier:(NSString *)identifier {
    if (identifier.length == 0) {
        return;
    }
    [_lock lock];
    [_descriptors removeObjectForKey:identifier];
    [_orderedKeys removeObject:identifier];
    [_lock unlock];
}

- (nullable K93PluginDescriptor *)pluginWithIdentifier:(NSString *)identifier {
    if (identifier.length == 0) {
        return nil;
    }
    [_lock lock];
    K93PluginDescriptor *desc = _descriptors[identifier];
    [_lock unlock];
    return desc;
}

- (NSArray<K93PluginDescriptor *> *)allPlugins {
    [_lock lock];
    NSMutableArray<K93PluginDescriptor *> *list = [NSMutableArray arrayWithCapacity:_orderedKeys.count];
    for (NSString *key in _orderedKeys) {
        K93PluginDescriptor *d = _descriptors[key];
        if (d) {
            [list addObject:d];
        }
    }
    [_lock unlock];
    return [list copy];
}

- (NSArray<K93PluginDescriptor *> *)pluginsInCategory:(NSString *)category {
    if (category.length == 0) {
        return @[];
    }
    NSArray<K93PluginDescriptor *> *all = [self allPlugins];
    NSMutableArray<K93PluginDescriptor *> *filtered = [NSMutableArray array];
    for (K93PluginDescriptor *d in all) {
        if ([d.category isEqualToString:category]) {
            [filtered addObject:d];
        }
    }
    return [filtered copy];
}

- (BOOL)isPluginEnabled:(NSString *)identifier {
    if (identifier.length == 0) {
        return NO;
    }
    K93PluginDescriptor *desc = nil;
    K93KVStore *store = nil;
    [_lock lock];
    desc = _descriptors[identifier];
    store = _store;
    [_lock unlock];

    BOOL fallback = desc ? desc.defaultEnabled : NO;
    NSString *pkey = [self persistenceKeyForIdentifier:identifier];

    if (store) {
        return [store boolForKey:pkey defaultValue:fallback];
    }
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    id existing = [defaults objectForKey:pkey];
    if ([existing isKindOfClass:[NSNumber class]]) {
        return [(NSNumber *)existing boolValue];
    }
    return fallback;
}

- (void)setPluginEnabled:(BOOL)enabled forIdentifier:(NSString *)identifier {
    if (identifier.length == 0) {
        return;
    }
    K93KVStore *store = nil;
    [_lock lock];
    store = _store;
    [_lock unlock];

    NSString *pkey = [self persistenceKeyForIdentifier:identifier];
    if (store) {
        [store setBool:enabled forKey:pkey];
    } else {
        NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
        [defaults setBool:enabled forKey:pkey];
        [defaults synchronize];
    }

    [[NSNotificationCenter defaultCenter] postNotificationName:K93PluginRegistryDidChangeNotification
                                                        object:self
                                                      userInfo:@{
                                                          K93PluginIdentifierKey: identifier,
                                                          K93PluginEnabledKey: @(enabled)
                                                      }];
}

- (void)resetAllToDefaults {
    NSArray<K93PluginDescriptor *> *all = [self allPlugins];
    K93KVStore *store = nil;
    [_lock lock];
    store = _store;
    [_lock unlock];

    if (store) {
        BOOL prevAuto = store.autoFlush;
        store.autoFlush = NO;
        for (K93PluginDescriptor *d in all) {
            [store removeObjectForKey:[self persistenceKeyForIdentifier:d.identifier]];
        }
        store.autoFlush = prevAuto;
        [store synchronize];
    } else {
        NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
        for (K93PluginDescriptor *d in all) {
            [defaults removeObjectForKey:[self persistenceKeyForIdentifier:d.identifier]];
        }
        [defaults synchronize];
    }

    for (K93PluginDescriptor *d in all) {
        [[NSNotificationCenter defaultCenter] postNotificationName:K93PluginRegistryDidChangeNotification
                                                            object:self
                                                          userInfo:@{
                                                              K93PluginIdentifierKey: d.identifier,
                                                              K93PluginEnabledKey: @(d.defaultEnabled)
                                                          }];
    }
}

@end
