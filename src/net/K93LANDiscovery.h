#import <Foundation/Foundation.h>

/*
 * K93LANDiscovery.h
 * K93ApplianceKit v2.0.0 - iOS 8.4.1 / armv7 Safe Bonjour/mDNS LAN Discovery
 *
 * Wraps NSNetServiceBrowser + NSNetService IPv4 (and IPv6 fallback) resolution
 * for browsing multiple Bonjour service types simultaneously with:
 *   - Built-in service type presets (_k93beam._tcp., _rfb._tcp., _rdp._tcp.,
 *     _nvstream._tcp., _ssh._tcp., _http._tcp., _mqtt._tcp.)
 *   - Immutable value-style K93LANDiscoveredService model
 *   - Deterministic deduplication and stable sorting
 *   - Weak delegate + optional block callbacks delivered on the main thread
 *   - Clean teardown in stopBrowsing and dealloc (zero retain cycles or dangling delegates)
 */

NS_ASSUME_NONNULL_BEGIN

FOUNDATION_EXPORT NSString * const K93LANDiscoveryErrorDomain;
FOUNDATION_EXPORT NSString * const K93LANDomainLocal;

/* Built-in Bonjour/mDNS service type constants (canonical trailing-dot form). */
FOUNDATION_EXPORT NSString * const K93LANServiceTypeK93Beam;   /* "_k93beam._tcp."  */
FOUNDATION_EXPORT NSString * const K93LANServiceTypeRFB;       /* "_rfb._tcp."      */
FOUNDATION_EXPORT NSString * const K93LANServiceTypeRDP;       /* "_rdp._tcp."      */
FOUNDATION_EXPORT NSString * const K93LANServiceTypeNVStream;  /* "_nvstream._tcp." */
FOUNDATION_EXPORT NSString * const K93LANServiceTypeSSH;       /* "_ssh._tcp."      */
FOUNDATION_EXPORT NSString * const K93LANServiceTypeHTTP;      /* "_http._tcp."     */
FOUNDATION_EXPORT NSString * const K93LANServiceTypeMQTT;      /* "_mqtt._tcp."     */

/*
 * Immutable value object describing a discovered and resolved LAN service.
 */
@interface K93LANDiscoveredService : NSObject <NSCopying>

@property (nonatomic, copy, readonly) NSString *serviceKey;
@property (nonatomic, copy, readonly) NSString *name;
@property (nonatomic, copy, readonly) NSString *serviceType;
@property (nonatomic, copy, readonly) NSString *domain;
@property (nonatomic, copy, readonly, nullable) NSString *hostName;
@property (nonatomic, copy, readonly, nullable) NSString *ipv4Address;
@property (nonatomic, copy, readonly, nullable) NSString *ipv6Address;
@property (nonatomic, copy, readonly, nullable) NSString *resolvedAddress; /* ipv4Address ?: ipv6Address ?: hostName */
@property (nonatomic, assign, readonly) uint16_t port;
@property (nonatomic, copy, readonly) NSDictionary<NSString *, NSString *> *txtRecordDict;
@property (nonatomic, strong, readonly) NSDate *lastSeen;
@property (nonatomic, assign, readonly, getter=isResolved) BOOL resolved;

- (instancetype)initWithName:(NSString *)name
                 serviceType:(NSString *)serviceType
                      domain:(nullable NSString *)domain
                    hostName:(nullable NSString *)hostName
                 ipv4Address:(nullable NSString *)ipv4Address
                 ipv6Address:(nullable NSString *)ipv6Address
                        port:(uint16_t)port
               txtRecordDict:(nullable NSDictionary<NSString *, NSString *> *)txtRecordDict
                    lastSeen:(nullable NSDate *)lastSeen NS_DESIGNATED_INITIALIZER;

- (instancetype)init NS_UNAVAILABLE;

/* Case-insensitive RFC 6763 TXT record lookup helper. */
- (nullable NSString *)txtValueForKey:(NSString *)key;

/* Parses raw NSNetService TXTRecordData into a string key/value dictionary. */
+ (NSDictionary<NSString *, NSString *> *)parseTXTRecordData:(nullable NSData *)txtData;

/* Builds the canonical deduplication key for (name, serviceType, domain). */
+ (NSString *)canonicalServiceKeyForName:(NSString *)name
                             serviceType:(NSString *)serviceType
                                  domain:(nullable NSString *)domain;

@end

@class K93LANDiscovery;

@protocol K93LANDiscoveryDelegate <NSObject>
@optional
- (void)lanDiscovery:(K93LANDiscovery *)discovery didDiscoverService:(K93LANDiscoveredService *)service;
- (void)lanDiscovery:(K93LANDiscovery *)discovery didUpdateService:(K93LANDiscoveredService *)service;
- (void)lanDiscovery:(K93LANDiscovery *)discovery didRemoveService:(K93LANDiscoveredService *)service;
- (void)lanDiscovery:(K93LANDiscovery *)discovery didUpdateServices:(NSArray<K93LANDiscoveredService *> *)services;
- (void)lanDiscovery:(K93LANDiscovery *)discovery didFailWithError:(NSError *)error serviceType:(nullable NSString *)serviceType;
@end

typedef void (^K93LANDiscoveryServiceBlock)(K93LANDiscoveredService *service);
typedef void (^K93LANDiscoveryListBlock)(NSArray<K93LANDiscoveredService *> *services);
typedef void (^K93LANDiscoveryErrorBlock)(NSError *error, NSString * _Nullable serviceType);

/*
 * Multi-service Bonjour/mDNS LAN discovery engine.
 * All delegate and block callbacks are dispatched on the main thread.
 * Callers capturing self inside block callbacks must use __weak references.
 */
@interface K93LANDiscovery : NSObject

@property (nonatomic, weak, nullable) id<K93LANDiscoveryDelegate> delegate;
@property (nonatomic, copy, nullable) K93LANDiscoveryServiceBlock onServiceFound;
@property (nonatomic, copy, nullable) K93LANDiscoveryServiceBlock onServiceUpdated;
@property (nonatomic, copy, nullable) K93LANDiscoveryServiceBlock onServiceRemoved;
@property (nonatomic, copy, nullable) K93LANDiscoveryListBlock onServicesChanged;
@property (nonatomic, copy, nullable) K93LANDiscoveryErrorBlock onError;

@property (nonatomic, assign) NSTimeInterval resolveTimeout; /* Default 5.0 seconds */
@property (nonatomic, assign, readonly, getter=isBrowsing) BOOL browsing;
@property (nonatomic, copy, readonly) NSArray<NSString *> *browsedServiceTypes;
@property (nonatomic, copy, readonly) NSArray<K93LANDiscoveredService *> *discoveredServices;

/* Built-in preset lists & formatting helpers. */
+ (NSArray<NSString *> *)defaultServiceTypes;
+ (NSArray<NSString *> *)remoteDesktopServiceTypes;
+ (NSString *)normalizedServiceType:(NSString *)serviceType;
+ (NSString *)displayNameForServiceType:(NSString *)serviceType;

/* Starts browsing all defaultServiceTypes in "local.". */
- (void)startBrowsingDefaultServices;

/* Starts browsing a single service type in "local.". */
- (void)startBrowsingForServiceType:(NSString *)serviceType;

/* Starts browsing multiple service types simultaneously in "local.". */
- (void)startBrowsingForServiceTypes:(NSArray<NSString *> *)serviceTypes;

/* Starts browsing multiple service types simultaneously in a Bonjour domain (nil/"" -> "local."). */
- (void)startBrowsingForServiceTypes:(NSArray<NSString *> *)serviceTypes
                            inDomain:(nullable NSString *)domain;

/* Stops all active NSNetServiceBrowser and NSNetService resolution handles. */
- (void)stopBrowsing;

/* Stops browsing and clears all cached discovered services. */
- (void)reset;

/* Returns deterministic sorted snapshot filtered by serviceType (or all if nil). */
- (NSArray<K93LANDiscoveredService *> *)servicesForType:(nullable NSString *)serviceType;

/*
 * Deterministic model upsert/remove helpers (used internally by mDNS callbacks
 * and directly usable in offline --self-test verification).
 * upsertDiscoveredService: returns YES if inserted as a new service, NO if updated existing.
 */
- (BOOL)upsertDiscoveredService:(K93LANDiscoveredService *)service;
- (BOOL)removeDiscoveredServiceWithKey:(NSString *)serviceKey;

@end

NS_ASSUME_NONNULL_END
