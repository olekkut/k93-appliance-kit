#import "net/K93LANDiscovery.h"

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

NSString * const K93LANDiscoveryErrorDomain = @"org.olekkut.k93kit.lan_discovery";
NSString * const K93LANDomainLocal          = @"local.";

NSString * const K93LANServiceTypeK93Beam   = @"_k93beam._tcp.";
NSString * const K93LANServiceTypeRFB       = @"_rfb._tcp.";
NSString * const K93LANServiceTypeRDP       = @"_rdp._tcp.";
NSString * const K93LANServiceTypeNVStream  = @"_nvstream._tcp.";
NSString * const K93LANServiceTypeSSH       = @"_ssh._tcp.";
NSString * const K93LANServiceTypeHTTP      = @"_http._tcp.";
NSString * const K93LANServiceTypeMQTT      = @"_mqtt._tcp.";

static const NSTimeInterval kK93DefaultResolveTimeout = 5.0;

#pragma mark - Normalization & Socket Address Helpers

static NSString *k93_trim_string(NSString * _Nullable s) {
    if (!s) return @"";
    return [s stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
}

static NSString *k93_normalize_service_type(NSString * _Nullable rawType) {
    NSString *trimmed = [k93_trim_string(rawType) lowercaseString];
    if (trimmed.length == 0) {
        return @"";
    }
    if (![trimmed hasSuffix:@"."]) {
        return [trimmed stringByAppendingString:@"."];
    }
    return trimmed;
}

static NSString *k93_normalize_domain(NSString * _Nullable rawDomain) {
    NSString *trimmed = k93_trim_string(rawDomain);
    if (trimmed.length == 0) {
        return K93LANDomainLocal;
    }
    if (![trimmed hasSuffix:@"."]) {
        return [trimmed stringByAppendingString:@"."];
    }
    return trimmed;
}

static NSString * _Nullable k93_normalize_hostname(NSString * _Nullable rawHost) {
    NSString *trimmed = k93_trim_string(rawHost);
    if (trimmed.length == 0) {
        return nil;
    }
    while (trimmed.length > 0 && [trimmed hasSuffix:@"."]) {
        trimmed = [trimmed substringToIndex:(trimmed.length - 1)];
    }
    return (trimmed.length > 0) ? trimmed : nil;
}

static int k93_ipv4_priority(uint32_t hostOrderAddr) {
    if (hostOrderAddr == 0u || hostOrderAddr == 0xFFFFFFFFu) {
        return 0; /* 0.0.0.0 unspecified or 255.255.255.255 broadcast */
    }
    uint8_t first = (uint8_t)((hostOrderAddr >> 24) & 0xFFu);
    uint8_t second = (uint8_t)((hostOrderAddr >> 16) & 0xFFu);
    if ((first & 0xF0u) == 0xE0u) {
        return 0; /* 224.0.0.0/4 multicast */
    }
    if (first == 127u) {
        return 1; /* loopback */
    }
    if (first == 169u && second == 254u) {
        return 2; /* IPv4 link-local */
    }
    return 3; /* LAN / routable IPv4 */
}

static int k93_ipv6_priority(const struct in6_addr *addr6) {
    if (!addr6 || IN6_IS_ADDR_UNSPECIFIED(addr6) || IN6_IS_ADDR_MULTICAST(addr6)) {
        return 0;
    }
    if (IN6_IS_ADDR_LOOPBACK(addr6)) {
        return 1;
    }
    if (IN6_IS_ADDR_LINKLOCAL(addr6)) {
        return 2;
    }
    return 3;
}

static void k93_extract_addresses(NSArray<NSData *> * _Nullable addresses,
                                  NSString * _Nullable *outIPv4,
                                  NSString * _Nullable *outIPv6,
                                  uint16_t *outPort) {
    NSString *bestV4 = nil;
    int bestV4Prio = 0;
    uint16_t bestV4Port = 0u;

    NSString *bestV6 = nil;
    int bestV6Prio = 0;
    uint16_t bestV6Port = 0u;

    @autoreleasepool {
        for (NSData *addrData in addresses) {
            if (![addrData isKindOfClass:[NSData class]] || addrData.length < sizeof(struct sockaddr)) {
                continue;
            }
            struct sockaddr sa;
            memcpy(&sa, addrData.bytes, sizeof(sa));

            if (sa.sa_family == AF_INET && addrData.length >= sizeof(struct sockaddr_in)) {
                struct sockaddr_in sin;
                memcpy(&sin, addrData.bytes, sizeof(sin));
                int prio = k93_ipv4_priority(ntohl(sin.sin_addr.s_addr));
                if (prio > bestV4Prio) {
                    char buf[INET_ADDRSTRLEN];
                    if (inet_ntop(AF_INET, &sin.sin_addr, buf, (socklen_t)sizeof(buf)) != NULL) {
                        bestV4 = [NSString stringWithUTF8String:buf];
                        bestV4Prio = prio;
                        bestV4Port = ntohs(sin.sin_port);
                    }
                }
            } else if (sa.sa_family == AF_INET6 && addrData.length >= sizeof(struct sockaddr_in6)) {
                struct sockaddr_in6 sin6;
                memcpy(&sin6, addrData.bytes, sizeof(sin6));
                int prio = k93_ipv6_priority(&sin6.sin6_addr);
                if (prio > bestV6Prio) {
                    char buf[INET6_ADDRSTRLEN];
                    if (inet_ntop(AF_INET6, &sin6.sin6_addr, buf, (socklen_t)sizeof(buf)) != NULL) {
                        if (IN6_IS_ADDR_LINKLOCAL(&sin6.sin6_addr) && sin6.sin6_scope_id != 0u) {
                            char ifname[IF_NAMESIZE];
                            if (if_indextoname(sin6.sin6_scope_id, ifname) != NULL && ifname[0] != '\0') {
                                bestV6 = [NSString stringWithFormat:@"%s%%%s", buf, ifname];
                            } else {
                                bestV6 = [NSString stringWithFormat:@"%s%%%u", buf, (unsigned)sin6.sin6_scope_id];
                            }
                        } else {
                            bestV6 = [NSString stringWithUTF8String:buf];
                        }
                        bestV6Prio = prio;
                        bestV6Port = ntohs(sin6.sin6_port);
                    }
                }
            }
        }
    }

    if (outIPv4) *outIPv4 = bestV4;
    if (outIPv6) *outIPv6 = bestV6;
    if (outPort) {
        *outPort = (bestV4Port > 0u) ? bestV4Port : bestV6Port;
    }
}

static NSString *k93_hex_encode_data(NSData *data) {
    const uint8_t *bytes = (const uint8_t *)data.bytes;
    NSUInteger len = data.length;
    if (!bytes || len == 0 || len > (NSUInteger)(SIZE_MAX / 2u - 1u)) {
        return @"";
    }
    static const char kHex[] = "0123456789abcdef";
    size_t outLen = (size_t)len * 2u;
    char *buf = (char *)malloc(outLen + 1u);
    if (!buf) {
        return @"";
    }
    for (size_t i = 0u; i < (size_t)len; i++) {
        buf[i * 2u]      = kHex[(bytes[i] >> 4) & 0x0Fu];
        buf[i * 2u + 1u] = kHex[bytes[i] & 0x0Fu];
    }
    buf[outLen] = '\0';
    NSString *result = [[NSString alloc] initWithBytesNoCopy:buf
                                                      length:outLen
                                                    encoding:NSASCIIStringEncoding
                                                freeWhenDone:YES];
    if (!result) {
        free(buf);
        return @"";
    }
    return result;
}

static NSError *k93_error_from_netservice_dict(NSDictionary<NSString *, NSNumber *> * _Nullable errorDict,
                                               NSString *context) {
    NSInteger code = NSNetServicesUnknownError;
    NSNumber *codeNum = errorDict[NSNetServicesErrorCode];
    if ([codeNum isKindOfClass:[NSNumber class]]) {
        code = codeNum.integerValue;
    }
    NSString *desc = [NSString stringWithFormat:@"%@ failed (code %ld)", context, (long)code];
    NSMutableDictionary *userInfo = [NSMutableDictionary dictionary];
    userInfo[NSLocalizedDescriptionKey] = desc;
    if (errorDict) {
        userInfo[@"netServiceErrorDict"] = errorDict;
    }
    return [NSError errorWithDomain:K93LANDiscoveryErrorDomain code:code userInfo:[userInfo copy]];
}

#pragma mark - K93LANDiscoveredService

@implementation K93LANDiscoveredService

+ (NSString *)canonicalServiceKeyForName:(NSString *)name
                             serviceType:(NSString *)serviceType
                                  domain:(nullable NSString *)domain {
    NSString *normType = k93_normalize_service_type(serviceType);
    NSString *normDomain = [k93_normalize_domain(domain) lowercaseString];
    NSString *normName = [k93_trim_string(name) lowercaseString];
    return [NSString stringWithFormat:@"%@|%@|%@", normType, normDomain, normName];
}

+ (NSDictionary<NSString *, NSString *> *)parseTXTRecordData:(nullable NSData *)txtData {
    if (!txtData || txtData.length == 0) {
        return @{};
    }
    NSMutableDictionary<NSString *, NSString *> *parsed = [NSMutableDictionary dictionary];
    @autoreleasepool {
        NSDictionary<NSString *, NSData *> *raw = [NSNetService dictionaryFromTXTRecordData:txtData];
        for (NSString *key in raw) {
            if (![key isKindOfClass:[NSString class]] || key.length == 0) {
                continue;
            }
            NSData *valData = raw[key];
            if (![valData isKindOfClass:[NSData class]] || valData.length == 0) {
                parsed[key] = @"";
                continue;
            }
            NSString *valStr = [[NSString alloc] initWithData:valData encoding:NSUTF8StringEncoding];
            if (valStr) {
                parsed[key] = valStr;
            } else {
                parsed[key] = k93_hex_encode_data(valData);
            }
        }
    }
    return [parsed copy];
}

- (instancetype)initWithName:(NSString *)name
                 serviceType:(NSString *)serviceType
                      domain:(nullable NSString *)domain
                    hostName:(nullable NSString *)hostName
                 ipv4Address:(nullable NSString *)ipv4Address
                 ipv6Address:(nullable NSString *)ipv6Address
                        port:(uint16_t)port
               txtRecordDict:(nullable NSDictionary<NSString *, NSString *> *)txtRecordDict
                    lastSeen:(nullable NSDate *)lastSeen {
    self = [super init];
    if (!self) return nil;

    NSString *cleanName = k93_trim_string(name);
    NSString *normType = k93_normalize_service_type(serviceType);
    NSString *normDomain = k93_normalize_domain(domain);

    _name = [cleanName copy];
    _serviceType = [normType copy];
    _domain = [normDomain copy];
    _serviceKey = [[K93LANDiscoveredService canonicalServiceKeyForName:_name
                                                           serviceType:_serviceType
                                                                domain:_domain] copy];
    _hostName = [k93_normalize_hostname(hostName) copy];

    NSString *cleanV4 = k93_trim_string(ipv4Address);
    NSString *cleanV6 = k93_trim_string(ipv6Address);
    _ipv4Address = (cleanV4.length > 0) ? [cleanV4 copy] : nil;
    _ipv6Address = (cleanV6.length > 0) ? [cleanV6 copy] : nil;
    _port = port;
    _txtRecordDict = txtRecordDict ? [txtRecordDict copy] : @{};
    _lastSeen = lastSeen ?: [NSDate date];

    return self;
}

- (nullable NSString *)resolvedAddress {
    if (_ipv4Address.length > 0) return _ipv4Address;
    if (_ipv6Address.length > 0) return _ipv6Address;
    return _hostName;
}

- (BOOL)isResolved {
    return ((_ipv4Address.length > 0 || _ipv6Address.length > 0) && _port > 0u);
}

- (nullable NSString *)txtValueForKey:(NSString *)key {
    if (!key || key.length == 0 || _txtRecordDict.count == 0) {
        return nil;
    }
    NSString *exact = _txtRecordDict[key];
    if (exact != nil) {
        return exact;
    }
    for (NSString *k in _txtRecordDict) {
        if ([k caseInsensitiveCompare:key] == NSOrderedSame) {
            return _txtRecordDict[k];
        }
    }
    return nil;
}

- (id)copyWithZone:(nullable NSZone *)zone {
    (void)zone;
    /* Immutable value object: returning self is safe and allocation-free. */
    return self;
}

- (BOOL)isEqual:(id)object {
    if (self == object) return YES;
    if (![object isKindOfClass:[K93LANDiscoveredService class]]) return NO;
    K93LANDiscoveredService *other = (K93LANDiscoveredService *)object;

    if (![_serviceKey isEqualToString:other.serviceKey]) return NO;
    if (_port != other.port) return NO;
    if ((_hostName != other.hostName) && ![_hostName isEqualToString:other.hostName]) return NO;
    if ((_ipv4Address != other.ipv4Address) && ![_ipv4Address isEqualToString:other.ipv4Address]) return NO;
    if ((_ipv6Address != other.ipv6Address) && ![_ipv6Address isEqualToString:other.ipv6Address]) return NO;
    if (![_txtRecordDict isEqualToDictionary:other.txtRecordDict]) return NO;
    return YES;
}

- (NSUInteger)hash {
    return _serviceKey.hash ^ ((NSUInteger)_port * 31u) ^ _ipv4Address.hash;
}

- (NSString *)description {
    return [NSString stringWithFormat:@"<K93LANDiscoveredService name=%@ type=%@ addr=%@ port=%u>",
            _name,
            _serviceType,
            self.resolvedAddress ?: @"(unresolved)",
            (unsigned)_port];
}

@end

#pragma mark - Main-Thread NSNetService Delegate Proxy (Eliminates Off-Main Dealloc UAF)

@interface K93LANDiscovery (ProxyCallbacks)
- (void)k93_proxyBrowser:(NSNetServiceBrowser *)browser didFindService:(NSNetService *)service moreComing:(BOOL)moreComing;
- (void)k93_proxyBrowser:(NSNetServiceBrowser *)browser didRemoveService:(NSNetService *)service moreComing:(BOOL)moreComing;
- (void)k93_proxyBrowser:(NSNetServiceBrowser *)browser didNotSearch:(NSDictionary<NSString *, NSNumber *> *)errorDict;
- (void)k93_proxyServiceDidResolveAddress:(NSNetService *)sender;
- (void)k93_proxyService:(NSNetService *)sender didUpdateTXTRecordData:(NSData *)data;
- (void)k93_proxyService:(NSNetService *)sender didNotResolve:(NSDictionary<NSString *, NSNumber *> *)errorDict;
@end

@interface K93LANDiscoveryProxy : NSObject <NSNetServiceBrowserDelegate, NSNetServiceDelegate>
@property (atomic, weak, nullable) K93LANDiscovery *owner;
/* Accessed exclusively on the main thread. */
@property (nonatomic, strong) NSMutableDictionary<NSString *, NSNetServiceBrowser *> *browsersByType;
@property (nonatomic, strong) NSMutableDictionary<NSString *, NSNetService *> *resolvingByKey;
- (void)invalidateOnMain;
@end

@implementation K93LANDiscoveryProxy

- (instancetype)init {
    self = [super init];
    if (!self) return nil;
    _browsersByType = [NSMutableDictionary dictionary];
    _resolvingByKey = [NSMutableDictionary dictionary];
    return self;
}

- (void)invalidateOnMain {
    NSArray<NSNetServiceBrowser *> *browsers = [self.browsersByType.allValues copy];
    NSArray<NSNetService *> *services = [self.resolvingByKey.allValues copy];
    [self.browsersByType removeAllObjects];
    [self.resolvingByKey removeAllObjects];

    for (NSNetServiceBrowser *browser in browsers) {
        browser.delegate = nil;
        [browser removeFromRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
        [browser stop];
    }
    for (NSNetService *service in services) {
        service.delegate = nil;
        [service removeFromRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
        [service stop];
    }
}

- (void)netServiceBrowser:(NSNetServiceBrowser *)browser
           didFindService:(NSNetService *)service
               moreComing:(BOOL)moreComing {
    K93LANDiscovery *owner = self.owner;
    if (!owner) return;
    [owner k93_proxyBrowser:browser didFindService:service moreComing:moreComing];
}

- (void)netServiceBrowser:(NSNetServiceBrowser *)browser
         didRemoveService:(NSNetService *)service
               moreComing:(BOOL)moreComing {
    K93LANDiscovery *owner = self.owner;
    if (!owner) return;
    [owner k93_proxyBrowser:browser didRemoveService:service moreComing:moreComing];
}

- (void)netServiceBrowser:(NSNetServiceBrowser *)browser
             didNotSearch:(NSDictionary<NSString *, NSNumber *> *)errorDict {
    K93LANDiscovery *owner = self.owner;
    if (!owner) return;
    [owner k93_proxyBrowser:browser didNotSearch:errorDict];
}

- (void)netServiceDidResolveAddress:(NSNetService *)sender {
    K93LANDiscovery *owner = self.owner;
    if (!owner) return;
    [owner k93_proxyServiceDidResolveAddress:sender];
}

- (void)netService:(NSNetService *)sender didUpdateTXTRecordData:(NSData *)data {
    K93LANDiscovery *owner = self.owner;
    if (!owner) return;
    [owner k93_proxyService:sender didUpdateTXTRecordData:data];
}

- (void)netService:(NSNetService *)sender didNotResolve:(NSDictionary<NSString *, NSNumber *> *)errorDict {
    K93LANDiscovery *owner = self.owner;
    if (!owner) return;
    [owner k93_proxyService:sender didNotResolve:errorDict];
}

@end

#pragma mark - K93LANDiscovery

@interface K93LANDiscovery () {
    __weak id<K93LANDiscoveryDelegate> _delegate;
    K93LANDiscoveryServiceBlock _onServiceFound;
    K93LANDiscoveryServiceBlock _onServiceUpdated;
    K93LANDiscoveryServiceBlock _onServiceRemoved;
    K93LANDiscoveryListBlock _onServicesChanged;
    K93LANDiscoveryErrorBlock _onError;
    NSTimeInterval _resolveTimeout;
    BOOL _browsing;
    NSArray<NSString *> *_browsedServiceTypes;
    NSArray<K93LANDiscoveredService *> *_sortedServicesSnapshot;
    NSMutableDictionary<NSString *, K93LANDiscoveredService *> *_servicesByKey;
    K93LANDiscoveryProxy *_proxy;
}
@end

@implementation K93LANDiscovery

@synthesize delegate = _delegate;
@synthesize onServiceFound = _onServiceFound;
@synthesize onServiceUpdated = _onServiceUpdated;
@synthesize onServiceRemoved = _onServiceRemoved;
@synthesize onServicesChanged = _onServicesChanged;
@synthesize onError = _onError;
@synthesize resolveTimeout = _resolveTimeout;

+ (NSArray<NSString *> *)defaultServiceTypes {
    return @[
        K93LANServiceTypeK93Beam,
        K93LANServiceTypeRFB,
        K93LANServiceTypeRDP,
        K93LANServiceTypeNVStream,
        K93LANServiceTypeSSH,
        K93LANServiceTypeHTTP,
        K93LANServiceTypeMQTT
    ];
}

+ (NSArray<NSString *> *)remoteDesktopServiceTypes {
    return @[
        K93LANServiceTypeK93Beam,
        K93LANServiceTypeRFB,
        K93LANServiceTypeRDP,
        K93LANServiceTypeNVStream
    ];
}

+ (NSString *)normalizedServiceType:(NSString *)serviceType {
    return k93_normalize_service_type(serviceType);
}

+ (NSString *)displayNameForServiceType:(NSString *)serviceType {
    NSString *norm = k93_normalize_service_type(serviceType);
    if ([norm isEqualToString:K93LANServiceTypeK93Beam])  return @"K93Beam";
    if ([norm isEqualToString:K93LANServiceTypeRFB])      return @"VNC (RFB)";
    if ([norm isEqualToString:K93LANServiceTypeRDP])      return @"RDP";
    if ([norm isEqualToString:K93LANServiceTypeNVStream]) return @"Moonlight";
    if ([norm isEqualToString:K93LANServiceTypeSSH])      return @"SSH";
    if ([norm isEqualToString:K93LANServiceTypeHTTP])     return @"HTTP";
    if ([norm isEqualToString:K93LANServiceTypeMQTT])     return @"MQTT";
    return norm;
}

- (instancetype)init {
    self = [super init];
    if (!self) return nil;

    _resolveTimeout = kK93DefaultResolveTimeout;
    _browsing = NO;
    _browsedServiceTypes = @[];
    _sortedServicesSnapshot = @[];
    _servicesByKey = [NSMutableDictionary dictionary];
    _proxy = [[K93LANDiscoveryProxy alloc] init];
    _proxy.owner = self;

    return self;
}

- (void)dealloc {
    /*
     * Detach proxy.owner immediately so no in-flight main-thread NSNetServiceBrowser /
     * NSNetService delegate callback can ever message a deallocating K93LANDiscovery.
     * The proxy strongly owns the browser/service dictionaries and tears them down
     * exclusively on the main thread, preventing off-main collection races and UAF.
     */
    K93LANDiscoveryProxy *proxy = _proxy;
    proxy.owner = nil;
    _proxy = nil;

    if (!proxy) {
        return;
    }
    if ([NSThread isMainThread]) {
        [proxy invalidateOnMain];
    } else {
        dispatch_async(dispatch_get_main_queue(), ^{
            [proxy invalidateOnMain];
        });
    }
}

#pragma mark - Thread-Safe Synchronized Properties

- (nullable id<K93LANDiscoveryDelegate>)delegate {
    @synchronized (self) { return _delegate; }
}

- (void)setDelegate:(nullable id<K93LANDiscoveryDelegate>)delegate {
    @synchronized (self) { _delegate = delegate; }
}

- (nullable K93LANDiscoveryServiceBlock)onServiceFound {
    @synchronized (self) { return _onServiceFound; }
}

- (void)setOnServiceFound:(nullable K93LANDiscoveryServiceBlock)block {
    K93LANDiscoveryServiceBlock copied = [block copy];
    K93LANDiscoveryServiceBlock old = nil;
    @synchronized (self) { old = _onServiceFound; _onServiceFound = copied; }
    (void)old;
}

- (nullable K93LANDiscoveryServiceBlock)onServiceUpdated {
    @synchronized (self) { return _onServiceUpdated; }
}

- (void)setOnServiceUpdated:(nullable K93LANDiscoveryServiceBlock)block {
    K93LANDiscoveryServiceBlock copied = [block copy];
    K93LANDiscoveryServiceBlock old = nil;
    @synchronized (self) { old = _onServiceUpdated; _onServiceUpdated = copied; }
    (void)old;
}

- (nullable K93LANDiscoveryServiceBlock)onServiceRemoved {
    @synchronized (self) { return _onServiceRemoved; }
}

- (void)setOnServiceRemoved:(nullable K93LANDiscoveryServiceBlock)block {
    K93LANDiscoveryServiceBlock copied = [block copy];
    K93LANDiscoveryServiceBlock old = nil;
    @synchronized (self) { old = _onServiceRemoved; _onServiceRemoved = copied; }
    (void)old;
}

- (nullable K93LANDiscoveryListBlock)onServicesChanged {
    @synchronized (self) { return _onServicesChanged; }
}

- (void)setOnServicesChanged:(nullable K93LANDiscoveryListBlock)block {
    K93LANDiscoveryListBlock copied = [block copy];
    K93LANDiscoveryListBlock old = nil;
    @synchronized (self) { old = _onServicesChanged; _onServicesChanged = copied; }
    (void)old;
}

- (nullable K93LANDiscoveryErrorBlock)onError {
    @synchronized (self) { return _onError; }
}

- (void)setOnError:(nullable K93LANDiscoveryErrorBlock)block {
    K93LANDiscoveryErrorBlock copied = [block copy];
    K93LANDiscoveryErrorBlock old = nil;
    @synchronized (self) { old = _onError; _onError = copied; }
    (void)old;
}

- (NSTimeInterval)resolveTimeout {
    @synchronized (self) { return _resolveTimeout; }
}

- (void)setResolveTimeout:(NSTimeInterval)resolveTimeout {
    @synchronized (self) { _resolveTimeout = resolveTimeout; }
}

- (BOOL)isBrowsing {
    @synchronized (self) {
        return _browsing;
    }
}

- (NSArray<NSString *> *)browsedServiceTypes {
    @synchronized (self) {
        return _browsedServiceTypes;
    }
}

- (NSArray<K93LANDiscoveredService *> *)discoveredServices {
    @synchronized (self) {
        return _sortedServicesSnapshot;
    }
}

- (NSArray<K93LANDiscoveredService *> *)servicesForType:(nullable NSString *)serviceType {
    NSArray<K93LANDiscoveredService *> *all = self.discoveredServices;
    if (!serviceType || serviceType.length == 0) {
        return all;
    }
    NSString *norm = k93_normalize_service_type(serviceType);
    NSMutableArray<K93LANDiscoveredService *> *filtered = [NSMutableArray array];
    for (K93LANDiscoveredService *svc in all) {
        if ([svc.serviceType isEqualToString:norm]) {
            [filtered addObject:svc];
        }
    }
    return [filtered copy];
}

#pragma mark - Browsing Lifecycle

- (void)startBrowsingDefaultServices {
    [self startBrowsingForServiceTypes:[K93LANDiscovery defaultServiceTypes]
                              inDomain:K93LANDomainLocal];
}

- (void)startBrowsingForServiceType:(NSString *)serviceType {
    if (!serviceType || serviceType.length == 0) {
        return;
    }
    [self startBrowsingForServiceTypes:@[serviceType] inDomain:K93LANDomainLocal];
}

- (void)startBrowsingForServiceTypes:(NSArray<NSString *> *)serviceTypes {
    [self startBrowsingForServiceTypes:serviceTypes inDomain:K93LANDomainLocal];
}

- (void)startBrowsingForServiceTypes:(NSArray<NSString *> *)serviceTypes
                            inDomain:(nullable NSString *)domain {
    NSArray<NSString *> *typesCopy = serviceTypes ? [serviceTypes copy] : @[];
    NSString *domainCopy = domain ? [domain copy] : nil;

    if ([NSThread isMainThread]) {
        [self k93_startBrowsingOnMainWithTypes:typesCopy domain:domainCopy];
    } else {
        __weak typeof(self) weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            [strongSelf k93_startBrowsingOnMainWithTypes:typesCopy domain:domainCopy];
        });
    }
}

- (void)stopBrowsing {
    K93LANDiscoveryProxy *proxy = _proxy;
    @synchronized (self) {
        _browsing = NO;
        _browsedServiceTypes = @[];
    }
    if ([NSThread isMainThread]) {
        [proxy invalidateOnMain];
    } else {
        dispatch_async(dispatch_get_main_queue(), ^{
            [proxy invalidateOnMain];
        });
    }
}

- (void)reset {
    [self stopBrowsing];
    BOOL hadServices = NO;
    NSArray<K93LANDiscoveredService *> *snapshot = @[];
    @synchronized (self) {
        hadServices = (_servicesByKey.count > 0);
        [_servicesByKey removeAllObjects];
        _sortedServicesSnapshot = @[];
        snapshot = _sortedServicesSnapshot;
    }
    if (hadServices) {
        if ([NSThread isMainThread]) {
            [self k93_notifyListChangedOnMain:snapshot];
        } else {
            __weak typeof(self) weakSelf = self;
            dispatch_async(dispatch_get_main_queue(), ^{
                __strong typeof(weakSelf) strongSelf = weakSelf;
                if (!strongSelf) return;
                [strongSelf k93_notifyListChangedOnMain:snapshot];
            });
        }
    }
}

- (void)k93_stopBrowsingOnMain {
    [_proxy invalidateOnMain];
    @synchronized (self) {
        _browsing = NO;
        _browsedServiceTypes = @[];
    }
}

- (void)k93_startBrowsingOnMainWithTypes:(NSArray<NSString *> *)serviceTypes
                                  domain:(nullable NSString *)domain {
    [self k93_stopBrowsingOnMain];

    NSMutableArray<NSString *> *uniqueTypes = [NSMutableArray array];
    NSMutableSet<NSString *> *seen = [NSMutableSet set];
    for (NSString *raw in serviceTypes) {
        if (![raw isKindOfClass:[NSString class]]) {
            continue;
        }
        NSString *norm = k93_normalize_service_type(raw);
        if (norm.length == 0 || [seen containsObject:norm]) {
            continue;
        }
        [seen addObject:norm];
        [uniqueTypes addObject:norm];
    }

    if (uniqueTypes.count == 0) {
        return;
    }

    NSString *normDomain = k93_normalize_domain(domain);

    /* Prune orphaned services from previously browsed types that are no longer requested. */
    BOOL removedOrphans = NO;
    NSArray<K93LANDiscoveredService *> *prunedSnapshot = nil;
    @synchronized (self) {
        NSMutableArray<NSString *> *toRemove = [NSMutableArray array];
        for (NSString *k in _servicesByKey) {
            K93LANDiscoveredService *svc = _servicesByKey[k];
            if (![seen containsObject:svc.serviceType]) {
                [toRemove addObject:k];
            }
        }
        if (toRemove.count > 0) {
            [_servicesByKey removeObjectsForKeys:toRemove];
            prunedSnapshot = [self k93_rebuildSortedSnapshotLocked];
            removedOrphans = YES;
        }
        _browsing = YES;
        _browsedServiceTypes = [uniqueTypes copy];
    }
    if (removedOrphans && prunedSnapshot) {
        [self k93_notifyListChangedOnMain:prunedSnapshot];
    }

    for (NSString *type in uniqueTypes) {
        NSNetServiceBrowser *browser = [[NSNetServiceBrowser alloc] init];
        browser.delegate = _proxy;
        [browser scheduleInRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
        _proxy.browsersByType[type] = browser;
        [browser searchForServicesOfType:type inDomain:normDomain];
    }
}

#pragma mark - Deterministic Deduplication & Notification Helpers

- (NSArray<K93LANDiscoveredService *> *)k93_rebuildSortedSnapshotLocked {
    NSArray<K93LANDiscoveredService *> *sorted =
        [_servicesByKey.allValues sortedArrayUsingComparator:^NSComparisonResult(K93LANDiscoveredService *a,
                                                                                 K93LANDiscoveredService *b) {
            NSComparisonResult cmp = [a.serviceType compare:b.serviceType];
            if (cmp != NSOrderedSame) return cmp;

            cmp = [a.name caseInsensitiveCompare:b.name];
            if (cmp != NSOrderedSame) return cmp;

            NSString *addrA = a.resolvedAddress ?: @"";
            NSString *addrB = b.resolvedAddress ?: @"";
            cmp = [addrA compare:addrB];
            if (cmp != NSOrderedSame) return cmp;

            if (a.port < b.port) return NSOrderedAscending;
            if (a.port > b.port) return NSOrderedDescending;
            return [a.serviceKey compare:b.serviceKey];
        }];
    _sortedServicesSnapshot = sorted;
    return sorted;
}

- (void)k93_notifyListChangedOnMain:(NSArray<K93LANDiscoveredService *> *)snapshot {
    id<K93LANDiscoveryDelegate> del = self.delegate;
    if ([del respondsToSelector:@selector(lanDiscovery:didUpdateServices:)]) {
        [del lanDiscovery:self didUpdateServices:snapshot];
    }
    K93LANDiscoveryListBlock listBlock = self.onServicesChanged;
    if (listBlock) {
        listBlock(snapshot);
    }
}

- (void)k93_notifyErrorOnMain:(NSError *)error serviceType:(nullable NSString *)serviceType {
    id<K93LANDiscoveryDelegate> del = self.delegate;
    if ([del respondsToSelector:@selector(lanDiscovery:didFailWithError:serviceType:)]) {
        [del lanDiscovery:self didFailWithError:error serviceType:serviceType];
    }
    K93LANDiscoveryErrorBlock errBlock = self.onError;
    if (errBlock) {
        errBlock(error, serviceType);
    }
}

- (void)k93_dispatchUpsertNotifications:(K93LANDiscoveredService *)merged
                                  isNew:(BOOL)isNew
                               snapshot:(NSArray<K93LANDiscoveredService *> *)snapshot {
    void (^notify)(K93LANDiscovery *) = ^(K93LANDiscovery *target) {
        id<K93LANDiscoveryDelegate> del = target.delegate;
        if (isNew) {
            if ([del respondsToSelector:@selector(lanDiscovery:didDiscoverService:)]) {
                [del lanDiscovery:target didDiscoverService:merged];
            }
            K93LANDiscoveryServiceBlock foundBlock = target.onServiceFound;
            if (foundBlock) {
                foundBlock(merged);
            }
        } else {
            if ([del respondsToSelector:@selector(lanDiscovery:didUpdateService:)]) {
                [del lanDiscovery:target didUpdateService:merged];
            }
            K93LANDiscoveryServiceBlock updatedBlock = target.onServiceUpdated;
            if (updatedBlock) {
                updatedBlock(merged);
            }
        }
        [target k93_notifyListChangedOnMain:snapshot];
    };

    if ([NSThread isMainThread]) {
        notify(self);
    } else {
        __weak typeof(self) weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            notify(strongSelf);
        });
    }
}

- (BOOL)k93_upsertService:(K93LANDiscoveredService *)service replaceEmptyTXT:(BOOL)replaceEmptyTXT {
    if (!service || service.serviceKey.length == 0) {
        return NO;
    }

    K93LANDiscoveredService *merged = service;
    BOOL isNew = NO;
    NSArray<K93LANDiscoveredService *> *snapshot = nil;

    @synchronized (self) {
        K93LANDiscoveredService *existing = _servicesByKey[service.serviceKey];
        if (existing) {
            NSString *effHost = service.hostName ?: existing.hostName;
            NSString *effV4 = service.ipv4Address ?: existing.ipv4Address;
            NSString *effV6 = service.ipv6Address ?: existing.ipv6Address;
            uint16_t effPort = (service.port > 0u) ? service.port : existing.port;
            NSDictionary<NSString *, NSString *> *effTxt =
                (replaceEmptyTXT || service.txtRecordDict.count > 0)
                    ? service.txtRecordDict
                    : existing.txtRecordDict;

            merged = [[K93LANDiscoveredService alloc] initWithName:service.name
                                                       serviceType:service.serviceType
                                                            domain:service.domain
                                                          hostName:effHost
                                                       ipv4Address:effV4
                                                       ipv6Address:effV6
                                                              port:effPort
                                                     txtRecordDict:effTxt
                                                          lastSeen:service.lastSeen];
        }
        isNew = (existing == nil);
        _servicesByKey[merged.serviceKey] = merged;
        snapshot = [self k93_rebuildSortedSnapshotLocked];
    }

    [self k93_dispatchUpsertNotifications:merged isNew:isNew snapshot:snapshot];
    return isNew;
}

- (BOOL)upsertDiscoveredService:(K93LANDiscoveredService *)service {
    return [self k93_upsertService:service replaceEmptyTXT:NO];
}

- (BOOL)removeDiscoveredServiceWithKey:(NSString *)serviceKey {
    if (!serviceKey || serviceKey.length == 0) {
        return NO;
    }

    K93LANDiscoveredService *removed = nil;
    NSArray<K93LANDiscoveredService *> *snapshot = nil;
    @synchronized (self) {
        removed = _servicesByKey[serviceKey];
        if (!removed) {
            return NO;
        }
        [_servicesByKey removeObjectForKey:serviceKey];
        snapshot = [self k93_rebuildSortedSnapshotLocked];
    }

    void (^notify)(K93LANDiscovery *) = ^(K93LANDiscovery *target) {
        id<K93LANDiscoveryDelegate> del = target.delegate;
        if ([del respondsToSelector:@selector(lanDiscovery:didRemoveService:)]) {
            [del lanDiscovery:target didRemoveService:removed];
        }
        K93LANDiscoveryServiceBlock removeBlock = target.onServiceRemoved;
        if (removeBlock) {
            removeBlock(removed);
        }
        [target k93_notifyListChangedOnMain:snapshot];
    };

    if ([NSThread isMainThread]) {
        notify(self);
    } else {
        __weak typeof(self) weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            __strong typeof(weakSelf) strongSelf = weakSelf;
            if (!strongSelf) return;
            notify(strongSelf);
        });
    }
    return YES;
}

- (nullable NSString *)k93_serviceTypeForBrowser:(NSNetServiceBrowser *)browser {
    for (NSString *type in _proxy.browsersByType) {
        if (_proxy.browsersByType[type] == browser) {
            return type;
        }
    }
    return nil;
}

- (void)k93_releaseResolvingServiceForKey:(NSString *)key matching:(nullable NSNetService *)expected {
    NSNetService *pending = _proxy.resolvingByKey[key];
    if (!pending) return;
    if (expected && pending != expected) return;
    pending.delegate = nil;
    [pending removeFromRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
    [pending stop];
    [_proxy.resolvingByKey removeObjectForKey:key];
}

#pragma mark - Proxy NSNetServiceBrowserDelegate Callbacks (Main Thread)

- (void)k93_proxyBrowser:(NSNetServiceBrowser *)browser
          didFindService:(NSNetService *)service
              moreComing:(BOOL)moreComing {
    (void)moreComing;
    @autoreleasepool {
        if (!self.isBrowsing || !service || [self k93_serviceTypeForBrowser:browser] == nil) {
            return;
        }
        NSString *key = [K93LANDiscoveredService canonicalServiceKeyForName:service.name
                                                                serviceType:service.type
                                                                     domain:service.domain];
        [self k93_releaseResolvingServiceForKey:key matching:nil];

        service.delegate = _proxy;
        [service scheduleInRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
        _proxy.resolvingByKey[key] = service;

        NSTimeInterval timeout = self.resolveTimeout;
        if (timeout <= 0.2) {
            timeout = kK93DefaultResolveTimeout;
        }
        [service resolveWithTimeout:timeout];
    }
}

- (void)k93_proxyBrowser:(NSNetServiceBrowser *)browser
        didRemoveService:(NSNetService *)service
              moreComing:(BOOL)moreComing {
    (void)moreComing;
    @autoreleasepool {
        if (!self.isBrowsing || !service || [self k93_serviceTypeForBrowser:browser] == nil) {
            return;
        }
        NSString *key = [K93LANDiscoveredService canonicalServiceKeyForName:service.name
                                                                serviceType:service.type
                                                                     domain:service.domain];
        [self k93_releaseResolvingServiceForKey:key matching:nil];
        [self removeDiscoveredServiceWithKey:key];
    }
}

- (void)k93_proxyBrowser:(NSNetServiceBrowser *)browser
            didNotSearch:(NSDictionary<NSString *, NSNumber *> *)errorDict {
    @autoreleasepool {
        NSString *type = [self k93_serviceTypeForBrowser:browser];
        if (!type) {
            return;
        }
        browser.delegate = nil;
        [browser removeFromRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
        [browser stop];
        [_proxy.browsersByType removeObjectForKey:type];
        if (_proxy.browsersByType.count == 0) {
            @synchronized (self) {
                _browsing = NO;
                _browsedServiceTypes = @[];
            }
        }

        NSNumber *codeNum = errorDict[NSNetServicesErrorCode];
        if (codeNum && codeNum.integerValue == NSNetServicesCancelledError) {
            return;
        }
        NSError *err = k93_error_from_netservice_dict(errorDict, @"Bonjour browse");
        [self k93_notifyErrorOnMain:err serviceType:type];
    }
}

#pragma mark - Proxy NSNetServiceDelegate Callbacks (Main Thread)

- (void)k93_proxyServiceDidResolveAddress:(NSNetService *)sender {
    @autoreleasepool {
        if (!self.isBrowsing || !sender) return;
        NSString *key = [K93LANDiscoveredService canonicalServiceKeyForName:sender.name
                                                                serviceType:sender.type
                                                                     domain:sender.domain];
        if (_proxy.resolvingByKey[key] != sender) {
            return;
        }

        NSString *ipv4 = nil;
        NSString *ipv6 = nil;
        uint16_t addrPort = 0u;
        k93_extract_addresses(sender.addresses, &ipv4, &ipv6, &addrPort);

        uint16_t port = (sender.port > 0 && sender.port <= 65535) ? (uint16_t)sender.port : addrPort;
        NSData *rawTxt = sender.TXTRecordData;
        NSDictionary<NSString *, NSString *> *txt = [K93LANDiscoveredService parseTXTRecordData:rawTxt];

        K93LANDiscoveredService *model =
            [[K93LANDiscoveredService alloc] initWithName:sender.name
                                              serviceType:sender.type
                                                   domain:sender.domain
                                                 hostName:sender.hostName
                                              ipv4Address:ipv4
                                              ipv6Address:ipv6
                                                     port:port
                                            txtRecordDict:txt
                                                 lastSeen:[NSDate date]];

        /*
         * Detach sender BEFORE firing user callbacks when IPv4 is already resolved,
         * so re-entrant startBrowsing/stopBrowsing inside user callbacks cannot have
         * its newly created NSNetService torn down by a trailing release.
         */
        if (ipv4.length > 0) {
            [self k93_releaseResolvingServiceForKey:key matching:sender];
        }

        [self k93_upsertService:model replaceEmptyTXT:(rawTxt != nil)];
    }
}

- (void)k93_proxyService:(NSNetService *)sender didUpdateTXTRecordData:(NSData *)data {
    @autoreleasepool {
        if (!self.isBrowsing || !sender) return;
        NSString *key = [K93LANDiscoveredService canonicalServiceKeyForName:sender.name
                                                                serviceType:sender.type
                                                                     domain:sender.domain];
        K93LANDiscoveredService *existing = nil;
        @synchronized (self) {
            existing = _servicesByKey[key];
        }
        if (!existing) {
            return;
        }
        NSDictionary<NSString *, NSString *> *txt = [K93LANDiscoveredService parseTXTRecordData:data];
        K93LANDiscoveredService *updated =
            [[K93LANDiscoveredService alloc] initWithName:existing.name
                                              serviceType:existing.serviceType
                                                   domain:existing.domain
                                                 hostName:existing.hostName
                                              ipv4Address:existing.ipv4Address
                                              ipv6Address:existing.ipv6Address
                                                     port:existing.port
                                            txtRecordDict:txt
                                                 lastSeen:[NSDate date]];
        [self k93_upsertService:updated replaceEmptyTXT:YES];
    }
}

- (void)k93_proxyService:(NSNetService *)sender
           didNotResolve:(NSDictionary<NSString *, NSNumber *> *)errorDict {
    @autoreleasepool {
        if (!self.isBrowsing || !sender) return;
        NSString *key = [K93LANDiscoveredService canonicalServiceKeyForName:sender.name
                                                                serviceType:sender.type
                                                                     domain:sender.domain];
        if (_proxy.resolvingByKey[key] != sender) {
            return;
        }
        NSString *normType = k93_normalize_service_type(sender.type);
        [self k93_releaseResolvingServiceForKey:key matching:sender];

        NSNumber *codeNum = errorDict[NSNetServicesErrorCode];
        NSInteger code = codeNum ? codeNum.integerValue : NSNetServicesUnknownError;
        if (code == NSNetServicesCancelledError) {
            return;
        }
        BOOL alreadyPublished = NO;
        @synchronized (self) {
            alreadyPublished = (_servicesByKey[key] != nil);
        }
        /* Timeout after an IPv6 fallback was already published is expected, not an error. */
        if (code == NSNetServicesTimeoutError && alreadyPublished) {
            return;
        }

        NSError *err = k93_error_from_netservice_dict(errorDict, @"Bonjour resolve");
        [self k93_notifyErrorOnMain:err serviceType:normType];
    }
}

@end
