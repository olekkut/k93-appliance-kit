#import <Foundation/Foundation.h>

@class K93KVStore;

NS_ASSUME_NONNULL_BEGIN

FOUNDATION_EXPORT NSString * const K93PluginRegistryDidChangeNotification;
FOUNDATION_EXPORT NSString * const K93PluginIdentifierKey;
FOUNDATION_EXPORT NSString * const K93PluginEnabledKey;

@interface K93PluginDescriptor : NSObject

@property (nonatomic, copy, readonly) NSString *identifier;
@property (nonatomic, copy, readonly) NSString *displayName;
@property (nonatomic, copy, readonly) NSString *summary;
@property (nonatomic, copy, readonly) NSString *category;
@property (nonatomic, assign, readonly) BOOL defaultEnabled;

+ (instancetype)descriptorWithIdentifier:(NSString *)identifier
                             displayName:(NSString *)displayName
                                 summary:(NSString *)summary
                                category:(NSString *)category
                          defaultEnabled:(BOOL)defaultEnabled;

@end

/*
 * K93PluginRegistry: Generalized feature/engine module registry with persistent
 * enable/disable toggles (backed by K93KVStore or NSUserDefaults) and live notifications.
 */
@interface K93PluginRegistry : NSObject

+ (instancetype)sharedRegistry;

/* Pass a K93KVStore for atomic JSON persistence, or nil to persist in NSUserDefaults. */
- (instancetype)initWithStore:(nullable K93KVStore *)store;

- (void)registerPlugin:(K93PluginDescriptor *)descriptor;
- (void)unregisterPluginWithIdentifier:(NSString *)identifier;

- (nullable K93PluginDescriptor *)pluginWithIdentifier:(NSString *)identifier;
- (NSArray<K93PluginDescriptor *> *)allPlugins;
- (NSArray<K93PluginDescriptor *> *)pluginsInCategory:(NSString *)category;

- (BOOL)isPluginEnabled:(NSString *)identifier;
- (void)setPluginEnabled:(BOOL)enabled forIdentifier:(NSString *)identifier;
- (void)resetAllToDefaults;

@end

NS_ASSUME_NONNULL_END
